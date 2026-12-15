use super::*;
use crate::cuda_road::resident::{ColdGpu, GateExit, ScreenTiming};
use crate::fleet::TrackingScore;
use crate::fleet_speed::{ColdPace, Drive, LoadedGrip, surface_grades};
use crate::route_bound::{Gate, ordered_gate_stations as gate_stations};
use crate::search_telemetry::Phase;
use std::path::Path;

type SearchResult<T> = Result<T, Box<dyn std::error::Error>>;
const SURVIVORS: usize = 3;
const PHYSICAL_PARENTS: usize = 6;
const FINISH_PORTFOLIO: usize = 2 * PHYSICAL_PARENTS;
const KNOTS: usize = 6;
const CONTROL_PROFILES: usize = 8;
const CUDA_BLOCK: u32 = 8;
const SEED_DEMANDS: [[f64; 2]; 5] = [[0.38, 0.48], [0.52, 0.62], [0.66, 0.76], [0.82, 0.89], [0.96, 1.]];

#[derive(Clone)]
struct Policy {
    track: Track,
    actions: Vec<RouteEdit>,
}

#[derive(Clone, Copy)]
struct Window {
    from: usize,
    to: usize,
    gates: usize,
}

fn linked_windows(stations: &[usize], finish: usize) -> impl Iterator<Item = Window> + '_ {
    (0..stations.len()).step_by(3).filter_map(move |center| {
        let gates = (center + 6).min(stations.len());
        let from = if center == 0 { 0 } else { stations[center - 1].saturating_sub(10) };
        let to = stations[gates - 1].saturating_add(12).min(finish);
        (to >= from + 12).then_some(Window { from, to, gates })
    })
}

fn strongest_brake_episode(trace: &[RouteTrace], window: Window) -> Option<&[RouteTrace]> {
    let braking = |row: &RouteTrace| row.brake_command > 0.05;
    trace.chunk_by(|a, b| braking(a) == braking(b)).filter_map(|run| {
        if !braking(&run[0]) { return None; }
        let [begin, end] = [run[0].command_phase, run[run.len() - 1].command_phase];
        if !((window.from as f32) < begin && begin < end && end < window.to as f32) { return None; }
        Some((run, run.iter().map(|row| row.brake_command).sum::<f32>()))
    }).max_by(|a, b| a.1.total_cmp(&b.1)).map(|(episode, _)| episode)
}

fn speed_brake_edit(run: &[RouteTrace], fraction: f32) -> Option<RouteEdit> {
    let first = run.first()?;
    let last = run.last()?;
    let minimum = run.iter().map(|row| row.speed).fold(first.speed, f32::min);
    let release_m_s = first.speed + fraction * (minimum - first.speed);
    let full_m_s = (first.speed + release_m_s) * 0.5;
    let pressure = run.iter().map(|row| row.brake_command).fold(0., f32::max);
    let brake_release = crate::fleet::BrakeRelease::new(release_m_s, full_m_s, pressure);
    brake_release.valid().then(|| RouteEdit(first.command_phase, last.command_phase, -1., 0.,
        false, 0., 0., 0., None, Some(EditFeedback { brake_release: Some(brake_release), ..Default::default() })))
}

fn smooth_lane_targets(metres: &[f64], targets: &[f64], radius: f64) -> Vec<f64> {
    let neighbours = |s: f64| {
        metres.partition_point(|&t| t < s - radius)..metres.partition_point(|&t| t <= s + radius)
    };
    let mut nearby = Vec::new();
    let median: Vec<_> = metres.iter().map(|&s| {
        nearby.clear();
        nearby.extend_from_slice(&targets[neighbours(s)]);
        let middle = nearby.len() / 2;
        *nearby.select_nth_unstable_by(middle, f64::total_cmp).1
    }).collect();
    metres.iter().map(|&s| {
        let (sum, total) = neighbours(s).fold((0., 0.), |(sum, total), i| {
            let weight = smooth((1. - (metres[i] - s).abs() / radius).max(0.));
            (sum + weight * median[i], total + weight)
        });
        sum / total
    }).collect()
}

#[test]
fn lateral_targets_ignore_a_branch_pulse_and_keep_sustained_room() {
    let metres: Vec<_> = (0..60).map(|i| f64::from(i) * 2.).collect();
    let mut targets = vec![0.51; metres.len()];
    targets[20] = 2.89;
    targets[35..50].fill(1.02);
    let fitted = smooth_lane_targets(&metres, &targets, 2. * 3.2);
    assert!(fitted[17..=23].iter().all(|value| (value - 0.51).abs() < 1e-12));
    assert!((fitted[42] - 1.02).abs() < 1e-12);
    assert!(fitted[35] > 0.51 && fitted[35] < 1.02);
}

struct Problem<'a> {
    ribbon: &'a FlyingRibbon,
    bounds: Vec<[f64; 2]>,
    metres: Vec<f64>,
    straights: Vec<[usize; 2]>,
    drive: Drive,
    grip: LoadedGrip,
    gear_count: usize,
    control_mode: ControlMode,
    physical_pedals: bool,
    survey_reference: bool,
}

#[derive(Clone, Copy)]
struct Knot {
    offset: f64,
    steer: f32,
    pedal: f32,
    brake: f32,
    onset: f64,
    release: f64,
}

struct Perturbation {
    knots: [Knot; KNOTS],
    demand: [f64; 2],
    sequence: usize,
    scale: f64,
    tick_origin: usize,
    linked_span: bool,
    probe: Option<RouteEdit>,
}

#[derive(Clone, Copy, PartialEq, Serialize)]
#[serde(rename_all = "snake_case")]
enum ControlMode {
    Legacy,
    Independent,
}

impl ControlMode {
    fn selected() -> SearchResult<Self> {
        match std::env::var("MML_JOINT_CONTROL_MODE") {
            Ok(value) if value == "legacy" => Ok(Self::Legacy),
            Ok(value) if value == "independent" => Ok(Self::Independent),
            Err(std::env::VarError::NotPresent) => Ok(Self::Independent),
            _ => Err("MML_JOINT_CONTROL_MODE must be legacy or independent".into()),
        }
    }

    fn profile(self, sequence: usize) -> ControlProfile {
        use ControlProfile::*;
        if self == Self::Legacy { return Coupled; }
        [Conventional, Feedback, Pedals, Steering, Clutch, ParkingBrake, Shift, Joint]
            [sequence / (KNOTS - 2) % CONTROL_PROFILES]
    }
}

#[derive(Clone, Copy, PartialEq)]
enum ControlProfile {
    Coupled,
    Conventional,
    Feedback,
    Pedals,
    Steering,
    Clutch,
    ParkingBrake,
    Shift,
    Joint,
}

#[derive(Default, Serialize)]
struct ControlCoverage {
    feedback: usize,
    simultaneous_pedals: usize,
    steering_on_straight: usize,
    clutch: usize,
    handbrake: usize,
    spatial_gear: usize,
    timed_gear: usize,
}

#[path = "joint_tensor_bench.rs"]
mod tensor_bench;
#[path = "joint_confirmation.rs"]
mod joint_confirmation;
#[path = "joint_observer.rs"]
mod joint_observer;
#[path = "joint_chords.rs"]
mod joint_chords;
#[path = "joint_shape.rs"]
mod joint_shape;
#[path = "joint_validation.rs"]
mod joint_validation;
#[path = "joint_pairs.rs"]
mod joint_pairs;
#[path = "joint_moving.rs"]
mod joint_moving;
#[path = "joint_throttle.rs"]
mod joint_throttle;

#[derive(Clone, Copy)]
struct Score {
    time: f64,
    entry: f64,
    exit_xz: [f32; 2],
    tracking: Option<TrackingScore>,
}

type Incumbent = (Policy, Vec<f64>, Score);

struct ParityWitness {
    policy: Policy,
    release_index: usize,
    cuda_s: f64,
    rust_s: f64,
}

struct FinishScore {
    id: usize,
    times: Vec<f64>,
    tracking: Option<TrackingScore>,
    balance: f64,
}

struct FinishParent {
    policy: Policy,
    times: Vec<f64>,
    exits: Vec<GateExit>,
    tracking: Option<TrackingScore>,
}

#[derive(Serialize)]
struct MatchedControlReport {
    initial_times_s: Vec<f64>,
    best_times_s: Vec<f64>,
    submitted: usize,
    clean: usize,
    improvements: usize,
}

struct ControlFamily {
    parent: Policy,
    report: MatchedControlReport,
}

struct SingleTrial {
    id: usize,
    window: Window,
    parent: usize,
    profile: usize,
}

struct CoupledParent {
    policy: Policy,
    times: Vec<f64>,
    profile: usize,
    improved: bool,
}

#[derive(Default, Serialize)]
struct Work {
    generated: usize,
    rank_tracking: bool,
    physical_frontier: bool,
    coupled_priority: bool,
    survey_reference: bool,
    tracking_seeds: usize,
    chord_seeds: usize,
    continuous_geometry: bool,
    chord_fidelity: bool,
    linked_full_throttle: bool,
    full_throttle_proposals: usize,
    full_throttle_cuda_eligible: usize,
    full_throttle_faster_on_every_release: usize,
    speed_brake_release: bool,
    speed_brake_proposals: usize,
    speed_brake_cuda_eligible: usize,
    speed_brake_faster_on_every_release: usize,
    shape_frontier: bool,
    protected_slot: bool,
    selective_shape_slot: bool,
    shape_nominations: usize,
    shape_confirmed: usize,
    shape_parent_slots: usize,
    selective_windows: usize,
    selective_windows_other_reference: usize,
    selective_cuda_eligible: usize,
    selective_joins: Vec<usize>,
    #[serde(skip)]
    shape_archive: joint_shape::Archive,
    #[serde(skip)]
    finish_archive: FinishArchive,
    linked_proposals: usize,
    linked_cuda_eligible: usize,
    linked_from_improvement: usize,
    linked_improved_parent: usize,
    peak_parents: usize,
    controls: ControlCoverage,
    gpu_rollouts: usize,
    gpu_batches: usize,
    cuda_block: u32,
    cpu_rollouts: usize,
    cpu_s: f64,
    generation_s: f64,
    full_cuda_eligible: usize,
    full_cpu_tested: usize,
    max_finish_time_error_s: f64,
    #[serde(skip)]
    capture_parity: bool,
    #[serde(skip)]
    parity: Option<ParityWitness>,
    confirmation_workers: usize,
    confirmation_unfinished: usize,
    confirmation_switches: usize,
    first_confirmed_s: Option<f64>,
    first_complete_field_s: Option<f64>,
    first_matched_proposal_s: Option<f64>,
    complete_fields: usize,
    feasibility_seeds: usize,
    matched_controls: bool,
    matched_control_fields: usize,
    matched_control_windows: usize,
    matched_shared_windows: usize,
    control_families: Vec<MatchedControlReport>,
    timing: ScreenTiming,
}

impl Work {
    fn note_finish_error(&mut self, policy: &Policy, release_index: usize, cuda_s: f64, rust_s: f64) {
        let discrepancy = (cuda_s - rust_s).abs();
        if discrepancy > self.max_finish_time_error_s {
            self.max_finish_time_error_s = discrepancy;
            if self.capture_parity {
                self.parity = Some(ParityWitness { policy: policy.clone(), release_index, cuda_s, rust_s });
            }
        }
    }
}

#[derive(Serialize)]
struct WindowReport {
    gates: usize,
    spans: Vec<[usize; 2]>,
    valid: usize,
    best_s: Option<f64>,
}

struct DispatchBudget {
    deadline: Instant,
    full_route_s: f64,
}

impl DispatchBudget {
    fn admits(&self, fraction: f64) -> bool {
        // A launched CUDA rollout cannot be interrupted. Reserve time for confirmation and export.
        let expected_s = self.full_route_s * fraction.max(0.5);
        self.deadline.saturating_duration_since(Instant::now()).as_secs_f64() > 1.5 + 1.2 * expected_s
    }

    fn record(&mut self, fraction: f64, elapsed: Duration) {
        self.full_route_s = self.full_route_s.max(elapsed.as_secs_f64() / fraction.max(0.5));
    }
}

#[derive(Serialize)]
pub struct JointSearchReport {
    pub road: Vec<[f32; 5]>,
    pub edges: Vec<[f32; 2]>,
    pub plan: Vec<RouteEdit>,
    pub times_s: Vec<f64>,
    pub gpu_time_s: f64,
    #[serde(skip_serializing_if = "Option::is_none")]
    worst_rust_tracking: Option<TrackingScore>,
    seed_gpu_time_s: Option<f64>,
    pub search_s: f64,
    pub preview_tracking: bool,
    pub longitudinal: crate::fleet::LongitudinalModel,
    launch: Option<Launch>,
    gear_unlock_ticks: [u32; 8],
    profiles_tested: usize,
    control_intervals: usize,
    control_mode: ControlMode,
    straight_spans: Vec<[usize; 2]>,
    road_materials: Vec<u8>,
    entry_kmh: Option<f64>,
    work: Work,
    windows: Vec<WindowReport>,
}

fn smooth(t: f64) -> f64 {
    t * t * (3. - 2. * t)
}

fn noise(sequence: usize, channel: usize) -> f64 {
    let mut x = ((sequence as u64 + 1) << 32) | channel as u64;
    x ^= x >> 30;
    x = x.wrapping_mul(0xbf58_476d_1ce4_e5b9);
    x ^= x >> 27;
    x = x.wrapping_mul(0x94d0_49bb_1331_11eb);
    x ^= x >> 31;
    ((x >> 40) as f64) / (1 << 23) as f64 - 1.
}

fn survey_reference_enabled() -> SearchResult<bool> {
    match std::env::var("MML_JOINT_SURVEY_REFERENCE").as_deref() {
        Ok("1") => Ok(true),
        Ok("0") | Err(std::env::VarError::NotPresent) => Ok(false),
        _ => Err("MML_JOINT_SURVEY_REFERENCE must be 0 or 1".into()),
    }
}

fn use_survey_reference(ribbon: &mut FlyingRibbon, reference: &[[f64; 5]]) -> SearchResult<()> {
    let n = ribbon.road.len();
    if reference.len() != n || ribbon.edges.len() != n
        || !ribbon.surface.is_empty() && ribbon.surface.len() != n
    {
        return Err("joint reference must align with the physical cross-sections".into());
    }
    for (i, (row, base)) in ribbon.road.iter_mut().zip(reference).enumerate() {
        let [x, z, nx, nz, _] = *row;
        let [rx, rz, rnx, rnz, _] = *base;
        let length2 = nx * nx + nz * nz;
        let shift = ((x - rx) * nx + (z - rz) * nz) / length2;
        if [nx, nz] != [rnx, rnz] || !shift.is_finite()
            || (x - rx - shift * nx).hypot(z - rz - shift * nz) > 1e-6
        {
            return Err(format!("joint reference differs from physical cross-section {i}").into());
        }
        row[0] = rx;
        row[1] = rz;
        ribbon.edges[i] = ribbon.edges[i].map(|edge| edge + shift);
        if let Some([height, grade]) = ribbon.surface.get_mut(i) {
            *height -= shift * *grade;
        }
    }
    Ok(())
}

fn straight_spans(road: &[[f64; 5]], metres: &[f64], midpoint_edges: Option<&[[f64; 2]]>) -> Vec<[usize; 2]> {
    let points: Vec<_> = road.iter().enumerate().map(|(i, &[x, z, nx, nz, _])| {
        let Some(edges) = midpoint_edges else { return [x, z]; };
        let [lo, hi] = edges[i];
        let centre = (lo + hi) * 0.5;
        [x + nx * centre, z + nz * centre]
    }).collect();
    let smooth: Vec<[f64; 2]> = metres.iter().map(|&s| {
        let lo = metres.partition_point(|&at| at < s - 8.);
        let hi = metres.partition_point(|&at| at <= s + 8.);
        std::array::from_fn(|axis| points[lo..hi].iter().map(|p| p[axis]).sum::<f64>() / (hi - lo) as f64)
    }).collect();
    let last = road.len() - 1;
    let aligned: Vec<_> = metres.iter().enumerate().map(|(i, &s)| {
        let lo = metres.partition_point(|&at| at < s - 16.);
        let hi = metres.partition_point(|&at| at < s + 16.).min(last);
        let [ax, az] = std::array::from_fn(|axis| smooth[i][axis] - smooth[lo][axis]);
        let [bx, bz] = std::array::from_fn(|axis| smooth[hi][axis] - smooth[i][axis]);
        s - metres[lo] >= 8. && metres[hi] - s >= 8.
            && (ax * bz - az * bx).atan2(ax * bx + az * bz).abs() <= 3_f64.to_radians()
    }).collect();
    let mut spans = Vec::new();
    let mut from = 0;
    for run in aligned.chunk_by(|a, b| a == b) {
        let to = from + run.len() - 1;
        if run[0] && metres[to] - metres[from] >= 45. { spans.push([from, to]); }
        from = to + 1;
    }
    spans
}

fn chord_offsets(road: &[[f64; 5]], bounds: &[[f64; 2]], a: [f64; 2], b: [f64; 2]) -> Option<Vec<f64>> {
    let [dx, dz] = [b[0] - a[0], b[1] - a[1]];
    road.iter().zip(bounds).map(|(&[x, z, nx, nz, _], &[lo, hi])| {
        let denominator = nx * dz - nz * dx;
        if denominator.abs() < 1e-6 { return None; }
        let offset = ((a[0] - x) * dz - (a[1] - z) * dx) / denominator;
        (lo - 1e-4..=hi + 1e-4).contains(&offset).then_some(offset)
    }).collect()
}

fn centre_chord(road: &[[f64; 5]], bounds: &[[f64; 2]]) -> Option<Vec<f64>> {
    let point = |i: usize| {
        let [x, z, nx, nz, _] = road[i];
        let [lo, hi] = bounds[i];
        [x + nx * (lo + hi) * 0.5, z + nz * (lo + hi) * 0.5]
    };
    chord_offsets(road, bounds, point(0), point(road.len() - 1))
}

impl Problem<'_> {
    fn new<'a>(scene: &Scene, ribbon: &'a FlyingRibbon, route: &WholeRoute, survey_reference: bool)
        -> SearchResult<Problem<'a>>
    {
        if ribbon.road.len() < 12 || ribbon.road.len() != ribbon.edges.len() || route.gates.len() < 2
            || !route.shift_model.compatible(scene.ratios.len()) || route.gates.iter().any(|gate| !gate.valid())
            || ribbon.road.iter().flatten().any(|value| !value.is_finite())
        {
            return Err("joint search needs a calibrated vehicle, surveyed ribbon and ordered gates".into());
        }
        let footprint = [
            ribbon.wheels.iter().map(|w| w[1]).fold(0., f64::min),
            ribbon.wheels.iter().map(|w| w[1]).fold(0., f64::max),
        ];
        let bounds: Vec<_> = ribbon.edges.iter().map(|[left, right]| {
            [left - footprint[0], right - footprint[1]]
        }).collect();
        if bounds.iter().any(|[lo, hi]| !lo.is_finite() || !hi.is_finite() || lo > hi) {
            return Err("vehicle footprint exceeds the surveyed road".into());
        }
        let mut metres = vec![0.];
        for pair in ribbon.road.windows(2) {
            let ds = (pair[1][0] - pair[0][0]).hypot(pair[1][1] - pair[0][1]);
            metres.push(metres.last().unwrap() + ds.max(0.01));
        }
        let midpoint_edges = (!survey_reference).then_some(ribbon.edges.as_slice());
        let mut pending = straight_spans(&ribbon.road, &metres, midpoint_edges);
        let mut straights = Vec::new();
        while let Some([a, b]) = pending.pop() {
            if metres[b] - metres[a] < 45. { continue; }
            if centre_chord(&ribbon.road[a..=b], &bounds[a..=b]).is_some() {
                straights.push([a, b]);
            } else {
                let middle = metres.partition_point(|&s| s < (metres[a] + metres[b]) * 0.5);
                pending.extend([[a, middle - 1], [middle, b]]);
            }
        }
        straights.sort_unstable();
        Ok(Problem { ribbon, bounds, metres, straights, drive: route.shift_model.seed_drive(),
            grip: scene.loaded_pace_grip(), gear_count: route.shift_model.gear_count,
            control_mode: ControlMode::selected()?, physical_pedals: route.shift_model.longitudinal.service_ramp > 0.,
            survey_reference })
    }

    fn set_offset(&self, track: &mut Track, i: usize, offset: f64) {
        let [lo, hi] = self.bounds[i];
        let offset = offset.clamp(lo, hi);
        let [x, z, nx, nz, _] = self.ribbon.road[i];
        track.road[i][0] = (x + offset * nx) as f32;
        track.road[i][1] = (z + offset * nz) as f32;
        track.edges[i] = self.ribbon.edges[i].map(|edge| (edge - offset) as f32);
    }

    fn straighten(&self, track: &mut Track, [from, to]: [usize; 2]) -> bool {
        let point = |i: usize| [f64::from(track.road[i][0]), f64::from(track.road[i][1])];
        let [a, b] = [point(from), point(to)];
        let (road, bounds) = (&self.ribbon.road[from..=to], &self.bounds[from..=to]);
        let Some(offsets) = chord_offsets(road, bounds, a, b).or_else(|| centre_chord(road, bounds)) else {
            return false;
        };
        for (i, offset) in (from + 1..to).zip(offsets.into_iter().skip(1)) {
            let join = (self.metres[i] - self.metres[from]).min(self.metres[to] - self.metres[i]);
            let before = self.ribbon.edges[i][0] - f64::from(track.edges[i][0]);
            self.set_offset(track, i, before + smooth((join / 12.).min(1.)) * (offset - before));
        }
        true
    }

    fn caps(&self, track: &Track, from: usize, to: usize, demand: [f64; 2]) -> Vec<f64> {
        let points: Vec<_> = track.road[from..=to].iter()
            .map(|&[x, z, ..]| [f64::from(x), f64::from(z)]).collect();
        let grades = if self.ribbon.surface.len() == self.ribbon.road.len() {
            let offsets: Vec<_> = (from..=to).map(|i| self.ribbon.edges[i][0] - f64::from(track.edges[i][0])).collect();
            surface_grades(&self.ribbon.surface[from..=to], &offsets, &points, 2)
        } else { Vec::new() };
        ColdPace::new(&points).loaded_caps(&self.drive, &self.grip, demand, 0.18, &grades)
    }

    fn tracking_caps(&self, track: &Track, trace: &[RouteTrace], strength: f64) -> Vec<f64> {
        let [left, right] = [
            self.ribbon.wheels.iter().map(|wheel| wheel[1]).fold(0., f64::min),
            self.ribbon.wheels.iter().map(|wheel| wheel[1]).fold(0., f64::max),
        ];
        let wheelbase = self.ribbon.wheels.iter().map(|wheel| wheel[0]).fold(0., f64::max)
            - self.ribbon.wheels.iter().map(|wheel| wheel[0]).fold(0., f64::min);
        let radius = wheelbase.max(1.);
        let mut pressure: Vec<f64> = vec![0.; track.road.len()];
        for sample in trace {
            let index = (sample.phase.round() as usize).min(pressure.len() - 1);
            let [x, z, nx, nz, _] = track.road[index].map(f64::from);
            let [lo, hi] = track.edges[index].map(f64::from);
            let [px, pz] = sample.position.map(f64::from);
            let error = (px - x) * nx + (pz - z) * nz;
            let room = if error < 0. { left - lo } else { hi - right };
            // A lateral error matters more when it spends the available
            // footprint clearance. This proposes a speed profile, not a gate.
            let error = error.abs();
            let use_of_room = error / (room.max(0.) + error).max(f64::EPSILON);
            let centre = self.metres[index];
            let from = self.metres.partition_point(|&s| s < centre - radius);
            let to = self.metres.partition_point(|&s| s <= centre + radius);
            for (s, peak) in self.metres[from..to].iter().zip(&mut pressure[from..to]) {
                *peak = peak.max(use_of_room * smooth(1. - (centre - s).abs() / radius));
            }
        }
        let additional: Vec<_> = track.road.iter().zip(pressure).map(|(row, pressure)| {
            // Scale kinetic energy from the measured tracking error. The
            // calibrated backward pass carries the braking into the entry.
            f64::from(row[4]) / (1. + strength * pressure).sqrt()
        }).collect();
        let points: Vec<_> = track.road.iter().map(|&[x, z, ..]| [f64::from(x), f64::from(z)]).collect();
        let grades = if self.ribbon.surface.len() == points.len() {
            let offsets: Vec<_> = self.ribbon.edges.iter().zip(&track.edges)
                .map(|(base, edge)| base[0] - f64::from(edge[0])).collect();
            surface_grades(&self.ribbon.surface, &offsets, &points, 2)
        } else { Vec::new() };
        ColdPace::new(&points).tracking_caps(&self.drive, &self.grip, &grades, &additional, 0.18)
    }

    fn seeds(&self) -> Vec<Policy> {
        let n = self.ribbon.road.len();
        let mut seeds = Vec::new();
        for margin in [0.35, 0.85, 1.4] {
            let mut bounds: Vec<_> = self.bounds.iter().map(|&[lo, hi]| {
                let keep = (0.25 * (hi - lo)).min(margin);
                [lo + keep, hi - keep]
            }).collect();
            bounds[0] = [0.; 2];
            let offsets = crate::fleet::lap_line(&self.ribbon.road, &bounds, 0.001);
            let mut track = Track { road: self.ribbon.road.iter().map(|row| row.map(|v| v as f32)).collect(),
                edges: self.ribbon.edges.iter().map(|row| row.map(|v| v as f32)).collect(),
                wheels: self.ribbon.wheels.map(|row| row.map(|v| v as f32)), offset: 0.,
                speed_offset: 0., shift_offset: 0., finish_index: Some(n - 1) };
            for (i, offset) in offsets.into_iter().enumerate().skip(1) {
                self.set_offset(&mut track, i, offset);
            }
            for &span in &self.straights { self.straighten(&mut track, span); }
            let demands = if self.physical_pedals { &SEED_DEMANDS[4..] } else { &SEED_DEMANDS[..] };
            for &demand in demands {
                let caps = self.caps(&track, 0, n - 1, demand);
                for (row, cap) in track.road.iter_mut().zip(caps) { row[4] = cap as f32; }
                seeds.push(Policy { track: track.clone(), actions: Vec::new() });
            }
        }
        seeds
    }

    fn feasibility_seeds(&self) -> Vec<Policy> {
        // Independent initial lines on both sides of the surveyed ribbon.
        // These pace levels seed the search. Linked refinement can exceed them.
        let redline_speed = self.drive.redline_speed();
        let wheelbase = self.ribbon.wheels.iter().map(|wheel| wheel[0]).fold(0., f64::max)
            - self.ribbon.wheels.iter().map(|wheel| wheel[0]).fold(0., f64::min);
        let mut seeds = Vec::new();
        for lane in [-0.65_f64, -0.35, -0.17, 0., 0.17, 0.35, 0.65] {
            let mut track = Track {
                road: self.ribbon.road.iter().map(|row| row.map(|v| v as f32)).collect(),
                edges: self.ribbon.edges.iter().map(|row| row.map(|v| v as f32)).collect(),
                wheels: self.ribbon.wheels.map(|row| row.map(|v| v as f32)),
                offset: 0., speed_offset: 0., shift_offset: 0., finish_index: Some(self.ribbon.road.len() - 1),
            };
            let targets: Vec<_> = self.bounds.iter().zip(&self.metres).map(|(&[lo, hi], &metres)| {
                let centre = 0_f64.clamp(lo, hi);
                let side = if lane >= 0. { hi } else { lo };
                let blend = smooth((metres / (2. * redline_speed)).clamp(0., 1.));
                centre + (side - centre) * lane.abs() * blend
            }).collect();
            // Connected asphalt from an intersecting route can widen just
            // one slice. Fit the lateral target over physical distance and
            // keep the real footprint bounds for the projected guide.
            let offsets = smooth_lane_targets(&self.metres, &targets, 2. * wheelbase.max(1.));
            for (i, offset) in offsets.into_iter().enumerate().skip(1) {
                self.set_offset(&mut track, i, offset);
            }
            let paces: &[f64] = if self.physical_pedals { &[1.] } else { &[0.24, 0.31, 0.38, 0.45, 0.52, 0.59] };
            for &pace in paces {
                for row in &mut track.road { row[4] = (pace * redline_speed) as f32; }
                seeds.push(Policy { track: track.clone(), actions: Vec::new() });
            }
        }
        seeds
    }

    fn control_breaks(&self, parent: &Track, window: Window) -> [f64; KNOTS + 1] {
        let Window { from, to, .. } = window;
        let mut effort = vec![0.];
        let turn_distance = self.drive.redline_speed().clamp(10., 55.) * 0.9;
        for i in from + 1..=to {
            let [_, _, ax, az, _] = parent.road[i - 1];
            let [_, _, bx, bz, _] = parent.road[i];
            let turn = f64::from((ax * bz - az * bx).atan2(ax * bx + az * bz).abs());
            effort.push(effort.last().unwrap() + self.metres[i] - self.metres[i - 1] + turn_distance * turn);
        }
        std::array::from_fn(|k| {
            let target = effort[effort.len() - 1] * k as f64 / KNOTS as f64;
            let upper = effort.partition_point(|&s| s < target).clamp(1, effort.len() - 1);
            let fraction = (target - effort[upper - 1]) / (effort[upper] - effort[upper - 1]);
            let a = self.metres[from + upper - 1];
            let b = self.metres[from + upper];
            a + fraction * (b - a)
        })
    }

    fn propose(&self, parent: &Policy, trace: &[RouteTrace], window: Window, breaks: &[f64; KNOTS + 1],
               id: usize, scale: f64) -> Policy {
        self.propose_span(parent, trace, window, breaks, id, scale, false, None)
    }

    fn propose_span(&self, parent: &Policy, trace: &[RouteTrace], window: Window, breaks: &[f64; KNOTS + 1],
                    id: usize, scale: f64, linked_span: bool, probe: Option<RouteEdit>) -> Policy {
        self.apply_perturbation(parent, trace, window, breaks, Self::sample_perturbation(id, scale, linked_span, probe))
    }

    fn sample_perturbation(id: usize, scale: f64, linked_span: bool, probe: Option<RouteEdit>) -> Perturbation {
        let knots: [Knot; KNOTS] = std::array::from_fn(|i| Knot {
            offset: noise(id, 5 * i) * scale,
            steer: (noise(id, 5 * i + 1) * 0.16 * scale) as f32,
            pedal: (noise(id, 5 * i + 2) * 0.66 * scale) as f32,
            brake: noise(id, 40 + i * 8) as f32,
            onset: 0.17 + 0.15 * noise(id, 5 * i + 3),
            release: 0.78 + 0.17 * noise(id, 5 * i + 4),
        });
        let demand = [0.68 + 0.30 * noise(id, 31), 0.74 + 0.24 * noise(id, 32)];
        Perturbation { knots, demand, sequence: id, scale, tick_origin: 0, linked_span, probe }
    }

    fn apply_perturbation(&self, parent: &Policy, trace: &[RouteTrace], window: Window,
                          breaks: &[f64; KNOTS + 1], change: Perturbation) -> Policy {
        let Perturbation { knots, demand, sequence, .. } = change;
        let cluster = sequence % (KNOTS - 2);
        let profile = self.control_mode.profile(sequence);
        let Window { from, to, .. } = window;
        let mut next = parent.clone();
        let start = self.metres[from];
        let distance = self.metres[to] - start;
        let chord_proposal = !self.survey_reference || (sequence / ((KNOTS - 2) * CONTROL_PROFILES)).is_multiple_of(2);
        let parent_offset = |i: usize| self.ribbon.edges[i][0] - f64::from(parent.track.edges[i][0]);
        let offsets: [f64; KNOTS] = std::array::from_fn(|k| {
            let bias = knots[k].offset;
            if !self.survey_reference { return bias; }
            let right = self.metres.partition_point(|&s| s < breaks[k + 1]).clamp(from + 1, to);
            let left = right - 1;
            let t = (breaks[k + 1] - self.metres[left]) / (self.metres[right] - self.metres[left]);
            let side = usize::from(bias > 0.);
            let room = |i: usize| self.bounds[i][side] - parent_offset(i);
            bias.abs() * ((1. - t) * room(left) + t * room(right))
        });
        for i in from + 1..to {
            let unsupported_join = self.straights.iter().filter(|&&[a, b]| chord_proposal && (a < from || b > to)).map(|&[a, b]| {
                (self.metres[a] - self.metres[i]).max(self.metres[i] - self.metres[b]).max(0.)
            }).fold(f64::INFINITY, f64::min);
            let join_weight = smooth((unsupported_join / 12.).min(1.));
            if join_weight == 0. { continue; }
            let t = (self.metres[i] - start) / distance;
            let k = breaks.partition_point(|&s| s <= self.metres[i]).saturating_sub(1).min(KNOTS - 1);
            let blend = smooth(((self.metres[i] - breaks[k]) / (breaks[k + 1] - breaks[k])).clamp(0., 1.));
            let before = if k == 0 { 0. } else { offsets[k - 1] };
            let offset = before * (1. - blend) + offsets[k] * blend;
            let taper = smooth((6. * t.min(1. - t)).min(1.));
            let old = parent_offset(i);
            let delta = if self.survey_reference {
                offset * taper * join_weight
            } else {
                offset.abs() * taper * join_weight * (self.bounds[i][usize::from(offset > 0.)] - old)
            };
            self.set_offset(&mut next.track, i, old + delta);
        }
        for &[a, b] in self.straights.iter().filter(|&&[a, b]| chord_proposal && a >= from && b <= to) {
            if !self.straighten(&mut next.track, [a, b]) {
                next.track.road[a..=b].copy_from_slice(&parent.track.road[a..=b]);
                next.track.edges[a..=b].copy_from_slice(&parent.track.edges[a..=b]);
            }
        }
        let caps = self.caps(&next.track, from, to, demand);
        let restore = (0.18 * distance).min(42.);
        for (i, cap) in (from + 1..to).zip(caps.iter().skip(1)) {
            let fade = smooth(((self.metres[i] - start).min(self.metres[to] - self.metres[i]) / restore).min(1.));
            let old = f64::from(parent.track.road[i][4]);
            next.track.road[i][4] = (old + fade * (cap - old)) as f32;
        }
        next.actions = super::aggressive::release_controls(&parent.actions, from as f32, to as f32);
        if let Some(edit) = change.probe {
            // Recompute approach and exit with the new geometry and speed
            // envelope. The episode supplies its own actuator rule.
            next.actions = overlay_route(&next.actions, &[edit]);
            return next;
        }
        // Neighbouring commands belong to a single proposal. A change to
        // braking always travels with new approach and exit geometry.
        let mut edits = Vec::new();
        let command_knots = if change.linked_span { 0..KNOTS } else { cluster..cluster + 3 };
        for k in command_knots.filter(|_| profile != ControlProfile::Feedback) {
            let phase = |fraction: f64| {
                let s = breaks[k] + (breaks[k + 1] - breaks[k]) * fraction;
                let last = self.metres.partition_point(|&m| m < s).clamp(from + 1, to);
                let prev = self.metres[last - 1];
                last as f32 - ((self.metres[last] - s) / (self.metres[last] - prev)) as f32
            };
            let begin = phase(knots[k].onset);
            let end = phase(knots[k].release);
            let center = (begin + end) * 0.5;
            let Some((tick, sample)) = trace.iter().enumerate()
                .find(|(_, row)| (center..end).contains(&row.command_phase)) else { continue; };
            if profile == ControlProfile::Coupled {
                let straight = self.straights.iter().any(|&[a, b]| begin < b as f32 && end > a as f32);
                if straight && sample.gas_command >= 0.98 && sample.brake_command <= 0.02 { continue; }
                let pedal = (sample.gas_command - sample.brake_command + knots[k].pedal).clamp(-1., 1.);
                let steer = if straight { 0. } else { knots[k].steer };
                edits.push(RouteEdit(begin, end, pedal.max(0.), (-pedal).max(0.), false, steer,
                    sample.clutch_command.clamp(0., 1.), 0., None, None));
            } else {
                edits.push(Self::independent_edit(self.gear_count, profile, [begin, end], &change, k, tick, sample));
            }
        }
        next.actions = overlay_route(&next.actions, &edits);
        next
    }

    fn independent_edit(gear_count: usize, profile: ControlProfile, [begin, mut end]: [f32; 2],
                        change: &Perturbation, knot: usize, tick: usize, sample: &RouteTrace) -> RouteEdit {
        use ControlProfile::*;
        let Perturbation { knots, sequence, scale, tick_origin, .. } = *change;
        let base_steer = knots[knot].steer;
        let strength = (2. * scale) as f32;
        let draw = |axis| noise(sequence, 40 + knot * 8 + axis) as f32;
        let vary = |base: f32, delta: f32| (base + strength * delta).clamp(0., 1.);
        let [mut gas, mut brake, mut clutch] = [sample.gas_command, sample.brake_command, sample.clutch_command];
        if matches!(profile, Pedals | Joint) {
            gas = vary(gas, knots[knot].pedal / (0.66 * scale) as f32);
            brake = vary(brake, knots[knot].brake);
        } else if profile == Conventional {
            // Small independent edits retain a local comparison candidate.
            gas = (gas + knots[knot].pedal).clamp(0., 1.);
            brake = (brake + knots[knot].brake * 0.30 * scale as f32).clamp(0., 1.);
        }
        let steer = if matches!(profile, Steering | Joint) {
            (base_steer * 5.).clamp(-1., 1.)
        } else if profile == Conventional { base_steer } else { 0. };
        if matches!(profile, Clutch | Joint) {
            clutch = vary(clutch, draw(1));
        }
        // A selected knot can apply the parking brake. The surrounding
        // knots release it unless the next proposal explicitly reapplies it.
        let sequence_group = sequence / (CONTROL_PROFILES * (KNOTS - 2));
        let event_knot = if change.linked_span { sequence_group % KNOTS }
            else { sequence % (KNOTS - 2) + sequence_group % 3 };
        let handbrake = knot == event_knot && (profile == ParkingBrake || profile == Joint && draw(2) >= 0.);
        if handbrake {
            let fraction = 0.55 + 0.45 * draw(3);
            end = sample.command_phase + (end - sample.command_phase) * fraction;
        }
        let gear = (knot == event_knot && matches!(profile, Shift | Joint)).then(|| {
            let current = sample.selected_gear.max(sample.gear).clamp(1, gear_count);
            let mode = (sequence / (8 * (KNOTS - 2)) + sequence % (KNOTS - 2)) % 8;
            let target = match mode % 4 {
                0 => current.saturating_sub(1).max(1),
                1 => current,
                2 => (current + 1).min(gear_count),
                _ => 1 + (((draw(4) + 1.) * 0.5 * gear_count as f32) as usize).min(gear_count - 1),
            } as u8;
            if mode < 4 { GearRequest::Spatial(target) }
            else { GearRequest::Timed { gear: target, tick: (tick_origin + tick) as u32 } }
        });
        RouteEdit(begin, end, gas.clamp(0., 1.), brake.clamp(0., 1.), handbrake, steer,
            clutch.clamp(0., 1.), 0., gear, None)
    }

    fn record_control_coverage(&self, coverage: &mut ControlCoverage, policy: &Policy, window: Window, id: usize) {
        coverage.feedback += usize::from(self.control_mode.profile(id) == ControlProfile::Feedback);
        let active = || policy.actions.iter().filter(|edit| edit.0 >= window.from as f32 && edit.1 <= window.to as f32);
        coverage.simultaneous_pedals += usize::from(active().any(|edit| edit.2 > 0. && edit.3 > 0.));
        coverage.steering_on_straight += usize::from(active().any(|edit| edit.5 != 0. &&
            self.straights.iter().any(|&[a, b]| edit.0 < b as f32 && edit.1 > a as f32)));
        coverage.clutch += usize::from(active().any(|edit| edit.6 > 0.));
        coverage.handbrake += usize::from(active().any(|edit| edit.4));
        coverage.spatial_gear += usize::from(active().any(|edit| matches!(edit.8, Some(GearRequest::Spatial(_)))));
        coverage.timed_gear += usize::from(active().any(|edit| matches!(edit.8, Some(GearRequest::Timed { .. }))));
    }
}

fn screen(gpu: &mut ColdGpu, policies: &[Policy], gates: &[Gate], start: Option<usize>, work: &mut Work)
    -> SearchResult<Vec<Option<Score>>>
{
    screen_releases(gpu, policies, gates, start, None, work, None)
}

fn screen_releases(gpu: &mut ColdGpu, policies: &[Policy], gates: &[Gate], start: Option<usize>,
                   full_releases: Option<usize>, work: &mut Work, capture: Option<&mut Vec<joint_observer::Outcome>>)
    -> SearchResult<Vec<Option<Score>>> {
    let track = &policies[0].track;
    let tracks = policies.iter().map(|policy| (policy.track.road.as_slice(), policy.track.edges.as_slice(), policy.actions.as_slice()));
    let start_count = start.map_or(0, |gate| gate + 1);
    let base = (&track.road[..], &track.edges[..]);
    let (rows, speeds, timing) = if full_releases.is_some() {
        gpu.screen_flying_matched(base, tracks, u32::try_from(start_count)?)?
    } else {
        gpu.screen_flying_on(base, tracks, Some(gates), u32::try_from(start_count)?)?
    };
    if speeds.len() != rows.len() || rows.len() != policies.len() * full_releases.unwrap_or(1) {
        return Err("joint CUDA search needs one timed outcome per policy and release".into());
    }
    if let Some(capture) = capture {
        capture.extend(rows.iter().step_by(full_releases.unwrap_or(1)).map(|row| {
            let [x, _, z] = row.outcome.position;
            joint_observer::Outcome { end: [x, z], gates: row.outcome.gates as usize, off_road: row.outcome.off_asphalt }
        }));
    }
    let scores: Vec<_> = rows.iter().zip(speeds).map(|(row, &entry)| {
        let elapsed = row.outcome.time_s;
        let time = if start_count > 0 && gates.len() > start_count {
            if row.split_s <= 0. { return None; }
            elapsed - row.split_s
        } else { elapsed };
        let [x, _, z] = row.outcome.position;
        let tracking = work.rank_tracking.then(|| {
            let error = row.outcome.tracking.score();
            TrackingScore { peak_m: error.peak_m, rms_m: error.rms_m }
        });
        (row.outcome.gates as usize == gates.len() && row.outcome.off_asphalt == 0 && time.is_finite() && time > 0.
            && tracking.is_none_or(|error| error.peak_m.is_finite() && error.rms_m.is_finite()))
            .then_some(Score { time, entry: f64::from(entry), exit_xz: [x, z], tracking })
    }).collect();
    work.gpu_batches += 1;
    work.gpu_rollouts += rows.len();
    work.timing.add(&timing);
    if gpu.captures_gate_exits() {
        let exits = gpu.gate_exits();
        if exits.len() != policies.len() * gates.len() {
            return Err("joint CUDA search needs one gate-state row per nominal policy".into());
        }
        for (score, states) in scores.iter().step_by(full_releases.unwrap_or(1)).zip(exits.chunks_exact(gates.len())) {
            if let Some(score) = score {
                let last = states[gates.len() - 1];
                if last.position != score.exit_xz || !last.forward.into_iter().chain(last.velocity)
                    .chain([last.yaw_rate]).all(f32::is_finite) {
                    return Err("joint CUDA exit state differs from the finishing outcome".into());
                }
            }
        }
    }
    Ok(scores)
}

fn compare_tracking(a: Option<TrackingScore>, b: Option<TrackingScore>) -> std::cmp::Ordering {
    match (a, b) {
        (Some(a), Some(b)) => a.peak_m.total_cmp(&b.peak_m).then(a.rms_m.total_cmp(&b.rms_m)),
        _ => std::cmp::Ordering::Equal,
    }
}

fn worst_tracking(a: Option<TrackingScore>, b: Option<TrackingScore>) -> Option<TrackingScore> {
    match (a, b) {
        (Some(a), Some(b)) => Some(TrackingScore { peak_m: a.peak_m.max(b.peak_m), rms_m: a.rms_m.max(b.rms_m) }),
        _ => a.or(b),
    }
}

#[derive(Clone, Copy)]
struct FinishBalance {
    time: f64,
    peak: f64,
    rms: f64,
}

impl FinishBalance {
    fn observed<'a>(rows: impl Iterator<Item = (Option<TrackingScore>, &'a [f64])>) -> Self {
        rows.fold(Self { time: f64::INFINITY, peak: f64::INFINITY, rms: f64::INFINITY }, |mut best, (error, times)| {
            best.time = best.time.min(times.iter().sum());
            if let Some(error) = error {
                best.peak = best.peak.min(f64::from(error.peak_m));
                best.rms = best.rms.min(f64::from(error.rms_m));
            }
            best
        })
    }

    fn score(self, tracking: Option<TrackingScore>, times: &[f64]) -> f64 {
        let relative = |value: f64, best: f64| if value == best { 1. } else { value / best };
        let pace = relative(times.iter().sum(), self.time);
        // Use the largest relative loss from the measured best in each objective.
        tracking.map_or(pace, |error| pace.max(relative(f64::from(error.peak_m), self.peak))
            .max(relative(f64::from(error.rms_m), self.rms)))
    }
}

fn dominates_finish(a: Option<TrackingScore>, a_time: f64, b: Option<TrackingScore>, b_time: f64) -> bool {
    a_time <= b_time && match (a, b) {
        (Some(a), Some(b)) => a.peak_m <= b.peak_m && a.rms_m <= b.rms_m,
        (None, None) => true,
        _ => false,
    }
}

#[derive(Default)]
struct FinishArchive {
    rows: Vec<Incumbent>,
}

impl FinishArchive {
    fn may_improve(&self, tracking: Option<TrackingScore>, partial_time: f64) -> bool {
        // The worst observed error and total time can only grow across releases.
        !self.rows.iter().any(|(_, times, score)| {
            dominates_finish(score.tracking, times.iter().sum(), tracking, partial_time)
        })
    }

    fn retain(&mut self, policy: Policy, times: Vec<f64>, score: Score) {
        if score.tracking.is_none() {
            if self.rows.first().is_none_or(|(_, old, _)| aggressive::compare_flying_times(&times, old).is_lt()) {
                self.rows.clear();
                self.rows.push((policy, times, score));
            }
            return;
        }
        let total = times.iter().sum();
        if self.may_improve(score.tracking, total) {
            self.rows.retain(|(_, old, other)| !dominates_finish(score.tracking, total, other.tracking, old.iter().sum()));
            self.rows.push((policy, times, score));
        }
    }

    fn best(&self) -> Option<&Incumbent> {
        let balance = FinishBalance::observed(self.rows.iter().map(|(_, times, score)| (score.tracking, times.as_slice())));
        self.rows.iter().min_by(|(_, a, x), (_, b, y)| {
            balance.score(x.tracking, a).total_cmp(&balance.score(y.tracking, b))
                .then_with(|| aggressive::compare_flying_times(a, b))
        })
    }
}

fn rank(scores: &[Option<Score>], prefer_entry: bool) -> Vec<(usize, Score)> {
    let mut ordered: Vec<_> = scores.iter().enumerate().filter_map(|(i, row)| row.map(|row| (i, row))).collect();
    ordered.sort_by(|a, b| {
        if prefer_entry { b.1.entry.total_cmp(&a.1.entry) } else { compare_tracking(a.1.tracking, b.1.tracking) }
            .then(a.1.time.total_cmp(&b.1.time)).then(a.0.cmp(&b.0))
    });
    ordered
}

fn rank_finishes(scores: &[Option<Score>], releases: usize) -> Vec<FinishScore> {
    let mut ranked: Vec<_> = scores.chunks_exact(releases).enumerate().filter_map(|(id, rows)| {
        rows.iter().map(|row| row.map(|score| score.time)).collect::<Option<Vec<_>>>()
            .map(|times| FinishScore { id, times, balance: 0.,
                tracking: rows.iter().fold(None, |worst, row| worst_tracking(worst, row.and_then(|s| s.tracking))) })
    }).collect();
    let balance = FinishBalance::observed(ranked.iter().map(|row| (row.tracking, row.times.as_slice())));
    for row in &mut ranked { row.balance = balance.score(row.tracking, &row.times); }
    ranked.sort_by(|a, b| a.balance.total_cmp(&b.balance)
        .then_with(|| aggressive::compare_flying_times(&a.times, &b.times)).then(a.id.cmp(&b.id)));
    ranked
}

fn retain_challenger(keep: &mut [usize], challenger: Option<usize>) {
    if keep.len() > 1 && let Some(challenger) = challenger.filter(|id| !keep.contains(id)) {
        *keep.last_mut().unwrap() = challenger;
    }
}

fn retain_finish_challengers(keep: &mut [usize], pace: Option<usize>, tracking: Option<usize>) {
    retain_challenger(keep, pace);
    if keep.len() > 2 && let Some(tracking) = tracking.filter(|id| !keep.contains(id))
        && let Some(slot) = keep[1..].iter_mut().rfind(|id| Some(**id) != pace)
    {
        *slot = tracking;
    }
}

fn survivors(ordered: &[(usize, Score)], separation: f32) -> Vec<usize> {
    let mut selected: Vec<(usize, Score)> = Vec::new();
    for &(id, score) in ordered.iter().take(24) {
        let [x, z] = score.exit_xz;
        if selected.iter().all(|(_, old)| (x - old.exit_xz[0]).hypot(z - old.exit_xz[1]) >= separation) {
            selected.push((id, score));
            if selected.len() == SURVIVORS { break; }
        }
    }
    let mut ids: Vec<_> = selected.into_iter().map(|(id, _)| id).collect();
    for &(id, _) in ordered {
        if ids.len() == SURVIVORS { break; }
        if !ids.contains(&id) { ids.push(id); }
    }
    ids
}

fn exit_distance(a: GateExit, b: GateExit, separation: f32) -> f32 {
    let delta = |[x, z]: [f32; 2], [u, v]: [f32; 2]| (x - u).hypot(z - v);
    // Direction measures heading. World velocity also distinguishes speed and slip at the same heading.
    (delta(a.position, b.position) / separation).powi(2)
        + (delta(a.forward, b.forward) / 0.12).powi(2)
        + (delta(a.velocity, b.velocity) / 3.).powi(2)
        + ((a.yaw_rate - b.yaw_rate) / 0.35).powi(2)
        + f32::from(a.gear != b.gear)
}

fn diversify(ordered: &[usize], mut selected: Vec<usize>, limit: usize, separation: f32,
             exit: impl Fn(usize) -> Option<GateExit>) -> Vec<usize> {
    for &id in ordered {
        if selected.len() >= limit { break; }
        let Some(motion) = exit(id) else { continue; };
        if selected.iter().all(|&old| exit(old).is_none_or(|old| exit_distance(motion, old, separation) >= 1.)) {
            selected.push(id);
        }
    }
    for &id in ordered {
        if selected.len() >= limit { break; }
        if !selected.contains(&id) { selected.push(id); }
    }
    selected
}

fn remember_finishes(pool: &mut Vec<FinishParent>, field: &[Policy], ranked: Vec<FinishScore>,
                     exits: &[GateExit], gates: usize, exit_gate: usize, separation: f32) {
    let mut ids: Vec<_> = if exits.is_empty() {
        (0..ranked.len().min(SURVIVORS)).collect()
    } else {
        let order: Vec<_> = (0..ranked.len()).collect();
        diversify(&order, order.iter().take(SURVIVORS).copied().collect(), FINISH_PORTFOLIO, separation,
            |i| exits.get(ranked[i].id * gates + exit_gate).copied())
    };
    let pace = ranked.first().filter(|row| row.tracking.is_some()).and_then(|_| (0..ranked.len())
        .min_by(|&a, &b| aggressive::compare_flying_times(&ranked[a].times, &ranked[b].times)));
    let fidelity = pace.and_then(|_| (0..ranked.len()).min_by(|&a, &b| compare_tracking(ranked[a].tracking, ranked[b].tracking)));
    retain_finish_challengers(&mut ids, pace, fidelity);
    pool.extend(ids.into_iter().map(|i| {
        let row = &ranked[i];
        let captured = exits.get(row.id * gates..(row.id + 1) * gates).unwrap_or_default();
        FinishParent { policy: field[row.id].clone(), times: row.times.clone(), exits: captured.to_vec(), tracking: row.tracking }
    }));
    let balance = FinishBalance::observed(pool.iter().map(|row| (row.tracking, row.times.as_slice())));
    pool.sort_by(|a, b| balance.score(a.tracking, &a.times).total_cmp(&balance.score(b.tracking, &b.times))
        .then_with(|| aggressive::compare_flying_times(&a.times, &b.times)));
    let limit = if exits.is_empty() { SURVIVORS } else { FINISH_PORTFOLIO };
    if pool.len() > limit {
        let order: Vec<_> = (0..pool.len()).collect();
        let mut keep = diversify(&order, order.iter().take(SURVIVORS).copied().collect(), limit, separation,
            |i| pool[i].exits.get(exit_gate).copied());
        let pace = pool.first().filter(|row| row.tracking.is_some()).and_then(|_| (0..pool.len())
            .min_by(|&a, &b| aggressive::compare_flying_times(&pool[a].times, &pool[b].times)));
        let fidelity = pace.and_then(|_| (0..pool.len()).min_by(|&a, &b| compare_tracking(pool[a].tracking, pool[b].tracking)));
        retain_finish_challengers(&mut keep, pace, fidelity);
        keep.sort_unstable();
        let mut index = 0;
        pool.retain(|_| { let found = keep.binary_search(&index).is_ok(); index += 1; found });
    }
}

fn can_extend(source: Window, next: Window) -> bool {
    source.from < next.from && next.from < source.to && source.to < next.to
}

fn coupled_parents(field: &[Policy], ranked: &[FinishScore], singles: &[SingleTrial], parents: &[Vec<f64>],
                   exits: &[GateExit], stations: &[usize], next: Window, separation: f32) -> Vec<CoupledParent> {
    let gate = stations.partition_point(|&station| station < next.from).min(stations.len() - 1);
    let mut candidates: Vec<_> = ranked.iter().filter_map(|row| {
        let trial = &singles[singles.binary_search_by_key(&row.id, |trial| trial.id).ok()?];
        can_extend(trial.window, next).then(|| {
            let improved = aggressive::compare_flying_times(&row.times, &parents[trial.parent]).is_lt();
            (row, trial, improved)
        })
    }).collect();
    // The full-route rank already orders equal priorities by matched time and worst release.
    candidates.sort_by_key(|&(_, _, improved)| !improved);
    let order: Vec<_> = (0..candidates.len()).collect();
    diversify(&order, Vec::new(), SURVIVORS, separation, |i| {
        exits.get(candidates[i].0.id * stations.len() + gate).copied()
    }).into_iter().map(|i| {
        let (row, trial, improved) = candidates[i];
        CoupledParent { policy: field[row.id].clone(), times: row.times.clone(), profile: trial.profile, improved }
    }).collect()
}

fn joint_release_driver(release: &RouteRelease) -> PreviewMemory {
    PreviewMemory { phase: 0., brake_ramp: 0., pedal: release.initial_pedal,
        previous_brake: 0., station: 0, cursor: 0, command_tick: 0 }
}

fn same_guide(left: &[[f32; 5]], right: &[[f32; 5]]) -> bool {
    left.len() == right.len() && left.iter().zip(right).all(|(a, b)| a[..2] == b[..2])
}

fn matched_control_families(field: &[Policy], ranked: &[FinishScore]) -> Vec<ControlFamily> {
    let mut families = Vec::<ControlFamily>::new();
    // The rank selects a legal starting controller within each guide family.
    // Every distinct guide stays in the field regardless of its starting pace.
    for row in ranked {
        let guide = &field[row.id];
        if families.iter().any(|family| same_guide(&family.parent.track.road, &guide.track.road)) {
            continue;
        }
        families.push(ControlFamily {
            parent: guide.clone(),
            report: MatchedControlReport {
                initial_times_s: row.times.clone(), best_times_s: row.times.clone(),
                submitted: 0, clean: 0, improvements: 0,
            },
        });
    }
    families
}

fn matched_control_spans(route_windows: &[Window], families: &[ControlFamily]) -> Vec<Window> {
    route_windows.chunks(2).filter_map(|pair| {
        let last = pair[pair.len() - 1];
        let span = Window { from: pair[0].from, ..last };
        let rows = span.from..=span.to;
        let first = &families[0].parent.track.road[rows.clone()];
        families[1..].iter().any(|family| !same_guide(first, &family.parent.track.road[rows.clone()]))
            .then_some(span)
    }).collect()
}

fn replay(scene: &Scene, route: &WholeRoute, policy: &Policy, release: &RouteRelease,
          start: Option<usize>, trace: bool, work: &mut Work) -> SearchResult<RouteEvaluation> {
    let began = Instant::now();
    let replay = start.filter(|&gate| gate < route.gates.len()).map_or(PolicyReplay::Full, PolicyReplay::Timed);
    let release = RouteRelease { driver: Some(joint_release_driver(release)), ..release.clone() };
    let result = scene.evaluate_policy_replay(route, std::slice::from_ref(&policy.actions), &[None],
        trace.then_some(0), Some(&release), None, Some(&policy.track), replay)?;
    work.cpu_rollouts += 1;
    work.cpu_s += began.elapsed().as_secs_f64();
    Ok(result.into_iter().next().unwrap())
}

fn matched_control_field(scene: &Scene, problem: &Problem<'_>, route: &WholeRoute,
                         families: &[ControlFamily], span: Window, round: usize, start: Option<usize>,
                         release: &RouteRelease, work: &mut Work) -> SearchResult<(Vec<Policy>, Vec<usize>)> {
    let mut rows = Vec::new();
    let clusters = KNOTS - 2;
    let sequence = |profile| (round * CONTROL_PROFILES + profile) * clusters + round % clusters;
    for family in families {
        let parent = &family.parent;
        let rollout = replay(scene, route, parent, release, start, true, work)?;
        let trace = rollout.trace.as_deref().ok_or("missing matched control feedback")?;
        let clock = Instant::now();
        let breaks = problem.control_breaks(&parent.track, span);
        let trials: [Option<Policy>; CONTROL_PROFILES] = std::array::from_fn(|profile| {
            let trial = problem.propose_span(parent, trace, span, &breaks, sequence(profile), 0.36, true, None);
            valid_route_edits(&trial.actions, (problem.ribbon.road.len() - 1) as f32,
                route.shift_model.gear_count, route.max_ticks).then_some(trial)
        });
        rows.push(trials);
        work.generation_s += clock.elapsed().as_secs_f64();
    }
    let admitted = std::array::from_fn::<_, CONTROL_PROFILES, _>(|profile| {
        rows.iter().all(|row| row[profile].is_some())
    });
    let mut field = Vec::new();
    let mut owners = Vec::new();
    for (family, row) in rows.into_iter().enumerate() {
        for (profile, (policy, allowed)) in row.into_iter().zip(admitted).enumerate() {
            if let Some(policy) = policy.filter(|_| allowed) {
                problem.record_control_coverage(&mut work.controls, &policy, span, sequence(profile));
                field.push(policy);
                owners.push(family);
            }
        }
    }
    Ok((field, owners))
}

fn check_finish(scene: &Scene, route: &WholeRoute, policies: &[Policy], releases: &[RouteRelease],
                scores: &[Option<Score>], start: Option<usize>, best: &mut Option<(Policy, Vec<f64>, Score)>,
                deadline: Instant, work: &mut Work, shape_nominees: &[usize]) -> SearchResult<()> {
    let mut ranked = rank_finishes(scores, releases.len());
    work.full_cuda_eligible += ranked.len();
    if !work.rank_tracking && !shape_nominees.is_empty() { ranked.sort_by_key(|row| !shape_nominees.contains(&row.id)); }
    for candidate in ranked {
        if Instant::now() >= deadline { break; }
        let id = candidate.id;
        work.full_cpu_tested += 1;
        let mut times = Vec::with_capacity(releases.len());
        let mut sum = 0.;
        let measuring_shape = shape_nominees.contains(&id);
        let mut shape = None;
        let mut tracking = None;
        for (i, (release, gpu_time)) in releases.iter().zip(candidate.times).enumerate() {
            if Instant::now() >= deadline { break; }
            let result = replay(scene, route, &policies[id], release, start, measuring_shape, work)?;
            let Some(time) = result.time_s else { break; };
            let time = time - result.start_crossing_s.unwrap_or(0.);
            if !time.is_finite() || time <= 0. || result.first_off_asphalt.is_some()
                || result.gates_crossed != route.gates.len()
                || start.is_some() && result.start_crossing_s.is_none() { break; }
            work.note_finish_error(&policies[id], i, gpu_time, time);
            if work.rank_tracking {
                tracking = worst_tracking(tracking, Some(result.tracking.ok_or("missing Rust tracking score")?));
            }
            if measuring_shape { joint_shape::Measurement::include(&mut shape, &result, scene, release, route, start); }
            times.push(time);
            sum += time;
            // Every remaining release contributes a positive finishing time.
            if !measuring_shape && times.len() < releases.len()
                && !work.finish_archive.may_improve(tracking, sum) { break; }
        }
        if times.len() == releases.len() && let Some(shape) = shape.filter(|row| row.complete(releases.len())) {
            work.shape_confirmed += 1;
            work.shape_archive.retain(&policies[id], &times, shape);
        }
        if times.len() == releases.len() {
            let mut score = scores[id * releases.len()].expect("ranked finishes have a nominal score");
            score.tracking = tracking;
            work.finish_archive.retain(policies[id].clone(), times, score);
            *best = work.finish_archive.best().cloned();
        }
    }
    Ok(())
}

fn submit_finishes(scene: &Scene, route: &WholeRoute, policies: &[Policy], releases: &[RouteRelease],
                   scores: &[Option<Score>], start: Option<usize>, best: &mut Option<(Policy, Vec<f64>, Score)>,
                   deadline: Instant, work: &mut Work, queue: Option<&joint_confirmation::Queue>,
                   shape_nominees: &[usize]) -> SearchResult<()> {
    work.shape_nominations += shape_nominees.len();
    if let Some(queue) = queue {
        work.full_cuda_eligible += queue.submit(policies, scores, releases.len(), shape_nominees);
        queue.update_best(best);
        Ok(())
    } else {
        check_finish(scene, route, policies, releases, scores, start, best, deadline, work, shape_nominees)
    }
}

fn standing_inputs(scene: &Scene, request: ColdRoute) -> SearchResult<(FlyingRibbon, WholeRoute, Vec<RouteRelease>)> {
    if request.gate_window_seed.is_some() || !scene.asphalt_only || !scene.preview_tracking {
        return Err("joint standing search requires a raw survey and a legal road material policy".into());
    }
    let ribbon = FlyingRibbon { edges: crate::fleet::asphalt_bounds(&request.geometry)?,
        road: request.geometry.road, wheels: request.geometry.wheels, surface: Vec::new(), incumbent_offsets: None };
    let releases = request.wheel_streams.into_iter().map(|rng| RouteRelease {
        rng, state: None, initial_pedal: 0., driver: None,
    }).chain(request.additional_releases).collect();
    let route = WholeRoute { gates: request.gates, split_limit: request.split_limit, measure_wheel_clearance: false,
        max_ticks: request.max_ticks, shift_model: request.shift_model, plans: vec![Vec::new()], launches: vec![None],
        trace_policy: None, initial_pedal: 0., steering_transition: 0.75, tick_brake: None };
    Ok((ribbon, route, releases))
}

impl Scene {
    fn joint_flying_releases(&self, samples: &[([u32; 171], [f32; WHEELS])]) -> SearchResult<Vec<RouteRelease>> {
        let rng = self.state().roughness.rng;
        let nominal = RouteRelease { rng, state: None, initial_pedal: 0., driver: None };
        let brakes = self.brakes.as_ref().ok_or("missing brake calibration")?;
        let mut releases = vec![nominal.clone()];
        releases.extend(samples.iter().map(|(words, ramps)| RouteRelease {
            state: Some(State::from_native_words(words, rng, *ramps, brakes, 0.)), ..nominal.clone()
        }));
        Ok(releases)
    }

    pub fn audit_joint_flying(&self, encoded: &[u8], mut ribbon: FlyingRibbon, reference: &[[f64; 5]], route: WholeRoute, start: usize,
                              samples: &[([u32; 171], [f32; WHEELS])], capture: serde_json::Value, image: &Path)
        -> SearchResult<serde_json::Value> {
        #[derive(Deserialize)]
        struct SavedPolicy { road: Vec<[f32; 5]>, edges: Vec<[f32; 2]>, actions: Vec<RouteEdit> }
        #[derive(Deserialize)]
        struct Capture {
            release_index: usize,
            cuda_timed_s: f64,
            rust_timed_s: Option<f64>,
            route: SavedPolicy,
            #[serde(default)]
            tick_limits: Vec<usize>,
            #[serde(default)]
            trace_observed: bool,
            #[serde(default)]
            replan_speed_brake: bool,
        }
        let captured: Capture = serde_json::from_value(capture)?;
        let SavedPolicy { road, edges, actions } = captured.route;
        let wheels = ribbon.wheels;
        let releases = self.joint_flying_releases(samples)?;
        if road.len() < 12 || road.len() != edges.len() || captured.release_index >= releases.len()
            || start >= route.gates.len().saturating_sub(1)
            || !valid_route_edits(&actions, (road.len() - 1) as f32, route.shift_model.gear_count, route.max_ticks)
        { return Err("invalid joint parity policy or release".into()); }
        let gpu_releases: Vec<_> = releases.iter().map(|release| serde_json::json!({
            "state": release.state, "rng": release.rng, "initial_pedal": release.initial_pedal,
        })).collect();
        let request = serde_json::to_vec(&serde_json::json!({
            "geometry": {"road": road, "wheels": wheels}, "gates": route.gates,
            "shift_model": route.shift_model, "max_ticks": route.max_ticks, "wheel_streams": [],
            "additional_releases": gpu_releases, "finish_index": road.len() - 1,
        }))?;
        let mut gpu = ColdGpu::open_bytes(encoded, &request, image, false)?;
        gpu.set_flying_materials(self.road_material_mask.unwrap_or(1 << 1))?;
        gpu.set_flying_steering(self.adaptive_steering.then_some(self.adaptive_steering_from), self.preview_tracking)?;
        gpu.set_flying_block(CUDA_BLOCK);
        if captured.replan_speed_brake {
            let stations = gate_stations(&ribbon.road, &route.gates)?;
            use_survey_reference(&mut ribbon, reference)?;
            let parent = Policy { track: Track { finish_index: Some(road.len() - 1), road, edges,
                wheels: wheels.map(|wheel| wheel.map(|value| value as f32)),
                offset: 0., speed_offset: 0., shift_offset: 0. }, actions };
            return self.audit_speed_brake(&mut gpu, &ribbon, &route, &stations, &releases, start, captured.release_index, parent);
        }
        if captured.trace_observed {
            let finish_index = Some(road.len() - 1);
            let track = Track { road, edges, wheels: wheels.map(|wheel| wheel.map(|value| value as f32)),
                offset: 0., speed_offset: 0., shift_offset: 0., finish_index };
            let witness = ParityWitness { policy: Policy { track, actions }, release_index: captured.release_index,
                cuda_s: captured.cuda_timed_s, rust_s: captured.rust_timed_s.ok_or("missing Rust comparison time")? };
            return joint_confirmation::Evidence::trace_parity(self, &mut gpu, &route, &releases, Some(start), &witness);
        }
        gpu.load_gate_exit_kernel()?;
        gpu.audit_flying_prefixes(&road, &edges, &actions, u32::try_from(start + 1)?, captured.release_index,
            captured.cuda_timed_s, captured.tick_limits)
    }

    fn audit_speed_brake(&self, gpu: &mut ColdGpu, ribbon: &FlyingRibbon, route: &WholeRoute,
                         stations: &[usize], releases: &[RouteRelease], start: usize, release_index: usize,
                         parent: Policy) -> SearchResult<serde_json::Value> {
        let problem = Problem::new(self, ribbon, route, true)?;
        let stop = parent.track.road.len() - 1;
        let baseline = replay(self, route, &parent, &releases[release_index], Some(start), true, &mut Work::default())?;
        let trace = baseline.trace.as_deref().ok_or("missing matched brake trace")?;
        let run = strongest_brake_episode(trace, Window { from: 0, to: stop, gates: stations.len() })
            .ok_or("the saved plan has no complete braking episode")?;
        let (begin, end) = (run[0].command_phase, run[run.len() - 1].command_phase);
        let window = linked_windows(stations, stop)
            .filter(|window| (window.from as f32) < begin && end < window.to as f32)
            .max_by_key(|window| (begin as usize - window.from).min(window.to - end.ceil() as usize))
            .ok_or("the saved brake episode spans more than one linked search window")?;
        let breaks = problem.control_breaks(&parent.track, window);
        let mut field = vec![parent.clone()];
        for id in 0..3 {
            for fraction in [0.5, 0.75] {
                if let Some(edit) = speed_brake_edit(run, fraction) {
                    field.push(problem.propose_span(&parent, trace, window, &breaks, id, 0.36, true, Some(edit)));
                }
            }
        }
        let cuda = screen_releases(gpu, &field, &route.gates, Some(start), Some(releases.len()), &mut Work::default(), None)?;
        let mut rows = Vec::new();
        for (i, policy) in field.into_iter().enumerate() {
            let mut measures = Vec::new();
            for (j, release) in releases.iter().enumerate() {
                let result = replay(self, route, &policy, release, Some(start), j == release_index, &mut Work::default())?;
                let mut row = serde_json::json!({"gates": result.gates_crossed, "first_off_asphalt": result.first_off_asphalt,
                    "cuda_s": cuda[i * releases.len() + j].map(|score| score.time),
                    "rust_s": result.time_s.zip(result.start_crossing_s).map(|(finish, start)| finish - start)});
                if let Some(trace) = result.trace {
                    let local = trace.iter().filter(|row| row.command_phase >= begin && row.command_phase <= end);
                    let minimum = local.clone().map(|row| row.speed).reduce(f32::min);
                    let brake_ticks = local.clone().filter(|row| row.brake_command > 0.05).count();
                    row["interval"] = serde_json::json!({"minimum_m_s": minimum, "brake_ticks": brake_ticks,
                        "occupied_ticks": local.count()});
                    row["trace"] = serde_json::to_value(trace)?;
                }
                measures.push(row);
            }
            rows.push(serde_json::json!({"candidate": i, "releases": measures, "road": policy.track.road,
                "edges": policy.track.edges, "actions": policy.actions}));
        }
        Ok(serde_json::json!({"window": [window.from, window.to], "brake_episode": [begin, end],
            "trace_release": release_index, "candidates": rows}))
    }

    pub fn search_joint_flying(&self, encoded: &[u8], mut ribbon: FlyingRibbon, reference: &[[f64; 5]],
                               route: WholeRoute, start: usize,
                               samples: &[([u32; 171], [f32; WHEELS])], budget: u64, image: &Path) -> SearchResult<JointSearchReport> {
        if ribbon.incumbent_offsets.is_some() || route.plans.iter().any(|plan| !plan.is_empty())
            || !self.asphalt_only || start >= route.gates.len().saturating_sub(1)
        {
            return Err("joint flying search requires a raw survey and a fresh standing release".into());
        }
        let releases = self.joint_flying_releases(samples)?;
        // The physical survey supplies ordered visits even where the reference
        // axis misses a finite gate. Rollouts still check every gate crossing.
        let stations = gate_stations(&ribbon.road, &route.gates)?;
        let survey_reference = survey_reference_enabled()?;
        if survey_reference { use_survey_reference(&mut ribbon, reference)?; }
        self.search_joint(encoded, &ribbon, route, &stations, Some(start), &releases, budget, image, survey_reference)
    }

    pub fn search_joint_standing(&self, encoded: &[u8], request: ColdRoute, budget: u64, image: &Path)
        -> SearchResult<JointSearchReport> {
        let (ribbon, route, releases) = standing_inputs(self, request)?;
        let stations = gate_stations(&ribbon.road, &route.gates)?;
        self.search_joint(encoded, &ribbon, route, &stations, None, &releases, budget, image, survey_reference_enabled()?)
    }

    fn search_joint(&self, encoded: &[u8], ribbon: &FlyingRibbon, mut route: WholeRoute, stations: &[usize], start: Option<usize>,
                    releases: &[RouteRelease], budget: u64, image: &Path, survey_reference: bool) -> SearchResult<JointSearchReport> {
        if !(15..=600).contains(&budget) || releases.is_empty() || route.tick_brake.is_some() {
            return Err("joint search needs releases and a budget of 15 to 600 seconds".into());
        }
        route.shift_model.longitudinal = if ControlMode::selected()? == ControlMode::Independent {
            self.longitudinal_model()?
        } else {
            crate::fleet::LongitudinalModel::default()
        };
        let began = Instant::now();
        let deadline = began + Duration::from_secs(budget);
        let physical = match std::env::var("MML_JOINT_PHYSICAL_FRONTIER").as_deref() {
            Ok("1") => true,
            Ok("0") | Err(std::env::VarError::NotPresent) => false,
            _ => return Err("MML_JOINT_PHYSICAL_FRONTIER must be 0 or 1".into()),
        };
        let coupled_priority = physical && match std::env::var("MML_JOINT_COUPLED_PRIORITY").as_deref() {
            Ok("1") => true,
            Ok("0") | Err(std::env::VarError::NotPresent) => false,
            _ => return Err("MML_JOINT_COUPLED_PRIORITY must be 0 or 1".into()),
        };
        let problem = Problem::new(self, ribbon, &route, survey_reference)?;
        let linked_full_throttle = match std::env::var("MML_JOINT_LINKED_FULL_THROTTLE").as_deref() {
            Ok("1") => problem.control_mode == ControlMode::Independent,
            Ok("0") | Err(std::env::VarError::NotPresent) => false,
            _ => return Err("MML_JOINT_LINKED_FULL_THROTTLE must be 0 or 1".into()),
        };
        let speed_brake_release = match std::env::var("MML_JOINT_SPEED_BRAKE_RELEASE").as_deref() {
            Ok("1") => problem.control_mode == ControlMode::Independent,
            Ok("0") | Err(std::env::VarError::NotPresent) => false,
            _ => return Err("MML_JOINT_SPEED_BRAKE_RELEASE must be 0 or 1".into()),
        };
        let shape_frontier = match std::env::var("MML_JOINT_SHAPE_FRONTIER").as_deref() {
            Ok("1") => true,
            Ok("0") | Err(std::env::VarError::NotPresent) => false,
            _ => return Err("MML_JOINT_SHAPE_FRONTIER must be 0 or 1".into()),
        };
        let (protected_slot, selective_shape_slot) = match std::env::var("MML_JOINT_PROTECTED_SLOT").as_deref() {
            Ok("1") | Err(std::env::VarError::NotPresent) => (shape_frontier, false),
            Ok("0") => (false, false),
            Ok("selective") => (shape_frontier, shape_frontier),
            _ => return Err("MML_JOINT_PROTECTED_SLOT must be 0, 1 or selective".into()),
        };
        let matched_controls = match std::env::var("MML_JOINT_MATCHED_CONTROLS").as_deref() {
            Ok("1") if problem.control_mode == ControlMode::Independent => true,
            Ok("1") => return Err("matched controls need independent pedal and steering profiles".into()),
            Ok("0") | Err(std::env::VarError::NotPresent) => false,
            _ => return Err("MML_JOINT_MATCHED_CONTROLS must be 0 or 1".into()),
        };
        let rank_tracking = match std::env::var("MML_JOINT_RANK").as_deref() {
            Ok("pace") => false,
            Ok("tracking") | Err(std::env::VarError::NotPresent) => problem.physical_pedals,
            _ => return Err("MML_JOINT_RANK must be tracking or pace".into()),
        };
        let mut work = Work { cuda_block: CUDA_BLOCK, physical_frontier: physical, coupled_priority, rank_tracking,
            survey_reference, linked_full_throttle, speed_brake_release, shape_frontier, protected_slot, selective_shape_slot,
            matched_controls, ..Default::default() };
        let mut observer = joint_observer::Observer::open(self, &problem, &route, start, releases.len(), budget);
        let mut seeds = problem.seeds();
        let base_seeds = seeds.len();
        let tracking = match std::env::var("MML_JOINT_TRACKING_SEEDS").as_deref() {
            Ok("1") => true,
            Ok("0") | Err(std::env::VarError::NotPresent) => false,
            _ => return Err("MML_JOINT_TRACKING_SEEDS must be 0 or 1".into()),
        };
        if tracking && !problem.physical_pedals {
            let mut field = Vec::new();
            for seed in seeds.iter().step_by(2) {
                let rollout = replay(self, &route, seed, &releases[0], start, true, &mut work)?;
                if let Some(trace) = rollout.trace {
                    field.extend([0.25, 0.75].map(|strength| {
                        let caps = problem.tracking_caps(&seed.track, &trace, strength);
                        let mut trial = seed.clone();
                        for (row, cap) in trial.track.road.iter_mut().zip(caps) { row[4] = row[4].min(cap as f32); }
                        trial
                    }));
                }
            }
            work.tracking_seeds = field.len();
            seeds.extend(field);
        }
        let chord_start = seeds.len();
        let chords = match std::env::var("MML_JOINT_CORRIDOR_CHORDS").as_deref() {
            Ok("1") => true,
            Ok("0") | Err(std::env::VarError::NotPresent) => false,
            _ => return Err("MML_JOINT_CORRIDOR_CHORDS must be 0 or 1".into()),
        };
        let mut chord_spans = Vec::new();
        if chords {
            work.continuous_geometry = match std::env::var("MML_JOINT_CONTINUOUS_GEOMETRY").as_deref() {
                Ok("1") => true,
                Ok("0") | Err(std::env::VarError::NotPresent) => false,
                _ => return Err("MML_JOINT_CONTINUOUS_GEOMETRY must be 0 or 1".into()),
            };
            if work.continuous_geometry {
                work.chord_fidelity = match std::env::var("MML_JOINT_CHORD_FIDELITY").as_deref() {
                    Ok("1") => true,
                    Ok("0") | Err(std::env::VarError::NotPresent) => false,
                    _ => return Err("MML_JOINT_CHORD_FIDELITY must be 0 or 1".into()),
                };
            }
            let (field, spans): (Vec<_>, Vec<_>) = joint_chords::proposals(&problem, &seeds[..base_seeds], stations,
                work.continuous_geometry, work.chord_fidelity).into_iter().unzip();
            work.chord_seeds = field.len();
            seeds.extend(field);
            chord_spans = spans;
        }
        let count = route.gates.len();
        let gpu_releases: Vec<_> = releases.iter().map(|release| serde_json::json!({
            "state": release.state, "rng": release.rng, "initial_pedal": release.initial_pedal,
        })).collect();
        let request = serde_json::to_vec(&serde_json::json!({
            "geometry": {"road": ribbon.road, "wheels": ribbon.wheels},
            "gates": route.gates, "shift_model": route.shift_model, "max_ticks": route.max_ticks,
            "wheel_streams": [], "additional_releases": gpu_releases, "finish_index": ribbon.road.len() - 1
        }))?;
        let mut gpu = ColdGpu::open_bytes(encoded, &request, image, false)?;
        gpu.set_flying_materials(self.road_material_mask.unwrap_or(1 << 1))?;
        gpu.set_flying_steering(self.adaptive_steering.then_some(self.adaptive_steering_from), self.preview_tracking)?;
        gpu.set_flying_block(CUDA_BLOCK);
        if physical { gpu.load_gate_exit_kernel()?; }
        let separation = 0.5 * (ribbon.wheels.iter().map(|w| w[1]).fold(0., f64::max)
            - ribbon.wheels.iter().map(|w| w[1]).fold(0., f64::min)) as f32;
        let separation = separation.max(0.25);
        let workers = std::env::var("MML_JOINT_CONFIRM_WORKERS").ok()
            .map(|value| value.parse::<usize>()).transpose()?.unwrap_or(0);
        if workers > std::thread::available_parallelism().map_or(1, usize::from) {
            return Err("confirmation worker count exceeds the available CPU threads".into());
        }
        let mut evidence = joint_confirmation::Evidence::open()?;
        work.capture_parity = evidence.capture_parity();
        let queue = (workers > 0).then(|| joint_confirmation::Queue::new(work.capture_parity));
        work.confirmation_workers = workers;
        std::thread::scope(|scope| {
        let mut threads = Vec::new();
        for _ in 0..workers {
            let queue = queue.as_ref().unwrap();
            let route = &route;
            threads.push(scope.spawn(move || queue.confirm(self, route, releases, start, began, deadline)));
        }
        let mut best = None;
        let release_count = releases.len();
        let mut seed_gpu_time_s = None;
        let mut windows = Vec::new();
        let run = (|| -> SearchResult<()> {
        let mut dispatch = DispatchBudget { deadline, full_route_s: 0. };
        let mut finishes = Vec::new();
        let mut linked = true;
        let mut families = Vec::new();
        for phase in [Phase::Seed, Phase::Feasibility] {
            let alternatives;
            let field = if matches!(phase, Phase::Seed) {
                &seeds
            } else {
                // A nominal finish gives the linked search a continuation to repair.
                if seed_gpu_time_s.is_some() || start.is_some() || !dispatch.admits(1.) { break; }
                alternatives = problem.feasibility_seeds();
                work.feasibility_seeds = alternatives.len();
                &alternatives
            };
            let mut observation = observer.as_ref().map(|_| Vec::new());
            let launched = Instant::now();
            let scores = screen_releases(&mut gpu, field, &route.gates, start, Some(release_count), &mut work, observation.as_mut())?;
            dispatch.record(1., launched.elapsed());
            let nominal: Vec<_> = scores.iter().step_by(release_count).copied().collect();
            let ranked = rank_finishes(&scores, release_count);
            // Either initial field can provide a complete matched parent.
            linked = ranked.is_empty();
            if matched_controls && !linked {
                families = matched_control_families(field, &ranked);
            }
            if matches!(phase, Phase::Seed) {
                seed_gpu_time_s = rank(&nominal, false).first().map(|(_, score)| score.time);
                if tracking { evidence.tracking_candidates(field, &ranked, base_seeds..chord_start)?; }
                if chords { evidence.chord_candidates(field, &scores, release_count, chord_start, &chord_spans)?; }
            }
            let nominees = shape_frontier.then(|| joint_shape::nominate(field, &ranked, stations, start)).unwrap_or_default();
            remember_finishes(&mut finishes, field, ranked, gpu.gate_exits(), count, count - 1, separation);
            evidence.scores(&scores, release_count, began)?;
            submit_finishes(self, &route, field, releases, &scores, start, &mut best, deadline, &mut work, queue.as_ref(), &nominees)?;
            evidence.incumbent(&best, began, route.shift_model.gear_unlock_ticks)?;
            if let (Some(observer), Some(raw)) = (&mut observer, observation) {
                let mut record = joint_observer::statistics(&work, &best, queue.as_ref(), began);
                joint_observer::show_field(&mut record, phase, 0, count, &[], field, &nominal, &raw, None);
                observer.publish(record);
            }
        }
        let mut frontier = seeds.clone();
        let mut alternate_prefixes = Vec::new();
        let mut carried = Vec::<CoupledParent>::new();
        let mut wave = 0;
        let mut feasibility_trial = 0;
        let mut supplemental_trial = 1 << 20;
        let mut window_index = 0;
        let mut retry = false;
        let route_windows: Vec<_> = linked_windows(stations, ribbon.road.len() - 1).collect();
        if families.len() > 1 {
            let spans = matched_control_spans(&route_windows, &families);
            work.matched_control_windows = spans.len();
            work.matched_shared_windows = route_windows.len().div_ceil(2) - spans.len();
            gpu.set_gate_exit_capture(physical);
            for (round, span) in spans.into_iter().enumerate() {
                if !dispatch.admits(1.) { break; }
                let (field, owners) = matched_control_field(self, &problem, &route, &families, span, round,
                    start, &releases[0], &mut work)?;
                if field.is_empty() || !dispatch.admits(1.) { break; }
                work.generated += field.len();
                for &owner in &owners { families[owner].report.submitted += 1; }
                let mut observation = observer.as_ref().map(|_| Vec::new());
                let launched = Instant::now();
                let scores = screen_releases(&mut gpu, &field, &route.gates, start, Some(release_count),
                    &mut work, observation.as_mut())?;
                dispatch.record(1., launched.elapsed());
                let ranked = rank_finishes(&scores, release_count);
                for row in &ranked {
                    let family = &mut families[owners[row.id]];
                    family.report.clean += 1;
                    if aggressive::compare_flying_times(&row.times, &family.report.best_times_s).is_lt() {
                        family.parent = field[row.id].clone();
                        family.report.best_times_s.clone_from(&row.times);
                        family.report.improvements += 1;
                    }
                }
                work.complete_fields += 1;
                work.matched_control_fields += 1;
                work.first_complete_field_s.get_or_insert_with(|| began.elapsed().as_secs_f64());
                if !ranked.is_empty() {
                    work.first_matched_proposal_s.get_or_insert_with(|| began.elapsed().as_secs_f64());
                }
                let nominees = shape_frontier.then(|| joint_shape::nominate(&field, &ranked, stations, start)).unwrap_or_default();
                let eligible = ranked.len();
                let best_s = ranked.first().map(|row| row.times[0]);
                remember_finishes(&mut finishes, &field, ranked, gpu.gate_exits(), count, span.gates - 1, separation);
                evidence.scores(&scores, release_count, began)?;
                submit_finishes(self, &route, &field, releases, &scores, start, &mut best, deadline, &mut work, queue.as_ref(), &nominees)?;
                if let Some(queue) = &queue { queue.update_best(&mut best); }
                evidence.incumbent(&best, began, route.shift_model.gear_unlock_ticks)?;
                if let (Some(observer), Some(raw)) = (&mut observer, observation)
                    && observer.due()
                {
                    let nominal: Vec<_> = scores.iter().step_by(release_count).copied().collect();
                    let mut record = joint_observer::statistics(&work, &best, queue.as_ref(), began);
                    joint_observer::show_field(&mut record, Phase::Refine, round, count, &[span], &field, &nominal, &raw, None);
                    observer.publish(record);
                }
                eprintln!("Matched control field {round}, stations [{}, {}], {} families: {eligible} legal",
                    span.from, span.to, families.len());
                windows.push(WindowReport { gates: count, spans: vec![[span.from, span.to]], valid: eligible, best_s });
            }
        }
        evidence.control_family_finalists(&families, route.shift_model.gear_unlock_ticks)?;
        work.control_families = families.into_iter().map(|family| family.report).collect();
        while let Some(window) = route_windows.get(window_index).copied() {
            let gates = if linked { window.gates } else { count };
            let full = gates == count;
            let fraction = if full { 1. } else { problem.metres[stations[gates - 1]] / problem.metres.last().unwrap() };
            if !dispatch.admits(fraction) { break; }
            let seeking_finish = finishes.is_empty();
            // Keep the first matched finish on the measured score-only path.
            gpu.set_gate_exit_capture(physical && (!linked && !seeking_finish || linked && retry));
            let batch_width = if linked { 1 } else if seeking_finish { 4 } else { 2 };
            let batch_end = (window_index + batch_width).min(route_windows.len());
            let recovery = [Window { from: route_windows[window_index.saturating_sub(1)].from, ..window }];
            let batch = if linked && retry && problem.physical_pedals && seeking_finish {
                &recovery[..]
            } else {
                &route_windows[window_index..batch_end]
            };
            let exit_gate = batch.last().unwrap().gates - 1;
            let refining = !linked && !seeking_finish;
            let linked_span = if physical && !coupled_priority && refining && batch.len() == 2 {
                let [a, b] = [batch[0], batch[1]];
                (a.from != b.from && a.to != b.to).then_some(Window { from: a.from, to: b.to, gates: b.gates })
            } else { None };
            let mut prefix = route.clone();
            prefix.gates.truncate(gates);
            prefix.split_limit = prefix.split_limit.filter(|limit| limit.gate <= gates);
            let mut parent_times = Vec::new();
            let mut selective_parent = None;
            if !linked && !finishes.is_empty() {
                let order: Vec<_> = (0..finishes.len()).collect();
                let mut ids = if physical {
                    diversify(&order, order.iter().take(SURVIVORS).copied().collect(), PHYSICAL_PARENTS, separation,
                        |i| finishes[i].exits.get(exit_gate).copied())
                } else { order };
                if rank_tracking {
                    let pace = (0..finishes.len()).min_by(|&a, &b| {
                        aggressive::compare_flying_times(&finishes[a].times, &finishes[b].times)
                    });
                    let parents = ids.len().min(SURVIVORS);
                    if parents > 1 && let Some(pace) = pace
                        && let Some(later) = ids.iter().position(|&i| i == pace).filter(|&i| i >= parents)
                    {
                        ids.swap(parents - 1, later);
                    }
                    retain_challenger(&mut ids[..parents], pace);
                }
                frontier = ids.iter().map(|&i| finishes[i].policy.clone()).collect();
                if coupled_priority || linked_full_throttle || speed_brake_release {
                    parent_times = ids.iter().map(|&i| finishes[i].times.clone()).collect();
                }
                if selective_shape_slot && frontier.len() >= SURVIVORS {
                    let ordinary = &frontier[..SURVIVORS];
                    let ranges: Vec<_> = batch.iter().map(|span| stations.partition_point(|&s| s < span.from)
                        ..stations.partition_point(|&s| s <= span.to)).collect();
                    selective_parent = queue.as_ref().map_or_else(
                        || work.shape_archive.selective_parent(ordinary, &ranges),
                        |queue| queue.selective_parent(ordinary, &ranges));
                } else if protected_slot && !selective_shape_slot {
                    let parent = queue.as_ref().map_or_else(|| work.shape_archive.parent(), |queue| queue.shape_parent());
                    if let Some((policy, times)) = parent {
                        let existing_slot = frontier.iter().position(|existing| joint_shape::same_policy(existing, &policy));
                        if existing_slot.is_none_or(|slot| slot >= SURVIVORS) {
                            if let Some(slot) = existing_slot {
                                frontier.remove(slot);
                                if !parent_times.is_empty() { parent_times.remove(slot); }
                            }
                            let slot = (SURVIVORS - 1).min(frontier.len());
                            frontier.insert(slot, policy);
                            if !parent_times.is_empty() { parent_times.insert(slot, times); }
                            work.shape_parent_slots += 1;
                        }
                    }
                }
            }
            if linked && retry { frontier.append(&mut alternate_prefixes); }
            let mut field = if linked || seeking_finish { frontier.clone() } else { Vec::new() };
            let inherited = field.len();
            let mut observation = observer.as_ref().map(|_| Vec::new());
            let mut parent_rollout = None;
            let mut compound_ids = Vec::new();
            let mut carried_ids = Vec::new();
            let mut singles = Vec::new();
            let mut throttle_trials = Vec::new();
            let mut brake_trials = Vec::new();
            let mut selective_trials = Vec::new();
            let parent_limit = if physical && (linked_span.is_some() || linked && retry) {
                PHYSICAL_PARENTS
            } else { SURVIVORS };
            let parent_count = parent_limit.min(frontier.len());
            work.peak_parents = work.peak_parents.max(parent_count);
            let selective_times_index = parent_times.len();
            if !parent_times.is_empty() && let Some(parent) = &selective_parent {
                parent_times.push(parent.times.clone());
            }
            for (parent_index, parent) in frontier.iter().take(parent_count).enumerate() {
                let selective = selective_parent.as_ref().filter(|_| parent_index == SURVIVORS - 1);
                let sampled = if selective.is_some_and(|parent| parent.joins.iter().all(Option::is_some)) {
                    None
                } else {
                    Some(replay(self, &prefix, parent, &releases[0], start, true, &mut work)?)
                };
                let alternative = selective.map(|trial|
                    replay(self, &prefix, &trial.policy, &releases[0], start, true, &mut work)).transpose()?;
                work.shape_parent_slots += usize::from(selective.is_some());
                let clock = Instant::now();
                for (offset, &single) in batch.iter().enumerate() {
                    let compound = linked_span.filter(|_| parent_index >= SURVIVORS);
                    if compound.is_some() && offset != 0 { continue; }
                    let span = compound.unwrap_or(single);
                    let replacement = selective.and_then(|trial| trial.joins[offset].map(|gate| (trial, gate)));
                    let (parent, trace, score_index) = if let Some((trial, gate)) = replacement {
                        work.selective_windows += 1;
                        work.selective_windows_other_reference += usize::from(trial.used_other_reference);
                        work.selective_joins.push(gate);
                        (&trial.policy, alternative.as_ref().and_then(|row| row.trace.as_deref()).unwrap_or_default(),
                         selective_times_index)
                    } else {
                        (parent, sampled.as_ref().and_then(|row| row.trace.as_deref()).unwrap_or_default(), parent_index)
                    };
                    let breaks = problem.control_breaks(&parent.track, span);
                    let clusters = KNOTS - 2;
                    let cluster = (parent_index + offset + wave) % clusters;
                    let turn = (2 * wave + offset) * CONTROL_PROFILES;
                    let scale = if retry { 0.9 } else if linked || seeking_finish || wave % 2 == 0 { 0.65 } else { 0.36 };
                    let trials = if compound.is_some() { 2 }
                        else if seeking_finish && parent_index < SURVIVORS { CONTROL_PROFILES * clusters }
                        else { CONTROL_PROFILES };
                    for slot in 0..trials {
                        let id = if seeking_finish && parent_index >= SURVIVORS {
                            let id = supplemental_trial;
                            supplemental_trial += 1;
                            id
                        } else if seeking_finish {
                            let id = feasibility_trial;
                            feasibility_trial += 1;
                            id
                        } else {
                            let profile = if compound.is_some() { (slot + parent_index * trials + wave) % CONTROL_PROFILES }
                                else { slot };
                            (turn + profile) * clusters + cluster
                        };
                        let trial = problem.propose_span(parent, trace, span, &breaks, id, scale, compound.is_some(), None);
                        if valid_route_edits(&trial.actions, (ribbon.road.len() - 1) as f32, route.shift_model.gear_count, route.max_ticks) {
                            if problem.control_mode == ControlMode::Independent {
                                problem.record_control_coverage(&mut work.controls, &trial, span, id);
                            }
                            if compound.is_some() { compound_ids.push(field.len()); }
                            if coupled_priority && refining {
                                singles.push(SingleTrial { id: field.len(), window: span, parent: score_index,
                                    profile: id / clusters % CONTROL_PROFILES });
                            }
                            if replacement.is_some() { selective_trials.push(field.len()); }
                            field.push(trial);
                        }
                    }
                    if (linked_full_throttle || speed_brake_release) && refining
                        && let Some(run) = strongest_brake_episode(trace, single)
                    {
                        let id = turn * clusters + cluster;
                        let [begin, end] = [run[0].command_phase, run[run.len() - 1].command_phase];
                        let throttle = linked_full_throttle.then_some(RouteEdit(begin, end, 1., 0., false, 0., 0., 0., None, None));
                        let brake = |fraction| speed_brake_release.then(|| speed_brake_edit(run, fraction)).flatten();
                        for edit in [throttle, brake(0.5), brake(0.75)].into_iter().flatten() {
                            let trial = problem.propose_span(parent, trace, single, &breaks, id, scale, true, Some(edit));
                            let moved = |from: usize, to: usize| {
                                (from..to).any(|i| trial.track.road[i][..2] != parent.track.road[i][..2])
                            };
                            if moved(single.from, begin.ceil() as usize) && moved(end.ceil() as usize, single.to)
                                && valid_route_edits(&trial.actions, (ribbon.road.len() - 1) as f32,
                                                     route.shift_model.gear_count, route.max_ticks)
                            {
                                let trials = if edit.9.is_some() { &mut brake_trials } else { &mut throttle_trials };
                                trials.push((field.len(), score_index));
                                if replacement.is_some() { selective_trials.push(field.len()); }
                                field.push(trial);
                            }
                        }
                    }
                }
                work.generation_s += clock.elapsed().as_secs_f64();
                if observation.is_some() && parent_rollout.is_none() { parent_rollout = sampled; }
            }
            let mut from_improvement = 0;
            if coupled_priority && refining {
                for (parent_index, parent) in carried.iter().enumerate() {
                    let sampled = replay(self, &route, &parent.policy, &releases[0], start, true, &mut work)?;
                    let trace = sampled.trace.as_deref().unwrap_or_default();
                    let clock = Instant::now();
                    let breaks = problem.control_breaks(&parent.policy.track, window);
                    let clusters = KNOTS - 2;
                    let known = parent.profile;
                    let other = (known + 1 + (wave + parent_index) % (CONTROL_PROFILES - 1)) % CONTROL_PROFILES;
                    // Retain the measured approach before the overlap, then replan the overlap and entire exit.
                    for (profile, scale) in [(known, 0.30), (other, 0.55)] {
                        let id = (2 * wave * CONTROL_PROFILES + profile) * clusters + (parent_index + wave) % clusters;
                        let trial = problem.propose_span(&parent.policy, trace, window, &breaks, id, scale, true, None);
                        if !valid_route_edits(&trial.actions, (ribbon.road.len() - 1) as f32, route.shift_model.gear_count,
                            route.max_ticks) { continue; }
                        if problem.control_mode == ControlMode::Independent {
                            problem.record_control_coverage(&mut work.controls, &trial, window, id);
                        }
                        compound_ids.push(field.len());
                        carried_ids.push((field.len(), parent_index));
                        from_improvement += usize::from(parent.improved);
                        field.push(trial);
                    }
                    work.generation_s += clock.elapsed().as_secs_f64();
                }
            }
            work.generated += field.len() - inherited;
            if !dispatch.admits(fraction) { break; }
            if field.is_empty() { break; }
            work.linked_proposals += compound_ids.len();
            work.linked_from_improvement += from_improvement;
            work.full_throttle_proposals += throttle_trials.len();
            work.speed_brake_proposals += brake_trials.len();
            let launched = Instant::now();
            let scores = screen_releases(&mut gpu, &field, &prefix.gates, start, full.then_some(release_count),
                &mut work, observation.as_mut())?;
            dispatch.record(fraction, launched.elapsed());
            let nominal: Vec<_> = scores.iter().step_by(if full { release_count } else { 1 }).copied().collect();
            let prefer_entry = start.is_some_and(|gate| gates > gate && gates <= gate + 5);
            let mut order = rank(&nominal, prefer_entry);
            // Incomplete prefixes need pace to reach the next linked exit.
            // Give the most precise prefix its own continuation slot.
            let fidelity_parent = if rank_tracking && (linked || seeking_finish) && !prefer_entry {
                let fidelity = order.first().map(|row| row.0);
                order.sort_by(|a, b| a.1.time.total_cmp(&b.1.time).then(a.0.cmp(&b.0)));
                fidelity
            } else { None };
            if full {
                work.complete_fields += 1;
                work.first_complete_field_s.get_or_insert_with(|| began.elapsed().as_secs_f64());
                let ranked = rank_finishes(&scores, release_count);
                work.selective_cuda_eligible += ranked.iter().filter(|row| selective_trials.binary_search(&row.id).is_ok()).count();
                work.linked_cuda_eligible += ranked.iter().filter(|row| compound_ids.binary_search(&row.id).is_ok()).count();
                for row in &ranked {
                    if let Ok(index) = throttle_trials.binary_search_by_key(&row.id, |&(id, _)| id) {
                        work.full_throttle_cuda_eligible += 1;
                        let parent = &parent_times[throttle_trials[index].1];
                        work.full_throttle_faster_on_every_release += usize::from(
                            row.times.iter().zip(parent).all(|(trial, original)| trial < original));
                    }
                    if let Ok(index) = brake_trials.binary_search_by_key(&row.id, |&(id, _)| id) {
                        work.speed_brake_cuda_eligible += 1;
                        let parent = &parent_times[brake_trials[index].1];
                        work.speed_brake_faster_on_every_release += usize::from(
                            row.times.iter().zip(parent).all(|(trial, original)| trial < original));
                    }
                    if let Ok(index) = carried_ids.binary_search_by_key(&row.id, |&(id, _)| id) {
                        let origin = &carried[carried_ids[index].1];
                        work.linked_improved_parent += usize::from(aggressive::compare_flying_times(&row.times, &origin.times).is_lt());
                    }
                }
                if coupled_priority && refining {
                    carried = route_windows.get(batch_end).map_or_else(Vec::new, |&next| {
                        coupled_parents(&field, &ranked, &singles, &parent_times, gpu.gate_exits(), stations, next, separation)
                    });
                }
                if ranked.iter().any(|row| row.id >= inherited) {
                    work.first_matched_proposal_s.get_or_insert_with(|| began.elapsed().as_secs_f64());
                }
                let nominees = shape_frontier.then(|| joint_shape::nominate(&field, &ranked, stations, start)).unwrap_or_default();
                remember_finishes(&mut finishes, &field, ranked, gpu.gate_exits(), count, exit_gate, separation);
                evidence.scores(&scores, release_count, began)?;
                submit_finishes(self, &route, &field, releases, &scores, start, &mut best, deadline, &mut work, queue.as_ref(), &nominees)?;
            }
            if (linked || seeking_finish) && !order.is_empty() {
                let mut ids = survivors(&order, separation);
                retain_challenger(&mut ids, fidelity_parent);
                if linked && gpu.captures_gate_exits() {
                    let ranked: Vec<_> = order.iter().map(|(i, _)| *i).collect();
                    let mut alternatives = diversify(&ranked, ids.clone(), PHYSICAL_PARENTS, separation,
                        |i| gpu.gate_exits().get(i * gates + gates - 1).copied());
                    alternate_prefixes = alternatives.split_off(ids.len()).into_iter().map(|i| field[i].clone()).collect();
                }
                frontier = ids.into_iter().map(|i| field[i].clone()).collect();
            }
            if let Some(queue) = &queue { queue.update_best(&mut best); }
            evidence.incumbent(&best, began, route.shift_model.gear_unlock_ticks)?;
            if let (Some(observer), Some(raw)) = (&mut observer, observation)
                && observer.due() {
                let mut record = joint_observer::statistics(&work, &best, queue.as_ref(), began);
                let phase = if linked { Phase::Linked } else { Phase::Refine };
                let parent_trace = parent_rollout.as_ref().and_then(|rollout| joint_observer::trace(rollout, gates));
                joint_observer::show_field(&mut record, phase, work.matched_control_fields + wave,
                    gates, batch, &field, &nominal, &raw, parent_trace);
                observer.publish(record);
            }
            let spans = batch.iter().map(|w| [w.from, w.to]).collect();
            let legal = order.len();
            let leading = order.first().map(|(_, score)| score.time);
            eprintln!("Joint wave {wave}, stations {spans:?}, {gates} gates: {legal} legal, best {leading:?}");
            windows.push(WindowReport { gates, spans, valid: legal, best_s: leading });
            wave += 1;
            if linked && order.is_empty() && (!retry || problem.physical_pedals && seeking_finish) {
                retry = true;
                continue;
            }
            if linked && (full || (order.is_empty() && !finishes.is_empty())) {
                linked = false;
                window_index = 0;
            } else {
                window_index = if !linked && batch_end == route_windows.len() { 0 } else { batch_end };
            }
            retry = false;
        }
        Ok(())
        })();
        if let Some(queue) = &queue { queue.close(run.is_ok()); }
        for thread in threads { thread.join().map_err(|_| "joint confirmation worker panicked")??; }
        run?;
        if let Some(queue) = &queue { queue.finish(&mut best, &mut work); }
        if let Some(observer) = &mut observer {
            let mut record = joint_observer::statistics(&work, &best, None, began);
            record.target_gates = count;
            record.rust_pending = Some(work.confirmation_unfinished);
            observer.finish(record, best.is_some());
        }
        evidence.incumbent(&best, began, route.shift_model.gear_unlock_ticks)?;
        if rank_tracking { evidence.finish_frontier(&work.finish_archive)?; }
        if shape_frontier { evidence.shape_finalists(&work.shape_archive, route.shift_model.gear_unlock_ticks)?; }
        let search_s = began.elapsed().as_secs_f64();
        if let Some(witness) = &work.parity {
            evidence.parity(self, &mut gpu, &route, releases, start, witness)?;
        }
        let Some((policy, times, score)) = best else {
            return Err("joint search did not qualify a complete route in the budget".into());
        };
        let allowed = self.road_material_mask.unwrap_or(1 << 1);
        let control_intervals = policy.actions.len();
        Ok(JointSearchReport { road: policy.track.road, edges: policy.track.edges, plan: policy.actions,
            times_s: times, gpu_time_s: score.time, worst_rust_tracking: score.tracking, seed_gpu_time_s, search_s,
            preview_tracking: self.preview_tracking, launch: None, gear_unlock_ticks: route.shift_model.gear_unlock_ticks,
            longitudinal: route.shift_model.longitudinal,
            profiles_tested: seeds.len() + work.feasibility_seeds, control_intervals,
            control_mode: problem.control_mode, straight_spans: problem.straights,
            road_materials: (0..64).filter(|&bit| allowed & (1 << bit) != 0).collect(),
            entry_kmh: start.map(|_| score.entry * 3.6), work, windows })
        })
    }
}

#[cfg(test)]
#[test]
fn finishing_rank_uses_worst_release_error_without_giving_up_pace() {
    let score = |time, peak_m, rms_m| Some(Score { time, entry: 20., exit_xz: [0.; 2],
        tracking: Some(TrackingScore { peak_m, rms_m }) });
    let scores = [score(8., 0.1, 0.05), score(8., 2., 0.4),
        score(9., 1., 0.2), score(9., 1., 0.2), score(20., 0.9, 0.19), score(20., 0.9, 0.19)];
    let ranked = rank_finishes(&scores, 2);
    assert_eq!(ranked.iter().map(|row| row.id).collect::<Vec<_>>(), [1, 0, 2]);
    assert!(!dominates_finish(ranked[1].tracking, 16., ranked[0].tracking, 18.));
    assert!(dominates_finish(ranked[0].tracking, 18., ranked[1].tracking, 20.));
    let mut retained = [ranked[0].id, ranked[2].id];
    retain_challenger(&mut retained, Some(0));
    assert_eq!(retained, [1, 0]);
}

#[cfg(test)]
#[test]
fn capped_pace_only_breaks_ties_within_the_same_guide_family() {
    let policy = |z, speed| Policy {
        track: Track { road: vec![[0., 0., 0., 1., speed], [1., z, 0., 1., speed],
                                  [2., 0., 0., 1., speed], [3., 0., 0., 1., speed]],
            edges: vec![[-2., 2.]; 4], wheels: [[0.; 2]; WHEELS],
            offset: 0., speed_offset: 0., shift_offset: 0., finish_index: Some(3) },
        actions: Vec::new(),
    };
    let field = [policy(0., 20.), policy(0., 25.), policy(1., 15.)];
    let ranked = [(1, 45.), (0, 60.), (2, 70.)]
        .map(|(id, time)| FinishScore { id, times: vec![time], tracking: None, balance: 0. });
    let families = matched_control_families(&field, &ranked);
    assert_eq!(families.len(), 2);
    assert_eq!(families[0].report.initial_times_s, [45.]);
    assert_eq!(families[1].report.initial_times_s, [70.]);
    assert_eq!(families[1].parent.track.road[1][1], 1.);
    let spans = matched_control_spans(&[
        Window { from: 0, to: 1, gates: 1 },
        Window { from: 0, to: 2, gates: 2 },
        Window { from: 2, to: 3, gates: 3 },
    ], &families);
    assert_eq!(spans.len(), 1);
    assert_eq!(spans[0].to, 2);
}

#[cfg(test)]
#[test]
fn beam_preserves_a_distinct_physical_exit() {
    let outcome = |time, x| Some(Score { time, entry: 12., exit_xz: [x, 0.], tracking: None });
    let scored = [outcome(1., 0.), outcome(1.1, 0.02), outcome(1.2, 0.04), outcome(1.3, 0.8)];
    assert_eq!(survivors(&rank(&scored, false), 0.5), [0, 3, 1]);
}

#[cfg(test)]
#[test]
fn equal_exit_positions_can_lead_to_different_continuations() {
    let steady = GateExit { forward: [1., 0.], velocity: [23., 0.], gear: 3, ..GateExit::default() };
    let almost_identical = GateExit { velocity: [23.01, 0.], ..steady };
    let sliding = GateExit { velocity: [23., 4.], ..steady };
    let turning = GateExit { yaw_rate: 0.5, ..steady };
    let slower_gear = GateExit { gear: 2, ..steady };
    let mut exits = vec![steady, almost_identical];
    exits.extend([almost_identical; 24]);
    exits.extend([sliding, turning, slower_gear]);
    let order: Vec<_> = (0..exits.len()).collect();
    assert_eq!(diversify(&order, vec![0], 4, 0.5, |i| exits.get(i).copied()), [0, 26, 27, 28]);
}

#[cfg(test)]
#[test]
fn coupled_shortlist_prefers_a_matched_gain_that_reaches_the_next_window() {
    let policy = Policy { track: Track { road: Vec::new(), edges: Vec::new(), wheels: [[0.; 2]; WHEELS],
        offset: 0., speed_offset: 0., shift_offset: 0., finish_index: None }, actions: Vec::new() };
    let useful = Window { from: 0, to: 25, gates: 2 };
    let next = Window { from: 15, to: 40, gates: 3 };
    let singles = [
        SingleTrial { id: 0, window: useful, parent: 0, profile: 1 },
        SingleTrial { id: 1, window: Window { to: 14, ..useful }, parent: 1, profile: 2 },
        SingleTrial { id: 2, window: useful, parent: 1, profile: 3 },
        SingleTrial { id: 3, window: useful, parent: 1, profile: 4 },
    ];
    let ranked = [FinishScore { id: 1, times: vec![8., 8.], tracking: None, balance: 0. },
        FinishScore { id: 0, times: vec![9., 9.], tracking: None, balance: 0. },
        FinishScore { id: 2, times: vec![10., 10.], tracking: None, balance: 0. }];
    let selected = coupled_parents(&[policy.clone(), policy.clone(), policy.clone(), policy], &ranked, &singles,
        &[vec![8., 8.], vec![11., 11.]], &[], &[10, 20, 35], next, 0.5);
    let choices: Vec<_> = selected.iter().map(|row| (row.profile, row.improved)).collect();
    assert_eq!(choices, [(3, true), (1, false)]);
}

#[cfg(test)]
#[test]
fn finish_ranking_keeps_winners_beyond_the_nominal_cutoffs() {
    let score = |time| Some(Score { time, entry: 12., exit_xz: [0., 0.], tracking: None });
    let mut scores = Vec::new();
    for i in 0..6 {
        scores.extend([score(80. + f64::from(i) * 0.01), score(81.25)]);
    }
    scores.extend([score(80.2), score(80.2)]);
    scores.extend([score(79.9), None]);
    // Same total as policy 6; its slower finish loses the tie.
    scores.extend([score(80.), score(80.4)]);
    let nominal: Vec<_> = scores.iter().step_by(2).copied().collect();
    assert!(rank(&nominal, false).iter().take(6).all(|(id, _)| *id != 6));
    assert!(scores[12].unwrap().time > scores[0].unwrap().time + 0.1);
    let ranked = rank_finishes(&scores, 2);
    assert_eq!(ranked[0].id, 6);
    assert_eq!(ranked[1].id, 8);
    assert!(ranked.iter().all(|row| row.id != 7));
}

#[cfg(test)]
#[test]
fn straight_chord_can_change_lanes_and_cannot_cross_the_wheel_corridor() {
    let road = [0., 20., 40., 60.].map(|x| [x, 0., 0., 1., 1.]);
    let bounds = [[-3., 3.]; 4];
    let offsets = chord_offsets(&road, &bounds, [0., -3.], [60., 3.]).unwrap();
    assert_eq!(offsets, [-3., -1., 1., 3.]);
    let mut obstructed = bounds;
    obstructed[1] = [0., 3.];
    assert!(chord_offsets(&road, &obstructed, [0., -3.], [60., 3.]).is_none());
}

#[cfg(test)]
#[test]
fn varying_cross_section_width_preserves_reference_geometry_and_gate_visits() {
    let metres: Vec<_> = (0..100).map(f64::from).collect();
    let reference: Vec<_> = metres.iter().map(|&x| [x, 0., 0., -1., 1.]).collect();
    let mut ribbon = FlyingRibbon {
        road: reference.iter().map(|&[x, _, nx, nz, speed]| {
            [x, if (30. ..=50.).contains(&x) { 4. } else { 0. }, nx, nz, speed]
        }).collect(),
        edges: metres.iter().map(|&x| [-5., if (30. ..=50.).contains(&x) { 6. } else { 5. }]).collect(),
        surface: vec![[2., 0.125]; metres.len()],
        wheels: [[0.; 2]; WHEELS],
        incumbent_offsets: None,
    };
    let gate = Gate::sector([40.5, 4., 0., -1., 1.], [-1., 1.]);
    assert_eq!(gate_stations(&ribbon.road, std::slice::from_ref(&gate)).unwrap(), [41]);
    use_survey_reference(&mut ribbon, &reference).unwrap();
    assert!(gate_stations(&ribbon.road, &[gate]).is_err());
    assert_eq!(ribbon.road, reference);
    assert_eq!(ribbon.edges[40].map(|edge| -edge), [9., -2.]);
    assert_eq!(ribbon.edges[40].map(|edge| ribbon.surface[40][0] + edge * ribbon.surface[40][1]),
        [1.375, 2.75]);
    assert_eq!(straight_spans(&ribbon.road, &metres, None), [[8, 91]]);
    assert!(chord_offsets(&ribbon.road, &ribbon.edges, [0., 0.], [99., 0.]).is_some());
}

#[cfg(test)]
#[test]
fn throttle_trial_uses_a_brake_episode_with_a_complete_approach_and_exit() {
    let trace = [0.8, 0.8, 0., 0.2, 0.2, 0., 0.4, 0.4, 0., 0.8, 0.8].map(|brake_command| {
        RouteTrace { brake_command, ..RouteTrace::default() }
    });
    let trace = std::array::from_fn::<_, 11, _>(|i| RouteTrace {
        command_phase: i as f32, brake_command: trace[i].brake_command, ..RouteTrace::default()
    });
    let episode = strongest_brake_episode(&trace, Window { from: 1, to: 10, gates: 2 }).unwrap();
    assert_eq!(episode.iter().map(|row| row.command_phase).collect::<Vec<_>>(), [6., 7.]);
    assert!(strongest_brake_episode(&trace, Window { from: 6, to: 8, gates: 2 }).is_none());
}

#[cfg(test)]
#[test]
fn independent_commands_cover_full_throttle_and_preserve_the_observed_tick() {
    let sample = RouteTrace {
        command_phase: 2., gas_command: 1., gear: 2, selected_gear: 2, ..RouteTrace::default()
    };
    let knot = Knot { offset: 0., pedal: 0., brake: 0.5, steer: 0.1, onset: 0.1, release: 0.8 };
    let mut gears = [false; 5];
    let (mut combined, mut steer, mut clutch, mut parking, mut timed) = (false, false, false, false, false);
    for sequence in 0..256 {
        let profile = ControlMode::Independent.profile(sequence);
        if matches!(profile, ControlProfile::Coupled | ControlProfile::Feedback) { continue; }
        let change = Perturbation { knots: [knot; KNOTS], demand: [1., 1.], sequence, scale: 0.65,
            tick_origin: 100, linked_span: false, probe: None };
        let cluster = sequence % (KNOTS - 2);
        let commands = (cluster..cluster + 3).map(|k| {
            Problem::independent_edit(4, profile, [1., 3.], &change, k, 14, &sample)
        }).collect::<Vec<_>>();
        assert!(commands.iter().all(|edit| valid_route_edits(&[*edit], 20., 4, 200)));
        assert!(commands.iter().filter(|edit| edit.4).count() <= 1);
        for edit in commands {
            combined |= edit.2 == 1. && edit.3 > 0.;
            steer |= edit.5 != 0.;
            clutch |= edit.6 > 0.;
            parking |= edit.4;
            if let Some(gear) = edit.8 {
                let target = gear.at(114);
                assert!(target > 0);
                gears[usize::from(target)] = true;
                if matches!(gear, GearRequest::Timed { .. }) {
                    assert_eq!(gear.at(113), 0);
                    timed = true;
                }
            }
        }
    }
    assert!(combined && steer && clutch && parking && timed);
    assert!(gears[1..].iter().all(|&covered| covered));
}
