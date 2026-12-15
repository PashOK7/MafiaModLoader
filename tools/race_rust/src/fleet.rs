use serde::{Deserialize, Serialize};
use std::cell::Cell;
use std::slice;

use crate::fleet_speed::{self, Drive, Limit};
use crate::power::{Power, finish as finish_power, prepare as prepare_power};

#[derive(Clone, Deserialize)]
pub struct ProfileInput {
    pub(crate) road: Vec<[f64; 5]>,
    asphalt: Vec<[[f64; 3]; 3]>,
    stations: Vec<f64>,
    pub(crate) wheels: [[f64; 2]; 4],
    #[serde(default)]
    expanded_search: bool,
    #[serde(default)]
    limits: SpeedLimits,
    speed_zone: Option<SpeedZone>,
    drive: Option<Drive>,
    #[serde(default)]
    candidate_rank: usize,
    #[serde(skip)]
    evaluations: Cell<usize>,
}

impl ProfileInput {
    pub(crate) fn calibrated_candidates(&self, lateral: f64, braking: f64) -> impl Iterator<Item = Self> + '_ {
        [0.12, 0.17, 0.21, 0.26, 0.32, 0.40].into_iter().flat_map(move |fraction| {
            [0.17, 0.30].into_iter().map(move |brake_fraction| Self {
                expanded_search: false,
                limits: SpeedLimits {
                    lateral: (100. * lateral * fraction).round() / 100.,
                    braking: (100. * braking * brake_fraction).round() / 100.,
                },
                speed_zone: None,
                candidate_rank: 0,
                evaluations: Cell::new(0),
                ..self.clone()
            })
        })
    }

    pub(crate) fn cold_candidates(&self) -> impl Iterator<Item = ProfileInput> + '_ {
        [5.75, 6.35, 7.25, 8., 9.5].into_iter().flat_map(move |lateral| {
            [5.8, 8., 10.5].into_iter().map(move |braking| {
                ProfileInput {
                    expanded_search: true, limits: SpeedLimits { lateral, braking }, speed_zone: None,
                    evaluations: Cell::new(0), ..self.clone()
                }
            })
        })
    }
}

#[derive(Clone, Copy, Deserialize, Serialize)]
struct SpeedLimits {
    lateral: f64,
    braking: f64,
}

impl Default for SpeedLimits {
    fn default() -> Self {
        Self {
            lateral: 6.35,
            braking: 5.8,
        }
    }
}

#[derive(Clone, Copy, Deserialize, Serialize)]
struct SpeedZone {
    start_m: f64,
    end_m: f64,
    limits: SpeedLimits,
}

impl SpeedLimits {
    fn valid(self) -> bool {
        [self.lateral, self.braking]
            .into_iter()
            .all(|limit| limit.is_finite() && limit > 0.)
    }
}

fn asphalt_strips(
    asphalt: &[[[f64; 3]; 3]],
    [x, z, nx, nz, _]: [f64; 5],
    longitudinal: f64,
) -> Vec<[[f64; 2]; 2]> {
    // Patch internal joins in the surveyed cross-section. The native wheel
    // contact mesh still uses the original triangles and material flags.
    const MAX_SEAM_WIDTH_M: f64 = 0.30;
    const MAX_SEAM_HEIGHT_M: f64 = 0.10;
    let mut intervals = Vec::new();
    for triangle in asphalt {
        let local = triangle.map(|[wx, y, wz]| {
            let (dx, dz) = (wx - x, wz - z);
            [dz * nx - dx * nz - longitudinal, dx * nx + dz * nz, y]
        });
        let [mut lo, mut hi] = [[f64::INFINITY, 0.], [f64::NEG_INFINITY, 0.]];
        for i in 0..3 {
            let [d, side, y] = local[i];
            let [next_d, next_side, next_y] = local[(i + 1) % 3];
            let hit = if d.abs() < 1e-9 {
                [side, y]
            } else if d * next_d < 0. {
                let fraction = d / (d - next_d);
                [side + fraction * (next_side - side), y + fraction * (next_y - y)]
            } else {
                continue;
            };
            if hit[0] < lo[0] {
                lo = hit;
            }
            if hit[0] > hi[0] {
                hi = hit;
            }
        }
        if lo[0] < hi[0] {
            intervals.push([lo, hi]);
        }
    }
    intervals.sort_unstable_by(|a, b| a[0][0].total_cmp(&b[0][0]));
    let mut strip: Option<[[f64; 2]; 2]> = None;
    let mut strips = Vec::new();
    for [lo, hi] in intervals {
        strip = Some(match strip {
            Some([a, b]) if lo[0] <= b[0] + 0.0001 || (lo[0] - b[0] <= MAX_SEAM_WIDTH_M
                && (lo[1] - b[1]).abs() <= MAX_SEAM_HEIGHT_M) => {
                [a, if hi[0] > b[0] { hi } else { b }]
            }
            Some([a, b]) => { strips.push([a, b]); [lo, hi] }
            _ => [lo, hi],
        });
    }
    if let Some([lo, hi]) = strip {
        strips.push([lo, hi]);
    }
    strips
}

fn asphalt_slice(asphalt: &[[[f64; 3]; 3]], road: [f64; 5], longitudinal: f64) -> Option<[f64; 2]> {
    asphalt_strips(asphalt, road, longitudinal).into_iter().map(|ends| ends.map(|p| p[0]))
        .find(|[lo, hi]| *lo <= 0. && *hi >= 0.)
}

pub fn nearest_paved_strip(asphalt: &[[[f64; 3]; 3]], road: [f64; 5], width: f64) -> Option<[f64; 2]> {
    nearest_asphalt_section(asphalt, road, width).map(|ends| ends.map(|point| point[0]))
}

/// The native asphalt edge, expressed as lateral offset and height at each end.
pub fn nearest_asphalt_section(asphalt: &[[[f64; 3]; 3]], road: [f64; 5], width: f64) -> Option<[[f64; 2]; 2]> {
    let separation = |[[lo, _], [hi, _]]: [[f64; 2]; 2]| lo.max(-hi).max(0.);
    asphalt_strips(asphalt, road, 0.).into_iter().filter(|[lo, hi]| hi[0] - lo[0] >= width)
        .min_by(|a, b| separation(*a).total_cmp(&separation(*b)))
}

pub(crate) fn asphalt_bounds(input: &ProfileInput) -> Result<Vec<[f64; 2]>, &'static str> {
    let end = *input.stations.last().filter(|_| input.stations.len() == input.road.len())
        .ok_or("asphalt bounds need matching survey stations")?;
    input
        .road
        .iter()
        .zip(&input.stations)
        .map(|(&r, &station)| {
            // Cover the gaps between the approximately 2 m waypoints. Both the
            // planner and the lookahead use the intersection of the local slices.
            let mut bounds = [f64::NEG_INFINITY, f64::INFINITY];
            for step in -4..=4 {
                let ds = f64::from(step) * 0.25;
                if station + ds < 0. || station + ds > end {
                    continue;
                }
                let [lo, hi] = asphalt_slice(&input.asphalt, r, ds)
                    .ok_or("no continuous asphalt under the road reference")?;
                bounds = [bounds[0].max(lo), bounds[1].min(hi)];
            }
            Ok(bounds)
        })
        .collect()
}

#[derive(Serialize)]
pub struct Profile {
    pub(crate) road: Vec<[f64; 5]>,
    pub(crate) edges: Vec<[f64; 2]>,
    estimates_s: Vec<f64>,
    refined_estimate_s: f64,
    search_estimates_s: Vec<f64>,
    offset_range_m: [f64; 2],
    limits: SpeedLimits,
    speed_zone: Option<SpeedZone>,
    optimized_speed: bool,
    evaluated_lines: usize,
    candidate_rank: usize,
}

pub(crate) fn lap_line(road: &[[f64; 5]], bounds: &[[f64; 2]], centering: f64) -> Vec<f64> {
    lap_line_from(road, bounds, centering, vec![0.; road.len()], 1600)
}

pub(crate) fn lap_line_from(road: &[[f64; 5]], bounds: &[[f64; 2]], centering: f64, offset: Vec<f64>,
                            iterations: usize) -> Vec<f64> {
    lap_line_with_length(road, bounds, centering, 0., offset, iterations)
}

pub(crate) fn lap_line_with_length(road: &[[f64; 5]], bounds: &[[f64; 2]], centering: f64, length_weight: f64,
                                   mut offset: Vec<f64>, iterations: usize) -> Vec<f64> {
    let n = road.len();
    let mut momentum = vec![0.; n];
    let mut gradient = vec![0.; n];
    let mut points = vec![[0.; 2]; n];
    let filters: &[(&[f64], f64)] = &[(&[1., -2., 1.], 1.), (&[-1., 3., -3., 1.], 2.)];
    for _ in 0..iterations {
        for (i, r) in road.iter().enumerate() {
            points[i] = [r[0] + offset[i] * r[2], r[1] + offset[i] * r[3]];
            gradient[i] = centering * offset[i];
        }
        if length_weight > 0. {
            for (i, segment) in points.windows(2).enumerate() {
                let [a, b] = [segment[0], segment[1]];
                let [dx, dz] = [b[0] - a[0], b[1] - a[1]];
                let scale = length_weight / dx.hypot(dz).max(f64::EPSILON);
                gradient[i] -= scale * (dx * road[i][2] + dz * road[i][3]);
                gradient[i + 1] += scale * (dx * road[i + 1][2] + dz * road[i + 1][3]);
            }
        }
        for (weights, strength) in filters {
            for (i, window) in points.windows(weights.len()).enumerate() {
                let mut diff = [0.; 2];
                for (p, weight) in window.iter().zip(*weights) {
                    diff[0] += p[0] * weight;
                    diff[1] += p[1] * weight;
                }
                for (j, weight) in weights.iter().enumerate() {
                    let r = road[i + j];
                    gradient[i + j] += strength * weight * (diff[0] * r[2] + diff[1] * r[3]);
                }
            }
        }
        for i in 0..n {
            momentum[i] = 0.9 * momentum[i] - 0.005 * gradient[i];
            let free = offset[i] + momentum[i];
            offset[i] = free.clamp(bounds[i][0], bounds[i][1]);
            if free != offset[i] {
                momentum[i] = 0.;
            }
        }
    }
    offset
}

#[test]
fn length_weight_shortens_an_arc_without_moving_its_joins() {
    let road: Vec<_> = (0..=48).map(|i| {
        let x = f64::from(i);
        [x, 3. * (std::f64::consts::PI * x / 48.).sin().powi(2), 0., 1., 0.]
    }).collect();
    let mut bounds = vec![[-2., 2.]; road.len()];
    for i in [0, 1, 47, 48] { bounds[i] = [0.; 2]; }
    let seed = vec![0.; road.len()];
    let smooth = lap_line_from(&road, &bounds, 0.01, seed.clone(), 1500);
    let shorter = lap_line_with_length(&road, &bounds, 0.01, 1., seed, 1500);
    let length = |offsets: &[f64]| road.windows(2).zip(offsets.windows(2)).map(|(r, d)| {
        (r[1][0] - r[0][0]).hypot(r[1][1] + d[1] - r[0][1] - d[0])
    }).sum::<f64>();
    assert!(length(&shorter) < length(&smooth));
    for (&offset, &[lo, hi]) in shorter.iter().zip(&bounds) { assert!((lo..=hi).contains(&offset)); }
}

fn speed_envelope(
    road: &mut [[f64; 5]],
    limits: SpeedLimits,
    speed_zone: Option<SpeedZone>,
    drive: Option<&Drive>,
) -> f64 {
    let last = road.len() - 1;
    let mut stations = Vec::with_capacity(road.len());
    stations.push(0.);
    for window in road.windows(2) {
        let ds = (window[1][0] - window[0][0]).hypot(window[1][1] - window[0][1]);
        stations.push(stations.last().unwrap() + ds.max(0.01));
    }
    let limits_at = |i: usize| {
        speed_zone.map_or(limits, |zone| {
            let station = stations[i];
            let outside = (zone.start_m - station).max(station - zone.end_m);
            let blend = (1. - outside / 12.).clamp(0., 1.);
            let weight = blend.powi(2) * (3. - 2. * blend);
            SpeedLimits {
                lateral: limits.lateral + weight * (zone.limits.lateral - limits.lateral),
                braking: limits.braking + weight * (zone.limits.braking - limits.braking),
            }
        })
    };
    let heading: Vec<_> = (0..=last)
        .map(|i| {
            let a = road[i.saturating_sub(2)];
            let b = road[(i + 2).min(last)];
            (b[0] - a[0]).atan2(b[1] - a[1])
        })
        .collect();
    let curvature_at = |i: usize| {
        let lo = i.saturating_sub(4);
        let hi = (i + 4).min(last);
        let delta = heading[hi] - heading[lo];
        delta.sin().atan2(delta.cos()).abs() / (stations[hi] - stations[lo])
    };
    if let Some(drive) = drive {
        let constraints: Vec<_> = (0..=last)
            .map(|i| {
                let SpeedLimits { lateral, braking } = limits_at(i);
                Limit {
                    curvature: curvature_at(i),
                    lateral,
                    braking,
                }
            })
            .collect();
        return fleet_speed::solve(road, &stations, &constraints, drive);
    }
    for (i, row) in road.iter_mut().enumerate() {
        row[4] = (limits_at(i).lateral / curvature_at(i).max(0.0008)).sqrt();
    }
    for i in (0..last).rev() {
        let ds = stations[i + 1] - stations[i];
        // Brake harder on the straight and retain lateral grip once turning.
        let corner_speed = road[i][4];
        let lateral_fraction = (road[i + 1][4] / corner_speed).powi(2).min(1.);
        let braking = limits_at(i).braking * (1. - 0.60 * lateral_fraction.powi(2)).sqrt();
        road[i][4] = corner_speed.min((road[i + 1][4].powi(2) + 2. * braking * ds).sqrt());
    }
    // Rank paths using a forward acceleration envelope as well as the braking envelope.
    let mut v = 1.0_f64;
    (0..last)
        .map(|i| {
            let ds = stations[i + 1] - stations[i];
            let next = road[i + 1][4].min(43.).min((v * v + 4.4 * ds).sqrt());
            let seconds = 2. * ds / (v + next);
            v = next;
            seconds
        })
        .sum()
}

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
pub(crate) fn flying_speed_envelope(road: &mut [[f64; 5]], lateral: f64, braking: f64) {
    speed_envelope(road, SpeedLimits { lateral, braking }, None, None);
}

fn evaluate(input: &ProfileInput, offset: &[f64]) -> (f64, Vec<[f64; 5]>) {
    input.evaluations.set(input.evaluations.get() + 1);
    let mut road = input.road.clone();
    for (row, &side) in road.iter_mut().zip(offset) {
        row[0] += row[2] * side;
        row[1] += row[3] * side;
    }
    (
        speed_envelope(
            &mut road,
            input.limits,
            input.speed_zone,
            input.drive.as_ref(),
        ),
        road,
    )
}

fn refine_line(
    input: &ProfileInput,
    bounds: &[[f64; 2]],
    mut offset: Vec<f64>,
    passes: &[(f64, f64)],
    reverse: bool,
) -> (f64, Vec<[f64; 5]>, Vec<f64>) {
    let (mut best, mut road) = evaluate(input, &offset);
    let route_length = *input.stations.last().unwrap();
    // Move several neighbouring stations together. A pointwise perturbation can
    // buy apparent time in the smoothed curvature while introducing a kink.
    for &(radius, step) in passes {
        let mut centres = Vec::new();
        let mut centre = radius;
        while centre < route_length {
            centres.push(centre);
            centre += radius * 0.5;
        }
        if reverse {
            centres.reverse();
        }
        for centre in centres {
            for sign in [-1., 1.] {
                let mut candidate = offset.clone();
                let first = input.stations.partition_point(|&s| s <= centre - radius);
                for i in first..candidate.len() {
                    let distance = (input.stations[i] - centre).abs() / radius;
                    if distance >= 1. {
                        break;
                    }
                    let bump = (1. - distance.powi(2)).powi(3);
                    candidate[i] =
                        (candidate[i] + sign * step * bump).clamp(bounds[i][0], bounds[i][1]);
                }
                let (time, trial) = evaluate(input, &candidate);
                if time < best {
                    (best, road, offset) = (time, trial, candidate);
                }
            }
        }
    }
    (best, road, offset)
}

pub fn profile(input: ProfileInput) -> Result<Profile, &'static str> {
    let rank = input.candidate_rank;
    profile_candidates(input)?.into_iter().nth(rank).ok_or("no feasible racing candidate at the requested rank")
}

fn profile_corridor(input: &ProfileInput) -> Result<(Vec<[f64; 2]>, Vec<[f64; 2]>), &'static str> {
    if !input.limits.valid() {
        return Err("speed envelope limits must be positive and finite");
    }
    if input.drive.as_ref().is_some_and(|drive| !drive.valid()) {
        return Err("invalid speed optimization drivetrain calibration");
    }
    if input.road.len() < 10
        || input.stations.len() != input.road.len()
        || !input.stations.windows(2).all(|v| v[1] > v[0])
    {
        return Err("invalid fleet road");
    }
    if input.speed_zone.is_some_and(|zone| {
        !zone.limits.valid()
            || !(0. <= zone.start_m
                && zone.start_m < zone.end_m
                && zone.end_m <= *input.stations.last().unwrap())
    }) {
        return Err("invalid speed envelope zone");
    }
    let min_wheel = input.wheels.iter().map(|v| v[1]).fold(0., f64::min);
    let max_wheel = input.wheels.iter().map(|v| v[1]).fold(0., f64::max);
    let edges = asphalt_bounds(input)?;
    let last = edges.len() - 1;
    let mut bounds: Vec<_> = edges
        .iter()
        .enumerate()
        .map(|(i, _)| {
            // The centre cannot occupy the full width at this station if a
            // neighbouring cross-section is narrower at either axle.
            let nearby = &edges[i.saturating_sub(1)..=(i + 1).min(last)];
            let lo = nearby
                .iter()
                .map(|e| e[0])
                .fold(f64::NEG_INFINITY, f64::max);
            let hi = nearby.iter().map(|e| e[1]).fold(f64::INFINITY, f64::min);
            let width = hi - lo - (max_wheel - min_wheel);
            let margin = (width * 0.18).min(0.72);
            [lo - min_wheel + margin, hi - max_wheel - margin]
        })
        .collect();
    if !bounds
        .iter()
        .all(|v| v[0].is_finite() && v[1].is_finite() && v[0] <= v[1])
    {
        return Err("wheel footprint does not fit the road");
    }
    bounds[0] = [0., 0.];
    Ok((edges, bounds))
}

pub(crate) fn cold_gate_profiles(input: &ProfileInput, lateral: f64, braking: f64, drive: Option<&Drive>)
    -> Result<(Vec<Profile>, Vec<Profile>), &'static str>
{
    let (edges, bounds) = profile_corridor(input)?;
    let lines: Vec<_> = [0., 0.0006, 0.004].into_iter()
        .map(|centering| lap_line(&input.road, &bounds, centering)).collect();
    let mut profiles = Vec::new();
    // Sweep pace on the same few geometries. The physics beam will refine
    // the viable lines rather than running a separate geometric search for
    // every combination of initial speed limits.
    for pace in input.cold_candidates().chain(input.calibrated_candidates(lateral, braking)) {
        for (candidate_rank, offsets) in lines.iter().enumerate() {
            let (time, road) = evaluate(&pace, offsets);
            if !time.is_finite() { continue; }
            let offset_range_m = offsets.iter().fold([0.0_f64; 2], |r, &d| [r[0].min(d), r[1].max(d)]);
            let edges = edges.iter().zip(offsets).map(|(edge, &d)| [edge[0] - d, edge[1] - d]).collect();
            profiles.push(Profile { road, edges, estimates_s: vec![time], refined_estimate_s: time,
                search_estimates_s: vec![time], offset_range_m, limits: pace.limits, speed_zone: pace.speed_zone,
                optimized_speed: pace.drive.is_some(), evaluated_lines: pace.evaluations.get(), candidate_rank });
        }
    }
    let mut alternatives = Vec::new();
    if let Some(drive) = drive {
        for (candidate_rank, offsets) in lines.iter().enumerate() {
            let road: Vec<_> = input.road.iter().zip(offsets).map(|(&[x, z, nx, nz, cap], &d)|
                [x + d * nx, z + d * nz, nx, nz, cap]).collect();
            let points: Vec<_> = road.iter().map(|row| [row[0], row[1]]).collect();
            let pace = fleet_speed::ColdPace::new(&points);
            let edge: Vec<_> = edges.iter().zip(offsets).map(|(edge, &d)| [edge[0] - d, edge[1] - d]).collect();
            let offset_range_m = offsets.iter().fold([0.0_f64; 2], |r, &d| [r[0].min(d), r[1].max(d)]);
            for [lateral, braking] in fleet_speed::cold_pace_grips(lateral, braking) {
                let (caps, time) = pace.caps(drive, [lateral, braking]);
                let road = road.iter().zip(caps).map(|(&row, cap)| [row[0], row[1], row[2], row[3], cap]).collect();
                alternatives.push(Profile { road, edges: edge.clone(), estimates_s: vec![time], refined_estimate_s: time,
                    search_estimates_s: vec![time], offset_range_m, limits: SpeedLimits { lateral, braking }, speed_zone: None,
                    optimized_speed: true, evaluated_lines: 1, candidate_rank });
            }
        }
    }
    Ok((profiles, alternatives))
}

pub(crate) fn profile_candidates(input: ProfileInput) -> Result<Vec<Profile>, &'static str> {
    let (edges, bounds) = profile_corridor(&input)?;
    let mut estimates = Vec::new();
    let mut seeds = Vec::new();
    for centering in [0.0, 0.0002, 0.0006, 0.0015, 0.004, 0.012] {
        let offset = lap_line(&input.road, &bounds, centering);
        let (time, _) = evaluate(&input, &offset);
        estimates.push(time);
        seeds.push((time, offset));
    }
    seeds.sort_by(|a, b| a.0.total_cmp(&b.0));
    let passes = [(40., 1.), (32., 0.55), (24., 0.30), (20., 0.15)];
    let initial = refine_line(&input, &bounds, seeds[0].1.clone(), &passes, false);
    let incumbent = initial.2.clone();
    let mut finalists = vec![initial];
    if input.expanded_search {
        let wide_passes = [(56., 1.5), (40., 1.), (32., 0.65), (24., 0.4), (20., 0.2)];
        for (seed, reverse) in [
            (&seeds[0].1, true),
            (&seeds[3].1, false),
            (&incumbent, true),
        ] {
            finalists.push(refine_line(
                &input,
                &bounds,
                seed.clone(),
                &wide_passes,
                reverse,
            ));
        }
    }
    let search_estimates_s: Vec<_> = finalists.iter().map(|candidate| candidate.0).collect();
    finalists.sort_by(|a, b| a.0.total_cmp(&b.0));
    Ok(finalists.into_iter().enumerate().take_while(|(_, (time, _, _))| time.is_finite())
        .map(|(candidate_rank, (refined_estimate_s, road, offsets))| {
            let range = offsets
                .iter()
                .fold([0.0_f64, 0.0_f64], |r, &d| [r[0].min(d), r[1].max(d)]);
            let edges = edges
                .iter()
                .zip(offsets)
                .map(|(edge, d)| [edge[0] - d, edge[1] - d])
                .collect();
            Profile {
                road, edges, estimates_s: estimates.clone(), refined_estimate_s,
                search_estimates_s: search_estimates_s.clone(), offset_range_m: range,
                limits: input.limits, speed_zone: input.speed_zone, optimized_speed: input.drive.is_some(),
                evaluated_lines: input.evaluations.get(), candidate_rank,
            }
        }).collect())
}

#[repr(C)]
pub struct Vehicle {
    pub pos: [f32; 2],
    pub forward: [f32; 2],
    pub velocity: [f32; 2],
    pub speed: f32,
    pub yaw_rate: f32,
    pub wheel_angle: f32,
    pub lock: f32,
    pub rps: f32,
    pub clutch: f32,
    pub gear: i32,
    pub effective_gear: i32,
}

#[repr(C)]
#[derive(Clone, Copy, Default, Deserialize, Serialize)]
pub struct LongitudinalModel {
    // Load/mass, aero load/(mass * speed²), lateral and longitudinal tyre
    // coefficients, tyre force cap/mass, service-brake force/mass.
    pub(crate) wheels: [[f32; 6]; 4],
    pub(crate) service_ramp: f32,
    #[serde(default)]
    pub(crate) energy_preview: bool,
}

impl LongitudinalModel {
    fn preview_brake_ramp(&self, direct_brake: bool) -> f32 {
        if direct_brake { 0. } else { self.service_ramp }
    }

    pub(crate) fn valid(&self) -> bool {
        self.service_ramp.is_finite() && self.service_ramp > 0.
            && self.wheels.iter().flatten().all(|value| value.is_finite() && *value >= 0.)
            && self.wheels.iter().any(|w| w[0] > 0. && w[2] > 0. && w[3] > 0. && w[4] > 0. && w[5] > 0.)
    }

    fn grip(&self, speed_squared: f32) -> [(f32, f32); 4] {
        self.wheels.map(|[load, aero, side, long, cap, _]| {
            let load = load + speed_squared * aero;
            ((load * side).min(cap), (load * long).min(cap))
        })
    }

    fn brake_capacity(&self, grip: &[(f32, f32); 4]) -> (f32, f32) {
        let mut pressure = f32::INFINITY;
        let mut total = 0.;
        for (i, &(_, longitudinal)) in grip.iter().enumerate() {
            let brake = self.wheels[i][5];
            if brake > 0. && longitudinal > 0. {
                pressure = pressure.min(longitudinal / brake);
                total += brake;
            }
        }
        if total > 0. { (pressure, total) } else { (0., 0.) }
    }
}

#[repr(C)]
#[derive(Clone, Deserialize, Serialize)]
pub struct ShiftModel {
    power: Power,
    curve: [[f32; 2]; 5],
    ratios: [[f32; 2]; 8],
    mass_radius: f32,
    rolling: f32,
    aero: f32,
    pub(crate) gear_count: usize,
    #[serde(default)]
    pub(crate) gear_unlock_ticks: [u32; 8],
    #[serde(default)]
    pub(crate) longitudinal: LongitudinalModel,
}

impl ShiftModel {
    pub(crate) fn seed_drive(&self) -> Drive {
        Drive {
            curve: self.curve.map(|row| row.map(f64::from)),
            ratios: self.ratios[1..=self.gear_count].iter().map(|row| row.map(f64::from)).collect(),
            clutch_torque: f64::from(self.power.clutch_torque), health: f64::from(self.power.health),
            mass_radius: f64::from(self.mass_radius), rolling: f64::from(self.rolling), aero: f64::from(self.aero),
        }
    }

    pub(crate) fn compatible(&self, ratio_count: usize) -> bool {
        self.gear_count > 0 && self.gear_count < self.ratios.len() && self.gear_count < ratio_count
            && self.gear_unlock_ticks[..2] == [0, 0]
            && (self.longitudinal.service_ramp == 0. || self.longitudinal.valid())
            && self.mass_radius.is_finite() && self.mass_radius > 0.
            && self.power.redline > 0. && self.ratios[1..=self.gear_count].iter().flatten().all(|x| x.is_finite() && *x > 0.)
    }

    pub(crate) fn gear_available(&self, gear: usize, tick: usize) -> bool {
        self.gear_unlock_ticks.get(gear).is_some_and(|&unlock| tick >= unlock as usize)
    }
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct State {
    pub index: usize,
    pub finish: usize,
    pub offset: f32,
    pub speed_offset: f32,
    pub shift_offset: f32,
    pub shift_ticks: i32,
    pub target_gear: i32,
    pub ticks: usize,
    pub raw_controls: i32,
    pub pedal: f32,
    pub line_bias: f32,
}

#[repr(C)]
pub struct Command {
    pub steer: f32,
    pub gas: f32,
    pub brake: f32,
    pub clutch: f32,
    pub gear: i32,
    pub edge_steer: f32,
    pub edge_speed: f32,
    pub route_index: f32,
    pub edge_gas_limit: f32,
    pub edge_brake_floor: f32,
}

impl Command {
    pub(crate) fn guard_pedals(&self, gas: &mut f32, brake: &mut f32) -> f32 {
        let before = (*gas, *brake);
        *gas = gas.min(self.edge_gas_limit);
        *brake = brake.max(self.edge_brake_floor);
        (before.0 - *gas).max(*brake - before.1)
    }
}

pub(crate) fn analog_steer(angle: f32, linearity: f32) -> f32 {
    let magnitude = angle.abs();
    let k = linearity.clamp(0., 1.);
    if magnitude == 0. { 0. } else {
        (2. * magnitude / (k + (k * k + 4. * (1. - k) * magnitude).sqrt())).copysign(angle)
    }
}

#[repr(C)]
#[derive(Clone, Copy, Deserialize, Serialize, PartialEq)]
pub struct Stability {
    pub onset_deg: f32,
    pub full_deg: f32,
    pub steering: f32,
    pub throttle_cut: f32,
}

impl Stability {
    pub(crate) fn valid(self) -> bool {
        0. <= self.onset_deg && self.onset_deg < self.full_deg && self.full_deg <= 90.
            && (0. ..=1.).contains(&self.steering) && (0. ..=1.).contains(&self.throttle_cut)
    }

    pub(crate) fn apply(self, forward: [f32; 2], velocity: [f32; 2], lock: f32, steer: &mut f32, gas: &mut f32) {
        // Positive slip puts the velocity to the right of the body. The steering input uses the same right-positive sign.
        let slip = (velocity[0] * forward[1] - velocity[1] * forward[0]).atan2(dot(velocity, forward));
        let blend = ((slip.abs().to_degrees() - self.onset_deg) / (self.full_deg - self.onset_deg)).clamp(0., 1.);
        let weight = blend * blend * (3. - 2. * blend);
        let countersteer = (slip / lock.max(0.12)).clamp(-1., 1.);
        *steer += (countersteer - *steer) * (weight * self.steering);
        *gas *= 1. - weight * self.throttle_cut;
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_stability(
    policy: *const Stability, fx: f32, fz: f32, vx: f32, vz: f32, lock: f32, steer: *mut f32, gas: *mut f32,
) {
    unsafe { (*policy).apply([fx, fz], [vx, vz], lock, &mut *steer, &mut *gas) };
}

#[repr(C)]
#[derive(Clone, Copy, Deserialize, Serialize, PartialEq)]
pub struct DriftControl {
    pub start: f32,
    pub peak: f32,
    pub settle: f32,
    pub target_deg: f32,
    pub slip_gain: f32,
    pub yaw_seconds: f32,
    pub wheelbase_m: f32,
}

impl DriftControl {
    pub(crate) fn valid(self) -> bool {
        0. <= self.start && self.start < self.peak && self.peak < self.settle && self.settle.is_finite()
            && self.target_deg.abs() < 90. && self.slip_gain.is_finite() && self.slip_gain > 0.
            && self.yaw_seconds.is_finite() && self.yaw_seconds >= 0.
            && self.wheelbase_m.is_finite() && self.wheelbase_m > 0.
    }

    fn target(self, phase: f32) -> f32 {
        let progress = ((phase - self.start) / (self.peak - self.start))
            .min((self.settle - phase) / (self.settle - self.peak)).clamp(0., 1.);
        self.target_deg.to_radians() * progress * progress * (3. - 2. * progress)
    }

    fn course_yaw(self, road: &[[f32; 5]], phase: f32, speed: f32) -> f32 {
        if road.len() < 3 { return 0.; }
        let last = road.len() - 1;
        let phase = phase.clamp(0., last as f32);
        let i = phase as usize;
        let point = |index: usize| [road[index][0], road[index][1]];
        let [a, b] = [point(i), point((i + 1).min(last))];
        let origin = std::array::from_fn(|axis| a[axis] + (b[axis] - a[axis]) * (phase - i as f32));
        let [mut before, mut after] = [phase; 2];
        let [mut start, mut end] = [origin; 2];
        let span = self.wheelbase_m.max(speed * 0.16);
        travel_path(point, &mut before, &mut start, span, false, last);
        travel_path(point, &mut after, &mut end, span, true, last);
        let entry = std::array::from_fn(|axis| origin[axis] - start[axis]);
        let exit = std::array::from_fn(|axis| end[axis] - origin[axis]);
        let chord = std::array::from_fn(|axis| end[axis] - start[axis]);
        let extent = (dot(entry, entry) * dot(exit, exit) * dot(chord, chord)).sqrt();
        if extent > 0. { speed * 2. * dot(right(entry), exit) / extent } else { 0. }
    }

    pub(crate) fn steering(self, road: &[[f32; 5]], phase: f32, forward: [f32; 2], velocity: [f32; 2],
                           native_yaw: f32, lock: f32, reference: f32) -> f32 {
        let speed = dot(velocity, velocity).sqrt();
        if speed <= 1. || lock <= 0. || phase < self.start { return reference; }
        let beta = dot(velocity, right(forward)).atan2(dot(velocity, forward));
        let target = self.target(phase);
        // Native positive Y turns the body left, while steering and beta are right-positive.
        // Use the guide curvature. Wheel steer is rate-limited and includes lateral feedback.
        let reference_yaw = self.course_yaw(road, phase, speed);
        let correction = self.slip_gain * (beta - target) + self.yaw_seconds * (native_yaw + reference_yaw);
        let weight = (beta.abs().max(target.abs()) / 0.14).min(1.) * ((speed - 1.) / 4.).min(1.);
        (reference + weight * correction / lock).clamp(-1., 1.)
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_drift_steering(
    policy: *const DriftControl, road: *const [f32; 5], count: usize, phase: f32, fx: f32, fz: f32, vx: f32, vz: f32,
    native_yaw: f32, lock: f32, reference: f32,
) -> f32 {
    let guide = if count == 0 { &[][..] } else { unsafe { std::slice::from_raw_parts(road, count) } };
    unsafe { (*policy).steering(guide, phase, [fx, fz], [vx, vz], native_yaw, lock, reference) }
}

#[cfg(test)]
#[test]
fn drift_builds_signed_slip_then_recovers_and_damps_excess_yaw() {
    let rule = DriftControl { start: 5., peak: 15., settle: 25., target_deg: 15.,
        slip_gain: 0.9, yaw_seconds: 0.12, wheelbase_m: 3. };
    assert!(rule.valid());
    let steering = |phase, vx, yaw| rule.steering(&[], phase, [0., 1.], [vx, 20.], yaw, 0.5, 0.);
    assert_eq!(steering(5., 0., 0.), 0.);
    assert!(steering(15., 0., 0.) < 0.);
    let recovery = steering(25., 4., 0.);
    assert!(recovery > 0. && steering(25., 4., 1.) > recovery);
    let mirrored = DriftControl { target_deg: -rule.target_deg, ..rule };
    assert_eq!(steering(15., 4., 1.), -mirrored.steering(&[], 15., [0., 1.], [-4., 20.], -1., 0.5, 0.));
    assert_eq!(rule.steering(&[], 25., [0., 1.], [0., 0.], 0., 0.5, 0.2), 0.2);
    let right_turn = [[0., 0., 0., 0., 0.], [0., 3., 0., 0., 0.], [3., 6., 0., 0., 0.]];
    assert!(rule.course_yaw(&right_turn, 1., 20.) > 0.);
}

#[repr(C)]
#[derive(Clone, Copy, Deserialize, Serialize, PartialEq)]
pub struct BrakeRelease {
    pub release_m_s: f32,
    pub full_m_s: f32,
    pub pressure: f32,
    #[serde(default, skip_serializing_if = "zero_pressure_reserve")]
    pub grip_reserve: f32,
}

fn zero_pressure_reserve(value: &f32) -> bool { *value == 0. }

impl BrakeRelease {
    pub(crate) fn new(release_m_s: f32, full_m_s: f32, pressure: f32) -> Self {
        Self { release_m_s, full_m_s, pressure, grip_reserve: 0. }
    }

    pub(crate) fn valid(self) -> bool {
        0. <= self.release_m_s && self.release_m_s < self.full_m_s && self.full_m_s.is_finite()
            && (0. ..=1.).contains(&self.pressure) && (0. ..=1.).contains(&self.grip_reserve)
    }

    pub(crate) fn pressure_at(self, speed: f32) -> f32 {
        let weight = ((speed - self.release_m_s) / (self.full_m_s - self.release_m_s)).clamp(0., 1.);
        self.pressure * weight
    }
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct BrakeContact {
    pub velocity: [f32; 3],
    pub rolling: [f32; 3],
    pub longitudinal_limit: f32,
    pub service_force: f32,
    pub full_grip_sine: f32,
}

pub(crate) fn contact_brake_pressure(request: f32, reserve: f32, wheels: &[BrakeContact; 4]) -> f32 {
    let mut pressure = request;
    for wheel in wheels {
        if wheel.service_force <= 0. || wheel.longitudinal_limit <= 0. || wheel.full_grip_sine <= 0. {
            continue;
        }
        let speed_squared = dot3(wheel.velocity, wheel.velocity);
        let rolling_speed = dot3(wheel.velocity, wheel.rolling);
        let sine = (1. - rolling_speed * rolling_speed / speed_squared.max(f32::MIN_POSITIVE)).max(0.).sqrt();
        let lateral = reserve * (sine / wheel.full_grip_sine).min(1.);
        let usable = ((1. - lateral * lateral).sqrt() * wheel.longitudinal_limit) / wheel.service_force;
        pressure = pressure.min(usable);
    }
    pressure
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_contact_brake(request: f32, reserve: f32, wheels: *const [BrakeContact; 4]) -> f32 {
    contact_brake_pressure(request, reserve, unsafe { &*wheels })
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_fleet_brake_release(policy: BrakeRelease, speed: f32) -> f32 {
    policy.pressure_at(speed)
}

#[cfg(test)]
#[test]
fn contact_brake_reserves_lateral_force_without_adding_pressure() {
    let contact = BrakeContact { velocity: [0., 0., 20.], rolling: [0., 0., 1.],
        longitudinal_limit: 2400., service_force: 4000., full_grip_sine: 0.14 };
    let mut wheels = [BrakeContact::default(); 4];
    wheels[0] = contact;
    assert_eq!(contact_brake_pressure(0.9, 0.6, &wheels), 0.6);
    wheels[1] = BrakeContact { velocity: [4., 0., 20.], ..contact };
    assert!((contact_brake_pressure(0.9, 0.6, &wheels) - 0.48).abs() < 1e-6);
    assert_eq!(contact_brake_pressure(0.2, 0.6, &wheels), 0.2);
    assert_eq!(contact_brake_pressure(0., 0.6, &wheels), 0.);
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_fleet_analog_steer(angle: f32, linearity: f32) -> f32 {
    analog_steer(angle, linearity)
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_fleet_steering_transition(
    phase: f32, start: f32, end: f32, strength: f32, previous: f32, current: f32, next: f32,
) -> f32 {
    let width = (end - start) * 0.5 * strength;
    if width <= 0. {
        return current;
    }
    let (distance, neighbour) = if phase - start < end - phase {
        (phase - start, previous)
    } else {
        (end - phase, next)
    };
    let t = (distance / width).clamp(0., 1.);
    let weight = 0.5 * (1. - t * t * (3. - 2. * t));
    current + (neighbour - current) * weight
}

#[cfg(test)]
#[test]
fn steering_transition_joins_unequal_spans_at_the_same_command() {
    let transition = mml_fleet_steering_transition;
    assert_eq!(transition(2., 0., 2., 1., 0., 0.5, -0.5), 0.);
    assert_eq!(transition(2., 2., 5., 1., 0.5, -0.5, 0.), 0.);
    assert_eq!(transition(3.5, 2., 5., 1., 0.5, -0.5, 0.), -0.5);
    assert_eq!(transition(5., 2., 5., 1., 0.5, -0.5, 0.5), 0.);
    assert_eq!(transition(2., 2., 5., 0., 0.5, -0.5, 0.), -0.5);
}

fn right([x, z]: [f32; 2]) -> [f32; 2] {
    [z, -x]
}
fn dot(a: [f32; 2], b: [f32; 2]) -> f32 {
    a[0] * b[0] + a[1] * b[1]
}

fn road_sample<const N: usize>(rows: &[[f32; N]], index: f32) -> [f32; N] {
    let index = index.clamp(0., (rows.len() - 1) as f32);
    let i = index as usize;
    let a = rows[i];
    let b = rows[(i + 1).min(rows.len() - 1)];
    let fraction = index - i as f32;
    std::array::from_fn(|j| a[j] + fraction * (b[j] - a[j]))
}

pub(crate) fn fractional_index(road: &[[f32; 5]], index: usize, position: [f32; 2]) -> f32 {
    let [x, z, nx, nz, _] = road[index];
    let along = (position[1] - z) * nx - (position[0] - x) * nz;
    let first = if along < 0. {
        index.saturating_sub(1)
    } else {
        index
    };
    let a = road[first];
    let b = road[(first + 1).min(road.len() - 1)];
    let delta = [b[0] - a[0], b[1] - a[1]];
    let from_start = [position[0] - a[0], position[1] - a[1]];
    first as f32 + (dot(from_start, delta) / dot(delta, delta).max(0.001)).clamp(0., 1.)
}

fn continuous_pedals(propulsion_speed: f32, braking_speed: f32, speed: f32) -> (f32, f32) {
    (
        ((propulsion_speed - speed - 0.10) * 1.15).clamp(0., 1.),
        ((speed - braking_speed - 0.28) * 0.62).clamp(0., 0.8),
    )
}

fn propulsion_speed(road: &[[f32; 5]], station: f32, braking_speed: f32, offset: f32) -> f32 {
    // The local profile governs propulsion. The upcoming, possibly lower
    // target can engage the service brake independently on the approach.
    braking_speed.max(road_sample(road, station)[4] + offset)
}

#[test]
fn approach_speed_targets_allow_overlapping_pedals() {
    let road = [[0., 0., 0., 1., 23.], [1., 0., 0., 1., 20.]];
    let propulsion = propulsion_speed(&road, 0., 20., 0.);
    let (gas, brake) = continuous_pedals(propulsion, 20., 21.);
    assert!(gas > 0. && brake > 0.);
    assert_eq!(continuous_pedals(0., 0., 20.).0, 0.);
}

fn edge_pedal_limits(risk: f32) -> (f32, f32) {
    (1. - (0.76 * risk).clamp(0., 1.), ((risk - 0.10) * 0.54).clamp(0., 0.64))
}

#[cfg(test)]
fn edge_pedals(base_gas: f32, base_brake: f32, risk: f32) -> (f32, f32) {
    let (gas, brake) = edge_pedal_limits(risk);
    (base_gas * gas, base_brake.max(brake))
}

#[test]
fn planned_pedals_cannot_override_the_road_guard() {
    let (edge_gas_limit, edge_brake_floor) = edge_pedal_limits(0.5);
    let feedback = Command { steer: 0., gas: 0., brake: 0., clutch: 0., gear: -2,
        edge_steer: 0., edge_speed: 0., route_index: 0., edge_gas_limit, edge_brake_floor };
    let (mut gas, mut brake) = (1., 0.);
    assert!(feedback.guard_pedals(&mut gas, &mut brake) > 0.);
    assert_eq!((gas, brake), (edge_gas_limit, edge_brake_floor));
    assert_eq!(feedback.guard_pedals(&mut gas, &mut brake), 0.);
}

pub(crate) fn legal_gear(model: &ShiftModel, rps: f32, effective: usize, target: usize) -> bool {
    let from = model.ratios[effective][0];
    let to = model.ratios[target][0];
    (to / from) * rps <= model.power.redline
}

pub(crate) const AUTO_GEAR_AFTER_PEDALS: i32 = -3;

fn ready_for_shift(model: &ShiftModel, selected: i32, effective: i32, clutch: f32) -> bool {
    selected == effective && effective > 0 && effective as usize <= model.gear_count
        && (model.longitudinal.service_ramp == 0. || clutch >= model.power.clutch_target)
}

pub(crate) fn scheduled_gear(model: &ShiftModel, target: usize, selected: i32, effective: i32, rps: f32, clutch: f32) -> i32 {
    if ready_for_shift(model, selected, effective, clutch)
        && target > 0 && target <= model.gear_count && target != selected as usize
        && legal_gear(model, rps, effective as usize, target) {
        return target as i32;
    }
    -2
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_scheduled_gear(
    model: *const ShiftModel, target: u32, selected: i32, effective: i32, rps: f32, clutch: f32,
) -> i32 {
    unsafe { model.as_ref() }.map_or(-2, |model| scheduled_gear(model, target as usize, selected, effective, rps, clutch))
}

pub(crate) fn clutch_downshift(model: &ShiftModel, target: usize, hold_open: bool,
                              car: &Vehicle, tick: usize, gas: &mut f32, brake: &mut f32, pedal: &mut f32) -> i32 {
    if car.effective_gear == target as i32 && car.gear == car.effective_gear {
        (*gas, *brake, *pedal) = (1., 0., 0.);
        return -2;
    }
    *gas = 0.;
    let in_gear = car.effective_gear as usize;
    let safe = target > 0 && target <= model.gear_count && target < in_gear && in_gear <= model.gear_count
        && model.gear_available(target, tick) && legal_gear(model, car.rps, in_gear, target)
        && car.speed * model.ratios[target][0] / model.ratios[target][1] <= model.power.redline;
    *pedal = u8::from(hold_open || safe || car.gear == target as i32).into();
    if safe && car.clutch <= 0. && car.gear == car.effective_gear { target as i32 } else { -2 }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_clutch_downshift(model: *const ShiftModel, target: u32, hold_open: bool,
    car: &Vehicle, tick: usize, gas: &mut f32, brake: &mut f32, pedal: &mut f32) -> i32 {
    unsafe { model.as_ref() }.map_or(-2, |model| clutch_downshift(model, target as usize, hold_open, car, tick, gas, brake, pedal))
}

fn shift_progress(
    model: &ShiftModel,
    road: &[[f32; 5]],
    index: f32,
    car: &Vehicle,
    target: usize,
    speed_offset: f32,
    pedals: Option<[f32; 2]>,
) -> f32 {
    const DT: f32 = 0.016;
    let mut engaged = car.effective_gear as usize;
    let (mut speed, mut rps, mut clutch) = (car.speed, car.rps, car.clutch);
    let mut distance = 0.;
    // Compare both branches through the stock clutch release and recovery.
    // Chassis motion is longitudinal here. The route's speed envelope supplies
    // the upcoming braking and corner-speed constraints.
    for _ in 0..96 {
        let [ratio, divisor] = model.ratios[engaged];
        let [throttle, brake] = pedals.unwrap_or_else(|| {
            let station = index + distance * 0.5;
            let cap = road_sample(road, station + (0.11 * speed).max(1.))[4] + speed_offset;
            let (gas, brake) = continuous_pedals(propulsion_speed(road, station, cap, speed_offset), cap, speed);
            [gas, brake]
        });
        let rpm = f64::from(rps) * 60.;
        let [motor, torque, _, _, _, _, _] = prepare_power(
            &model.power,
            &model.curve,
            rpm,
            speed,
            throttle,
            clutch,
            ratio,
            divisor,
            0.,
            false,
        );
        let speed_squared = speed * speed;
        let braking = if pedals.is_some() && brake > 0. {
            let grip = model.longitudinal.grip(speed_squared);
            let (lock, service) = model.longitudinal.brake_capacity(&grip);
            brake.min(lock) * service
        } else { 5.8 * brake };
        let acceleration = torque / model.mass_radius - model.rolling - model.aero * speed_squared - braking;
        let next_speed = (speed + DT * acceleration).max(0.);
        let [next_rps, next_clutch, shifted] = finish_power(
            &model.power,
            rpm,
            next_speed,
            ratio,
            divisor,
            motor,
            clutch,
            DT,
            torque.abs(),
            engaged != target,
            false,
            clutch,
        );
        if shifted != 0. {
            engaged = target;
        }
        distance += DT * (speed + next_speed) * 0.5;
        (speed, rps, clutch) = (next_speed, next_rps, next_clutch);
    }
    distance
}

fn choose_gear(
    model: &ShiftModel,
    road: &[[f32; 5]],
    index: f32,
    car: &Vehicle,
    offset: f32,
    tick: usize,
    pedals: Option<[f32; 2]>,
) -> i32 {
    let gear = car.effective_gear as usize;
    if gear == 0 || gear > model.gear_count {
        return -2;
    }
    let mut best = None;
    let mut unshifted_power = None;
    let mut requested = -2;
    for candidate in 1..=model.gear_count {
        if candidate == gear || !model.gear_available(candidate, tick)
            || !legal_gear(model, car.rps, gear, candidate) { continue; }
        let incumbent =
            best.get_or_insert_with(|| shift_progress(model, road, index, car, gear, offset, pedals));
        let progress = shift_progress(model, road, index, car, candidate, offset, pedals);
        if progress <= *incumbent { continue; }
        if pedals.is_some_and(|p| p[0] < 1. || p[1] > 0.) {
            // A brief lift can make removing engine drag look faster. The target
            // must also repay its interruption with power back on at corner exit.
            let full_power = Some([1., 0.]);
            let hold = *unshifted_power.get_or_insert_with(|| {
                shift_progress(model, road, index, car, gear, offset, full_power)
            });
            if shift_progress(model, road, index, car, candidate, offset, full_power) <= hold { continue; }
        }
        *incumbent = progress;
        requested = candidate as i32;
    }
    requested
}

pub(crate) fn physical_gear(model: &ShiftModel, speed: f32, rps: f32, clutch: f32, selected: i32,
                            effective: i32, tick: usize, gas: f32, brake: f32, handbrake: bool) -> i32 {
    if !ready_for_shift(model, selected, effective, clutch) || gas <= model.power.minimum_throttle || handbrake {
        return -2;
    }
    // Distance through a shift is a propulsion objective. During deliberate
    // deceleration it would reward shifts that remove engine braking.
    // Explicit gear schedules can still preselect a gear while braking.
    if brake > 0. {
        let speed_squared = speed * speed;
        let grip = model.longitudinal.grip(speed_squared);
        let (lock, service) = model.longitudinal.brake_capacity(&grip);
        let opposition = brake.min(lock) * service + model.rolling + model.aero * speed_squared;
        let can_pull = (1..=model.gear_count).filter(|&gear| model.gear_available(gear, tick)
            && legal_gear(model, rps, effective as usize, gear)).any(|gear| {
            let [ratio, divisor] = model.ratios[gear];
            let synchronous_rpm = f64::from(speed * ratio / divisor) * 60.;
            let [_, torque, ..] = prepare_power(&model.power, &model.curve, synchronous_rpm, speed,
                gas, clutch, ratio, divisor, 0., false);
            torque / model.mass_radius > opposition
        });
        if !can_pull { return -2; }
    }
    let car = Vehicle { pos: [0.; 2], forward: [0.; 2], velocity: [0.; 2], speed, yaw_rate: 0.,
        wheel_angle: 0., lock: 0., rps, clutch, gear: selected, effective_gear: effective };
    choose_gear(model, &[], 0., &car, 0., tick, Some([gas, brake]))
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_physical_gear(model: *const ShiftModel, speed: f32, rps: f32, clutch: f32,
                                             selected: i32, effective: i32, tick: usize, gas: f32, brake: f32,
                                             handbrake: bool) -> i32 {
    unsafe { model.as_ref() }.map_or(-2, |model| {
        physical_gear(model, speed, rps, clutch, selected, effective, tick, gas, brake, handbrake)
    })
}

pub(crate) fn steering_feedback_limit(wheelbase: f32, speed: f32) -> f32 {
    (wheelbase * 8.8 / speed.max(8.).powi(2)).atan() + 0.044
}

const ADAPTIVE_STEERING: i32 = 2;
pub(crate) const PREVIEW_TRACKING: i32 = i32::MIN;
const STEERING_START_SHIFT: u32 = 2;

// Keep the existing native driver-state layout. The high bits hold the
// first route station eligible for additional steering authority.
#[unsafe(no_mangle)]
pub extern "C" fn mml_fleet_adaptive_steering_flags(from: u32) -> i32 {
    ((from.min(i32::MAX as u32 >> STEERING_START_SHIFT) << STEERING_START_SHIFT) as i32) | ADAPTIVE_STEERING
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_fleet_adaptive_steering_start(flags: i32) -> u32 {
    ((flags & !PREVIEW_TRACKING) as u32) >> STEERING_START_SHIFT
}

fn adaptive_steering_limit(base: f32, slip: f32, yaw: f32, yaw_target: f32, angle: f32) -> f32 {
    let stable = ((0.18 - slip.abs()) / 0.12).clamp(0., 1.);
    let response = (yaw * yaw_target.signum() / yaw_target.abs().max(0.12)).clamp(0., 1.);
    let extra = (angle.abs() - base).clamp(0., base * 0.35);
    base + extra * stable * (0.35 + 0.65 * response)
}

fn path_offset(edges: [f32; 2], wheels: [f32; 2], state: &State) -> f32 {
    let left = edges[0] - wheels[0];
    let right = edges[1] - wheels[1];
    let baseline = state.offset.max(left).min(right);
    if state.line_bias < 0. {
        baseline - state.line_bias * (left.min(baseline) - baseline)
    } else {
        baseline + state.line_bias * (right.max(baseline) - baseline)
    }
}

pub(crate) fn active_guide_point(row: [f32; 5], edges: [f32; 2], wheels: [f32; 2], state: &State) -> [f32; 2] {
    let [x, z, nx, nz, _] = row;
    let offset = path_offset(edges, wheels, state);
    [x + nx * offset, z + nz * offset]
}

fn guide_projection(point: impl Fn(usize) -> [f32; 2], last: usize, index: usize, position: [f32; 2])
    -> (f32, [f32; 2], f32, [f32; 2])
{
    // Both steering and scoring project onto the active, ordered guide.
    let project = |i| {
        let [a, b] = [point(i), point(i + 1)];
        let delta = [b[0] - a[0], b[1] - a[1]];
        let from = [position[0] - a[0], position[1] - a[1]];
        let t = (dot(from, delta) / dot(delta, delta).max(0.001)).clamp(0., 1.);
        let p = [a[0] + t * delta[0], a[1] + t * delta[1]];
        let error = [position[0] - p[0], position[1] - p[1]];
        (i as f32 + t, p, dot(error, error), delta)
    };
    let previous = project(index.saturating_sub(1));
    let next = project(index.min(last - 1));
    if previous.2 < next.2 { previous } else { next }
}

#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq)]
pub(crate) struct TrackingError {
    peak_squared: f32,
    integrated_squared: f32,
    metres: f32,
}

#[derive(Clone, Copy, Default, Serialize)]
pub(crate) struct TrackingScore {
    pub(crate) peak_m: f32,
    pub(crate) rms_m: f32,
}

impl TrackingError {
    pub(crate) fn observe(&mut self, road: &[[f32; 5]], edges: &[[f32; 2]], wheels: &[[f32; 2]; 4],
                          state: &State, previous: [f32; 2], position: [f32; 2]) {
        let wheel_bounds = [wheels.iter().map(|w| w[1]).fold(0., f32::min),
            wheels.iter().map(|w| w[1]).fold(0., f32::max)];
        let point = |i: usize| active_guide_point(road[i], edges[i], wheel_bounds, state);
        let last = road.len() - 1;
        let coarse = state.index;
        let index = if coarse < last {
            let next = point(coarse + 1);
            let current = point(coarse);
            let delta = |origin: [f32; 2]| [position[0] - origin[0], position[1] - origin[1]];
            coarse + usize::from(dot(delta(next), delta(next)) < dot(delta(current), delta(current)))
        } else { coarse };
        let (_, origin, _, tangent) = guide_projection(point, last, index, position);
        let error = [position[0] - origin[0], position[1] - origin[1]];
        let squared = dot(error, right(tangent)).powi(2) / dot(tangent, tangent).max(0.001);
        let movement = [position[0] - previous[0], position[1] - previous[1]];
        let distance = dot(movement, movement).sqrt();
        self.peak_squared = self.peak_squared.max(squared);
        self.integrated_squared += squared * distance;
        self.metres += distance;
    }

    pub(crate) fn score(self) -> TrackingScore {
        TrackingScore { peak_m: self.peak_squared.sqrt(), rms_m: if self.metres > 0. {
            (self.integrated_squared / self.metres).sqrt()
        } else { self.peak_squared.sqrt() } }
    }
}

fn travel_path(point: impl Fn(usize) -> [f32; 2], phase: &mut f32, position: &mut [f32; 2],
               mut metres: f32, forward: bool, last: usize) {
    let limit = if forward { last } else { 0 };
    while *phase != limit as f32 {
        let station = *phase as usize;
        let next = if forward { station + 1 } else { station - usize::from(*phase == station as f32) };
        let end = point(next);
        let delta = [end[0] - position[0], end[1] - position[1]];
        let length = dot(delta, delta).sqrt();
        if length > metres {
            let t = metres / length;
            *phase += (next as f32 - *phase) * t;
            *position = [position[0] + t * delta[0], position[1] + t * delta[1]];
            return;
        }
        *position = end;
        *phase = next as f32;
        metres -= length;
    }
    // Extend the terminal tangent so a preview beyond a gate still has a
    // direction. The progress and finish checks use the original route.
    let a = point(limit);
    let b = point(if forward { last - 1 } else { 1 });
    let delta = [a[0] - b[0], a[1] - b[1]];
    let scale = metres / dot(delta, delta).sqrt().max(0.001);
    *position = [position[0] + scale * delta[0], position[1] + scale * delta[1]];
}

const fn dot3(x: [f32; 3], y: [f32; 3]) -> f32 {
    x[0] * y[0] + x[1] * y[1] + x[2] * y[2]
}

const fn solve_preview(reference: [f32; 5], state: [f32; 3]) -> f32 {
    // The state is cross-track displacement in step lengths, course error,
    // and measured yaw over one step. The input is the requested turn per step.
    // Linear yaw response over a step gives the discrete A and B below.
    let a = [[1., 0., 0.], [1., 1., 0.], [0.4, 0.7, 0.4]];
    let b = [0.1, 0.3, 0.6];
    // Recover course and yaw within the preview while leaving transient
    // cross-track error time to decay. Rapid steering above the linear tyre
    // range invalidates the response model, so steering effort dominates
    // the cost of forcing an immediate return to the centre.
    let q = [0.10, 0.55, 0.80];
    let r = 6.;
    let mut p = [[0.; 3]; 3];
    let mut d = [0.; 3];
    let mut i = reference.len();
    while i > 0 {
        i -= 1;
        let turn = reference[i];
        let mut j = 0;
        while j < 3 {
            p[j][j] += q[j];
            j += 1;
        }
        d[2] -= q[2] * turn;
        let disturbance = [-0.5 * turn, -turn, 0.];
        let affine = [dot3(p[0], disturbance) + d[0], dot3(p[1], disturbance) + d[1], dot3(p[2], disturbance) + d[2]];
        let pb = [dot3(p[0], b), dot3(p[1], b), dot3(p[2], b)];
        let denominator = r + dot3(b, pb);
        let cross = [dot3(a[0], pb), dot3(a[1], pb), dot3(a[2], pb)];
        // Reserve steering effort for the upcoming arc. A line tangent can
        // change sharply from one interval to the next, while the tyres need
        // time to establish the corresponding yaw rate. Weight each metre
        // by the lateral motion it contributes before the end of the horizon.
        let mut planned_turn = 0.;
        let remaining = reference.len() - i;
        let mut look = 0;
        while look < remaining {
            planned_turn += reference[i + look] * (2 * (remaining - look) - 1) as f32;
            look += 1;
        }
        planned_turn /= (remaining * remaining) as f32;
        let linear = dot3(b, affine) - r * planned_turn;
        if i == 0 { return -(dot3(cross, state) + linear) / denominator; }
        let previous = p;
        j = 0;
        while j < 3 {
            d[j] = dot3(a[j], affine) - cross[j] * linear / denominator;
            let mut k = 0;
            while k < 3 {
                let pa = [dot3(previous[0], a[k]), dot3(previous[1], a[k]), dot3(previous[2], a[k])];
                p[j][k] = dot3(a[j], pa) - cross[j] * cross[k] / denominator;
                k += 1;
            }
            j += 1;
        }
    }
    unreachable!()
}

// The unconstrained preview is linear in the measured state and the five
// future reference turns. Solve the eight basis cases at compile time.
const PREVIEW_GAINS: ([f32; 3], [f32; 5]) = {
    let mut state_gains = [0.; 3];
    let mut line_gains = [0.; 5];
    let mut i = 0;
    while i < state_gains.len() {
        let mut basis = [0.; 3];
        basis[i] = 1.;
        state_gains[i] = solve_preview([0.; 5], basis);
        i += 1;
    }
    i = 0;
    while i < line_gains.len() {
        let mut basis = [0.; 5];
        basis[i] = 1.;
        line_gains[i] = solve_preview(basis, [0.; 3]);
        i += 1;
    }
    (state_gains, line_gains)
};

fn preview_curvature(reference: [f32; 5], state: [f32; 3]) -> f32 {
    let (state_gains, line_gains) = PREVIEW_GAINS;
    dot3(state_gains, state) + reference.iter().zip(line_gains).map(|(turn, gain)| turn * gain).sum::<f32>()
}

const STEERING_PREVIEW_STEP_S: f32 = 0.13;
const STEERING_PREVIEW_SAMPLES: usize = 6;

pub(crate) fn steering_preview_distance(speed: f32) -> f32 {
    steering_preview_step(speed) * STEERING_PREVIEW_SAMPLES as f32
}

fn steering_preview_step(speed: f32) -> f32 {
    (speed * STEERING_PREVIEW_STEP_S).max(1.5)
}

fn reference_steering(point: impl Fn(usize) -> [f32; 2], last: usize, state: &State,
                      car: &Vehicle, wheelbase: f32, yaw: f32) -> f32 {
    let metres = steering_preview_step(car.speed);
    let (phase, origin, _, _) = guide_projection(&point, last, state.index, car.pos);
    let mut samples = [origin; STEERING_PREVIEW_SAMPLES + 2];
    let mut before = phase;
    travel_path(&point, &mut before, &mut samples[0], metres, false, last);
    let mut at = phase;
    let mut position = origin;
    for sample in &mut samples[2..] {
        travel_path(&point, &mut at, &mut position, metres, true, last);
        *sample = position;
    }
    let tangent: [[f32; 2]; 6] = std::array::from_fn(|i| {
        [samples[i + 2][0] - samples[i][0], samples[i + 2][1] - samples[i][1]]
    });
    let angle = |a: [f32; 2], b: [f32; 2]| dot(right(a), b).atan2(dot(a, b));
    let reference = std::array::from_fn(|i| angle(tangent[i], tangent[i + 1]));
    let length = dot(tangent[0], tangent[0]).sqrt().max(0.001);
    let lateral = dot([car.pos[0] - origin[0], car.pos[1] - origin[1]], right(tangent[0])) / length;
    // Use the course of the car at speed, and fall back to body heading
    // during launch where the measured velocity has no reliable direction.
    let velocity_weight = ((car.speed - 1.) / 4.).clamp(0., 1.);
    let velocity_scale = velocity_weight / dot(car.velocity, car.velocity).sqrt().max(0.01);
    let course_direction = std::array::from_fn(|i|
        (1. - velocity_weight) * car.forward[i] + velocity_scale * car.velocity[i]);
    let course = angle(tangent[0], course_direction);
    let turn = preview_curvature(reference, [lateral / metres, course, yaw * STEERING_PREVIEW_STEP_S * velocity_weight]);
    (wheelbase * turn / metres).atan()
}

fn guide_curvature(point: impl Fn(usize) -> [f32; 2], last: usize, station: usize) -> f32 {
    let before = station.saturating_sub(2);
    let after = (station + 2).min(last);
    let [p, q, r] = [point(before), point(station), point(after)];
    let a = [q[0] - p[0], q[1] - p[1]];
    let b = [r[0] - q[0], r[1] - q[1]];
    let chord = [a[0] + b[0], a[1] + b[1]];
    let lengths = (dot(a, a) * dot(b, b) * dot(chord, chord)).sqrt();
    if lengths > 0. { 2. * (a[0] * b[1] - a[1] * b[0]).abs() / lengths } else { 0. }
}

fn grip_reserve(lateral_demand: f32, lateral_capacity: f32) -> f32 {
    let fraction = if lateral_capacity > 0. { (lateral_demand / lateral_capacity).min(1.) } else { 1. };
    (1. - fraction * fraction).sqrt()
}

struct BrakeReach {
    lateral: f32,
    pressure_at_lock: f32,
    service: f32,
    drag: f32,
}

impl BrakeReach {
    fn corner_energy(&self, curvature: f32) -> f32 {
        if curvature > 0. { self.lateral / curvature } else { f32::INFINITY }
    }

    fn upstream_energy(&self, exit: f32, distance: f32, curvature: f32) -> f32 {
        if !exit.is_finite() { return exit; }
        let drag_energy = 2. * distance * self.drag;
        let brake_energy = 2. * distance * self.service;
        let available = brake_energy * self.pressure_at_lock;
        if curvature == 0. { return exit + drag_energy + brake_energy.min(available); }
        // Solve for the energy removed by the tyres, using the segment's
        // midpoint energy in the lateral reserve. The positive quadratic
        // root stays continuous as tyre reserve goes to zero.
        let slope = 0.5 * curvature / self.lateral;
        let lateral_fraction = (slope * (2. * exit + drag_energy)).min(1.);
        let reserve_squared = 1. - lateral_fraction * lateral_fraction;
        let load = available * slope;
        let denominator = (reserve_squared + load * load).sqrt() + load * lateral_fraction;
        let braking = if denominator > 0. {
            (available * reserve_squared / denominator).min(brake_energy)
        } else { 0. };
        exit + drag_energy + braking
    }
}

fn energy_preview_window(point: impl Fn(usize) -> [f32; 2], last: usize, phase: f32,
                         speed: f32, ramp: f32, opposition: f32) -> (f32, usize, f32) {
    let station = phase as usize;
    let length = |a: [f32; 2], b: [f32; 2]| {
        let delta = [a[0] - b[0], a[1] - b[1]];
        dot(delta, delta).sqrt()
    };
    let [a, b] = [point(station), point(station + 1)];
    let from = std::array::from_fn(|axis| a[axis] + (phase - station as f32) * (b[axis] - a[axis]));
    let travel_per_tick = speed * 0.016;
    // Cover the support of the curvature estimate and the measured response
    // before comparing a sustained pedal request with the downstream bound.
    let wheel_response = travel_per_tick + 0.5 * ramp * speed;
    let support = length(point(station.saturating_sub(1)), a) + length(a, b);
    let lead = support.max(wheel_response).max(0.001);
    let horizon = lead + speed * speed / (2. * opposition);
    let mut end = station;
    let mut distance = 0.;
    while end < last && distance < horizon {
        let current = if end == station { from } else { point(end) };
        end += 1;
        distance += length(current, point(end));
    }
    (lead, end, distance)
}

pub(crate) fn energy_preview_last_read(point: impl Fn(usize) -> [f32; 2], last: usize, phase: f32,
                                       speed: f32, model: &ShiftModel, direct_brake: bool) -> Option<usize> {
    if !model.longitudinal.energy_preview || phase as usize >= last { return None; }
    let speed = speed.max(0.);
    let speed_squared = speed * speed;
    let grip = model.longitudinal.grip(speed_squared);
    let (lock, service) = model.longitudinal.brake_capacity(&grip);
    let drag = model.rolling + model.aero * speed_squared;
    let (_, end, _) = energy_preview_window(point, last, phase, speed, model.longitudinal.preview_brake_ramp(direct_brake),
                                            lock.min(1.) * service + drag);
    // The curvature at the last preview station reads two more points.
    Some((end + 2).min(last))
}

fn energy_preview_force(point: impl Fn(usize) -> [f32; 2] + Copy, last: usize, phase: f32,
                        speed: f32, ramp: f32, brakes: &BrakeReach) -> f32 {
    let station = phase as usize;
    if station >= last { return f32::INFINITY; }
    let opposition = brakes.pressure_at_lock.min(1.) * brakes.service + brakes.drag;
    let (lead, end, mut distance) = energy_preview_window(point, last, phase, speed, ramp, opposition);
    let [a, b] = [point(station), point(station + 1)];
    let from = std::array::from_fn(|axis| a[axis] + (phase - station as f32) * (b[axis] - a[axis]));
    let travel_per_tick = speed * 0.016;
    let entry = speed * speed;
    let force_at = |energy: f32, travelled: f32| {
        (energy - entry) / (2. * travelled.max(travel_per_tick).max(0.001)) + brakes.drag
    };
    let mut energy = f32::INFINITY;
    let mut force = f32::INFINITY;
    let mut turn = guide_curvature(point, last, end);
    for i in (station + 1..=end).rev() {
        energy = energy.min(brakes.corner_energy(turn));
        if distance <= lead {
            force = force.min(force_at(energy, distance));
        }
        let previous = if i == station + 1 { from } else { point(i - 1) };
        let next = point(i);
        let delta = [previous[0] - next[0], previous[1] - next[1]];
        let segment = dot(delta, delta).sqrt();
        let upstream_distance = (distance - segment).max(0.);
        let previous_turn = guide_curvature(point, last, i - 1);
        let segment_turn = turn.max(previous_turn);
        if distance > lead && upstream_distance <= lead {
            let lead_energy = brakes.upstream_energy(energy, distance - lead, segment_turn)
                .min(brakes.corner_energy(segment_turn));
            force = force.min(force_at(lead_energy, lead));
        }
        energy = brakes.upstream_energy(energy, segment, segment_turn);
        distance = upstream_distance;
        turn = previous_turn;
    }
    force
}

#[test]
fn service_energy_preview_respects_continuous_combined_grip() {
    let brakes = BrakeReach { lateral: 10., pressure_at_lock: 0.5, service: 20., drag: 1. };
    let exit = 100.;
    let distance = 4.;
    let curvature = 0.04;
    let upstream = brakes.upstream_energy(exit, distance, curvature);
    let reserve = grip_reserve(curvature * (upstream + exit) * 0.5, brakes.lateral);
    assert!((upstream - exit - 2. * distance * (brakes.drag + 10. * reserve)).abs() < 0.001);
    assert_eq!(brakes.upstream_energy(exit, distance, 0.), 188.);
    assert_eq!(brakes.upstream_energy(exit, distance, 1.), 108.);
}

#[test]
fn energy_preview_preserves_power_on_a_straight_and_brakes_for_a_linked_turn() {
    let reach = BrakeReach { lateral: 10., pressure_at_lock: 1., service: 8., drag: 1. };
    assert_eq!(energy_preview_force(|i| [i as f32, 0.], 30, 2., 12., 0.016, &reach), f32::INFINITY);
    let linked = |i| if i <= 20 { [i as f32, 0.] } else {
        let angle = (i - 20) as f32 / 10.;
        [20. + 10. * angle.sin(), 10. * (1. - angle.cos())]
    };
    let early = energy_preview_force(linked, 33, 1., 15., 0.016, &reach);
    let entering = energy_preview_force(linked, 33, 17.5, 15., 0.016, &reach);
    assert!(early > 0. && entering < 0., "{early} {entering}");
}

#[test]
fn direct_service_brake_does_not_inherit_the_primary_pedal_ramp() {
    let drive = LongitudinalModel { service_ramp: 2., ..LongitudinalModel::default() };
    let point = |i| [4. * i as f32, 0.];
    let (direct_lead, direct_end, _) =
        energy_preview_window(point, 100, 4.5, 55., drive.preview_brake_ramp(true), 18.);
    let (primary_lead, primary_end, _) =
        energy_preview_window(point, 100, 4.5, 55., drive.preview_brake_ramp(false), 18.);
    assert_eq!(direct_lead, 8.);
    assert!((primary_lead - 55.88).abs() < 0.001);
    assert!(direct_end < primary_end);
}

fn current_lateral_demand(speed: f32, yaw_rate: f32, guide_curvature: f32, direct_energy_preview: bool) -> f32 {
    let observed = (speed * yaw_rate).abs();
    if direct_energy_preview { observed } else { observed.max(guide_curvature * speed * speed) }
}

#[test]
fn direct_energy_preview_reserves_current_grip_from_measured_yaw() {
    assert_eq!(current_lateral_demand(20., 0.25, 0.04, true), 5.);
    assert!((current_lateral_demand(20., 0.25, 0.04, false) - 16.).abs() < 0.001);
}

fn pedals_for_force_limit(force: f32, engine: f32, service: f32, gas_limit: f32,
                          pressure_limit: f32) -> (f32, f32) {
    let gas = if engine > 0. { (force / engine).clamp(0., gas_limit) } else { 0. };
    let brake = if service > 0. { (-force / service).clamp(0., pressure_limit) } else { 0. };
    (gas, brake)
}

#[test]
fn feasible_pedal_effort_passes_through_coasting_and_respects_grip() {
    let pedals = |force| pedals_for_force_limit(force, 6., 16., 1., 0.75);
    assert_eq!(pedals(9.), (1., 0.));
    assert_eq!(pedals(0.6), (0.1, 0.));
    assert_eq!(pedals(0.), (0., 0.));
    assert_eq!(pedals(-0.8), (0., 0.05));
    assert_eq!(pedals(-20.), (0., 0.75));
}

fn physical_pedals(point: impl Fn(usize) -> [f32; 2] + Copy, last: usize, phase: f32,
                   car: &Vehicle, model: &ShiftModel, direct_brake: bool) -> (f32, f32) {
    const DT: f32 = 0.016;
    let speed = car.speed.max(0.);
    let speed_squared = speed * speed;
    let grip = model.longitudinal.grip(speed_squared);
    let lateral = grip.iter().map(|wheel| wheel.0).sum::<f32>();
    let (pressure_at_lock, service) = model.longitudinal.brake_capacity(&grip);
    let pressure = |side| (pressure_at_lock * grip_reserve(side, lateral)).min(1.);
    let drag = model.rolling + model.aero * speed_squared;
    let opposition = pressure_at_lock.min(1.) * service + drag;
    let phase_index = phase as usize;
    let curvature = guide_curvature(point, last, phase_index);
    let curvature = if model.longitudinal.energy_preview && phase_index < last {
        curvature + (phase - phase_index as f32) * (guide_curvature(point, last, phase_index + 1) - curvature)
    } else { curvature };
    // Future guide curvature already constrains the energy at the upcoming
    // stations. The direct driver budgets this tick from the observed motion.
    let current_lateral = current_lateral_demand(speed, car.yaw_rate, curvature,
        direct_brake && model.longitudinal.energy_preview);
    let engine = usize::try_from(car.effective_gear).ok().filter(|&gear| gear > 0 && gear <= model.gear_count)
        .map_or(0., |gear| {
            let [ratio, divisor] = model.ratios[gear];
            let [_, torque, ..] = prepare_power(&model.power, &model.curve, f64::from(car.rps) * 60.,
                speed, 1., car.clutch, ratio, divisor, 0., false);
            torque / model.mass_radius
        });
    let drive = grip.iter().map(|wheel| wheel.1).sum::<f32>() * grip_reserve(current_lateral, lateral);
    let gas = if engine > 0. { (drive / engine).min(1.) } else { 1. };
    if model.longitudinal.energy_preview {
        let brakes = BrakeReach { lateral, pressure_at_lock, service, drag };
        let force = energy_preview_force(point, last, phase, speed,
            model.longitudinal.preview_brake_ramp(direct_brake), &brakes);
        if force >= engine * gas { return (gas, 0.); }
        return pedals_for_force_limit(force, engine, service, gas, pressure(current_lateral));
    }
    let upcoming_tick_speed = (speed + DT * (engine * gas - drag)).max(0.);
    let projected = upcoming_tick_speed * upcoming_tick_speed;
    let lag = speed * (DT + model.longitudinal.service_ramp * 0.5);
    let horizon = projected / (2. * opposition) + lag;
    let mut distance = 0.;
    let mut available_energy = 0.;
    let mut feasible_energy = projected;
    let [a, b] = [point(phase_index), point((phase_index + 1).min(last))];
    let mut previous = std::array::from_fn::<_, 2, _>(|axis| a[axis] + (phase - phase_index as f32) * (b[axis] - a[axis]));
    for i in phase_index + 1..=last {
        let next_point = point(i);
        let delta = [next_point[0] - previous[0], next_point[1] - previous[1]];
        let next = distance + dot(delta, delta).sqrt();
        let curvature = guide_curvature(point, last, i);
        let arriving = (projected - available_energy).max(0.);
        let braking = pressure(curvature * arriving) * service;
        let effective_distance = (next - lag).max(0.) - (distance - lag).max(0.);
        available_energy += 2. * effective_distance * (braking + drag);
        if curvature > 0. {
            // Reuse the braking reach computed from the full-power trial. Entering
            // slower can only increase the longitudinal reserve in this model.
            feasible_energy = feasible_energy.min(lateral / curvature + available_energy);
        }
        if next >= horizon { break; }
        previous = next_point;
        distance = next;
    }
    if feasible_energy >= projected { return (gas, 0.); }
    let force = (feasible_energy.sqrt() - speed) / DT + drag;
    pedals_for_force_limit(force, engine, service, gas, pressure(current_lateral))
}

pub(crate) const EDGE_FORECAST_RESERVE_M: f32 = 0.35;

#[derive(Clone, Copy, Serialize)]
pub(crate) struct EdgeProjection {
    pub(crate) horizon_s: f32,
    pub(crate) wheel: usize,
    pub(crate) station: usize,
    pub(crate) position: [f32; 2],
    pub(crate) clearance_m: f32,
}

pub(crate) type EdgeForecast = [Option<EdgeProjection>; 2];

#[inline]
pub(crate) fn feedback(
    road: &[[f32; 5]],
    edges: &[[f32; 2]],
    wheels: &[[f32; 2]; 4],
    car: &Vehicle,
    state: &mut State,
    shift_model: Option<&ShiftModel>,
    direct_brake: bool,
) -> Command {
    feedback_with_edge_forecast(road, edges, wheels, car, state, shift_model, direct_brake, None)
}

#[inline]
pub(crate) fn feedback_with_edge_forecast(
    road: &[[f32; 5]], edges: &[[f32; 2]], wheels: &[[f32; 2]; 4], car: &Vehicle,
    state: &mut State, shift_model: Option<&ShiftModel>, direct_brake: bool,
    mut forecast: Option<&mut EdgeForecast>,
) -> Command {
    state.ticks += 1;
    let distance =
        |i: usize, p: [f32; 2]| (road[i][0] - p[0]).powi(2) + (road[i][1] - p[1]).powi(2);
    let last = road.len() - 1;
    while state.index < last && distance(state.index + 1, car.pos) <= distance(state.index, car.pos)
    {
        state.index += 1;
    }
    let speed = car.speed.max(0.);
    let raw = state.raw_controls & 1 != 0;
    let adaptive = state.raw_controls & ADAPTIVE_STEERING != 0
        && state.index >= mml_fleet_adaptive_steering_start(state.raw_controls) as usize;
    let index = if raw {
        state.index as f32
    } else {
        fractional_index(road, state.index, car.pos)
    };
    let left_wheel = wheels.iter().map(|w| w[1]).fold(0., f32::min);
    let right_wheel = wheels.iter().map(|w| w[1]).fold(0., f32::max);
    let wheelbase = wheels.iter().map(|w| w[0]).fold(0., f32::max)
        - wheels.iter().map(|w| w[0]).fold(0., f32::min);
    let local_right = right(car.forward);
    let slip = dot(car.velocity, local_right)
        .atan2(dot(car.velocity, car.forward).max(1.))
        .clamp(-0.22, 0.22);
    // The native quaternion rotates forward toward the left for positive world Y.
    // Commands and lateral projections are positive toward the right.
    let yaw = -car.yaw_rate;
    let wheel_bounds = [left_wheel, right_wheel];
    let active_guide = |i: usize| active_guide_point(road[i], edges[i], wheel_bounds, state);
    let (nominal, yaw_target) = if state.raw_controls & PREVIEW_TRACKING != 0 {
        let angle = reference_steering(active_guide, last, state, car, wheelbase, yaw);
        (angle, speed * angle.tan() / wheelbase.max(1.))
    } else {
        let preview = (0.32 * speed).max(4.);
        let ahead = index + if raw { preview.floor() } else { preview };
        let target = road_sample(road, ahead);
        let offset = path_offset(road_sample(edges, ahead), wheel_bounds, state);
        let travel_right = [
            local_right[0] - 0.4 * slip * car.forward[0],
            local_right[1] - 0.4 * slip * car.forward[1],
        ];
        let delta = [target[0] + offset * target[2] - car.pos[0], target[1] + offset * target[3] - car.pos[1]];
        let pursuit = (2. * wheelbase * dot(delta, travel_right) / dot(delta, delta).max(1.)).atan();
        let goal = speed * pursuit.tan() / wheelbase.max(1.);
        (pursuit + 0.075 * (goal - yaw).clamp(-0.65, 0.65), goal)
    };
    let finish = road[state.finish];
    let crossed = state.index + 1 >= state.finish
        && (car.pos[1] - finish[1]) * finish[2] - (car.pos[0] - finish[0]) * finish[3] > 0.5;
    let mut demand = [0.0_f32; 2];
    if !crossed {
        for t in [0.0, 0.16, 0.32, 0.48] {
            let predicted_yaw = yaw + (yaw_target - yaw) * (t / 0.96);
            let travel = 0.5 * t * t * predicted_yaw * speed;
            let centre = [
                car.pos[0] + t * car.velocity[0] + travel * local_right[0],
                car.pos[1] + t * car.velocity[1] + travel * local_right[1],
            ];
            let forward = [
                car.forward[0] + t * predicted_yaw * local_right[0],
                car.forward[1] + t * predicted_yaw * local_right[1],
            ];
            for (wheel, [fore, side]) in wheels.iter().copied().enumerate() {
                let p = [
                    centre[0] + forward[0] * fore + forward[1] * side,
                    centre[1] + forward[1] * fore - forward[0] * side,
                ];
                let first = state.index.saturating_sub(3);
                let end = (state.index + 4 + (speed * t * 0.58) as usize).min(last);
                let nearest = (first..=end)
                    .min_by(|&a, &b| distance(a, p).total_cmp(&distance(b, p)))
                    .unwrap_or(state.index);
                let r = road[nearest];
                let lateral = (p[0] - r[0]) * r[2] + (p[1] - r[1]) * r[3];
                let [left, right] = edges[nearest];
                let overhang = [left - lateral, lateral - right];
                for (i, past_edge) in overhang.into_iter().enumerate() {
                    let required = past_edge + EDGE_FORECAST_RESERVE_M;
                    if required > demand[i] && let Some(audit) = forecast.as_deref_mut() {
                        audit[i] = Some(EdgeProjection { horizon_s: t, wheel, station: nearest,
                            position: p, clearance_m: -past_edge });
                    }
                    demand[i] = demand[i].max(required);
                }
            }
        }
    }
    let risk = demand[0].max(demand[1]);
    let correction = (0.050 * (demand[0] - demand[1])).clamp(-0.062, 0.062);
    let lock = car.lock.max(0.12);
    let rate = if speed > 12. { 0.013 } else { 0.05 };
    let physical = shift_model.filter(|model| !raw && model.longitudinal.service_ramp > 0.);
    let steering_limit = if physical.is_some() {
        // The stopping calculation already accounts for lateral tyre demand.
        // The native actuator still needs steering authority to follow the same guide.
        lock
    } else {
        let legacy = steering_feedback_limit(wheelbase, speed);
        if adaptive { adaptive_steering_limit(legacy, slip, yaw, yaw_target, nominal + correction) } else { legacy }
    };
    let angle = |target: f32| {
        target
            .clamp(-steering_limit, steering_limit)
            .clamp(car.wheel_angle - rate, car.wheel_angle + rate)
            .clamp(-lock, lock)
            / lock
    };
    let (base_gas, base_brake) = if let Some(model) = physical {
        if crossed { (0., 0.) } else { physical_pedals(active_guide, last, index, car, model, direct_brake) }
    } else {
        let cap = if crossed { 0. } else {
            let preview = (0.11 * speed).max(1.);
            road_sample(road, index + if raw { preview.floor() } else { preview })[4] + state.speed_offset
        };
        let propulsion = if crossed { 0. } else { propulsion_speed(road, index, cap, state.speed_offset) };
        if raw {
            (((propulsion - speed) * 0.57).clamp(0., 1.), ((speed - cap - 0.25) * 0.55).clamp(0., 0.8))
        } else {
            continuous_pedals(propulsion, cap, speed)
        }
    };
    let (gas_limit, brake_floor) = edge_pedal_limits(risk);
    let (gas, brake) = (base_gas * gas_limit, base_brake.max(brake_floor));
    let edge_speed = (base_gas - gas).max(brake - base_brake);
    if !raw {
        state.pedal = gas - brake;
    }
    let steer = angle(nominal + correction);
    let mut result = Command {
        steer,
        gas,
        brake,
        clutch: 0.,
        gear: -2,
        edge_steer: steer - angle(nominal),
        edge_speed,
        route_index: index,
        edge_gas_limit: if physical.is_some() { gas_limit } else { 1. },
        edge_brake_floor: if physical.is_some() { brake_floor } else { 0. },
    };
    if speed < 0.1 && car.gear <= 0 && !crossed {
        result.gear = 1;
    }
    if let Some(model) = shift_model {
        if car.gear > 0 && car.gear == car.effective_gear && !crossed {
            result.gear = if physical.is_some() { AUTO_GEAR_AFTER_PEDALS } else {
                choose_gear(model, road, index, car, state.speed_offset, state.ticks - 1, None)
            };
        }
        return result;
    }
    if state.shift_ticks == 0 && car.gear == car.effective_gear && !crossed {
        let threshold = 69. + state.shift_offset;
        state.target_gear = match car.gear {
            1 if speed > 11. && car.rps > threshold => 2,
            2 if speed > 23. && car.rps > threshold => 3,
            3 if speed < 15. => 2,
            2 if speed < 6. => 1,
            _ => 0,
        };
        if state.target_gear != 0 {
            state.shift_ticks = 8;
        }
    }
    if state.shift_ticks > 0 {
        result.clutch = (0.2 * state.shift_ticks as f32).min(1.);
        if state.shift_ticks >= 5 {
            result.gas *= 0.15;
            if state.shift_ticks <= 7 {
                result.gear = state.target_gear;
            }
        }
        state.shift_ticks -= 1;
    }
    result
}

/// # Safety
/// Array pointers and single objects must be valid for their stated sizes and not alias the outputs.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_feedback(
    road: *const [f32; 5],
    edges: *const [f32; 2],
    len: usize,
    wheels: *const [[f32; 2]; 4],
    car: *const Vehicle,
    state: *mut State,
    out: *mut Command,
    shift_model: *const ShiftModel,
    direct_brake: bool,
) {
    unsafe {
        *out = feedback(
            slice::from_raw_parts(road, len),
            slice::from_raw_parts(edges, len),
            &*wheels,
            &*car,
            &mut *state,
            shift_model.as_ref(),
            direct_brake,
        );
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn preview_tracks_the_curve_and_damps_motion_relative_to_it() {
        assert_eq!(preview_curvature([0.; 5], [0.; 3]), 0.);
        let turn = 0.045;
        assert!((preview_curvature([turn; 5], [0., 0., turn]) - turn).abs() < 1e-6);
        assert!(preview_curvature([turn; 5], [0., 0., 0.]) > turn);
        assert!(preview_curvature([0.; 5], [0.15, 0.06, 0.03]) < 0.);
        assert!(preview_curvature([0.; 5], [0., 0., -0.03]) > 0.);
        let future = [0.02, 0.05, 0.03, -0.03, -0.05];
        assert!((preview_curvature(future, [0.04, 0.07, 0.05])
            - solve_preview(future, [0.04, 0.07, 0.05])).abs() < 1e-6);
    }

    #[test]
    fn preview_distance_and_terminal_tangent_are_independent_of_station_spacing() {
        let sample = |line: &[f32], start, distance| {
            let mut phase = start as f32;
            let mut position = [0., line[start]];
            travel_path(|i| [0., line[i]], &mut phase, &mut position, distance, true, line.len() - 1);
            position
        };
        assert_eq!(sample(&[0., 1., 2., 3., 4., 5., 6.], 1, 3.5), [0., 4.5]);
        assert_eq!(sample(&[0., 1., 2.4, 6.], 1, 3.5), [0., 4.5]);
        assert_eq!(sample(&[0., 1., 2.4, 6.], 1, 8.), [0., 9.]);
    }

    #[test]
    fn edge_feedback_preserves_gas_when_braking_begins() {
        let below = edge_pedals(1., 0., 0.0999);
        let above = edge_pedals(1., 0., 0.1001);
        assert!((below.0 - above.0).abs() < 0.001);
        assert_eq!(below.1, 0.);
        assert!(above.0 > 0.9 && above.1 > 0.);
        assert_eq!(edge_pedals(1., 0., 1.5), (0., 0.64));
        assert_eq!(edge_pedals(0.7, 0.3, 0.), (0.7, 0.3));
    }

    #[test]
    fn adaptive_steering_gives_a_stable_turn_more_authority_and_backs_off_as_slip_grows() {
        let base = 0.08;
        let stable = adaptive_steering_limit(base, 0.03, 0.4, 0.5, 0.12);
        let slipping = adaptive_steering_limit(base, 0.12, 0.4, 0.5, 0.12);
        assert!(stable > slipping && slipping > base && stable <= 1.35 * base);
        assert_eq!(adaptive_steering_limit(base, 0.19, 0.4, 0.5, 0.12), base);
        assert_eq!(adaptive_steering_limit(base, 0.02, 0., 0.3, 0.04), base);
        assert_eq!(adaptive_steering_limit(base, -0.03, -0.4, -0.5, -0.12), stable);
        let flags = mml_fleet_adaptive_steering_flags(154);
        assert_eq!(flags & 3, ADAPTIVE_STEERING);
        assert_eq!(mml_fleet_adaptive_steering_start(flags), 154);
    }

    #[test]
    fn stability_preserves_low_slip_and_steers_toward_the_velocity() {
        let policy = Stability { onset_deg: 8., full_deg: 16., steering: 1., throttle_cut: 0.5 };
        for sign in [-1., 1.] {
            let mut steer = -0.3 * sign;
            let mut gas = 1.;
            policy.apply([0., 1.], [sign, 20.], 0.5, &mut steer, &mut gas);
            assert_eq!((steer, gas), (-0.3 * sign, 1.));
            policy.apply([0., 1.], [8. * sign, 20.], 0.5, &mut steer, &mut gas);
            assert!(steer * sign > 0.);
            assert_eq!(gas, 0.5);
        }
    }

    #[test]
    fn analog_input_recovers_the_requested_wheel_target() {
        for k in [0., 0.4, 1.] {
            for target in [-1., -0.25, 0., 0.04, 0.5, 1.] {
                let input = analog_steer(target, k);
                let achieved = input * (k + (1. - k) * input.abs());
                assert!((achieved - target).abs() < 1e-6);
            }
        }
    }

    #[test]
    fn speed_envelope_separates_braking_from_corner_speed() {
        let road: Vec<_> = (0..=32)
            .map(|i| {
                let s = f64::from(i) * 2.;
                let theta = (s - 32.).max(0.) / 24.;
                [
                    24. * (1. - theta.cos()),
                    s.min(32.) + 24. * theta.sin(),
                    0.,
                    0.,
                    0.,
                ]
            })
            .collect();
        let limits = SpeedLimits::default();
        let mut reference = road.clone();
        let mut late_braking = road.clone();
        let mut faster_corner = road;
        speed_envelope(&mut reference, limits, None, None);
        speed_envelope(
            &mut late_braking,
            SpeedLimits {
                braking: 7.5,
                ..limits
            },
            None,
            None,
        );
        speed_envelope(
            &mut faster_corner,
            SpeedLimits {
                lateral: 7.25,
                ..limits
            },
            None,
            None,
        );
        assert!(late_braking[8][4] > reference[8][4]);
        assert_eq!(late_braking[26][4], reference[26][4]);
        assert!(faster_corner[26][4] > reference[26][4]);
    }

    #[test]
    fn preview_does_not_jump_when_the_nearest_station_changes() {
        let road = [[0., 0., 1., 0., 30.], [0., 2., 1., 0., 20.]];
        let position = [0., 1.];
        let from_first = fractional_index(&road, 0, position);
        let from_second = fractional_index(&road, 1, position);
        assert_eq!(from_first, from_second);
        assert_eq!(road_sample(&road, from_second), [0., 1., 1., 0., 25.]);
    }

    #[test]
    fn native_gear_limit_and_shift_cost_control_downshifts() {
        let mut model = ShiftModel {
            power: Power {
                minimum_throttle: 0.,
                drag: 0.,
                health: 1.,
                clutch_torque: 500.,
                inertia: 0.2,
                redline: 80.,
                launch_start: 5.,
                launch_end: 10.,
                crank_end: 10.,
                clutch_target: 1.,
                first_ratio: 8.,
                first_divisor: 4.,
                clutch_release: 8.,
                clutch_recovery: 8.,
            },
            curve: [
                [10., 200.],
                [25., 200.],
                [45., 200.],
                [65., 200.],
                [80., 200.],
            ],
            ratios: [[0.; 2]; 8],
            mass_radius: 360.,
            rolling: 0.2,
            aero: 0.001,
            gear_count: 2,
            gear_unlock_ticks: [0; 8],
            longitudinal: LongitudinalModel::default(),
        };
        model.ratios[1] = [8., 4.];
        model.ratios[2] = [4., 4.];
        let road = [[0., 0., 1., 0., 100.]; 4];
        let mut car = Vehicle {
            pos: [0.; 2],
            forward: [0., 1.],
            velocity: [0., 15.],
            speed: 15.,
            yaw_rate: 0.,
            wheel_angle: 0.,
            lock: 0.5,
            rps: 15.,
            clutch: 1.,
            gear: 2,
            effective_gear: 2,
        };
        assert!(legal_gear(&model, 40., 2, 1));
        assert!(!legal_gear(&model, 40.01, 2, 1));
        assert_eq!(scheduled_gear(&model, 1, 2, 2, 40., 1.), 1);
        assert_eq!(scheduled_gear(&model, 1, 2, 2, 40.01, 1.), -2);
        assert_eq!(scheduled_gear(&model, 1, 2, 1, 10., 1.), -2);
        let (mut gas, mut brake, mut pedal) = (1., 0.6, 0.);
        car.clutch = 0.;
        car.speed = 41.;
        assert_eq!(clutch_downshift(&model, 1, true, &car, 0, &mut gas, &mut brake, &mut pedal), -2);
        assert_eq!((gas, brake, pedal), (0., 0.6, 1.));
        car.speed = 40.;
        assert_eq!(clutch_downshift(&model, 1, true, &car, 0, &mut gas, &mut brake, &mut pedal), 1);
        car.gear = 1;
        assert_eq!(clutch_downshift(&model, 1, true, &car, 0, &mut gas, &mut brake, &mut pedal), -2);
        car.effective_gear = 1;
        assert_eq!(clutch_downshift(&model, 1, true, &car, 0, &mut gas, &mut brake, &mut pedal), -2);
        assert_eq!((gas, brake, pedal), (1., 0., 0.));
        car = Vehicle { speed: 15., clutch: 1., gear: 2, effective_gear: 2, ..car };
        assert_eq!(physical_gear(&model, 15., 15., 1., 2, 2, 0, 0., 0.6, false), -2);
        model.longitudinal.service_ramp = 1.;
        assert_eq!(scheduled_gear(&model, 1, 2, 2, 40., 0.75), -2);
        assert_eq!(scheduled_gear(&model, 1, 2, 2, 40., 1.), 1);
        assert_eq!(physical_gear(&model, 15., 15., 0.75, 2, 2, 0, 1., 0., false), -2);
        model.longitudinal.service_ramp = 0.;
        assert_eq!(choose_gear(&model, &road, 0., &car, 0., 0, None), 1);
        model.power.clutch_release = 0.1;
        assert_eq!(choose_gear(&model, &road, 0., &car, 0., 0, None), -2);
        car.rps = 41.;
        assert_eq!(choose_gear(&model, &road, 0., &car, 0., 0, None), -2);

        model.power.clutch_release = 8.;
        model.gear_count = 4;
        model.ratios[1] = [32., 4.];
        model.ratios[2] = [8., 4.];
        model.ratios[3] = [4.01, 4.];
        model.ratios[4] = [4., 4.];
        car.gear = 4;
        car.effective_gear = 4;
        car.rps = 15.;
        assert_eq!(choose_gear(&model, &road, 0., &car, 0., 0, None), 2);
        model.gear_unlock_ticks[2] = 5000;
        assert_ne!(choose_gear(&model, &road, 0., &car, 0., 4999, None), 2);
        assert_eq!(choose_gear(&model, &road, 0., &car, 0., 5000, None), 2);
    }

    #[test]
    fn asphalt_slice_joins_small_gaps_between_matching_surfaces() {
        let road = [0., 0., 1., 0., 0.];
        let band = |lo, hi, y| [
            [[lo, y, -1.], [hi, y, -1.], [hi, y, 1.]],
            [[lo, y, -1.], [hi, y, 1.], [lo, y, 1.]],
        ];
        let centre = band(-1., 2., 0.);
        let left = band(-4., -1.27, 0.04);
        let right = band(2.2, 4., -0.03);
        let asphalt = [left, centre, right].concat();
        assert_eq!(asphalt_slice(&asphalt, road, 0.), Some([-4., 4.]));
        let separate = [band(-4., -1.31, 0.), centre, band(2.2, 4., 0.2)].concat();
        assert_eq!(asphalt_slice(&separate, road, 0.), Some([-1., 2.]));
    }

    #[test]
    fn asphalt_bounds_keep_a_pinch_between_waypoints() {
        let road = vec![[0., 0., 1., 0., 0.], [0., 2., 1., 0., 0.]];
        let asphalt = [(-1., 0.6, -4.), (0.6, 1.4, -1.), (1.4, 3., -4.)]
            .into_iter()
            .flat_map(|(a, b, left)| {
                [
                    [[left, 0., a], [4., 0., a], [4., 0., b]],
                    [[left, 0., a], [4., 0., b], [left, 0., b]],
                ]
            })
            .collect();
        let request = ProfileInput {
            limits: SpeedLimits::default(),
            speed_zone: None,
            drive: None,
            candidate_rank: 0,
            evaluations: Cell::new(0),
            road,
            asphalt,
            stations: vec![0., 2.],
            wheels: [[0.; 2]; 4],
            expanded_search: false,
        };
        assert_eq!(asphalt_bounds(&request).unwrap(), [[-1., 4.]; 2]);
    }

    #[test]
    fn straight_uses_engine_limit_and_drift_gets_a_control_response() {
        let road: Vec<_> = (0..80).map(|i| [0., i as f64 * 2., 1., 0., 30.]).collect();
        let stations = road.iter().map(|p| p[1]).collect();
        let wheels = [[1.4, -0.8], [1.4, 0.8], [-1.4, -0.8], [-1.4, 0.8]];
        let plan = profile(ProfileInput {
            limits: SpeedLimits::default(),
            speed_zone: None,
            drive: None,
            candidate_rank: 0,
            evaluations: Cell::new(0),
            road,
            asphalt: vec![
                [[-4., 0., -1.], [4., 0., -1.], [4., 0., 159.]],
                [[-4., 0., -1.], [4., 0., 159.], [-4., 0., 159.]],
            ],
            stations,
            wheels,
            expanded_search: false,
        })
        .unwrap();
        assert_eq!(plan.estimates_s.len(), 6);
        let road: Vec<_> = plan.road.iter().map(|r| r.map(|v| v as f32)).collect();
        let edges = vec![[-4., 4.]; road.len()];
        let mut state = State {
            index: 0,
            finish: 78,
            offset: 0.,
            speed_offset: 0.,
            shift_offset: 0.,
            shift_ticks: 0,
            target_gear: 0,
            ticks: 0,
            raw_controls: 1,
            pedal: 0.,
            line_bias: 0.,
        };
        let mut car = Vehicle {
            pos: [0., 28.],
            forward: [0., 1.],
            velocity: [0., 33.],
            speed: 33.,
            yaw_rate: 0.,
            wheel_angle: 0.,
            lock: 0.5,
            rps: 60.,
            clutch: 1.,
            gear: 3,
            effective_gear: 3,
        };
        let footprint = wheels.map(|row| row.map(|value| value as f32));
        let mut continuous = state;
        continuous.raw_controls = 0;
        continuous.pedal = -0.8;
        let standing = Vehicle { speed: 0., velocity: [0.; 2], gear: 1, effective_gear: 1, ..car };
        let launch = feedback(&road, &edges, &footprint, &standing, &mut continuous, None, false);
        assert_eq!((launch.gas, launch.brake, continuous.pedal), (1., 0., 1.));
        let straight = feedback(&road, &edges, &footprint, &car, &mut state, None, false);
        assert_eq!(
            (straight.gas, straight.brake, straight.edge_speed),
            (1., 0., 0.)
        );
        let axes = [[1., 0., 0.], [0., 1., 0.], [0., 0., 1.]];
        let native_yaw = [0., 0.3, 0.];
        let (_, _, rotated) = crate::pose::advance(
            [0.; 3], [0.; 3], axes, [0.; 3], native_yaw, 0.016, [0.; 3], true,
        );
        assert!(rotated[2][0] < 0.);
        car.yaw_rate = native_yaw[1];
        let damping = feedback(&road, &edges, &footprint, &car, &mut state, None, false);
        assert!(damping.steer > 0.);
        car.yaw_rate = 0.;
        car.pos[0] = 2.6;
        car.velocity[0] = 3.;
        let recovery = feedback(&road, &edges, &footprint, &car, &mut state, None, false);
        assert!(recovery.steer < 0. && recovery.gas < straight.gas && recovery.brake > 0.);
        assert_eq!(state.ticks, 3);
    }
}
