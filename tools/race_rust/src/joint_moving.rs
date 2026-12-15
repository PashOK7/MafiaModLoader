use super::joint_pairs::{Entry, Geometry, observed_route, trace_route};
use super::joint_throttle::pedal_interruptions;
use super::joint_validation::SavedPolicy;
use super::*;
use serde_json::{Value, json};
use std::cmp::Ordering;
use std::num::NonZeroUsize;
use std::sync::Arc;
use std::time::{Duration, Instant};

#[path = "joint_moving_review.rs"]
mod review;
#[path = "joint_moving_body.rs"]
mod body;
#[path = "joint_residual_search.rs"]
mod residual;

#[derive(Deserialize)]
pub struct MovingRequest {
    geometry: Geometry,
    gates: Vec<Gate>,
    shift_model: crate::fleet::ShiftModel,
    max_ticks: usize,
    base: SavedPolicy,
    #[serde(default)]
    continuation_challenger: Option<SavedPolicy>,
    entry: Entry,
    through_gate: usize,
    #[serde(default)]
    handoff_gate: Option<usize>,
    #[serde(default)]
    preserve_through_gate: Option<usize>,
    #[serde(default)]
    witness: Option<MotionWitness>,
    #[serde(default)]
    reuse_measured_base: bool,
    #[serde(default)]
    handoff_prefix: Option<HandoffGuide>,
    #[serde(default)]
    keep_handoff: bool,
    #[serde(default)]
    brake_preview_through: Option<usize>,
    #[serde(default)]
    qualify_entries: Vec<Entry>,
    #[serde(default)]
    qualify_pace: bool,
    #[serde(default)]
    edit_through_gate: Option<usize>,
    #[serde(default)]
    body_constraint: Option<body::BodyConstraint>,
    #[serde(default)]
    review: Option<review::Stage>,
    #[serde(default)]
    work_trials: Option<NonZeroUsize>,
    #[serde(default)]
    linked_frontier: bool,
    #[serde(default)]
    review_start: usize,
    #[serde(default)]
    review_sampling: Option<residual::Sampling>,
}

#[derive(Deserialize)]
struct HandoffGuide {
    road: Vec<[f32; 5]>,
    edges: Vec<[f32; 2]>,
    #[serde(default)]
    actions: Option<Vec<RouteEdit>>,
}

impl HandoffGuide {
    fn shared_preview(&self, metres: &[f64], from: usize, speed: f32, preview_tracking: bool)
        -> SearchResult<(f64, usize, usize)> {
        if !preview_tracking || self.road.len() != self.edges.len() || self.road.len() <= from
            || self.road.iter().flatten().chain(self.edges.iter().flatten()).any(|x| !x.is_finite())
        {
            return Err("joining a moving approach requires its complete incoming preview guide".into());
        }
        let reach = f64::from(crate::fleet::steering_preview_distance(speed));
        let origin = metres[from];
        let overlap = metres.partition_point(|&s| s < origin - reach).saturating_sub(1);
        let shared = metres.partition_point(|&s| s <= origin + reach);
        if shared >= self.road.len() || shared >= metres.len() {
            return Err("the incoming guide must extend beyond the handoff's steering preview".into());
        }
        Ok((reach, overlap, shared))
    }

    fn same_geometry(&self, base: &Track, overlap: usize, shared: usize) -> bool {
        (overlap..=shared).all(|i| self.road[i][..4] == base.road[i][..4] && self.edges[i] == base.edges[i])
    }
}

#[derive(Deserialize)]
struct MotionWitness {
    start_gate: usize,
    positions: Vec<[f32; 2]>,
}

fn witnessed_crossing(positions: &[[f32; 2]], gate: &Gate, after: f64, stop: usize) -> Option<(usize, f64)> {
    let begin = after.floor() as usize;
    let stop = stop.min(positions.len() - 1);
    (begin..stop).find_map(|i| {
        let fraction = gate.crossing(positions[i], positions[i + 1])?;
        (i as f64 + fraction >= after).then_some((i, fraction))
    })
}

fn motion_offsets(witness: &MotionWitness, ribbon: &FlyingRibbon, gates: &[Gate], stations: &[usize])
    -> SearchResult<Vec<Option<f64>>> {
    let positions = &witness.positions;
    if !(2..=24_000).contains(&positions.len()) || witness.start_gate.saturating_add(1) >= stations.len()
        || positions.iter().flatten().any(|value| !value.is_finite())
    {
        return Err("a motion witness needs finite samples across ordered scoring gates".into());
    }
    let mut after = 0.;
    let passages = gates[witness.start_gate..stations.len()].iter().map(|gate| {
        let (i, fraction) = witnessed_crossing(positions, gate, after, positions.len() - 1)
            .ok_or("the motion witness misses an ordered scoring gate")?;
        after = i as f64 + fraction;
        Ok(after)
    }).collect::<Result<Vec<_>, &str>>()?;
    let mut offsets = vec![None; ribbon.road.len()];
    for (band, samples) in stations[witness.start_gate..].windows(2).zip(passages.windows(2)) {
        let mut after = samples[0].floor();
        let stop = samples[1].ceil() as usize + 1;
        for i in band[0]..band[1] {
            let gate = Gate::sector(ribbon.road[i], ribbon.edges[i]);
            let Some((tick, fraction)) = witnessed_crossing(positions, &gate, after, stop) else { continue; };
            let [x, z, nx, nz, _] = ribbon.road[i];
            let p = joint_shape::mix(positions[tick].map(f64::from), positions[tick + 1].map(f64::from), fraction);
            offsets[i] = Some((p[0] - x) * nx + (p[1] - z) * nz);
            after = tick as f64 + fraction;
        }
    }
    Ok(offsets)
}

fn linked_turns(track: &Track, stations: &[usize]) -> Vec<f64> {
    let points: Vec<_> = track.road.iter().map(|row| [f64::from(row[0]), f64::from(row[1])]).collect();
    stations.windows(2).chain(stations.windows(3))
        .map(|pair| joint_shape::counterturn(&points[pair[0]..=pair[pair.len() - 1]])).collect()
}

fn excess_turn(track: &Track, stations: &[usize], reference: &[f64]) -> f64 {
    linked_turns(track, stations).into_iter().zip(reference).map(|(angle, &baseline)| (angle - baseline).max(0.)).sum()
}

fn pace_order(a: &RouteEvaluation, b: &RouteEvaluation) -> Ordering {
    match (clean_time(a), clean_time(b)) {
        (Some(time_a), Some(time_b)) => time_b.total_cmp(&time_a),
        (Some(_), None) => Ordering::Greater,
        (None, Some(_)) => Ordering::Less,
        (None, None) => a.gates_crossed.cmp(&b.gates_crossed)
            .then_with(|| a.progress_index.total_cmp(&b.progress_index)),
    }
}

fn clean_time(run: &RouteEvaluation) -> Option<f64> {
    run.time_s.filter(|time| run.first_off_asphalt.is_none() && time.is_finite() && *time >= 0.)
}

#[derive(Clone, Copy, Serialize)]
struct Passage {
    time_s: f64,
    speed_m_s: f64,
}

impl Passage {
    fn order(self, other: Self, by_speed: bool) -> Ordering {
        let time = self.time_s.total_cmp(&other.time_s);
        let speed = other.speed_m_s.total_cmp(&self.speed_m_s);
        if by_speed { speed.then(time) } else { time.then(speed) }
    }
}

fn prefix_passage(run: &RouteEvaluation, gates: &[Gate], start: &State) -> Option<Passage> {
    passage_with_state(run, gates, start).map(|(passage, _)| passage)
}

fn passage_with_state<'a>(run: &'a RouteEvaluation, gates: &[Gate], start: &State) -> Option<(Passage, &'a RouteTrace)> {
    let [x, _, z] = start.position;
    let mut before = [x, z];
    let mut speed_before = start.speed;
    let mut gate = 0;
    for (tick, step) in run.trace.as_deref()?.iter().enumerate() {
        if run.first_off_asphalt.is_some_and(|off| off <= tick + 1) { return None; }
        let mut previous_fraction = 0.;
        while let Some(fraction) = gates.get(gate)?.crossing(before, step.position) {
            if fraction < previous_fraction { break; }
            previous_fraction = fraction;
            gate += 1;
            if gate == gates.len() {
                return Some((Passage {
                    time_s: (tick as f64 + fraction) * STEP,
                    speed_m_s: f64::from(speed_before) + fraction * (f64::from(step.speed) - f64::from(speed_before)),
                }, step));
            }
        }
        before = step.position;
        speed_before = step.speed;
    }
    None
}

#[test]
fn handoff_retains_distinct_early_and_fast_passages() {
    let early = Passage { time_s: 19., speed_m_s: 38. };
    let fast = Passage { time_s: 19.1, speed_m_s: 41. };
    assert!(early.order(fast, false).is_lt());
    assert!(fast.order(early, true).is_lt());
}

fn preserves_passage(candidate: &RouteEvaluation, baseline: &RouteEvaluation) -> bool {
    clean_time(candidate).is_some() || clean_time(baseline).is_none()
        && (candidate.gates_crossed > baseline.gates_crossed || candidate.gates_crossed == baseline.gates_crossed
            && candidate.progress_index >= baseline.progress_index)
}

#[derive(Clone, Copy)]
struct MatchedPace {
    worst_delta: f64,
    total_delta: f64,
}

impl MatchedPace {
    fn new(delta: f64) -> Self {
        Self { worst_delta: delta, total_delta: delta }
    }

    fn add(&mut self, delta: f64) {
        self.worst_delta = self.worst_delta.max(delta);
        self.total_delta += delta;
    }

    fn compare(self, other: Self) -> Ordering {
        self.worst_delta.total_cmp(&other.worst_delta)
            .then_with(|| self.total_delta.total_cmp(&other.total_delta))
    }
}

#[test]
fn matched_pace_does_not_promote_a_gain_that_slows_another_release() {
    let mut quick_on_primary = MatchedPace::new(-1.0);
    quick_on_primary.add(0.3);
    let unchanged = MatchedPace::new(0.0);
    let mut clean_gain = MatchedPace::new(-0.2);
    clean_gain.add(-0.1);
    assert!(clean_gain.compare(unchanged).is_lt());
    assert!(unchanged.compare(quick_on_primary).is_lt());
}

#[derive(Clone)]
struct MeasuredPolicy {
    policy: Policy,
    run: Arc<RouteEvaluation>,
    counterturn: f64,
    body_contacts: usize,
}

impl MeasuredPolicy {
    fn tracking_order(&self, other: &Self, footprint: f32) -> Ordering {
        if clean_time(&self.run).is_none() || clean_time(&other.run).is_none() {
            return pace_order(&self.run, &other.run);
        }
        let error = |run: &RouteEvaluation| run.tracking.map_or(f32::INFINITY, |s| (s.peak_m - footprint).max(0.));
        error(&other.run).total_cmp(&error(&self.run))
            .then_with(|| other.counterturn.total_cmp(&self.counterturn))
            .then_with(|| pace_order(&self.run, &other.run))
    }

    fn report_policy(&self, id: &str) -> Value {
        json!({"id": id, "road": self.policy.track.road, "edges": self.policy.track.edges, "actions": self.policy.actions})
    }
}

fn pulse(t: f64, skew: f64) -> f64 {
    (4. * t * (1. - t)).powi(3) * (1. + skew * (2. * t - 1.))
}

fn rebuild_linked_guide(problem: &Problem<'_>, parent: &Policy, window: Window, motion: Option<&[Option<f64>]>) -> Policy {
    let rows = window.from..=window.to;
    let mut bounds = problem.bounds[rows.clone()].to_vec();
    let mut offsets: Vec<_> = rows.clone().map(|i| problem.ribbon.edges[i][0] - f64::from(parent.track.edges[i][0])).collect();
    let last = bounds.len() - 1;
    // Keep the existing position and tangent at both ends of the linked guide.
    for i in [0, 1, last - 1, last] { bounds[i] = [offsets[i]; 2]; }
    let iterations = if let Some(motion) = motion {
        let begin = problem.metres[window.from];
        let end = problem.metres[window.to];
        let taper = (end - begin) * 0.24;
        for i in window.from + 2..window.to - 1 {
            let Some(witnessed) = motion[i] else { continue; };
            let travelled = problem.metres[i];
            let weight = smooth(((travelled - begin).min(end - travelled) / taper).min(1.));
            let offset = &mut offsets[i - window.from];
            *offset += weight * (witnessed - *offset);
        }
        128
    } else { 512 };
    let fit = crate::fleet::lap_line_from(&problem.ribbon.road[rows], &bounds, 0.001, offsets, iterations);
    let mut candidate = parent.clone();
    for (i, offset) in (window.from + 2..window.to - 1).zip(fit.into_iter().skip(2)) {
        problem.set_offset(&mut candidate.track, i, offset);
    }
    candidate.actions = super::aggressive::release_controls(&parent.actions, window.from as f32, window.to as f32);
    candidate
}

fn fit_linked_guide(problem: &Problem<'_>, parent: &Policy, window: Window, motion: Option<&[Option<f64>]>) -> Option<Policy> {
    let fitted = rebuild_linked_guide(problem, parent, window, motion);
    let rows = window.from + 2..window.to - 1;
    fitted.track.road[rows.clone()].iter().zip(&parent.track.road[rows]).any(|(a, b)| a[..2] != b[..2])
        .then_some(fitted)
}

fn join_weight(t: f64) -> f64 {
    t.powi(3) * (10. + t * (-15. + 6. * t))
}

#[test]
fn joined_guide_uses_exact_ends_without_an_offset_or_slope_jump() {
    assert_eq!(join_weight(0.), 0.);
    assert_eq!(join_weight(0.5), 0.5);
    assert_eq!(join_weight(1.), 1.);
    assert!(join_weight(0.001) < 1.0e-7);
    assert!(1. - join_weight(0.999) < 1.0e-7);
}

fn join_approach(problem: &Problem<'_>, base: &Policy, prefix: &HandoffGuide, overlap: usize, first: usize,
                 shared: usize, end: usize) -> SearchResult<Policy> {
    use super::aggressive::release_controls;

    let mut policy = base.clone();
    let start_m = problem.metres[shared];
    let length = problem.metres[end] - start_m;
    let first_station = if prefix.actions.is_some() { 0 } else { overlap };
    for i in first_station..end {
        let [x, z, nx, nz, _] = problem.ribbon.road[i];
        let row = prefix.road[i];
        let offset = problem.ribbon.edges[i][0] - f64::from(prefix.edges[i][0]);
        let same_corridor = (problem.ribbon.edges[i][1] - f64::from(prefix.edges[i][1]) - offset).abs() < 0.002;
        if !same_corridor || (f64::from(row[0]) - x - offset * nx).hypot(f64::from(row[1]) - z - offset * nz) >= 0.002 {
            return Err("the incoming guide must use the same surveyed stations and wheel corridor".into());
        }
        if i <= shared {
            if prefix.actions.is_some() {
                policy.track.road[i] = row;
            } else {
                policy.track.road[i][..4].copy_from_slice(&row[..4]);
            }
            policy.track.edges[i] = prefix.edges[i];
        } else {
            let t = (problem.metres[i] - start_m) / length;
            let existing = problem.ribbon.edges[i][0] - f64::from(base.track.edges[i][0]);
            let joined = offset + join_weight(t) * (existing - offset);
            let [low, high] = problem.bounds[i];
            if !(low..=high).contains(&joined) {
                return Err("the joined approach leaves the swept wheel corridor".into());
            }
            problem.set_offset(&mut policy.track, i, joined);
        }
    }
    policy.actions = if let Some(incoming) = &prefix.actions {
        let mut actions = release_controls(incoming, shared as f32, f32::INFINITY);
        actions.extend(release_controls(&base.actions, 0., end as f32));
        actions
    } else {
        release_controls(&base.actions, first as f32, end as f32)
    };
    Ok(policy)
}

fn interrupted_power(trace: &[RouteTrace], window: Window) -> Vec<[f32; 3]> {
    let samples: Vec<_> = trace.iter()
        .filter(|row| (window.from as f32..window.to as f32).contains(&row.command_phase))
        .map(|row| [row.command_phase, row.gas_command, row.brake_command]).collect();
    let spans: Vec<_> = pedal_interruptions(&samples).into_iter()
        .map(|gap| [samples[*gap.start()][0], samples[*gap.end()][0]]).collect();
    spans.iter().enumerate().map(|(i, &[start, release])| {
        let next = spans.get(i + 1).map_or(window.to as f32, |span| span[0]);
        [start, release, next.max(release)]
    }).collect()
}

fn exit_power_span(spans: &[[f32; 3]], finish: f32, id: usize) -> Option<[f32; 2]> {
    let &[start, release, next] = spans.get(id.checked_rem(spans.len())?)?;
    let fraction = (0.5 + 0.5 * noise(id, 113)) as f32;
    let begin = start + fraction * (release - start);
    let end = if id.is_multiple_of(2) { next } else { finish };
    (begin < end).then_some([begin, end])
}

fn staged_gears(span: [f32; 2], gear: u8, trace: &[RouteTrace], drive: &Drive, id: usize, gas: f32) -> Vec<RouteEdit> {
    let [begin, end] = span;
    let make = |a, b, gear| RouteEdit(a, b, gas, 0., false, 0., 0., 0., Some(GearRequest::Spatial(gear)), None);
    let bias = 1. + 0.12 * noise(id, 17);
    let current = usize::from(gear);
    let within = |row: &&RouteTrace| row.command_phase > begin && row.command_phase < end;
    // On the approach the higher gear can already make more torque, before the
    // downshift is legal. Look for an upshift only on the far side of the speed minimum.
    let minimum = trace.iter().filter(within).min_by(|a, b| a.speed.total_cmp(&b.speed));
    if current < drive.ratios.len() && let Some(minimum) = minimum
        && let Some(split) = trace.iter().filter(within).find_map(|row| {
            let speed = f64::from(row.speed);
            (row.command_phase > minimum.command_phase
                && drive.wheel_torque(speed, current + 1) > bias * drive.wheel_torque(speed, current))
                .then_some(row.command_phase)
        }) {
        return vec![make(begin, split, gear), make(split, end, gear + 1)];
    }
    vec![make(begin, end, gear)]
}

fn approach_power_span(event: [f32; 3], id: usize) -> Option<[f32; 2]> {
    let [start, release, _] = event;
    let end = start + (0.5 + 0.5 * noise(id, 91)) as f32 * (release - start);
    (start < end).then_some([start, end])
}

fn shift_events(trace: &[RouteTrace], window: Window) -> Vec<usize> {
    trace.windows(2).enumerate().filter_map(|(i, rows)| {
        let [before, after] = [&rows[0], &rows[1]];
        (before.gear != after.gear && before.gear > 0 && after.gear > 0
            && (window.from as f32..window.to as f32).contains(&after.command_phase)).then_some(i + 1)
    }).collect()
}

fn observed_windows(trace: &[RouteTrace], whole: Window, stations: &[usize]) -> Vec<Window> {
    let turns = interrupted_power(trace, whole).into_iter().map(|[begin, release, _]| [begin, release]);
    let shifts = shift_events(trace, whole).into_iter().map(|i| [trace[i].command_phase; 2]);
    let mut windows = Vec::new();
    for [begin, end] in turns.chain(shifts) {
        let before = stations.partition_point(|&station| (station as f32) < begin);
        let after = stations.partition_point(|&station| (station as f32) <= end);
        let from = stations[before.saturating_sub(2)].max(whole.from);
        let to = stations[(after + 1).min(stations.len() - 1)].min(whole.to);
        if to > from + KNOTS && (from != whole.from || to != whole.to)
            && !windows.iter().any(|w: &Window| w.from == from && w.to == to)
        {
            windows.push(Window { from, to, gates: whole.gates });
        }
    }
    windows
}

fn revised_shift(trace: &[RouteTrace], window: Window, shifts: &[usize], id: usize) -> Option<RouteEdit> {
    retime_shift(trace, window, shifts, id, |row| row.gear)
}

fn retime_shift(trace: &[RouteTrace], window: Window, shifts: &[usize], id: usize,
                gear_at: impl Fn(&RouteTrace) -> usize) -> Option<RouteEdit> {
    let n = (id / 2).checked_rem(shifts.len())?;
    let at = shifts[n];
    let before = &trace[at - 1];
    let after = &trace[at];
    let start = (window.from as f32).max(n.checked_sub(1).map_or(0., |i| trace[shifts[i]].command_phase));
    let finish = shifts.get(n + 1).map_or(window.to as f32, |&i| trace[i].command_phase);
    let (begin, end, gear) = if id.is_multiple_of(2) {
        // Request the observed lower or higher gear earlier. The native
        // gearbox still decides the first tick on which the request is legal.
        let fraction = (0.5 + 0.5 * noise(id, 107)) as f32;
        (start + (before.command_phase.max(start) - start) * fraction, finish, gear_at(after))
    } else {
        // Test keeping the currently engaged gear through its recorded shift
        // and recovery. The ordinary physical pedals stay active.
        let fraction = (0.5 + 0.5 * noise(id, 109)) as f32;
        (before.command_phase.max(start), after.command_phase + (finish - after.command_phase) * fraction, gear_at(before))
    };
    (begin < end).then_some(RouteEdit(begin, end, -1., 0., false, 0., 0., 0.,
        Some(GearRequest::Spatial(gear as u8)), None))
}

fn braking_downshifts(trace: &[RouteTrace], shifts: &[usize], interruptions: &[[f32; 3]], window: Window)
    -> Vec<RouteEdit>
{
    shifts.iter().enumerate().filter_map(|(i, &tick)| {
        let [before, after] = [&trace[tick - 1], &trace[tick]];
        if after.gear >= before.gear { return None; }
        let [start, _, next] = interruptions.iter().rev().copied()
            .find(|&[start, _, next]| start < before.command_phase && after.command_phase < next)?;
        let end = shifts.get(i + 1).map_or(next, |&tick| trace[tick].command_phase.min(next));
        let start = start.max(window.from as f32);
        (start < end).then_some(RouteEdit(start, end, -1., 0., false, 0., 0., 0.,
            Some(GearRequest::Spatial(after.gear as u8)), None))
    }).collect()
}

fn temporary_gear_holds(trace: &[RouteTrace], window: Window) -> Vec<RouteEdit> {
    let switches = trace.windows(2).enumerate().filter_map(|(i, rows)| {
        (rows[0].selected_gear != rows[1].selected_gear).then_some(i + 1)
    }).collect::<Vec<_>>();
    let mut holds = Vec::new();
    for (i, pair) in switches.windows(2).enumerate() {
        let [first, returning] = [pair[0], pair[1]];
        let before = &trace[first - 1];
        let original = before.selected_gear;
        if original == 0 || before.gear != original || trace[returning].selected_gear != original
            || before.command_phase < window.from as f32 { continue; }
        let next = switches.get(i + 2).copied().unwrap_or(trace.len());
        let end = trace.get(next).map_or(window.to as f32, |row| row.command_phase.min(window.to as f32));
        if trace[returning].command_phase >= end { continue; }
        let recovered = trace[returning..next].iter().find(|row| row.gear == original && row.clutch >= before.clutch)
            .map_or(end, |row| row.command_phase.min(end));
        for until in [recovered, end] {
            let hold = RouteEdit(before.command_phase, until, -1., 0., false, 0., 0., 0.,
                Some(GearRequest::Spatial(original as u8)), None);
            if !holds.contains(&hold) { holds.push(hold); }
        }
    }
    holds
}

fn straight_proposals(problem: &Problem<'_>, base: &Policy, trace: &[RouteTrace], window: Window)
    -> Vec<(Window, Policy)>
{
    let speed_near = |station| trace.get(trace.partition_point(|row| row.phase < station as f32))
        .or_else(|| trace.last()).map_or(0., |row| row.speed);
    let mut proposals = Vec::new();
    for &[start, stop] in &problem.straights {
        let from = start.max(window.from);
        let to = stop.min(window.to);
        if to <= from + KNOTS { continue; }
        let [begin, end] = [from, to].map(|i| problem.metres[i]);
        let available = (end - begin) * 0.5;
        let [lead, exit] = [from, to].map(|i|
            f64::from(crate::fleet::steering_preview_distance(speed_near(i))).min(available));
        let point = |i: usize| [f64::from(base.track.road[i][0]), f64::from(base.track.road[i][1])];
        let road = &problem.ribbon.road[from..=to];
        let bounds = &problem.bounds[from..=to];
        let Some(chord) = chord_offsets(road, bounds, point(from), point(to)) else { continue; };
        let mut trial = base.clone();
        for i in from + 1..to {
            let station = problem.metres[i];
            let weight = join_weight(((station - begin) / lead).min((end - station) / exit).min(1.));
            let old = problem.ribbon.edges[i][0] - f64::from(base.track.edges[i][0]);
            problem.set_offset(&mut trial.track, i, old + weight * (chord[i - from] - old));
        }
        if trial.track.road[from..=to] != base.track.road[from..=to] {
            proposals.push((Window { from, to, ..window }, trial));
        }
    }
    proposals
}

fn observed_proposals(problem: &Problem<'_>, base: &Policy, trace: &[RouteTrace], window: Window)
    -> Vec<(&'static str, Policy)>
{
    let holds = temporary_gear_holds(trace, window);
    let straights = straight_proposals(problem, base, trace, window);
    let mut alternatives = Vec::new();
    for hold in &holds {
        alternatives.push(("keep-gear-through-return", Policy {
            track: base.track.clone(), actions: overlay_route(&base.actions, &[*hold]),
        }));
    }
    for (support, straight) in straights {
        // A combined proposal should vary controls on the changed line.
        // Disjoint changes remain available as individual descendants.
        for hold in holds.iter().filter(|hold| hold.0 < support.to as f32 && hold.1 > support.from as f32) {
            alternatives.push(("straight-and-keep-gear", Policy {
                track: straight.track.clone(), actions: overlay_route(&straight.actions, &[*hold]),
            }));
        }
        alternatives.push(("straight-at-speed", straight));
    }
    alternatives
}

#[test]
fn temporary_shift_proposal_keeps_gear_through_recovery_and_preserves_power() {
    let row = |phase, gear, selected_gear, clutch| RouteTrace {
        command_phase: phase, gear, selected_gear, clutch, ..RouteTrace::default()
    };
    let trace = [row(3., 2, 2, 1.), row(4., 2, 3, 0.7), row(6., 3, 3, 0.7),
        row(7., 3, 2, 0.7), row(8., 2, 2, 0.7), row(10., 2, 2, 1.), row(14., 2, 3, 0.7)];
    let holds = temporary_gear_holds(&trace, Window { from: 2, to: 16, gates: 1 })
        .into_iter().filter(|edit| edit.8 == Some(GearRequest::Spatial(2))).collect::<Vec<_>>();
    assert_eq!(holds.len(), 2);
    assert_eq!([holds[0].0, holds[0].1, holds[1].1], [3., 10., 14.]);
    let controls = [RouteEdit(2., 16., 0.8, 0.2, false, 0., 0., 0., None, None)];
    let joined = overlay_route(&controls, &holds[..1]);
    assert_eq!([joined[1].2, joined[1].3], [0.8, 0.2]);
    assert!(matches!(joined[1].8, Some(GearRequest::Spatial(2))));
}

#[test]
fn observed_shift_proposals_advance_or_hold_without_replacing_pedals() {
    let row = |command_phase, gear| RouteTrace { command_phase, gear, ..RouteTrace::default() };
    let trace = [row(3., 3), row(8., 3), row(9., 2), row(11., 2), row(13., 3)];
    let window = Window { from: 4, to: 16, gates: 1 };
    let shifts = shift_events(&trace, window);
    let advance = revised_shift(&trace, window, &shifts, 0).unwrap();
    assert!((4. ..=8.).contains(&advance.0) && advance.1 == 13. && advance.2 == -1.);
    assert!(matches!(advance.8, Some(GearRequest::Spatial(2))));
    let hold = revised_shift(&trace, window, &shifts, 3).unwrap();
    assert!(hold.0 == 11. && (13. ..=16.).contains(&hold.1) && hold.2 == -1.);
    assert!(matches!(hold.8, Some(GearRequest::Spatial(2))));
    assert!(matches!(revised_shift(&trace, window, &shifts, 1).unwrap().8, Some(GearRequest::Spatial(3))));
    assert!(matches!(revised_shift(&trace, window, &shifts, 2).unwrap().8, Some(GearRequest::Spatial(3))));
}

#[test]
fn power_proposals_can_begin_after_braking_started() {
    let spans = [[14., 28., 36.]];
    let trials: Vec<_> = (0..32).map(|id| exit_power_span(&spans, 50., id).unwrap()).collect();
    assert!(trials.iter().all(|&[begin, end]| (14. ..=28.).contains(&begin) && [36., 50.].contains(&end)));
    assert!(trials.iter().any(|&[begin, _]| begin > 25.));
    assert_eq!(exit_power_span(&[], 50., 0), None);
    assert!((0..32).all(|id| approach_power_span(spans[0], id)
        .is_some_and(|[begin, end]| begin == 14. && (14. ..=28.).contains(&end))));
}

fn smooth_trial(problem: &Problem<'_>, parent: &Policy, window: Window, breaks: &[f64; KNOTS + 1],
                id: usize, paired: bool) -> Option<Policy> {
    let supports = [[0, 6], [0, 3], [1, 4], [2, 5], [3, 6], [0, 5], [1, 6]];
    let [a, b] = supports[id % supports.len()];
    let start = breaks[a];
    let end = breaks[b];
    let side = usize::from((id / supports.len()).is_multiple_of(2));
    let sign = if side == 0 { -1. } else { 1. };
    let skew = 0.6 * noise(id, 17);
    let lobe = |s: f64, start: f64, end: f64, skew: f64| {
        if start < s && s < end { pulse((s - start) / (end - start), skew) } else { 0. }
    };
    let proposals: Vec<_> = (window.from + 1..window.to).filter_map(|i| {
        let s = problem.metres[i];
        let basis = if paired {
            let split = 2 + id % 3;
            let first = lobe(s, breaks[0], breaks[split + 1], skew);
            let last = lobe(s, breaks[split - 1], breaks[KNOTS], -skew);
            sign * (first + noise(id, 127) * last)
        } else { sign * lobe(s, start, end, skew) };
        if basis == 0. { return None; }
        let old = problem.ribbon.edges[i][0] - f64::from(parent.track.edges[i][0]);
        let room = (basis.signum() * (problem.bounds[i][usize::from(basis > 0.)] - old)).max(0.);
        Some((i, old, basis, room))
    }).collect();
    // Scale the entire pulse to fit the physical corridor. Clamping individual knots creates sharp joins.
    let amount = proposals.iter().map(|&(_, _, basis, room)| room / basis.abs()).fold(f64::INFINITY, f64::min);
    if !amount.is_finite() || amount <= 0. { return None; }
    let amount = amount * [0.2, 0.55, 0.85][id % 3];
    let mut trial = parent.clone();
    let mut changed = false;
    for (i, old, basis, _) in proposals {
        problem.set_offset(&mut trial.track, i, old + amount * basis);
        changed |= trial.track.road[i][..2] != parent.track.road[i][..2];
    }
    if !changed { return None; }
    trial.actions = super::aggressive::release_controls(&parent.actions, window.from as f32, window.to as f32);
    Some(trial)
}

impl Scene {
    pub fn search_joint_moving(&mut self, encoded: &[u8], request: MovingRequest, image: &Path,
                               seconds: u64) -> SearchResult<Value> {
        let range = request.entry.next_gate..request.through_gate.saturating_add(1);
        if seconds == 0 || !(1..=12_000).contains(&request.max_ticks) || range.is_empty() || range.end > request.gates.len() {
            return Err("moving search needs a time budget and an ordered scoring horizon".into());
        }
        if request.review_sampling.is_some_and(|sampling| {
            !matches!(request.review, Some(review::Stage::PoweredControls)) || sampling.budget < 2
        }) {
            return Err("review_sampling needs the powered_controls review and at least two proposals".into());
        }
        let handoff_count = request.handoff_gate.map(|gate| {
            if !(range.start..request.through_gate).contains(&gate)
                || request.review.is_some_and(|stage| !stage.scores_handoff()) {
                return Err("a moving handoff needs a scored gate before its continuation and a compatible search");
            }
            Ok(gate - range.start + 1)
        }).transpose()?;
        let ribbon = request.geometry.ribbon()?;
        let wheels = ribbon.wheels.map(|row| row.map(|n| n as f32));
        let base = request.base.policy(wheels, ribbon.road.len(), &request.shift_model, request.max_ticks)?;
        self.track = Some(base.track.clone());
        let (packed, driver, release) = request.entry.prepare(self, &base)?;
        let body = request.body_constraint.map(body::BodyConstraint::compile).transpose()?;
        let qualification = request.qualify_entries.iter().map(|entry| {
            if entry.next_gate != range.start {
                return Err("qualification entries must use the same ordered gates".into());
            }
            entry.prepare(self, &base)
        }).collect::<SearchResult<Vec<_>>>()?;
        let contact_review = request.review.is_some_and(review::Stage::matched_review);
        if (!qualification.is_empty() || body.is_some())
            && (!request.keep_handoff || (request.review.is_some() && (!contact_review || body.is_some()))) {
            return Err("release and body qualification require a broad search with a retained handoff".into());
        }
        if request.qualify_pace && qualification.is_empty() {
            return Err("matched pace requires more than one measured release".into());
        }
        let route = WholeRoute { gates: request.gates, split_limit: None, measure_wheel_clearance: true,
            max_ticks: request.max_ticks, shift_model: request.shift_model, plans: vec![], launches: vec![],
            trace_policy: None, initial_pedal: 0., steering_transition: 0.75, tick_brake: None };
        let problem = Problem::new(self, &ribbon, &route, true)?;
        if problem.control_mode != ControlMode::Independent { return Err("moving search requires independent controls".into()); }
        let stations = gate_stations(&ribbon.road, &route.gates[..range.end])?;
        let from = driver.phase.ceil() as usize;
        let edit_gate = request.edit_through_gate.unwrap_or(request.through_gate);
        if !range.contains(&edit_gate) {
            return Err("the edit horizon must end at a scored gate".into());
        }
        let to = stations[edit_gate];
        if to <= from + KNOTS || to >= ribbon.road.len() - 1 {
            return Err("moving search needs a measured entry before its finish and guide beyond the finish".into());
        }
        let mut editable_from = if let Some(gate) = request.preserve_through_gate {
            if !range.contains(&gate) || gate == request.through_gate {
                return Err("the protected prefix must end at an earlier scored gate".into());
            }
            from.max(stations[gate])
        } else { from };
        let join = request.handoff_prefix.as_ref().map(|prefix| {
            let at = release.state.as_ref().ok_or("the join requires a measured moving state")?;
            let (reach, overlap, shared) = prefix.shared_preview(&problem.metres, from, at.speed, self.preview_tracking)?;
            Ok::<_, Box<dyn std::error::Error>>((prefix, reach, overlap, shared))
        }).transpose()?;
        let retained_handoff = if request.keep_handoff {
            let (prefix, _, overlap, shared) = join.ok_or("keeping the handoff requires the incoming guide")?;
            let shared = shared.max(request.brake_preview_through.unwrap_or(shared));
            if shared >= prefix.road.len() || shared >= ribbon.road.len() {
                return Err("the incoming guide must cover the committed braking preview".into());
            }
            if !prefix.same_geometry(&base.track, overlap, shared) {
                return Err("keeping the handoff requires the current control preview guide".into());
            }
            // Every proposal family starts its edits beyond the geometry
            // already used by the controllers at the handoff.
            editable_from = editable_from.max(shared);
            Some(shared)
        } else { None };
        if to <= editable_from + KNOTS { return Err("the protected prefix leaves no linked window to search".into()); }
        let motion = request.witness.as_ref().map(|witness| motion_offsets(witness, &ribbon, &route.gates, &stations)).transpose()?;
        let witnessed_stations = motion.as_ref().map(|offsets| offsets.iter().flatten().count());
        let shape_stations: Vec<_> = std::iter::once(from).chain(stations[range.clone()].iter().copied())
            .filter(|&station| station >= from).collect();
        let reference = linked_turns(&base.track, &shape_stations);
        let footprint = wheels.iter().map(|row| row[1].abs()).fold(0., f32::max);
        let whole = Window { from: editable_from, to, gates: range.end };
        let mut windows = vec![whole];
        windows.extend(linked_windows(&stations[..=edit_gate], to).filter_map(|window| {
            let start = window.from.max(editable_from);
            (window.to > start + KNOTS && (start != editable_from || window.to != to)).then_some(Window { from: start, ..window })
        }));
        let segment = observed_route(&route, range.clone());
        let settings = serde_json::to_vec(&json!({"geometry": {"road": ribbon.road, "wheels": ribbon.wheels},
            "gates": route.gates, "shift_model": route.shift_model, "max_ticks": route.max_ticks,
            "wheel_streams": [release.rng], "finish_index": ribbon.road.len() - 1}))?;
        let mut gpu = ColdGpu::open_bytes(encoded, &settings, image, true)?;
        if !request.keep_handoff && let Some((prefix, reach, overlap, shared)) = join {
            let protected_end = request.preserve_through_gate.map_or(to, |_| editable_from);
            let limit = prefix.road.len().saturating_sub(1).min(protected_end);
            let shared = shared.max(request.brake_preview_through.unwrap_or(shared));
            if shared >= limit {
                return Err("the incoming guide must extend beyond the retained control preview".into());
            }
            if let Some(actions) = &prefix.actions
                && !valid_route_edits(actions, (ribbon.road.len() - 1) as f32, route.shift_model.gear_count, route.max_ticks)
            {
                return Err("the incoming guide has invalid controls".into());
            }
            let mut candidates = vec![("incumbent", base.clone(), 0)];
            let spans = [("half-preview", 0.5), ("one-preview", 1.), ("two-previews", 2.),
                         ("three-previews", 3.), ("four-previews", 4.)];
            let count = if prefix.actions.is_some() { spans.len() } else { 3 };
            for (name, scale) in spans.into_iter().take(count) {
                let end = problem.metres.partition_point(|&s| s < problem.metres[shared] + scale * reach).min(limit);
                if end > shared && !candidates.iter().any(|entry| entry.2 == end) {
                    if let Ok(candidate) = join_approach(&problem, &base, prefix, overlap, from.saturating_sub(1), shared, end) {
                        candidates.push((name, candidate, end));
                    }
                }
            }
            if candidates.len() == 1 { return Err("no continuous approach fit in the surveyed wheel corridor".into()); }
            let profiles = candidates.iter().map(|(_, p, _)| (p.track.road.as_slice(), p.track.edges.as_slice(), p.actions.as_slice()));
            let actions = vec![PreviewAction::default(); candidates.len()];
            let (scores, _, timing) = gpu.screen_observed_profiles((&base.track.road, &base.track.edges), profiles,
                &packed, driver, &actions, Some(range.clone()), route.steering_transition, false, None)?;
            let mut results = Vec::new();
            for ((name, policy, end), score) in candidates.into_iter().zip(scores) {
                let evaluation = trace_route(self, &segment, &policy, &release)?;
                results.push(json!({"name": name, "end": end, "rust": evaluation,
                    "cuda": {"gates": score.outcome.gates, "time_s": score.outcome.time_s,
                             "off_asphalt": score.outcome.off_asphalt},
                    "policy": {"id":name, "road":policy.track.road, "edges":policy.track.edges, "actions":policy.actions}}));
            }
            return Ok(json!({"preview_reach_m": reach, "overlap_from": overlap, "shared_through": shared,
                "timing": timing, "candidates": results}));
        }
        let energy_preview = route.shift_model.longitudinal.energy_preview;
        if request.reuse_measured_base && motion.is_none() {
            return Err("retaining a measured baseline requires a native motion witness".into());
        }
        let refit = if energy_preview && !request.reuse_measured_base && request.review.is_none()
            && handoff_count.is_none()
            && qualification.is_empty() && body.is_none() {
            fit_linked_guide(&problem, &base, whole, motion.as_deref())
        } else {
            None
        };
        let result = trace_route(self, &segment, &base, &release)?;
        if request.reuse_measured_base && (clean_time(&result).is_none() || result.gates_crossed != range.len()) {
            return Err("the measured baseline must complete the current search horizon".into());
        }
        if let Some(trace) = result.trace.as_ref() {
            for candidate in observed_windows(trace, whole, &stations) {
                if !windows.iter().any(|w| w.from == candidate.from && w.to == candidate.to) {
                    windows.push(candidate);
                }
            }
        }
        if let Some(stage) = request.review {
            let challenger = request.continuation_challenger.as_ref().map(|saved| {
                saved.policy(wheels, ribbon.road.len(), &route.shift_model, route.max_ticks)
            }).transpose()?;
            if matches!(stage, review::Stage::ContinuationRepair) && challenger.is_none() {
                return Err("continuation repair requires a challenger policy and a reference".into());
            }
            let incoming_end = retained_handoff.unwrap_or(from);
            if let Some(challenger) = &challenger
                && (challenger.track.road[..=incoming_end] != base.track.road[..=incoming_end]
                    || challenger.track.edges[..=incoming_end] != base.track.edges[..=incoming_end]) {
                return Err("the challenger must preserve the incoming geometry".into());
            }
            let context = review::Context { problem: &problem, segment: &segment, range, windows: &windows,
                packed: &packed, driver, release: &release, qualification: &qualification, handoff_count,
                motion: motion.as_deref(), challenger: challenger.as_ref(), search_start: request.review_start,
                search_trials: request.work_trials.map(NonZeroUsize::get), sampling: request.review_sampling };
            let mut reviewed = context.run(self, &mut gpu, stage, whole, base, result)?;
            reviewed["handoff_shared_through"] = json!(retained_handoff);
            return Ok(reviewed);
        }
        let baseline = serde_json::to_value(&result)?;
        let floors = qualification.iter().map(|(_, _, sample)| trace_route(self, &segment, &base, sample))
            .collect::<SearchResult<Vec<_>>>()?;
        let matched_reference = request.qualify_pace.then(|| {
            std::iter::once(&result).chain(&floors).map(|row| {
                clean_time(row).filter(|_| row.gates_crossed == range.len())
                    .ok_or("matched pace requires a clean reference on every release")
            }).collect::<Result<Vec<_>, _>>()
        }).transpose()?;
        let mut best_matched = MatchedPace::new(0.);
        let baseline_body_contacts = body.as_ref().map_or(0, |body| body.contacts(&result, &release)
            + qualification.iter().zip(&floors).map(|((_, _, sample), floor)| body.contacts(floor, sample)).sum::<usize>());
        let mut best = MeasuredPolicy { policy: base, run: Arc::new(result), counterturn: 0.,
            body_contacts: baseline_body_contacts };
        let mut best_tracking = best.clone();
        let mut other_seed = None;
        let mut refit_seed = None;
        if let Some(policy) = refit {
            let run = Arc::new(trace_route(self, &segment, &policy, &release)?);
            let counterturn = excess_turn(&policy.track, &shape_stations, &reference);
            let candidate = MeasuredPolicy { policy, run, counterturn, body_contacts: 0 };
            let quicker = pace_order(&candidate.run, &best.run).is_gt();
            refit_seed = Some(json!({"time_s": candidate.run.time_s, "gates": candidate.run.gates_crossed,
                "off_asphalt": candidate.run.first_off_asphalt, "initial_pace_choice": quicker}));
            if candidate.tracking_order(&best_tracking, footprint).is_gt() {
                best_tracking = candidate.clone();
            }
            // Both initial lines can lead to different viable continuations.
            // The refit is a measured proposal and the weaker seed still
            // receives an exploratory parent slot on the opening sweep.
            other_seed = Some(if quicker { std::mem::replace(&mut best, candidate) } else { candidate });
        }
        let mut history = Vec::new();
        let mut timing = ScreenTiming::default();
        let (mut trials, mut clean, mut powered_clean, mut round, mut empty_windows) = (0, 0, 0, 0, 0);
        let (mut exit_trials, mut exit_clean) = (0, 0);
        let (mut witness_trials, mut witness_clean) = (0, 0);
        let (mut approach_trials, mut approach_clean) = (0, 0);
        let (mut recovery_trials, mut recovery_clean) = (0, 0);
        let (mut revised_trials, mut revised_clean) = (0, 0);
        let mut qualified_trials = 0;
        let mut prefix_trials = 0;
        let mut captured_prefix_trials = 0;
        let mut prefix_improvements = 0;
        let mut prefixes: Vec<Option<(f64, MeasuredPolicy)>> = vec![None; range.len()];
        let handoff_passage = |candidate: &MeasuredPolicy| {
            let count = handoff_count?;
            if candidate.body_contacts != 0 || candidate.run.gates_crossed != range.len()
                || clean_time(&candidate.run).is_none() {
                return None;
            }
            prefix_passage(&candidate.run, &segment.gates[..count], release.state.as_ref()?)
        };
        let initial_handoff = handoff_passage(&best).map(|passage| (passage, best.clone()));
        let mut handoff = [initial_handoff.clone(), initial_handoff];
        let started = Instant::now();
        let budget = Duration::from_secs(seconds);
        // A work allowance includes complete proposal batches and their
        // confirmations. Time remains a measurement in that mode.
        while request.work_trials.map_or_else(|| started.elapsed() < budget, |target| trials < target.get()) {
            let window_index = round % windows.len();
            let window = windows[window_index];
            let sweep = round / windows.len();
            let split_end = stations.partition_point(|&station| station <= window.to);
            let split = (request.linked_frontier && (range.start + 1..range.end).contains(&split_end))
                .then(|| split_end - range.start);
            // Interleave parents across windows so an exploratory parent
            // cannot occupy an entire sweep before pace refinement resumes.
            let parent_slot = if request.linked_frontier { (sweep + window_index) % 4 } else { sweep % 2 };
            let parent = if parent_slot == 2 {
                let before_middle = stations.partition_point(|&station| station <= (window.from + window.to) / 2)
                    .saturating_sub(range.start).min(prefixes.len());
                prefixes[..before_middle].iter().rev().chain(split.and_then(|count| prefixes.get(count - 1)))
                    .find_map(|branch| branch.as_ref().map(|(_, parent)| parent)).unwrap_or(&best)
            } else if parent_slot == 1 { &best_tracking }
            else if parent_slot == 3 && handoff_count.is_some() {
                handoff[(sweep + window_index / 4) % 2].as_ref().map_or(&best, |(_, parent)| parent)
            } else if parent_slot == 3 && sweep == 0 {
                other_seed.as_ref().unwrap_or(&best)
            } else { &best };
            let breaks = problem.control_breaks(&parent.policy.track, window);
            let fitted = fit_linked_guide(&problem, &parent.policy, window, None);
            let witness = motion.as_deref().and_then(|offsets| fit_linked_guide(&problem, &parent.policy, window, Some(offsets)));
            let trace = parent.run.trace.as_deref().unwrap_or_default();
            let interruptions = interrupted_power(trace, window);
            let shifts = shift_events(trace, window);
            let mut field = Vec::new();
            let mut powered = Vec::new();
            let mut exit_powered = Vec::new();
            let mut witnessed = Vec::new();
            let mut approach_powered = Vec::new();
            let mut recovery_gears = Vec::new();
            let mut revised_gears = Vec::new();
            let mut shift_proposal = sweep * 16;
            if request.linked_frontier {
                for gear in braking_downshifts(trace, &shifts, &interruptions, window) {
                    let track = &parent.policy.track;
                    field.push(Policy { track:track.clone(), actions:overlay_route(&parent.policy.actions, &[gear]) });
                    if let Some(fit) = &fitted {
                        field.push(Policy { track:fit.track.clone(), actions:overlay_route(&fit.actions, &[gear]) });
                    }
                }
                let len = field.len();
                for flags in [&mut powered, &mut exit_powered, &mut witnessed, &mut approach_powered, &mut recovery_gears] {
                    flags.resize(len, false);
                }
                revised_gears.resize(len, true);
            }
            for sample in 0..32 {
                let id = round * 32 + sample;
                let motion_seed = sample % 4 == 1 && witness.is_some();
                let fit_seed = if motion_seed { witness.as_ref() } else if sample.is_multiple_of(4) { fitted.as_ref() } else { None };
                let seed = fit_seed.unwrap_or(&parent.policy);
                let policy = if sample < 2 && fit_seed.is_some() { fit_seed.cloned() }
                    else { smooth_trial(&problem, seed, window, &breaks, id, sample % 4 >= 2) };
                let Some(policy) = policy else { continue; };
                let cut = problem.metres.partition_point(|&s| s < breaks[1 + id % (KNOTS - 1)]).clamp(window.from + 1, window.to);
                let speed_event = id.checked_rem(interruptions.len()).map(|i| interruptions[i]);
                let late = (sample % 3 != 0).then(|| exit_power_span(&interruptions, window.to as f32, id)).flatten();
                let gear = (1 + (id / KNOTS) % route.shift_model.gear_count) as u8;
                let trials = if let Some(span) = late {
                    [(span, None), (span, Some(GearRequest::Spatial(gear)))]
                } else {
                    [([window.from as f32, cut as f32], None), ([window.from as f32, window.to as f32], None)]
                };
                for (i, (span @ [begin, end], target)) in trials.into_iter().enumerate() {
                    let approach = speed_event.and_then(|event| approach_power_span(event, id)).filter(|_| i == 0 && sample % 4 == 2);
                    let recovery = speed_event.filter(|&[start, _, next]| start < next && i == 1 && sample.is_multiple_of(2));
                    let revised = if i == 1 && sample % 4 >= 2 {
                        let proposal = revised_shift(trace, window, &shifts, shift_proposal);
                        shift_proposal += 1;
                        proposal
                    } else { None };
                    let combined = revised.and(late).filter(|_| matches!(sample % 8, 3 | 6));
                    let commands = match (approach, revised, combined, recovery, target) {
                        (Some([a, b]), _, _, _, _) => vec![RouteEdit(a, b, 1., 0., false, 0., 0., 0., None, None)],
                        (_, Some(shift), Some([a, b]), _, _) =>
                            overlay_route(&[shift], &[RouteEdit(a, b, 1., 0., false, 0., 0., 0., None, None)]),
                        (_, Some(shift), _, _, _) => vec![shift],
                        (_, _, _, Some([start, _, next]), _) => staged_gears([start, next], gear, trace, &problem.drive, id, -1.),
                        (_, _, _, _, Some(GearRequest::Spatial(gear))) if id.is_multiple_of(2) =>
                            staged_gears(span, gear, trace, &problem.drive, id, 1.),
                        _ => vec![RouteEdit(begin, end, 1., 0., false, 0., 0., 0., target, None)],
                    };
                    field.push(Policy { track: policy.track.clone(), actions: overlay_route(&policy.actions, &commands) });
                    powered.push(combined.is_some() || recovery.is_none() && revised.is_none());
                    exit_powered.push(combined.is_some()
                        || late.is_some() && approach.is_none() && recovery.is_none() && revised.is_none());
                    witnessed.push(motion_seed);
                    approach_powered.push(approach.is_some());
                    recovery_gears.push(recovery.is_some() && revised.is_none());
                    revised_gears.push(revised.is_some());
                }
                field.push(policy);
                powered.push(false);
                exit_powered.push(false);
                witnessed.push(motion_seed);
                approach_powered.push(false);
                recovery_gears.push(false);
                revised_gears.push(false);
            }
            let observed_start = field.len();
            let observed = observed_proposals(&problem, &parent.policy, trace, window);
            let families: Vec<_> = observed.iter().map(|(name, _)| *name).collect();
            field.extend(observed.into_iter().map(|(_, policy)| policy));
            let remaining = request.work_trials.map_or(usize::MAX, |target| target.get() - trials);
            if request.linked_frontier { field.truncate(remaining); }
            for flags in [&mut powered, &mut exit_powered, &mut witnessed, &mut approach_powered,
                          &mut recovery_gears, &mut revised_gears] {
                flags.resize(field.len(), false);
            }
            if field.is_empty() {
                empty_windows += 1;
                if empty_windows >= windows.len() { break; }
                round += 1;
                continue;
            }
            empty_windows = 0;
            let actions = vec![PreviewAction::default(); field.len()];
            let profiles = field.iter().map(|p| (p.track.road.as_slice(), p.track.edges.as_slice(), p.actions.as_slice()));
            let handoff_split = handoff_count.filter(|_| split.is_none() || round % 2 == 0);
            let captured_split = handoff_split.or(split).filter(|_| gpu.captures_observed_split());
            let (scores, _, measured) = gpu.screen_observed_profiles_at_split((&parent.policy.track.road, &parent.policy.track.edges),
                profiles, &packed, driver, &actions, Some(range.clone()), route.steering_transition, false, None, captured_split)?;
            timing.add(&measured);
            let mut prefix_order = Vec::new();
            if captured_split.is_some() && captured_split == split {
                captured_prefix_trials += scores.len();
                prefix_order.extend(scores.iter().enumerate().filter_map(|(id, row)| {
                    (row.split_s >= 0. && row.split_s.is_finite()).then_some((id, row.split_s))
                }));
            } else if let Some(count) = split.filter(|_| captured_split.is_none()) {
                let ids: Vec<_> = (0..field.len()).skip(sweep % 3).step_by(3)
                    .take(remaining.saturating_sub(field.len())).collect();
                if !ids.is_empty() {
                    let prefix_actions = vec![PreviewAction::default(); ids.len()];
                    let profiles = ids.iter().map(|&i| {
                        let p = &field[i];
                        (p.track.road.as_slice(), p.track.edges.as_slice(), p.actions.as_slice())
                    });
                    let (results, _, measured) = gpu.screen_observed_profiles((&parent.policy.track.road, &parent.policy.track.edges),
                        profiles, &packed, driver, &prefix_actions, Some(range.start..range.start + count),
                        route.steering_transition, false, None)?;
                    timing.add(&measured);
                    prefix_trials += ids.len();
                    trials += ids.len();
                    prefix_order = ids.into_iter().zip(results).filter_map(|(id, row)| {
                        let score = row.outcome;
                        (score.gates as usize == count && score.off_asphalt == 0 && score.time_s.is_finite()
                            && score.time_s >= 0.).then_some((id, score.time_s))
                    }).collect();
                }
            }
            prefix_order.sort_by(|a, b| a.1.total_cmp(&b.1));
            let mut admissible = vec![true; scores.len()];
            let mut matched = matched_reference.as_ref().map(|reference| scores.iter().map(|score|
                MatchedPace::new(score.outcome.time_s - reference[0])).collect::<Vec<_>>());
            for (i, ((packed, driver, _), floor)) in qualification.iter().zip(&floors).enumerate() {
                let profiles = field.iter().map(|p| (p.track.road.as_slice(), p.track.edges.as_slice(), p.actions.as_slice()));
                let (scores, _, measured) = gpu.screen_observed_profiles((&parent.policy.track.road, &parent.policy.track.edges),
                    profiles, packed, *driver, &actions, Some(range.clone()), route.steering_transition, false, None)?;
                timing.add(&measured);
                for (id, (admit, score)) in admissible.iter_mut().zip(scores).enumerate() {
                    let result = score.outcome;
                    *admit &= if clean_time(floor).is_some() {
                        result.gates as usize == range.len() && result.off_asphalt == 0
                            && result.time_s.is_finite() && result.time_s >= 0.
                    } else { result.gates as usize >= floor.gates_crossed };
                    if *admit && let (Some(scores), Some(reference)) = (&mut matched, &matched_reference) {
                        scores[id].add(result.time_s - reference[i + 1]);
                    }
                }
            }
            qualified_trials += admissible.iter().filter(|&&value| value).count();
            trials += field.len();
            let complete = |i: usize| {
                let value = scores[i].outcome;
                value.gates as usize == range.len() && value.off_asphalt == 0
                    && value.time_s.is_finite() && value.time_s >= 0.
            };
            clean += (0..scores.len()).filter(|&i| complete(i)).count();
            powered_clean += (0..scores.len()).filter(|&i| powered[i] && complete(i)).count();
            exit_trials += exit_powered.iter().filter(|&&late| late).count();
            exit_clean += (0..scores.len()).filter(|&i| exit_powered[i] && complete(i)).count();
            witness_trials += witnessed.iter().filter(|&&witness| witness).count();
            witness_clean += (0..scores.len()).filter(|&i| witnessed[i] && complete(i)).count();
            approach_trials += approach_powered.iter().filter(|&&trial| trial).count();
            approach_clean += (0..scores.len()).filter(|&i| approach_powered[i] && complete(i)).count();
            recovery_trials += recovery_gears.iter().filter(|&&trial| trial).count();
            recovery_clean += (0..scores.len()).filter(|&i| recovery_gears[i] && complete(i)).count();
            revised_trials += revised_gears.iter().filter(|&&trial| trial).count();
            revised_clean += (0..scores.len()).filter(|&i| revised_gears[i] && complete(i)).count();
            let mut order: Vec<_> = (0..scores.len()).filter(|&i| admissible[i]).collect();
            order.sort_unstable_by(|&a, &b| {
                let (x, y) = (scores[a].outcome, scores[b].outcome);
                complete(b).cmp(&complete(a)).then_with(|| y.gates.cmp(&x.gates))
                    .then_with(|| if complete(a) {
                        matched.as_ref().map_or_else(|| x.time_s.total_cmp(&y.time_s), |m| m[a].compare(m[b]))
                    }
                        else if qualification.is_empty() { y.tick.cmp(&x.tick) } else { y.progress.total_cmp(&x.progress) })
            });
            let turn: Vec<_> = field.iter().map(|policy| excess_turn(&policy.track, &shape_stations, &reference)).collect();
            let mut tracking_order = order.clone();
            tracking_order.sort_by(|&a, &b| complete(b).cmp(&complete(a)).then_with(|| {
                let x = scores[a].outcome.tracking.score();
                let y = scores[b].outcome.tracking.score();
                x.peak_m.total_cmp(&y.peak_m)
            }));
            let mut guide_order = order.clone();
            guide_order.sort_by(|&a, &b| complete(b).cmp(&complete(a)).then_with(|| turn[a].total_cmp(&turn[b])));
            let mut confirmed = vec![false; field.len()];
            let mut winners = [None; 2];
            let prefix_ids: Vec<_> = prefix_order.into_iter().filter(|&(id, _)| admissible[id]).take(3).map(|(id, _)| id).collect();
            let mut handoff_ids = Vec::new();
            if captured_split.is_some() && captured_split == handoff_count {
                let mut crossings: Vec<_> = (0..scores.len()).filter(|&id| {
                    admissible[id] && complete(id) && scores[id].split_s.is_finite()
                        && scores[id].split_s >= 0. && scores[id].split_s <= scores[id].outcome.time_s
                }).collect();
                crossings.sort_unstable_by(|&a, &b| scores[a].split_s.total_cmp(&scores[b].split_s));
                handoff_ids.extend(crossings.iter().copied().take(3));
                // A short legal continuation is a separate way to reach Rust confirmation.
                let continuation = |id: usize| scores[id].outcome.time_s - scores[id].split_s;
                crossings.sort_unstable_by(|&a, &b| continuation(a).total_cmp(&continuation(b)));
                handoff_ids.extend(crossings.into_iter().take(3));
            }
            for id in order.into_iter().take(5).chain(tracking_order.into_iter().take(5))
                .chain(guide_order.into_iter().take(3)).chain(prefix_ids.iter().copied()).chain(handoff_ids) {
                if std::mem::replace(&mut confirmed[id], true) { continue; }
                let policy = field[id].clone();
                let run = Arc::new(trace_route(self, &segment, &policy, &release)?);
                let mut trial = MeasuredPolicy { policy, run, counterturn: turn[id], body_contacts: 0 };
                let mut speed_order = pace_order(&trial.run, &best.run);
                let tracking_order = trial.tracking_order(&best_tracking, footprint);
                let prefix_gain = split.filter(|_| prefix_ids.contains(&id)).and_then(|count| {
                    let time = prefix_passage(&trial.run, &segment.gates[..count], release.state.as_ref()?)?.time_s;
                    prefixes[count - 1].as_ref().is_none_or(|(old, _)| time < *old).then_some((count - 1, time))
                });
                let passage = handoff_passage(&trial);
                let handoff_gain = passage.is_some_and(|passage| handoff.iter().enumerate().any(|(slot, item)| {
                    item.as_ref().is_none_or(|(old, _)| passage.order(*old, slot == 1).is_lt())
                }));
                if body.is_none() && matched_reference.is_none() && !speed_order.is_gt() && !tracking_order.is_gt()
                    && prefix_gain.is_none() && !handoff_gain { continue; }
                if body.is_some() && !preserves_passage(&trial.run, &best.run) { continue; }
                let mut trial_matched = matched_reference.as_ref().and_then(|reference| clean_time(&trial.run)
                    .filter(|_| trial.run.gates_crossed == range.len()).map(|now| MatchedPace::new(now - reference[0])));
                if matched_reference.is_some() && trial_matched.is_none() { continue; }
                if let Some(body) = &body {
                    trial.body_contacts = body.contacts(&trial.run, &release);
                    if trial.body_contacts > best.body_contacts.max(best_tracking.body_contacts) { continue; }
                }
                let mut preserves = true;
                for (i, ((_, _, sample), floor)) in qualification.iter().zip(&floors).enumerate() {
                    let result = trace_route(self, &segment, &trial.policy, sample)?;
                    if !preserves_passage(&result, floor) {
                        preserves = false;
                        break;
                    }
                    if let (Some(pace), Some(reference)) = (&mut trial_matched, &matched_reference) {
                        let Some(now) = clean_time(&result).filter(|_| result.gates_crossed == range.len()) else {
                            preserves = false;
                            break;
                        };
                        pace.add(now - reference[i + 1]);
                    }
                    if let Some(body) = &body { trial.body_contacts += body.contacts(&result, sample); }
                }
                if !preserves { continue; }
                if let Some(pace) = trial_matched {
                    speed_order = best_matched.compare(pace).then(speed_order);
                }
                if let Some((gate, time)) = prefix_gain {
                    prefixes[gate] = Some((time, trial.clone()));
                    prefix_improvements += 1;
                }
                if let Some(passage) = passage.filter(|_| trial.body_contacts == 0) {
                    for (slot, item) in handoff.iter_mut().enumerate() {
                        if item.as_ref().is_none_or(|(old, _)| passage.order(*old, slot == 1).is_lt()) {
                            *item = Some((passage, trial.clone()));
                        }
                    }
                }
                let faster = best.body_contacts.cmp(&trial.body_contacts).then(speed_order).is_gt();
                let closer = best_tracking.body_contacts.cmp(&trial.body_contacts).then(tracking_order).is_gt();
                if faster {
                    best = trial.clone();
                    if let Some(pace) = trial_matched { best_matched = pace; }
                    winners[0] = Some(id);
                }
                if closer {
                    best_tracking = trial;
                    winners[1] = Some(id);
                }
            }
            for (slot, (id, current)) in winners.into_iter().zip([&best, &best_tracking]).enumerate() {
                if let Some(id) = id {
                    let retained_for = ["pace", "tracking"][slot];
                    history.push(json!({"batch": round, "window": [window.from, window.to], "rust_s": current.run.time_s,
                        "observed_proposal": id.checked_sub(observed_start).and_then(|i| families.get(i).copied()),
                        "cuda_s": complete(id).then_some(scores[id].outcome.time_s), "gates": current.run.gates_crossed,
                        "off_asphalt": current.run.first_off_asphalt, "tracking": current.run.tracking,
                        "body_contacts": current.body_contacts,
                        "approach_power": approach_powered[id], "recovery_gears": recovery_gears[id],
                        "revised_shift": revised_gears[id],
                        "extra_counterturn_deg": current.counterturn, "retained_for": retained_for,
                        "wall_s": started.elapsed().as_secs_f64()}));
                    eprintln!("moving batch {round}, {retained_for}: {:?} s, {}/{} gates, {} body hits, {trials} CUDA trials",
                        current.run.time_s, current.run.gates_crossed, range.len(), current.body_contacts);
                }
            }
            round += 1;
        }
        let finalists = [&best.policy, &best_tracking.policy];
        let (scores, _, final_timing) = gpu.screen_observed_profiles((&best.policy.track.road, &best.policy.track.edges),
            finalists.into_iter().map(|p| (p.track.road.as_slice(), p.track.edges.as_slice(), p.actions.as_slice())),
            &packed, driver, &[PreviewAction::default(); 2], Some(range.clone()), route.steering_transition, false, None)?;
        timing.add(&final_timing);
        let cuda = |i: usize| {
            let result = scores[i].outcome;
            json!({"gates": result.gates, "ticks": result.tick, "off_asphalt": result.off_asphalt,
                "time_s": result.time_s, "wheel_minimum_m": scores[i].wheel_minimum_m})
        };
        let mut receipt = json!({"entry_tick": request.entry.tick, "gate_range": [range.start, range.end], "batches": round, "energy_preview": energy_preview,
            "work_trials": request.work_trials, "cuda_trials": trials, "cuda_clean": clean, "powered_cuda_clean": powered_clean,
            "qualified_entries": 1 + qualification.len(), "qualified_cuda_trials": qualified_trials,
            "matched_pace": matched_reference.as_ref().map(|reference| json!({
                "worst_delta_s": best_matched.worst_delta, "mean_delta_s": best_matched.total_delta / reference.len() as f64})),
            "exit_power_trials": exit_trials, "exit_power_cuda_clean": exit_clean,
            "witnessed_stations": witnessed_stations, "witness_trials": witness_trials, "witness_cuda_clean": witness_clean,
            "approach_power_trials": approach_trials, "approach_power_cuda_clean": approach_clean,
            "recovery_gear_trials": recovery_trials, "recovery_gear_cuda_clean": recovery_clean,
            "revised_shift_trials": revised_trials, "revised_shift_cuda_clean": revised_clean, "windows": windows.len(),
            "timing": timing, "seconds": started.elapsed().as_secs_f64(), "preserve_through_gate": request.preserve_through_gate,
            "handoff_shared_through": retained_handoff,
            "history": history, "baseline": baseline, "rust": best.run.as_ref(),
            "baseline_body_contacts": baseline_body_contacts, "body_contacts": best.body_contacts,
            "shape": {"extra_counterturn_deg": best.counterturn, "tracking_footprint_m": footprint},
            "cuda": cuda(0), "policy": best.report_policy("moving-pace"),
            "tracking_alternative": {"rust": best_tracking.run.as_ref(), "cuda": cuda(1),
                "body_contacts": best_tracking.body_contacts,
                "extra_counterturn_deg": best_tracking.counterturn, "policy": best_tracking.report_policy("moving-tracking")}});
        receipt["refit_seed"] = json!(refit_seed);
        receipt["prefix_trials"] = json!(prefix_trials);
        receipt["captured_prefix_trials"] = json!(captured_prefix_trials);
        receipt["prefix_improvements"] = json!(prefix_improvements);
        if let Some(gate) = request.handoff_gate {
            let describe = |name, passage: Passage, candidate: &MeasuredPolicy| {
                let guard_s = clean_time(&candidate.run).unwrap();
                json!({"passage": passage, "guard_time_s": guard_s, "continuation_s": guard_s - passage.time_s,
                    "policy": candidate.report_policy(name)})
            };
            receipt["handoff"] = json!({"gate": gate, "guard_gate": request.through_gate,
                "selected": handoff_passage(&best).map(|p| describe("moving-pace", p, &best)),
                "earliest": handoff[0].as_ref().map(|(p, c)| describe("moving-earliest-handoff", *p, c)),
                "fastest_exit": handoff[1].as_ref().map(|(p, c)| describe("moving-fastest-exit", *p, c))});
        }
        Ok(receipt)
    }
}
