use super::*;
use super::aggressive::{compare_flying_times, join_timed_suffix, metres_to_phase, phase_to_metres, release_controls};
use crate::cuda_road::resident::{ColdGpu, ScreenTiming};
use crate::fleet::{flying_speed_envelope, lap_line, lap_line_from};
use crate::fleet_speed::{ColdPace, Drive, Limit, LoadedGrip, TyreProfile, cold_pace_grips, flying_braking_ceiling, surface_grades};
use std::path::Path;

#[path = "run_up.rs"]
mod run_up;

pub struct FlyingRibbon {
    pub road: Vec<[f64; 5]>,
    pub edges: Vec<[f64; 2]>,
    pub wheels: [[f64; 2]; WHEELS],
    pub surface: Vec<[f64; 2]>, // centre elevation and grade toward the surveyed right
    pub incumbent_offsets: Option<Vec<f64>>,
}

#[derive(Clone)]
struct Candidate {
    track: Track,
    offsets: Vec<f64>,
    grip: [f64; 2],
    pace: Vec<f64>,
    actions: Vec<RouteEdit>,
    repair_depth: u8,
}

struct OpeningExit {
    phase: f32,
    speed: f32,
    gain: f32,
    candidate: Candidate,
}

struct QualifiedLap {
    times: Vec<f64>,
    gpu_time: f64,
    minimum_entry: f64,
    track: Track,
    actions: Vec<RouteEdit>,
}

#[derive(Debug, Serialize)]
struct PaceWindowReport {
    stations: [f32; 2],
    exit_gate: usize,
    screened: usize,
    early_faster_exits: usize,
    expanded: usize,
    legal_exits: usize,
    faster_exits: usize,
    best_exit_gain_s: Option<f64>,
    in_window_repairs: usize,
    state_continuations: usize,
    state_from_clean_entry: usize,
    state_early_legal: usize,
    state_retained_gain: usize,
    state_legal_exits: usize,
    state_surface_failures: usize,
    state_furthest_gate: u32,
    state_refined: usize,
    state_refined_legal: usize,
    continuation_repairs: usize,
    matched_improvements: usize,
}

struct ReleaseOption {
    lap_s: f64,
    entry: f64,
    track: Track,
    actions: Vec<RouteEdit>,
}

fn retain_release_option(options: &mut Vec<ReleaseOption>, track: &Track, actions: &[RouteEdit], lap_s: f64, entry: f64) {
    if options.iter().any(|old| old.track.road == track.road && old.actions == actions) { return; }
    options.push(ReleaseOption { lap_s, entry, track: track.clone(), actions: actions.to_vec() });
    options.sort_by(|a, b| b.entry.total_cmp(&a.entry).then(a.lap_s.total_cmp(&b.lap_s)));
    if options.len() > 6 {
        let mut remainder = options.split_off(3);
        remainder.sort_by(|a, b| a.lap_s.total_cmp(&b.lap_s).then(b.entry.total_cmp(&a.entry)));
        options.extend(remainder.into_iter().take(3));
    }
}

#[derive(Clone, Copy)]
struct Score {
    lap_s: Option<f64>,
    gates: u32,
    progress: f32,
}

const ENTRY_SPEED_TOLERANCE_M_S: f64 = 0.10;

impl Score {
    fn from_timing(finish: f64, start: f64, off_asphalt: bool, gates: u32, progress: f32) -> Self {
        let lap_s = (!off_asphalt && start > 0. && finish.is_finite() && finish > start).then_some(finish - start);
        Self { lap_s, gates, progress }
    }

    fn compare(self, other: Self) -> std::cmp::Ordering {
        match (self.lap_s, other.lap_s) {
            (Some(a), Some(b)) => b.total_cmp(&a),
            (Some(_), None) => std::cmp::Ordering::Greater,
            (None, Some(_)) => std::cmp::Ordering::Less,
            (None, None) => self.gates.cmp(&other.gates).then_with(|| self.progress.total_cmp(&other.progress)),
        }
    }
}

fn distinct_line(candidate: &Track, reference: &Track) -> bool {
    candidate.road.iter().zip(&reference.road).step_by(12)
        .filter(|(a, b)| (a[0] - b[0]).hypot(a[1] - b[1]) >= 0.75 || (a[4] - b[4]).abs() >= 4.)
        .take(3).count() == 3
}

fn distinct_opening(a: &Candidate, b: &Candidate, end: usize, separation: f64) -> bool {
    a.offsets[..end].iter().zip(&b.offsets[..end]).step_by(8)
        .filter(|(a, b)| (*a - *b).abs() >= separation).take(3).count() == 3
}

fn retain_opening_seed(seeds: &mut Vec<(f32, Candidate)>, speed: f32, candidate: &Candidate,
                       end: usize, separation: f64) {
    if seeds.len() == 4 && seeds.last().is_some_and(|old| speed <= old.0) { return; }
    if seeds.iter().any(|(old_speed, old)| speed <= *old_speed && !distinct_opening(candidate, old, end, separation)) {
        return;
    }
    seeds.retain(|(_, old)| distinct_opening(candidate, old, end, separation));
    seeds.push((speed, candidate.clone()));
    seeds.sort_by(|a, b| b.0.total_cmp(&a.0));
    seeds.truncate(4);
}

#[derive(Serialize)]
pub struct FlyingSearchReport {
    exploration_seed: u64,
    exploration_temperature: f32,
    regenerated_opening: bool,
    pub road: Vec<[f32; 5]>,
    pub edges: Vec<[f32; 2]>,
    pub actions: Vec<RouteEdit>,
    #[serde(skip)]
    pub release_alternatives: Vec<FlyingAlternative>,
    release_alternative_count: usize,
    pub lap_s: f64,
    pub gpu_lap_s: f64,
    release_laps_s: Vec<f64>,
    pub gpu_trials: usize,
    pub gpu_batches: usize,
    pub cpu_checks: usize,
    pub search_s: f64,
    timing: ScreenTiming,
    incumbent_lap_s: Option<f64>,
    joint_trials: usize,
    braking_trials: usize,
    driven_line_trials: usize,
    steering_authority_trials: usize,
    turn_in_trials: usize,
    incumbent_model_gates: Option<usize>,
    incumbent_model_off_asphalt: Option<usize>,
    cold_seeds: usize,
    extra_seed_rounds: usize,
    load_aware_trials: usize,
    grade_aware_trials: usize,
    surface_aware_trials: usize,
    time_shaped_lines: usize,
    cold_seed_braking_trials: usize,
    repair_parents: usize,
    repair_trials: usize,
    repair_qualified: usize,
    run_up_transfers: usize,
    run_up_refinements: usize,
    opening_screen_trials: usize,
    opening_refinement_trials: usize,
    opening_extra_rounds: usize,
    opening_linked_trials: usize,
    opening_line_trials: usize,
    opening_repair_trials: usize,
    powered_corner_trials: usize,
    corner_shift_trials: usize,
    opening_exit_trials: usize,
    opening_exit_retained: usize,
    opening_exit_rejoins: usize,
    opening_exit_gain_kmh: Option<f64>,
    joined_opening_trials: usize,
    joined_opening_early_trials: usize,
    joined_opening_repair_trials: usize,
    unchanged_approach_joins: usize,
    joined_opening_qualified: usize,
    joined_opening_best_kmh: Option<f64>,
    joined_opening_fast_on_gpu: usize,
    power_approaches: usize,
    modeled_run_up_s: f64,
    fastest_clean_approach_kmh: Option<f64>,
    fastest_clean_approach_opening_s: Option<f64>,
    opening_alternate_trials: usize,
    short_lift_trials: usize,
    timed_power_trials: usize,
    modeled_start_kmh: Option<f64>,
    minimum_modeled_start_kmh: f64,
    modeled_first_four_s_braking_s: Option<f64>,
    first_batch_lap_s: Option<f64>,
    first_batch_cold_seed_lap_s: Option<f64>,
    sector_search: Option<super::aggressive::SectorSearchReport>,
    sector_passes: usize,
    four_turn_candidates: usize,
    circuit_trials: usize,
    circuit_combined_trials: usize,
    circuit_multi_window_trials: usize,
    circuit_compatible_windows: usize,
    circuit_qualified: usize,
    circuit_selected: bool,
    circuit_gpu_s: Option<f64>,
    pace_windows: Vec<PaceWindowReport>,
    final_replan_trials: usize,
    final_replan_power_trials: usize,
    final_replan_qualified: usize,
    final_replan_selected: bool,
    sector_export_selected: bool,
    continuation_joins: usize,
    successful_continuation_joins: usize,
    nominal_alternate_seed: bool,
    recombined_timed_suffix: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    matched_release_benchmark: Option<MatchedReleaseBenchmark>,
}

#[derive(Serialize)]
struct MatchedReleaseBenchmark {
    rollouts: usize,
    cpu_s: f64,
    parallel_cpu_s: f64,
    qualification_cpu_s: f64,
    cuda_s: f64,
    max_lap_difference_s: f64,
    max_entry_difference_m_s: f64,
    disagreements: usize,
}

pub struct FlyingReleaseRepair {
    pub road: Vec<[f32; 5]>,
    pub edges: Vec<[f32; 2]>,
    pub actions: Vec<RouteEdit>,
    pub evaluation: RouteEvaluation,
}

pub struct FlyingAlternative {
    pub road: Vec<[f32; 5]>,
    pub edges: Vec<[f32; 2]>,
    pub actions: Vec<RouteEdit>,
}

impl FlyingRibbon {
    fn centre_bounds(&self) -> Option<Vec<[f64; 2]>> {
        let left = self.wheels.iter().map(|w| w[1]).fold(0., f64::min);
        let right = self.wheels.iter().map(|w| w[1]).fold(0., f64::max);
        let mut bounds: Vec<_> = self.edges.iter().map(|p| [p[0] - left, p[1] - right]).collect();
        if bounds.iter().any(|[lo, hi]| !lo.is_finite() || !hi.is_finite() || lo > hi) { return None; }
        *bounds.first_mut()? = [0., 0.];
        Some(bounds)
    }

    fn grades(&self, offsets: &[f64], points: &[[f64; 2]]) -> Vec<[f64; 2]> {
        if self.surface.len() != points.len() { return Vec::new(); }
        surface_grades(&self.surface, offsets, points, 2)
    }

    fn candidate(&self, offsets: Vec<f64>, grip: [f64; 2], mut pace: Vec<f64>, release: V3) -> Candidate {
        let mut road = self.road.clone();
        let edges = road.iter_mut().zip(&self.edges).zip(&offsets).map(|((row, edge), &side)| {
            row[0] += side * row[2];
            row[1] += side * row[3];
            edge.map(|edge| (edge - side) as f32)
        }).collect();
        road[0][0] = f64::from(release[0]);
        road[0][1] = f64::from(release[2]);
        flying_speed_envelope(&mut road, grip[0], grip[1]);
        if pace.is_empty() {
            pace = road.iter().zip(&self.road).map(|(base, saved)| (saved[4] / base[4]).ln()).collect();
            for (row, saved) in road.iter_mut().zip(&self.road) {
                row[4] = saved[4];
            }
        } else {
            for (row, &adjustment) in road.iter_mut().zip(&pace) {
                row[4] *= adjustment.exp();
            }
        }
        let finish = road.len() - 1;
        Candidate { track: Track { road: road.into_iter().map(|row| row.map(|v| v as f32)).collect(),
            edges, wheels: self.wheels.map(|row| row.map(|v| v as f32)), offset: 0., speed_offset: 0.,
            shift_offset: 0., finish_index: Some(finish) }, offsets, grip, pace, actions: Vec::new(), repair_depth: 0 }
    }

    fn adopt_policy(&self, track: Track, actions: Vec<RouteEdit>, grip: [f64; 2], release: V3) -> Candidate {
        let offsets = self.edges.iter().zip(&track.edges).map(|(edge, actual)| edge[0] - f64::from(actual[0])).collect();
        let mut candidate = self.candidate(offsets, grip, vec![0.; self.road.len()], release);
        for ((adjustment, base), actual) in candidate.pace.iter_mut().zip(&candidate.track.road).zip(&track.road) {
            *adjustment = (f64::from(actual[4].max(0.01)) / f64::from(base[4])).ln();
        }
        candidate.track = track;
        candidate.actions = actions;
        candidate
    }
}

struct LineTimingModel<'a> {
    ribbon: &'a FlyingRibbon,
    bounds: &'a [[f64; 2]],
    distances: &'a [f64],
    drive: &'a Drive,
    grip: &'a LoadedGrip,
    release: V3,
}

impl LineTimingModel<'_> {
    fn search(&self, mut offsets: Vec<f64>, timed: [f32; 2], braking: f64,
              for_entry: bool, demand: [f64; 2], deadline: Instant) -> [Vec<f64>; 2] {
        let [start, finish] = timed.map(|phase| phase.round() as usize);
        let stations = self.distances;
        let mut indices = vec![0, start, finish, stations.len() - 1];
        let mut last = stations[0];
        for (i, &distance) in stations.iter().enumerate().skip(1) {
            if distance - last >= 8. {
                indices.push(i);
                last = distance;
            }
        }
        indices.sort_unstable();
        indices.dedup();
        let timed = [start, finish].map(|index| indices.binary_search(&index).unwrap());
        let surfaces: Vec<_> = indices.iter().map(|&i| self.ribbon.surface.get(i).copied().unwrap_or_default()).collect();
        let evaluate = |offsets: &[f64]| {
            let sample: Vec<_> = indices.iter().map(|&i| offsets[i]).collect();
            let mut points: Vec<_> = indices.iter().zip(&sample).map(|(&i, &d)| {
                let [x, z, nx, nz, _] = self.ribbon.road[i];
                [x + nx * d, z + nz * d]
            }).collect();
            points[0] = [f64::from(self.release[0]), f64::from(self.release[2])];
            let grades = surface_grades(&surfaces, &sample, &points, 1);
            ColdPace::new(&points).loaded_trip(self.drive, self.grip, demand, &grades, timed)
        };
        let speed = self.drive.redline_speed();
        let stopping = speed * speed / (2. * braking.max(1.));
        let wide_radius = (0.4 * stopping + 0.5 * speed).max(24.);
        let limit = if for_entry { (stations[start] + stopping + 0.5 * speed).min(stations[finish]) }
            else { stations[finish] };
        let mut best = evaluate(&offsets);
        let beats = |new: (f64, f64), old: (f64, f64), fine: bool| {
            if for_entry {
                new.0 > old.0 + 0.003 || fine && new.0 >= old.0 && new.1 + 0.002 < old.1
            } else { new.1 + 0.002 < old.1 }
        };
        let mut broad = Vec::new();
        // Keep the broad line alongside the result of shorter changes of
        // direction so the physical rollout can choose between them.
        for (pass, (scale, strength, phase)) in [(1., 0.48, 0.50), (1., 0.24, 0.90), (0.38, 0.22, 0.55), (0.24, 0.14, 0.80)]
            .into_iter().enumerate()
        {
            let radius = f64::max(wide_radius * scale, 12.);
            let mut center = radius * phase;
            while center < limit && Instant::now() < deadline {
                let directions = [0, 1].map(|side| {
                    let mut trial = offsets.clone();
                    for (i, blend) in window(stations, center, radius) {
                        trial[i] += strength * blend * (self.bounds[i][side] - trial[i]);
                    }
                    let value = evaluate(&trial);
                    (value, trial)
                });
                for (value, trial) in directions {
                    if beats(value, best, pass >= 2) {
                        best = value;
                        offsets = trial;
                    }
                }
                center += radius;
            }
            if pass == 1 { broad.clone_from(&offsets); }
        }
        [broad, offsets]
    }
}

fn multiscale_offsets(road: &[[f64; 5]], bounds: &[[f64; 2]], centering: f64, stride: usize) -> Vec<f64> {
    let mut offsets = vec![0.; road.len()];
    for spacing in [stride, (stride / 2).max(1), 1] {
        let last = road.len() - 1;
        let mut rows: Vec<_> = (0..last).step_by(spacing).collect();
        rows.push(last);
        let sample: Vec<_> = rows.iter().map(|&i| road[i]).collect();
        let limits: Vec<_> = rows.iter().map(|&i| bounds[i]).collect();
        let initial = rows.iter().map(|&i| offsets[i]).collect();
        let coarse = lap_line_from(&sample, &limits, centering, initial, 1000);
        for (k, ab) in rows.windows(2).enumerate() {
            let [a, b] = [ab[0], ab[1]];
            for i in a..=b {
                let t = (i - a) as f64 / (b - a) as f64;
                offsets[i] = (coarse[k] + t * (coarse[k + 1] - coarse[k])).clamp(bounds[i][0], bounds[i][1]);
            }
        }
    }
    offsets
}

fn cold_profile(candidate: &mut Candidate, drive: &Drive, preview_s: f64, timed: Option<[f32; 2]>) -> f64 {
    let road = &candidate.track.road;
    let mut stations = vec![0.];
    for ab in road.windows(2) {
        let ds = f64::from((ab[1][0] - ab[0][0]).hypot(ab[1][1] - ab[0][1])).max(0.01);
        stations.push(stations.last().unwrap() + ds);
    }
    let last = road.len() - 1;
    let limits: Vec<_> = (0..=last).map(|i| {
        let a = road[i.saturating_sub(5)];
        let b = road[i];
        let c = road[(i + 5).min(last)];
        let [ax, az, bx, bz] = [b[0] - a[0], b[1] - a[1], c[0] - b[0], c[1] - b[1]].map(f64::from);
        let curvature = 2. * (ax * bz - az * bx).abs()
            / (ax.hypot(az) * bx.hypot(bz) * (ax + bx).hypot(az + bz)).max(0.001);
        Limit { curvature, lateral: candidate.grip[0], braking: candidate.grip[1] }
    }).collect();
    let caps = flying_braking_ceiling(&stations, &limits);
    let mut speed2 = 1.0_f64;
    let mut estimated = 0.;
    let mut predicted = vec![speed2.sqrt()];
    for i in 1..=last {
        let ds = stations[i] - stations[i - 1];
        let (push, drag) = drive.acceleration(speed2);
        let next = caps[i].min(speed2 + 2. * ds * (push - drag).clamp(0., 7.));
        if let Some([start, finish]) = timed {
            let fraction = (finish.min(i as f32) - start.max((i - 1) as f32)).max(0.);
            estimated += f64::from(fraction) * 2. * ds / (speed2.sqrt() + next.sqrt()).max(0.1);
        }
        speed2 = next;
        predicted.push(speed2.sqrt());
    }
    // The tracker samples a future cap. Shift the physical braking envelope
    // downstream to compensate for part of that preview, using predicted speed.
    for (i, row) in candidate.track.road.iter_mut().enumerate() {
        let station = (stations[i] - preview_s * predicted[i]).max(0.);
        let j = stations.partition_point(|&s| s <= station).saturating_sub(1).min(last - 1);
        let fraction = (station - stations[j]) / (stations[j + 1] - stations[j]);
        let cap = (caps[j] + fraction * (caps[j + 1] - caps[j])).sqrt();
        candidate.pace[i] = (cap / f64::from(row[4])).ln();
        row[4] = cap as f32;
    }
    estimated
}

fn window(distances: &[f64], center: f64, radius: f64) -> impl Iterator<Item = (usize, f64)> + '_ {
    let first = distances.partition_point(|&station| station <= center - radius).max(1);
    distances.iter().enumerate().skip(first).take_while(move |&(_, station)| *station < center + radius)
        .map(move |(i, &station)| {
            let distance = (station - center) / radius;
            (i, (1. - distance * distance).powi(3))
        })
}

fn adjust_pace(pace: &mut [f64], distances: &[f64], center: f64, radius: f64, step: f64) {
    for (i, weight) in window(distances, center, radius) {
        pace[i] = (pace[i] + step * weight).clamp(-1.4, 1.4);
    }
}

fn reversal_centers(road: &[[f32; 5]], distances: &[f64]) -> Vec<f64> {
    let headings: Vec<_> = (0..road.len()).map(|i| {
        let a = road[i.saturating_sub(2)];
        let b = road[(i + 2).min(road.len() - 1)];
        f64::from(b[0] - a[0]).atan2(f64::from(b[1] - a[1]))
    }).collect();
    let mut totals = vec![[0.; 2]];
    for pair in headings.windows(2) {
        let delta = pair[1] - pair[0];
        let turn = delta.sin().atan2(delta.cos());
        let [left, right] = *totals.last().unwrap();
        totals.push([left + turn.max(0.), right + (-turn).max(0.)]);
    }
    let mut ranked: Vec<_> = distances.iter().copied().filter_map(|center| {
        let lo = distances.partition_point(|&s| s < center - 36.);
        let hi = distances.partition_point(|&s| s <= center + 36.) - 1;
        let opposite = (totals[hi][0] - totals[lo][0]).min(totals[hi][1] - totals[lo][1]);
        (opposite >= 0.12).then_some((opposite, center))
    }).collect();
    ranked.sort_unstable_by(|a, b| b.0.total_cmp(&a.0).then_with(|| a.1.total_cmp(&b.1)));
    let mut centers: Vec<f64> = Vec::new();
    for (_, center) in ranked {
        if centers.iter().all(|&saved| (center - saved).abs() >= 46.) {
            centers.push(center);
            if centers.len() == 5 { break; }
        }
    }
    centers
}

fn bridge_line(ribbon: &FlyingRibbon, leader: &Candidate, bounds: &[[f64; 2]], distances: &[f64],
               center: f64, radius: f64) -> Option<Vec<f64>> {
    let road = &leader.track.road;
    let first = distances.partition_point(|&s| s < center - radius).max(3);
    let last = distances.partition_point(|&s| s <= center + radius).saturating_sub(1).min(road.len() - 4);
    if last <= first + 3 { return None; }
    let point = |i: usize| [f64::from(road[i][0]), f64::from(road[i][1])];
    let direction = |a: [f64; 2], b: [f64; 2]| {
        let [x, z] = [b[0] - a[0], b[1] - a[1]];
        [x / x.hypot(z).max(0.001), z / x.hypot(z).max(0.001)]
    };
    let a = point(first);
    let b = point(last);
    let da = direction(point(first - 3), a);
    let db = direction(b, point(last + 3));
    let chord = (b[0] - a[0]).hypot(b[1] - a[1]);
    let span = distances[last] - distances[first];
    let mut offsets = leader.offsets.clone();
    for i in first + 1..last {
        let t = (distances[i] - distances[first]) / span;
        let curve = |k: usize| {
            a[k] + (b[k] - a[k]) * t * t * (3. - 2. * t)
                + chord * t * (1. - t) * ((1. - t) * da[k] - t * db[k])
        };
        let [x, z, nx, nz, _] = ribbon.road[i];
        let side = (curve(0) - x) * nx + (curve(1) - z) * nz;
        // Retain the incoming and outgoing line through the joins.
        let join = (t.min(1. - t) / 0.18).min(1.);
        let weight = join * join * (3. - 2. * join);
        offsets[i] = (offsets[i] + weight * (side - offsets[i])).clamp(bounds[i][0], bounds[i][1]);
    }
    Some(offsets)
}

fn line_repairs(batch: &mut Vec<Candidate>, ribbon: &FlyingRibbon, leader: &Candidate, bounds: &[[f64; 2]],
                distances: &[f64], release: V3) {
    for center in reversal_centers(&leader.track.road, distances) {
        for radius in [36., 55., 75., 100., 130.] {
            let Some(offsets) = bridge_line(ribbon, leader, bounds, distances, center, radius) else { continue; };
            let downstream = distances.partition_point(|&station| station < center);
            let end = distances.partition_point(|&station| station <= center + radius);
            if offsets[downstream..end].iter().zip(&leader.offsets[downstream..end])
                .all(|(new, old)| (new - old).abs() < 0.01) { continue; }
            let speed = f64::from(leader.track.road[end - 1][4]);
            let from = metres_to_phase(distances, center - radius);
            let to = metres_to_phase(distances, center + radius + 0.48 * speed);
            let actions = release_controls(&leader.actions, from, to);
            for blend in [0., 0.65, 1.] {
                let mut pace = leader.pace.clone();
                for (i, weight) in window(distances, center, radius) {
                    pace[i] *= 1. - blend * weight;
                }
                let mut candidate = ribbon.candidate(offsets.clone(), leader.grip, pace, release);
                candidate.actions = actions.clone();
                batch.push(candidate);
            }
        }
    }
}

fn joint_trials(batch: &mut Vec<Candidate>, ribbon: &FlyingRibbon, leader: &Candidate, bounds: &[[f64; 2]],
                distances: &[f64], trace: &[RouteTrace], wave: usize, max_gear: usize, release: V3) -> usize {
    let initial_count = batch.len();
    let finish = (distances.len() - 1) as f32;
    let mut sectors = corner_sectors(trace);
    if !trace.is_empty() {
        let shifts: Vec<_> = trace.windows(2).filter(|pair| pair[0].selected_gear != pair[1].selected_gear)
            .map(|pair| pair[1].command_phase).filter(|&phase| phase > 10. && phase + 12. < finish).collect();
        if let Some(&shift) = shifts.get(wave % shifts.len().max(1)) {
            sectors.insert(0, [shift - 5., shift + 7.]);
        }
    }
    for k in 0..sectors.len().min(7) {
        let [brake_start, brake_end] = sectors[(wave * 5 + k) % sectors.len()];
        let from = (brake_start - 4.).max(2.);
        let to = (brake_end + 9.).min(finish);
        if brake_end - brake_start < 1. || to <= brake_end { continue; }
        let observed_gear = trace.iter().find(|row| row.command_phase >= (brake_start + brake_end) * 0.5)
            .map_or(1, |row| row.selected_gear.clamp(1, max_gear));
        let a = distances[from.floor() as usize];
        let b = distances[to.ceil() as usize];
        let center = (a + b) * 0.5;
        let radius = (b - a) * 0.5;
        let brake_span = brake_end - brake_start;
        for member in 0..36 {
            let variant = member / 6 + wave + k;
            let mode = member % 6;
            let mut offsets = leader.offsets.clone();
            let side = variant % 2;
            let strength = [0.14, 0.22, 0.45][(member / 2 + wave) % 3];
            for (i, weight) in window(distances, center, radius) {
                offsets[i] += strength * weight * (bounds[i][side] - offsets[i]);
            }
            let mut pace = leader.pace.clone();
            adjust_pace(&mut pace, distances, center, radius, [0., 0.08, 0.16][(member / 3 + k) % 3]);
            let action = |start, end, gas, brake, handbrake, steer, clutch, gear| {
                RouteEdit(start, end, gas, brake, handbrake, steer, clutch, 0., gear, None)
            };
            let entry = (brake_start + brake_span * [-0.18, 0.08, 0.32, 0.52][variant % 4]).clamp(from + 0.25, to - 1.);
            let exit = (entry + brake_span * [0.23, 0.48, 0.72][(variant + member / 3) % 3]).clamp(entry + 0.2, to - 0.25);
            let gear = match (variant + mode) % 4 {
                1 => Some(GearRequest::Spatial(observed_gear.saturating_sub(1).max(1) as u8)),
                2 => Some(GearRequest::Spatial(observed_gear as u8)),
                3 => Some(GearRequest::Spatial((observed_gear + 1).min(max_gear) as u8)),
                _ => None,
            };
            if offsets[brake_end.ceil() as usize..to.ceil() as usize].iter()
                .zip(&leader.offsets[brake_end.ceil() as usize..to.ceil() as usize])
                .all(|(new, old)| (new - old).abs() < 0.01) { continue; }
            let mut candidate = ribbon.candidate(offsets, leader.grip, pace, release);
            let edits = match mode {
                0 => vec![action(from, to, 1., 0., false, 0., 0., gear)],
                1 => vec![action(entry, to, -1., 0., false, 0., 0., gear.or(Some(GearRequest::Spatial(observed_gear as u8))))],
                _ => {
                    let pressure = [0.22, 0.42, 0.63, 0.85][(variant + mode) % 4];
                    let handbrake = mode == 5;
                    let stop = if handbrake { exit.min(entry + 1.4) } else { exit };
                    let trail_gas = if mode == 3 { 0.20 } else { 0. };
                    let clutch = if mode == 4 { 0.45 } else { 0. };
                    let trim = if mode == 4 { [-0.025, 0., 0.025][variant % 3] } else { 0. };
                    vec![action(from, entry, 1., 0., false, 0., 0., None),
                         action(entry, stop, trail_gas, pressure, handbrake, trim, clutch, gear),
                         action(stop, to, 1., 0., false, 0., 0., gear)]
                }
            };
            candidate.actions = overlay_route(&release_controls(&leader.actions, from, to), &edits);
            batch.push(candidate);
        }
    }
    batch.len() - initial_count
}

fn join_locations(base: &Track, donor: &Track, distances: &[f64], opening: f32, failure: f32,
                  preview_m: f64, transition_m: f64) -> Vec<f32> {
    let from = phase_to_metres(distances, opening);
    let until = (from + transition_m * 2.0).min(phase_to_metres(distances, failure));
    let heading = |track: &Track, station: usize| {
        let low = station.saturating_sub(3);
        let high = (station + 3).min(track.road.len() - 1);
        let direction = [track.road[high][0] - track.road[low][0], track.road[high][1] - track.road[low][1]];
        let norm = direction[0].hypot(direction[1]).max(0.01);
        direction.map(|axis| axis / norm)
    };
    let mut candidates: Vec<_> = distances.iter().enumerate().skip(opening.ceil() as usize)
        .step_by(3).take_while(|(_, at)| **at + preview_m < until).map(|(i, &at)| {
            let a = base.road[i];
            let b = donor.road[i];
            let position_error = f64::from((a[0] - b[0]).hypot(a[1] - b[1]));
            let [ax, az] = heading(base, i);
            let [bx, bz] = heading(donor, i);
            let heading_error = f64::from((ax - bx).hypot(az - bz));
            let pace_error = f64::from((a[4] - b[4]).abs());
            (i as f32, at, position_error + preview_m * heading_error + 0.48 * pace_error)
        }).collect();
    candidates.sort_unstable_by(|a, b| a.2.total_cmp(&b.2).then(a.0.total_cmp(&b.0)));
    let mut selected = vec![(opening, from)];
    for (phase, at, _) in candidates {
        if selected.iter().any(|(_, other)| (at - other).abs() < preview_m) { continue; }
        selected.push((phase, at));
        if selected.len() == 3 { break; }
    }
    selected.into_iter().map(|(phase, _)| phase).collect()
}

fn compatible_handover(trace: &[RouteTrace], alternate: &[RouteTrace], range: [f32; 2]) -> Option<f32> {
    const PREVIEW_S: f32 = 0.48;
    trace.iter().step_by(12).filter(|row| (range[0]..=range[1]).contains(&row.phase))
        .filter_map(|row| {
            let other = alternate.iter().min_by(|a, b| {
                (a.phase - row.phase).abs().total_cmp(&(b.phase - row.phase).abs())
            })?;
            let position = (row.position[0] - other.position[0]).hypot(row.position[1] - other.position[1]);
            let velocity = (row.velocity[0] - other.velocity[0]).hypot(row.velocity[1] - other.velocity[1]);
            let yaw = (row.yaw_rate - other.yaw_rate).abs();
            let gap = position + velocity * PREVIEW_S + 0.5 * row.speed * yaw * PREVIEW_S * PREVIEW_S;
            gap.is_finite().then_some((row.phase, gap))
        }).min_by(|a, b| a.1.total_cmp(&b.1).then(b.0.total_cmp(&a.0))).map(|row| row.0)
}

fn gate_phases<'a>(road: &'a [[f64; 5]], gate: &'a crate::route_bound::Gate) -> impl Iterator<Item = f32> + 'a {
    road.windows(2).enumerate().filter_map(move |(i, pair)| {
        let point = |r: &[f64; 5]| [r[0] as f32, r[1] as f32];
        gate.crossing(point(&pair[0]), point(&pair[1])).map(|f| i as f32 + f as f32)
    })
}

fn crossing_phases(road: &[[f64; 5]], gate: &crate::route_bound::Gate) -> Option<[f32; 2]> {
    let mut crossings = gate_phases(road, gate);
    Some([crossings.next()?, crossings.next()?])
}

fn approach_energy_loss(trace: &[RouteTrace], crossing: f32) -> Option<&[RouteTrace]> {
    trace.windows(32).take_while(|rows| rows[31].phase < crossing)
        .filter_map(|rows| {
            let first = &rows[0];
            let exit = &rows[31];
            let turning = rows.iter().any(|row| row.speed * row.yaw_rate.abs() > 2.);
            let energy = first.speed.powi(2) - exit.speed.powi(2);
            (turning && energy > 0.).then_some((rows, energy))
        }).max_by(|a, b| a.1.total_cmp(&b.1)).map(|(rows, _)| rows)
}

pub(super) fn energy_shortfall(rows: &[RouteTrace], drive: &Drive, gravity: f64) -> Option<f64> {
    let first = rows.first()?;
    let last = rows.last()?;
    let speed = f64::from(first.speed + last.speed) * 0.5;
    let distance = speed * STEP * (rows.len() - 1) as f64;
    let pull = drive.wheel_torque(speed, first.gear) / drive.mass_radius;
    if pull <= 0. { return None; }
    let drag = drive.rolling + drive.aero * speed * speed;
    let elevation = f64::from(last.elevation - first.elevation);
    let lost = 2. * ((pull - drag) * distance - gravity * elevation)
        - f64::from(last.speed.powi(2) - first.speed.powi(2));
    (lost > 0.).then_some(lost)
}

fn powered_corner_loss<'a>(trace: &'a [RouteTrace], crossing: f32, drive: &Drive, gravity: f64) -> Option<&'a [RouteTrace]> {
    trace.windows(32).take_while(|rows| rows[31].phase < crossing).filter_map(|rows| {
        let first = &rows[0];
        if rows.iter().any(|row| row.gas_command < 0.9 || row.brake_command > 0.03 || row.handbrake
            || row.gear != first.gear || row.selected_gear != first.gear)
            || !rows.iter().any(|row| row.speed * row.yaw_rate.abs() > 2.) { return None; }
        energy_shortfall(rows, drive, gravity).map(|lost| (rows, lost))
    }).max_by(|a, b| a.1.total_cmp(&b.1)).map(|row| row.0)
}

fn timed_power_losses<'a>(trace: &'a [RouteTrace], crossing: f32, drive: &Drive, gravity: f64,
                          distances: &[f64], braking: f64) -> Vec<&'a [RouteTrace]> {
    let mut events: Vec<_> = trace.windows(24).filter_map(|rows| {
        let first = &rows[0];
        if first.command_phase < crossing || first.speed < 8.
            || rows.iter().any(|row| row.brake_command > 0.03 || row.handbrake || row.edge_speed > 0.03
                || row.clutch_command > 0.05 || row.gear != first.gear || row.selected_gear != first.gear)
            || !rows.iter().any(|row| row.speed * row.yaw_rate.abs() > 1.5) { return None; }
        let lift = rows.iter().map(|row| (1. - row.gas_command).max(0.)).sum::<f32>() / rows.len() as f32;
        if lift < 0.08 { return None; }
        let speed = f64::from(first.speed);
        let start = phase_to_metres(distances, first.command_phase);
        let end = phase_to_metres(distances, rows.last()?.phase);
        let reach = (0.48 * speed + speed * speed / (3. * braking.max(1.))).max(20.);
        energy_shortfall(rows, drive, gravity).map(|lost| (rows, lost * f64::from(lift), [start - reach, end + reach]))
    }).collect();
    events.sort_by(|a, b| b.1.total_cmp(&a.1));
    let mut selected: Vec<(&[RouteTrace], [f64; 2])> = Vec::new();
    for (rows, _, [start, end]) in events {
        if selected.iter().any(|&(_, [left, right])| start < right && left < end) { continue; }
        selected.push((rows, [start, end]));
        if selected.len() == 3 { break; }
    }
    selected.into_iter().map(|(rows, _)| rows).collect()
}

fn approach_energy_gate(road: &[[f64; 5]], gates: &[crate::route_bound::Gate], trace: &[RouteTrace],
                        start: usize, crossing: f32) -> Option<usize> {
    let end = approach_energy_loss(trace, crossing)?.last()?.phase;
    gates[..start].iter().position(|gate| gate_phases(road, gate).next()
        .is_some_and(|phase| phase >= end && phase < crossing))
}

fn rejoin_opening_exit(ribbon: &FlyingRibbon, exit: &OpeningExit, continuation: &Candidate, distances: &[f64],
                       crossing: f32, braking: f64, release: V3, scale: f64) -> Option<Candidate> {
    let base = &exit.candidate;
    let speed = f64::from(exit.speed);
    let length = scale * (0.48 * speed + speed * speed / (4. * braking.max(1.)));
    if phase_to_metres(distances, exit.phase) + length >= phase_to_metres(distances, crossing) { return None; }
    let (track, actions) = join_timed_suffix((&base.track, &base.actions),
        (&continuation.track, &continuation.actions), distances, exit.phase, length)?;
    let changed = &track.road[exit.phase.ceil() as usize..crossing.ceil() as usize];
    if changed.iter().zip(&base.track.road[exit.phase.ceil() as usize..])
        .all(|(new, old)| new[..2] == old[..2]) { return None; }
    Some(ribbon.adopt_policy(track, actions, base.grip, release))
}

fn transfer_run_up(ribbon: &FlyingRibbon, leader: &Candidate, bounds: &[[f64; 2]], distances: &[f64],
                   crossings: [f32; 2], release: V3, strength: f64) -> Candidate {
    let [start, finish] = crossings;
    let period = finish - start;
    let end_m = phase_to_metres(distances, start);
    let mut offsets = leader.offsets.clone();
    let mut caps: Vec<_> = leader.track.road.iter().map(|r| f64::from(r[4])).collect();
    for i in 1..start.floor() as usize {
        let mapped = i as f32 + period;
        let guess = mapped.floor() as usize;
        let [x, z, nx, nz, _] = ribbon.road[i];
        let project = |j: usize| {
            let [ax, az, ..] = ribbon.road[j];
            let [bx, bz, ..] = ribbon.road[j + 1];
            let (dx, dz) = (bx - ax, bz - az);
            let t = (((x - ax) * dx + (z - az) * dz) / (dx * dx + dz * dz).max(0.001)).clamp(0., 1.);
            ((x - ax - t * dx).hypot(z - az - t * dz), t)
        };
        let last = ribbon.road.len() - 2;
        let (j, _, t) = (guess.saturating_sub(7)..=(guess + 7).min(last))
            .map(|j| { let (error, t) = project(j); (j, error, t) })
            .min_by(|a, b| a.1.total_cmp(&b.1)).unwrap();
        let [ax, az, _, _, speed] = leader.track.road[j].map(f64::from);
        let [bx, bz, _, _, next_speed] = leader.track.road[j + 1].map(f64::from);
        let side = (ax + t * (bx - ax) - x) * nx + (az + t * (bz - az) - z) * nz;
        let ramp = (distances[i].min(end_m - distances[i]) / 55.).clamp(0., 1.);
        let mix = strength * ramp * ramp * (3. - 2. * ramp);
        offsets[i] = (offsets[i] + mix * (side - offsets[i])).clamp(bounds[i][0], bounds[i][1]);
        caps[i] += mix * (speed + t * (next_speed - speed) - caps[i]);
    }
    let mut candidate = ribbon.candidate(offsets, leader.grip, leader.pace.clone(), release);
    for (i, (row, cap)) in candidate.track.road.iter_mut().zip(caps).enumerate() {
        candidate.pace[i] += (cap / f64::from(row[4])).ln();
        row[4] = cap as f32;
    }
    let lo = metres_to_phase(distances, 55.);
    let hi = metres_to_phase(distances, end_m - 55.);
    let transferred: Vec<_> = leader.actions.iter().filter_map(|edit| {
        if matches!(edit.8, Some(GearRequest::Timed { .. })) { return None; }
        let mut edit = *edit;
        edit.0 = (edit.0 - period).max(lo);
        edit.1 = (edit.1 - period).min(hi);
        (edit.1 > edit.0).then_some(edit)
    }).collect();
    candidate.actions = overlay_route(&leader.actions, &transferred);
    candidate
}

fn solve_braking_continuation(ribbon: &FlyingRibbon, leader: &Candidate, bounds: &[[f64; 2]],
                              distances: &[f64], first: usize, last: usize) -> Vec<f64> {
    let span = first..=last;
    let sections = &ribbon.road[span.clone()];
    let mut limits = bounds[span.clone()].to_vec();
    let count = limits.len();
    // Keep the position and the incoming and outgoing secants at both joins.
    for i in [0, 1, count - 2, count - 1] {
        let offset = leader.offsets[first + i];
        limits[i] = [offset, offset];
    }
    let mut line = multiscale_offsets(sections, &limits, 0., 4);
    // Minimize the change of the world-space tangent per metre. The fine solve
    // sees every cross-section and does not interpret uneven spacing as a turn.
    let steps: Vec<_> = distances[span.clone()].windows(2)
        .map(|pair| (pair[1] - pair[0]).max(0.01)).collect();
    let terms: Vec<_> = steps.windows(2).map(|pair| {
        let [a, b] = [pair[0], pair[1]];
        let scale = (0.5 * (a + b)).sqrt().recip();
        [scale / a, -scale * (1. / a + 1. / b), scale / b]
    }).collect();
    let point = |i: usize, offset: f64| {
        let [x, z, nx, nz, _] = sections[i];
        [x + offset * nx, z + offset * nz]
    };
    let mut points: Vec<_> = line.iter().enumerate().map(|(i, &offset)| point(i, offset)).collect();
    for pass in 0..120 {
        for j in 2..count - 2 {
            let i = if pass % 2 == 0 { j } else { count - 1 - j };
            let [_, _, nx, nz, _] = sections[i];
            let mut gradient = 0.;
            let mut diagonal = 0.;
            for k in i - 2..=i {
                let weights = terms[k];
                let a = weights[i - k];
                let bend = weights.iter().zip(&points[k..k + 3])
                    .map(|(&w, &[x, z])| w * (nx * x + nz * z)).sum::<f64>();
                gradient += a * bend;
                diagonal += a * a * (nx * nx + nz * nz);
            }
            let [lo, hi] = limits[i];
            line[i] = (line[i] - gradient / diagonal.max(1e-12)).clamp(lo, hi);
            points[i] = point(i, line[i]);
        }
    }
    let mut offsets = leader.offsets.clone();
    offsets[span].copy_from_slice(&line);
    offsets
}

fn replan_braking(batch: &mut Vec<Candidate>, ribbon: &FlyingRibbon, leader: &Candidate,
                  bounds: &[[f64; 2]], distances: &[f64], trace: &[RouteTrace], short: bool,
                  release: V3, braking: f64, before_gate: Option<f32>) -> usize {
    let initial = batch.len();
    let active = |row: &RouteTrace| row.speed > 5. && !row.handbrake
        && (row.brake_command > 0.03 || before_gate.is_some() && row.speed > 8. && row.gas_command < 0.92);
    let mut zones: Vec<_> = trace.chunk_by(|a, b| active(a) == active(b)).filter(|run| {
        run.len() >= 2 && active(&run[0]) && (run.len() <= 13) == short
            && before_gate.is_none_or(|gate| run[0].command_phase < gate)
    }).collect();
    let effort = |run: &[RouteTrace]| run.iter().map(|row| {
        let lift = before_gate.map_or(0., |_| 0.25 * (1. - row.gas_command).max(0.));
        row.speed * (row.brake_command + lift) * (1. - row.edge_speed.clamp(0., 1.))
    }).sum::<f32>();
    zones.sort_by(|a, b| effort(b).total_cmp(&effort(a)));
    for run in zones.into_iter().take(5) {
        let [start, end] = [run[0].command_phase, run.last().unwrap().phase];
        let speed = f64::from(run[0].speed);
        let entry = phase_to_metres(distances, start);
        let old_release = phase_to_metres(distances, end);
        let horizon = speed * 0.55 + speed * speed / (2. * braking.max(1.));
        let pressure = run.iter().map(|row| row.brake_command).sum::<f32>() / run.len() as f32;
        // The trace locates the intervention. The previous policy's steering
        // and yaw do not describe the geometry of the next continuation.
        let mut previous_span = None;
        for (approach, continuation) in [(0.35, 1.), (0.55, 1.6), (0.8, 2.4)] {
            let first = distances.partition_point(|&s| s <= entry - approach * horizon).saturating_sub(1);
            let last = distances.partition_point(|&s| s < old_release + continuation * horizon).min(distances.len() - 1);
            let later = end.ceil() as usize;
            if last <= later + 2 || last <= first + 4 || previous_span == Some([first, last]) { continue; }
            previous_span = Some([first, last]);
            let offsets = solve_braking_continuation(ribbon, leader, bounds, distances, first, last);
            if offsets[later..last].iter().zip(&leader.offsets[later..last])
                .all(|(a, b)| (a - b).abs() < 0.01) { continue; }
            let mut base = ribbon.candidate(offsets, leader.grip, vec![0.; distances.len()], release);
            let cap_transition = speed * 0.45;
            for (i, (row, old)) in base.track.road.iter_mut().zip(&leader.track.road).enumerate() {
                let edge = (distances[i] - distances[first]).min(distances[last] - distances[i]);
                let t = (edge / cap_transition).clamp(0., 1.);
                if t == 0. {
                    *row = *old;
                    base.track.edges[i] = leader.track.edges[i];
                    base.pace[i] = leader.pace[i];
                } else {
                    let blend = (t * t * (3. - 2. * t)) as f32;
                    let cap = old[4] + blend * (row[4] - old[4]);
                    base.pace[i] = f64::from(cap / row[4]).ln();
                    row[4] = cap;
                }
            }
            let from = first as f32;
            let exit_phase = last as f32;
            let inherited = release_controls(&leader.actions, from, exit_phase);
            let stability = crate::fleet::Stability { onset_deg: 3., full_deg: 9., steering: 0.45, throttle_cut: 0.7 };
            let feedback = RouteEdit(from, exit_phase, -1., 0., false, 0., 0., 0., None, Some(stability.into()));
            for brake in [None, Some(0.25), Some(0.50)] {
                let mut candidate = base.clone();
                let pedals = if let Some(delay) = brake {
                    let brake_at = start + (end - start) * delay;
                    let force = (pressure * (1. + delay)).min(1.);
                    overlay_route(&[feedback], &[RouteEdit(brake_at, end, 0., force, false, 0., 0., 0., None, None)])
                } else {
                    vec![RouteEdit(from, exit_phase, 1., 0., false, 0., 0., 0., None, Some(stability.into()))]
                };
                candidate.actions = overlay_route(&inherited, &pedals);
                batch.push(candidate);
            }
        }
    }
    batch.len() - initial
}

fn short_lift_trials(batch: &mut Vec<Candidate>, ribbon: &FlyingRibbon, leader: &Candidate, bounds: &[[f64; 2]],
                     distances: &[f64], trace: &[RouteTrace], scene: &Scene) -> usize {
    let braking = f64::from(scene.long_grip * scene.chassis.gravity[1].abs() / scene.chassis.mass);
    replan_braking(batch, ribbon, leader, bounds, distances, trace, true, scene.initial.position, braking, None)
}

fn approach_shift_trials(batch: &mut Vec<Candidate>, leader: &Candidate, trace: &[RouteTrace], crossing: f32) -> usize {
    let initial = batch.len();
    let runs: Vec<_> = trace.chunk_by(|a, b| a.selected_gear == b.selected_gear).collect();
    for triplet in runs.windows(3) {
        let [before, shifted, after] = [triplet[0], triplet[1], triplet[2]];
        let gear = before[0].selected_gear;
        let first = shifted[0].command_phase;
        let last = after[0].command_phase;
        if gear == 0 || gear != after[0].selected_gear || last >= crossing || last <= first
            || shifted.len() as f64 * STEP > 2.5 {
            continue;
        }
        let from = before[before.len().saturating_sub(8)].command_phase;
        for extension in [0., 0.25, 0.50] {
            let to = (last + extension * (last - first)).min(crossing);
            let mut candidate = leader.clone();
            candidate.actions = overlay_shift(&leader.actions, from, to, gear as u8);
            batch.push(candidate);
        }
        if batch.len() - initial == 6 { break; }
    }
    let upshifts = runs.windows(2).rev().filter(|pair| {
        let [before, after] = [pair[0], pair[1]];
        before[0].selected_gear > 0 && after[0].selected_gear > before[0].selected_gear
            && after[0].command_phase < crossing && before.len() >= 18 && after.len() >= 18
    });
    for pair in upshifts.take(2) {
        let [before, after] = [pair[0], pair[1]];
        let entry = before[before.len() - 8].command_phase;
        let exit = after[7].command_phase.min(crossing);
        for span in [18, 36, 54] {
            let lead = &before[before.len().saturating_sub(span)..];
            let follow = &after[..after.len().min(span)];
            if lead.iter().chain(follow).any(|row| row.brake_command > 0.03) { continue; }
            for (from, to, gear) in [(lead[0].command_phase, exit, after[0].selected_gear),
                (entry, follow.last().unwrap().command_phase.min(crossing), before[0].selected_gear)]
            {
                if to <= from { continue; }
                let mut candidate = leader.clone();
                candidate.actions = overlay_shift(&leader.actions, from, to, gear as u8);
                batch.push(candidate);
            }
        }
    }
    batch.len() - initial
}

fn smooth_power_line(batch: &mut Vec<Candidate>, ribbon: &FlyingRibbon, leader: &Candidate,
                         bounds: &[[f64; 2]], distances: &[f64], loss: &[RouteTrace],
                         braking: f64, release: V3, scale: f64) -> usize {
    let first = &loss[0];
    let last = loss.last().unwrap();
    let entry = phase_to_metres(distances, first.command_phase);
    let exit = phase_to_metres(distances, last.phase);
    let speed = f64::from(first.speed);
    let horizon = scale * (0.48 * speed + speed * speed / (3. * braking.max(1.))).max(20.);
    let slip = loss.iter().map(|row| {
        let [fx, fz] = row.forward;
        let [vx, vz] = row.velocity;
        (vx * fz - vz * fx).atan2((vx * fx + vz * fz).max(1.)).abs().to_degrees()
    }).sum::<f32>() / loss.len() as f32;
    let onset = slip.clamp(3., 10.);
    let inside = usize::from(loss.iter().map(|row| row.steer).sum::<f32>() > 0.);
    let widths: &[f64] = if scale == 1. { &[0.] } else { &[0., 0.30, 0.65, 0.92] };
    let throttle_cuts: &[f32] = if scale > 1. { &[0.10, 0.25, 0.55] } else { &[0.25, 0.55] };
    let initial = batch.len();
    for center_shift in [-0.28, 0., 0.28] {
        let center = (entry + exit) * 0.5 + center_shift * horizon;
        for radius in [0.85 * horizon, 1.3 * horizon] {
            let Some(offsets) = bridge_line(ribbon, leader, bounds, distances, center, radius) else { continue; };
            let from = metres_to_phase(distances, center - radius);
            let to = metres_to_phase(distances, center + radius);
            let downstream = last.phase.floor() as usize;
            let end = to.ceil() as usize;
            if downstream >= end { continue; }
            let inherited = release_controls(&leader.actions, from, to);
            for &width in widths {
                let mut line = offsets.clone();
                if width > 0. {
                    for (at, span, side) in [(-0.52, 0.44, 1 - inside), (-0.04, 0.32, inside), (0.49, 0.43, 1 - inside)] {
                        for (i, blend) in window(distances, center + at * radius, span * radius) {
                            line[i] += width * blend * (bounds[i][side] - line[i]);
                        }
                    }
                }
                if line[downstream..end].iter().zip(&leader.offsets[downstream..end])
                    .all(|(a, b)| (a - b).abs() < 0.01) { continue; }
                let base = ribbon.candidate(line, leader.grip, leader.pace.clone(), release);
                for &cut in throttle_cuts {
                    let policy = crate::fleet::Stability { onset_deg: onset, full_deg: onset + 8., steering: 0.5, throttle_cut: cut };
                    let mut candidate = base.clone();
                    candidate.actions = overlay_route(&inherited, &[
                        RouteEdit(from, to, 1., 0., false, 0., 0., 0., None, Some(policy.into())),
                    ]);
                    batch.push(candidate);
                }
            }
        }
    }
    batch.len() - initial
}

fn start_line_trials(batch: &mut Vec<Candidate>, ribbon: &FlyingRibbon, leader: &Candidate,
                     bounds: &[[f64; 2]], distances: &[f64], crossing: f32,
                     speed: f64, braking: f64, release: V3) -> usize {
    let initial = batch.len();
    let centre = phase_to_metres(distances, crossing);
    let preview = (speed * 0.48).max(8.);
    let stop = speed * speed / (2. * braking.max(1.));
    for centre_offset in [-preview, 0., preview] {
        for radius in [preview * 1.5, preview + stop * 0.2, preview + stop * 0.4] {
            let middle = centre + centre_offset;
            let Some(offsets) = bridge_line(ribbon, leader, bounds, distances, middle, radius)
                else { continue; };
            let from_m = (middle - radius - preview).max(0.);
            let to_m = (middle + radius).max(centre + preview + stop);
            let from = metres_to_phase(distances, from_m);
            let to = metres_to_phase(distances, to_m);
            let after_crossing = crossing.ceil() as usize;
            if to <= crossing || offsets[after_crossing..=to.ceil() as usize].iter()
                .zip(&leader.offsets[after_crossing..]).all(|(new, old)| (new - old).abs() < 0.01) { continue; }
            let mut candidate = ribbon.candidate(offsets, leader.grip, leader.pace.clone(), release);
            for (i, ((row, pace), original)) in candidate.track.road.iter_mut().zip(&mut candidate.pace)
                .zip(&leader.track.road).enumerate() {
                let blend = ((distances[i] - from_m).min(to_m - distances[i]) / preview).clamp(0., 1.);
                let cap = f64::from(original[4]) + blend * f64::from(row[4] - original[4]);
                *pace += (cap / f64::from(row[4])).ln();
                row[4] = cap as f32;
            }
            let base_actions = release_controls(&leader.actions, from, to);
            let slip_control = crate::fleet::Stability {
                onset_deg: 3.5, full_deg: 10., steering: 0.45, throttle_cut: 0.8,
            };
            for open_until in [from, crossing, metres_to_phase(distances, centre + preview)]
                .into_iter().filter(|&phase| phase < to)
            {
                let mut trial = candidate.clone();
                let power = (open_until > from).then_some(RouteEdit(from, open_until, 1., 0., false,
                    0., 0., 0., None, Some(slip_control.into())));
                let settle = RouteEdit(open_until, to, -1., 0., false, 0., 0., 0., None, Some(slip_control.into()));
                let edits: Vec<_> = power.into_iter().chain([settle]).collect();
                trial.actions = overlay_route(&base_actions, &edits);
                batch.push(trial);
            }
        }
    }
    batch.len() - initial
}

fn driven_line_trials(batch: &mut Vec<Candidate>, ribbon: &FlyingRibbon, leader: &Candidate,
                      bounds: &[[f64; 2]], distances: &[f64], trace: &[RouteTrace], release: V3, braking: f64) -> usize {
    let Some(mut previous) = trace.first() else { return 0; };
    let mut sampled = vec![None; distances.len()];
    let mut next = previous.phase.ceil() as usize;
    for row in &trace[1..] {
        if row.phase <= previous.phase { continue; }
        while next < sampled.len() && next as f32 <= row.phase {
            let blend = f64::from((next as f32 - previous.phase) / (row.phase - previous.phase));
            let x = f64::from(previous.position[0]) + blend * f64::from(row.position[0] - previous.position[0]);
            let z = f64::from(previous.position[1]) + blend * f64::from(row.position[1] - previous.position[1]);
            let [target_x, target_z, ..] = leader.track.road[next].map(f64::from);
            let [_, _, nx, nz, _] = ribbon.road[next];
            sampled[next] = Some([(target_x - x) * nx + (target_z - z) * nz, f64::from(row.speed)]);
            next += 1;
        }
        previous = row;
    }
    let residuals: Vec<_> = distances.iter().map(|&center| {
        let a = distances.partition_point(|&station| station < center - 6.);
        let b = distances.partition_point(|&station| station <= center + 6.);
        let (sum, count) = sampled[a..b].iter().flatten().fold((0., 0), |(sum, count), [value, _]| (sum + value, count + 1));
        sum / f64::from(count.max(1))
    }).collect();
    let mut ranked: Vec<_> = sampled.iter().zip(&residuals).enumerate().filter_map(|(index, (point, &error))| {
        let [_, speed] = (*point)?;
        (error.abs() > 0.25 && speed > 8.).then_some((index, error.abs() * speed, speed))
    }).collect();
    ranked.sort_by(|a, b| b.1.total_cmp(&a.1));
    let initial = batch.len();
    let mut tested: Vec<f64> = Vec::new();
    for (index, _, speed) in ranked {
        let radius = 8. + 0.45 * speed + speed * speed / (5. * braking.max(1.));
        let center = distances[index] + 0.25 * radius;
        if tested.iter().any(|&old| (old - center).abs() < radius) { continue; }
        let from = metres_to_phase(distances, center - radius);
        let to = metres_to_phase(distances, center + radius);
        for strength in [-0.48, 0.38, 0.70] {
            let mut offsets = leader.offsets.clone();
            for (i, weight) in window(distances, center, radius) {
                offsets[i] = (offsets[i] + strength * weight * residuals[i]).clamp(bounds[i][0], bounds[i][1]);
            }
            if offsets[index..to.ceil() as usize].iter().zip(&leader.offsets[index..to.ceil() as usize])
                .all(|(a, b)| (a - b).abs() < 0.01) { continue; }
            let mut candidate = ribbon.candidate(offsets, leader.grip, leader.pace.clone(), release);
            candidate.actions = release_controls(&leader.actions, from, to);
            batch.push(candidate);
        }
        tested.push(center);
        if tested.len() == 6 { break; }
    }
    batch.len() - initial
}

fn steering_authority_trials(batch: &mut Vec<Candidate>, ribbon: &FlyingRibbon, leader: &Candidate,
                            bounds: &[[f64; 2]], distances: &[f64], trace: &[RouteTrace],
                            scene: &Scene, braking: f64, drive: Option<&Drive>) -> (usize, usize) {
    let wheelbase = (ribbon.wheels.iter().map(|w| w[0]).fold(0., f64::max)
        - ribbon.wheels.iter().map(|w| w[0]).fold(0., f64::min)) as f32;
    let limit = |row: &RouteTrace| crate::fleet::steering_feedback_limit(wheelbase, row.speed);
    let full_power = |phase: f32| leader.actions.iter().any(|edit| edit.0 <= phase && phase < edit.1
        && edit.2 >= 0.99 && edit.3 == 0. && edit.9.is_some());
    let clipped_side = |row: &RouteTrace| {
        let power_reduced = row.gas_command < 0.98 && row.brake_command <= 0.03
            && row.edge_speed < 0.02 && full_power(row.command_phase);
        if row.speed > 12. && row.edge_steer.abs() < 0.02 && (row.steer.abs() >= limit(row) - 0.002 || power_reduced) {
            Some(usize::from(row.steer.is_sign_positive()))
        } else { None }
    };
    let mut zones: Vec<_> = trace.chunk_by(|a, b| clipped_side(a) == clipped_side(b))
        .filter(|zone| zone.len() >= 10 && clipped_side(&zone[0]).is_some()).collect();
    zones.sort_unstable_by(|a, b| (b.len() as f32 * b[0].speed).total_cmp(&(a.len() as f32 * a[0].speed)));
    let initial = batch.len();
    let mut turn_in_trials = 0;
    let mut sampled = Vec::new();
    for run in zones {
        let first = &run[0];
        let speed = f64::from(first.speed);
        let entrance = phase_to_metres(distances, first.command_phase);
        let exit = phase_to_metres(distances, run.last().unwrap().phase);
        let preview = speed * 0.48;
        let before = (entrance - preview - speed * speed / (4. * braking.max(1.))).max(0.);
        let after = (exit + preview).min(*distances.last().unwrap());
        if exit <= entrance || sampled.iter().any(|&point: &f64| (point - entrance).abs() < preview) { continue; }
        let from = metres_to_phase(distances, before);
        let through = metres_to_phase(distances, exit);
        let to = metres_to_phase(distances, after);
        if to <= through || first.command_phase >= through { continue; }
        let side = clipped_side(first).unwrap();
        let lock = scene.steering.high + (scene.steering.low - scene.steering.high) * scene.steering.fraction(first.speed);
        let trim = first.steer.signum() * limit(first) / lock.max(0.12);
        let reserve = (1. - trim.abs()).max(0.);
        let rotation = run.iter().map(|row| f64::from(row.yaw_rate)).sum::<f64>().abs() * STEP;
        let pressure = run.iter().map(|row| row.brake_command).sum::<f32>() / run.len() as f32;
        let slip = run.iter().map(|row| {
            let [fx, fz] = row.forward;
            let [vx, vz] = row.velocity;
            (vx * fz - vz * fx).atan2((vx * fx + vz * fz).max(1.)).abs().to_degrees()
        }).sum::<f32>() / run.len() as f32;
        let onset = slip.clamp(3.5, 10.);
        for target in [side, 1 - side] {
            let mut offsets = leader.offsets.clone();
            let center = (entrance + exit) * 0.5;
            let radius = (after - center).min(center - before);
            for (i, weight) in window(distances, center, radius) {
                offsets[i] += 0.40 * weight * (bounds[i][target] - offsets[i]);
            }
            let downstream = through.ceil() as usize;
            if offsets[downstream..=to.ceil() as usize].iter().zip(&leader.offsets[downstream..])
                .all(|(new, old)| (new - old).abs() < 0.01) { continue; }
            let reference = ribbon.candidate(offsets, leader.grip, leader.pace.clone(), scene.initial.position);
            let inherited = release_controls(&leader.actions, from, to);
            for (gas, strength, onset_deg, throttle_cut) in [
                (0.78, 0.24, 3.5, 0.75), (1., 0.40, onset, 0.50), (1., 0.68, onset + 1.5, 0.28),
            ] {
                let stability = crate::fleet::Stability { onset_deg, full_deg: onset_deg + 7.5,
                    steering: 0.55, throttle_cut };
                let mut trial = reference.clone();
                let lead = (from < first.command_phase && full_power(from) && full_power(first.command_phase))
                    .then_some(RouteEdit(from, first.command_phase, 1., 0., false, 0., 0., 0., None, Some(stability.into())));
                let commands: Vec<_> = lead.into_iter().chain([
                    RouteEdit(first.command_phase, through, gas, 0., false, strength * trim, 0., 0., None, Some(stability.into())),
                    RouteEdit(through, to, -1., 0., false, 0., 0., 0., None, Some(stability.into())),
                ]).collect();
                trial.actions = overlay_route(&inherited, &commands);
                batch.push(trial);
            }
            if rotation >= 0.30 && reserve > 0.20 {
                let apex_speed = f64::from(run.iter().map(|row| row.speed).fold(f32::INFINITY, f32::min));
                let gear = drive.and_then(|drive| {
                    (1..=drive.ratios.len()).map(|gear| (gear, drive.wheel_torque(apex_speed, gear)))
                        .filter(|&(_, torque)| torque > 0.)
                        .max_by(|a, b| a.1.total_cmp(&b.1))
                        .map(|(gear, _)| GearRequest::Spatial(gear as u8))
                });
                let variants = [(0.55, 0.64, 0.55, None), (0.86, 0.40, 0., None), (0.74, 0.84, 0., gear)];
                for (authority, duration, trail_scale, gear) in variants.into_iter().take(if gear.is_some() { 3 } else { 2 }) {
                    let trail = (pressure * trail_scale).min(0.40);
                    let gas = if trail > 0.03 { 0. } else { 1. };
                    let stability = crate::fleet::Stability { onset_deg: onset + 2., full_deg: onset + 13.,
                        steering: 0.72, throttle_cut: 0.32 };
                    let compact = gear.and_then(|_| {
                        let mut offsets = bridge_line(ribbon, leader, bounds, distances,
                            (before + after) * 0.5, (after - before) * 0.5)?;
                        for (i, weight) in window(distances, center + 0.12 * radius, 0.8 * radius) {
                            offsets[i] += 0.32 * weight * (bounds[i][side] - offsets[i]);
                        }
                        if offsets[downstream..=to.ceil() as usize].iter().zip(&leader.offsets[downstream..])
                            .all(|(new, old)| (new - old).abs() < 0.01) { return None; }
                        let candidate = ribbon.candidate(offsets, leader.grip, leader.pace.clone(), scene.initial.position);
                        let length = |track: &Track| track.road[from.floor() as usize..=to.ceil() as usize].windows(2)
                            .map(|pair| (pair[1][0] - pair[0][0]).hypot(pair[1][1] - pair[0][1])).sum::<f32>();
                        let ratio = length(&candidate.track) / length(&reference.track).max(0.1);
                        (ratio < 1.).then_some((candidate, duration * ratio.max(0.65)))
                    });
                    for (mut trial, duration) in std::iter::once((reference.clone(), duration)).chain(compact) {
                        let pulse_end = first.command_phase + duration * (through - first.command_phase);
                        let lead = gear.filter(|_| from < first.command_phase).map(|gear| {
                            RouteEdit(from, first.command_phase, -1., 0., false, 0., 0., 0., Some(gear), None)
                        });
                        let commands: Vec<_> = lead.into_iter().chain([
                            RouteEdit(first.command_phase, pulse_end, gas, trail, false,
                                authority * reserve * first.steer.signum(), 0., 0., gear, Some(stability.into())),
                            RouteEdit(pulse_end, through, 1., 0., false, 0.26 * trim, 0., 0., gear, Some(stability.into())),
                            RouteEdit(through, to, -1., 0., false, 0., 0., 0., None, Some(stability.into())),
                        ]).collect();
                        trial.actions = overlay_route(&inherited, &commands);
                        batch.push(trial);
                        turn_in_trials += 1;
                    }
                }
            }
        }
        sampled.push(entrance);
        if sampled.len() == 4 { break; }
    }
    (batch.len() - initial, turn_in_trials)
}

fn braking_trials(batch: &mut Vec<Candidate>, ribbon: &FlyingRibbon, leader: &Candidate, bounds: &[[f64; 2]],
                  distances: &[f64], trace: &[RouteTrace], scene: &Scene) -> usize {
    let braking = f64::from(scene.long_grip * scene.chassis.gravity[1].abs() / scene.chassis.mass);
    replan_braking(batch, ribbon, leader, bounds, distances, trace, false, scene.initial.position, braking, None)
}

fn cap_braking_gap(leader: &Candidate, row: &RouteTrace) -> Option<f32> {
    if row.speed <= 8. || row.brake_command <= 0.03 || row.edge_speed > 0.03 || row.handbrake
        || leader.actions.iter().any(|edit| edit.0 <= row.command_phase && row.command_phase < edit.1 && edit.3 > 0.)
    {
        return None;
    }
    let road = &leader.track.road;
    let ahead = (row.command_phase + (0.11 * row.speed).max(1.)).clamp(0., (road.len() - 1) as f32);
    let i = ahead as usize;
    let cap = road[i][4] + ahead.fract() * (road[(i + 1).min(road.len() - 1)][4] - road[i][4]);
    Some((row.speed - cap) * row.brake_command)
}

#[derive(Clone, Copy)]
struct PaceWindow {
    start_m: f64,
    loss_m: f64,
    end_m: f64,
    preview_m: f64,
}

fn pace_loss_windows(trace: &[RouteTrace], distances: &[f64], crossing: f32, braking: f64) -> Vec<PaceWindow> {
    let timed = phase_to_metres(distances, crossing);
    let finish = *distances.last().unwrap();
    let mut ranked: Vec<_> = trace.windows(24).filter_map(|rows| {
        let sample = &rows[0];
        if sample.command_phase < crossing || sample.speed < 8. { return None; }
        let loss: f32 = rows.iter().filter(|row| !row.handbrake && row.clutch_command < 0.05
            && row.selected_gear == row.gear).map(|row| {
            row.speed * (row.brake_command + (1. - row.gas_command).max(0.))
        }).sum();
        if loss < 24. * sample.speed * 0.12 { return None; }
        let loss_m = phase_to_metres(distances, rows[rows.len() / 2].command_phase);
        let speed = f64::from(sample.speed);
        let preview_m = (0.48 * speed).max(8.);
        let reach = preview_m + speed * speed / (2. * braking.max(1.));
        let start_m = (loss_m - 1.15 * reach).max(timed + preview_m);
        let end_m = (loss_m + 1.8 * reach).min(finish);
        (start_m + preview_m < loss_m && loss_m + preview_m < end_m)
            .then_some((loss, PaceWindow { start_m, loss_m, end_m, preview_m }))
    }).collect();
    ranked.sort_unstable_by(|a, b| b.0.total_cmp(&a.0));
    let mut windows: Vec<PaceWindow> = Vec::new();
    for (_, window) in ranked {
        if windows.iter().any(|other| window.loss_m > other.start_m && window.loss_m < other.end_m
            || other.loss_m > window.start_m && other.loss_m < window.end_m) { continue; }
        windows.push(window);
        if windows.len() == 4 { break; }
    }
    windows
}

fn regenerate_pace_window(ribbon: &FlyingRibbon, leader: &Candidate, bounds: &[[f64; 2]],
                          distances: &[f64], focus: PaceWindow, release: V3) -> Vec<Candidate> {
    let PaceWindow { start_m, loss_m, end_m, preview_m } = focus;
    let from = metres_to_phase(distances, start_m);
    let to = metres_to_phase(distances, end_m);
    let altered_exit = metres_to_phase(distances, loss_m).ceil() as usize;
    let Some(bridge) = bridge_line(ribbon, leader, bounds, distances, (start_m + end_m) * 0.5,
        (end_m - start_m) * 0.5) else { return Vec::new(); };
    let regenerated = release_controls(&leader.actions, from, to);
    let blend_at = |i: usize| ((distances[i] - start_m).min(end_m - distances[i]) / preview_m).clamp(0., 1.);
    let slice = from.floor() as usize..=to.ceil() as usize;
    let local_bounds: Vec<_> = slice.clone().map(|i| {
        let old = leader.offsets[i];
        let t = blend_at(i);
        bounds[i].map(|limit| old + t * t * (3. - 2. * t) * (limit - old))
    }).collect();
    let mut lines: Vec<_> = [0.0002, 0.002].into_iter().map(|centering| {
        let mut offsets = leader.offsets.clone();
        let local = multiscale_offsets(&ribbon.road[slice.clone()], &local_bounds, centering, 8);
        offsets[slice.clone()].copy_from_slice(&local);
        offsets
    }).collect();
    for (side, width, exit_mix) in [(0, 0., 0.), (0, 0.55, 0.32), (1, 0.55, 0.32),
                                    (0, 0.92, 0.55), (1, 0.92, 0.55), (0, 0.7, 0.72), (1, 0.7, 0.72)] {
        let mut offsets = bridge.clone();
        let span = end_m - start_m;
        for (t, radius, side) in [(0.22, 0.21, side), (exit_mix, 0.23, 1 - side), (0.78, 0.20, side)] {
            for (i, weight) in window(distances, start_m + t * span, radius * span) {
                let join = blend_at(i);
                offsets[i] += width * weight * join * join * (3. - 2. * join) * (bounds[i][side] - offsets[i]);
            }
        }
        lines.push(offsets);
    }
    let mut field = Vec::new();
    for offsets in lines {
        if offsets[altered_exit..to.ceil() as usize].iter().zip(&leader.offsets[altered_exit..])
            .all(|(new, old)| (new - old).abs() < 0.10) { continue; }
        let mut candidate = ribbon.candidate(offsets, leader.grip, vec![0.; distances.len()], release);
        for i in 0..distances.len() {
            let old = leader.track.road[i];
            let blend = blend_at(i);
            if blend == 0. {
                candidate.track.road[i] = old;
                candidate.track.edges[i] = leader.track.edges[i];
                candidate.pace[i] = leader.pace[i];
            } else {
                let row = &mut candidate.track.road[i];
                let cap = old[4] + blend as f32 * (row[4] - old[4]);
                candidate.pace[i] = f64::from(cap / row[4]).ln();
                row[4] = cap;
            }
        }
        candidate.actions = regenerated.clone();
        field.push(candidate.clone());
        let power_until = metres_to_phase(distances, (loss_m + preview_m).min(end_m));
        let stability = crate::fleet::Stability { onset_deg: 5., full_deg: 13., steering: 0.5, throttle_cut: 0.40 };
        candidate.actions = overlay_route(&candidate.actions,
            &[RouteEdit(from, power_until, 1., 0., false, 0., 0., 0., None, Some(stability.into()))]);
        field.push(candidate);
    }
    field
}

fn recover_release(batch: &mut Vec<Candidate>, ribbon: &FlyingRibbon, candidate: &Candidate,
                   bounds: &[[f64; 2]], distances: &[f64], row: &RouteEvaluation,
                   gates: &[crate::route_bound::Gate], release: V3, braking: f64, span: [f64; 2]) -> usize {
    recover_release_after(batch, ribbon, candidate, bounds, distances, row, gates, release, braking, span, 0.)
}

fn gate_trace_index(trace: &[RouteTrace], gates: &[crate::route_bound::Gate], release: V3) -> Option<usize> {
    let mut previous = [release[0], release[2]];
    let mut ordered = gates.iter().peekable();
    for (i, row) in trace.iter().enumerate() {
        if ordered.peek()?.crossing(previous, row.position).is_some() {
            ordered.next();
            if ordered.peek().is_none() { return Some(i); }
        }
        previous = row.position;
    }
    None
}

// Quintic correction to a target line, with zero position, tangent and
// curvature correction where it rejoins the line.
fn state_join_correction(t: f64, offset: f64, slope: f64, curvature: f64) -> f64 {
    let remain = 1. - t;
    remain.powi(3) * (offset * (1. + 3. * t + 6. * t * t)
        + slope * t * (1. + 3. * t) + 0.5 * curvature * t * t)
}

#[derive(Clone, Copy)]
struct ControllerHandover {
    steering_until: usize,
    pedals_from: f32,
    reference_shift_m: Option<f64>,
}

fn controller_handover(trace: &[RouteTrace], actions: &[RouteEdit]) -> ControllerHandover {
    let mut steering: f32 = 0.;
    let mut pedals: f32 = 0.;
    for row in trace {
        // Cover interpolation, the pursuit target and the four-wheel edge
        // forecast in the ordinary steering controller.
        let lookahead = (0.32 * row.speed).max(4.).max(4. + 0.48 * 0.58 * row.speed);
        steering = steering.max(row.command_phase.max(row.phase) + lookahead + 2.);
        pedals = pedals.max(row.command_phase);
    }
    let mut pedals_from = pedals + 0.03125;
    if let Some(edit) = actions.iter().find(|edit| edit.0 <= pedals && pedals < edit.1
        && (edit.5 != 0. || edit.7 != 0.))
    {
        pedals_from = pedals_from.max(edit.1);
    }
    ControllerHandover { steering_until: steering.ceil() as usize, pedals_from, reference_shift_m: None }
}

fn continuation_pedals(distances: &[f64], reference: &[[f32; 5]], drive: &Drive, anchor: &RouteTrace,
                       range: [f32; 2], braking: f64, stability: crate::fleet::Stability,
                       hold: Option<(f32, GearRequest)>, overlap: f64) -> Vec<RouteEdit> {
    let mut edits = Vec::new();
    let mut from = range[0];
    let mut speed2 = f64::from(anchor.speed).powi(2);
    while from < range[1] {
        let to = (from + 4.).min(range[1]);
        let ds = (phase_to_metres(distances, to) - phase_to_metres(distances, from)).max(0.01);
        let desire = f64::from(reference[to.ceil() as usize][4]);
        let (push, drag) = drive.acceleration(speed2);
        let gear = hold.filter(|&(until, _)| from < until).map(|(_, gear)| gear);
        let engaged_push = drive.wheel_torque(speed2.sqrt(), anchor.gear) / drive.mass_radius;
        let push = if gear.is_some() && engaged_push > 0. { engaged_push } else { push };
        let demand = (desire * desire - speed2) / (2. * ds) + drag;
        let [gas, brake] = pedals_for_force(demand, push, braking, overlap);
        speed2 = (speed2 + 2. * ds * (gas * push - drag - brake * braking)).max(0.);
        edits.push(RouteEdit(from, to, gas as f32, brake as f32, false, 0., 0., 0., gear, Some(stability.into())));
        from = to;
    }
    edits
}

fn state_continuations(ribbon: &FlyingRibbon, parent: &Candidate, target: &Candidate, bounds: &[[f64; 2]],
                       distances: &[f64], anchor: &RouteTrace, exit_phase: f32, drive: Option<&Drive>,
                       release: V3, handover: Option<ControllerHandover>) -> Vec<Candidate> {
    let phase = anchor.phase;
    let begin = phase_to_metres(distances, phase);
    let speed = f64::from(anchor.speed);
    let preview = (speed * 0.48).max(8.);
    let index = phase.floor() as usize;
    let last = distances.len() - 1;
    if index >= last || speed < 5. { return Vec::new(); }
    let sample = |column: usize| {
        let [a, b] = [ribbon.road[index][column], ribbon.road[index + 1][column]];
        a + f64::from(phase.fract()) * (b - a)
    };
    let normal = [sample(2), sample(3)];
    let tangent = [-normal[1], normal[0]];
    let dot = |a: [f64; 2], b: [f64; 2]| a[0] * b[0] + a[1] * b[1];
    let velocity = anchor.velocity.map(f64::from);
    let forward_speed = dot(velocity, tangent);
    if forward_speed <= 0.4 * speed { return Vec::new(); }
    let position = [f64::from(anchor.position[0]) - sample(0), f64::from(anchor.position[1]) - sample(1)];
    let lateral = dot(position, normal);
    let slope = dot(velocity, normal) / forward_speed;
    let low = index.saturating_sub(2);
    let high = (index + 3).min(last);
    let spacing = (distances[high] - distances[low]).max(0.01);
    let reference_turn = ((ribbon.road[high][3] - ribbon.road[low][3]) * -normal[0]
        + (ribbon.road[high][2] - ribbon.road[low][2]) * normal[1]) / spacing;
    // Native positive world yaw rotates left. Express curvature in the
    // surveyed right direction and subtract the turning of that frame.
    let bend = -f64::from(anchor.yaw_rate) / forward_speed - reference_turn;
    let start = handover.map_or(phase.ceil() as usize, |guard| guard.steering_until.saturating_add(1));
    if start >= last { return Vec::new(); }
    let controls_from = handover.map_or(phase, |guard| guard.pedals_from.max(phase));
    let exit_m = phase_to_metres(distances, exit_phase);
    let smooth = |t: f64| t * t * (3. - 2. * t);
    let mut field = Vec::new();
    for coast in [0.0, 0.65, 1.35] {
        let end = (exit_m.max(begin + preview * 2.5) + coast * speed).min(distances[last]);
        let length = end - begin;
        if length <= preview || distances[start] >= end { continue; }
        let to = metres_to_phase(distances, end);
        if to <= controls_from { continue; }
        let end_index = to.ceil() as usize;
        for donor in [parent, target] {
            let baseline_slope = (donor.offsets[high] - donor.offsets[low]) / spacing;
            let residual = lateral - donor.offsets[index]
                - f64::from(phase.fract()) * (donor.offsets[index + 1] - donor.offsets[index]);
            for across in [-0.33, 0., 0.33] {
                let mut offsets = parent.offsets.clone();
                for i in start..end_index {
                    let s = distances[i] - begin;
                    let t = s / length;
                    let base = donor.offsets[i];
                    let [lo, hi] = bounds[i];
                    let correction = state_join_correction(t, residual, length * (slope - baseline_slope), length * length * bend);
                    let inside = base + correction + across * (hi - lo) * 64. * (t * (1. - t)).powi(3);
                    let contact = smooth(((distances[i] - distances[start]) / (0.32 * preview)).clamp(0., 1.));
                    let rejoin = smooth(((end - distances[i]) / preview).clamp(0., 1.));
                    let desired = base + rejoin * (inside.clamp(lo, hi) - base);
                    let desired = parent.offsets[i] + rejoin * (desired - parent.offsets[i]);
                    let shift = contact * (desired - offsets[i]);
                    offsets[i] += handover.and_then(|guard| guard.reference_shift_m)
                        .map_or(shift, |limit| shift.clamp(-limit, limit));
                }
                if !offsets[start..end_index].iter().zip(&parent.offsets[start..end_index])
                    .any(|(new, old)| (new - old).abs() >= 0.10) { continue; }
                let mut candidate = ribbon.candidate(offsets, parent.grip, vec![0.; distances.len()], release);
                if let Some(drive) = drive { cold_profile(&mut candidate, drive, 0.11, None); }
                let mut reachable = speed * speed;
                for (i, &distance) in distances.iter().enumerate() {
                    let blend = (i >= start && i < end_index).then(|| {
                        smooth(((end - distance) / preview).clamp(0., 1.))
                    }).unwrap_or(0.);
                    let old = parent.track.road[i];
                    if blend == 0. {
                        candidate.track.road[i] = old;
                        candidate.track.edges[i] = parent.track.edges[i];
                        candidate.pace[i] = parent.pace[i];
                        continue;
                    }
                    let row = &mut candidate.track.road[i];
                    if let Some(drive) = drive {
                        let (push, drag) = drive.acceleration(reachable);
                        let engaged = drive.wheel_torque(reachable.sqrt(), anchor.gear) / drive.mass_radius;
                        let throttle = if distance - begin < preview && engaged > 0. { engaged } else { push };
                        reachable += 2. * (distance - distances[i.saturating_sub(1)]) * (throttle - drag).max(0.);
                    }
                    let ceiling = drive.map_or(f64::from(row[4]), |_| f64::from(row[4]).min(reachable.sqrt() + 2.5));
                    let cap = f64::from(old[4]) + blend * (ceiling - f64::from(old[4]));
                    candidate.pace[i] += (cap / f64::from(row[4])).ln();
                    row[4] = cap as f32;
                    reachable = reachable.min(ceiling * ceiling);
                }
                let stability = crate::fleet::Stability { onset_deg: 5., full_deg: 14., steering: 0.4, throttle_cut: 0.35 };
                let base = release_controls(&parent.actions, controls_from, to);
                if handover.is_some() && let Some(drive) = drive {
                    let until = metres_to_phase(distances, (begin + preview).min(end));
                    let hold = (anchor.selected_gear == anchor.gear && anchor.gear > 0 && anchor.gear <= u8::MAX as usize)
                        .then_some((until, GearRequest::Spatial(anchor.gear as u8)));
                    let choices = [None, hold].into_iter().take(1 + usize::from(hold.is_some()))
                        .flat_map(|gear| [0., 0.35].map(|overlap| {
                            continuation_pedals(distances, &candidate.track.road, drive, anchor, [controls_from, to],
                                parent.grip[1], stability, gear, overlap)
                        })).collect::<Vec<_>>();
                    // Keep the parent's cap readable during the gearbox's
                    // longer preview. The new pedals take over at the gate.
                    for (i, (row, old)) in candidate.track.road.iter_mut().zip(&parent.track.road).enumerate() {
                        candidate.pace[i] += f64::from(old[4] / row[4]).ln();
                        row[4] = old[4];
                    }
                    for edits in choices {
                        candidate.actions = overlay_route(&base, &edits);
                        field.push(candidate.clone());
                    }
                    if handover.is_some_and(|guard| guard.reference_shift_m.is_some()) {
                        candidate.actions = overlay_route(&base, &[RouteEdit(controls_from, to, -1., 0., false, 0., 0., 0., None, Some(stability.into()))]);
                        field.push(candidate);
                    }
                    continue;
                }
                candidate.actions = overlay_route(&base, &[RouteEdit(controls_from, to, -1., 0., false, 0., 0., 0., None, Some(stability.into()))]);
                field.push(candidate.clone());
                if anchor.selected_gear == anchor.gear && anchor.gear > 0 && anchor.gear <= u8::MAX as usize {
                    let hold = metres_to_phase(distances, (begin + preview).min(end));
                    candidate.actions = overlay_route(&candidate.actions, &[RouteEdit(phase, hold, -1., 0., false, 0., 0., 0.,
                        Some(GearRequest::Spatial(anchor.gear as u8)), Some(stability.into()))]);
                    field.push(candidate);
                }
            }
        }
    }
    field
}

fn recover_release_after(batch: &mut Vec<Candidate>, ribbon: &FlyingRibbon, candidate: &Candidate,
                         bounds: &[[f64; 2]], distances: &[f64], row: &RouteEvaluation,
                         gates: &[crate::route_bound::Gate], release: V3, braking: f64, span: [f64; 2],
                         protected_phase: f32) -> usize {
    let Some(trace) = &row.trace else { return 0; };
    let failure = if row.first_off_asphalt.is_some() {
        trace.last()
    } else {
        gates.get(row.gates_crossed).and_then(|gate| {
            let mut previous = [release[0], release[2]];
            let mut crossed = 0;
            let mut first = 0;
            for (index, sample) in trace.iter().enumerate() {
                if crossed == row.gates_crossed { break; }
                if gates[crossed].crossing(previous, sample.position).is_some() {
                    crossed += 1;
                    first = index;
                }
                previous = sample.position;
            }
            let distance = |sample: &RouteTrace| (f64::from(sample.position[0]) - gate.centre_xz[0])
                .hypot(f64::from(sample.position[1]) - gate.centre_xz[1]);
            trace[first..].iter().min_by(|a, b| distance(a).total_cmp(&distance(b)))
        })
    };
    let Some(failure) = failure.filter(|sample| sample.phase > 2.) else { return 0; };
    let center = phase_to_metres(distances, failure.phase);
    let speed = f64::from(failure.speed.max(5.));
    let entry = (span[0] * (speed * 0.45 + speed * speed / (2. * braking.max(1.))))
        .min(center - phase_to_metres(distances, protected_phase));
    if entry <= 0. { return 0; }
    let exit = span[1] * (speed * 0.9 + 8.);
    let to = metres_to_phase(distances, center + exit);
    let margin: [f32; 2] = std::array::from_fn(|side| {
        failure.wheel_clearance_m.iter().map(|wheel| wheel[side]).fold(f32::INFINITY, f32::min)
    });
    let inside = usize::from(margin[0] < margin[1]);
    let initial = batch.len();
    for (side, strength, lift) in [(inside, 0.25, 0.), (inside, 0.55, 0.), (1 - inside, 0.30, 0.),
                                  (inside, 0.48, 0.04), (inside, 0.78, 0.08), (1 - inside, 0.45, 0.06)] {
        let from = metres_to_phase(distances, center - entry).max(protected_phase);
        if to <= from + 2. { continue; }
        let mut offsets = candidate.offsets.clone();
        for (i, _) in window(distances, center, entry.max(exit)) {
            let distance = distances[i] - center;
            if distance > exit || distance < -entry { continue; }
            let side_weight = 1. - (if distance < 0. { distance / entry } else { distance / exit }).powi(2);
            offsets[i] += strength * side_weight.powi(3) * (bounds[i][side] - offsets[i]);
        }
        let after = failure.phase.floor() as usize;
        let last = to.ceil() as usize;
        if offsets[after..last].iter().zip(&candidate.offsets[after..last])
            .all(|(a, b)| (a - b).abs() < 0.01) { continue; }
        let [x, z, ..] = candidate.track.road[0];
        let mut repaired = ribbon.candidate(offsets, candidate.grip, candidate.pace.clone(), [x, 0., z]);
        if protected_phase > 0. {
            let protected = protected_phase.ceil() as usize;
            repaired.track.road[..protected].copy_from_slice(&candidate.track.road[..protected]);
            repaired.track.edges[..protected].copy_from_slice(&candidate.track.edges[..protected]);
        }
        for (i, (new, old)) in repaired.track.road.iter_mut().zip(&candidate.track.road).enumerate() {
            let position = distances[i] - center;
            let weight = (1. - (position / if position < 0. { entry } else { exit }).powi(2)).max(0.).powi(2);
            let cap = f64::from(old[4]) * (1. - lift * weight);
            repaired.pace[i] += (cap / f64::from(new[4])).ln();
            new[4] = cap as f32;
        }
        let stability = crate::fleet::Stability { onset_deg: 3., full_deg: 9., steering: 0.55, throttle_cut: 0.65 };
        let continuation = release_controls(&candidate.actions, from, to);
        repaired.actions = overlay_route(&continuation, &[RouteEdit(from, to, -1., 0., false, 0., 0., 0., None, Some(stability.into()))]);
        repaired.repair_depth = candidate.repair_depth + 1;
        batch.push(repaired);
    }
    batch.len() - initial
}

pub(super) fn lap_time(row: &RouteEvaluation, gates: &[crate::route_bound::Gate], start: usize, position: V3) -> Option<f64> {
    let finish = row.time_s?;
    let mut previous = [position[0], position[2]];
    let mut gate = 0;
    for (i, sample) in row.trace.as_ref()?.iter().enumerate() {
        if let Some(fraction) = gates[gate].crossing(previous, sample.position) {
            if gate == start { return Some(finish - (i as f64 + fraction) * STEP); }
            gate += 1;
        }
        previous = sample.position;
    }
    None
}

impl Scene {
    pub fn forecast_flying_alternative(&self, road: &[[f32; 5]], edges: &[[f32; 2]], route: WholeRoute)
        -> Result<RouteEvaluation, &'static str> {
        let mut track = self.track.as_ref().ok_or("an alternative needs a surveyed road")?.clone();
        if road.len() != track.road.len() || edges.len() != road.len() || edges.len() != track.edges.len()
            || road.iter().any(|row| row.iter().any(|x| !x.is_finite()) || row[4] <= 0.)
            || edges.iter().any(|row| row.iter().any(|x| !x.is_finite()) || row[0] >= row[1])
        {
            return Err("invalid flying alternative corridor");
        }
        track.road.copy_from_slice(road);
        track.edges.copy_from_slice(edges);
        let release = RouteRelease { rng: self.state().roughness.rng, state: None,
            initial_pedal: route.initial_pedal, driver: Some(PreviewMemory { phase: 0., brake_ramp: 0.,
                pedal: route.initial_pedal, previous_brake: 0., station: 0, cursor: 0, command_tick: 0 }) };
        let rows = self.evaluate_policy_replay(&route, &route.plans, &route.launches, Some(0), Some(&release),
            None, Some(&track), PolicyReplay::Full)?;
        rows.into_iter().next().ok_or("an alternative produced no forecast")
    }

    fn route_tyres(&self, ribbon: &FlyingRibbon, candidate: &Candidate, grades: &[[f64; 2]],
                   default: TyreProfile) -> Option<Vec<TyreProfile>> {
        let mesh = self.road_index.as_ref()?;
        let n = candidate.track.road.len();
        if ribbon.surface.len() != n || grades.len() != n { return None; }
        let allowed = self.road_material_mask.unwrap_or(1 << 1);
        let mut changed = false;
        let samples = candidate.track.road.iter().enumerate().map(|(i, row)| {
            let a = candidate.track.road[i.saturating_sub(2)];
            let b = candidate.track.road[(i + 2).min(n - 1)];
            let [dx, dz] = [b[0] - a[0], b[1] - a[1]];
            let length = dx.hypot(dz).max(0.01);
            let [fx, fz] = [dx / length, dz / length];
            let [base_y, base_bank] = ribbon.surface[i];
            let [grade, bank] = grades[i];
            let centre_y = base_y + base_bank * candidate.offsets[i];
            std::array::from_fn(|wheel| {
                let [fore, side] = ribbon.wheels[wheel].map(|value| value as f32);
                let y = centre_y + grade * f64::from(fore) + bank * f64::from(side);
                let point = [row[0] + fx * fore + fz * side, y as f32 + 0.7, row[1] + fz * fore - fx * side];
                let (_, _, face) = mesh.hit_indexed(point, [0., 1., 0.], 1.4, &self.planes, &self.triangles);
                let material = self.triangle_materials.get(face).copied()
                    .filter(|&id| 1u64.checked_shl(u32::from(id)).unwrap_or(0) & allowed != 0);
                let Some(tyre) = material.and_then(|id| self.surfaces.get(usize::from(id)))
                    .and_then(Option::as_ref).map(|surface| &surface.tyres[wheel]) else { return default[wheel]; };
                let mapped = [tyre.lateral, tyre.longitudinal, tyre.force_cap].map(f64::from);
                changed |= mapped != default[wheel];
                mapped
            })
        }).collect();
        changed.then_some(samples)
    }

    pub fn repair_flying_release(&self, route: WholeRoute, start: usize, donors: &[FlyingAlternative])
        -> Result<Option<FlyingReleaseRepair>, &'static str> {
        let track = self.track.as_ref().ok_or("release repair needs a surveyed road")?;
        if route.tick_brake.is_some() || start + 1 >= route.gates.len() { return Ok(None); }
        let actions = route.plans.first().ok_or("release repair needs a driving policy")?;
        let release = RouteRelease { rng: self.state().roughness.rng, state: None,
            initial_pedal: route.initial_pedal, driver: Some(PreviewMemory { phase: 0., brake_ramp: 0.,
                pedal: route.initial_pedal, previous_brake: 0., station: 0, cursor: 0, command_tick: 0 }) };
        let evaluate = |track: &Track, actions: &[RouteEdit], trace| {
            let rows = self.evaluate_policy_replay(&route, &[actions.to_vec()], &route.launches, trace,
                Some(&release), None, Some(track), PolicyReplay::Timed(start))?;
            rows.into_iter().next().ok_or("release repair produced no forecast")
        };
        let failed = evaluate(track, actions, Some(0))?;
        if failed.time_s.is_some() || failed.gates_crossed <= start { return Ok(None); }
        let Some(speed) = failed.start_crossing_speed_m_s else { return Ok(None); };
        let ribbon = FlyingRibbon { road: track.road.iter().map(|row| row.map(f64::from)).collect(),
            edges: track.edges.iter().map(|row| row.map(f64::from)).collect(),
            wheels: track.wheels.map(|row| row.map(f64::from)), surface: Vec::new(), incumbent_offsets: None };
        let Some(bounds) = ribbon.centre_bounds() else { return Ok(None); };
        let gravity = f64::from(self.chassis.gravity[1].abs() / self.chassis.mass);
        let braking = f64::from(self.long_grip) * gravity;
        let seed = Candidate { track: track.clone(), offsets: vec![0.; track.road.len()],
            grip: [f64::from(self.side_grip) * gravity, braking],
            pace: vec![0.; track.road.len()], actions: actions.clone(), repair_depth: 0 };
        let mut distances = vec![0.];
        for pair in ribbon.road.windows(2) {
            let ds = (pair[1][0] - pair[0][0]).hypot(pair[1][1] - pair[0][1]);
            distances.push(distances.last().unwrap() + ds);
        }
        let mut joined = Vec::new();
        if let Some(trace) = failed.trace.as_deref()
            && let Some(crossing) = failed.start_crossing_s
            && let Some(entry) = trace.get((crossing / STEP).ceil() as usize)
            && let Some(last) = trace.last()
        {
            let failure = failed.progress_index.max(last.phase);
            let at_failure = phase_to_metres(&distances, failure);
            let speed = f64::from(last.speed.max(5.));
            let preview = 0.48 * speed;
            let transition = preview + speed * speed / (4. * braking.max(1.));
            let opening = metres_to_phase(&distances, at_failure - 2.8 * transition).max(entry.phase);
            for donor in donors.iter().filter(|donor| donor.road.len() == track.road.len()
                && donor.edges.len() == track.edges.len())
            {
                let alternate = Track { road: donor.road.clone(), edges: donor.edges.clone(), ..track.clone() };
                let mut locations = join_locations(track, &alternate, &distances, opening, failure, preview, transition);
                let forecast = evaluate(&alternate, &donor.actions, Some(0))?;
                let last_join = metres_to_phase(&distances, at_failure - transition);
                if let Some(phase) = forecast.trace.as_deref().and_then(|alternate_trace| {
                    compatible_handover(trace, alternate_trace, [opening, last_join])
                }) && !locations.iter().any(|&at| (at - phase).abs() < 1.) {
                    locations.push(phase);
                }
                for at in locations {
                    for scale in [0.75, 1.20] {
                        let length = scale * transition;
                        if phase_to_metres(&distances, at) + length >= at_failure { continue; }
                        let Some((line, plan)) = join_timed_suffix((track, actions), (&alternate, &donor.actions),
                            &distances, at, length) else { continue; };
                        if line.road[at.ceil() as usize..].iter().zip(&track.road[at.ceil() as usize..])
                            .all(|(new, old)| new[..2] == old[..2]) { continue; }
                        joined.push(ribbon.adopt_policy(line, plan, seed.grip, self.initial.position));
                    }
                }
            }
        }
        if !joined.is_empty() {
            eprintln!("Settled-release repair: {} alternate continuations before the observed failure", joined.len());
        }
        let mut best_progress = (failed.gates_crossed, failed.progress_index);
        let mut parents = vec![(seed, failed)];
        let workers = std::thread::available_parallelism().map_or(1, usize::from).min(8);
        let deadline = Instant::now() + Duration::from_secs(7);
        for pass in 1..=3 {
            let mut trials = std::mem::take(&mut joined);
            for (parent, failure) in &parents {
                for scale in [[1., 1.], [1.5, 1.35], [2.1, 1.7]] {
                    recover_release(&mut trials, &ribbon, parent, &bounds, &distances, failure,
                        &route.gates, self.initial.position, braking, scale);
                }
            }
            trials.retain(|trial| valid_route_edits(&trial.actions, (track.road.len() - 1) as f32,
                route.shift_model.gear_count, route.max_ticks));
            let mut complete: Option<(f64, usize)> = None;
            let mut advancing = Vec::new();
            let mut checked = 0;
            for chunk in trials.chunks(workers) {
                if Instant::now() >= deadline { break; }
                let rows = std::thread::scope(|scope| {
                    let jobs: Vec<_> = chunk.iter().map(|trial| {
                        let evaluate = &evaluate;
                        scope.spawn(move || evaluate(&trial.track, &trial.actions, None))
                    }).collect();
                    jobs.into_iter().map(|job| job.join().expect("release repair worker"))
                        .collect::<Result<Vec<_>, _>>()
                })?;
                for (id, row) in (checked..).zip(rows) {
                    if row.start_crossing_speed_m_s.is_none_or(|entry| entry + ENTRY_SPEED_TOLERANCE_M_S < speed) {
                        continue;
                    }
                    if let Some(lap) = row.time_s.zip(row.start_crossing_s).map(|(finish, start)| finish - start) {
                        if complete.is_none_or(|(best, _)| lap < best) { complete = Some((lap, id)); }
                    } else if row.gates_crossed > best_progress.0 || row.gates_crossed == best_progress.0
                        && row.progress_index > best_progress.1 + 1.
                    {
                        advancing.push((id, row.gates_crossed, row.progress_index));
                    }
                }
                checked += chunk.len();
            }
            if let Some((_, id)) = complete {
                let candidate = trials.swap_remove(id);
                let evaluation = evaluate(&candidate.track, &candidate.actions, Some(0))?;
                eprintln!("Settled-release repair completed after pass {pass}, {checked} variants on this pass");
                return Ok(Some(FlyingReleaseRepair { road: candidate.track.road, edges: candidate.track.edges,
                    actions: candidate.actions, evaluation }));
            }
            advancing.sort_unstable_by(|a, b| b.1.cmp(&a.1).then(b.2.total_cmp(&a.2)).then(a.0.cmp(&b.0)));
            let Some(&(id, gates, progress)) = advancing.first() else {
                eprintln!("Settled-release repair pass {pass}: {checked} variants, no advance from {} gates", best_progress.0);
                break;
            };
            eprintln!("Settled-release repair pass {pass}: {checked} variants, {gates} gates at station {progress:.1}");
            if pass == 3 || Instant::now() >= deadline { break; }
            best_progress = (gates, progress);
            parents.clear();
            for (next, _, _) in advancing.into_iter().filter(|&(next, _, _)| next == id
                || distinct_line(&trials[id].track, &trials[next].track)).take(2)
            {
                let candidate = &trials[next];
                let failure = evaluate(&candidate.track, &candidate.actions, Some(0))?;
                parents.push((candidate.clone(), failure));
            }
        }
        Ok(None)
    }

    pub fn benchmark_flying_batches(&self, encoded: &[u8], ribbon: &FlyingRibbon, route: WholeRoute,
                                    start: usize, image: &Path) -> Result<serde_json::Value, Box<dyn std::error::Error>> {
        let n = ribbon.road.len();
        let bounds = ribbon.centre_bounds().ok_or("the benchmark needs surveyed road edges")?;
        let gate = route.gates.get(start).ok_or("the benchmark needs a timing gate")?;
        let crossing = gate_phases(&ribbon.road, gate).next().ok_or("the benchmark needs a gate crossing")?;
        let rng = self.state().roughness.rng;
        let gravity = f64::from(self.chassis.gravity[1].abs() / self.chassis.mass);
        let grip = [f64::from(self.side_grip) * gravity, f64::from(self.long_grip) * gravity];
        let mut distance = vec![0.];
        for pair in ribbon.road.windows(2) {
            distance.push(distance.last().unwrap() + (pair[1][0] - pair[0][0]).hypot(pair[1][1] - pair[0][1]));
        }
        let mut field = Vec::new();
        for centering in [0.0004, 0.002] {
            let base = ribbon.candidate(lap_line(&ribbon.road, &bounds, centering), grip, vec![0.; n], self.initial.position);
            let trace = self.evaluate_policy_replay(&route, &[Vec::new()], &route.launches, Some(0),
                None, None, Some(&base.track), PolicyReplay::Timed(start))?;
            let trace = trace[0].trace.as_deref().ok_or("missing reference rollout")?;
            field.extend(self.flying_circuit_trials(ribbon, (&base.track, &[]), trace, &distance, crossing, grip[1])?
                .into_iter().filter(|trial| valid_route_edits(&trial.plan, (n - 1) as f32,
                    route.shift_model.gear_count, route.max_ticks)));
        }
        field.truncate(1024);
        if field.len() < 385 { return Err("not enough distinct benchmark proposals".into()); }
        let request = serde_json::to_vec(&serde_json::json!({"geometry": {"road": ribbon.road, "wheels": ribbon.wheels},
            "gates": route.gates, "shift_model": route.shift_model, "max_ticks": route.max_ticks,
            "wheel_streams": [rng], "finish_index": n - 1}))?;
        let mut gpu = ColdGpu::open_bytes(encoded, &request, image, true)?;
        gpu.set_flying_materials(self.road_material_mask.unwrap_or(1 << 1))?;
        gpu.set_flying_steering(self.adaptive_steering.then_some(self.adaptive_steering_from), self.preview_tracking)?;
        let base = &field[0].track;
        let gates = &route.gates[..(start + 15).min(route.gates.len())];
        let start_gate = u32::try_from(start + 1)?;
        let mut reference = None;
        let mut batch_results = Vec::new();
        for size in [field.len(), 96, 384, field.len()] {
            let started = Instant::now();
            let mut timing = ScreenTiming::default();
            let mut outcomes = Vec::new();
            for batch in field.chunks(size) {
                let (rows, speeds, elapsed) = gpu.screen_flying_on((&base.road, &base.edges),
                    batch.iter().map(|trial| (trial.track.road.as_slice(), trial.track.edges.as_slice(), trial.plan.as_slice())),
                    Some(gates), start_gate)?;
                timing.add(&elapsed);
                outcomes.extend(rows.iter().zip(speeds).map(|(row, speed)| {
                    let result = row.outcome;
                    [result.time_s.to_bits(), row.split_s.to_bits(), u64::from(speed.to_bits()),
                        u64::from(result.gates), u64::from(result.tick), u64::from(result.progress.to_bits()),
                        u64::from(result.off_asphalt), u64::from(result.position[0].to_bits()),
                        u64::from(result.position[1].to_bits()), u64::from(result.position[2].to_bits()),
                        u64::from(row.wheel_minimum_m[0].to_bits()), u64::from(row.wheel_minimum_m[1].to_bits()),
                        u64::from(row.wheel_minimum_m[2].to_bits()), u64::from(row.wheel_minimum_m[3].to_bits())]
                }));
            }
            if let Some(reference) = &reference {
                if *reference != outcomes { return Err("batch size changed CUDA outcomes".into()); }
            } else {
                reference = Some(outcomes);
            }
            let seconds = started.elapsed().as_secs_f64();
            let row = serde_json::json!({"batch_size": size, "candidates": field.len(), "wall_s": seconds,
                "candidates_per_s": field.len() as f64 / seconds, "timing": timing});
            eprintln!("{row}");
            batch_results.push(row);
        }
        Ok(serde_json::json!({"gates": gates.len(), "identical_outcomes": true, "batches": batch_results}))
    }

    pub fn search_flying_lap(&mut self, encoded: &[u8], ribbon: FlyingRibbon, mut route: WholeRoute,
                            start: usize, budget_s: u64, image: &Path,
                            samples: &[([u32; 171], [f32; WHEELS])], refine: bool) -> Result<FlyingSearchReport, Box<dyn std::error::Error>> {
        if crate::FAIR_PLAY_REQUIRE_FRESH_RUN_UP && ribbon.incumbent_offsets.is_some() && !refine {
            return Err("Fair Play search requires a surveyed route with a freshly planned run-up".into());
        }
        let n = ribbon.road.len();
        if !self.asphalt_only || self.triangle_materials.is_empty() || !(10..=4096).contains(&n)
            || ribbon.edges.len() != n || start >= route.gates.len().saturating_sub(1) || !(5..=900).contains(&budget_s)
            || ribbon.incumbent_offsets.as_ref().is_some_and(|offsets| offsets.len() != n
                || offsets.iter().any(|x| !x.is_finite()) || ribbon.road.iter().any(|row| !row[4].is_finite() || row[4] <= 0.)) {
            return Err("flying search needs surveyed asphalt, an ordered lap and a 5–900 s budget".into());
        }
        let began = Instant::now();
        let (exploration_seed, exploration_temperature) = flying_exploration();
        let turn_offset = (exploration_seed % n as u64) as usize;
        let deadline = began + Duration::from_secs(budget_s);
        let seed_deadline = began + Duration::from_secs_f64(budget_s as f64 * 0.20);
        let seed_extension_deadline = began + Duration::from_secs_f64(budget_s as f64 * 0.38);
        let bounds = ribbon.centre_bounds().ok_or("the car footprint exceeds a surveyed asphalt section")?;
        let rng = self.state().roughness.rng;
        let mut batch = Vec::new();
        route.trace_policy = Some(0);
        let release = RouteRelease { rng, state: None, initial_pedal: 0.,
            driver: Some(PreviewMemory { phase: 0., brake_ramp: 0., pedal: 0., previous_brake: 0., station: 0, cursor: 0, command_tick: 0 }) };
        let brakes = self.brakes.as_ref().ok_or("flying search needs calibrated brakes")?;
        let mut releases = vec![release.clone()];
        releases.extend(samples.iter().map(|(words, ramps)| RouteRelease {
            state: Some(State::from_native_words(words, rng, *ramps, brakes, 0.)),
            ..release.clone()
        }));
        let bench_matched = std::env::var_os("MML_BENCH_MATCHED_RELEASES").is_some();
        let additional_releases: Vec<_> = releases[1..].iter().filter(|_| bench_matched).map(|release| {
            serde_json::json!({"state": release.state, "rng": release.rng, "initial_pedal": release.initial_pedal})
        }).collect();
        let request = serde_json::to_vec(&serde_json::json!({"geometry": {"road": ribbon.road, "wheels": ribbon.wheels},
            "gates": route.gates, "shift_model": route.shift_model, "max_ticks": route.max_ticks,
            "wheel_streams": [rng], "additional_releases": additional_releases, "finish_index": n - 1}))?;
        let mut gpu = ColdGpu::open_bytes(encoded, &request, image, !bench_matched)?;
        gpu.set_flying_materials(self.road_material_mask.unwrap_or(1 << 1))?;
        gpu.set_flying_steering(self.adaptive_steering.then_some(self.adaptive_steering_from), self.preview_tracking)?;
        let evaluate_release = |scene: &Scene, track: &Track, actions: &[RouteEdit], release: &RouteRelease, trace: bool| {
            let rows = scene.evaluate_policy_replay(&route, &[actions.to_vec()], &route.launches, trace.then_some(0),
                Some(release), None, Some(track), PolicyReplay::Timed(start))?;
            Ok::<_, &'static str>(rows.into_iter().next().unwrap())
        };
        let evaluate_matched = |scene: &Scene, track: &Track, actions: &[RouteEdit]| {
            let (first, remaining) = releases.split_first().ok_or("missing nominal release")?;
            let nominal = evaluate_release(scene, track, actions, first, false)?;
            let complete = nominal.time_s.is_some() && nominal.start_crossing_speed_m_s.is_some();
            let mut rows = vec![nominal];
            if complete {
                // The nominal release qualifies the policy for a matched check.
                // The remaining releases are independent and retain their order.
                let extra = std::thread::scope(|scope| {
                    let jobs: Vec<_> = remaining.iter().map(|release| {
                        let evaluate_release = &evaluate_release;
                        scope.spawn(move || evaluate_release(scene, track, actions, release, false))
                    }).collect();
                    jobs.into_iter().map(|job| job.join().expect("matched qualification worker"))
                        .collect::<Result<Vec<_>, _>>()
                })?;
                rows.extend(extra);
            }
            Ok::<_, &'static str>(rows)
        };
        let evaluate = |scene: &Scene, track: &Track, actions: &[RouteEdit]| evaluate_release(scene, track, actions, &release, true);
        let mut approach_route = route.clone();
        // Require a clean continuation past the line before retaining a fast entry.
        approach_route.gates.truncate(start + 5);
        approach_route.split_limit = approach_route.split_limit
            .filter(|limit| limit.gate <= approach_route.gates.len());
        let mut fastest_approach: Option<(f64, Score, Candidate)> = None;
        let mut opening_seeds = Vec::new();
        let mut fastest_approach_opening_s = None;
        let mut joint_count = 0;
        let mut braking_count = 0;
        let mut timed_power_trials = 0;
        let mut timed_power_round = 0;
        let mut driven_line_count = 0;
        let mut steering_authority_count = 0;
        let mut turn_in_trials = 0;
        let mut cold_seed_count = 0;
        let mut load_aware_trials = 0;
        let mut grade_aware_trials = 0;
        let mut surface_aware_trials = 0;
        let mut time_shaped_lines = 0;
        let mut cold_seed_braking_trials = 0;
        let mut run_up_transfers = 0;
        let mut run_up_refinements = 0;
        let (mut opening_screen_trials, mut opening_screen_batches) = (0, 0);
        let (mut opening_exit_trials, mut opening_exit_retained) = (0, 0);
        let mut opening_exits = Vec::<OpeningExit>::new();
        let mut opening_exit_gain_kmh: Option<f64> = None;
        let mut power_approaches = 0;
        let mut short_lift_count = 0;
        let mut warm = false;
        let mut incumbent_model_gates = None;
        let mut incumbent_model_off_asphalt = None;
        let mut distances = vec![0.];
        for pair in ribbon.road.windows(2) {
            let ds = (pair[1][0] - pair[0][0]).hypot(pair[1][1] - pair[0][1]);
            distances.push(distances.last().unwrap() + ds);
        }
        let crossings = crossing_phases(&ribbon.road, &route.gates[start]);
        let opening_separation = 0.30 * (ribbon.wheels.iter().map(|wheel| wheel[1]).fold(0., f64::max)
            - ribbon.wheels.iter().map(|wheel| wheel[1]).fold(0., f64::min)).max(0.1);
        let timed = gate_phases(&ribbon.road, &route.gates[start]).next().map(|start_phase| {
            let finish = gate_phases(&ribbon.road, route.gates.last().unwrap())
                .last().filter(|&phase| phase > start_phase).unwrap_or((n - 1) as f32);
            [start_phase, finish]
        });
        let loaded_grip = self.loaded_pace_grip();
        let drive = route.shift_model.compatible(self.ratios.len()).then(|| route.shift_model.seed_drive());
        if let Some(drive) = drive.as_ref().filter(|_| ribbon.incumbent_offsets.is_none()) {
            let mut projected = Vec::new();
            let mut persistent = Vec::new();
            let gravity = f64::from(self.chassis.gravity[1].abs() / self.chassis.mass);
            let grips = cold_pace_grips(f64::from(self.side_grip) * gravity, f64::from(self.long_grip) * gravity);
            for (stride, centering, margin) in [(6, 0.0004, 0.25), (10, 0.0001, 0.38), (16, 0.0006, 0.55),
                                                (16, 0.002, 0.85), (10, 0.004, 1.15)] {
                let interior: Vec<_> = bounds.iter().map(|&[lo, hi]| {
                    let clearance = f64::min(margin, (hi - lo) * 0.25);
                    [lo + clearance, hi - clearance]
                }).collect();
                let offsets = multiscale_offsets(&ribbon.road, &interior, centering, stride);
                let mut points: Vec<_> = ribbon.road.iter().zip(&offsets).map(|(&[x, z, nx, nz, _], &d)|
                    [x + d * nx, z + d * nz]).collect();
                points[0] = [f64::from(self.initial.position[0]), f64::from(self.initial.position[2])];
                let pace = ColdPace::new(&points);
                let grades = ribbon.grades(&offsets, &points);
                let flat = [[0.45, 0.52], [0.54, 0.64], [0.63, 0.70], [0.72, 0.78], [0.86, 0.90], [1., 1.]];
                let banked = [[0.54, 0.64], [0.72, 0.78], [0.86, 0.90]];
                let banked = if grades.is_empty() { &[][..] } else { &banked[..] };
                for (demand, terrain) in flat.into_iter().map(|demand| (demand, &[][..]))
                    .chain(banked.iter().map(|&demand| (demand, grades.as_slice())))
                {
                    let grip = [demand[0] * f64::from(self.side_grip) * gravity,
                                demand[1] * f64::from(self.long_grip) * gravity];
                    let mut candidate = ribbon.candidate(offsets.clone(), grip, vec![0.; n], self.initial.position);
                    let caps = pace.loaded_caps(drive, &loaded_grip, demand, 0.18, terrain);
                    for ((row, adjustment), cap) in candidate.track.road.iter_mut().zip(&mut candidate.pace).zip(caps) {
                        *adjustment = (cap / f64::from(row[4])).ln();
                        row[4] = cap as f32;
                    }
                    persistent.push(candidate);
                    load_aware_trials += 1;
                    grade_aware_trials += usize::from(!terrain.is_empty());
                }
                for grip in grips {
                    let mut candidate = ribbon.candidate(offsets.clone(), grip, vec![0.; n], self.initial.position);
                    let (caps, _) = pace.caps(drive, grip);
                    for ((row, adjustment), cap) in candidate.track.road.iter_mut().zip(&mut candidate.pace).zip(caps) {
                        *adjustment = (cap / f64::from(row[4])).ln();
                        row[4] = cap as f32;
                    }
                    persistent.push(candidate);
                }
                for lateral in [6.5, 8.4, 10.2, 12.0] {
                    for braking in [8., 10.5, 13.] {
                        for preview in [0., 0.18] {
                            let mut candidate = ribbon.candidate(offsets.clone(), [lateral, braking], vec![0.; n], self.initial.position);
                            let estimate = cold_profile(&mut candidate, drive, preview, timed);
                            projected.push((estimate, candidate));
                        }
                    }
                }
            }
            if let Some(timed @ [start_line, _]) = timed {
                let finish = (n - 1) as f32;
                let braking = f64::from(self.long_grip) * gravity;
                let line_m = phase_to_metres(&distances, start_line);
                let speed = drive.redline_speed();
                let approach = speed * 0.45;
                let next_section = approach + speed * speed / (2. * braking.max(1.));
                let timing_model = LineTimingModel { ribbon: &ribbon, bounds: &bounds, distances: &distances, drive,
                    grip: &loaded_grip, release: self.initial.position };
                let seed = multiscale_offsets(&ribbon.road, &bounds, 0.0004, 12);
                let shape_deadline = (Instant::now() + Duration::from_secs(4)).min(seed_deadline);
                let lines = std::thread::scope(|scope| {
                    let approach = scope.spawn(|| timing_model.search(seed.clone(), timed, braking, true,
                        [0.75, 0.83], shape_deadline));
                    let lap = timing_model.search(seed.clone(), timed, braking, false, [0.75, 0.83], shape_deadline);
                    [approach.join().expect("line timing worker"), lap]
                });
                let mut distinct = Vec::new();
                for offsets in lines.into_iter().flatten() {
                    if offsets == seed || distinct.contains(&offsets) { continue; }
                    distinct.push(offsets.clone());
                    for demand in [[0.62, 0.70], [0.75, 0.83], [0.90, 0.96]] {
                        let mut candidate = ribbon.candidate(offsets.clone(), [demand[0] * f64::from(self.side_grip) * gravity,
                            demand[1] * braking], vec![0.; n], self.initial.position);
                        let points: Vec<_> = candidate.track.road.iter().map(|row| [f64::from(row[0]), f64::from(row[1])]).collect();
                        let grades = ribbon.grades(&candidate.offsets, &points);
                        let caps = ColdPace::new(&points).loaded_caps(drive, &loaded_grip, demand, 0.18, &grades);
                        for ((row, adjustment), cap) in candidate.track.road.iter_mut().zip(&mut candidate.pace).zip(caps) {
                            *adjustment = (cap / f64::from(row[4])).ln();
                            row[4] = cap as f32;
                        }
                        batch.push(candidate);
                        time_shaped_lines += 1;
                    }
                }
                for (stride, centering, width, handover, slip) in [
                    (8, 0.00012, 0.98, -0.5, 3.), (12, 0.00024, 0.90, 0., 4.),
                    (18, 0.00042, 0.82, 0.55, 5.), (14, 0.00070, 0.94, 0.85, 4.),
                    (20, 0.00110, 0.96, 1.05, 6.), (18, 0.00260, 0.85, 0.25, 5.),
                ] {
                    let interior: Vec<_> = bounds.iter().map(|&[lo, hi]| {
                        let margin = (hi - lo) * (1. - width) * 0.5;
                        [lo + margin, hi - margin]
                    }).collect();
                    let offsets = multiscale_offsets(&ribbon.road, &interior, centering, stride);
                    if persistent.iter().any(|candidate| candidate.offsets == offsets) { continue; }
                    let shift = metres_to_phase(&distances, line_m + approach * handover);
                    let end = metres_to_phase(&distances, line_m + next_section).min(finish);
                    if shift <= 1. || end <= shift { continue; }
                    // Full-power policies and their continuations come from independent surveyed lines.
                    let mut candidate = ribbon.candidate(offsets, [0.86 * f64::from(self.side_grip) * gravity,
                        0.90 * braking], vec![0.; n], self.initial.position);
                    let points: Vec<_> = candidate.track.road.iter().map(|row| [f64::from(row[0]), f64::from(row[1])]).collect();
                    let grades = ribbon.grades(&candidate.offsets, &points);
                    let caps = ColdPace::new(&points).loaded_caps(drive, &loaded_grip, [0.86, 0.90], 0.18, &grades);
                    for ((row, adjustment), cap) in candidate.track.road.iter_mut().zip(&mut candidate.pace).zip(caps) {
                        *adjustment = (cap / f64::from(row[4])).ln();
                        row[4] = cap as f32;
                    }
                    let stability = crate::fleet::Stability { onset_deg: slip, full_deg: slip + 7.,
                        steering: 0.45, throttle_cut: 0.8 };
                    candidate.actions = vec![RouteEdit(0., shift, 1., 0., false, 0., 0., 0., None, Some(stability.into())),
                        RouteEdit(shift, end, -1., 0., false, 0., 0., 0., None, Some(stability.into()))];
                    persistent.push(candidate);
                    power_approaches += 1;
                }
                for (stride, centering, demand) in [(9, 0.00032, [0.70, 0.80]),
                                                    (15, 0.00019, [0.81, 0.89]),
                                                    (21, 0.00050, [0.93, 0.99])] {
                    let offsets = multiscale_offsets(&ribbon.road, &bounds, centering, stride);
                    let mut candidate = ribbon.candidate(offsets, [demand[0] * f64::from(self.side_grip) * gravity,
                        demand[1] * braking], vec![0.; n], self.initial.position);
                    let points: Vec<_> = candidate.track.road.iter()
                        .map(|row| [f64::from(row[0]), f64::from(row[1])]).collect();
                    let grades = ribbon.grades(&candidate.offsets, &points);
                    let Some(tyres) = self.route_tyres(&ribbon, &candidate, &grades, loaded_grip.tyres) else { continue; };
                    let caps = ColdPace::new(&points).loaded_caps_on_surface(drive, &loaded_grip, demand, 0.18, &grades, &tyres);
                    for ((row, adjustment), cap) in candidate.track.road.iter_mut().zip(&mut candidate.pace).zip(caps) {
                        *adjustment = (cap / f64::from(row[4])).ln();
                        row[4] = cap as f32;
                    }
                    persistent.push(candidate);
                    surface_aware_trials += 1;
                }
            }
            projected.sort_by(|a, b| a.0.total_cmp(&b.0));
            for index in (0..projected.len()).step_by(23).take(5) {
                let candidate = &projected[index].1;
                let row = evaluate(self, &candidate.track, &candidate.actions)?;
                let trace = row.trace.as_deref().unwrap_or_default();
                cold_seed_braking_trials += braking_trials(&mut batch, &ribbon, candidate, &bounds, &distances, trace, self);
                if let Some(phases) = crossings {
                    let braking = f64::from(self.long_grip * self.chassis.gravity[1].abs() / self.chassis.mass);
                    run_up_refinements += replan_braking(&mut batch, &ribbon, candidate, &bounds, &distances,
                        trace, false, self.initial.position, braking, Some(phases[0]));
                    short_lift_count += short_lift_trials(&mut batch, &ribbon, candidate, &bounds, &distances,
                        trace, self);
                    for mix in [0.66, 1.] {
                        let copied = transfer_run_up(&ribbon, candidate, &bounds, &distances, phases, self.initial.position, mix);
                        if mix == 1. {
                            let row = evaluate(self, &copied.track, &copied.actions)?;
                            short_lift_count += short_lift_trials(&mut batch, &ribbon, &copied, &bounds, &distances,
                                row.trace.as_deref().unwrap_or_default(), self);
                        }
                        run_up_transfers += 1;
                        batch.push(copied);
                    }
                }
            }
            batch.extend(projected.into_iter().map(|(_, candidate)| candidate));
            batch.extend(persistent);
            cold_seed_count = batch.len();
        }
        if let Some(offsets) = &ribbon.incumbent_offsets {
            let mut incumbent = ribbon.candidate(offsets.clone(), [9.5, 8.], Vec::new(), self.initial.position);
            incumbent.actions = route.plans.first().ok_or("missing flying-lap policy")?.clone();
            if refine {
                let [crossing, _] = timed.ok_or("refinement needs a surveyed timing line")?;
                let line_m = phase_to_metres(&distances, crossing);
                let handover = drive.as_ref().map_or(35., |drive| (0.70 * drive.redline_speed()).max(20.));
                let end = metres_to_phase(&distances, line_m + handover);
                let inherited = release_controls(&incumbent.actions, 0., end);
                let mut regenerated = Vec::new();
                for (centering, bias, shift) in [(0.0004, 0., 0.), (0.0010, -0.15, -0.35), (0.0010, 0.15, 0.35)] {
                    let mut line = lap_line(&ribbon.road, &bounds, centering);
                    for (i, offset) in line.iter_mut().enumerate() {
                        let target = bounds[i][usize::from(bias > 0.)];
                        *offset += f64::abs(bias) * (target - *offset);
                        let taper = ((line_m + handover - distances[i]) / (1.65 * handover)).clamp(0., 1.);
                        *offset = *offset * taper * taper * (3. - 2. * taper) + offsets[i] * (1. - taper * taper * (3. - 2. * taper));
                    }
                    let mut candidate = ribbon.candidate(line, incumbent.grip, vec![0.; n], self.initial.position);
                    for (i, (row, pace)) in candidate.track.road.iter_mut().zip(&mut candidate.pace).enumerate() {
                        let blend = ((distances[i] - line_m + 0.4 * handover) / (1.4 * handover)).clamp(0., 1.);
                        let cap = f64::from(row[4]) + blend * f64::from(incumbent.track.road[i][4] - row[4]);
                        *pace = (cap / f64::from(row[4])).ln();
                        row[4] = cap as f32;
                    }
                    let power = metres_to_phase(&distances, line_m + shift * handover);
                    let stability = crate::fleet::Stability { onset_deg: 4.5, full_deg: 12., steering: 0.45, throttle_cut: 0.7 };
                    candidate.actions = overlay_route(&inherited, &[
                        RouteEdit(0., power, 1., 0., false, 0., 0., 0., None, Some(stability.into())),
                        RouteEdit(power, end, -1., 0., false, 0., 0., 0., None, Some(stability.into())),
                    ]);
                    let exit = crossing.ceil() as usize..end.ceil() as usize;
                    if candidate.track.road[exit.clone()].iter().zip(&incumbent.track.road[exit])
                        .any(|(new, old)| new[..2] != old[..2]) {
                        regenerated.push(candidate);
                    }
                }
                if regenerated.is_empty() { return Err("refinement could not regenerate the timed-line continuation".into()); }
                incumbent = regenerated.remove(0);
                batch.extend(regenerated);
            }
            batch.insert(0, incumbent.clone());
            let row = evaluate(self, &incumbent.track, &incumbent.actions)?;
            let trace = row.trace.as_deref().unwrap_or_default();
            incumbent_model_gates = Some(row.gates_crossed);
            incumbent_model_off_asphalt = row.first_off_asphalt;
            braking_count += braking_trials(&mut batch, &ribbon, &incumbent, &bounds, &distances, trace, self);
            if let Some(phases) = crossings {
                short_lift_count += short_lift_trials(&mut batch, &ribbon, &incumbent, &bounds, &distances,
                    trace, self);
                for mix in [0.45, 0.72, 1.] {
                    let copied = transfer_run_up(&ribbon, &incumbent, &bounds, &distances, phases, self.initial.position, mix);
                    if mix == 1. {
                        let row = evaluate(self, &copied.track, &copied.actions)?;
                        short_lift_count += short_lift_trials(&mut batch, &ribbon, &copied, &bounds, &distances,
                            row.trace.as_deref().unwrap_or_default(), self);
                    }
                    run_up_transfers += 1;
                    batch.push(copied);
                }
            }
            warm = row.time_s.is_some() || (row.gates_crossed >= route.gates.len() / 2 && braking_count > 0);
            if !warm || braking_count == 0 {
                line_repairs(&mut batch, &ribbon, &incumbent, &bounds, &distances, self.initial.position);
                joint_count += joint_trials(&mut batch, &ribbon, &incumbent, &bounds, &distances,
                    trace, 0, route.shift_model.gear_count, self.initial.position);
            }
        }
        for &centering in if warm { &[][..] } else { &[0., 0.0006, 0.004, 0.02][..] } {
            let smooth = lap_line(&ribbon.road, &bounds, centering);
            for bias in [-0.55_f64, 0., 0.55] {
                let offsets: Vec<_> = smooth.iter().zip(&bounds).map(|(&value, &[lo, hi])| {
                    value + bias.abs() * ((if bias < 0. { lo } else { hi }) - value)
                }).collect();
                for lateral in [3.5, 4.8, 6.2, 7.8, 9.5, 11.] {
                    for braking in [5.5, 8., 10.5] {
                        batch.push(ribbon.candidate(offsets.clone(), [lateral, braking], vec![0.; n], self.initial.position));
                    }
                }
            }
        }
        let start_gate = u32::try_from(start + 1)?;
        let mut leaders: Vec<(Score, Candidate)> = Vec::new();
        let mut checked: Vec<Candidate> = Vec::new();
        let mut shortlisted: Vec<QualifiedLap> = Vec::new();
        let mut release_options = Vec::new();
        let mut cpu_checks = 0;
        let mut cpu_rejection_gates = vec![None; releases.len()];
        let (mut repair_parents, mut repair_trials, mut repair_qualified) = (0, 0, 0);
        let recovery_braking = f64::from(self.long_grip * self.chassis.gravity[1].abs() / self.chassis.mass);
        let mut timing = ScreenTiming::default();
        let (mut trials, mut batches) = (0, 0);
        let turns: Vec<_> = (8..n - 8).filter(|&i| {
            let bend = |j: usize| {
                let a = ribbon.road[j - 6]; let b = ribbon.road[j + 6];
                (a[2] * b[3] - a[3] * b[2]).abs()
            };
            bend(i) > 0.10 && (i - 2..=i + 2).all(|j| bend(j) <= bend(i))
        }).collect();
        let mut incumbent = None;
        let mut previous_best = None;
        let mut regular_seed_batch = true;
        let mut previous_seed_lap = None::<f64>;
        let mut recent_seed_gain = [false; 2];
        let mut extra_seed_rounds = 0;
        let mut first_batch_lap_s = None;
        let mut first_batch_cold_seed_lap_s = None;
        loop {
            let measured_seed_batch = std::mem::take(&mut regular_seed_batch);
            let proposed = batch.len();
            batch.retain(|candidate| valid_route_edits(&candidate.actions, (n - 1) as f32,
                route.shift_model.gear_count, route.max_ticks));
            if batch.len() != proposed {
                eprintln!("discarded {} invalid flying policies", proposed - batch.len());
            }
            if batch.is_empty() { break; }
            let base = &batch[0].track;
            let (results, speeds, elapsed) = gpu.screen_flying_trials((&base.road, &base.edges), batch.iter().map(|c| (c.track.road.as_slice(),
                c.track.edges.as_slice(), c.actions.as_slice())), start_gate)?;
            let has_opening_speed = !speeds.is_empty();
            if batches == 0 && ribbon.incumbent_offsets.is_some() {
                let r = &results[0];
                let score = Score::from_timing(r.outcome.time_s, r.split_s, r.outcome.off_asphalt != 0,
                    r.outcome.gates, r.outcome.progress);
                incumbent = score.lap_s.map(|_| (score, batch[0].clone()));
            }
            if batches == 0 {
                let fastest = |count| results.iter().take(count).filter_map(|r| Score::from_timing(r.outcome.time_s,
                    r.split_s, r.outcome.off_asphalt != 0, r.outcome.gates, r.outcome.progress).lap_s)
                    .min_by(f64::total_cmp);
                first_batch_lap_s = fastest(results.len());
                first_batch_cold_seed_lap_s = fastest(cold_seed_count);
            }
            timing.add(&elapsed);
            batches += 1;
            trials += results.len();
            // The entry speed is useful even if the car later loses the lap.
            // Require the whole first section to be clean before comparing speed.
            let mut approach_order: Vec<_> = results.iter().zip(speeds).enumerate().filter_map(|(index, (result, &speed))| {
                (result.outcome.gates as usize >= approach_route.gates.len() && speed.is_finite() && speed > 0.)
                    .then_some((index, speed))
            }).collect();
            approach_order.sort_by(|a, b| b.1.total_cmp(&a.1));
            let mut speed_entrants: Vec<(Score, Candidate, f32)> = Vec::new();
            let mut fast_completions: Vec<(Score, Candidate)> = Vec::new();
            for (index, speed) in approach_order {
                let candidate = &batch[index];
                if let Some([crossing, _]) = timed {
                    retain_opening_seed(&mut opening_seeds, speed, candidate, crossing.ceil() as usize, opening_separation);
                }
                let result = &results[index];
                let score = Score::from_timing(result.outcome.time_s, result.split_s, result.outcome.off_asphalt != 0,
                    result.outcome.gates, result.outcome.progress);
                let differs = |other: &Candidate| distinct_line(&candidate.track, &other.track)
                    || candidate.actions != other.actions;
                if speed_entrants.len() < 8 && speed_entrants.iter().all(|(_, other, _)| differs(other)) {
                    speed_entrants.push((score, candidate.clone(), speed));
                }
                if score.lap_s.is_some() && fast_completions.len() < 4
                    && fast_completions.iter().all(|(_, other)| differs(other))
                {
                    fast_completions.push((score, candidate.clone()));
                }
                if speed_entrants.len() == 8 && fast_completions.len() == 4
                    && (timed.is_none() || opening_seeds.len() == 4) { break; }
            }
            leaders.extend(results.iter().zip(batch.drain(..)).map(|(r, candidate)| (Score::from_timing(
                r.outcome.time_s, r.split_s, r.outcome.off_asphalt != 0, r.outcome.gates, r.outcome.progress), candidate)));
            leaders.sort_unstable_by(|a, b| b.0.compare(a.0));
            let repaired: Vec<_> = leaders.iter().filter(|(score, candidate)| {
                candidate.repair_depth > 0 && score.lap_s.is_some()
            }).take(6).cloned().collect();
            let mut diverse: Vec<(Score, Candidate)> = Vec::new();
            for (rank, (score, candidate)) in leaders.drain(..).enumerate() {
                if rank < 4 || diverse.iter().all(|(_, other)| distinct_line(&candidate.track, &other.track)) {
                    diverse.push((score, candidate));
                    if diverse.len() == 20 { break; }
                }
            }
            let legacy_approach = speeds.is_empty().then_some(diverse.iter().filter(|(score, _)| score.lap_s.is_some()).take(8));
            let approach_candidates = speed_entrants.iter().map(|(score, candidate, speed)| (score, candidate, Some(f64::from(*speed))))
                .chain(legacy_approach.into_iter().flatten().map(|(score, candidate)| (score, candidate, None)));
            for (score, candidate, gpu_speed) in approach_candidates {
                if Instant::now() >= deadline { break; }
                if gpu_speed.is_some_and(|speed| fastest_approach.as_ref().is_some_and(|(best, _, _)|
                    speed + ENTRY_SPEED_TOLERANCE_M_S < *best)) {
                    continue;
                }
                cpu_checks += 1;
                let rows = self.evaluate_policy_replay(&approach_route, std::slice::from_ref(&candidate.actions),
                    &route.launches, None, Some(&release), None, Some(&candidate.track), PolicyReplay::Timed(start))?;
                if let Some((speed, (finish, start))) =
                    rows[0].start_crossing_speed_m_s.zip(rows[0].time_s.zip(rows[0].start_crossing_s))
                    && fastest_approach.as_ref().is_none_or(|(best, _, _)| speed > *best)
                {
                    if gpu_speed.is_some_and(|estimate| (estimate - speed).abs() > ENTRY_SPEED_TOLERANCE_M_S) {
                        return Err("CUDA entry speed disagrees with the matched Rust simulation".into());
                    }
                    fastest_approach = Some((speed, *score, candidate.clone()));
                    fastest_approach_opening_s = Some(finish - start);
                }
            }
            if let Some((_, score, approach)) = &fastest_approach
                && diverse.iter().all(|(_, candidate)| candidate.track.road != approach.track.road
                    || candidate.actions != approach.actions)
            {
                diverse.push((*score, approach.clone()));
            }
            leaders = diverse;
            let best = leaders[0].0;
            eprintln!("CUDA {trials} trials in {:.2} s, {} gates, best lap {}", began.elapsed().as_secs_f64(), best.gates,
                best.lap_s.map_or_else(|| format!("pending (station {:.1})", best.progress), |s| format!("{s:.3} s")));
            let before_repair = (repair_trials, repair_qualified);
            if batches == 1 || Instant::now() >= seed_deadline || !repaired.is_empty() {
                let candidates = repaired.iter().chain(fast_completions.iter()).chain(leaders.iter()).chain(incumbent.iter());
                for (score, candidate) in candidates.filter(|(score, candidate)| score.lap_s.is_some()
                    || best.lap_s.is_none() && score.gates as usize > start
                    || fastest_approach.as_ref().is_some_and(|(_, _, approach)|
                        candidate.track.road == approach.track.road && candidate.actions == approach.actions))
                {
                    if checked.iter().any(|old| old.track.road == candidate.track.road && old.actions == candidate.actions) {
                        continue;
                    }
                    if Instant::now() >= deadline { break; }
                    checked.push(candidate.clone());
                    let mut times = Vec::with_capacity(releases.len());
                    let mut entry_speed = f64::INFINITY;
                    let evaluations = evaluate_matched(self, &candidate.track, &candidate.actions)?;
                    cpu_checks += evaluations.len();
                    for (index, (release, row)) in releases.iter().zip(evaluations).enumerate() {
                        let origin = release.state.as_ref().map_or(self.initial.position, |state| state.position);
                        let Some((time, speed)) = row.time_s.zip(row.start_crossing_s).map(|(finish, start)| finish - start)
                            .zip(row.start_crossing_speed_m_s) else {
                            cpu_rejection_gates[index] = cpu_rejection_gates[index].max(Some(row.gates_crossed));
                            let parent_limit = if Instant::now() < seed_deadline { 6 } else { 16 };
                            if repair_parents < parent_limit && candidate.repair_depth < 2
                                && deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(14)
                            {
                                cpu_checks += 1;
                                let row = evaluate_release(self, &candidate.track, &candidate.actions, release, true)?;
                                let generated = recover_release(&mut batch, &ribbon, candidate, &bounds, &distances,
                                    &row, &route.gates, origin, recovery_braking, [1., 1.]);
                                repair_parents += usize::from(generated > 0);
                                repair_trials += generated;
                            }
                            break;
                        };
                        if index == 0 {
                            retain_release_option(&mut release_options, &candidate.track, &candidate.actions, time, speed);
                        }
                        times.push(time);
                        entry_speed = entry_speed.min(speed);
                    }
                    if times.len() == releases.len() && let Some(gpu_time) = score.lap_s {
                        repair_qualified += usize::from(candidate.repair_depth > 0);
                        shortlisted.push(QualifiedLap { times, gpu_time, minimum_entry: entry_speed,
                            track: candidate.track.clone(), actions: candidate.actions.clone() });
                    }
                }
            }
            if (repair_trials, repair_qualified) != before_repair {
                eprintln!("release repair: {repair_parents} parents, {repair_trials} proposals, {repair_qualified} complete qualifications");
            }
            if Instant::now() >= deadline { break; }
            if has_opening_speed && batches <= 2
                && seed_deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(5)
                && let Some([crossing, _]) = crossings
                && let Some((speed, _, approach)) = &fastest_approach
            {
                let rows = self.evaluate_policy_replay(&approach_route, std::slice::from_ref(&approach.actions),
                    &route.launches, Some(0), Some(&release), None, Some(&approach.track), PolicyReplay::Timed(start))?;
                cpu_checks += 1;
                let trace = rows[0].trace.as_deref().unwrap_or_default();
                let mut local = Vec::new();
                for short in [false, true] {
                    run_up_refinements += replan_braking(&mut local, &ribbon, approach, &bounds, &distances,
                        trace, short, self.initial.position, recovery_braking, Some(crossing));
                }
                run_up_refinements += start_line_trials(&mut local, &ribbon, approach, &bounds, &distances,
                    crossing, *speed, recovery_braking, self.initial.position);
                run_up_refinements += approach_shift_trials(&mut local, approach, trace, crossing);
                if let Some(loss) = approach_energy_loss(trace, crossing) {
                    run_up_refinements += smooth_power_line(&mut local, &ribbon, approach, &bounds, &distances,
                        loss, recovery_braking, self.initial.position, 1.);
                }
                driven_line_count += driven_line_trials(&mut local, &ribbon, approach, &bounds, &distances,
                    trace, self.initial.position, recovery_braking);
                let (steering, turn_in) = steering_authority_trials(&mut local, &ribbon, approach, &bounds,
                    &distances, trace, self, recovery_braking, drive.as_ref());
                steering_authority_count += steering;
                turn_in_trials += turn_in;
                local.retain(|candidate| valid_route_edits(&candidate.actions, (n - 1) as f32,
                    route.shift_model.gear_count, route.max_ticks));
                if let Some(base) = local.first() {
                    let (results, speeds, elapsed) = gpu.screen_flying_on((&base.track.road, &base.track.edges),
                        local.iter().map(|c| (c.track.road.as_slice(), c.track.edges.as_slice(), c.actions.as_slice())),
                        Some(&approach_route.gates), start_gate)?;
                    trials += results.len();
                    opening_screen_trials += results.len();
                    opening_screen_batches += 1;
                    timing.add(&elapsed);
                    let mut ranked: Vec<_> = results.iter().zip(speeds).enumerate().filter_map(|(i, (r, &speed))| {
                        let score = Score::from_timing(r.outcome.time_s, r.split_s, r.outcome.off_asphalt != 0,
                            r.outcome.gates, r.outcome.progress);
                        (speed.is_finite() && speed > 0.).then_some((i, speed, score.lap_s?))
                    }).collect();
                    ranked.sort_unstable_by(|a, b| b.1.total_cmp(&a.1).then(a.2.total_cmp(&b.2)).then(a.0.cmp(&b.0)));
                    let mut selected: Vec<_> = ranked.iter().take(6).map(|&(i, _, _)| i).collect();
                    ranked.sort_unstable_by(|a, b| a.2.total_cmp(&b.2).then(b.1.total_cmp(&a.1)).then(a.0.cmp(&b.0)));
                    for &(i, _, _) in ranked.iter().take(2) {
                        if !selected.contains(&i) { selected.push(i); }
                    }
                    eprintln!("CUDA opening screen: {} trials, {} clean through the opening", results.len(), ranked.len());
                    if seed_deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(4)
                        && let Some(exit_gate) = approach_energy_gate(&ribbon.road, &route.gates, trace, start, crossing)
                    {
                        let (rows, speeds, elapsed) = gpu.screen_flying_on((&approach.track.road, &approach.track.edges),
                            std::iter::once(approach).chain(&local).map(|c|
                                (c.track.road.as_slice(), c.track.edges.as_slice(), c.actions.as_slice())),
                            Some(&route.gates[..=exit_gate + 1]), u32::try_from(exit_gate + 1)?)?;
                        trials += rows.len();
                        opening_exit_trials += rows.len();
                        opening_screen_batches += 1;
                        timing.add(&elapsed);
                        if let Some(&baseline) = speeds.first().filter(|&&speed| speed.is_finite() && speed > 0.) {
                            let mut exits: Vec<_> = rows.iter().zip(speeds).skip(1).enumerate().filter_map(|(id, (row, &speed))| {
                                let score = Score::from_timing(row.outcome.time_s, row.split_s, row.outcome.off_asphalt != 0,
                                    row.outcome.gates, row.outcome.progress);
                                (score.lap_s.is_some() && f64::from(speed - baseline) > ENTRY_SPEED_TOLERANCE_M_S)
                                    .then_some((id, speed))
                            }).collect();
                            exits.sort_unstable_by(|a, b| b.1.total_cmp(&a.1).then(a.0.cmp(&b.0)));
                            if let Some((_, best)) = exits.first() {
                                let gain = f64::from(*best - baseline) * 3.6;
                                opening_exit_gain_kmh = Some(opening_exit_gain_kmh.map_or(gain, |old| old.max(gain)));
                            }
                            if let Some(phase) = gate_phases(&ribbon.road, &route.gates[exit_gate]).next() {
                                let end = phase.ceil() as usize;
                                for &(id, speed) in exits.iter().take(4) {
                                    let candidate = &local[id];
                                    if candidate.offsets[..end] == approach.offsets[..end]
                                        || opening_exits.iter().any(|old| old.candidate.offsets[..end] == candidate.offsets[..end])
                                    { continue; }
                                    opening_exits.push(OpeningExit { phase, speed, gain: speed - baseline, candidate: candidate.clone() });
                                }
                                opening_exits.sort_by(|a, b| b.gain.total_cmp(&a.gain));
                                opening_exits.truncate(4);
                            }
                            for (id, _) in exits.into_iter().filter(|(id, _)| !selected.contains(id)).take(4).collect::<Vec<_>>() {
                                selected.push(id);
                                opening_exit_retained += 1;
                            }
                        }
                    }
                    batch.extend(selected.into_iter().map(|i| local[i].clone()));
                }
            }
            let narrow_is_gaining = previous_best.zip(best.lap_s).is_some_and(|(a, b): (f64, f64)| a - b >= 0.12);
            previous_best = best.lap_s;
            if measured_seed_batch {
                recent_seed_gain.rotate_left(1);
                recent_seed_gain[1] = previous_seed_lap.zip(best.lap_s).is_some_and(|(a, b)| a - b >= 0.12);
                previous_seed_lap = best.lap_s;
            }
            if !shortlisted.is_empty() && Instant::now() >= seed_deadline {
                let entry_preserved = fastest_approach.as_ref().is_none_or(|(speed, _, _)| shortlisted.iter()
                    .any(|row| row.minimum_entry + 2. * ENTRY_SPEED_TOLERANCE_M_S >= *speed));
                if !recent_seed_gain.into_iter().any(|gain| gain) || !entry_preserved || Instant::now() >= seed_extension_deadline {
                    if batch.is_empty() { break; }
                    continue;
                }
                extra_seed_rounds += 1;
            }
            regular_seed_batch = true;
            let broad = !warm || !narrow_is_gaining || batches % 3 == 0;
            if best.lap_s.is_some() {
                let leader = &leaders[0].1;
                let row = evaluate(self, &leader.track, &leader.actions)?;
                let trace = row.trace.as_deref().unwrap_or_default();
                braking_count += braking_trials(&mut batch, &ribbon, leader, &bounds, &distances, trace, self);
                if broad {
                    if let (Some([crossing, _]), Some(drive)) = (timed, &drive) {
                        let gravity = f64::from(self.chassis.gravity[1].abs() / self.chassis.mass);
                        let losses = timed_power_losses(trace, crossing, drive, gravity, &distances, recovery_braking);
                        if !losses.is_empty() {
                            let loss = losses[timed_power_round % losses.len()];
                            timed_power_round += 1;
                            timed_power_trials += smooth_power_line(&mut batch, &ribbon, leader, &bounds, &distances,
                                loss, recovery_braking, self.initial.position, 1.);
                        }
                    }
                    driven_line_count += driven_line_trials(&mut batch, &ribbon, leader, &bounds, &distances, trace,
                        self.initial.position, recovery_braking);
                    let (steering, turn_in) = steering_authority_trials(&mut batch, &ribbon, leader, &bounds,
                        &distances, trace, self, recovery_braking, drive.as_ref());
                    steering_authority_count += steering;
                    turn_in_trials += turn_in;
                    line_repairs(&mut batch, &ribbon, leader, &bounds, &distances, self.initial.position);
                    joint_count += joint_trials(&mut batch, &ribbon, leader, &bounds, &distances,
                        trace, batches, route.shift_model.gear_count, self.initial.position);
                    if let Some(phases) = crossings {
                        if let Some(speed) = row.start_crossing_speed_m_s {
                            run_up_refinements += start_line_trials(&mut batch, &ribbon, leader, &bounds, &distances,
                                phases[0], speed, recovery_braking, self.initial.position);
                        }
                        if !has_opening_speed && let Some((speed, _, approach)) = &fastest_approach {
                            if approach.track.road != leader.track.road || approach.actions != leader.actions {
                                run_up_refinements += start_line_trials(&mut batch, &ribbon, approach, &bounds, &distances,
                                    phases[0], *speed, recovery_braking, self.initial.position);
                            }
                            let approach_row = evaluate(self, &approach.track, &approach.actions)?;
                            if let Some(approach_trace) = &approach_row.trace {
                                for short in [false, true] {
                                    run_up_refinements += replan_braking(&mut batch, &ribbon, approach, &bounds,
                                        &distances, approach_trace, short, self.initial.position,
                                        recovery_braking, Some(phases[0]));
                                }
                            }
                        }
                        short_lift_count += short_lift_trials(&mut batch, &ribbon, leader, &bounds, &distances,
                            trace, self);
                        for mix in [0.45, 0.72, 1.] {
                            batch.push(transfer_run_up(&ribbon, leader, &bounds, &distances, phases, self.initial.position, mix));
                            run_up_transfers += 1;
                        }
                    }
                }
            }
            for (rank, (score, leader)) in leaders.iter().take(if broad { 4 } else { 2 }).enumerate() {
                let anchor = (score.progress.round() as usize).min(n - 1);
                for window in 0..if broad { 6 } else { 3 } {
                    let station = if score.lap_s.is_some() {
                        turns.get((batches * 6 + window + rank * 3 + turn_offset) % turns.len().max(1)).copied()
                            .unwrap_or((batches * 37 + window * 19 + turn_offset) % n)
                    } else { anchor.saturating_sub(window * 4) };
                    let center = distances[station];
                    let radius = [24., 43., 65.][(window + batches) % 3];
                    let heat = if exploration_seed == 0 { 1. } else { [0.70, 1.15, 0.90, 1.30][(window + batches) % 4] };
                    let step = heat * f64::from(exploration_temperature) * [0.06, 0.12, 0.19][(rank + batches) % 3];
                    for side in [0, 1] {
                        let mut offsets = leader.offsets.clone();
                        for (i, weight) in self::window(&distances, center, radius) {
                            offsets[i] += 0.55 * weight * (bounds[i][side] - offsets[i]);
                        }
                        if offsets == leader.offsets { continue; }
                        let from = metres_to_phase(&distances, center - radius);
                        let to = metres_to_phase(&distances, center + radius);
                        for change in [-step, 0., step] {
                            let mut pace = leader.pace.clone();
                            adjust_pace(&mut pace, &distances, center, radius, change);
                            let mut candidate = ribbon.candidate(offsets.clone(), leader.grip, pace, self.initial.position);
                            candidate.actions = release_controls(&leader.actions, from, to);
                            batch.push(candidate);
                        }
                    }
                }
            }
        }
        let incumbent_lap_s = incumbent.as_ref().and_then(|(score, _)| score.lap_s);
        let fastest_complete = shortlisted.iter().map(|row| row.minimum_entry).max_by(f64::total_cmp)
            .ok_or_else(|| format!("no lap passed CPU validation on all {} releases after {trials} CUDA trials, {cpu_checks} CPU checks and {repair_trials} repair trials; best rejected gate counts by release {cpu_rejection_gates:?}", releases.len()))?;
        shortlisted.sort_by(|a, b| compare_flying_times(&a.times, &b.times));
        let mut opening_refinement_trials = 0;
        let mut opening_alternate_trials = 0;
        let mut opening_extra_rounds = 0;
        let mut opening_gained_speed = false;
        let mut opening_linked_trials = 0;
        let mut opening_line_trials = 0;
        let mut opening_repair_trials = 0;
        let mut powered_corner_trials = 0;
        let mut corner_shift_trials = 0;
        let mut opening_exit_rejoins = 0;
        let opening_deadline = Instant::now() + Duration::from_secs(18);
        for (round, scale) in [0.68, 1.42, 1.9, 0.90, 1.10].into_iter().enumerate() {
            if Instant::now() >= opening_deadline || deadline.saturating_duration_since(Instant::now()) < Duration::from_secs(90) {
                break;
            }
            if round >= 3 {
                if !opening_gained_speed || opening_deadline.saturating_duration_since(Instant::now()) < Duration::from_secs(3) {
                    break;
                }
                opening_extra_rounds += 1;
            }
            let Some([crossing, _]) = timed else { break; };
            let Some((incumbent_speed, _, approach)) = &fastest_approach else { break; };
            let rows = self.evaluate_policy_replay(&approach_route, std::slice::from_ref(&approach.actions),
                &route.launches, Some(0), Some(&release), None, Some(&approach.track), PolicyReplay::Timed(start))?;
            cpu_checks += 1;
            let trace = rows[0].trace.as_deref().unwrap_or_default();
            let mut revised = Vec::new();
            let valid = |candidate: &Candidate| valid_route_edits(&candidate.actions, (n - 1) as f32,
                route.shift_model.gear_count, route.max_ticks);
            if scale == 0.68 {
                for exit in &opening_exits {
                    for blend in [0.65, 1.10] {
                        revised.extend(rejoin_opening_exit(&ribbon, exit, approach, &distances, crossing,
                            recovery_braking, self.initial.position, blend).filter(valid));
                    }
                }
                opening_exit_rejoins = revised.len();
            }
            let loss = approach_energy_loss(trace, crossing);
            if let Some(loss) = loss {
                let begin = revised.len();
                smooth_power_line(&mut revised, &ribbon, approach, &bounds, &distances,
                    loss, recovery_braking, self.initial.position, scale);
                if scale == 0.68 && let Some(drive) = &drive {
                    let first = &loss[0];
                    let last = loss.last().unwrap();
                    let gear = first.gear + 1;
                    let speed = f64::from(first.speed);
                    if first.gear > 0 && drive.wheel_torque(speed, gear) > 0.
                        && drive.wheel_torque(f64::from(last.speed), gear) > 0.
                    {
                        let from = metres_to_phase(&distances, phase_to_metres(&distances, first.command_phase) - 0.55 * speed);
                        let to = metres_to_phase(&distances, phase_to_metres(&distances, last.phase) + 0.60 * speed).min(crossing);
                        if from < to {
                            let shifted: Vec<_> = revised[begin..].iter().step_by(3).take(5).map(|trial| {
                                let mut trial = trial.clone();
                                trial.actions = overlay_shift(&trial.actions, from, to, gear as u8);
                                trial
                            }).collect();
                            corner_shift_trials += shifted.len();
                            revised.extend(shifted);
                        }
                    }
                }
            }
            if scale == 0.68
                && opening_deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(6)
                && let (Some(loss), Some(drive)) = (loss, &drive)
            {
                let event = &loss[0];
                let speed = f64::from(event.speed);
                let distance = phase_to_metres(&distances, event.command_phase);
                let horizon = 0.48 * speed + speed * speed / (2. * recovery_braking.max(1.));
                let window = [metres_to_phase(&distances, distance - 2. * horizon).floor() as usize,
                    metres_to_phase(&distances, distance + 3. * horizon).min(crossing).floor() as usize];
                let linked = self.flying_approach_trials(&ribbon, (&approach.track, &approach.actions), trace,
                    &distances, window, recovery_braking, drive)?;
                opening_linked_trials += linked.len();
                revised.extend(linked.into_iter().map(|(track, actions)| ribbon.adopt_policy(
                    track, actions, approach.grip, self.initial.position)));
            }
            if scale == 0.68 && let Some(drive) = &drive {
                let gravity = f64::from(self.chassis.gravity[1].abs() / self.chassis.mass);
                if let Some(powered) = powered_corner_loss(trace, crossing, drive, gravity)
                    && loss.is_none_or(|other| (powered[0].phase - other[0].phase).abs() > 12.)
                {
                    powered_corner_trials += smooth_power_line(&mut revised, &ribbon, approach, &bounds, &distances,
                        powered, recovery_braking, self.initial.position, 1.);
                }
            }
            if scale > 1. {
                opening_line_trials += start_line_trials(&mut revised, &ribbon, approach, &bounds, &distances,
                    crossing, *incumbent_speed, recovery_braking, self.initial.position);
            }
            approach_shift_trials(&mut revised, approach, trace, crossing);
            if round < 2 && opening_deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(5)
                && let Some((_, seed)) = opening_seeds.iter().filter(|(speed, seed)| {
                    f64::from(*speed) >= 0.98 * *incumbent_speed
                        && distinct_opening(seed, approach, crossing.ceil() as usize, opening_separation)
                }).nth(round)
            {
                let rows = self.evaluate_policy_replay(&approach_route, std::slice::from_ref(&seed.actions),
                    &route.launches, Some(0), Some(&release), None, Some(&seed.track), PolicyReplay::Timed(start))?;
                cpu_checks += 1;
                let row = &rows[0];
                if let Some(speed) = row.start_crossing_speed_m_s.filter(|_| row.time_s.is_some()) {
                    opening_alternate_trials += start_line_trials(&mut revised, &ribbon, seed, &bounds, &distances,
                        crossing, speed, recovery_braking, self.initial.position);
                    if let Some(loss) = approach_energy_loss(row.trace.as_deref().unwrap_or_default(), crossing) {
                        opening_alternate_trials += smooth_power_line(&mut revised, &ribbon, seed, &bounds, &distances,
                            loss, recovery_braking, self.initial.position, 1.);
                    }
                }
            }
            revised.retain(valid);
            if revised.is_empty() { continue; }
            let original = revised.len();
            let mut best = None::<(usize, f32, f64, Score)>;
            let mut deepest_failure = None::<(u32, f32, usize)>;
            for first in [0, original] {
                if first == original {
                    if opening_deadline.saturating_duration_since(Instant::now()) < Duration::from_secs(2) { break; }
                    let Some((_, _, id)) = deepest_failure else { break; };
                    let candidate = &revised[id];
                    let row = self.evaluate_policy_replay(&approach_route, std::slice::from_ref(&candidate.actions),
                        &route.launches, Some(0), Some(&release), None, Some(&candidate.track), PolicyReplay::Timed(start))?;
                    cpu_checks += 1;
                    if row[0].time_s.is_some() { break; }
                    let mut repairs = Vec::new();
                    recover_release(&mut repairs, &ribbon, candidate, &bounds, &distances, &row[0],
                        &approach_route.gates, self.initial.position, recovery_braking, [1., 1.]);
                    revised.extend(repairs.into_iter().filter(valid));
                    opening_repair_trials += revised.len() - first;
                }
                if first == revised.len() { break; }
                let (rows, speeds, elapsed) = gpu.screen_flying_on((&approach.track.road, &approach.track.edges),
                    revised[first..].iter().map(|candidate| (candidate.track.road.as_slice(), candidate.track.edges.as_slice(),
                        candidate.actions.as_slice())), Some(&approach_route.gates), start_gate)?;
                trials += rows.len();
                batches += 1;
                opening_refinement_trials += rows.len();
                timing.add(&elapsed);
                for (offset, (row, &speed)) in rows.iter().zip(speeds).enumerate() {
                    let id = first + offset;
                    let score = Score::from_timing(row.outcome.time_s, row.split_s, row.outcome.off_asphalt != 0,
                        row.outcome.gates, row.outcome.progress);
                    if let Some(opening) = score.lap_s {
                        if f64::from(speed) > *incumbent_speed + 0.005 && best.is_none_or(|(_, old_speed, old_opening, _)|
                            speed.total_cmp(&old_speed).then(old_opening.total_cmp(&opening)).is_gt()) {
                            best = Some((id, speed, opening, score));
                        }
                    } else if scale == 0.68
                        && (id < opening_exit_rejoins || score.gates as usize > start
                            && f64::from(speed) + ENTRY_SPEED_TOLERANCE_M_S >= *incumbent_speed)
                        && deepest_failure.is_none_or(|(gates, progress, _)|
                            score.gates.cmp(&gates).then(score.progress.total_cmp(&progress)).is_gt()) {
                        deepest_failure = Some((score.gates, score.progress, id));
                    }
                }
            }
            let Some((id, gpu_speed, _, score)) = best else { continue; };
            let candidate = revised.swap_remove(id);
            let rows = self.evaluate_policy_replay(&approach_route, std::slice::from_ref(&candidate.actions),
                &route.launches, None, Some(&release), None, Some(&candidate.track), PolicyReplay::Timed(start))?;
            cpu_checks += 1;
            let row = &rows[0];
            let Some((speed, (finish, line))) = row.start_crossing_speed_m_s.zip(row.time_s.zip(row.start_crossing_s)) else { continue; };
            if (speed - f64::from(gpu_speed)).abs() <= ENTRY_SPEED_TOLERANCE_M_S && speed > *incumbent_speed {
                eprintln!("Opening refinement: {:.3} km/h at the line after {opening_refinement_trials} trials", speed * 3.6);
                fastest_approach = Some((speed, score, candidate));
                fastest_approach_opening_s = Some(finish - line);
                opening_gained_speed = true;
            }
        }
        let (mut joined_opening_trials, mut joined_opening_qualified) = (0, 0);
        let mut joined_opening_early_trials = 0;
        let mut joined_opening_repair_trials = 0;
        let mut unchanged_approach_joins = 0;
        let (mut joined_opening_best_kmh, mut joined_opening_fast_on_gpu) = (None, 0);
        let join_entry_floor = (fastest_complete - ENTRY_SPEED_TOLERANCE_M_S).max(0.);
        let opening_phase = timed.and_then(|[start_phase, finish_phase]| {
            gate_phases(&ribbon.road, approach_route.gates.last()?)
                .find(|&phase| start_phase < phase && phase < finish_phase)
        });
        if deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(30)
            && let Some([crossing, _]) = timed
            && let Some(opening) = opening_phase
            && let Some((speed, score, approach)) = &fastest_approach
            && *speed >= join_entry_floor
        {
            let mut revised = Vec::new();
            start_line_trials(&mut revised, &ribbon, approach, &bounds, &distances, crossing,
                *speed, recovery_braking, self.initial.position);
            let preview = speed * 0.48;
            let transition = preview + speed * speed / (4. * recovery_braking.max(1.));
            let before_line = crossing.ceil() as usize;
            let early = crossing + (0.32 * *speed as f32).max(4.) + 1.;
            let mut joined = Vec::new();
            // Reconcile the fastest clean opening with a new timed continuation.
            // Retain the original shape alongside fresh approach variants.
            let candidates = std::iter::once(approach).chain(revised.iter()
                .filter(|trial| trial.offsets[..before_line] != approach.offsets[..before_line]));
            for (index, candidate) in candidates.enumerate() {
                let scales: &[f64] = if index == 0 { &[0.45, 0.70, 1.10, 1.45] } else { &[0.70, 1.10] };
                for donor in shortlisted.iter().take(2) {
                    let mut locations = join_locations(&candidate.track, &donor.track, &distances, opening,
                        score.progress, preview, transition);
                    if index < 3 && early + 3. < opening {
                        locations.extend(join_locations(&candidate.track, &donor.track, &distances, early,
                            score.progress, preview, transition).into_iter().filter(|&at| at + 1. < opening));
                    }
                    for (at, length) in locations.into_iter().flat_map(|at| scales.iter().map(move |scale| (at, transition * scale))) {
                        if let Some((track, actions)) = join_timed_suffix((&candidate.track, &candidate.actions),
                            (&donor.track, &donor.actions), &distances, at, length)
                            && track.road[at.ceil() as usize..].iter().zip(&candidate.track.road[at.ceil() as usize..])
                                .any(|(new, old)| new[..2] != old[..2])
                            && valid_route_edits(&actions, (n - 1) as f32, route.shift_model.gear_count, route.max_ticks)
                        {
                            joined.push((track, actions));
                            joined_opening_early_trials += usize::from(at < opening);
                            unchanged_approach_joins += usize::from(index == 0);
                        }
                    }
                }
            }
            if !joined.is_empty() {
                let originals = joined.len();
                let mut ranking = Vec::<(usize, f32, f64)>::new();
                let mut incomplete = Vec::<(usize, u32, f32, f32)>::new();
                for first in [0, originals] {
                    if first == originals {
                        if !ranking.is_empty() || deadline.saturating_duration_since(Instant::now()) < Duration::from_secs(28) {
                            break;
                        }
                        incomplete.sort_unstable_by(|a, b| b.1.cmp(&a.1).then(b.2.total_cmp(&a.2)).then(b.3.total_cmp(&a.3)));
                        for (id, _, _, _) in incomplete.drain(..).take(2) {
                            let (track, actions) = &joined[id];
                            let row = evaluate(self, track, actions)?;
                            cpu_checks += 1;
                            if row.time_s.is_some() { continue; }
                            let parent = ribbon.adopt_policy(track.clone(), actions.clone(), approach.grip, self.initial.position);
                            let mut repairs = Vec::new();
                            recover_release(&mut repairs, &ribbon, &parent, &bounds, &distances, &row,
                                &route.gates, self.initial.position, recovery_braking, [1., 1.]);
                            joined.extend(repairs.into_iter().filter_map(|candidate| {
                                valid_route_edits(&candidate.actions, (n - 1) as f32, route.shift_model.gear_count, route.max_ticks)
                                    .then_some((candidate.track, candidate.actions))
                            }));
                        }
                        joined_opening_repair_trials = joined.len() - originals;
                    }
                    if first == joined.len() { break; }
                    let base = &joined[0].0;
                    let (rows, speeds, elapsed) = gpu.screen_flying_trials((&base.road, &base.edges),
                        joined[first..].iter().map(|(track, actions)| (track.road.as_slice(), track.edges.as_slice(), actions.as_slice())),
                        start_gate)?;
                    trials += rows.len();
                    batches += 1;
                    joined_opening_trials += rows.len();
                    timing.add(&elapsed);
                    for (offset, (row, &speed)) in rows.iter().zip(speeds).enumerate() {
                        if (row.outcome.gates as usize) < approach_route.gates.len() || !speed.is_finite() || speed <= 0. { continue; }
                        let kmh = f64::from(speed) * 3.6;
                        joined_opening_best_kmh = Some(joined_opening_best_kmh.map_or(kmh, |old: f64| old.max(kmh)));
                        if f64::from(speed) < join_entry_floor { continue; }
                        let id = first + offset;
                        let score = Score::from_timing(row.outcome.time_s, row.split_s, row.outcome.off_asphalt != 0,
                            row.outcome.gates, row.outcome.progress);
                        if let Some(lap) = score.lap_s {
                            ranking.push((id, speed, lap));
                        } else if first == 0 {
                            incomplete.push((id, score.gates, score.progress, speed));
                        }
                    }
                }
                joined_opening_fast_on_gpu = ranking.iter().filter(|&&(_, speed, _)| f64::from(speed) > fastest_complete).count();
                ranking.sort_unstable_by(|a, b| b.1.total_cmp(&a.1).then(a.2.total_cmp(&b.2)).then(a.0.cmp(&b.0)));
                let mut finalists: Vec<_> = ranking.iter().take(6).copied().collect();
                ranking.sort_unstable_by(|a, b| a.2.total_cmp(&b.2).then(b.1.total_cmp(&a.1)).then(a.0.cmp(&b.0)));
                for trial in ranking {
                    if finalists.len() == 12 { break; }
                    if finalists.iter().all(|row| row.0 != trial.0) { finalists.push(trial); }
                }
                for (id, _, gpu_time) in finalists {
                    if deadline.saturating_duration_since(Instant::now()) < Duration::from_secs(20) { break; }
                    let (track, actions) = &joined[id];
                    let mut times = Vec::new();
                    let mut minimum_entry = f64::INFINITY;
                    let evaluations = evaluate_matched(self, track, actions)?;
                    cpu_checks += evaluations.len();
                    for (index, row) in evaluations.into_iter().enumerate() {
                        let Some((time, speed)) = row.time_s.zip(row.start_crossing_s)
                            .map(|(finish, start)| finish - start).zip(row.start_crossing_speed_m_s) else { break; };
                        if index == 0 {
                            retain_release_option(&mut release_options, track, actions, time, speed);
                        }
                        times.push(time);
                        minimum_entry = minimum_entry.min(speed);
                    }
                    if times.len() == releases.len() && minimum_entry >= join_entry_floor
                        && (times[0] - gpu_time).abs() <= 0.10
                    {
                        shortlisted.push(QualifiedLap { times, gpu_time, minimum_entry,
                            track: track.clone(), actions: actions.clone() });
                        joined_opening_qualified += 1;
                    }
                }
                eprintln!("Joined opening: {joined_opening_trials} trials, {joined_opening_fast_on_gpu} faster CUDA laps, {joined_opening_qualified} matched");
            }
        }
        let fastest_complete = shortlisted.iter().map(|row| row.minimum_entry).fold(fastest_complete, f64::max);
        let entry_floor = (fastest_complete - ENTRY_SPEED_TOLERANCE_M_S).max(0.);
        eprintln!("Flying lap entry floor {:.3} km/h from complete matched releases", entry_floor * 3.6);
        shortlisted.sort_by(|a, b| compare_flying_times(&a.times, &b.times));
        let winner = shortlisted.iter().position(|row| row.minimum_entry >= entry_floor)
            .ok_or("no complete candidate preserved the start-speed floor")?;
        let matched_release_benchmark = if bench_matched {
            let policies: Vec<_> = shortlisted.iter().take(12).collect();
            let base = &policies[0].track;
            let began = Instant::now();
            let (rows, speeds, _) = gpu.screen_flying_matched((&base.road, &base.edges), policies.iter().map(|candidate| {
                (candidate.track.road.as_slice(), candidate.track.edges.as_slice(), candidate.actions.as_slice())
            }), start_gate)?;
            let cuda_s = began.elapsed().as_secs_f64();
            if rows.len() != policies.len() * releases.len() || speeds.len() != rows.len() {
                return Err("CUDA did not return every matched-release lap and crossing speed".into());
            }
            let cases: Vec<_> = policies.iter().flat_map(|&policy| releases.iter().map(move |release| (policy, release))).collect();
            let run_cpu = |&(policy, release): &(&QualifiedLap, &RouteRelease)| -> Result<_, &'static str> {
                let cpu = evaluate_release(self, &policy.track, &policy.actions, release, false)?;
                Ok((cpu.time_s.zip(cpu.start_crossing_s).map(|(finish, start)| finish - start), cpu.start_crossing_speed_m_s))
            };
            let cpu_start = Instant::now();
            let sequential = cases.iter().map(run_cpu).collect::<Result<Vec<_>, _>>()?;
            let cpu_s = cpu_start.elapsed().as_secs_f64();
            let parallel_start = Instant::now();
            let workers = std::thread::available_parallelism().map_or(1, usize::from).min(8);
            let mut parallel = Vec::with_capacity(cases.len());
            for batch in cases.chunks(workers) {
                let output = std::thread::scope(|scope| {
                    let jobs: Vec<_> = batch.iter().map(|case| scope.spawn(|| run_cpu(case))).collect();
                    jobs.into_iter().map(|job| job.join().expect("matched release worker")).collect::<Result<Vec<_>, _>>()
                })?;
                parallel.extend(output);
            }
            let parallel_cpu_s = parallel_start.elapsed().as_secs_f64();
            if parallel != sequential { return Err("the serial and parallel Rust matched releases differed".into()); }
            let qualification_start = Instant::now();
            let mut qualification = Vec::with_capacity(cases.len());
            for policy in policies {
                qualification.extend(evaluate_matched(self, &policy.track, &policy.actions)?.into_iter().map(|row| {
                    (row.time_s.zip(row.start_crossing_s).map(|(finish, start)| finish - start), row.start_crossing_speed_m_s)
                }));
            }
            let qualification_cpu_s = qualification_start.elapsed().as_secs_f64();
            if qualification != sequential { return Err("the matched qualification differed from serial evaluation".into()); }
            let mut benchmark = MatchedReleaseBenchmark { rollouts: rows.len(), cpu_s, parallel_cpu_s, qualification_cpu_s, cuda_s,
                max_lap_difference_s: 0., max_entry_difference_m_s: 0., disagreements: 0 };
            for ((cpu_time, cpu_speed), (modeled, &gpu_speed)) in sequential.into_iter().zip(rows.iter().zip(speeds)) {
                let gpu_time = Score::from_timing(modeled.outcome.time_s, modeled.split_s,
                    modeled.outcome.off_asphalt != 0, modeled.outcome.gates, modeled.outcome.progress).lap_s;
                let lap_difference = cpu_time.zip(gpu_time).map(|(cpu, gpu)| (cpu - gpu).abs());
                let speed_difference = cpu_speed.map(|speed| (speed - f64::from(gpu_speed)).abs());
                if let Some(delta) = lap_difference {
                    benchmark.max_lap_difference_s = benchmark.max_lap_difference_s.max(delta);
                }
                if let Some(delta) = speed_difference {
                    benchmark.max_entry_difference_m_s = benchmark.max_entry_difference_m_s.max(delta);
                }
                benchmark.disagreements += usize::from(lap_difference.is_none_or(|delta| delta > 0.10)
                    || speed_difference.is_none_or(|delta| delta > ENTRY_SPEED_TOLERANCE_M_S));
            }
            eprintln!("CUDA matched release comparison: {}", serde_json::to_string(&benchmark)?);
            Some(benchmark)
        } else { None };
        let QualifiedLap { times: mut release_laps_s, gpu_time: mut gpu_lap_s, mut track, mut actions, .. } =
            shortlisted.remove(winner);
        let (mut circuit_trials, mut circuit_qualified, mut circuit_selected) = (0, 0, false);
        let mut circuit_combined_trials = 0;
        let mut circuit_multi_window_trials = 0;
        let mut circuit_compatible_windows = 0;
        let mut circuit_gpu_s = None;
        if deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(100)
            && let Some([timed_start, _]) = timed
        {
            let reference = evaluate(self, &track, &actions)?;
            cpu_checks += 1;
            let mut field = self.flying_circuit_trials(&ribbon, (&track, &actions), reference.trace.as_deref().unwrap_or_default(),
                &distances, timed_start, recovery_braking)?;
            let valid = |trial: &super::aggressive::CircuitTrial| valid_route_edits(&trial.plan, (trial.track.road.len() - 1) as f32,
                route.shift_model.gear_count, route.max_ticks);
            field.retain(valid);
            if !field.is_empty() {
                let singles = field.len();
                let mut ranked = Vec::<(f64, usize, f64)>::new();
                let mut eligible = Vec::<(f64, f32, [f32; 2], usize)>::new();
                for first in [0, singles] {
                    if first == singles {
                        if deadline.saturating_duration_since(Instant::now()) < Duration::from_secs(90) { break; }
                        eligible.sort_unstable_by(|a, b| a.0.total_cmp(&b.0).then(b.1.total_cmp(&a.1)).then(a.3.cmp(&b.3)));
                        let mut partners = Vec::<([f32; 2], usize)>::new();
                        for &(_, _, [from, to], id) in &eligible {
                            if partners.iter().all(|&([lo, hi], _)| to.ceil() < lo.floor() || hi.ceil() < from.floor()) {
                                partners.push(([from, to], id));
                                if partners.len() == 8 { break; }
                            }
                        }
                        circuit_compatible_windows = partners.len();
                        let max_windows = if deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(105) {
                            partners.len() as u32
                        } else { 2 };
                        for group in 1_usize..(1 << partners.len()) {
                            let count = group.count_ones();
                            if !(2..=max_windows).contains(&count) { continue; }
                            let parts = partners.iter().enumerate().filter_map(|(bit, &(_, id))| {
                                (group & (1 << bit) != 0).then(|| &field[id])
                            });
                            if let Some(trial) = super::aggressive::CircuitTrial::combine(parts, (&track, &actions)).filter(valid) {
                                field.push(trial);
                                circuit_multi_window_trials += usize::from(count > 2);
                            }
                        }
                        circuit_combined_trials = field.len() - singles;
                    }
                    if field.len() == first { break; }
                    let (rows, speeds, elapsed) = gpu.screen_flying_trials((&track.road, &track.edges), field[first..].iter()
                        .map(|trial| (trial.track.road.as_slice(), trial.track.edges.as_slice(), trial.plan.as_slice())), start_gate)?;
                    timing.add(&elapsed);
                    circuit_gpu_s = Some(circuit_gpu_s.unwrap_or(0.) + elapsed.kernel_sync_s);
                    batches += 1;
                    circuit_trials += rows.len();
                    trials += rows.len();
                    for (offset, (row, &entry)) in rows.iter().zip(speeds).enumerate() {
                        let entry = f64::from(entry);
                        if !entry.is_finite() || entry < entry_floor { continue; }
                        let id = first + offset;
                        let time = Score::from_timing(row.outcome.time_s, row.split_s, row.outcome.off_asphalt != 0,
                            row.outcome.gates, row.outcome.progress).lap_s;
                        if let Some(time) = time { ranked.push((time, id, entry)); }
                        if let Some(window) = field[id].changed
                            && (time.is_some() || row.outcome.progress > window[1] + 1.)
                        {
                            eligible.push((time.unwrap_or(f64::INFINITY), row.outcome.progress, window, id));
                        }
                    }
                    ranked.sort_unstable_by(|a, b| a.0.total_cmp(&b.0).then(a.1.cmp(&b.1)));
                }
                for (estimated, id, entry) in ranked.into_iter().take(12) {
                    if deadline.saturating_duration_since(Instant::now()) < Duration::from_secs(80) { break; }
                    let (line, plan) = (&field[id].track, &field[id].plan);
                    let rows = evaluate_matched(self, line, plan)?;
                    cpu_checks += rows.len();
                    let matched = rows.iter().map(|row| {
                        row.time_s.zip(row.start_crossing_s).zip(row.start_crossing_speed_m_s)
                            .filter(|&(_, speed)| speed >= entry_floor)
                            .map(|((finish, start), _)| finish - start)
                    }).collect::<Option<Vec<_>>>();
                    let Some(times) = matched.filter(|times| times.len() == releases.len() && (times[0] - estimated).abs() <= 0.10) else {
                        continue;
                    };
                    circuit_qualified += 1;
                    retain_release_option(&mut release_options, line, plan, times[0], entry);
                    if compare_flying_times(&times, &release_laps_s).is_lt() {
                        release_laps_s = times;
                        gpu_lap_s = estimated;
                        track = line.clone();
                        actions = plan.clone();
                        circuit_selected = true;
                    }
                }
                eprintln!("Circuit search: {circuit_trials} CUDA trials, {circuit_qualified} matched laps; best {:.3} s", release_laps_s[0]);
            }
        }
        let mut pace_windows = Vec::new();
        if deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(35)
            && let Some([crossing, _]) = timed
        {
            let now = Instant::now();
            let allowance = (deadline - now).mul_f64(0.45).min(Duration::from_secs(55));
            let pace_deadline = now + allowance;
            let reference = evaluate(self, &track, &actions)?;
            cpu_checks += 1;
            let trace = reference.trace.as_deref().unwrap_or_default();
            let mut previous = [self.initial.position[0], self.initial.position[2]];
            let mut gate_stations = Vec::new();
            for row in trace {
                let Some(gate) = route.gates.get(gate_stations.len()) else { break; };
                if gate.crossing(previous, row.position).is_some() { gate_stations.push(row.phase); }
                previous = row.position;
            }
            let grip = [f64::from(self.side_grip * self.chassis.gravity[1].abs() / self.chassis.mass), recovery_braking];
            for focus in pace_loss_windows(trace, &distances, crossing, recovery_braking) {
                if pace_deadline.saturating_duration_since(Instant::now()) < Duration::from_secs(5) { break; }
                let at = metres_to_phase(&distances, focus.loss_m);
                let to = metres_to_phase(&distances, focus.end_m);
                let exit_gate = gate_stations.partition_point(|&phase| phase < to) + 1;
                if exit_gate > gate_stations.len() || exit_gate >= route.gates.len() { continue; }
                let leader = ribbon.adopt_policy(track.clone(), actions.clone(), grip, self.initial.position);
                let mut field = regenerate_pace_window(&ribbon, &leader, &bounds, &distances, focus, self.initial.position);
                let valid = |trial: &Candidate| valid_route_edits(&trial.actions, (n - 1) as f32,
                    route.shift_model.gear_count, route.max_ticks);
                field.retain(valid);
                if field.is_empty() { continue; }
                let mut early_faster_exits = 0;
                let mut early_baseline = None;
                let mut faster_parents = Vec::new();
                let mut expanded = 0;
                let mut promising = vec![false; field.len()];
                let early_phase = metres_to_phase(&distances, focus.loss_m + focus.preview_m);
                let early_gate = gate_stations.partition_point(|&phase| phase < early_phase) + 1;
                if early_gate < exit_gate {
                    let early_m = phase_to_metres(&distances, gate_stations[early_gate - 1]);
                    let begin = (early_m - 0.3 * focus.preview_m).max(focus.loss_m);
                    let width = focus.end_m - begin;
                    if width >= 2.5 * focus.preview_m {
                        let (rows, speeds, elapsed) = gpu.screen_flying_on((&track.road, &track.edges),
                            field.iter().chain(std::iter::once(&leader)).map(|trial|
                                (trial.track.road.as_slice(), trial.track.edges.as_slice(), trial.actions.as_slice())),
                            Some(&route.gates[..early_gate]), start_gate)?;
                        timing.add(&elapsed);
                        batches += 1;
                        trials += rows.len();
                        let mut ranked: Vec<_> = rows.iter().zip(speeds).enumerate().filter_map(|(i, (row, &entry))| {
                            (row.outcome.gates as usize == early_gate && f64::from(entry) >= entry_floor).then(||
                                Score::from_timing(row.outcome.time_s, row.split_s, row.outcome.off_asphalt != 0,
                                    row.outcome.gates, row.outcome.progress).lap_s.map(|time| (i, time))).flatten()
                        }).collect();
                        if let Some((_, baseline)) = ranked.last().filter(|row| row.0 == field.len()).copied() {
                            ranked.pop();
                            early_baseline = Some(baseline);
                            for &(id, _) in ranked.iter().filter(|row| row.1 < baseline) {
                                promising[id] = true;
                                faster_parents.push(id);
                                early_faster_exits += 1;
                            }
                        }
                        ranked.sort_by(|a, b| a.1.total_cmp(&b.1));
                        let next = PaceWindow { start_m: begin, loss_m: begin + width * 0.5,
                            end_m: focus.end_m, preview_m: focus.preview_m };
                        let mut successors = Vec::new();
                        let mut parents = Vec::<usize>::new();
                        for (i, _) in ranked {
                            if parents.iter().any(|&parent| !distinct_line(&field[i].track, &field[parent].track)) { continue; }
                            parents.push(i);
                            let before = successors.len();
                            successors.extend(regenerate_pace_window(&ribbon, &field[i], &bounds, &distances, next,
                                self.initial.position).into_iter().filter(valid));
                            promising.resize(promising.len() + successors.len() - before, promising[i]);
                            if parents.len() == 2 { break; }
                        }
                        expanded = successors.len();
                        field.extend(successors);
                    }
                }
                field.push(leader);
                let (rows, speeds, elapsed) = gpu.screen_flying_on((&track.road, &track.edges),
                    field.iter().map(|trial| (trial.track.road.as_slice(), trial.track.edges.as_slice(), trial.actions.as_slice())),
                    Some(&route.gates[..exit_gate]), start_gate)?;
                timing.add(&elapsed);
                batches += 1;
                trials += rows.len();
                let split = |i: usize| {
                    let row = &rows[i];
                    (row.outcome.gates as usize == exit_gate && f64::from(speeds[i]) >= entry_floor).then(||
                        Score::from_timing(row.outcome.time_s, row.split_s, row.outcome.off_asphalt != 0,
                            row.outcome.gates, row.outcome.progress).lap_s).flatten()
                };
                let Some(baseline) = split(field.len() - 1) else { continue; };
                let mut exits: Vec<_> = (0..field.len() - 1).filter_map(|i| split(i).map(|time| (i, baseline - time))).collect();
                let mut incomplete: Vec<_> = rows.iter().zip(speeds).take(promising.len()).enumerate()
                    .filter_map(|(i, (row, &entry))| (promising[i] && f64::from(entry) >= entry_floor
                        && row.outcome.gates as usize >= early_gate && split(i).is_none())
                        .then_some((i, row.outcome.gates, row.outcome.progress))).collect();
                incomplete.sort_by(|a, b| faster_parents.contains(&b.0).cmp(&faster_parents.contains(&a.0))
                    .then(b.1.cmp(&a.1)).then(b.2.total_cmp(&a.2)));
                let mut window_repairs = Vec::new();
                let mut state_repairs = Vec::new();
                let strongest = incomplete.first().map(|entry| entry.0);
                let wheelbase = ribbon.wheels.iter().map(|wheel| wheel[0]).fold(f64::NEG_INFINITY, f64::max)
                    - ribbon.wheels.iter().map(|wheel| wheel[0]).fold(f64::INFINITY, f64::min);
                let clean_shift = (0.65 * wheelbase).max(0.5);
                for (i, _, _) in incomplete.into_iter().take(3) {
                    if pace_deadline.saturating_duration_since(Instant::now()) < Duration::from_secs(7) { break; }
                    let candidate = &field[i];
                    let failed = evaluate(self, &candidate.track, &candidate.actions)?;
                    cpu_checks += 1;
                    let before = state_repairs.len();
                    if let Some(trace) = failed.trace.as_deref()
                        && let Some(gate_tick) = gate_trace_index(trace, &route.gates[..early_gate], self.initial.position)
                    {
                        let previous = gate_tick.saturating_sub((0.20 / STEP).round() as usize);
                        let handover = drive.as_ref().map(|_| controller_handover(&trace[..=gate_tick], &candidate.actions));
                        for (tick, handover) in [(gate_tick, handover), (previous, None)] {
                            state_repairs.extend(state_continuations(&ribbon, candidate, field.last().unwrap(), &bounds,
                                &distances, &trace[tick], gate_stations[exit_gate - 1], drive.as_ref(), self.initial.position, handover)
                                .into_iter().filter(valid));
                        }
                    }
                    if state_repairs.len() == before {
                        recover_release_after(&mut window_repairs, &ribbon, candidate, &bounds, &distances, &failed,
                            &route.gates, self.initial.position, recovery_braking, [1., 1.], early_phase);
                    }
                }
                window_repairs.retain(valid);
                let in_window_repairs = window_repairs.len();
                let before_clean = state_repairs.len();
                if let Some(id) = strongest && let Some(drive) = drive.as_ref()
                    && pace_deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(8)
                {
                    // A quicker split can arrive with no controllable exit.
                    // Explore the same successor from the verified clean state as well.
                    let leader = field.last().unwrap();
                    let clean = evaluate(self, &leader.track, &leader.actions)?;
                    cpu_checks += 1;
                    if let Some(trace) = clean.trace.as_deref()
                        && let Some(tick) = gate_trace_index(trace, &route.gates[..early_gate], self.initial.position)
                    {
                        let mut guard = controller_handover(&trace[..=tick], &leader.actions);
                        guard.reference_shift_m = Some(clean_shift);
                        state_repairs.extend(state_continuations(&ribbon, leader, &field[id], &bounds, &distances,
                            &trace[tick], gate_stations[exit_gate - 1], Some(drive), self.initial.position, Some(guard))
                            .into_iter().filter(valid));
                    }
                }
                let state_from_clean_entry = state_repairs.len() - before_clean;
                let state_trial_count = state_repairs.len();
                let mut state_early_legal = 0;
                let mut state_retained_gain = 0;
                if let Some(reference_time) = early_baseline && !state_repairs.is_empty() {
                    let (rows, speeds, elapsed) = gpu.screen_flying_on((&track.road, &track.edges),
                        state_repairs.iter().map(|trial| (trial.track.road.as_slice(), trial.track.edges.as_slice(), trial.actions.as_slice())),
                        Some(&route.gates[..early_gate]), start_gate)?;
                    timing.add(&elapsed);
                    batches += 1;
                    trials += rows.len();
                    let early_times: Vec<_> = rows.iter().zip(speeds).map(|(row, &entry)| {
                        if row.outcome.gates as usize != early_gate || f64::from(entry) < entry_floor || !entry.is_finite() { return None; }
                        Score::from_timing(row.outcome.time_s, row.split_s, row.outcome.off_asphalt != 0,
                            row.outcome.gates, row.outcome.progress).lap_s
                    }).collect();
                    state_early_legal = early_times.iter().flatten().count();
                    state_retained_gain = early_times.iter().flatten().filter(|&&time| time < reference_time).count();
                    // Preview can change the approach. Compare both segments
                    // together at the linked exit before accepting the cost.
                    state_repairs = state_repairs.into_iter().zip(early_times).filter_map(|(trial, time)| time.map(|_| trial)).collect();
                    window_repairs.extend(state_repairs);
                }
                let mut state_legal_exits = 0;
                let mut state_surface_failures = 0;
                let mut state_furthest_gate = 0;
                let mut state_refined = 0;
                let mut state_refined_legal = 0;
                let incumbent_id = field.len() - 1;
                let first_state = field.len() + in_window_repairs;
                for wave in 0..2 {
                    if window_repairs.is_empty() { break; }
                    let (rows, speeds, elapsed) = gpu.screen_flying_on((&track.road, &track.edges),
                        window_repairs.iter().map(|trial| (trial.track.road.as_slice(), trial.track.edges.as_slice(), trial.actions.as_slice())),
                        Some(&route.gates[..exit_gate]), start_gate)?;
                    timing.add(&elapsed);
                    batches += 1;
                    trials += rows.len();
                    exits.extend(rows.iter().zip(speeds).enumerate().filter_map(|(i, (row, &entry))| {
                        let state = wave > 0 || i >= in_window_repairs;
                        if state {
                            state_surface_failures += usize::from(row.outcome.off_asphalt != 0);
                            state_furthest_gate = state_furthest_gate.max(row.outcome.gates);
                        }
                        if row.outcome.gates as usize != exit_gate || f64::from(entry) < entry_floor || !entry.is_finite() { return None; }
                        let time = Score::from_timing(row.outcome.time_s, row.split_s, row.outcome.off_asphalt != 0,
                            row.outcome.gates, row.outcome.progress).lap_s?;
                        state_legal_exits += usize::from(state);
                        state_refined_legal += usize::from(wave > 0);
                        Some((field.len() + i, baseline - time))
                    }));
                    field.append(&mut window_repairs);
                    if wave == 0 && let Some(drive) = drive.as_ref()
                        && pace_deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(9)
                        && exits.iter().all(|exit| exit.1 <= 0.)
                        && let Some(&(id, _)) = exits.iter().filter(|exit| exit.0 >= first_state)
                            .max_by(|a, b| a.1.total_cmp(&b.1))
                    {
                        // A legal close result is a better starting point than
                        // repeating guesses around an unreachable fast entry.
                        let seed = &field[id];
                        let replay = evaluate(self, &seed.track, &seed.actions)?;
                        cpu_checks += 1;
                        if let Some(trace) = replay.trace.as_deref()
                            && let Some(tick) = gate_trace_index(trace, &route.gates[..early_gate], self.initial.position)
                        {
                            let earlier = tick.saturating_sub((0.48 / STEP).round() as usize);
                            let mut guard = controller_handover(&trace[..=tick], &seed.actions);
                            guard.reference_shift_m = Some(clean_shift);
                            for (tick, guard) in [(tick, Some(guard)), (earlier, None)] {
                                window_repairs.extend(state_continuations(&ribbon, seed, &field[incumbent_id],
                                    &bounds, &distances, &trace[tick], gate_stations[exit_gate - 1], Some(drive),
                                    self.initial.position, guard).into_iter().filter(valid));
                            }
                        }
                        state_refined = window_repairs.len();
                    }
                }
                exits.sort_by(|a, b| b.1.total_cmp(&a.1));
                let mut report = PaceWindowReport { stations: [metres_to_phase(&distances, focus.start_m), to], exit_gate,
                    screened: field.len() - 1, early_faster_exits, expanded, legal_exits: exits.len(),
                    faster_exits: exits.iter().take_while(|exit| exit.1 > 0.).count(), best_exit_gain_s: exits.first().map(|exit| exit.1),
                    in_window_repairs, state_continuations: state_trial_count, state_from_clean_entry, state_early_legal,
                    state_retained_gain, state_legal_exits, state_surface_failures, state_furthest_gate,
                    state_refined, state_refined_legal, continuation_repairs: 0, matched_improvements: 0 };
                let mut finalists: Vec<_> = exits.into_iter().take(report.faster_exits.min(4)).map(|(i, _)| field[i].clone()).collect();
                for first in [0, finalists.len()] {
                    if first == finalists.len() || pace_deadline.saturating_duration_since(Instant::now()) < Duration::from_secs(3) { break; }
                    let (rows, speeds, elapsed) = gpu.screen_flying_trials((&track.road, &track.edges),
                        finalists[first..].iter().map(|trial| (trial.track.road.as_slice(), trial.track.edges.as_slice(), trial.actions.as_slice())),
                        start_gate)?;
                    timing.add(&elapsed);
                    batches += 1;
                    trials += rows.len();
                    let mut repairs = Vec::new();
                    for (i, (row, &entry)) in rows.iter().zip(speeds).enumerate() {
                        if f64::from(entry) < entry_floor || !entry.is_finite() { continue; }
                        let candidate = &finalists[first + i];
                        let score = Score::from_timing(row.outcome.time_s, row.split_s, row.outcome.off_asphalt != 0,
                            row.outcome.gates, row.outcome.progress);
                        if let Some(time) = score.lap_s {
                            if time >= release_laps_s[0] { continue; }
                            let matched = evaluate_matched(self, &candidate.track, &candidate.actions)?;
                            cpu_checks += matched.len();
                            let times: Option<Vec<_>> = matched.iter().map(|row| {
                                row.time_s.zip(row.start_crossing_s).zip(row.start_crossing_speed_m_s)
                                    .filter(|&(_, speed)| speed >= entry_floor)
                                    .map(|((finish, start), _)| finish - start)
                            }).collect();
                            if let Some(times) = times.filter(|times| times.len() == releases.len()
                                && (times[0] - time).abs() <= 0.10 && compare_flying_times(times, &release_laps_s).is_lt())
                            {
                                report.matched_improvements += 1;
                                release_laps_s = times;
                                gpu_lap_s = time;
                                track = candidate.track.clone();
                                actions = candidate.actions.clone();
                            }
                        } else if first == 0 && score.gates as usize >= exit_gate {
                            let failed = evaluate(self, &candidate.track, &candidate.actions)?;
                            cpu_checks += 1;
                            recover_release_after(&mut repairs, &ribbon, candidate, &bounds, &distances, &failed,
                                &route.gates, self.initial.position, recovery_braking, [1., 1.], at);
                        }
                    }
                    repairs.retain(valid);
                    report.continuation_repairs += repairs.len();
                    finalists.extend(repairs);
                }
                eprintln!("Replanned pace window: {report:?}");
                pace_windows.push(report);
            }
        }
        let mut sector_search = None;
        let mut sector_export_selected = false;
        let (mut continuation_joins, mut successful_continuation_joins) = (0, 0);
        let mut sector_passes = 0;
        let mut four_turn_candidates = 0;
        let mut dry_passes = 0;
        let mut recombined_timed_suffix = false;
        let nominal_alternate = release_options.iter().filter(|option| {
            option.lap_s < release_laps_s[0] && distinct_line(&option.track, &track)
        }).min_by(|a, b| a.lap_s.total_cmp(&b.lap_s).then(b.entry.total_cmp(&a.entry)));
        let mut nominal_seed = None;
        if let Some(option) = nominal_alternate {
            if option.entry >= entry_floor {
                nominal_seed = Some((option.track.clone(), option.actions.clone()));
            } else if deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(20)
                && let (Some([crossing, _]), Some(opening)) = (timed, opening_phase)
            {
                let transition = entry_floor * 0.48 + entry_floor * entry_floor / (4. * recovery_braking.max(1.));
                let early = crossing + (0.32 * entry_floor as f32).max(4.) + 1.;
                let mut best = None::<(Score, Track, Vec<RouteEdit>)>;
                for at in [early, opening] {
                    for scale in [0.75, 1.20] {
                        let Some((line, controls)) = join_timed_suffix((&track, &actions), (&option.track, &option.actions),
                            &distances, at, scale * transition) else { continue; };
                        if line.road[at.ceil() as usize..].iter().zip(&track.road[at.ceil() as usize..])
                            .all(|(new, old)| new[..2] == old[..2])
                            || !valid_route_edits(&controls, (n - 1) as f32, route.shift_model.gear_count, route.max_ticks)
                        { continue; }
                        let row = evaluate_release(self, &line, &controls, &release, false)?;
                        cpu_checks += 1;
                        if row.start_crossing_speed_m_s.is_none_or(|speed| speed < entry_floor) { continue; }
                        let score = Score::from_timing(row.time_s.unwrap_or(-1.), row.start_crossing_s.unwrap_or(-1.),
                            row.first_off_asphalt.is_some(), row.gates_crossed as u32, row.progress_index);
                        if best.as_ref().is_none_or(|(old, _, _)| score.compare(*old).is_gt()) {
                            best = Some((score, line, controls));
                        }
                    }
                }
                nominal_seed = best.map(|(_, line, controls)| (line, controls));
                recombined_timed_suffix = nominal_seed.is_some();
            }
        }
        let nominal_alternate_seed = nominal_seed.is_some();
        let mut alternate = nominal_seed
            .or_else(|| shortlisted.into_iter().filter(|donor| distinct_line(&donor.track, &track)).find_map(|donor| {
                if donor.minimum_entry >= entry_floor { return Some((donor.track, donor.actions)); }
                let transition = entry_floor * 0.48 + entry_floor * entry_floor / (4. * recovery_braking.max(1.));
                let merged = join_timed_suffix((&track, &actions), (&donor.track, &donor.actions),
                    &distances, opening_phase?, transition)?;
                recombined_timed_suffix = true;
                Some(merged)
            }));
        // Late sector checks can finish below the final replan's entry budget.
        let sector_deadline = if timed.is_some() { deadline - Duration::from_secs(5) } else { deadline };
        while sector_deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(13) && dry_passes < 2 {
            let mut sector_route = route.clone();
            sector_route.plans = vec![actions.clone()];
            sector_route.launches = vec![None];
            self.track = Some(track.clone());
            let (times, report) = self.optimize_flying_sectors(&mut sector_route, &releases, release_laps_s.clone(), &ribbon,
                (start, entry_floor), sector_deadline, alternate.take(), sector_passes,
                |candidates, _, gates, _| {
                    let base = &candidates[0].0;
                    let (rows, speeds, elapsed) = gpu.screen_flying_on((&base.road, &base.edges),
                        candidates.iter().map(|(track, actions)| (track.road.as_slice(), track.edges.as_slice(), actions.as_slice())),
                        Some(gates), start_gate).map_err(|error| {
                            eprintln!("CUDA gate window failed: {error}");
                            "CUDA gate window screening failed"
                        })?;
                    timing.add(&elapsed);
                    trials += rows.len();
                    batches += 1;
                    let scores: Vec<_> = rows.iter().enumerate().map(|(id, r)| {
                        if speeds.get(id).is_some_and(|&speed| f64::from(speed) + ENTRY_SPEED_TOLERANCE_M_S < entry_floor) {
                            return None;
                        }
                        Score::from_timing(r.outcome.time_s, r.split_s, r.outcome.off_asphalt != 0,
                            r.outcome.gates, r.outcome.progress).lap_s
                    }).collect();
                    if gates.len() == route.gates.len() {
                        let qualified = scores.iter().zip(speeds).enumerate().filter_map(|(id, (time, &entry))| {
                            (entry.is_finite() && entry > 0.).then_some((id, (*time)?, f64::from(entry)))
                        });
                        let fastest_lap = qualified.clone().min_by(|a, b| a.1.total_cmp(&b.1).then(b.2.total_cmp(&a.2)));
                        let fastest_entry = qualified.max_by(|a, b| a.2.total_cmp(&b.2).then(b.1.total_cmp(&a.1)));
                        for (id, time, entry) in [fastest_lap, fastest_entry].into_iter().flatten() {
                            let (track, actions) = &candidates[id];
                            retain_release_option(&mut release_options, track, actions, time, entry);
                        }
                    }
                    Ok(Some(scores))
                })?;
            sector_passes += 1;
            dry_passes += 1;
            let (join_trials, successful_joins) = report.continuation_join_counts();
            continuation_joins += join_trials;
            successful_continuation_joins += successful_joins;
            four_turn_candidates += report.four_turn_candidate_count();
            sector_search = Some(report);
            if compare_flying_times(&times, &release_laps_s).is_lt() {
                let time = times[0];
                let chosen = self.track.as_ref().unwrap();
                let plan = &sector_route.plans[0];
                let (rows, speeds, elapsed) = gpu.screen_flying_trials((&chosen.road, &chosen.edges),
                    std::iter::once((chosen.road.as_slice(), chosen.edges.as_slice(), plan.as_slice())), start_gate)?;
                timing.add(&elapsed);
                trials += rows.len();
                batches += 1;
                let r = &rows[0];
                if let Some(gpu_time) = Score::from_timing(r.outcome.time_s, r.split_s, r.outcome.off_asphalt != 0,
                    r.outcome.gates, r.outcome.progress).lap_s.filter(|gpu_time| (gpu_time - time).abs() <= 0.10) {
                    if let Some(&entry) = speeds.first().filter(|&&entry| entry.is_finite() && entry > 0.) {
                        retain_release_option(&mut release_options, chosen, plan, time, f64::from(entry));
                    }
                    release_laps_s = times;
                    gpu_lap_s = gpu_time;
                    track = chosen.clone();
                    actions = plan.clone();
                    sector_export_selected = true;
                    dry_passes = 0;
                }
            }
        }
        let (mut final_replan_trials, mut final_replan_qualified, mut final_replan_selected) = (0, 0, false);
        let mut final_replan_power_trials = 0;
        if deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(8)
            && let Some([crossing, _]) = timed
        {
            let reference = evaluate(self, &track, &actions)?;
            cpu_checks += 1;
            let gravity = f64::from(self.chassis.gravity[1].abs() / self.chassis.mass);
            let grip = [f64::from(self.side_grip) * gravity, recovery_braking];
            let leader = ribbon.adopt_policy(track.clone(), actions.clone(), grip, self.initial.position);
            let trace = reference.trace.as_deref().unwrap_or_default();
            let mut field = Vec::new();
            if let Some(drive) = &drive {
                for loss in timed_power_losses(trace, crossing, drive, gravity, &distances, recovery_braking) {
                    smooth_power_line(&mut field, &ribbon, &leader, &bounds, &distances,
                        loss, recovery_braking, self.initial.position, 1.);
                }
                field.retain(|candidate| valid_route_edits(&candidate.actions, (n - 1) as f32,
                    route.shift_model.gear_count, route.max_ticks));
                final_replan_power_trials = field.len();
                timed_power_trials += final_replan_power_trials;
            }
            if let Some((event, _)) = trace.iter().enumerate().filter(|(_, row)| row.command_phase > crossing)
                .filter_map(|(i, row)| cap_braking_gap(&leader, row).map(|gap| (i, gap)))
                .filter(|&(_, gap)| gap > 0.)
                .max_by(|a, b| a.1.total_cmp(&b.1))
            {
                let row = &trace[event];
                let speed = f64::from(row.speed);
                let center = phase_to_metres(&distances, row.command_phase);
                let reach = speed * 0.55 + speed * speed / (2. * recovery_braking.max(1.));
                let from = metres_to_phase(&distances, center - reach).max(crossing);
                let to = metres_to_phase(&distances, center + 2. * reach);
                let first = trace[..event].iter().rposition(|row| row.phase < from).map_or(0, |i| i + 1);
                let last = trace[event + 1..].iter().position(|row| row.phase > to)
                    .map_or(trace.len(), |i| event + 1 + i);
                let focus = &trace[first..last];
                for short in [false, true] {
                    replan_braking(&mut field, &ribbon, &leader, &bounds, &distances, focus, short,
                        self.initial.position, recovery_braking, None);
                }
                let timed_first = trace.iter().position(|row| row.command_phase >= crossing).unwrap_or(trace.len());
                let (steering, turn_in) = steering_authority_trials(&mut field, &ribbon, &leader, &bounds,
                    &distances, &trace[timed_first..], self, recovery_braking, drive.as_ref());
                steering_authority_count += steering;
                turn_in_trials += turn_in;
            }
            field.retain(|candidate| valid_route_edits(&candidate.actions, (n - 1) as f32,
                route.shift_model.gear_count, route.max_ticks));
            if !field.is_empty() {
                let (rows, speeds, elapsed) = gpu.screen_flying_trials((&track.road, &track.edges),
                    field.iter().map(|candidate| (candidate.track.road.as_slice(), candidate.track.edges.as_slice(),
                        candidate.actions.as_slice())), start_gate)?;
                timing.add(&elapsed);
                batches += 1;
                trials += rows.len();
                final_replan_trials = rows.len();
                let mut ranked: Vec<_> = rows.iter().zip(speeds).enumerate().filter_map(|(id, (row, &entry))| {
                    let time = Score::from_timing(row.outcome.time_s, row.split_s, row.outcome.off_asphalt != 0,
                        row.outcome.gates, row.outcome.progress).lap_s?;
                    (f64::from(entry) >= entry_floor && time < release_laps_s[0]).then_some((id, time))
                }).collect();
                ranked.sort_by(|a, b| a.1.total_cmp(&b.1).then(a.0.cmp(&b.0)));
                for (id, device_time) in ranked.into_iter().take(4) {
                    if deadline.saturating_duration_since(Instant::now()) < Duration::from_secs(2) { break; }
                    let candidate = &field[id];
                    let rows = evaluate_matched(self, &candidate.track, &candidate.actions)?;
                    cpu_checks += rows.len();
                    let times = rows.iter().map(|row| {
                        row.time_s.zip(row.start_crossing_s).zip(row.start_crossing_speed_m_s)
                            .filter(|&(_, speed)| speed >= entry_floor)
                            .map(|((finish, start), _)| finish - start)
                    }).collect::<Option<Vec<_>>>();
                    let Some(times) = times.filter(|times| times.len() == releases.len() && (times[0] - device_time).abs() <= 0.10) else {
                        continue;
                    };
                    final_replan_qualified += 1;
                    if compare_flying_times(&times, &release_laps_s).is_lt() {
                        release_laps_s = times;
                        gpu_lap_s = device_time;
                        track = candidate.track.clone();
                        actions = candidate.actions.clone();
                        final_replan_selected = true;
                    }
                }
                eprintln!("Final joint replan: {final_replan_trials} CUDA trials, {final_replan_qualified} matched");
            }
        }
        let lap_s = release_laps_s[0];
        let row = evaluate(self, &track, &actions)?;
        if row.start_crossing_speed_m_s.is_none_or(|speed| speed < entry_floor) {
            return Err("selected lap did not preserve the measured start-speed floor".into());
        }
        if row.start_crossing_s.zip(row.time_s).map(|(start, finish)| finish - start)
            != lap_time(&row, &route.gates, start, self.initial.position) {
            return Err("direct flying clock disagrees with the selected full trace".into());
        }
        let start_tick = ((row.time_s.ok_or("selected lap did not finish")? - lap_s) / STEP).floor() as usize;
        let trace = row.trace.as_deref().unwrap_or_default();
        let modeled_start_kmh = row.start_crossing_speed_m_s.map(|speed| speed * 3.6);
        let release_alternatives: Vec<_> = release_options.into_iter()
            .filter(|option| option.track.road != track.road || option.actions != actions)
            .filter(|option| option.entry + ENTRY_SPEED_TOLERANCE_M_S >= entry_floor)
            .map(|option| FlyingAlternative { road: option.track.road, edges: option.track.edges, actions: option.actions })
            .collect();
        let release_alternative_count = release_alternatives.len();
        let modeled_first_four_s_braking_s = trace.get(start_tick..start_tick + 250).map(|samples| {
            samples.iter().filter(|r| r.brake_command > 0.03).count() as f64 * STEP
        });
        Ok(FlyingSearchReport { exploration_seed, exploration_temperature, regenerated_opening: refine,
            road: track.road, edges: track.edges, lap_s, gpu_lap_s, release_laps_s, gpu_trials: trials,
            actions, release_alternatives, release_alternative_count, gpu_batches: batches + opening_screen_batches,
            cpu_checks, search_s: began.elapsed().as_secs_f64(), timing, incumbent_lap_s,
            joint_trials: joint_count, braking_trials: braking_count, driven_line_trials: driven_line_count,
            steering_authority_trials: steering_authority_count, turn_in_trials,
            incumbent_model_gates, incumbent_model_off_asphalt, cold_seeds: cold_seed_count, extra_seed_rounds,
            load_aware_trials, grade_aware_trials,
            surface_aware_trials,
            time_shaped_lines,
            cold_seed_braking_trials, repair_parents, repair_trials, repair_qualified,
            first_batch_lap_s, first_batch_cold_seed_lap_s, run_up_transfers, run_up_refinements, opening_screen_trials,
            opening_refinement_trials, opening_extra_rounds, opening_linked_trials, opening_line_trials, opening_repair_trials,
            powered_corner_trials, corner_shift_trials, power_approaches,
            opening_exit_trials, opening_exit_retained, opening_exit_rejoins, opening_exit_gain_kmh,
            joined_opening_trials, joined_opening_early_trials, joined_opening_repair_trials, unchanged_approach_joins,
            joined_opening_qualified, joined_opening_best_kmh, joined_opening_fast_on_gpu,
            modeled_run_up_s: row.start_crossing_s.ok_or("selected lap has no run-up crossing")?,
            fastest_clean_approach_kmh: fastest_approach.as_ref().map(|(speed, _, _)| speed * 3.6),
            fastest_clean_approach_opening_s: fastest_approach_opening_s,
            opening_alternate_trials,
            short_lift_trials: short_lift_count, timed_power_trials,
            modeled_start_kmh, minimum_modeled_start_kmh: entry_floor * 3.6, modeled_first_four_s_braking_s,
            sector_search, sector_passes, four_turn_candidates,
            circuit_trials, circuit_combined_trials, circuit_multi_window_trials, circuit_compatible_windows,
            circuit_qualified, circuit_selected, circuit_gpu_s, pace_windows,
            final_replan_trials, final_replan_power_trials, final_replan_qualified, final_replan_selected,
            sector_export_selected, continuation_joins, successful_continuation_joins,
            nominal_alternate_seed, recombined_timed_suffix, matched_release_benchmark })
    }

}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn settled_release_options_keep_quick_laps_alongside_fast_entries() {
        let mut options = Vec::new();
        for index in 0..10 {
            let offset = f64::from(index);
            let track = Track { road: vec![[offset as f32, 0., 1., 0., 40.]], edges: vec![[-5., 5.]],
                wheels: [[0.; 2]; WHEELS], offset: 0., speed_offset: 0., shift_offset: 0., finish_index: Some(0) };
            retain_release_option(&mut options, &track, &[], 80. + offset, 50. + offset);
        }
        assert_eq!(options.iter().map(|option| option.entry).collect::<Vec<_>>(), [59., 58., 57., 50., 51., 52.]);
    }

    #[test]
    fn opening_seeds_compete_by_speed_only_within_the_same_approach() {
        let n = 64;
        let ribbon = FlyingRibbon {
            road: (0..n).map(|i| [0., 2. * i as f64, 1., 0., 20.]).collect(),
            edges: vec![[-7., 7.]; n], wheels: [[0.; 2]; WHEELS], surface: Vec::new(), incumbent_offsets: None,
        };
        let baseline = ribbon.candidate(vec![0.; n], [9., 8.], vec![0.; n], ZERO);
        let mut same_approach = baseline.clone();
        same_approach.offsets[32..].fill(1.);
        let mut other_approach = baseline.clone();
        other_approach.offsets[1..32].fill(-1.);
        let mut seeds = Vec::new();
        retain_opening_seed(&mut seeds, 55., &baseline, 32, 0.5);
        retain_opening_seed(&mut seeds, 54., &other_approach, 32, 0.5);
        retain_opening_seed(&mut seeds, 56., &same_approach, 32, 0.5);
        assert_eq!(seeds.iter().map(|(speed, _)| *speed).collect::<Vec<_>>(), [56., 54.]);
        assert_eq!(seeds[0].1.offsets[32], 1.);
    }

    #[test]
    fn braking_distances_use_fractional_nonuniform_stations() {
        let distances = [0., 8., 10., 26.];
        assert_eq!(phase_to_metres(&distances, 1.5), 9.);
        assert_eq!(metres_to_phase(&distances, 9.), 1.5);
        assert_eq!(metres_to_phase(&distances, 18.), 2.5);
        assert_eq!(metres_to_phase(&distances, 26.), 3.);
    }

    #[test]
    fn joined_suffix_keeps_the_qualified_approach_and_replans_the_join() {
        let distances: Vec<_> = (0..=20).map(|i| 2. * f64::from(i)).collect();
        let n = distances.len();
        let ribbon = FlyingRibbon {
            road: distances.iter().map(|&z| [0., z, 1., 0., 20.]).collect(),
            edges: vec![[-7., 7.]; n], wheels: [[0.; 2]; WHEELS], surface: Vec::new(), incumbent_offsets: None,
        };
        let mut base = ribbon.candidate(vec![0.; n], [9., 8.], vec![0.; n], ZERO);
        let mut donor = ribbon.candidate(vec![2.; n], [9., 8.], vec![0.; n], ZERO);
        base.actions.push(RouteEdit(1., 20., 0.4, 0., false, 0., 0., 0., None, None));
        donor.actions.push(RouteEdit(1., 20., 0.8, 0., false, 0., 0., 0., None, None));
        let (track, actions) = join_timed_suffix((&base.track, &base.actions), (&donor.track, &donor.actions),
            &distances, 6., 12.).unwrap();
        assert_eq!(&track.road[..=6], &base.track.road[..=6]);
        assert_eq!(&track.edges[..=6], &base.track.edges[..=6]);
        assert!((0. ..2.).contains(&track.road[9][0]));
        assert_eq!(&track.road[12..], &donor.track.road[12..]);
        assert_eq!(actions.iter().map(|edit| [edit.0, edit.1, edit.2]).collect::<Vec<_>>(),
            [[1., 6., 0.4], [12., 20., 0.8]]);
    }

    #[test]
    fn shorter_braking_requires_new_downstream_geometry_and_actions() {
        let distances: Vec<_> = (0..=100).map(|i| f64::from(i) * 2.).collect();
        let n = distances.len();
        let ribbon = FlyingRibbon {
            road: distances.iter().map(|&z| [0., z, 1., 0., 20.]).collect(),
            edges: vec![[-6., 6.]; n], wheels: [[0.; 2]; WHEELS], surface: Vec::new(), incumbent_offsets: None,
        };
        let mut leader = ribbon.candidate(vec![0.; n], [9.5, 8.], vec![0.; n], ZERO);
        leader.actions = vec![RouteEdit(32., 35., 0.3, 0., false, 0., 0., 0., None, None)];
        let mut trace: Vec<_> = (29..=44).map(|i| RouteTrace {
            position: [0., i as f32 * 2.], elevation: 0., wheel_positions: [ZERO; WHEELS],
            wheel_loaded: [true; WHEELS],
            forward: [0., 1.], velocity: [0., 20.], yaw_rate: if (32..=41).contains(&i) { 0.2 } else { 0. },
            phase: i as f32 + 0.4, command_phase: i as f32, line_bias: 0.,
            speed: 20., rpm: 3000., gear: 3, selected_gear: 3, steer: 0., clutch: 0.,
            steer_command: 0., edge_steer: 0., edge_speed: 0., gas_command: 0.3,
            brake_command: if (30..=31).contains(&i) { 0.4 } else { 0. },
            clutch_command: 0., handbrake: false, wheel_clearance_m: [[1.; 2]; WHEELS],
            ..RouteTrace::default()
        }).collect();
        let mut batch = Vec::new();
        assert_eq!(replan_braking(&mut batch, &ribbon, &leader, &vec![[0., 0.]; n],
            &distances, &trace, true, ZERO, 10., None), 0);
        // The previous driver's yaw cannot cause a straight line to acquire apexes.
        assert_eq!(replan_braking(&mut batch, &ribbon, &leader, &ribbon.edges,
            &distances, &trace, true, ZERO, 10., None), 0);
        let mut offsets = vec![0.; n];
        offsets[33..39].copy_from_slice(&[1., 3., 4., 3., 1., 0.5]);
        let actions = leader.actions;
        let mut leader = ribbon.candidate(offsets, [9.5, 8.], vec![0.; n], ZERO);
        leader.actions = actions;
        replan_braking(&mut batch, &ribbon, &leader, &ribbon.edges, &distances, &trace, true, ZERO, 10., None);
        assert!(!batch.is_empty());
        trace.iter_mut().for_each(|row| { row.yaw_rate = -row.yaw_rate; row.steer = 0.2; });
        let mut rescreen = Vec::new();
        replan_braking(&mut rescreen, &ribbon, &leader, &ribbon.edges, &distances, &trace, true, ZERO, 10., None);
        assert_eq!(batch.len(), rescreen.len());
        for (candidate, repeated) in batch.iter().zip(rescreen) {
            assert_eq!(candidate.offsets, repeated.offsets);
            assert_ne!(&candidate.offsets[32..36], &leader.offsets[32..36]);
            assert!(candidate.offsets[33..39].iter().all(|offset| offset.abs() < 0.001));
            assert!(candidate.actions.iter().any(|edit| edit.1 > 33. && edit.9.is_some()));
            assert!(!candidate.actions.contains(&leader.actions[0]));
            assert!(valid_route_edits(&candidate.actions, 100., 4, 6000));
        }
    }

    #[test]
    fn pace_window_rebuilds_the_exit_and_clears_inherited_controls() {
        let distances: Vec<_> = (0..=100).map(|i| f64::from(i) * 2.).collect();
        let n = distances.len();
        let ribbon = FlyingRibbon {
            road: distances.iter().map(|&z| [0., z, 1., 0., 20.]).collect(),
            edges: vec![[-6., 6.]; n], wheels: [[0.; 2]; WHEELS], surface: Vec::new(), incumbent_offsets: None,
        };
        let mut leader = ribbon.candidate(vec![0.; n], [9.5, 8.], vec![0.; n], ZERO);
        leader.actions.push(RouteEdit(5., 95., 0., 0.5, false, 0., 0., 0., None, None));
        let focus = PaceWindow { start_m: 30., loss_m: 75., end_m: 150., preview_m: 12. };
        assert!(regenerate_pace_window(&ribbon, &leader, &vec![[0., 0.]; n], &distances, focus, ZERO).is_empty());
        let candidates = regenerate_pace_window(&ribbon, &leader, &ribbon.edges, &distances, focus, ZERO);
        assert!(!candidates.is_empty());
        for candidate in candidates {
            assert_eq!(candidate.track.road[..=15], leader.track.road[..=15]);
            assert_eq!(candidate.track.road[75..], leader.track.road[75..]);
            assert!(candidate.offsets[38..75].iter().any(|offset| offset.abs() >= 0.10));
            assert!(candidate.actions.iter().all(|edit| edit.3 == 0. || edit.1 <= 15. || edit.0 >= 75.));
            assert!(valid_route_edits(&candidate.actions, 100., 4, 6000));
        }
    }

    #[test]
    fn continuation_uses_measured_lateral_motion_and_preserves_the_prefix() {
        let distances: Vec<_> = (0..=100).map(|i| 2. * f64::from(i)).collect();
        let n = distances.len();
        let ribbon = FlyingRibbon {
            road: distances.iter().map(|&z| [0., z, 1., 0., 30.]).collect(),
            edges: vec![[-7., 7.]; n], wheels: [[0.; 2]; WHEELS], surface: Vec::new(), incumbent_offsets: None,
        };
        let mut parent = ribbon.candidate(vec![0.; n], [9.5, 8.], vec![0.; n], ZERO);
        parent.actions.push(RouteEdit(10., 75., 0., 0.6, false, 0., 0., 0., None, None));
        let mut anchor = RouteTrace {
            position: [1., 47.], elevation: 0., wheel_positions: [ZERO; WHEELS],
            wheel_loaded: [true; WHEELS],
            forward: [0., 1.], velocity: [2., 25.], yaw_rate: -0.04,
            phase: 23.5, command_phase: 23.25, line_bias: 0., speed: 25., rpm: 3400.,
            gear: 2, selected_gear: 2, steer: 0., clutch: 0., steer_command: 0., edge_steer: 0., edge_speed: 0.,
            gas_command: 1., brake_command: 0., clutch_command: 0., handbrake: false, wheel_clearance_m: [[1.; 2]; WHEELS],
            ..RouteTrace::default()
        };
        let first = state_continuations(&ribbon, &parent, &parent, &ribbon.edges, &distances, &anchor, 70., None, ZERO, None);
        anchor.velocity[0] = -anchor.velocity[0];
        let second = state_continuations(&ribbon, &parent, &parent, &ribbon.edges, &distances, &anchor, 70., None, ZERO, None);
        assert!(!first.is_empty() && !second.is_empty());
        assert_ne!(first[0].track.road[35], second[0].track.road[35]);
        for trial in &first {
            assert_eq!(trial.track.road[..24], parent.track.road[..24]);
            assert_eq!(trial.actions[0].1, anchor.phase);
            assert!(trial.actions.iter().all(|edit| edit.3 == 0. || edit.1 <= anchor.phase || edit.0 >= 70.));
            assert!(valid_route_edits(&trial.actions, 100., 4, 6000));
        }
        assert!(first.iter().any(|trial| trial.actions.iter().any(|edit| edit.8 == Some(GearRequest::Spatial(2)))));
        let drive = Drive { curve: [[0., 20.], [20., 25.], [40., 30.], [60., 25.], [80., 20.]],
            ratios: vec![[2., 1.], [1., 1.]], clutch_torque: 30., health: 1., mass_radius: 10., rolling: 0.1, aero: 0. };
        let guard = controller_handover(std::slice::from_ref(&anchor), &parent.actions);
        let protected = state_continuations(&ribbon, &parent, &parent, &ribbon.edges, &distances,
            &anchor, 70., Some(&drive), ZERO, Some(guard));
        assert!(!protected.is_empty());
        for trial in protected {
            assert_eq!(trial.track.road[..=guard.steering_until], parent.track.road[..=guard.steering_until]);
            assert!(trial.track.road.iter().zip(&parent.track.road).all(|(row, old)| row[4] == old[4]));
            assert!(trial.actions.iter().skip(1).all(|edit| edit.0 >= guard.pedals_from));
            assert!(valid_route_edits(&trial.actions, 100., 4, 6000));
        }
        assert_eq!(state_join_correction(0., 2., 3., 4.), 2.);
        assert_eq!(state_join_correction(1., 2., 3., 4.), 0.);
    }

    #[test]
    fn release_repair_changes_the_exit_and_can_preserve_nominal_caps() {
        let distances: Vec<_> = (0..=100).map(|i| f64::from(i) * 2.).collect();
        let n = distances.len();
        let ribbon = FlyingRibbon {
            road: distances.iter().map(|&z| [0., z, 1., 0., 20.]).collect(),
            edges: vec![[-6., 6.]; n], wheels: [[0.; 2]; WHEELS], surface: Vec::new(), incumbent_offsets: None,
        };
        let mut seed = ribbon.candidate(vec![0.; n], [9.5, 8.], vec![0.; n], ZERO);
        let stale_exit = RouteEdit(50., 55., 1., 0., false, 0., 0., 0., None, None);
        seed.actions.push(stale_exit);
        let failure = RouteEvaluation { time_s: None, start_crossing_s: None, start_crossing_speed_m_s: None,
            progress_index: 50., tick: 320,
            first_off_asphalt: Some(320), peak_sideslip_deg: 4., gates_crossed: 12,
            split_time_s: None, missed_split_s: None, min_clearance_m: None, first_outside_edges: None, wheel_minimum_m: None,
            tracking: None,
            trace: Some(vec![RouteTrace {
                position: [-3., 100.], elevation: 0., wheel_positions: [ZERO; WHEELS],
                wheel_loaded: [true; WHEELS],
                forward: [0., 1.], velocity: [-2., 20.], yaw_rate: 0.1, phase: 50., command_phase: 49.8,
                line_bias: 0., speed: 20., rpm: 3000., gear: 3, selected_gear: 3, steer: 0., clutch: 0.,
                steer_command: 0., edge_steer: 0., edge_speed: 0., gas_command: 1., brake_command: 0.,
                clutch_command: 0., handbrake: false, wheel_clearance_m: [[-0.3, 3.]; WHEELS],
                ..RouteTrace::default()
            }]) };
        let mut batch = Vec::new();
        assert_eq!(recover_release(&mut batch, &ribbon, &seed, &vec![[0., 0.]; n],
            &distances, &failure, &[], ZERO, 10., [1., 1.]), 0);
        assert_eq!(recover_release(&mut batch, &ribbon, &seed, &ribbon.edges,
            &distances, &failure, &[], ZERO, 10., [1., 1.]), 6);
        assert!(batch[0].offsets[52] > seed.offsets[52]);
        assert!(batch[0].track.road.iter().zip(&seed.track.road).all(|(a, b)| a[4] == b[4]));
        for repaired in &batch {
            assert_eq!(repaired.repair_depth, 1);
            assert!(!repaired.actions.contains(&stale_exit));
            assert!(repaired.actions.iter().any(|edit| edit.0 < 50. && edit.1 > 55. && edit.9.is_some()));
            assert!(valid_route_edits(&repaired.actions, 100., 4, 6000));
        }
        let mut protected = Vec::new();
        assert_eq!(recover_release_after(&mut protected, &ribbon, &seed, &ribbon.edges,
            &distances, &failure, &[], ZERO, 10., [1., 1.], 48.), 6);
        assert!(protected.iter().all(|trial| trial.track.road[..48] == seed.track.road[..48]
            && trial.offsets[..48] == seed.offsets[..48] && trial.actions.iter().all(|edit| edit.0 >= 48.)));
    }

    #[test]
    fn bridge_removes_a_wiggle_and_keeps_the_surrounding_line() {
        let distances: Vec<_> = (0..=100).map(|i| f64::from(i) * 2.).collect();
        let n = distances.len();
        let ribbon = FlyingRibbon {
            road: distances.iter().map(|&z| [0., z, 1., 0., 20.]).collect(),
            edges: vec![[-6., 6.]; n], wheels: [[0.; 2]; WHEELS], surface: Vec::new(), incumbent_offsets: None,
        };
        let offsets: Vec<_> = distances.iter().map(|&z| {
            let phase = ((z - 65.) / 70.).clamp(0., 1.) * std::f64::consts::TAU;
            4. * phase.sin().powi(3)
        }).collect();
        let leader = ribbon.candidate(offsets, [9.5, 8.], vec![0.; n], ZERO);
        assert!(!reversal_centers(&leader.track.road, &distances).is_empty());
        let repaired = bridge_line(&ribbon, &leader, &[[-5., 5.]; 101], &distances, 100., 50.).unwrap();
        assert_eq!(&repaired[..=25], &leader.offsets[..=25]);
        assert_eq!(&repaired[75..], &leader.offsets[75..]);
        let candidate = ribbon.candidate(repaired, [9.5, 8.], vec![0.; n], ZERO);
        assert!(reversal_centers(&candidate.track.road, &distances).is_empty());
        let mut leader = leader;
        leader.actions.push(RouteEdit(0., 100., 0.4, 0., false, 0., 0., 0., None, None));
        let mut trials = Vec::new();
        assert!(start_line_trials(&mut trials, &ribbon, &leader, &ribbon.edges, &distances,
            50., 50., 10., ZERO) > 0);
        for trial in trials {
            assert!(trial.offsets[50..].iter().zip(&leader.offsets[50..])
                .any(|(new, old)| (new - old).abs() >= 0.01));
            assert!(trial.actions != leader.actions);
            assert!(valid_route_edits(&trial.actions, 100., 4, 6000));
        }
    }

    #[test]
    fn correction_replans_line_and_controls_where_the_model_misses_its_target() {
        let distances: Vec<_> = (0..=100).map(|i| f64::from(i) * 2.).collect();
        let n = distances.len();
        let ribbon = FlyingRibbon {
            road: distances.iter().map(|&z| [0., z, 1., 0., 20.]).collect(),
            edges: vec![[-4., 4.]; n], wheels: [[0.; 2]; WHEELS], surface: Vec::new(), incumbent_offsets: None,
        };
        let mut leader = ribbon.candidate(vec![0.; n], [9.5, 8.], vec![0.; n], ZERO);
        leader.actions.push(RouteEdit(0., 100., 0.4, 0., false, 0., 0., 0., None, None));
        let trace: Vec<_> = (0..=100).map(|i| {
            let x = if (35..=65).contains(&i) { -1.5 } else { 0. };
            RouteTrace { position: [x, 2. * i as f32], elevation: 0., wheel_positions: [ZERO; WHEELS],
                wheel_loaded: [true; WHEELS],
                forward: [0., 1.], velocity: [0., 20.], yaw_rate: 0., phase: i as f32, command_phase: i as f32,
                line_bias: 0., speed: 20., rpm: 3000., gear: 3, selected_gear: 3, steer: 0., clutch: 0.,
                steer_command: 0., edge_steer: 0., edge_speed: 0., gas_command: 0.4, brake_command: 0.,
                clutch_command: 0., handbrake: false, wheel_clearance_m: [[1.; 2]; WHEELS],
                ..RouteTrace::default() }
        }).collect();
        let mut batch = Vec::new();
        driven_line_trials(&mut batch, &ribbon, &leader, &ribbon.edges, &distances, &trace, ZERO, 10.);
        assert!(batch.iter().any(|trial| trial.offsets[50] > 0.1));
        assert!(batch.iter().any(|trial| trial.offsets[50] < -0.1));
        for trial in batch {
            assert_eq!(trial.offsets[0], 0.);
            assert!(trial.offsets.iter().all(|value| (-4. ..=4.).contains(value)));
            assert!(trial.actions != leader.actions);
        }
    }

    #[test]
    fn local_pace_uses_distance_and_preserves_the_release() {
        let distances = [0., 1., 7., 10., 13., 18., 24.];
        let mut pace = [0.; 7];
        adjust_pace(&mut pace, &distances, 10., 8., 0.12);
        assert_eq!(pace[3], 0.12);
        assert_eq!(pace[2], pace[4]);
        assert!(pace[2] > 0. && pace[2] < pace[3]);
        for index in [0, 1, 5, 6] {
            assert_eq!(pace[index], 0.);
        }
        adjust_pace(&mut pace, &distances, 1., 4., -0.19);
        assert_eq!(pace[0], 0.);
        assert_eq!(pace[1], -0.19);
        assert_eq!(pace[3], 0.12);
    }

    #[test]
    fn flying_score_ignores_run_up_and_rejects_off_asphalt_runs() {
        let early_finish = Score::from_timing(120., 15., false, 46, 100.);
        let faster_lap = Score::from_timing(122., 20., false, 46, 100.);
        let sand = Score::from_timing(110., 20., true, 46, 100.);
        let missed_start = Score::from_timing(110., -1., false, 46, 100.);
        assert!(faster_lap.compare(early_finish).is_gt());
        assert!(early_finish.compare(sand).is_gt());
        assert_eq!(missed_start.lap_s, None);
    }

    #[test]
    fn equal_release_counts_favour_the_faster_typical_clean_drive() {
        assert!(compare_flying_times(&[80., 80., 84.], &[82., 82., 82.]).is_lt());
        assert!(compare_flying_times(&[80., 82., 84.], &[82., 82., 82.]).is_gt());
    }

    #[test]
    fn loaded_sand_is_rejected_even_when_no_wheel_touches_grass() {
        let mut contact = Contacts { ground: [ZERO; WHEELS], hubs: [ZERO; WHEELS], normals: [ZERO; WHEELS],
            rolling: [ZERO; WHEELS], velocity: [ZERO; WHEELS], travel: [ZERO; WHEELS], length: [0.; WHEELS],
            load: [10.; WHEELS], offset: [0.; WHEELS], material: [1; WHEELS] };
        assert!(!Scene::outside_road_materials(&contact, 1 << 1));
        contact.material[2] = 2;
        assert!(Scene::outside_road_materials(&contact, 1 << 1));
        assert!(!Scene::outside_road_materials(&contact, (1 << 1) | (1 << 2)));
        contact.material[2] = 6;
        assert!(Scene::outside_road_materials(&contact, (1 << 1) | (1 << 2)));
        contact.load[2] = 0.;
        assert!(!Scene::outside_road_materials(&contact, 1 << 1));
    }
}
