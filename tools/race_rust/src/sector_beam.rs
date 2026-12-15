use super::*;
use super::record_search::pace_search::{coupled_trial, feedback_pace, join_timed_suffix, regenerate_suffix, release_controls, Span};
use crate::fleet_speed::{ColdPace, Drive, LoadedGrip};

const BEAM: usize = 3;

fn flying_approach_station(road: &[[f32; 5]], start: usize, speed: f32, deceleration: f32) -> usize {
    if deceleration <= 0. { return 0; }
    // Include the controller's wheel preview and a full braking approach.
    // Use physical distance because route stations need not be equally spaced.
    let mut remaining = 0.48 * speed + speed * speed / (2. * deceleration);
    let mut station = start;
    while station > 0 && remaining > 0. {
        let a = road[station - 1];
        let b = road[station];
        remaining -= (b[0] - a[0]).hypot(b[1] - a[1]);
        station -= 1;
    }
    station
}

#[derive(Clone, Copy)]
enum Timing {
    Release,
    Flying { start_gate: usize, entry_floor: f64, release_xz: [f32; 2] },
}

impl Timing {
    fn offset(self) -> usize {
        match self { Self::Release => 0, Self::Flying { start_gate, .. } => start_gate + 1 }
    }

    fn time(self, row: &RouteEvaluation, gates: &[crate::route_bound::Gate], margin: Option<f32>) -> Option<f64> {
        let finish = qualifying_time(row, margin)?;
        let Self::Flying { start_gate, entry_floor, .. } = self else { return Some(finish); };
        if gates.len() <= start_gate + 1 { return None; }
        if row.start_crossing_speed_m_s.is_none_or(|speed| speed < entry_floor) { return None; }
        row.start_crossing_s.map(|start| finish - start)
    }

    fn replay(self) -> PolicyReplay<'static> {
        match self {
            Self::Release => PolicyReplay::Full,
            Self::Flying { start_gate, .. } => PolicyReplay::Timed(start_gate),
        }
    }
}

struct SectorOptions {
    windows: Option<[usize; 2]>,
    margin: Option<f32>,
    timing: Timing,
    deadline: Option<Instant>,
    wave: usize,
}

impl SectorOptions {
    fn remaining(&self) -> Option<Duration> {
        self.deadline.map(|deadline| deadline.saturating_duration_since(Instant::now()))
            .or_else(cold_screen::remaining_budget)
    }

    fn has_budget(&self, reserve_ms: u64) -> bool {
        self.deadline.map_or_else(|| cold_screen::has_budget_ms(reserve_ms),
            |deadline| deadline.saturating_duration_since(Instant::now()) >= Duration::from_millis(reserve_ms))
    }
}

#[derive(Clone, Copy, Serialize)]
struct ExitState {
    position: [f32; 2],
    heading: [f32; 2],
    velocity: [f32; 2],
    speed_m_s: f32,
    rpm: f32,
    gear: usize,
    yaw_rate: f32,
}

#[derive(Serialize)]
struct Survivor {
    id: usize,
    parent: usize,
    times_s: Vec<f64>,
    exit: ExitState,
    temperature: Option<f32>,
    source: &'static str,
    #[serde(skip_serializing_if = "Option::is_none")]
    next_gate_times_s: Option<Vec<f64>>,
    #[serde(skip_serializing_if = "Option::is_none")]
    apex: Option<ApexChoice>,
}

#[derive(Clone, Copy, Serialize)]
struct ApexChoice {
    station: f32,
    line_fraction: f32,
    entry_inside: bool,
    exit_inside: bool,
    compact: bool,
    controls: &'static str,
}

#[derive(Serialize)]
struct SectorResult {
    stations: [usize; 2],
    #[serde(skip_serializing_if = "Option::is_none")]
    gates: Option<[usize; 2]>,
    distance_m: f64,
    candidates: usize,
    cpu_ranked: usize,
    cpu_rescreened: usize,
    #[serde(skip_serializing_if = "zero_count")]
    late_gpu_finalists: usize,
    control_candidates: usize,
    #[serde(skip_serializing_if = "zero_count")]
    four_turn_candidates: usize,
    #[serde(skip_serializing_if = "zero_count")]
    refined_candidates: usize,
    #[serde(skip_serializing_if = "zero_count")]
    budget_trimmed_trials: usize,
    #[serde(skip_serializing_if = "Option::is_none")]
    gpu_prefix_screen_s: Option<f64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    cpu_finalist_s: Option<f64>,
    #[serde(skip_serializing_if = "zero_count")]
    next_gate_gpu_rollouts: usize,
    next_gate_cpu_rollouts: usize,
    apex_candidates: usize,
    #[serde(skip_serializing_if = "zero_count")]
    compact_apex_candidates: usize,
    #[serde(skip_serializing_if = "zero_count")]
    compact_apex_qualified_on_cuda: usize,
    apex_qualified_on_cuda: Option<usize>,
    apex_qualified_by_fraction: Option<[usize; 2]>,
    #[serde(skip_serializing_if = "Option::is_none")]
    apex_improvement: Option<Survivor>,
    survivors: Vec<Survivor>,
    later_incomplete_survivors: usize,
    #[serde(skip_serializing_if = "zero_count")]
    continuation_joins: usize,
    #[serde(skip_serializing_if = "zero_count")]
    slower_continuation_joins: usize,
    #[serde(skip_serializing_if = "zero_count")]
    successful_joins: usize,
}

#[derive(Default, Serialize)]
pub(in crate::rollout) struct SectorSearchReport {
    planned_sectors: usize,
    sectors: Vec<SectorResult>,
    winning_branch: Option<usize>,
    baseline_worst_s: f64,
    selected_worst_s: f64,
    #[serde(skip_serializing_if = "Option::is_none")]
    whole_route_clearance_qualified: Option<bool>,
    #[serde(skip_serializing_if = "Option::is_none")]
    draft_through_gate: Option<usize>,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    nominal_draft_times_s: Vec<f64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    full_window_benchmark: Option<FullWindowBenchmark>,
}

#[derive(Serialize)]
struct FullWindowBenchmark {
    releases: usize,
    serial_s: f64,
    parallel_s: f64,
}

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
impl SectorSearchReport {
    pub(in crate::rollout) fn four_turn_candidate_count(&self) -> usize {
        self.sectors.iter().map(|row| row.four_turn_candidates).sum()
    }

    pub(in crate::rollout) fn continuation_join_counts(&self) -> (usize, usize) {
        self.sectors.iter().fold((0, 0), |(tried, qualified), row| {
            (tried + row.continuation_joins, qualified + row.successful_joins)
        })
    }
}

#[derive(Clone)]
struct Branch {
    id: usize,
    track: Track,
    plan: Vec<RouteEdit>,
}

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
pub(in crate::rollout) struct CircuitTrial {
    pub(in crate::rollout) track: Track,
    pub(in crate::rollout) plan: Vec<RouteEdit>,
    pub(in crate::rollout) changed: Option<[f32; 2]>,
}

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
impl CircuitTrial {
    pub(in crate::rollout) fn combine<'a>(trials: impl Iterator<Item = &'a Self>, base: (&Track, &[RouteEdit])) -> Option<Self> {
        let mut changes: Vec<_> = trials.map(|trial| Some((trial.changed?, trial))).collect::<Option<_>>()?;
        changes.sort_by(|a, b| a.0[0].total_cmp(&b.0[0]));
        if changes.len() < 2 || changes.windows(2).any(|pair| pair[0].0[1].ceil() >= pair[1].0[0].floor()) {
            return None;
        }
        let mut track = base.0.clone();
        let mut plan = base.1.to_vec();
        for ([from, to], trial) in changes {
            let range = from.floor() as usize..=to.ceil() as usize;
            track.road[range.clone()].copy_from_slice(&trial.track.road[range.clone()]);
            track.edges[range.clone()].copy_from_slice(&trial.track.edges[range]);
            let inside = release_controls(&release_controls(&trial.plan, 0., from), to, f32::INFINITY);
            plan = overlay_route(&release_controls(&plan, from, to), &inside);
        }
        Some(Self { track, plan, changed: None })
    }
}

fn zero_count(count: &usize) -> bool { *count == 0 }

pub(super) struct Stage {
    pub(super) start: usize,
    pub(super) end: usize,
    pub(super) corners: Vec<Sector>,
}

pub(super) fn partition(mut corners: Vec<Sector>, corridor: &Corridor, finish: usize, gap_m: f64) -> (Vec<Stage>, Vec<f64>) {
    let mut distances = vec![0.];
    for pair in corridor.sections[..=finish].windows(2) {
        let ds = (pair[1][0] - pair[0][0]).hypot(pair[1][1] - pair[0][1]);
        distances.push(distances.last().unwrap() + ds);
    }
    corners.sort_by(|a, b| a.turn[0].total_cmp(&b.turn[0]));
    let mut groups: Vec<Vec<Sector>> = Vec::new();
    let mut last_exit = 0;
    for turn in corners {
        let entry = turn.turn[0].floor() as usize;
        let exit = turn.apex_knots[3].ceil() as usize;
        if groups.is_empty() || distances[entry] - distances[last_exit] >= gap_m {
            groups.push(Vec::new());
        }
        groups.last_mut().unwrap().push(turn);
        last_exit = last_exit.max(exit);
    }
    let mut boundaries = vec![0];
    for adjacent in groups.windows(2) {
        let from = adjacent[0].iter().map(|c| c.apex_knots[3].ceil() as usize).max().unwrap();
        let to = adjacent[1][0].turn[0].floor() as usize;
        let middle = (distances[from] + distances[to]) * 0.5;
        let curvature = |i: usize| {
            let a = corridor.sections[i.saturating_sub(3)];
            let b = corridor.sections[(i + 3).min(finish)];
            (a[2] * b[3] - a[3] * b[2]).abs() + (distances[i] - middle).abs() * 0.015
        };
        if let Some(i) = (from + 1..to).filter(|&i| {
            distances[i] - distances[from] >= 7. && distances[to] - distances[i] >= 7.
        }).min_by(|&a, &b| curvature(a).total_cmp(&curvature(b))) {
            boundaries.push(i);
        }
    }
    boundaries.push(finish);
    let stages = boundaries.windows(2).map(|b| Stage {
        start: b[0], end: b[1],
        corners: groups.iter().flatten().copied()
            .filter(|c| c.turn[0] >= b[0] as f32 && c.turn[0] < b[1] as f32).collect(),
    }).collect();
    (stages, distances)
}

pub(super) fn clip(mut corner: Sector, stage: &Stage) -> Option<Sector> {
    corner.start = corner.start.max(stage.start);
    corner.end = corner.end.min(stage.end);
    if corner.end <= corner.start + 4 { return None; }
    let lo = corner.start as f32;
    let hi = corner.end as f32;
    corner.turn = [corner.turn[0].max(lo), corner.turn[1].min(hi)];
    if corner.turn[0] >= corner.turn[1] { return None; }
    corner.apex_knots[0] = lo;
    corner.apex_knots[4] = hi;
    for i in 1..4 {
        corner.apex_knots[i] = corner.apex_knots[i].clamp(corner.apex_knots[i - 1] + 0.25, hi - (4 - i) as f32 * 0.25);
    }
    Some(corner)
}

fn exit_state(trace: &[RouteTrace]) -> Option<ExitState> {
    let row = trace.last()?;
    Some(ExitState { position: row.position, heading: row.forward, velocity: row.velocity,
        speed_m_s: row.speed, rpm: row.rpm as f32, gear: row.gear, yaw_rate: row.yaw_rate })
}

fn witness(trace: &[RouteTrace], stage: &Stage) -> [[f32; 2]; 7] {
    std::array::from_fn(|i| {
        let phase = stage.start as f32 + (stage.end - stage.start) as f32 * (i + 1) as f32 / 8.;
        trace.iter().find(|row| row.phase >= phase).unwrap_or(trace.last().unwrap()).position
    })
}

fn distinct(a: &[[f32; 2]; 7], b: &[[f32; 2]; 7]) -> bool {
    a.iter().zip(b).any(|(a, b)| (a[0] - b[0]).hypot(a[1] - b[1]) >= 0.35)
}

fn different_exit(a: ExitState, b: ExitState) -> bool {
    (a.speed_m_s - b.speed_m_s).abs() > 0.55 || a.gear != b.gear
        || (a.yaw_rate - b.yaw_rate).abs() > 0.12
        || a.heading[0] * b.heading[0] + a.heading[1] * b.heading[1] < 0.9986
}

fn gate_ranges(count: usize, [width, stride]: [usize; 2]) -> Vec<[usize; 2]> {
    let mut ranges = Vec::new();
    for start in (0..count).step_by(stride) {
        let end = (start + width).min(count);
        ranges.push([start, end]);
        if end == count { break; }
    }
    ranges
}

fn corner_strategy(member: usize, trials: usize) -> (usize, f32) {
    let temperatures = [0.3, 0.55, 0.8, 1.];
    let strategies = STRATEGIES.len();
    if trials < strategies * temperatures.len() {
        let mode = member % strategies;
        (mode, temperatures[(member / strategies + mode) % temperatures.len()])
    } else {
        ((member / temperatures.len()) % strategies, temperatures[member % temperatures.len()])
    }
}

fn apex_positions(knots: [f32; 5]) -> [f32; 3] {
    let [_, entry, incumbent, exit, _] = knots;
    let room = (exit - entry) * 0.22;
    [(incumbent - room).max(entry + 0.25), incumbent, (incumbent + room).min(exit - 0.25)]
}

fn apex_trials(
    parent: &Branch, corridor: &Corridor, corner: Sector, trace: &[RouteTrace], drive: Option<&Drive>,
) -> Vec<(Track, Vec<RouteEdit>, ApexChoice)> {
    let knots = corner.apex_knots;
    let start = corner.start;
    let end = knots[4] as usize;
    if end < start + 8 || knots[3] - knots[1] < 5. { return Vec::new(); }
    let bend = corridor.sections[knots[1] as usize..=knots[3].ceil() as usize].windows(2)
        .map(|pair| pair[0][2] * pair[1][3] - pair[0][3] * pair[1][2]).sum::<f64>();
    if bend.abs() < 0.12 { return Vec::new(); }
    let inside = -bend.signum() as f32;
    let braking = |row: &RouteTrace| row.brake_command > 0.03 && !row.handbrake;
    let main = trace.chunk_by(|a, b| braking(a) == braking(b)).filter(|run| {
        braking(&run[0]) && run[0].command_phase >= knots[0] && run[0].command_phase < knots[2]
            && run.last().unwrap().command_phase > corner.turn[0]
    }).max_by_key(|run| run.len());
    let exit_shift = drive.and_then(|drive| {
        let slow = trace.iter().filter(|row| (knots[1]..=knots[3]).contains(&row.command_phase))
            .min_by(|a, b| a.speed.total_cmp(&b.speed))?;
        let torque = |row: &RouteTrace, gear| drive.wheel_torque(f64::from(row.speed), gear);
        let (gear, pull) = (1..slow.gear).map(|gear| (gear, torque(slow, gear)))
            .max_by(|a, b| a.1.total_cmp(&b.1))?;
        if pull <= (1.08 * torque(slow, slow.gear)).max(0.) { return None; }
        let before = trace.iter().find(|row| row.command_phase >= knots[1]
            && row.command_phase <= slow.command_phase && torque(row, gear) > 0.)?;
        let end = trace.iter().find(|row| row.command_phase > slow.command_phase
            && (torque(row, gear) <= torque(row, gear + 1) || row.command_phase >= knots[3]))
            .map_or(knots[3], |row| row.command_phase.min(knots[3]));
        (end > before.command_phase + 1.).then_some((before.command_phase, end, gear as u8))
    });
    let mut trials = Vec::new();
    for destination in apex_positions(knots) {
        let target_knots = [knots[0], knots[1], destination, knots[3], knots[4]];
        for entry_inside in [false, true] {
            for exit_inside in [false, true] {
                let side = |inside_side| if inside_side { inside } else { -inside };
                let mut target = parent.track.clone();
                corridor.solve(&mut target, start..=end, target_knots,
                    [0.55 * side(entry_inside), 0.65 * inside, 0.55 * side(exit_inside)], 0.3);
                for (line_fraction, compact) in [(0.30, false), (1., false), (1., true)] {
                    let mut track = target.clone();
                    if compact {
                        if destination != knots[2] || entry_inside || exit_inside { continue; }
                        corridor.solve_preferences(&mut track, start..=end, target_knots,
                            [0., -0.55 * inside, 0.65 * inside, -0.55 * inside, 0.], 0.3, 0.65, 4.);
                        let length = |track: &Track| track.road[start..=end].windows(2)
                            .map(|pair| (pair[1][0] - pair[0][0]).hypot(pair[1][1] - pair[0][1])).sum::<f32>();
                        if length(&track) + 0.05 >= length(&target) { continue; }
                        corridor.speed(&mut track, start..=end, target_knots, [0.; 3], Some([0.; 2]));
                    }
                    if line_fraction < 1. {
                        for i in start..=end {
                            for axis in 0..2 {
                                let base = parent.track.road[i][axis];
                                track.road[i][axis] = base + line_fraction * (target.road[i][axis] - base);
                                let edge = parent.track.edges[i][axis];
                                track.edges[i][axis] = edge + line_fraction * (target.edges[i][axis] - edge);
                            }
                        }
                    }
                    let apex = knots[2] + line_fraction * (destination - knots[2]);
                    if track.road[knots[2] as usize..end].iter().zip(&parent.track.road[knots[2] as usize..end])
                        .all(|(new, old)| new[..2] == old[..2]) { continue; }
                    let continuation = release_controls(&parent.plan, start as f32, end as f32);
                    let choice = ApexChoice { station: apex, line_fraction, entry_inside, exit_inside, compact, controls: "feedback" };
                    trials.push((track.clone(), continuation.clone(), choice));
                    if line_fraction < 1. && let Some((from, to, gear)) = exit_shift {
                        trials.push((track.clone(), overlay_shift(&continuation, from, to, gear),
                            ApexChoice { controls: "preselect exit gear", ..choice }));
                    }
                    let Some(main) = main else { continue; };
                    let from = main[0].command_phase;
                    let stop = main.last().unwrap().command_phase;
                    let pressure = main.iter().map(|row| row.brake_command).sum::<f32>() / main.len() as f32;
                    let width = stop - from;
                    if width <= 2. || apex <= from + 2. { continue; }
                    let edit = |lo, hi, gas, brake| RouteEdit(lo, hi, gas, brake, false, 0., 0., 0., None, None);
                    for (controls, delay, release_offset, effort, residual) in [
                        ("earlier throttle", 0.03, -0.04, 0.035, 0.13),
                        ("later brake and throttle", 0.12, 0.06, 0.075, 0.19),
                    ] {
                        let begin = (from + delay * width).min(apex - 1.5);
                        let coast_end = (apex + release_offset * width).clamp(begin + 1., knots[4] - 0.25);
                        let main_end = (stop + (apex - corner.apex_knots[2]) * 0.55)
                            .clamp(begin + 0.5, coast_end - 0.25);
                        let actions = [
                            edit((from - 3.).max(knots[0]), begin, 1., 0.),
                            edit(begin, main_end, 0., (pressure + effort).min(1.)),
                            edit(main_end, coast_end, 0., residual),
                            edit(coast_end, knots[4], 1., 0.),
                        ];
                        trials.push((track.clone(), overlay_route(&continuation, &actions), ApexChoice { controls, ..choice }));
                    }
                }
            }
        }
    }
    trials
}

struct SignedBend {
    first: usize,
    last: usize,
    side: f32,
}

fn signed_bends(road: &[[f64; 5]], metres: &[f32], window: [usize; 2]) -> Vec<SignedBend> {
    let mut bends = Vec::<SignedBend>::new();
    for i in window[0]..=window[1] {
        let s = metres[i];
        let before = metres.partition_point(|&d| d <= s - 12.).saturating_sub(1);
        let after = metres.partition_point(|&d| d < s + 12.).min(metres.len() - 1);
        let [_, _, ax, az, _] = road[before];
        let [_, _, bx, bz, _] = road[after];
        let turn = (az * bx - ax * bz).atan2(ax * bx + az * bz);
        if turn.abs() < 0.12 { continue; }
        let side = turn.signum() as f32;
        if let Some(previous) = bends.last_mut().filter(|bend| bend.side == side && s - metres[bend.last] <= 5.) {
            previous.last = i;
        } else {
            bends.push(SignedBend { first: i, last: i, side });
        }
    }
    bends.retain(|bend| metres[bend.last] - metres[bend.first] >= 6.);
    bends
}

fn power_window(trace: &[RouteTrace], caps: &[f64], metres: &[f32], entry: usize, exit: usize,
                drive: &Drive) -> Option<[f32; 2]> {
    let available = |row: &RouteTrace| {
        let station = row.command_phase as usize;
        if station < entry || station >= exit || row.gas_command >= 0.92 { return false; }
        let lookahead = 0.48 * row.speed;
        let preview = metres.partition_point(|&at| at < metres[station] + lookahead).min(exit);
        let speed = f64::from(row.speed);
        let (push, drag) = drive.acceleration(speed * speed);
        let gain = 0.48 * (push - drag);
        gain > 0. && caps[station].min(caps[preview]) > speed + gain + 0.35
    };
    trace.chunk_by(|a, b| available(a) == available(b))
        .filter(|segment| segment.len() >= 12 && available(&segment[0]))
        .max_by_key(|segment| segment.len())
        .map(|segment| [segment[0].command_phase, segment.last().unwrap().command_phase])
        .filter(|[from, to]| to - from > 1.)
}

fn linked_turn_trials(parent: &Branch, corridor: &Corridor, corners: &[Sector], metres: &[f32], window: [usize; 2],
                      trace: &[RouteTrace], braking: f32, pace: &[f32],
                      dynamics: Option<(&Drive, &LoadedGrip)>) -> (Vec<(Track, Vec<RouteEdit>)>, usize) {
    let sign = |turn: [f32; 2]| {
        let a = corridor.sections[turn[0] as usize];
        let b = corridor.sections[turn[1] as usize];
        let heading = a[2] * b[3] - a[3] * b[2];
        if heading.abs() >= 0.12 { -heading.signum() as f32 } else { 0. }
    };
    let mut ordered: Vec<_> = corners.iter().copied().filter(|corner| sign(corner.turn) != 0.).collect();
    ordered.sort_by(|a, b| a.turn[0].total_cmp(&b.turn[0]));
    let profile = |track: &Track| {
        let points: Vec<_> = track.road.iter().map(|row| [f64::from(row[0]), f64::from(row[1])]).collect();
        ColdPace::new(&points)
    };
    let demands = [[0.72, 0.78], [0.86, 0.90]];
    let reference = dynamics.map(|(drive, grip)| {
        let shape = profile(&parent.track);
        let grades = corridor.grades(&parent.track, 0..=parent.track.road.len() - 1);
        demands.map(|demand| shape.loaded_caps(drive, grip, demand, 0.18, &grades))
    });
    let mut trials = Vec::new();
    let mut propose = |track: Track, entry: usize, exit: usize, paired: bool| {
        let before = trials.len();
        let actions = release_controls(&parent.plan, entry as f32, exit as f32);
        let mut base = track.clone();
        let mut continuation = actions.clone();
        regenerate_suffix(&parent.track, &mut base, pace, &parent.plan, &mut continuation);
        trials.push((base, continuation));
        if let Some(((drive, grip), reference)) = dynamics.zip(reference.as_ref()) {
            let shape = profile(&track);
            let grades = corridor.grades(&track, 0..=track.road.len() - 1);
            for (demand, reference) in demands.into_iter().zip(reference).take(if paired { 2 } else { 1 }) {
                let mut candidate = track.clone();
                let caps = shape.loaded_caps(drive, grip, demand, 0.18, &grades);
                let mut changed = false;
                // Keep the measured pace as the anchor. Use the physical effect
                // of the new line to change the approach, apexes and exit together.
                for (i, (&old, &new)) in reference.iter().zip(&caps).enumerate() {
                    let delta = (new - old) as f32;
                    if delta.abs() > 0.05 {
                        candidate.road[i][4] = (pace[i] + delta).max(0.1);
                        changed = true;
                    }
                }
                if changed {
                    let mut continuation = actions.clone();
                    regenerate_suffix(&parent.track, &mut candidate, pace, &parent.plan, &mut continuation);
                    if paired && demand == demands[1]
                        && let Some([from, to]) = power_window(trace, &caps, metres, entry, exit, drive)
                        && candidate.road[from.ceil() as usize..exit].iter().zip(&parent.track.road[from.ceil() as usize..exit])
                            .any(|(new, old)| new[..2] != old[..2])
                    {
                        let action = RouteEdit(from, to, 1., 0., false, 0., 0., 0., None, None);
                        trials.push((candidate.clone(), overlay_route(&continuation, &[action])));
                    }
                    trials.push((candidate, continuation));
                }
            }
        }
        trials.len() - before
    };
    for corner in &ordered {
        let knots = corner.apex_knots;
        let end = knots[4] as usize;
        if end <= corner.start + 8 { continue; }
        let inside = sign(corner.turn);
        for apex in apex_positions(knots) {
            for entry in [-0.72, 0.] {
                let mut track = parent.track.clone();
                corridor.solve_width(&mut track, corner.start..=end,
                    [knots[0], knots[1], apex, knots[3], knots[4]],
                    [entry * inside, 0.98 * inside, -0.48 * inside], 0.95, 1.);
                if track.road[knots[2] as usize..end].iter().zip(&parent.track.road[knots[2] as usize..end])
                    .all(|(new, old)| new[..2] == old[..2]) { continue; }
                propose(track, corner.start, end, false);
            }
        }
    }
    // The speed trace may merge an entire sequence under one braking event.
    // Find each signed bend in the surveyed geometry before linking their apexes.
    let bends = signed_bends(&corridor.sections, metres, window);
    let speed_at = |station| trace.iter().find(|row| row.command_phase >= station as f32).map_or(0., |row| row.speed);
    let station_at = |distance: f32| metres.partition_point(|&s| s < distance).min(window[1]);
    let braking = braking.max(1.);
    let linked = |a: &SignedBend, b: &SignedBend| {
        let speed = speed_at(a.last);
        metres[b.first] - metres[a.last] <= speed * speed / (2. * braking) + speed * 0.5
    };
    let span = |first: &SignedBend, last: &SignedBend| {
        let speed = speed_at(first.first);
        let lead = 0.48 * speed + speed * speed / (4. * braking);
        (station_at(metres[first.first] - lead).max(window[0]).max(1),
            station_at(metres[last.last] + (0.48 * speed_at(last.last)).max(8.)))
    };
    let apex = |bend: &SignedBend| station_at((metres[bend.first] + metres[bend.last]) * 0.5) as f32;
    let outside_setup = |bend: &SignedBend, entry: usize, apex: f32| {
        let last = (apex as usize).saturating_sub(2);
        (last > entry + 2).then(|| {
            station_at(metres[bend.first] - 0.24 * speed_at(bend.first)).clamp(entry + 2, last) as f32
        })
    };
    for pair in bends.windows(2) {
        let [a, b] = [&pair[0], &pair[1]];
        let (entry, exit) = span(a, b);
        let [left, right] = [apex(a), apex(b)];
        if left <= entry as f32 || right >= exit as f32 || left + 3. >= right || exit <= entry + 12
            || !linked(a, b) { continue; }
        let sides = [a.side, b.side];
        for transfer in [-0.35, 0., 0.35] {
            for width in [0.42, 0.78, 0.98] {
                let middle = left + (right - left) * (0.5 + transfer);
                let knots = [entry as f32, left, middle, right, exit as f32];
                let mut track = parent.track.clone();
                corridor.solve_width(&mut track, entry..=exit, knots,
                    [width * sides[0], -0.28 * (sides[0] + sides[1]), width * sides[1]], 0.6, 1.);
                if track.road[entry + 1..exit].iter().zip(&parent.track.road[entry + 1..exit])
                    .all(|(new, old)| new[..2] == old[..2]) { continue; }
                propose(track, entry, exit, true);
                if transfer == 0. && width >= 0.78 && let Some(setup) = outside_setup(a, entry, left) {
                    let mut positioned = parent.track.clone();
                    corridor.solve_preferences(&mut positioned, entry..=exit,
                        [entry as f32, setup, left, middle, right, exit as f32],
                        [0., -width * sides[0], width * sides[0], -0.28 * (sides[0] + sides[1]), width * sides[1], 0.],
                        0.6, 1., 0.);
                    if positioned.road[left as usize..exit].iter().zip(&parent.track.road[left as usize..exit])
                        .any(|(new, old)| new[..2] != old[..2]) {
                        propose(positioned, entry, exit, true);
                    }
                }
            }
        }
    }
    for group in bends.windows(3) {
        let [a, b, c] = [&group[0], &group[1], &group[2]];
        if !linked(a, b) || !linked(b, c) { continue; }
        let (entry, exit) = span(a, c);
        let [first, middle, last] = [apex(a), apex(b), apex(c)];
        if first <= entry as f32 || last >= exit as f32 || exit <= entry + 16
            || middle - first <= 3. || last - middle <= 3. { continue; }
        let room = (middle - first).min(last - middle);
        for (shift, width) in [(0., 0.65), (-0.18, 0.94), (0.18, 0.94)] {
            let mut track = parent.track.clone();
            let knots = [entry as f32, first, middle + shift * room, last, exit as f32];
            corridor.solve_width(&mut track, entry..=exit, knots,
                [width * a.side, width * b.side, width * c.side], 0.6, 1.);
            if track.road[first as usize..exit].iter().zip(&parent.track.road[first as usize..exit])
                .any(|(new, old)| new[..2] != old[..2]) {
                propose(track, entry, exit, true);
            }
            if shift == 0. && let Some(setup) = outside_setup(a, entry, first) {
                let mut positioned = parent.track.clone();
                corridor.solve_preferences(&mut positioned, entry..=exit,
                    [entry as f32, setup, first, middle, last, exit as f32],
                    [0., -0.78 * a.side, width * a.side, width * b.side, width * c.side, 0.],
                    0.6, 1., 0.);
                if positioned.road[first as usize..exit].iter().zip(&parent.track.road[first as usize..exit])
                    .any(|(new, old)| new[..2] != old[..2]) {
                    propose(positioned, entry, exit, true);
                }
            }
        }
    }
    let mut four_turn_candidates = 0;
    for group in bends.windows(4) {
        if !group.windows(2).all(|pair| linked(&pair[0], &pair[1])) { continue; }
        let (entry, exit) = span(&group[0], &group[3]);
        let apexes = [apex(&group[0]), apex(&group[1]), apex(&group[2]), apex(&group[3])];
        let [first, second, third, last] = apexes;
        if first <= entry as f32 || last >= exit as f32 || exit <= entry + 20
            || apexes.windows(2).any(|pair| pair[1] - pair[0] <= 3.) { continue; }
        let Some(setup) = outside_setup(&group[0], entry, first) else { continue; };
        let early_room = (second - first).min(third - second);
        let late_room = (third - second).min(last - third);
        for (shift, width) in [(0., 0.82), (-0.20, 0.98), (0.20, 0.98)] {
            let mut track = parent.track.clone();
            corridor.solve_preferences(&mut track, entry..=exit,
                [entry as f32, setup, first, second + shift * early_room, third - shift * late_room, last, exit as f32],
                [0., -width * group[0].side, width * group[0].side, width * group[1].side,
                    width * group[2].side, width * group[3].side, 0.],
                0.6, 1., 0.);
            if track.road[last.ceil() as usize..exit].iter().zip(&parent.track.road[last.ceil() as usize..exit])
                .any(|(new, old)| new[..2] != old[..2]) {
                four_turn_candidates += propose(track, entry, exit, true);
            }
        }
    }
    (trials, four_turn_candidates)
}

fn qualifying_time(row: &RouteEvaluation, margin: Option<f32>) -> Option<f64> {
    row.time_s.filter(|_| margin.is_none_or(|required| row.wheel_minimum_m
        .is_some_and(|wheels| wheels.into_iter().all(|clearance| clearance >= required))))
}

fn trace_gate_stations(trace: &[RouteTrace], gates: &[crate::route_bound::Gate], mut previous: [f32; 2],
                       finish: usize) -> Vec<usize> {
    let mut stations = Vec::new();
    for sample in trace {
        if let Some(gate) = gates.get(stations.len())
            && gate.crossing(previous, sample.position).is_some() {
            stations.push((sample.phase.round() as usize).min(finish));
        }
        if stations.len() == gates.len() { break; }
        previous = sample.position;
    }
    stations
}

fn window_shortlist(
    scores: &[Option<f64>], lineage: &[(usize, Option<f32>, Option<ApexChoice>)],
    parents: impl Iterator<Item = usize>, group_limit: usize,
) -> Vec<usize> {
    let mut ranked: Vec<_> = scores.iter().enumerate()
        .filter_map(|(id, &score)| score.map(|time| (id, time))).collect();
    ranked.sort_unstable_by(|a, b| a.1.total_cmp(&b.1).then(a.0.cmp(&b.0)));
    let parents: Vec<_> = parents.collect();
    let groups: Vec<Vec<_>> = parents.iter().map(|&parent| ranked.iter().copied().filter(|&(id, _)| {
        lineage[id].0 == parent && lineage[id].2.is_none()
    }).collect()).collect();
    let mut seen = vec![false; scores.len()];
    let mut ids = Vec::new();
    let mut push = |id| {
        if !std::mem::replace(&mut seen[id], true) { ids.push(id); }
    };
    // A prefix of this list must still represent the competing parents.
    for group in &groups {
        if let Some(&(id, _)) = group.first() { push(id); }
    }
    for &(id, _) in ranked.iter().filter(|&&(id, _)| lineage[id].2.is_some()).take(4) { push(id); }
    for parent in parents {
        if let Some(id) = lineage.iter().position(|row| row.0 == parent) { push(id); }
    }
    for band in [None, Some(0.3), Some(0.55), Some(0.8), Some(1.)] {
        for group in &groups {
            for &(id, _) in group.iter().filter(|row| lineage[row.0].1 == band).take(3) { push(id); }
        }
    }
    for rank in 1..group_limit {
        for group in &groups {
            if let Some(&(id, time)) = group.get(rank) {
                let cutoff = group[11.min(group.len() - 1)].1 + 0.10;
                if time <= cutoff { push(id); }
            }
        }
    }
    ids
}

impl Scene {
    fn full_window_times(&mut self, route: &WholeRoute, releases: &[RouteRelease], branch: &Branch,
                         launch: Option<Launch>, options: &SectorOptions, serial: bool) -> Result<Option<Vec<f64>>, &'static str> {
        let margin = options.margin;
        let full_grip = self.side_grip;
        let scales: &[f32] = if margin.is_some() { &[1., 0.99, 0.985] } else { &[1.] };
        let mut nominal = Vec::with_capacity(releases.len());
        for &scale in scales {
            self.side_grip = full_grip * scale;
            let evaluate = |release: &RouteRelease| {
                self.evaluate_policy_replay(route, std::slice::from_ref(&branch.plan), &[launch],
                    None, Some(release), None, Some(&branch.track), options.timing.replay())
                    .map(|rows| options.timing.time(&rows[0], &route.gates, margin))
            };
            let times = if !serial && options.timing.offset() > 0 && releases.len() > 1 {
                std::thread::scope(|scope| {
                    let jobs: Vec<_> = releases.iter().map(|release| {
                        let evaluate = &evaluate;
                        scope.spawn(move || evaluate(release))
                    }).collect();
                    jobs.into_iter().map(|job| job.join().expect("full sector replay worker"))
                        .collect::<Result<Option<Vec<_>>, _>>()
                })
            } else {
                releases.iter().map(evaluate).collect::<Result<Option<Vec<_>>, _>>()
            };
            self.side_grip = full_grip;
            let Some(times) = times? else { return Ok(None); };
            if scale == 1. { nominal = times; }
        }
        Ok(Some(nominal))
    }

    pub(in crate::rollout) fn optimize_sector_beam(
        &mut self, route: &mut WholeRoute, releases: &[RouteRelease], times: Vec<f64>,
        survey: &crate::fleet::ProfileInput, window_options: Option<([usize; 2], f32)>,
        alternate: Option<Track>,
    ) -> Result<(Vec<f64>, SectorSearchReport), &'static str> {
        let (gate_windows, margin) = window_options.map_or((None, None), |(range, margin)| (Some(range), Some(margin)));
        self.optimize_sectors(route, releases, times, Corridor::from_survey(survey, self)?,
            SectorOptions { windows: gate_windows, margin, timing: Timing::Release, deadline: None, wave: 0 },
            alternate.map(|track| (track, Vec::new())),
            |trials, launch, gates, margin| cold_screen::screen_geometry(trials, launch, Some(gates), margin))
    }

    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    pub(in crate::rollout) fn flying_approach_trials(
        &self, ribbon: &FlyingRibbon, base: (&Track, &[RouteEdit]), trace: &[RouteTrace],
        distances: &[f64], window: [usize; 2], braking: f64, drive: &Drive,
    ) -> Result<Vec<(Track, Vec<RouteEdit>)>, &'static str> {
        if window[1] <= window[0] + 16 { return Ok(Vec::new()); }
        let corridor = Corridor::from_ribbon(&ribbon.road, ribbon.edges.clone(), &ribbon.wheels, &ribbon.surface, self)?;
        let stage = Stage { start: window[0], end: window[1], corners: Vec::new() };
        let corners: Vec<_> = Sector::find(trace, &corridor, ribbon.road.len() - 1).into_iter()
            .filter_map(|corner| clip(corner, &stage)).collect();
        let parent = Branch { id: 0, track: base.0.clone(), plan: base.1.to_vec() };
        let pace = feedback_pace(trace, &parent.track.road, &parent.plan);
        let metres: Vec<_> = distances.iter().map(|&value| value as f32).collect();
        let grip = self.loaded_pace_grip();
        Ok(linked_turn_trials(&parent, &corridor, &corners, &metres, window, trace,
            braking as f32, &pace, Some((drive, &grip))).0)
    }

    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    pub(in crate::rollout) fn flying_circuit_trials(
        &self, ribbon: &FlyingRibbon, base: (&Track, &[RouteEdit]), trace: &[RouteTrace],
        distances: &[f64], timed_start: f32, braking: f64,
    ) -> Result<Vec<CircuitTrial>, &'static str> {
        let corridor = Corridor::from_ribbon(&ribbon.road, ribbon.edges.clone(), &ribbon.wheels, &ribbon.surface, self)?;
        let finish = base.0.finish_index.ok_or("circuit search needs a finish")?;
        let pace = feedback_pace(trace, &base.0.road, base.1);
        let mut trials = Vec::new();
        let (seed, exploration) = flying_exploration();
        let mut random = (0x6875_4d21_0ab3_eda5 ^ seed).max(1);
        for corner in Sector::find(trace, &corridor, finish).into_iter().filter(|corner| corner.turn[1] > timed_start) {
            for mode in 0..STRATEGIES.len() {
                for (member, radius) in [0.28, 0.55, 0.85, 1.].into_iter().enumerate() {
                    let proposal = Proposal { sector: 0, mode,
                        values: std::array::from_fn(|_| (sample(&mut random) * radius * exploration).clamp(-1., 1.)) };
                    let (mut track, mut plan) = proposal.trial(corner, &corridor, base.0, base.1);
                    if track.road == base.0.road { continue; }
                    regenerate_suffix(base.0, &mut track, &pace, base.1, &mut plan);
                    if member % 2 == 0 {
                        let [from, end] = proposal.bounds(corner);
                        let speed = trace.iter().find(|row| row.command_phase >= end as f32).map_or(0., |row| f64::from(row.speed));
                        let transition = 0.48 * speed + speed * speed / (4. * braking.max(1.));
                        if transition > 0. && distances[end] + transition < distances[finish]
                            && let Some((track, plan)) = join_timed_suffix((&track, &plan), base, distances, end as f32, transition)
                        {
                            let to = super::metres_to_phase(distances, distances[end] + transition);
                            trials.push(CircuitTrial { track, plan, changed: Some([from as f32, to]) });
                            continue;
                        }
                    }
                    trials.push(CircuitTrial { track, plan, changed: None });
                }
            }
        }
        Ok(trials)
    }

    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    pub(in crate::rollout) fn optimize_flying_sectors(
        &mut self, route: &mut WholeRoute, releases: &[RouteRelease], seed: Vec<f64>, ribbon: &FlyingRibbon,
        start: (usize, f64), deadline: Instant, alternate: Option<(Track, Vec<RouteEdit>)>, wave: usize,
        screen: impl FnMut(&[(Track, Vec<RouteEdit>)], Option<Launch>, &[crate::route_bound::Gate], Option<f32>)
            -> Result<Option<Vec<Option<f64>>>, &'static str>,
    ) -> Result<(Vec<f64>, SectorSearchReport), &'static str> {
        let [x, _, z] = self.initial.position;
        let (start_gate, entry_floor) = start;
        self.optimize_sectors(route, releases, seed,
            Corridor::from_ribbon(&ribbon.road, ribbon.edges.clone(), &ribbon.wheels, &ribbon.surface, self)?,
            SectorOptions { windows: Some([10, 5]), margin: None,
                timing: Timing::Flying { start_gate, entry_floor, release_xz: [x, z] },
                deadline: Some(deadline), wave }, alternate, screen)
    }

    fn optimize_sectors(
        &mut self, route: &mut WholeRoute, releases: &[RouteRelease], mut times: Vec<f64>,
        corridor: Corridor, options: SectorOptions,
        alternate: Option<(Track, Vec<RouteEdit>)>,
        mut screen: impl FnMut(&[(Track, Vec<RouteEdit>)], Option<Launch>, &[crate::route_bound::Gate], Option<f32>)
            -> Result<Option<Vec<Option<f64>>>, &'static str>,
    ) -> Result<(Vec<f64>, SectorSearchReport), &'static str> {
        let SectorOptions { windows: gate_windows, margin, timing, wave, .. } = options;
        let offset = timing.offset();
        let compare = |a: &[f64], b: &[f64]| match timing {
            Timing::Release => compare_times(a, b),
            Timing::Flying { .. } => compare_flying_times(a, b),
        };
        let incumbent = Branch { id: 0, track: self.track.as_ref().ok_or("sector search needs a surveyed road")?.clone(),
            plan: route.plans[0].clone() };
        let finish = incumbent.track.finish_index.ok_or("sector search needs a finish")?;
        let base_trace = self.evaluate_policies(route, &route.plans, &route.launches, Some(0), releases.first())?;
        let trace = base_trace[0].trace.as_deref().unwrap_or_default();
        let corners = Sector::find(trace, &corridor, finish);
        let dynamics = gate_windows.filter(|_| route.shift_model.compatible(self.ratios.len()))
            .map(|_| (route.shift_model.seed_drive(), self.loaded_pace_grip()));
        let mut report = SectorSearchReport { baseline_worst_s: worst_finish(&times),
            selected_worst_s: worst_finish(&times), ..Default::default() };
        if corners.is_empty() && gate_windows.is_none() { return Ok((times, report)); }
        let launch = route.launches[0];
        if offset > 0 && options.wave == 0 && releases.len() > 1
            && std::env::var_os("MML_BENCH_SECTOR_RELEASES").is_some()
        {
            let started = Instant::now();
            let serial = self.full_window_times(route, releases, &incumbent, launch, &options, true)?;
            let serial_s = started.elapsed().as_secs_f64();
            let started = Instant::now();
            let parallel = self.full_window_times(route, releases, &incumbent, launch, &options, false)?;
            let parallel_s = started.elapsed().as_secs_f64();
            if serial != parallel || serial.is_none() { return Err("timed sector benchmark did not replay identical legal releases"); }
            let releases = releases.len();
            eprintln!("Matched sector replay: {releases} releases, serial {serial_s:.3} s, parallel {parallel_s:.3} s");
            report.full_window_benchmark = Some(FullWindowBenchmark { releases, serial_s, parallel_s });
        }
        let mut qualified = margin.is_none() || self.full_window_times(route, releases, &incumbent, launch, &options, false)?.is_some();
        let gate_stations: Vec<_> = if let Timing::Flying { release_xz, .. } = timing {
            trace_gate_stations(trace, &route.gates, release_xz, finish)
        } else { route.gates.iter().map(|gate| {
            corridor.sections.iter().enumerate().min_by(|(_, a), (_, b)| {
                let d = |r: &[f64; 5]| (r[0] - gate.centre_xz[0]).powi(2) + (r[1] - gate.centre_xz[1]).powi(2);
                d(a).total_cmp(&d(b))
            }).unwrap().0
        }).collect() };
        let (stages, distance): (Vec<(Stage, Option<[usize; 2]>)>, _) = if let Some(mut windows) = gate_windows {
            if gate_stations.len() != route.gates.len() || gate_stations.windows(2).any(|pair| pair[0] >= pair[1]) {
                return Err("gate windows require strictly increasing surveyed stations");
            }
            let station = |gate: usize| if gate == 0 { 0 } else { gate_stations[gate - 1] };
            let mut metres = vec![0.];
            for pair in corridor.sections[..=finish].windows(2) {
                let ds = (pair[1][0] - pair[0][0]).hypot(pair[1][1] - pair[0][1]);
                metres.push(metres.last().unwrap() + ds);
            }
            let approach = (offset > 0).then(|| {
                let crossing = station(offset);
                let speed = trace.iter().min_by(|a, b| (a.phase - crossing as f32).abs()
                    .total_cmp(&(b.phase - crossing as f32).abs())).map_or(0., |sample| sample.speed);
                let deceleration = self.long_grip * self.chassis.gravity[1].abs() / self.chassis.mass;
                flying_approach_station(&incumbent.track.road, crossing, speed, deceleration)
            });
            if offset > 0 && wave % 2 == 1 && !times.is_empty() {
                let start = station(offset);
                let mut speeds: Vec<_> = trace.iter().filter(|row| row.phase >= start as f32).map(|row| row.speed).collect();
                if !speeds.is_empty() {
                    let rank = speeds.len() * 3 / 4;
                    let speed = f64::from(*speeds.select_nth_unstable_by(rank, f32::total_cmp).1);
                    let braking = f64::from(self.long_grip * self.chassis.gravity[1].abs() / self.chassis.mass).max(0.2);
                    let span = 3. * (0.48 * speed + speed * speed / (2. * braking));
                    let timed_gates = route.gates.len() - offset;
                    let gate_spacing = ((metres[station(route.gates.len())] - metres[start]) / timed_gates as f64).max(1.);
                    let width = ((span / gate_spacing).ceil() as usize).clamp(windows[0].min(6), windows[0]);
                    windows = [width, (width * 2 / 3).max(1)];
                }
            }
            let mut ranges = gate_ranges(route.gates.len() - offset, windows);
            if times.is_empty() {
                ranges.insert(0, [0, windows[1]]);
            }
            if offset > 0 && !times.is_empty() && let Some((drive, grip)) = &dynamics {
                let points: Vec<_> = incumbent.track.road.iter()
                    .map(|row| [f64::from(row[0]), f64::from(row[1])]).collect();
                let grades = corridor.grades(&incumbent.track, 0..=points.len() - 1);
                let (_, achievable) = ColdPace::new(&points).loaded_trajectory(drive, grip, [0.90, 0.96], &grades, &[]);
                let mut potential = vec![0.; points.len() + 1];
                // The physics estimate orders work. Actual matched-state rollouts
                // still decide whether any speed or control policy qualifies.
                for row in trace {
                    let at = (row.phase as usize).min(points.len() - 1);
                    let speed = achievable[at].max(1.);
                    potential[at + 1] += STEP * (1. - f64::from(row.speed) / speed).clamp(0., 0.5);
                }
                for index in 1..potential.len() { potential[index] += potential[index - 1]; }
                let gate_gain: Vec<_> = (offset..route.gates.len()).map(|gate| {
                    potential[station(gate + 1) + 1] - potential[station(gate) + 1]
                }).collect();
                let mut selected = vec![0.; gate_gain.len()];
                // A neighbouring window can revisit an earlier corner, but its
                // priority also reflects the part of the circuit it adds.
                for index in 0..ranges.len() {
                    let gain = |[from, to]: [usize; 2]| gate_gain[from..to].iter().zip(&selected[from..to])
                        .map(|(gap, count)| gap / (1. + count)).sum::<f64>();
                    let next = (index..ranges.len()).max_by(|&a, &b| {
                        gain(ranges[a]).total_cmp(&gain(ranges[b])).then(ranges[b].cmp(&ranges[a]))
                    }).unwrap();
                    ranges.swap(index, next);
                    let [from, to] = ranges[index];
                    for count in &mut selected[from..to] { *count += 1.; }
                }
            }
            if !ranges.is_empty() && offset > 0 {
                let first = (wave * 3) % ranges.len();
                ranges.rotate_left(first);
            }
            let stages = ranges.into_iter().map(|range @ [from, to]| {
                let start = approach.filter(|_| from == 0).unwrap_or_else(|| station(from + offset));
                let end = station(to + offset);
                let corners = corners.iter().copied().filter(|c| c.start < end && start < c.end).collect();
                (Stage { start, end, corners }, Some(range))
            }).collect();
            (stages, metres)
        } else {
            let (stages, distance) = partition(corners, &corridor, finish, 24.);
            (stages.into_iter().map(|stage| (stage, None)).collect(), distance)
        };
        let metres: Vec<f32> = distance.iter().map(|&x| x as f32).collect();
        report.planned_sectors = stages.len();
        let mut frontier = vec![incumbent.clone()];
        let mut winner = None;
        let mut serial = 1;
        if let Some((track, plan)) = alternate {
            frontier.push(Branch { id: serial, track, plan });
            serial += 1;
        }
        let (seed, exploration) = if offset > 0 { flying_exploration() } else { (0, 1.) };
        let mut random = (0x9856_a05b_e735_ac17 ^ seed
            ^ (wave as u64).wrapping_mul(0x9e37_79b9_7f4a_7c15)).max(1);
        let workers = std::thread::available_parallelism().map_or(1, usize::from);
        let mut gpu_seconds_per_tick = None::<f64>;
        let drive_activity = std::env::var_os("MML_CUDA_DRIVE_ACTIVITY").map(std::path::PathBuf::from);
        let mut previous_stage_limited = false;
        for (stage_index, (stage, gates)) in stages.into_iter().enumerate() {
            let exploration = exploration * if seed == 0 { 1. } else { [0.75, 1.15, 0.9, 1.25][(stage_index + wave) % 4] };
            if !options.has_budget(13_000) { break; }
            let share = options.remaining().filter(|_| gates.is_some())
                .map(|remaining| remaining / (report.planned_sectors - stage_index) as u32);
            let rank_deadline = share.map(|time| Instant::now() + time);
            let continuation_id = (offset > 0 && !times.is_empty() && stage.end < finish)
                .then(|| winner.as_ref().unwrap_or(&incumbent).id);
            let mut continuation_exit = None;
            if gates.is_some() {
                let reference = winner.as_ref().unwrap_or(&incumbent);
                if frontier.iter().all(|branch| branch.id != reference.id) {
                    frontier.push(reference.clone());
                }
            }
            let mut prefix_route = route.clone();
            if let Some([_, to]) = gates {
                prefix_route.gates.truncate(to + offset);
                prefix_route.split_limit = route.split_limit.filter(|limit| limit.gate <= to + offset);
            } else if stage.end < finish {
                prefix_route.gates = route.gates.iter().zip(&gate_stations)
                    .filter(|(_, station)| **station < stage.end).map(|(gate, _)| gate.clone()).collect();
                prefix_route.split_limit = route.split_limit.filter(|limit| {
                    gate_stations[limit.gate - 1] < stage.end
                });
                prefix_route.gates.push(corridor.gate(stage.end));
            }
            let corners: Vec<_> = stage.corners.iter().filter_map(|&corner| clip(corner, &stage)).collect();
            let limited = drive_activity.as_ref().is_some_and(|marker| marker.is_file());
            if previous_stage_limited != limited {
                gpu_seconds_per_tick = None;
            }
            previous_stage_limited = limited;
            let widen = offset > 0 && !limited && frontier.len() * (48 + 12 * corners.len()) < 512
                && share.is_some_and(|time| time >= Duration::from_secs(12));
            let corner_trials = if offset > 0 {
                if widen { 24 } else { 12 }
            } else {
                // Preserve the complete strategy cycle while reserving work for later windows.
                share.map_or(256, |time| ((time.as_secs_f64() / 2.) as usize).clamp(2, 16) * 16)
            };
            let coupled_trials = if offset > 0 {
                if widen { 32 } else { 16 }
            } else {
                (corner_trials / 2).clamp(32, 96)
            };
            let mut trials = Vec::new();
            let mut lineage = Vec::new();
            let mut recipes = Vec::new();
            let mut parent_pace = Vec::new();
            let mut control_candidates = 0;
            let mut four_turn_candidates = 0;
            // Compare the same perturbations for every incoming state. A challenger
            // must not change the next window's draws merely by entering the beam.
            let window_random = random;
            for (parent_index, parent) in frontier.iter().enumerate() {
                let mut parent_random = window_random;
                let first = trials.len();
                trials.push((parent.track.clone(), parent.plan.clone()));
                lineage.push((parent.id, Some(0.), None));
                for (sector, &corner) in corners.iter().enumerate() {
                    for member in 0..corner_trials {
                        let (mode, temperature) = corner_strategy(member, corner_trials);
                        let values = std::array::from_fn(|_| (sample(&mut parent_random) * temperature * exploration).clamp(-1., 1.));
                        let proposal = Proposal { sector, mode, values };
                        if offset > 0 { recipes.push((trials.len(), parent_index, proposal)); }
                        trials.push(proposal.trial(corner, &corridor, &parent.track, &parent.plan));
                        lineage.push((parent.id, Some(temperature), None));
                    }
                }
                if gates.is_some() {
                    let span = stage.end - stage.start;
                    let spans = [
                        [stage.start, stage.start + span / 2],
                        [stage.start + span / 4, stage.start + 3 * span / 4],
                        [stage.start + span / 2, stage.end],
                    ];
                    let launch_span = if gates.is_some_and(|[from, _]| from == 0) {
                        let timed_entry = gate_stations.get(offset).copied().unwrap_or(stage.end);
                        let crossing = gate_stations.get(offset.saturating_sub(1)).copied().unwrap_or(0);
                        (offset > 0 && crossing > stage.start).then_some([stage.start, timed_entry])
                    } else { None };
                    let gravity = self.chassis.gravity[1].abs() / self.chassis.mass;
                    let grip = [self.side_grip * gravity, self.long_grip * gravity];
                    for [start, end] in spans.into_iter().chain(launch_span).filter(|[a, b]| b >= &(a + 8)) {
                        let span = Span { start, middle: (start + end) / 2, end };
                        for member in 0..coupled_trials {
                            trials.push(coupled_trial(&parent.track, &parent.plan, &corridor, &metres, span,
                                member, stage_index, grip, self.max_action_gear(), &mut random));
                            lineage.push((parent.id, None, None));
                            control_candidates += 1;
                        }
                    }
                }
                let replay = self.evaluate_policy_replay(&prefix_route, std::slice::from_ref(&parent.plan),
                    &[launch], Some(0), releases.first(), None, Some(&parent.track), timing.replay())?;
                let trace = replay[0].trace.as_deref().unwrap_or_default();
                if continuation_id == Some(parent.id) {
                    continuation_exit = exit_state(trace).zip(timing.time(&replay[0], &prefix_route.gates, margin));
                }
                if gates.is_some() && let Some(corner) = corners.iter().max_by(|a, b| {
                    (a.turn[1] - a.turn[0]).total_cmp(&(b.turn[1] - b.turn[0]))
                }) {
                    for (track, plan, choice) in apex_trials(parent, &corridor, *corner, trace,
                        dynamics.as_ref().map(|(drive, _)| drive))
                    {
                        trials.push((track, plan));
                        lineage.push((parent.id, None, Some(choice)));
                    }
                }
                let pace = feedback_pace(trace, &parent.track.road, &parent.plan);
                for (track, plan) in &mut trials[first + 1..] {
                    regenerate_suffix(&parent.track, track, &pace, &parent.plan, plan);
                }
                if gates.is_some() {
                    let deceleration = self.long_grip * self.chassis.gravity[1].abs() / self.chassis.mass;
                    let dynamics = dynamics.as_ref().map(|(drive, grip)| (drive, grip));
                    let (linked, four_turns) = linked_turn_trials(parent, &corridor, &corners, &metres, [stage.start, stage.end],
                        trace, deceleration, &pace, dynamics);
                    four_turn_candidates += four_turns;
                    for trial in linked {
                        trials.push(trial);
                        lineage.push((parent.id, None, None));
                        control_candidates += 1;
                    }
                }
                if offset > 0 { parent_pace.push(pace); }
                random = parent_random;
            }
            let proposed = trials.len();
            let prefix_ticks = trace.iter().position(|row| row.phase >= stage.end as f32)
                .map_or(trace.len(), |index| index + 1).max(1) as f64;
            let trial_limit = options.remaining().zip(gpu_seconds_per_tick).map_or(proposed, |(remaining, rate)| {
                let available = remaining.saturating_sub(Duration::from_secs(11)).as_secs_f64();
                ((available / (1.20 * rate * prefix_ticks)) as usize).min(proposed)
            });
            if trial_limit < proposed && trial_limit < 32 + frontier.len() { break; }
            let mut new_id = vec![None; proposed];
            let mut count = 0;
            let mut budget_trimmed_trials = 0;
            let mut invalid_trials = 0;
            let (mut trials, mut lineage): (Vec<_>, Vec<_>) = trials.into_iter().zip(lineage).enumerate()
                .filter_map(|(id, trial)| {
                    let (_, temperature, _) = &trial.1;
                    if trial_limit < proposed && *temperature != Some(0.)
                        && id * trial_limit / proposed == (id + 1) * trial_limit / proposed
                    {
                        budget_trimmed_trials += 1;
                        return None;
                    }
                    let (track, plan) = &trial.0;
                    if !valid_route_edits(plan, (track.road.len() - 1) as f32,
                        route.shift_model.gear_count, route.max_ticks) {
                        invalid_trials += 1;
                        return None;
                    }
                    new_id[id] = Some(count);
                    count += 1;
                    Some(trial)
                })
                .unzip();
            if invalid_trials > 0 {
                eprintln!("discarded {invalid_trials} invalid window policies");
            }
            if budget_trimmed_trials > 0 {
                eprintln!("sized window for the remaining time: {budget_trimmed_trials} fewer GPU trials");
            }
            if trials.is_empty() || options.deadline.is_some() && !options.has_budget(13_000) { break; }
            let screening = Instant::now();
            let mut gpu = screen(&trials, launch, &prefix_route.gates, margin)?;
            let gpu_prefix_screen_s = gpu.as_ref().map(|_| screening.elapsed().as_secs_f64());
            if offset > 0 && let Some(seconds) = gpu_prefix_screen_s {
                let rate = seconds / (prefix_ticks * trials.len() as f64);
                gpu_seconds_per_tick = Some(gpu_seconds_per_tick.map_or(rate, |prior| (0.55 * prior + 0.45 * rate).max(rate)));
            }
            let broad_count = trials.len();
            if offset > 0 && options.has_budget(19_000)
                && rank_deadline.is_none_or(|deadline| deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(4))
                && let Some(scores) = &mut gpu
            {
                // Search around distinct combinations of incoming state and
                // corner, retaining the original alternatives in the shortlist.
                let mut seeds: Vec<_> = recipes.into_iter().filter_map(|(original, parent, proposal)| {
                    let id = new_id[original]?;
                    let score = (*scores.get(id)?)?;
                    (trials[id].0.road != frontier[parent].track.road).then_some((score, id, parent, proposal))
                }).collect();
                let mut refine_random = window_random ^ 0x5d68_f923_a34b_e7d1;
                let mut temperatures = [0.12, 0.28];
                for pass in 0..3 {
                    if pass > 0 && (!options.has_budget(22_000) || rank_deadline.is_some_and(|deadline|
                        deadline.saturating_duration_since(Instant::now()) < Duration::from_secs(5))) { break; }
                    seeds.sort_by(|a, b| a.0.total_cmp(&b.0).then(a.1.cmp(&b.1)));
                    let first = trials.len();
                    let mut sampled = Vec::new();
                    let mut evaluated = Vec::new();
                    for &(before, id, parent, proposal) in &seeds {
                        let key = (parent, proposal.sector);
                        if sampled.contains(&key) { continue; }
                        sampled.push(key);
                        let branch = &frontier[parent];
                        let corner = corners[proposal.sector];
                        let [from, to] = proposal.bounds(corner);
                        for temperature in temperatures.into_iter().cycle().take(4) {
                            let values = proposal.values.map(|value|
                                (value + sample(&mut refine_random) * temperature * exploration).clamp(-1., 1.));
                            let updated = Proposal { values, ..proposal };
                            let (mut track, mut plan) = updated.trial(corner, &corridor, &branch.track, &branch.plan);
                            let downstream = (corner.turn[0].ceil() as usize).clamp(from, to);
                            if track.road[downstream..to].iter().zip(&trials[id].0.road[downstream..to])
                                .all(|(candidate, original)| candidate[..2] == original[..2]) { continue; }
                            regenerate_suffix(&branch.track, &mut track, &parent_pace[parent], &branch.plan, &mut plan);
                            if valid_route_edits(&plan, (track.road.len() - 1) as f32,
                                route.shift_model.gear_count, route.max_ticks) {
                                evaluated.push((before, trials.len(), parent, updated));
                                trials.push((track, plan));
                                lineage.push((branch.id, Some(temperature), None));
                            }
                        }
                        if sampled.len() == 4 { break; }
                    }
                    if evaluated.is_empty() { break; }
                    let refined = screen(&trials[first..], launch, &prefix_route.gates, margin)?
                        .filter(|scores| scores.len() == trials.len() - first)
                        .ok_or("adaptive window screening returned incomplete scores")?;
                    scores.extend(refined);
                    let improved: Vec<_> = evaluated.into_iter().filter_map(|(before, id, parent, proposal)| {
                        let time = scores[id]?;
                        (time + 0.001 < before).then_some((time, id, parent, proposal))
                    }).collect();
                    if improved.is_empty() {
                        if pass > 0 { break; }
                        temperatures = [0.22, 0.45];
                    } else {
                        seeds.extend(improved);
                        temperatures = [0.08, 0.16];
                    }
                }
            }
            let mut shortlist = gpu.as_ref().map_or_else(|| (0..trials.len()).collect(), |scores| {
                window_shortlist(scores, &lineage, frontier.iter().map(|parent| parent.id),
                    if offset > 0 { 10 } else { 48 })
            });
            let mut next_gate_gpu_rollouts = 0;
            let mut continuation_nominees = Vec::new();
            // Screen other exits on a later sweep. Give the first sweep
            // its budget for proposing improvements along the whole circuit.
            if offset > 0 && options.wave > 0 && options.has_budget(25_000)
                && rank_deadline.is_none_or(|deadline| deadline.saturating_duration_since(Instant::now()) >= Duration::from_secs(3))
                && let Some(scores) = &gpu
                && let Some(following) = route.gates.get(..prefix_route.gates.len() + 1)
            {
                let ids: Vec<_> = shortlist.iter().copied().filter(|&id| scores[id].is_some()).take(48).collect();
                if !ids.is_empty() {
                    let field: Vec<_> = ids.iter().map(|&id| trials[id].clone()).collect();
                    let times = screen(&field, launch, following, margin)?
                        .filter(|times| times.len() == ids.len())
                        .ok_or("next gate screening returned incomplete scores")?;
                    next_gate_gpu_rollouts = times.len();
                    let mut ranked: Vec<_> = ids.into_iter().zip(times).filter_map(|(id, time)| Some((id, time?))).collect();
                    ranked.sort_unstable_by(|a, b| a.1.total_cmp(&b.1).then(a.0.cmp(&b.0)));
                    continuation_nominees.extend(ranked.into_iter().take(4).map(|(id, _)| id));
                    // Check these promising exits before the window's CPU slice
                    // runs out. Keep the ordinary prefix shortlist for repair.
                    shortlist.retain(|id| !continuation_nominees.contains(id));
                    shortlist.splice(..0, continuation_nominees.iter().copied());
                }
            }
            let evaluate = |id: usize, release: &RouteRelease, trace: bool| {
                let (track, plan) = &trials[id];
                self.evaluate_policy_replay(&prefix_route, std::slice::from_ref(plan), &[launch],
                    trace.then_some(0), Some(release), None, Some(track), timing.replay())
            };
            let prefix_gates = &prefix_route.gates;
            let rank_cpu = |ids: &[usize]| -> Result<Vec<(usize, Option<f64>, bool)>, &'static str> {
                let mut output = Vec::new();
                for batch in ids.chunks(workers * 4) {
                    if !options.has_budget(8500)
                        || rank_deadline.is_some_and(|deadline| Instant::now() >= deadline) && !output.is_empty() {
                        break;
                    }
                    let count = batch.len().div_ceil(workers);
                    let rows = std::thread::scope(|scope| {
                        let jobs: Vec<_> = batch.chunks(count).map(|ids| {
                            let evaluate = &evaluate;
                            let release = &releases[0];
                            scope.spawn(move || ids.iter().map(|&id| {
                                evaluate(id, release, false).map(|row| (id,
                                    timing.time(&row[0], prefix_gates, margin), row[0].missed_split_s.is_some()))
                            }).collect::<Result<Vec<_>, &'static str>>())
                        }).collect();
                        jobs.into_iter().map(|job| job.join().expect("sector ranking worker"))
                            .collect::<Result<Vec<_>, &'static str>>()
                    })?;
                    output.extend(rows.into_iter().flatten());
                }
                cold_screen::count_cpu(output.len());
                Ok(output)
            };
            let mut scored = rank_cpu(&shortlist)?;
            let cpu_ranked = scored.len();
            // The geometry screen times the prefix; Rust separately enforces an intermediate deadline.
            if let Some(gpu) = &gpu && scored.iter().any(|&(id, cpu, missed_split)| !missed_split
                && lineage[id].2.is_none() && match (cpu, gpu[id]) {
                (Some(a), Some(b)) => (a - b).abs() > 0.10, (None, None) => false, _ => true,
            }) {
                let mut checked = vec![false; trials.len()];
                for &id in &shortlist { checked[id] = true; }
                let mut missing: Vec<_> = (0..trials.len()).filter(|&id| {
                    lineage[id].2.is_none() && !checked[id]
                }).collect();
                missing.sort_unstable_by(|&a, &b| gpu[a].unwrap_or(f64::INFINITY)
                    .total_cmp(&gpu[b].unwrap_or(f64::INFINITY)).then(a.cmp(&b)));
                scored.extend(rank_cpu(&missing)?);
            }
            let cpu_scored = scored.len();
            let mut scored: Vec<_> = scored.into_iter().filter_map(|(id, t, _)| t.map(|t| (id, t))).collect();
            scored.sort_by(|a, b| a.1.total_cmp(&b.1).then(a.0.cmp(&b.0)));
            let mut finalists: Vec<_> = scored.iter().filter(|row| lineage[row.0].2.is_none())
                .take(18).map(|x| x.0).collect();
            for &id in &continuation_nominees {
                if !finalists.contains(&id) && scored.iter().any(|row| row.0 == id) {
                    finalists.push(id);
                }
            }
            for parent in &frontier {
                for band in [None, Some(0.), Some(0.3), Some(0.55), Some(0.8), Some(1.)] {
                    if let Some(&(id, _)) = scored.iter().find(|row| {
                        let (source, temperature, apex) = lineage[row.0];
                        (source, temperature) == (parent.id, band) && apex.is_none()
                    })
                        && !finalists.contains(&id) { finalists.push(id); }
                }
            }
            finalists.extend(scored.iter().filter(|row| lineage[row.0].2.is_some()).take(4).map(|row| row.0));
            // A late screen may leave time for matched checks on a small
            // field while the normal ranking pass no longer fits.
            let late_gpu_finalists = if cpu_scored == 0 && offset > 0 && options.has_budget(4_000)
                && let Some(scores) = &gpu
            {
                finalists.extend(shortlist.iter().copied().filter(|&id| scores[id].is_some()).take(4));
                finalists.len()
            } else { 0 };
            let finalist_reserve = if late_gpu_finalists > 0 { 3_500 } else { 8_200 };
            let full_reserve = if late_gpu_finalists > 0 { 2_300 } else { 6_000 };
            let evaluate_finalist = |id| -> Result<_, &'static str> {
                let mut evaluated = evaluate(id, &releases[0], true)?;
                let Some(first) = timing.time(&evaluated[0], &prefix_route.gates, margin) else { return Ok(None); };
                let Some(trace) = evaluated[0].trace.take().filter(|trace| !trace.is_empty()) else { return Ok(None); };
                let mut splits = vec![first];
                for release in &releases[1..] {
                    let Some(time) = timing.time(&evaluate(id, release, false)?[0], &prefix_route.gates, margin) else {
                        return Ok(None);
                    };
                    splits.push(time);
                }
                let exit = exit_state(&trace).unwrap();
                let marks = witness(&trace, &stage);
                let score = worst_finish(&splits) + if gates.is_none() && stage.end < finish {
                    12. / f64::from(exit.speed_m_s.max(5.))
                } else { 0. };
                Ok(Some((score, id, splits, exit, marks)))
            };
            let checking = Instant::now();
            let mut valid = Vec::new();
            let parallel = if offset > 0 { workers.min(8) } else { 1 };
            for batch in finalists.chunks(parallel) {
                if !options.has_budget(finalist_reserve) { break; }
                if batch.len() == 1 {
                    valid.extend(evaluate_finalist(batch[0])?);
                    continue;
                }
                let outcomes = std::thread::scope(|scope| {
                    let jobs: Vec<_> = batch.iter().map(|&id| {
                        let evaluate_finalist = &evaluate_finalist;
                        scope.spawn(move || evaluate_finalist(id))
                    }).collect();
                    jobs.into_iter().map(|job| job.join().expect("sector finalist worker"))
                        .collect::<Result<Vec<_>, _>>()
                })?;
                valid.extend(outcomes.into_iter().flatten());
            }
            let cpu_finalist_s = (offset > 0).then(|| checking.elapsed().as_secs_f64());
            valid.sort_by(|a, b| a.0.total_cmp(&b.0).then(a.1.cmp(&b.1)));
            let (apex, mut valid): (Vec<_>, Vec<_>) = valid.into_iter()
                .partition(|row| lineage[row.1].2.is_some());
            let mut result = SectorResult { stations: [stage.start, stage.end], gates,
                distance_m: distance[stage.end] - distance[stage.start],
                candidates: if gpu.is_some() { trials.len() } else { cpu_scored },
                cpu_ranked, cpu_rescreened: cpu_scored - cpu_ranked, late_gpu_finalists,
                control_candidates, four_turn_candidates,
                refined_candidates: trials.len() - broad_count,
                cpu_finalist_s,
                budget_trimmed_trials, gpu_prefix_screen_s, next_gate_gpu_rollouts, next_gate_cpu_rollouts: 0,
                apex_candidates: lineage.iter().filter(|row| row.2.is_some()).count(),
                compact_apex_candidates: lineage.iter().filter(|row| row.2.is_some_and(|choice| choice.compact)).count(),
                compact_apex_qualified_on_cuda: gpu.as_ref().map_or(0, |scores| scores.iter().zip(&lineage)
                    .filter(|(time, origin)| time.is_some() && origin.2.is_some_and(|choice| choice.compact)).count()),
                apex_qualified_on_cuda: gpu.as_ref().map(|scores| scores.iter().zip(&lineage)
                    .filter(|(time, origin)| time.is_some() && origin.2.is_some()).count()),
                apex_qualified_by_fraction: gpu.as_ref().map(|scores| {
                    let mut counts = [0; 2];
                    for (time, origin) in scores.iter().zip(&lineage) {
                        if let (Some(_), Some(choice)) = (time, origin.2) {
                            counts[usize::from(choice.line_fraction == 1.)] += 1;
                        }
                    }
                    counts
                }),
                apex_improvement: None, survivors: Vec::new(), later_incomplete_survivors: 0,
                continuation_joins: 0, slower_continuation_joins: 0, successful_joins: 0 };
            let mut marks = Vec::new();
            let mut next = Vec::new();
            let following_distance = gates.filter(|_| offset > 0)
                .and_then(|[_, to]| gate_stations.get(to + offset))
                .map(|&following| (distance[following] - distance[stage.end]).max(0.));
            let [previous_x, previous_z, _, _, _] = corridor.sections[stage.end.saturating_sub(1)];
            let [next_x, next_z, _, _, _] =
                corridor.sections[(stage.end + 1).min(corridor.sections.len() - 1)];
            let [dx, dz] = [next_x - previous_x, next_z - previous_z];
            let length = dx.hypot(dz).max(0.01);
            let next_leg = |exit: ExitState| following_distance.map_or(0., |distance| {
                let [vx, vz] = exit.velocity.map(f64::from);
                let speed = ((dx * vx + dz * vz) / length).max(1.);
                let acceleration = dynamics.as_ref().map_or(0., |(drive, _)| {
                    let (push, drag) = drive.acceleration(speed * speed);
                    push - drag
                });
                let terminal = (speed * speed + 2. * distance * acceleration).max(0.).sqrt();
                2. * distance / (speed + terminal)
            });
            // Preserve the fastest prefix and a distinct exit with useful momentum.
            // The final slot is still checked on the next gate with full physics.
            if let Some((quickest, _)) = valid.iter().enumerate().min_by(|(_, a), (_, b)| compare(&a.2, &b.2)) {
                valid.swap(0, quickest);
                valid[1..].sort_by(|a, b| a.0.total_cmp(&b.0).then(a.1.cmp(&b.1)));
                if let Some((useful_exit, _)) = valid.iter().enumerate().skip(1)
                    .filter(|(_, row)| distinct(&valid[0].4, &row.4)
                        || following_distance.is_some() && different_exit(valid[0].3, row.3))
                    .min_by(|(_, a), (_, b)| (a.2[0] + next_leg(a.3)).total_cmp(&(b.2[0] + next_leg(b.3))))
                {
                    valid[1..=useful_exit].rotate_right(1);
                }
            }
            let mut next_gate_leader: Option<(usize, Vec<f64>)> = None;
            if let Some([_, to]) = gates.filter(|[_, to]| to + offset < route.gates.len()) {
                let through = to + offset + 1;
                let mut continuation = route.clone();
                continuation.gates.truncate(through);
                continuation.split_limit = route.split_limit.filter(|limit| limit.gate <= through);
                // GPU screening can consume the prefix ranking slice on a long
                // circuit. Still audit a small, bounded field before pruning.
                let limit = if offset > 0 { 6 } else { 12 };
                let promising = continuation_nominees.iter().filter_map(|&id| {
                    valid.iter().enumerate().skip(2).find(|(_, row)| row.1 == id).map(|(rank, _)| rank)
                });
                let other = (2..valid.len().min(14)).filter(|&rank| !continuation_nominees.contains(&valid[rank].1));
                for rank in promising.chain(other) {
                    if !options.has_budget(9000) || result.next_gate_cpu_rollouts >= limit * releases.len() {
                        break;
                    }
                    let (_, id, _, exit, path) = &valid[rank];
                    if valid[..2].iter().any(|row| !distinct(&row.4, path) && !different_exit(row.3, *exit)) {
                        continue;
                    }
                    let (track, plan) = &trials[*id];
                    let mut continuation_times = Vec::new();
                    for release in releases {
                        let row = self.evaluate_policy_replay(&continuation, std::slice::from_ref(plan), &[launch],
                            None, Some(release), None, Some(track), timing.replay())?;
                        result.next_gate_cpu_rollouts += 1;
                        let Some(time) = timing.time(&row[0], &continuation.gates, margin) else { break; };
                        continuation_times.push(time);
                    }
                    if continuation_times.len() == releases.len() && next_gate_leader.as_ref().is_none_or(|(_, current)|
                        compare(&continuation_times, current).is_lt()) {
                        next_gate_leader = Some((rank, continuation_times));
                    }
                }
                cold_screen::count_cpu(result.next_gate_cpu_rollouts);
            }
            let next_gate_leader = next_gate_leader.map(|(rank, times)| {
                valid[2..=rank].rotate_right(1);
                (valid[2].1, times)
            });
            for (_, id, times_s, exit, path) in valid {
                if marks.iter().any(|(prior, state)| !distinct(prior, &path)
                    && (gates.is_none() || !different_exit(*state, exit))) { continue; }
                let (track, plan) = trials[id].clone();
                let (parent, temperature, apex) = lineage[id];
                marks.push((path, exit));
                let source = match temperature {
                    None => "controls",
                    Some(0.) => "parent",
                    Some(_) => "geometry",
                };
                let next_gate_times_s = next_gate_leader.as_ref().filter(|(candidate, _)| *candidate == id)
                    .map(|(_, times)| times.clone());
                result.survivors.push(Survivor { id: serial, parent, times_s, exit, temperature, source, apex, next_gate_times_s });
                next.push(Branch { id: serial, track, plan });
                serial += 1;
                if next.len() == BEAM { break; }
            }
            // Keep the best complete lap seen on any level. A good exit
            // state can justify retaining a parent that fails farther on.
            let reference = continuation_exit.and_then(|(exit, time)| frontier.iter()
                .find(|branch| Some(branch.id) == continuation_id).map(|branch| (branch, exit, time)));
            for (branch, witness) in next.iter().zip(&result.survivors) {
                if !options.has_budget(full_reserve) { break; }
                let mut finish_times = self.full_window_times(route, releases, branch, launch, &options, false)?;
                let mut joined_branch = None;
                let incomplete = finish_times.is_none();
                result.later_incomplete_survivors += usize::from(incomplete);
                if result.continuation_joins < 2 && options.has_budget(8_000)
                    && let Some((reference, target, reference_time)) = reference
                    && (incomplete || witness.times_s[0] + 0.02 < reference_time
                        && finish_times.as_ref().is_some_and(|full| !compare(full, &times).is_lt()))
                    && branch.track.road[stage.start..stage.end].iter().zip(&reference.track.road[stage.start..stage.end])
                        .any(|(candidate, prior)| candidate[..2] != prior[..2])
                {
                    let exit = witness.exit;
                    let [ax, az] = exit.heading;
                    let [bx, bz] = target.heading;
                    let angle = (ax * bz - az * bx).atan2(ax * bx + az * bz).abs();
                    let speed = exit.speed_m_s.max(target.speed_m_s);
                    let yaw = exit.yaw_rate.abs().max(target.yaw_rate.abs()).max(0.16);
                    let displacement = (exit.position[0] - target.position[0]).hypot(exit.position[1] - target.position[1]);
                    let energy_gap = target.speed_m_s.powi(2) - exit.speed_m_s.powi(2);
                    let braking = self.long_grip * self.chassis.gravity[1].abs() / self.chassis.mass;
                    let acceleration = dynamics.as_ref().map_or(braking, |(drive, _)| {
                        let (pull, drag) = drive.acceleration(f64::from(exit.speed_m_s).powi(2));
                        (pull - drag) as f32
                    });
                    let speed_distance = energy_gap.abs() / (2. * if energy_gap > 0. {
                        acceleration.max(0.2)
                    } else { braking.max(0.2) });
                    let length = f64::from((0.48 * speed + (displacement + speed * angle / yaw).max(speed_distance)).max(16.));
                    if distance[stage.end] + length < distance[finish]
                        && let Some((track, plan)) = join_timed_suffix((&branch.track, &branch.plan),
                            (&reference.track, &reference.plan), &distance, stage.end as f32, length)
                        && valid_route_edits(&plan, (track.road.len() - 1) as f32, route.shift_model.gear_count, route.max_ticks)
                    {
                        let joined = Branch { id: serial, track, plan };
                        result.continuation_joins += 1;
                        result.slower_continuation_joins += usize::from(!incomplete);
                        if let Some(joined_times) = self.full_window_times(route, releases, &joined, launch, &options, false)? {
                            result.successful_joins += 1;
                            if finish_times.as_ref().is_none_or(|full| compare(&joined_times, full).is_lt()) {
                                finish_times = Some(joined_times);
                                joined_branch = Some(joined);
                                serial += 1;
                            }
                        }
                    }
                }
                let Some(finish_times) = finish_times else { continue; };
                if !qualified || compare(&finish_times, &times).is_lt()
                    && finish_times.iter().sum::<f64>() < times.iter().sum() {
                    qualified = true;
                    times = finish_times;
                    winner = Some(joined_branch.unwrap_or_else(|| branch.clone()));
                }
            }
            for (_, id, times_s, exit, _) in apex {
                if !options.has_budget(full_reserve) { break; }
                let (track, plan) = trials[id].clone();
                let branch = Branch { id: serial, track, plan };
                let Some(finish_times) = self.full_window_times(route, releases, &branch, launch, &options, false)? else {
                    continue;
                };
                if !qualified || compare(&finish_times, &times).is_lt()
                    && finish_times.iter().sum::<f64>() < times.iter().sum() {
                    qualified = true;
                    times = finish_times;
                    winner = Some(branch);
                    let (parent, temperature, apex) = lineage[id];
                    result.apex_improvement = Some(Survivor {
                        id: serial, parent, times_s, exit, temperature, source: "apex", apex, next_gate_times_s: None,
                    });
                    serial += 1;
                }
            }
            report.sectors.push(result);
            if let Some([from, to]) = gates {
                if times.is_empty() {
                    eprintln!("gate window {from}–{to}: {} surviving exits, full route pending", next.len());
                } else {
                    eprintln!("gate window {from}–{to}: {} surviving exits, best complete {:.3} s", next.len(), worst_finish(&times));
                }
            }
            if next.is_empty() { break; }
            frontier = next;
        }
        if let Some(branch) = winner {
            self.track = Some(branch.track);
            route.plans[0] = branch.plan;
            report.winning_branch = Some(branch.id);
        } else if times.is_empty()
            && let Some(stage) = report.sectors.iter().rev().find(|stage| !stage.survivors.is_empty())
            && let Some([_, through]) = stage.gates
            && let Some(branch) = frontier.into_iter().next() {
            // Retain the deepest viable prefix for later repair. It has
            // no whole-route time until qualification succeeds.
            debug_assert_eq!(stage.survivors[0].id, branch.id);
            self.track = Some(branch.track);
            route.plans[0] = branch.plan;
            report.draft_through_gate = Some(through);
            report.nominal_draft_times_s = stage.survivors[0].times_s.clone();
        }
        report.selected_worst_s = worst_finish(&times);
        report.whole_route_clearance_qualified = margin.map(|_| qualified);
        Ok((times, report))
    }
}

#[cfg(test)]
#[test]
fn signed_bends_keep_opposite_apexes_in_the_same_window() {
    let metres: Vec<f32> = (0..=20).map(|i| 4. * i as f32).collect();
    let road: Vec<_> = metres.iter().map(|&s| {
        let s = f64::from(s);
        let heading = 0.032 * ((s - 10.).clamp(0., 20.) - (s - 42.).clamp(0., 20.));
        [0., s, heading.cos(), -heading.sin(), 0.]
    }).collect();
    let bends = signed_bends(&road, &metres, [0, metres.len() - 1]);
    assert_eq!(bends.iter().map(|bend| bend.side).collect::<Vec<_>>(), [1., -1.]);
    assert!(bends[0].last < bends[1].first);
}

#[cfg(test)]
#[test]
fn short_window_budget_checks_each_parent_and_apex_before_earlier_trial_ids() {
    let apex = ApexChoice { station: 4., line_fraction: 0.3, entry_inside: false,
        exit_inside: true, compact: false, controls: "feedback" };
    let lineage = [(7, Some(0.), None), (7, None, None), (7, Some(0.3), None),
        (8, Some(0.), None), (8, None, None), (8, Some(0.3), Some(apex))];
    let scores = [None, Some(11.), Some(10.), Some(12.), Some(10.2), Some(10.1)];
    let ids = window_shortlist(&scores, &lineage, [7, 8].into_iter(), 2);
    assert_eq!(ids, [2, 4, 5, 0, 3, 1]);
}

#[cfg(test)]
#[test]
fn flying_approach_span_uses_measured_speed_grip_and_distance() {
    let road: Vec<_> = [0., 10., 28., 31., 55., 80., 117., 150.].map(|x| [x, 0., 0., 1., 0.]).to_vec();
    assert_eq!(flying_approach_station(&road, 7, 20., 9.), 6);
    assert_eq!(flying_approach_station(&road, 7, 30., 9.), 5);
    assert_eq!(flying_approach_station(&road, 7, 30., 4.), 1);
    assert_eq!(flying_approach_station(&road, 7, 60., 4.), 0);
}

#[cfg(test)]
#[test]
fn flying_window_cannot_trade_away_start_speed_for_a_shorter_lap() {
    let gate = crate::route_bound::Gate::sector([0., 0., 1., 0., 0.], [-5., 5.]);
    let gates = [gate.clone(), gate];
    let timing = Timing::Flying { start_gate: 0, entry_floor: 50., release_xz: [0.; 2] };
    let mut row = RouteEvaluation {
        time_s: Some(110.), start_crossing_s: Some(25.), start_crossing_speed_m_s: Some(49.),
        progress_index: 80., tick: 7000, first_off_asphalt: None, peak_sideslip_deg: 0.,
        gates_crossed: 2, split_time_s: None, missed_split_s: None, trace: None, min_clearance_m: None,
        first_outside_edges: None, wheel_minimum_m: None, tracking: None,
    };
    assert_eq!(timing.time(&row, &gates, None), None);
    row.start_crossing_speed_m_s = Some(50.);
    assert_eq!(timing.time(&row, &gates, None), Some(85.));
    assert_eq!(timing.time(&row, &gates[..1], None), None);
    row.time_s = Some(116.);
    row.start_crossing_s = Some(31.);
    assert_eq!(timing.time(&row, &gates, None), Some(85.));
}

#[cfg(test)]
#[test]
fn gate_windows_overlap_and_include_the_finish_once() {
    assert_eq!(gate_ranges(46, [10, 5]), [[0, 10], [5, 15], [10, 20], [15, 25], [20, 30],
        [25, 35], [30, 40], [35, 45], [40, 46]]);
    assert_eq!(gate_ranges(10, [10, 5]), [[0, 10]]);
}

#[cfg(test)]
#[test]
fn small_corner_batches_cover_all_strategies() {
    let mut covered = [false; STRATEGIES.len()];
    for member in 0..12 {
        covered[corner_strategy(member, 12).0] = true;
    }
    assert!(covered.into_iter().all(|seen| seen));
}

#[cfg(test)]
#[test]
fn apex_choices_remain_ordered_when_the_reference_is_near_the_exit() {
    let [early, reference, late] = apex_positions([10., 14., 34., 35., 42.]);
    assert!(14. < early && early < reference && reference < late && late < 35.);
}

#[cfg(test)]
#[test]
fn clipping_checks_the_actual_turn_and_the_control_knots() {
    let stage = Stage { start: 700, end: 750, corners: Vec::new() };
    let mut corner = Sector { turn: [760., 770.], start: 740, end: 790,
        apex_knots: [740., 760., 768., 777., 790.] };
    assert!(clip(corner, &stage).is_none());
    corner.turn[0] = 748.;
    let clipped = clip(corner, &stage).unwrap();
    assert_eq!(clipped.turn, [748., 750.]);
    assert!(clipped.apex_knots.windows(2).all(|pair| pair[0] + 0.25 <= pair[1]));
}

#[cfg(all(test, feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
#[test]
fn circuit_combination_copies_both_lines_and_controls_in_disjoint_windows() {
    let track = Track { road: vec![[0., 0., 0., 1., 55.]; 20], edges: vec![[-4., 4.]; 20],
        wheels: [[0.; 2]; WHEELS], offset: 0., speed_offset: 0., shift_offset: 0., finish_index: Some(19) };
    let baseline = [RouteEdit(0., 19., 1., 0., false, 0., 0., 0., None, None)];
    let trial = |from, to, at: usize, x| {
        let mut changed = track.clone();
        changed.road[at][0] = x;
        let edit = RouteEdit(from, to, 0., 0.5, false, 0., 0., 0., None, None);
        CircuitTrial { track: changed, plan: overlay_route(&baseline, &[edit]), changed: Some([from, to]) }
    };
    let first = trial(2., 6., 3, 1.);
    let second = trial(10., 14., 12, -1.);
    let third = trial(16., 18., 17, 2.);
    let joined = CircuitTrial::combine([&third, &first, &second].into_iter(), (&track, &baseline)).unwrap();
    assert_eq!(joined.track.road[3][0], 1.);
    assert_eq!(joined.track.road[12][0], -1.);
    assert_eq!(joined.track.road[17][0], 2.);
    assert_eq!(joined.track.road[8], track.road[8]);
    assert_eq!(joined.plan.iter().map(|edit| (edit.0, edit.1, edit.3)).collect::<Vec<_>>(),
        [(0., 2., 0.), (2., 6., 0.5), (6., 10., 0.), (10., 14., 0.5), (14., 16., 0.),
            (16., 18., 0.5), (18., 19., 0.)]);
    let overlap = trial(5., 9., 7, -1.);
    assert!(CircuitTrial::combine([&first, &second, &overlap].into_iter(), (&track, &baseline)).is_none());
}
