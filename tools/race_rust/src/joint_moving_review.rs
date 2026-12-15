use super::*;
use super::super::joint_throttle::full_throttle_candidates;
use crate::cuda_road::resident::JoinMotion;
use std::ops::Range;

#[derive(Clone, Copy, Deserialize, Serialize)]
#[serde(rename_all = "snake_case")]
pub(super) enum Stage {
    Gear,
    Apex,
    Continuity,
    Exit,
    Rotation,
    RotationRecovery,
    BrakePlacement,
    GripBrakePlacement,
    GripExit,
    GripLink,
    CoupledBrakeExit,
    MotionBrakeExit,
    CornerApproach,
    CornerApproachRefine,
    ContinuationRepair,
    EdgeCourse,
    LinkedCourse,
    PoweredLine,
    PoweredControls,
    ClutchDownshift,
    DirectShiftCold,
    DirectShiftGrip,
    ControlledDrift,
    Finish,
}

impl Stage {
    pub(super) fn scores_handoff(self) -> bool {
        matches!(self, Self::GripExit | Self::GripLink | Self::CoupledBrakeExit | Self::MotionBrakeExit | Self::CornerApproach
            | Self::CornerApproachRefine | Self::ContinuationRepair
            | Self::EdgeCourse | Self::LinkedCourse | Self::PoweredLine | Self::PoweredControls)
    }

    pub(super) fn matched_review(self) -> bool {
        self.scores_handoff() || matches!(self, Self::DirectShiftGrip | Self::ControlledDrift | Self::GripBrakePlacement)
    }
}

pub(super) struct Context<'a> {
    pub problem: &'a Problem<'a>,
    pub segment: &'a WholeRoute,
    pub range: Range<usize>,
    pub windows: &'a [Window],
    pub packed: &'a Value,
    pub driver: PreviewMemory,
    pub release: &'a RouteRelease,
    pub qualification: &'a [(Value, PreviewMemory, RouteRelease)],
    pub handoff_count: Option<usize>,
    pub motion: Option<&'a [Option<f64>]>,
    pub challenger: Option<&'a Policy>,
    pub search_start: usize,
    pub search_trials: Option<usize>,
    pub sampling: Option<residual::Sampling>,
}

struct Trial {
    name: &'static str,
    window: Window,
    policy: Policy,
}

#[derive(Clone, Copy, Default)]
struct PairedPassages {
    releases: usize,
    worst_split: f64,
    worst_guard: f64,
    min_guard_speed: f32,
}

#[derive(Clone, Copy, Default)]
struct PairedJoin {
    releases: usize,
    worst_drift_m: f32,
    worst_course_rad: f32,
    min_forward_gain_m_s: f32,
    min_speed_gain_m_s: f32,
}

fn join_difference(reference: JoinMotion, trial: JoinMotion) -> Option<[f32; 5]> {
    let valid = |motion: JoinMotion| motion.speed_m_s > 0. && motion.speed_m_s.is_finite()
        && motion.position.into_iter().chain(motion.velocity).all(f32::is_finite);
    if !valid(reference) || !valid(trial) { return None; }
    let speed = reference.velocity[0].hypot(reference.velocity[1]);
    if speed <= f32::EPSILON { return None; }
    let forward = reference.velocity.map(|value| value / speed);
    let dot = |a: [f32; 2], b: [f32; 2]| a[0] * b[0] + a[1] * b[1];
    let lateral = [forward[1], -forward[0]];
    let along = dot(trial.velocity, forward);
    let across = dot(trial.velocity, lateral);
    let displacement = [trial.position[0] - reference.position[0], trial.position[1] - reference.position[1]];
    let lookahead_s = crate::fleet::steering_preview_distance(reference.speed_m_s) / speed;
    let drift = dot(displacement, lateral) + across * lookahead_s;
    Some([drift, across.atan2(along), along - speed, trial.speed_m_s - reference.speed_m_s, lookahead_s])
}

impl PairedJoin {
    fn record(&mut self, reference: JoinMotion, trial: JoinMotion) {
        let Some([drift, course, forward, speed, _]) = join_difference(reference, trial) else { return; };
        if self.releases == 0 {
            self.min_forward_gain_m_s = forward;
            self.min_speed_gain_m_s = speed;
        }
        self.releases += 1;
        self.worst_drift_m = self.worst_drift_m.max(drift.abs());
        self.worst_course_rad = self.worst_course_rad.max(course.abs());
        self.min_forward_gain_m_s = self.min_forward_gain_m_s.min(forward);
        self.min_speed_gain_m_s = self.min_speed_gain_m_s.min(speed);
    }
}

#[test]
fn join_score_detects_a_velocity_mismatch_at_the_same_position() {
    let reference = JoinMotion { position: [1., 2.], velocity: [0., 20.], speed_m_s: 20. };
    let turned = JoinMotion { velocity: [2., 19.], speed_m_s: 19_f32.hypot(2.), ..reference };
    let faster = JoinMotion { velocity: [0., 21.], speed_m_s: 21., ..reference };
    let [drift, course, forward, _, time] = join_difference(reference, turned).unwrap();
    assert!((drift - 2. * time).abs() < 1e-6 && course > 0. && forward < 0.);
    let [drift, course, forward, speed, _] = join_difference(reference, faster).unwrap();
    assert_eq!([drift, course, forward, speed], [0., 0., 1., 1.]);
    assert!(join_difference(reference, JoinMotion { velocity: [0., f32::NAN], ..reference }).is_none());
}

impl PairedPassages {
    fn record(&mut self, split: f64, guard: f64, guard_speed: f32) {
        if self.releases == 0 {
            *self = Self { releases: 1, worst_split: split, worst_guard: guard, min_guard_speed: guard_speed };
            return;
        }
        self.releases += 1;
        self.worst_split = self.worst_split.max(split);
        self.worst_guard = self.worst_guard.max(guard);
        self.min_guard_speed = self.min_guard_speed.min(guard_speed);
    }

    fn compare(self, other: Self) -> Ordering {
        other.releases.cmp(&self.releases)
            .then_with(|| self.worst_guard.total_cmp(&other.worst_guard))
            .then_with(|| other.min_guard_speed.total_cmp(&self.min_guard_speed))
            .then_with(|| self.worst_split.total_cmp(&other.worst_split))
    }
}

#[test]
fn coupled_review_prioritizes_paired_follow_through() {
    let mut early = PairedPassages::default();
    early.record(-0.15, 0.05, 0.2);
    early.record(-0.08, -0.02, -0.1);
    let mut onward = PairedPassages::default();
    onward.record(0.01, -0.08, 0.5);
    onward.record(0.03, -0.02, 0.3);
    assert!(onward.compare(early).is_lt());
    assert_eq!(onward.worst_guard, -0.02);
    assert_eq!(onward.min_guard_speed, 0.3);
}

fn staged_downshifts(trace: &[RouteTrace], window: Window) -> Vec<RouteEdit> {
    let changes: Vec<_> = trace.windows(2).enumerate().filter_map(|(i, rows)| {
        (rows[0].selected_gear != rows[1].selected_gear).then_some(i + 1)
    }).collect();
    changes.windows(2).enumerate().filter_map(|(i, pair)| {
        let [first, next] = [pair[0], pair[1]];
        let [original, intermediate, target] = [&trace[first - 1], &trace[first], &trace[next]];
        // Compare a direct shift with the observed sequence even if the
        // temporary gear had time to engage. The rollout checks shift legality.
        if !(target.selected_gear > 0 && target.selected_gear < intermediate.selected_gear
            && intermediate.selected_gear < original.selected_gear) {
            return None;
        }
        let begin = original.command_phase;
        let end = changes.get(i + 2).map_or(window.to as f32, |&j| trace[j].command_phase).min(window.to as f32);
        (begin >= window.from as f32 && target.command_phase < end).then_some(
            RouteEdit(begin, end, -1., 0., false, 0., 0., 0., Some(GearRequest::Spatial(target.selected_gear as u8)), None))
    }).collect()
}

fn guide_trial(problem: &Problem<'_>, base: &Policy, window: Window, peak: usize,
               offset: f64, fraction: f64) -> Policy {
    let mut trial = base.clone();
    let [start, middle, end] = [window.from, peak, window.to].map(|i| problem.metres[i]);
    let current = |i: usize| problem.ribbon.edges[i][0] - f64::from(base.track.edges[i][0]);
    let delta = offset - current(peak);
    let support = |i: usize| {
        let s = problem.metres[i];
        let t = if s <= middle { (s - start) / (middle - start) } else { (end - s) / (end - middle) };
        join_weight(t)
    };
    let admissible = (window.from + 1..window.to).filter_map(|i| {
        let weight = support(i);
        let [lo, hi] = problem.bounds[i];
        let room = if delta < 0. { current(i) - lo } else { hi - current(i) };
        (weight > 0.).then(|| room.max(0.) / weight)
    }).fold(delta.abs(), f64::min);
    for i in window.from + 1..window.to {
        problem.set_offset(&mut trial.track, i, current(i) + delta.signum() * support(i) * fraction * admissible);
    }
    trial.actions = super::super::aggressive::release_controls(&base.actions, window.from as f32, window.to as f32);
    trial
}

fn survey_turn(problem: &Problem<'_>, i: usize, wheelbase: f64) -> f64 {
    let s = problem.metres[i];
    let from = problem.metres.partition_point(|&m| m < s - wheelbase).min(i - 1);
    let to = problem.metres.partition_point(|&m| m < s + wheelbase).clamp(i + 1, problem.metres.len() - 1);
    let [a, b, c] = [from, i, to].map(|j| problem.ribbon.road[j]);
    let [az, bz] = [(b[0] - a[0]).hypot(b[1] - a[1]), (c[0] - b[0]).hypot(c[1] - b[1])];
    b[2] * ((c[0] - b[0]) / bz - (b[0] - a[0]) / az) + b[3] * ((c[1] - b[1]) / bz - (b[1] - a[1]) / az)
}

fn fit_apex(problem: &Problem<'_>, base: &Policy, window: Window, peak: usize,
            target: f64, fraction: f64) -> Option<Policy> {
    let offset = problem.ribbon.edges[peak][0] - f64::from(base.track.edges[peak][0]);
    fit_anchors(problem, base, window, &[(peak, offset + (target - offset) * fraction)])
}

fn fit_anchors(problem: &Problem<'_>, base: &Policy, window: Window, anchors: &[(usize, f64)]) -> Option<Policy> {
    fit_anchored_line(problem, base, window, anchors, false)
}

fn fit_anchored_line(problem: &Problem<'_>, base: &Policy, window: Window,
                     anchors: &[(usize, f64)], survey_start: bool) -> Option<Policy> {
    let rows = window.from..=window.to;
    let mut bounds = problem.bounds[rows.clone()].to_vec();
    let mut offsets: Vec<_> = rows.clone().map(|i| problem.ribbon.edges[i][0] - f64::from(base.track.edges[i][0])).collect();
    let last = bounds.len() - 1;
    if anchors.iter().any(|&(i, target)| !(window.from + 2..window.to - 1).contains(&i)
        || target < problem.bounds[i][0] || target > problem.bounds[i][1]) { return None; }
    for i in [0, 1, last - 1, last] { bounds[i] = [offsets[i]; 2]; }
    if survey_start {
        // Only the two join tangents come from the incumbent. Solve the
        // interior from the surveyed ribbon and the new approach/turn/exit.
        for (offset, &[lo, hi]) in offsets.iter_mut().zip(&bounds) { *offset = 0_f64.clamp(lo, hi); }
    }
    for &(i, target) in anchors {
        offsets[i - window.from] = target;
        bounds[i - window.from] = [target; 2];
    }
    let fitted = crate::fleet::lap_line_from(&problem.ribbon.road[rows], &bounds, 0.001, offsets, 512);
    let mut trial = base.clone();
    for (i, &offset) in fitted[2..last - 1].iter().enumerate() {
        problem.set_offset(&mut trial.track, window.from + 2 + i, offset);
    }
    trial.actions = super::super::aggressive::release_controls(&base.actions, window.from as f32, window.to as f32);
    Some(trial)
}

fn preserve_pedals(base: &Policy, candidate: &Policy) -> Policy {
    Policy { track: candidate.track.clone(), actions: base.actions.clone() }
}

fn direct_shift_cold(problem: &Problem<'_>, base: &Policy, whole: Window, trace: &[RouteTrace], stage: Stage) -> Vec<Trial> {
    use super::super::aggressive::{metres_to_phase, phase_to_metres};

    let grip = stage.matched_review();
    let controlled_drift = matches!(stage, Stage::ControlledDrift);
    let Some(braking) = strongest_brake_episode(trace, whole) else { return Vec::new(); };
    let first = &braking[0];
    let first_tick = trace.iter().position(|row| std::ptr::eq(row, first)).unwrap();
    let onset = trace[..first_tick].iter().rev().take_while(|row| row.command_phase >= whole.from as f32
        && row.gas_command == 0.).last().unwrap_or(first).command_phase;
    let linked = &trace[first_tick..];
    let Some(lowest) = linked.iter().take_while(|row| row.command_phase < whole.to as f32)
        .filter(|row| row.gear > 0).min_by_key(|row| row.gear) else { return Vec::new(); };
    let (slow, onward, shift, reference_speed) = if lowest.gear < first.gear {
        let onward = linked.iter().find(|row| row.command_phase > lowest.command_phase && row.selected_gear > lowest.gear)
            .map_or(whole.to as f32, |row| row.command_phase);
        let shift = GearRequest::ClutchDownshift { clutch_downshift: lowest.gear as u8, hold_open: true };
        let [ratio, divisor] = problem.drive.ratios[lowest.gear as usize - 1];
        (lowest, onward, Some(shift), (problem.drive.curve[4][0] * divisor / ratio) as f32)
    } else if controlled_drift {
        // A corner can have a useful rotation with the same gear throughout.
        // Use the observed return to power to define the linked motion window.
        let last_braking = braking.last().unwrap().command_phase;
        let onward = linked.iter().find(|row| row.command_phase > last_braking && row.gas_command >= 0.9)
            .map_or(whole.to as f32, |row| row.command_phase.min(whole.to as f32));
        let Some(slow) = linked.iter().take_while(|row| row.command_phase <= onward)
            .min_by(|a, b| a.speed.total_cmp(&b.speed)) else { return Vec::new(); };
        (slow, onward, None, slow.speed)
    } else { return Vec::new(); };
    let peak = braking.iter().map(|row| row.brake_command).fold(0., f32::max);
    let station = |distance| problem.metres.partition_point(|&m| m < distance);
    let [start_m, slow_m, onward_m] = [onset, slow.command_phase, onward]
        .map(|p| phase_to_metres(&problem.metres, p));
    let brake_span = phase_to_metres(&problem.metres, braking.last().unwrap().command_phase) - start_m;
    let approach_preview = f64::from(crate::fleet::steering_preview_distance(first.speed));
    let exit_preview = f64::from(crate::fleet::steering_preview_distance(slow.speed));
    let lead = if grip { (0.90 * brake_span + 0.25 * approach_preview).max(1.65 * approach_preview) }
        else { 1.65 * approach_preview };
    let window = Window { from:station(start_m - lead).max(whole.from), ..whole };
    if window.from + KNOTS >= window.to { return Vec::new(); }
    let [rear, front] = problem.ribbon.wheels.iter().map(|w| w[0]).fold([0.0_f64;2],
        |[lo, hi], x| [lo.min(x), hi.max(x)]);
    let turn_range = station(start_m).max(window.from + 2)..station(onward_m).min(window.to - 1);
    let Some((turn, angle)) = turn_range.map(|i| (i, survey_turn(problem, i, front - rear)))
        .filter(|&(_, angle)| angle.is_finite() && angle != 0.).max_by(|a, b| a.1.abs().total_cmp(&b.1.abs()))
        else { return Vec::new(); };
    let turn_m = problem.metres[turn];
    let [a, b, c] = [turn - 1, turn, turn + 1].map(|i| problem.ribbon.road[i]);
    let drift_side = ((b[0] - a[0]) * (c[1] - b[1]) - (b[1] - a[1]) * (c[0] - b[0])).signum() as f32;
    let inside = usize::from(angle > 0.);
    let right = |i: usize| {
        let [_, _, nx, nz, _] = problem.ribbon.road[i];
        let [x0, z0, ..] = problem.ribbon.road[i - 1];
        let [x1, z1, ..] = problem.ribbon.road[i + 1];
        usize::from(nx * (z1 - z0) - nz * (x1 - x0) > 0.)
    };
    let offset = |i: usize, side: usize, weight: f64| {
        let [lo, hi] = problem.bounds[i];
        let centre = 0_f64.clamp(lo, hi);
        centre + (problem.bounds[i][side] - centre) * weight
    };
    let jitter = |id, channel| 0.5 * (1. + noise(id, channel));
    let mut trials = Vec::new();
    for shape in 0_usize..96 {
        let approach = station(start_m + approach_preview * (0.75 * jitter(shape, 401) - 0.55)).max(window.from + 2);
        let apex = station(turn_m + exit_preview * (1.35 * jitter(shape, 403) - 0.55));
        let exit = station(turn_m.max(slow_m) + exit_preview * (0.50 + 1.30 * jitter(shape, 407)));
        let settle = station(problem.metres[exit.min(window.to)] + 0.75 * exit_preview);
        if !(approach < apex && apex < exit && exit < settle && settle < window.to - 1) { continue; }
        let (name, sides) = match shape % 3 {
            0 => ("direct-shift-open-line", [1 - inside, inside, 1 - inside, 1 - inside]),
            1 => ("direct-shift-right-exit", [1 - inside, inside, right(exit), right(settle)]),
            _ => ("direct-shift-right-line", [right(approach), right(apex), right(exit), right(settle)]),
        };
        // Include shallow and unconstrained survey fits alongside candidates
        // using the full width. A forced apex is unnecessary on some lines.
        let weight = match (shape / 3) % 4 {
            0 => 0.,
            1 => 0.22,
            2 => 0.55,
            _ => 1.,
        };
        let anchors = [approach, apex, exit, settle].into_iter().zip(sides).enumerate()
            .filter(|_| weight > 0.)
            .map(|(k, (i, side))| (i, offset(i, side, weight * (0.10 + 0.82 * jitter(shape, 409 + k)))))
            .collect::<Vec<_>>();
        let Some(mut line) = fit_anchored_line(problem, base, window, &anchors, true) else { continue; };
        let caps = problem.caps(&line.track, window.from, window.to, [0.96, 0.99]);
        for (i, cap) in (window.from..=window.to).zip(caps).skip(2).take(window.to - window.from - 3) {
            line.track.road[i][4] = cap as f32;
        }
        for variant in 0..24 {
            let id = shape * 24 + variant;
            let lift_offset = match variant % 4 {
                0 => 0.,
                1 if grip => brake_span * (-0.35 - 0.48 * jitter(id, 481)),
                2 if grip => brake_span * (-0.10 - 0.25 * jitter(id, 481)),
                1 => brake_span * (-0.15 - 0.30 * jitter(id, 481)),
                2 => -0.15 * brake_span * jitter(id, 481),
                _ => 0.15 * brake_span * jitter(id, 481),
            };
            let onset = metres_to_phase(&problem.metres,
                (start_m + lift_offset).max(problem.metres[window.from + 2]));
            let handoff_m = (onward_m + exit_preview * (jitter(id, 421) - 0.7)).min(problem.metres[window.to - 1]);
            let end_shift = metres_to_phase(&problem.metres, handoff_m);
            if end_shift <= onset { continue; }
            let release_m_s = reference_speed * (0.68 + 0.38 * jitter(id, 431) as f32);
            let full_m_s = if grip { reference_speed * (1.02 + 0.58 * jitter(id, 433) as f32) }
                else { reference_speed * (1.08 + 1.21 * jitter(id, 433) as f32) };
            if full_m_s <= release_m_s { continue; }
            let pressure = if grip { (peak * (0.9 + 1.15 * jitter(id, 439) as f32)).min(1.) }
                else { (peak * (0.58 + 0.72 * jitter(id, 439) as f32)).min(1.) };
            let mut brake_release = crate::fleet::BrakeRelease::new(release_m_s, full_m_s, pressure);
            if grip { brake_release.grip_reserve = (0.15 + 0.60 * jitter(id, 487)) as f32; }
            let powered_to = if variant.is_multiple_of(3) { window.to as f32 } else {
                metres_to_phase(&problem.metres, (handoff_m + exit_preview * (1.4 + 3.2 * jitter(id, 443)))
                    .min(problem.metres[window.to]))
            };
            if controlled_drift {
                let phase_at = |metres| metres_to_phase(&problem.metres, metres);
                let start = phase_at(turn_m - exit_preview * (1.45 + 2.45 * jitter(id, 491))).max(onset);
                let peak = phase_at(turn_m + exit_preview * (0.75 * jitter(id, 499) - 0.35));
                let settle = phase_at((turn_m + exit_preview * (1.65 + 2.45 * jitter(id, 503)))
                    .min(problem.metres[window.to - 1]));
                if !(start < peak && peak < settle) { continue; }
                let drift = crate::fleet::DriftControl { start, peak, settle,
                    target_deg: drift_side * (5. + 19. * jitter(id, 509) as f32),
                    slip_gain: (0.40 + 0.90 * jitter(id, 521)) as f32,
                    yaw_seconds: (0.055 + 0.19 * jitter(id, 523)) as f32, wheelbase_m: (front - rear) as f32 };
                let power_end = powered_to.max(settle);
                let stabilization = crate::fleet::DriftControl { target_deg: 0., ..drift };
                for (candidate, tracking) in [("grip-only", None), ("yaw-recovery", Some(stabilization)), ("controlled-drift", Some(drift))] {
                    let braking = EditFeedback { brake_release: Some(brake_release), drift: tracking, ..Default::default() };
                    let power = tracking.map(|drift| EditFeedback { drift: Some(drift), ..Default::default() });
                    let edits = [RouteEdit(window.from as f32, onset, 1., 0., false, 0., 0., 0., None, None),
                        RouteEdit(onset, end_shift, 0., 0., false, 0., 0., 0., shift, Some(braking)),
                        RouteEdit(end_shift, power_end, 1., 0., false, 0., 0., 0., None, power)];
                    trials.push(Trial { name: candidate, window, policy: Policy { track:line.track.clone(),
                        actions:overlay_route(&line.actions, &edits) } });
                }
                continue;
            }
            let onset_deg = (3. + 5. * jitter(id, 449)) as f32;
            let countersteer = crate::fleet::Stability {
                onset_deg, full_deg: onset_deg + (7. + 10. * jitter(id, 457)) as f32,
                steering: (0.32 + 0.63 * jitter(id, 461)) as f32, throttle_cut: 0.,
            };
            let braking_turn = turn_m.max(slow_m);
            let recovery_at = |preview| metres_to_phase(&problem.metres, braking_turn - preview * exit_preview)
                .clamp(onset, end_shift);
            let earlier = crate::fleet::Stability {
                steering: (0.15 + 0.55 * jitter(id, 467)) as f32, ..countersteer
            };
            let recoveries = [(name, end_shift, None),
                ("direct-shift-countersteer", recovery_at(1.), Some(countersteer)),
                ("direct-shift-progressive-recovery", recovery_at(0.65 + 2.8 * jitter(id, 479)), Some(earlier))];
            for (candidate, start_recovery, correction) in recoveries {
                let mut edits = vec![RouteEdit(window.from as f32, onset, 1., 0., false, 0., 0., 0., None, None)];
                let brake = |from, to, stability| RouteEdit(from, to, 0., 0., false, 0., 0., 0., shift,
                    Some(EditFeedback { stability, brake_release: Some(brake_release), ..Default::default() }));
                if onset < start_recovery { edits.push(brake(onset, start_recovery, None)); }
                if start_recovery < end_shift { edits.push(brake(start_recovery, end_shift, correction)); }
                edits.push(RouteEdit(end_shift, powered_to, 1., 0., false, 0., 0., 0., None,
                    correction.map(EditFeedback::from)));
                trials.push(Trial { name: candidate, window, policy: Policy { track:line.track.clone(),
                    actions:overlay_route(&line.actions, &edits) } });
            }
        }
    }
    trials
}

fn clutch_downshift_trials(problem: &Problem<'_>, base: &Policy, whole: Window, trace: &[RouteTrace]) -> Vec<Trial> {
    let Some(braking) = strongest_brake_episode(trace, whole) else { return Vec::new(); };
    let first = &braking[0];
    let start = trace.iter().position(|row| std::ptr::eq(row, first)).unwrap();
    let lift = trace[..start].iter().rev().take_while(|row| row.command_phase >= whole.from as f32
        && row.gas_command == 0.).last().unwrap_or(first);
    let linked: Vec<_> = trace[start..].iter().take_while(|row| row.command_phase < whole.to as f32).collect();
    let Some(&lowest) = linked.iter().filter(|row| row.gear > 0).min_by_key(|row| row.gear) else {
        return Vec::new();
    };
    if lowest.gear >= first.gear { return Vec::new(); }
    let target = lowest.gear as usize;
    let [ratio, divisor] = problem.drive.ratios[target - 1];
    let sync_speed = (problem.drive.curve[4][0] * divisor / ratio) as f32;
    let peak = braking.iter().map(|row| row.brake_command).fold(0., f32::max);
    let mean = braking.iter().map(|row| row.brake_command).sum::<f32>() / braking.len() as f32;
    let end = linked.iter().find(|row| row.command_phase > lowest.command_phase && row.selected_gear > lowest.gear)
        .map_or(whole.to as f32, |row| row.command_phase);
    let window = Window { from: lift.command_phase.floor() as usize, ..whole };
    let [min, max] = problem.ribbon.wheels.iter().map(|w| w[0]).fold([0.0_f64; 2],
        |[lo, hi], x| [lo.min(x), hi.max(x)]);
    let turn = (window.from + 2..(end as usize).min(window.to - 1)).map(|i| (i, survey_turn(problem, i, max - min)))
        .filter(|&(_, angle)| angle.is_finite()).max_by(|a, b| a.1.abs().total_cmp(&b.1.abs()));
    let mut guides = vec![rebuild_linked_guide(problem, base, window, None)];
    if let Some((apex, _)) = turn {
        for bound in problem.bounds[apex] {
            for fraction in [0.35, 0.7, 1.] {
                if let Some(line) = fit_apex(problem, base, window, apex, bound, fraction) {
                    guides.push(line);
                }
            }
        }
    }
    let mut trials = Vec::new();
    for guide in guides {
        for (name, hold_open) in [("open-clutch-service", true), ("coupled-engine-brake", false)] {
            let shift = Some(GearRequest::ClutchDownshift { clutch_downshift: target as u8, hold_open });
            for (gas, rule) in [(-1., None), (0., None)].into_iter().chain([mean, peak].into_iter().flat_map(|pressure|
                [sync_speed, lowest.speed].into_iter().filter_map(move |release_m_s| {
                    let brake_release = crate::fleet::BrakeRelease::new(release_m_s, (first.speed + release_m_s) * 0.5, pressure);
                    brake_release.valid().then_some((-1., Some(EditFeedback { brake_release: Some(brake_release), ..Default::default() })))
                }))) {
                let mut policy = guide.clone();
                let edit = RouteEdit(lift.command_phase, end, gas, 0., false, 0., 0., 0., shift, rule);
                policy.actions = overlay_route(&guide.actions, &[edit]);
                let name = if gas == 0. { if hold_open { "open-clutch-no-service" } else { "engine-brake-only" } } else { name };
                trials.push(Trial { name, window, policy });
            }
        }
    }
    trials
}

fn exit_trials(problem: &Problem<'_>, base: &Policy, whole: Window, trace: &[RouteTrace]) -> Vec<Trial> {
    let Some(braking) = strongest_brake_episode(trace, whole) else { return Vec::new(); };
    let first = &braking[0];
    let last = &braking[braking.len() - 1];
    let reach = f64::from(crate::fleet::steering_preview_distance(first.speed));
    let first_m = super::super::aggressive::phase_to_metres(&problem.metres, first.command_phase);
    let from = problem.metres.partition_point(|&m| m < first_m - reach).max(whole.from);
    if from + KNOTS >= whole.to { return Vec::new(); }
    let window = Window { from, ..whole };
    let [rear, front] = problem.ribbon.wheels.iter().map(|w| w[0]).fold([0.0_f64; 2],
        |[lo, hi], x| [lo.min(x), hi.max(x)]);
    let wheelbase = front - rear;
    let turn_start = (first.command_phase.ceil() as usize).max(from + 2);
    let signed: Vec<_> = (turn_start..window.to - 1).map(|i| {
        let angle = survey_turn(problem, i, wheelbase);
        (i, if angle.is_finite() { angle } else { 0. })
    }).collect();
    let direction = signed.iter().max_by(|a, b| a.1.abs().total_cmp(&b.1.abs()))
        .map_or(0., |&(_, turn)| turn);
    if direction == 0. { return Vec::new(); }
    let mut total = 0.;
    let turn: Vec<_> = signed.into_iter().map(|(i, angle)| {
        total += (direction.signum() * angle).max(0.);
        (i, total)
    }).collect();
    let at = |fraction| turn[turn.partition_point(|&(_, angle)| angle < fraction * total)].0;
    let inside = usize::from(direction > 0.);
    let offset = |station: usize, side: usize, fraction: f64| {
        let original = problem.ribbon.edges[station][0] - f64::from(base.track.edges[station][0]);
        original + fraction * (problem.bounds[station][side] - original)
    };
    let end = window.to as f32;
    let last_m = super::super::aggressive::phase_to_metres(&problem.metres, last.command_phase);
    let brake_at = |fraction| super::super::aggressive::metres_to_phase(&problem.metres,
        first_m + (last_m - first_m) * fraction);
    let peak = braking.iter().map(|row| row.brake_command).fold(0., f32::max);
    let minimum = trace.iter().filter(|row| row.command_phase >= first.command_phase && row.command_phase <= end)
        .map(|row| row.speed).fold(first.speed, f32::min);
    let mut trials = Vec::new();
    let mut add = |name, policy| trials.push(Trial { name, window, policy });
    for outside_fraction in [0.02, 0.07, 0.15, 0.25] {
        let outside = at(outside_fraction);
        for apex_fraction in [0.50, 0.63, 0.75, 0.86] {
            let apex = at(apex_fraction);
            if outside >= apex { continue; }
            for room in [0.55, 0.90] {
                let Some(line) = fit_anchors(problem, base, window, &[
                    (outside, offset(outside, 1 - inside, room)),
                    (apex, offset(apex, inside, room)),
                ]) else { continue; };
                add("late-apex-feedback", line.clone());
                for (delay, braking_force) in [(0.08, 1.3), (0.18, 1.55), (0.30, 1.85)] {
                    let start = brake_at(delay);
                    for (power_fraction, minimum_factor) in [(0.70, 1.12), (0.82, 1.25), (0.94, 1.35), (1.08, 1.25)] {
                        let power = brake_at(power_fraction);
                        if start >= power || power >= end { continue; }
                        let release_m_s = minimum * minimum_factor;
                        let brake_release = crate::fleet::BrakeRelease::new(release_m_s,
                            (first.speed + release_m_s) * 0.5, (peak * braking_force).min(1.));
                        if !brake_release.valid() { continue; }
                        let gas = RouteEdit(power, end, 1., 0., false, 0., 0., 0., None, None);
                        let brake = RouteEdit(start, power, -1., 0., false, 0., 0., 0., None,
                            Some(EditFeedback { brake_release: Some(brake_release), ..Default::default() }));
                        let trajectory = |commands: &[RouteEdit]| Policy { track: line.track.clone(),
                            actions: overlay_route(&line.actions, commands) };
                        add("late-apex-brake-and-power", trajectory(&[brake, gas]));
                        let release_at = super::super::aggressive::phase_to_metres(&problem.metres, power);
                        for travelled in [wheelbase, 2. * wheelbase] {
                            let turn_end = problem.metres.partition_point(|&m| m < release_at + travelled) as f32;
                            if turn_end <= power || turn_end >= end { continue; }
                            let turn = RouteEdit(power, turn_end, 0., 0., true, 0., 0., 0., None, None);
                            let accelerate = RouteEdit(turn_end, end, 1., 0., false, 0., 0., 0., None, None);
                            add("late-apex-parking-brake", trajectory(&[brake, turn, accelerate]));
                        }
                    }
                }
            }
        }
    }
    trials
}

fn powered_shift_requests(trace: &[RouteTrace], window: Window) -> Vec<usize> {
    trace.windows(2).enumerate().filter_map(|(i, rows)| {
        let [before, after] = [&rows[0], &rows[1]];
        (before.selected_gear > 0 && after.selected_gear > 0 && before.gear == before.selected_gear
            && before.selected_gear != after.selected_gear
            && (window.from as f32..window.to as f32).contains(&after.command_phase)).then_some(i + 1)
    }).collect()
}

fn powered_loss_windows(problem: &Problem<'_>, route: Window, trace: &[RouteTrace]) -> Vec<(f64, f64)> {
    use super::super::{aggressive::phase_to_metres, flying_search::energy_shortfall};

    let metres = &problem.metres;
    let distance = |phase| phase_to_metres(metres, phase);
    let gravity = problem.grip.static_load.iter().sum::<f64>() / problem.grip.mass;
    let mut losses: Vec<_> = trace.windows(32).step_by(4).filter_map(|rows| {
        let [first, last] = [&rows[0], &rows[31]];
        if first.command_phase < route.from as f32 || last.phase >= route.to as f32
            || rows.iter().any(|row| row.gas_command < 0.95 || row.brake_command > 0.03 || row.handbrake
                || row.clutch_command > 0.05 || row.gear != first.gear || row.selected_gear != first.gear)
            || !rows.iter().any(|row| row.speed * row.yaw_rate.abs() > 2.) {
            return None;
        }
        let centre = (distance(first.phase) + distance(last.phase)) * 0.5;
        let reach = f64::from(crate::fleet::steering_preview_distance(rows[16].speed));
        energy_shortfall(rows, &problem.drive, gravity).map(|loss| (loss, centre, reach))
    }).collect();
    losses.sort_by(|a, b| b.0.total_cmp(&a.0));
    let mut chosen: Vec<(f64, f64)> = Vec::new();
    for (_, centre, reach) in losses {
        if chosen.iter().any(|&(other, other_reach)| (other - centre).abs() < reach + other_reach) { continue; }
        chosen.push((centre, reach));
        if chosen.len() == 3 { break; }
    }
    chosen
}

fn powered_line_trials(problem: &Problem<'_>, base: &Policy, route: Window, trace: &[RouteTrace]) -> Vec<Trial> {
    let station = |distance| problem.metres.partition_point(|&at| at < distance).clamp(route.from, route.to);
    let mut trials = Vec::new();
    for (centre, reach) in powered_loss_windows(problem, route, trace) {
        for scale in [1.35, 2.1, 3.2] {
            let window = Window { from: station(centre - scale * reach), to: station(centre + scale * reach), ..route };
            if window.from + KNOTS >= window.to { continue; }
            let toward = |i: usize, side: usize, strength: f64| {
                let offset = problem.ribbon.edges[i][0] - f64::from(base.track.edges[i][0]);
                (i, offset + strength * (problem.bounds[i][side] - offset))
            };
            // Let the line move across the corridor before and after the
            // measured loss. The optimizer keeps the existing join tangents.
            let enter = station(centre - 0.8 * reach);
            let exit = station(centre + 0.8 * reach);
            for lead in [-0.38, 0., 0.38] {
                let apex = station(centre + lead * reach);
                if !(enter < apex && apex < exit) { continue; }
                for side in 0..2 {
                    for strength in [0.35, 0.75] {
                        let anchors = [toward(enter, 1 - side, strength * 0.55), toward(apex, side, strength),
                            toward(exit, 1 - side, strength * 0.55)];
                        for anchors in [&anchors[1..2], &anchors[..]] {
                            if let Some(line) = fit_anchored_line(problem, base, window, anchors, anchors.len() > 1) {
                                trials.push(Trial { name: "powered-energy-line", window,
                                    policy: preserve_pedals(base, &line) });
                            }
                        }
                    }
                }
            }
        }
    }
    trials
}

fn powered_control_trials(problem: &Problem<'_>, line: &Policy, window: Window, trace: &[RouteTrace],
                          centre: f64, reach: f64, trials: &mut Vec<Trial>) {
    use super::super::aggressive::metres_to_phase;

    let phase = |at| metres_to_phase(&problem.metres, at).clamp(window.from as f32, window.to as f32);
    for (offset, duration) in [(-1.05, 0.9), (-0.55, 1.15), (-0.16, 0.85), (0.32, 1.1)] {
        let start = centre + offset * reach;
        let split = [0., 0.25, 0.75, 1.].map(|fraction| phase(start + fraction * duration * reach));
        if split[0] + 2. > split[1] || split[2] + 2. > split[3] { continue; }
        let mut driven = trace.iter().filter(|row| (split[0]..split[3]).contains(&row.command_phase));
        let Some(first) = driven.next() else { continue; };
        if !std::iter::once(first).chain(driven).all(|row| row.gas_command >= 0.95 && row.brake_command <= 0.03
            && row.gear == first.gear && row.selected_gear == first.gear && !row.handbrake && row.clutch_command <= 0.05) {
            continue;
        }
        for (trim, gas) in [(-0.09, 1.), (-0.04, 1.), (0.04, 1.), (0.09, 1.), (-0.04, 0.84), (0., 0.84),
                            (0.04, 0.84), (0., 0.68)] {
            let edits: Vec<_> = split.windows(2).zip([0.5, 1., 0.5]).map(|(span, strength)| {
                RouteEdit(span[0], span[1], 1. - strength * (1. - gas), 0., false, trim * strength, 0., 0., None, None)
            }).collect();
            trials.push(Trial { name: "powered-line-and-controls", window, policy: Policy {
                track: line.track.clone(), actions: overlay_route(&line.actions, &edits),
            }});
        }
    }
}

fn powered_length_trials(problem: &Problem<'_>, base: &Policy, route: Window, trace: &[RouteTrace],
                         vary_controls: bool) -> Vec<Trial> {
    let station = |distance| problem.metres.partition_point(|&at| at < distance).clamp(route.from, route.to);
    let mut trials = Vec::new();
    for (centre, reach) in powered_loss_windows(problem, route, trace) {
        for (before, after) in [(1.8, 1.8), (2.8, 2.8), (4.2, 4.2), (5.5, 3.2), (3.2, 5.5), (6.2, 6.2)] {
            let window = Window { from: station(centre - before * reach), to: station(centre + after * reach), ..route };
            if window.from + KNOTS >= window.to { continue; }
            let rows = window.from..=window.to;
            let start: Vec<_> = rows.clone().map(|i| problem.ribbon.edges[i][0] - f64::from(base.track.edges[i][0])).collect();
            let mut bounds = problem.bounds[rows.clone()].to_vec();
            let last = bounds.len() - 1;
            for i in [0, 1, last - 1, last] { bounds[i] = [start[i]; 2]; }
            // Both join tangents stay fixed. The length term moves the line
            // toward a shorter arc, while the smoothness terms round its apex.
            // The measured rollouts decide which of those trade-offs drives best.
            let (weights, fractions): (&[f64], &[f64]) = if vary_controls {
                (&[0.025, 0.22, 1.8], &[0.70])
            } else {
                (&[0., 0.008, 0.025, 0.075, 0.22, 0.65, 1.8, 4.0], &[0.35, 0.70, 1.])
            };
            for &weight in weights {
                let fitted = crate::fleet::lap_line_with_length(&problem.ribbon.road[rows.clone()],
                    &bounds, 0., weight, start.clone(), 1500);
                for &fraction in fractions {
                    let mut trial = base.clone();
                    for j in 2..last - 1 {
                        problem.set_offset(&mut trial.track, window.from + j, start[j] + fraction * (fitted[j] - start[j]));
                    }
                    if trial.track.road != base.track.road {
                        if vary_controls {
                            powered_control_trials(problem, &trial, window, trace, centre, reach, &mut trials);
                        }
                        trials.push(Trial { name: "powered-shorter-line", window, policy: trial });
                    }
                }
            }
        }
    }
    trials
}

fn linked_course_trials(problem: &Problem<'_>, base: &Policy, whole: Window, trace: &[RouteTrace],
                        split: usize, motion: Option<&[Option<f64>]>) -> Vec<Trial> {
    use super::super::aggressive::{metres_to_phase, phase_to_metres, release_controls};

    let braking = strongest_brake_episode(trace, whole);
    let Some(first) = braking.and_then(|rows| rows.first()).or_else(|| trace.iter().find(|row| {
        (whole.from as f32..split as f32).contains(&row.command_phase)
    })) else { return Vec::new(); };
    let last = braking.and_then(|rows| rows.last()).unwrap_or(first);
    let metres = &problem.metres;
    let distance = |phase| phase_to_metres(metres, phase);
    let station = |m| metres.partition_point(|&value| value < m);
    let steer_reach = |row: &RouteTrace| f64::from(crate::fleet::steering_preview_distance(row.speed));
    let Some(at_split) = trace.iter().find(|row| row.command_phase >= split as f32) else { return Vec::new(); };
    let overlap = steer_reach(at_split);
    let start = station(distance(first.command_phase) - steer_reach(first)).max(whole.from);
    let route = Window { from: start, ..whole };
    let approach = Window { to: station(metres[split] + overlap).min(whole.to), ..route };
    let continuation = Window { from: station(metres[split] - overlap).max(start), ..route };
    if approach.from + KNOTS >= approach.to || continuation.from + KNOTS >= continuation.to {
        return Vec::new();
    }
    let witnessed = motion.map(|motion| rebuild_linked_guide(problem, base, route, Some(motion)));
    let start_power = distance(last.command_phase);
    let power = trace.iter().filter(|row| last.command_phase < row.command_phase && row.command_phase <= split as f32)
        .find(|row| {
            let [gas, brake] = row.edge_pedal_request.unwrap_or([row.gas_command, row.brake_command]);
            gas >= 0.95 && brake <= 0.05
        }).map_or(last.command_phase, |row| row.command_phase);
    let sustained_power = base.actions.iter().rev().skip_while(|row| row.0 >= split as f32)
        .scan(split as f32, |next, row| {
            if row.1 < *next || row.2 < 0.95 || row.3 > 0.05 { return None; }
            *next = row.0;
            Some(*next)
        }).last().filter(|&start| start >= last.command_phase);
    let power_m = distance(sustained_power.unwrap_or(power));
    let step = steer_reach(last);
    let end = whole.to as f32;
    let powered_shifts = if braking.is_none() { powered_shift_requests(trace, route) } else { Vec::new() };
    let opens_throttle = braking.is_none() && trace.iter().any(|row| {
        (route.from as f32..end).contains(&row.command_phase)
            && row.edge_pedal_request.unwrap_or([row.gas_command, row.brake_command])[0] < 0.99
    });
    let mut trials = if braking.is_none() { powered_line_trials(problem, base, route, trace) } else { Vec::new() };
    for id in 0_usize..432 {
        let witness = witnessed.as_ref().filter(|_| id.is_multiple_of(3));
        let seed = witness.unwrap_or(base);
        let early_knots = problem.control_breaks(&seed.track, approach);
        let early = smooth_trial(problem, seed, approach, &early_knots, id, true);
        let late_seed = if id % 4 == 1 { seed } else { early.as_ref().unwrap_or(seed) };
        let late_knots = problem.control_breaks(&late_seed.track, continuation);
        let late = smooth_trial(problem, late_seed, continuation, &late_knots, id / 3 + id * 7, id.is_multiple_of(2));
        // Pair deformations on both sides of the powered split. Other branches
        // keep one side so a beneficial edit can survive a poor pairing.
        let line = match id % 4 {
            0 => early.as_ref(),
            1 => late.as_ref(),
            _ => late.as_ref().or(early.as_ref()),
        }.unwrap_or(seed);
        let fraction = [0.08, 0.20, 0.42, 0.72, 1.][id % 5];
        let mut track = base.track.clone();
        for i in route.from + 1..route.to {
            if line.track.road[i][..2] != base.track.road[i][..2] {
                let delta = f64::from(base.track.edges[i][0]) - f64::from(line.track.edges[i][0]);
                let old = problem.ribbon.edges[i][0] - f64::from(base.track.edges[i][0]);
                problem.set_offset(&mut track, i, old + fraction * delta);
            }
        }
        if braking.is_none() {
            trials.push(Trial { name: "powered-linked-line", window: route, policy: Policy {
                track: track.clone(), actions: base.actions.clone(),
            }});
            // An already powered link can gain from a lower steering demand
            // or a better shift. Recheck both together on the changed line.
            for sample in [2 * id, 2 * id + 1] {
                if let Some(shift) = retime_shift(trace, route, &powered_shifts, sample, |row| row.selected_gear) {
                    let actions = overlay_route(&base.actions, &[shift]);
                    trials.push(Trial { name: "powered-linked-shift", window: route,
                        policy: Policy { track: track.clone(), actions } });
                }
            }
            if opens_throttle {
                let gas = RouteEdit(route.from as f32, end, 1., 0., false, 0., 0., 0., None, None);
                let actions = overlay_route(&base.actions, &[gas]);
                trials.push(Trial { name: "powered-linked-full-throttle", window: route,
                    policy: Policy { track, actions } });
            }
            continue;
        }
        for variant in 0..8 {
            if variant == 0 {
                trials.push(Trial { name: "linked-same-pedals", window: route, policy: Policy {
                    track: track.clone(), actions: base.actions.clone(),
                }});
                continue;
            }
            let amplitude = 0.5 + 0.5 * noise(id * 8 + variant, 463);
            let station_m = power_m + (amplitude - 0.45) * step;
            let start = metres_to_phase(metres, station_m.max(start_power - 0.5 * step));
            if !(route.from as f32 <= start && start < split as f32) { continue; }
            let window_end = if variant.is_multiple_of(3) { approach.to as f32 } else { end };
            let mut actions = release_controls(&base.actions, start, end);
            let carry_gear = variant.is_multiple_of(2);
            if carry_gear {
                let retained_gears: Vec<_> = base.actions.iter().filter_map(|row| {
                    let [from, to] = [row.0.max(start), row.1.min(end)];
                    let request = row.8?;
                    (from < to).then_some(RouteEdit(from, to, -1., 0., false, 0., 0., 0., Some(request), None))
                }).collect();
                actions = overlay_route(&actions, &retained_gears);
            }
            let name = if variant < 7 {
                actions = overlay_route(&actions, &[RouteEdit(start, window_end, 1., 0., false, 0., 0., 0., None, None)]);
                if carry_gear { "linked-kept-gear" }
                else if witness.is_some() { "linked-witness-powered" } else { "linked-powered" }
            } else { "linked-physical-feedback" };
            trials.push(Trial { name, window: route, policy: Policy { track: track.clone(), actions } });
        }
    }
    trials
}

fn edge_course_trials(problem: &Problem<'_>, base: &Policy, whole: Window, trace: &[RouteTrace],
                      link: usize) -> Vec<Trial> {
    use super::super::aggressive::{metres_to_phase, phase_to_metres, release_controls};

    let Some(braking) = strongest_brake_episode(trace, whole) else { return Vec::new(); };
    let last_brake = braking.last().unwrap().command_phase;
    let nominal = |row: &RouteTrace| row.edge_pedal_request.unwrap_or([row.gas_command, row.brake_command]);
    let limiting = trace.iter().enumerate().filter(|(_, row)| {
        last_brake < row.command_phase && row.command_phase < link as f32
            && row.edge_pedal_request.is_some_and(|[gas, brake]| gas > row.gas_command && brake < gas)
    }).flat_map(|(tick, row)| row.edge_projection.into_iter().flatten().enumerate()
        .filter_map(move |(side, sample)| sample.map(|sample| (tick, side, sample))))
        .min_by(|a, b| a.2.clearance_m.total_cmp(&b.2.clearance_m));
    let Some((tick, side, hazard)) = limiting else { return Vec::new(); };
    let resume = trace[..tick].iter().rposition(|row| nominal(row)[1] > 0.05).map_or(0, |tick| tick + 1);
    let begin = &trace[resume];
    let distance = |phase| phase_to_metres(&problem.metres, phase);
    let phase = |metres| metres_to_phase(&problem.metres, metres);
    let station = |metres| problem.metres.partition_point(|&value| value < metres);
    let reach = f64::from(crate::fleet::steering_preview_distance(trace[tick].speed));
    let power_m = distance(begin.command_phase);
    let risk_m = problem.metres[hazard.station];
    let applied_m = distance(trace[tick].command_phase);
    if power_m >= applied_m || reach <= 0. { return Vec::new(); }
    let margin_shortfall = f64::from(crate::fleet::EDGE_FORECAST_RESERVE_M - hazard.clearance_m);
    let inward = 1 - side;
    let sample = |id, channel| 0.5 * (1. + noise(id, channel));
    let toward = |i: usize, side: usize, amount: f64| {
        let current = problem.ribbon.edges[i][0] - f64::from(base.track.edges[i][0]);
        current + amount * (problem.bounds[i][side] - current)
    };
    let mut trials = Vec::new();
    for shape in 0..96 {
        let lead_m = power_m - (0.25 + 2. * sample(shape, 419)) * reach;
        let from = station(lead_m).max(whole.from);
        let linked_end = station(problem.metres[link].max(risk_m) + 2. * reach).min(whole.to);
        let to = if shape.is_multiple_of(3) { whole.to } else { linked_end };
        if from + KNOTS >= to { continue; }
        let window = Window { from, to, ..whole };
        // The two independently movable points set the course approaching the
        // forecasted contact. Include shapes that start moving before power returns.
        let early_m = power_m + (sample(shape, 421) - 0.5) * reach;
        let course_m = applied_m - sample(shape, 431) * reach;
        let early = station(early_m).max(from + 2);
        let course = station(course_m).max(early + 1);
        let clear = hazard.station.max(course + 1);
        if !(early < course && course < clear && clear < to - 1) { continue; }
        let approach_offset = noise(shape, 433);
        let course_offset = noise(shape, 439);
        let edge_offset = 0.10 + 0.58 * sample(shape, 449);
        let broad = shape.is_multiple_of(4);
        let target = |i: usize, side: usize, fraction: f64| {
            let current = problem.ribbon.edges[i][0] - f64::from(base.track.edges[i][0]);
            let room = (problem.bounds[i][side] - current).abs();
            let scale = if broad { 1. } else { (4. * margin_shortfall / room.max(f64::EPSILON)).min(1.) };
            toward(i, side, fraction * scale)
        };
        let Some(line) = fit_anchors(problem, base, window, &[
            (early, target(early, usize::from(approach_offset > 0.), (0.10 + 0.40 * sample(shape, 443)) * approach_offset.abs())),
            (course, target(course, usize::from(course_offset > 0.), 0.65 * course_offset.abs())),
            (clear, target(clear, inward, edge_offset)),
        ]) else { continue; };
        for variant in 0..24 {
            let id = shape * 24 + variant;
            let power = phase((power_m + (sample(id, 457) - 0.4) * reach).max(lead_m).min(applied_m));
            let power_end = if variant.is_multiple_of(3) { linked_end } else { whole.to } as f32;
            if power < from as f32 || power >= power_end { continue; }
            let controls = release_controls(&base.actions, power, whole.to as f32);
            let gas = RouteEdit(power, power_end, 1., 0., false, 0., 0., 0., None, None);
            let policy = Policy { track: line.track.clone(), actions: overlay_route(&controls, &[gas]) };
            let name = if broad { "powered-edge-course" } else { "powered-edge-margin" };
            trials.push(Trial { name, window, policy });
        }
    }
    trials
}

fn linked_braking<'a>(trace: &'a [RouteTrace], braking: &[RouteTrace], window: Window) -> Option<&'a [RouteTrace]> {
    let entry = braking.first()?;
    let first = trace.iter().position(|row| std::ptr::eq(row, entry))?;
    let release = first + braking.len();
    let remaining = trace[release..].iter().take_while(|row| {
        row.command_phase < window.to as f32 && row.speed < entry.speed
    });
    let length = remaining.enumerate().filter(|(_, row)| row.brake_command > 0.05)
        .map(|(i, _)| i + 1).last()?;
    Some(&trace[first..release + length])
}

#[test]
fn rotation_can_replan_through_a_second_brake_before_speed_recovers() {
    let row = |command_phase, speed, brake_command| RouteTrace {
        command_phase, speed, brake_command, ..RouteTrace::default()
    };
    let trace = [row(3., 40., 0.6), row(4., 30., 0.6), row(5., 30., 0.),
        row(6., 25., 0.2), row(7., 40., 0.), row(8., 28., 0.5)];
    let window = Window { from: 0, to: 10, gates: 1 };
    let linked = linked_braking(&trace, &trace[..2], window).unwrap();
    assert_eq!(linked.len(), 4);
    assert!(linked_braking(&trace, &trace[5..], window).is_none());
}

fn rotation_trials(problem: &Problem<'_>, base: &Policy, whole: Window, trace: &[RouteTrace], recover: bool) -> Vec<Trial> {
    let Some(braking) = strongest_brake_episode(trace, whole) else { return Vec::new(); };
    let mut trials = rotation_candidates(problem, base, whole, braking, recover);
    if recover && let Some(linked) = linked_braking(trace, braking, whole) {
        trials.extend(rotation_candidates(problem, base, whole, linked, true));
    }
    trials
}

fn braking_distance_reserve(metres: &[f64], braking: &[RouteTrace], peak: f32) -> f64 {
    use super::super::aggressive::phase_to_metres;

    braking.windows(2).map(|pair| {
        let [a, b] = [&pair[0], &pair[1]];
        let distance = phase_to_metres(metres, b.command_phase) - phase_to_metres(metres, a.command_phase);
        distance.max(0.) * (1. - f64::from((a.brake_command + b.brake_command) / (2. * peak)))
    }).sum()
}

fn coast_before_power(trace: &[RouteTrace], after_braking: usize, window: Window) -> Option<[f32; 2]> {
    let gas_request = |row: &RouteTrace| row.edge_pedal_request.unwrap_or([row.gas_command, row.brake_command])[0];
    let after_braking = &trace[after_braking..];
    let power = after_braking.iter().position(|row| gas_request(row) > 0.05 && row.brake_command <= 0.02)?;
    let before_power = &after_braking[..power];
    let coast = before_power.iter().rposition(|row| row.brake_command > 0.02 || gas_request(row) > 0.05
        || row.clutch_command > 0.05 || row.handbrake || row.gear != row.selected_gear).map_or(0, |tick| tick + 1);
    if power.saturating_sub(coast) < 2 { return None; }
    let [begin, end] = [after_braking[coast].command_phase, after_braking[power].command_phase];
    (window.from as f32 <= begin && begin < end && end <= window.to as f32).then_some([begin, end])
}

fn motion_brake_trials(problem: &Problem<'_>, base: &Policy, window: Window, trace: &[RouteTrace],
                       motion: &[Option<f64>]) -> Vec<Trial> {
    use super::super::aggressive::{metres_to_phase, phase_to_metres};

    let Some(braking) = strongest_brake_episode(trace, window) else { return Vec::new(); };
    let entry = &braking[0];
    let last = braking.last().unwrap();
    let after_braking = trace.iter().position(|row| std::ptr::eq(row, last)).unwrap();
    let Some([coast, resume]) = coast_before_power(trace, after_braking, window) else { return Vec::new(); };
    let before_power = trace[after_braking..].iter().find(|row| row.command_phase >= resume).unwrap();
    let Some(original) = base.actions.iter().find(|edit| edit.0 <= last.command_phase && last.command_phase < edit.1) else {
        return Vec::new();
    };
    let Some(law) = original.9.and_then(|rules| rules.brake_release) else { return Vec::new(); };
    let Some(observed) = fit_linked_guide(problem, base, window, Some(motion)) else { return Vec::new(); };
    let metres = &problem.metres;
    let distance = |phase| phase_to_metres(metres, phase);
    let reach = f64::from(crate::fleet::steering_preview_distance(entry.speed));
    let loss = (last.speed - before_power.speed).max(0.);
    let mut trials = Vec::new();
    for (family, strength) in [0.12, 0.30, 0.56, 0.85].into_iter().enumerate() {
        let mut seed = base.clone();
        for i in window.from + 2..window.to - 1 {
            let edge = f64::from(base.track.edges[i][0]);
            let toward_motion = edge - f64::from(observed.track.edges[i][0]);
            problem.set_offset(&mut seed.track, i, problem.ribbon.edges[i][0] - edge + strength * toward_motion);
        }
        let breaks = problem.control_breaks(&seed.track, window);
        for shape in 0..16 {
            let displaced = (shape > 0).then(|| smooth_trial(problem, &seed, window, &breaks, shape, shape % 2 == 0)).flatten();
            let track = &displaced.as_ref().unwrap_or(&seed).track;
            if track.road == base.track.road { continue; }
            trials.push(Trial { name: "motion-rebased-line", window,
                policy: Policy { track: track.clone(), actions: base.actions.clone() } });
            for variant in 0..24 {
                let id = (family * 16 + shape) * 24 + variant;
                let sample = |channel| 0.5 * (1. + noise(id, channel));
                let shift = if variant < 4 { 0. } else { (sample(461) - 0.5) * 0.34 * reach };
                let begin = metres_to_phase(metres, distance(original.0) + shift).max(window.from as f32);
                let end = original.1.max(resume).min(window.to as f32);
                let power = resume - (resume - coast) * (0.03 + 0.91 * sample(463) as f32);
                if !(begin < power && power < end) { continue; }
                let release_m_s = law.release_m_s + loss * (sample(467) as f32 - 0.25) * 0.52;
                let brake_release = crate::fleet::BrakeRelease { release_m_s, ..law };
                if !brake_release.valid() { continue; }
                let mut braking = *original;
                braking.0 = begin;
                braking.1 = power;
                braking.9.get_or_insert_with(Default::default).brake_release = Some(brake_release);
                let gas = if variant % 3 == 0 { 1. } else { 0.15 + 0.79 * sample(479) as f32 };
                let power_edit = RouteEdit(power, end, gas, 0., false, 0., 0., 0., None, None);
                let mut edits = Vec::with_capacity(3);
                if begin > original.0 {
                    edits.push(RouteEdit(original.0.max(window.from as f32), begin, 1., 0., false, 0., 0., 0., None, None));
                }
                edits.extend([braking, power_edit]);
                trials.push(Trial { name: "motion-rebased-brake-power", window,
                    policy: Policy { track: track.clone(), actions: overlay_route(&base.actions, &edits) } });
            }
        }
    }
    trials
}

fn corner_approach_trials(problem: &Problem<'_>, base: &Policy, whole: Window, split: usize,
                          trace: &[RouteTrace]) -> Vec<Trial> {
    use super::super::aggressive::{metres_to_phase, phase_to_metres};

    let Some(braking) = strongest_brake_episode(trace, Window { to: split, ..whole }) else { return Vec::new(); };
    let entry = &braking[0];
    let release = braking.last().unwrap();
    let end_of_braking = trace.iter().position(|row| std::ptr::eq(row, release)).unwrap();
    let after = &trace[end_of_braking..];
    let Some(power) = after.iter().find(|row| row.gas_command >= 0.9 && row.command_phase < split as f32)
        else { return Vec::new(); };
    let low = after.iter().take_while(|row| row.command_phase <= power.command_phase)
        .min_by(|a, b| a.speed.total_cmp(&b.speed)).unwrap_or(release);
    let metres = &problem.metres;
    let distance = |phase| phase_to_metres(metres, phase);
    let at = |s| metres.partition_point(|&m| m < s).clamp(whole.from, whole.to);
    let [brake_m, low_m, power_m] = [entry, low, power].map(|row| distance(row.command_phase));
    let lead = f64::from(crate::fleet::steering_preview_distance(entry.speed));
    let exit_reach = f64::from(crate::fleet::steering_preview_distance(low.speed));
    let from = at(brake_m - 2.4 * lead);
    let [rear, front] = problem.ribbon.wheels.iter().map(|wheel| wheel[0]).fold([0.0_f64; 2],
        |[lo, hi], x| [lo.min(x), hi.max(x)]);
    let curvature = |i| survey_turn(problem, i, (front - rear).max(0.55 * exit_reach));
    let peak = |a, b| (a..b).map(|i| (i, curvature(i))).filter(|(_, k)| k.is_finite())
        .max_by(|a, b| a.1.abs().total_cmp(&b.1.abs()));
    let Some((apex, turn)) = peak(at(brake_m + lead), at(low_m + exit_reach)) else { return Vec::new(); };
    let inside = usize::from(turn > 0.);
    let apex_m = metres[apex];
    let late = (metres[split] - power_m).max(0.);
    let target = |i: usize, mix: f64, amount: f64| {
        let [lo, hi] = problem.bounds[i];
        let previous = problem.ribbon.edges[i][0] - f64::from(base.track.edges[i][0]);
        (i, previous + (lo + mix * (hi - lo) - previous) * amount)
    };
    let base_brake = base.actions.iter().find(|edit| edit.0 <= entry.command_phase && entry.command_phase < edit.1)
        .and_then(|edit| edit.9?.brake_release);
    let observed_gear = (low.gear > 0 && low.gear as usize <= problem.gear_count)
        .then_some(GearRequest::Spatial(low.gear as u8));
    let sample = |id, channel| 0.5 * (1. + noise(id, channel));
    let mut trials = Vec::new();
    for shape in 0_usize..150 {
        let exit = at(power_m + (1.0 + 2.0 * sample(shape, 547)) * exit_reach);
        let to = match shape % 5 {
            0 => at(power_m + (5.0 + 3.0 * sample(shape, 557)) * exit_reach),
            1 => at(power_m + 0.66 * late),
            _ => whole.to,
        };
        let approach = at(brake_m + (sample(shape, 563) - 0.55) * lead);
        let apex = at(apex_m + (sample(shape, 569) - 0.28) * 2.6 * exit_reach);
        if !(from + 1 < approach && approach < apex && apex < exit && exit + 2 < to) { continue; }
        let window = Window { from, to, ..whole };
        let amount = 0.28 + 0.70 * sample(shape, 571);
        let ramp = |side: usize, n: f64| if side == 0 { n } else { 1. - n };
        let [entry_bias, apex_bias, exit_bias] = match shape % 3 {
            0 => [ramp(1 - inside, 0.22 * sample(shape, 577)), ramp(inside, 0.25 * sample(shape, 587)), sample(shape, 593)],
            1 => [ramp(1 - inside, 0.44 * sample(shape, 577)), 0.18 + 0.64 * sample(shape, 587), ramp(1 - inside, 0.38 * sample(shape, 593))],
            _ => [sample(shape, 577), sample(shape, 587), sample(shape, 593)],
        };
        let mut anchors = vec![target(approach, entry_bias, amount), target(apex, apex_bias, amount), target(exit, exit_bias, amount)];
        let next = at(power_m + (0.32 + 0.55 * sample(shape, 599)) * late);
        if exit + 2 < next && next + 2 < to {
            let side = usize::from(curvature(next) > 0.);
            let slots = [next, at(metres[next] + 1.3 * exit_reach)];
            anchors.push(target(slots[0], if shape % 2 == 0 { ramp(side, 0.30 * sample(shape, 601)) }
                else { sample(shape, 601) }, amount));
            if slots[1] > next && slots[1] + 2 < to { anchors.push(target(slots[1], sample(shape, 607), amount)); }
        }
        let Some(line) = fit_anchored_line(problem, base, window, &anchors, shape % 3 == 0) else { continue; };
        if line.track.road == base.track.road { continue; }
        let name = match shape % 3 { 0 => "corner-late-apex", 1 => "corner-open-arc", _ => "corner-linked-exit" };
        trials.push(Trial { name, window, policy: preserve_pedals(base, &line) });
        trials.push(Trial { name, window, policy: line.clone() });
        let end = to as f32;
        for variant in 0..20 {
            let id = shape * 20 + variant;
            let start = metres_to_phase(metres, brake_m + (sample(id, 613) - 0.57) * 1.7 * lead).max(from as f32);
            let green = metres_to_phase(metres, power_m + (sample(id, 617) - 0.65) * 1.8 * exit_reach);
            let full = metres_to_phase(metres, distance(green) + sample(id, 619) * 0.80 * exit_reach).min(exit as f32);
            if !(window.from as f32 <= start && start < green && green < full && full < end) { continue; }
            let release_speed = low.speed * (0.94 + 0.35 * sample(id, 631) as f32);
            let full_speed = release_speed + (entry.speed - release_speed) * (0.17 + 0.53 * sample(id, 641) as f32);
            let law = crate::fleet::BrakeRelease { grip_reserve: (0.32 + 0.48 * sample(id, 643)) as f32,
                ..crate::fleet::BrakeRelease::new(release_speed, full_speed, 1.) };
            let law = match variant % 5 { 0 => base_brake.unwrap_or(law), _ => law };
            if !law.valid() { continue; }
            let gear = if variant % 4 == 0 { None } else { observed_gear };
            let early_gas = if variant % 3 == 0 { 1. } else { (0.18 + 0.66 * sample(id, 647)) as f32 };
            let mut edits = Vec::with_capacity(4);
            if start > window.from as f32 {
                edits.push(RouteEdit(window.from as f32, start, 1., 0., false, 0., 0., 0., None, None));
            }
            edits.extend([
                RouteEdit(start, green, 0., 0., false, 0., 0., 0., gear,
                          Some(EditFeedback { brake_release: Some(law), ..Default::default() })),
                RouteEdit(green, full, early_gas, 0., false, 0., 0., 0., gear, None),
                RouteEdit(full, end, 1., 0., false, 0., 0., 0., None, None),
            ]);
            trials.push(Trial { name, window, policy: Policy { track: line.track.clone(),
                actions: overlay_route(&line.actions, &edits) } });
        }
    }
    trials
}

fn refine_corner_approach(problem: &Problem<'_>, base: &Policy, whole: Window, split: usize,
                          trace: &[RouteTrace], start: usize, work: usize) -> Vec<Trial> {
    use super::super::aggressive::{metres_to_phase, phase_to_metres, release_controls};

    let Some(braking) = strongest_brake_episode(trace, Window { to: split, ..whole }) else { return Vec::new(); };
    let entry = &braking[0];
    let last = braking.last().unwrap();
    let Some(original) = base.actions.iter().find(|edit| edit.0 <= last.command_phase && last.command_phase < edit.1)
        else { return Vec::new(); };
    let Some(law) = original.9.and_then(|rules| rules.brake_release) else { return Vec::new(); };
    let Some(power) = trace.iter().find(|row| row.command_phase >= original.1 && row.gas_command >= 0.9
        && row.command_phase < split as f32) else { return Vec::new(); };
    let metres = &problem.metres;
    let distance = |phase| phase_to_metres(metres, phase);
    let phase = |metres_at| metres_to_phase(metres, metres_at);
    let reach = f64::from(crate::fleet::steering_preview_distance(power.speed));
    let approach_reach = f64::from(crate::fleet::steering_preview_distance(entry.speed));
    let [start_m, end_m, full_m] = [original.0, original.1, power.command_phase].map(distance);
    let at = |s| metres.partition_point(|&m| m < s).clamp(whole.from, whole.to);
    let from = at(start_m - 1.25 * approach_reach);
    let sample = |id, channel| 0.5 * (1. + noise(id, channel));
    let low = trace.iter().filter(|row| last.command_phase <= row.command_phase
        && row.command_phase <= power.command_phase).min_by(|a, b| a.speed.total_cmp(&b.speed)).unwrap_or(last);
    let gap = (last.speed - low.speed).max(0.);
    let width = |i: usize| problem.bounds[i][1] - problem.bounds[i][0];
    let compact = |distance: f64, centre: f64, radius: f64| (1. - ((distance - centre) / radius).powi(2)).max(0.).powi(3);
    let mut trials = Vec::new();
    const PER_SHAPE: usize = 23;
    let first = start / PER_SHAPE;
    let shapes = (start % PER_SHAPE + work).div_ceil(PER_SHAPE);
    for shape in first..first + shapes {
        let to = match shape % 4 {
            0 => at(full_m + 5.5 * reach),
            1 => at(full_m + (metres[split] - full_m) * 0.83),
            _ => whole.to,
        };
        if to <= from + KNOTS { continue; }
        let window = Window { from, to, ..whole };
        let amplitude = [0.025, 0.05, 0.10, 0.18, 0.27][shape % 5];
        let turn = distance(low.command_phase) + (sample(shape, 653) - 0.5) * reach;
        let exit = full_m + (1.3 + 2. * sample(shape, 659)) * reach;
        let follow = full_m + (0.32 + 0.55 * sample(shape, 661)) * (metres[split] - full_m);
        let control = [(start_m + 0.55 * approach_reach, 1.45 * approach_reach, 673),
                       (turn, 2.0 * reach, 677), (exit, 2.5 * reach, 683), (follow, 4.0 * reach, 691)];
        let controls = control.map(|(centre, radius, channel)| {
            (centre, radius, noise(shape, channel) * amplitude * width(at(centre)))
        });
        let mut track = base.track.clone();
        for i in from + 2..to - 1 {
            let m = metres[i];
            let joint = smooth(((m - metres[from + 1]).min(metres[to - 1] - m) / reach).clamp(0., 1.));
            let offset = controls.iter().map(|&(centre, radius, delta)| delta * compact(m, centre, radius)).sum::<f64>();
            if offset == 0. { continue; }
            let previous = problem.ribbon.edges[i][0] - f64::from(base.track.edges[i][0]);
            problem.set_offset(&mut track, i, previous + offset * joint);
        }
        if track.road == base.track.road { continue; }
        trials.push(Trial { name: "corner-clearance-and-course", window,
            policy: Policy { track: track.clone(), actions: base.actions.clone() } });
        for variation in 0..PER_SHAPE - 1 {
            let id = shape * (PER_SHAPE - 1) + variation;
            let begin = phase(start_m + 0.36 * approach_reach * noise(id, 701)).max(from as f32);
            let throttle = phase(end_m + 0.85 * reach * noise(id, 709));
            let full = phase(full_m + 0.36 * reach * noise(id, 719)).max(throttle + 0.25);
            if !(begin < throttle && full < to as f32) { continue; }
            let release = law.release_m_s + (0.28 + gap * 0.63) * noise(id, 727) as f32;
            let rise = (law.full_m_s - law.release_m_s) * (0.82 + 0.38 * sample(id, 733) as f32);
            let brake = crate::fleet::BrakeRelease { release_m_s: release, full_m_s: release + rise, ..law };
            if !brake.valid() { continue; }
            let mut stop = *original;
            stop.0 = begin;
            stop.1 = throttle;
            stop.9.get_or_insert_with(Default::default).brake_release = Some(brake);
            let gear = original.8;
            let gas = if variation % 4 == 0 { 1. } else { (0.12 + 0.83 * sample(id, 739)) as f32 };
            let control_from = begin.min(original.0);
            let control_to = full.max(power.command_phase);
            let mut edits = Vec::with_capacity(4);
            if control_from < begin {
                edits.push(RouteEdit(control_from, begin, 1., 0., false, 0., 0., 0., gear, None));
            }
            edits.extend([stop, RouteEdit(throttle, full, gas, 0., false, 0., 0., 0., gear, None)]);
            if control_to > full {
                edits.push(RouteEdit(full, control_to, 1., 0., false, 0., 0., 0., gear, None));
            }
            let kept = release_controls(&base.actions, control_from, control_to);
            trials.push(Trial { name: "corner-release-and-course", window,
                policy: Policy { track: track.clone(), actions: overlay_route(&kept, &edits) } });
        }
    }
    trials.into_iter().skip(start % PER_SHAPE).take(work).collect()
}

fn motion_join_station(problem: &Problem<'_>, whole: Window, trace: &[RouteTrace], stations: &[usize]) -> Option<usize> {
    let braking = strongest_brake_episode(trace, whole)?;
    let last = braking.last().unwrap();
    let return_to_power = trace.iter().find(|row| row.command_phase > last.command_phase
        && row.gas_command > 0.05 && row.brake_command <= 0.02)?;
    let exit = stations.iter().copied().find(|&i| i as f32 > return_to_power.command_phase)?;
    let at_exit = trace.iter().find(|row| row.command_phase >= exit as f32)?;
    let reach = f64::from(crate::fleet::steering_preview_distance(at_exit.speed));
    let exit_preview = problem.metres[exit] + reach;
    let to = problem.metres.partition_point(|&metres| metres < exit_preview).min(whole.to);
    (to > whole.from + KNOTS && to < whole.to).then_some(to)
}

fn linked_motion_brake_trials(problem: &Problem<'_>, base: &Policy, whole: Window, trace: &[RouteTrace],
                              stations: &[usize], motion: &[Option<f64>]) -> Vec<Trial> {
    let mut trials = motion_brake_trials(problem, base, whole, trace, motion);
    if let Some(to) = motion_join_station(problem, whole, trace, stations) {
        // The fit can rejoin after the powered exit instead of moving the
        // guide through the entire following bend. Both branches are scored to the guard.
        trials.extend(motion_brake_trials(problem, base, Window { to, ..whole }, trace, motion));
    }
    trials
}

fn join_course_trials(problem: &Problem<'_>, base: &Policy, whole: Window, station: usize,
                      reference: JoinMotion, trial: JoinMotion) -> Vec<Trial> {
    let Some([drift, course, _, _, time]) = join_difference(reference, trial) else { return Vec::new(); };
    let metres = &problem.metres;
    let centre = metres[station];
    let before = f64::from(crate::fleet::steering_preview_distance(trial.speed_m_s));
    let at = |distance| metres.partition_point(|&m| m < distance).clamp(whole.from, whole.to);
    let from = at(centre - 1.7 * before);
    let course_in = at(centre - 0.52 * before).max(from + 2);
    let course_out = at(centre + 0.56 * before).max(course_in + 1);
    let to = at(centre + 3. * before);
    if course_out + 1 >= to { return Vec::new(); }
    let window = Window { from, to, ..whole };
    let lateral_speed = course.sin() * trial.speed_m_s;
    let offset = |i: usize| problem.ribbon.edges[i][0] - f64::from(base.track.edges[i][0]);
    let anchor = |i: usize, delta: f32| {
        let [lo, hi] = problem.bounds[i];
        (i, (offset(i) + f64::from(delta)).clamp(lo, hi))
    };
    let mut alternatives = Vec::new();
    for (course_gain, position_gain) in [(0.25, 0.), (0.50, 0.), (1., 0.), (0.5, 0.25), (1., 0.50), (1.5, 0.35)] {
        let translation = -position_gain * drift;
        let slope = course_gain * lateral_speed * time * 0.5;
        // The fit can change the approach to the plane and the course leaving it independently.
        let anchors = [anchor(course_in, translation + slope), anchor(course_out, translation - slope)];
        if let Some(line) = fit_anchors(problem, base, window, &anchors) {
            let policy = preserve_pedals(base, &line);
            if policy.track.road != base.track.road {
                alternatives.push(Trial { name: "velocity-joined-course", window, policy });
            }
        }
    }
    alternatives
}

#[derive(Clone, Copy)]
struct ExitHazard {
    onset: f32,
    station: usize,
    speed: f32,
    correction: f64,
}

fn exit_hazard(trace: &[RouteTrace], window: Window, after: f32) -> Option<ExitHazard> {
    let active = |row: &RouteTrace| row.command_phase >= after.max(window.from as f32)
        && row.command_phase < window.to as f32 && row.edge_pedal_request.is_some();
    let first = trace.iter().position(active)?;
    let onset = &trace[first];
    // Take the first forecast interval. A later stationary contact may have
    // a deeper overlap and no remaining authority to change the approach.
    let ([side, hazard], clearance) = trace[first..].iter().take((0.48 / STEP) as usize + 1)
        .filter(|row| row.command_phase < window.to as f32)
        .flat_map(|row| row.edge_projection.into_iter().flatten().enumerate()
            .filter_map(|(side, hazard)| hazard.map(|sample| ([side, sample.station], sample.clearance_m))))
        .min_by(|a, b| a.1.total_cmp(&b.1))?;
    let margin = crate::fleet::EDGE_FORECAST_RESERVE_M - clearance;
    let correction = f64::from(if side == 0 { margin } else { -margin });
    (hazard < window.to && margin > 0.).then_some(ExitHazard {
        onset: onset.command_phase, station: hazard, speed: onset.speed, correction,
    })
}

#[derive(Clone, Copy)]
struct BrakeDifference {
    begin: f32,
    peak: f32,
    end: f32,
    strength: f32,
    speed: f32,
}

fn extra_brake(trace: &[RouteTrace], reference: &[RouteTrace], actions: &[RouteEdit],
               window: Window, after: f32) -> Option<BrakeDifference> {
    let mut matched = 0;
    let mut best: Option<BrakeDifference> = None;
    let mut episode: Option<BrakeDifference> = None;
    for row in trace.iter().filter(|row| (after.max(window.from as f32)..window.to as f32).contains(&row.command_phase)) {
        while reference.get(matched + 1).is_some_and(|next| next.phase <= row.phase) { matched += 1; }
        let Some(previous) = reference.get(matched) else { break; };
        let expected = reference.get(matched + 1).map_or(previous.brake_command, |next| {
            let blend = ((row.phase - previous.phase) / (next.phase - previous.phase).max(f32::EPSILON)).clamp(0., 1.);
            previous.brake_command + blend * (next.brake_command - previous.brake_command)
        });
        let programmed = actions.iter().any(|edit| (edit.0..edit.1).contains(&row.command_phase)
            && (edit.2 >= 0. || edit.9.is_some_and(|feedback| feedback.brake_release.is_some())));
        let surplus = row.brake_command - expected;
        if !programmed && row.edge_speed == 0. && surplus > 0.05 {
            let sample = episode.get_or_insert(BrakeDifference {
                begin: row.command_phase, end: row.command_phase, peak: row.command_phase, strength: 0., speed: row.speed,
            });
            sample.end = row.command_phase;
            sample.strength += surplus * row.speed * STEP as f32;
        } else if let Some(sample) = episode.take()
            && best.is_none_or(|old| sample.strength > old.strength) { best = Some(sample); }
    }
    if let Some(sample) = episode && best.is_none_or(|old| sample.strength > old.strength) { best = Some(sample); }
    best.map(|mut sample| {
        sample.peak = trace.iter().filter(|row| (sample.begin..=sample.end).contains(&row.command_phase))
            .max_by(|a, b| a.brake_command.total_cmp(&b.brake_command)).map_or(sample.begin, |row| row.command_phase);
        sample
    })
}

#[test]
fn continuation_review_identifies_the_additional_nominal_brake() {
    let row = |phase, brake_command, edge_speed| RouteTrace {
        phase, command_phase: phase, speed: 20., brake_command, edge_speed, ..Default::default()
    };
    let trace = [row(3., 0.8, 0.8), row(4., 0.7, 0.), row(5., 0., 0.),
        row(6., 0.15, 0.), row(7., 0.25, 0.), row(8., 0., 0.)];
    let reference = trace.each_ref().map(|sample| row(sample.phase, 0., 0.));
    let edits = [RouteEdit(4., 5., 0., 0.7, false, 0., 0., 0., None, None)];
    let window = Window { from: 2, to: 10, gates: 1 };
    let brake = extra_brake(&trace, &reference, &edits, window, 2.).unwrap();
    assert_eq!([brake.begin, brake.peak, brake.end], [6., 7., 7.]);
}

fn repair_window_trials(problem: &Problem<'_>, challenger: &Policy, reference: &Policy, whole: Window,
                        repair: RepairWindow) -> Vec<Trial> {
    use super::super::aggressive::phase_to_metres;

    let metres = &problem.metres;
    let at = |distance| metres.partition_point(|&m| m < distance).clamp(whole.from, whole.to);
    let offset = |policy: &Policy, i: usize| problem.ribbon.edges[i][0] - f64::from(policy.track.edges[i][0]);
    let anchor = |i: usize, delta: f64| {
        let [lo, hi] = problem.bounds[i];
        (i, (offset(challenger, i) + delta).clamp(lo, hi))
    };
    let (begin, centre, end, speed) = match repair {
        RepairWindow::Edge(hazard) => (phase_to_metres(metres, hazard.onset), metres[hazard.station], metres[hazard.station], hazard.speed),
        RepairWindow::Brake(brake) => (phase_to_metres(metres, brake.begin), phase_to_metres(metres, brake.peak),
            phase_to_metres(metres, brake.end), brake.speed),
    };
    let reach = f64::from(crate::fleet::steering_preview_distance(speed));
    let mut trials = Vec::new();
    for (shape, lead) in [1.35, 2.45, 3.60, 4.70].into_iter().enumerate() {
        for follow in [1.65, 2.9, 4.0] {
            let from = at(begin - lead * reach);
            let to = at(end + follow * reach);
            if from + KNOTS >= to { continue; }
            let window = Window { from, to, ..whole };
            let approach = at(begin - 0.64 * reach).clamp(from + 2, to - 4);
            let apex = at(centre).clamp(approach + 1, to - 3);
            let exit = at(end + 0.57 * reach).clamp(apex + 1, to - 2);
            for sample in 0..16 {
                let id = shape * 16 + sample;
                let positions = [approach, apex, exit];
                let anchors: [_; 3] = positions.map(|i| {
                    let toward_reference = offset(reference, i) - offset(challenger, i);
                    let amount = 0.2 + 0.75 * noise(id, 491).abs();
                    let delta = match repair {
                        RepairWindow::Edge(hazard) => {
                            let offset = hazard.correction * if i == approach { 0.8 * noise(id, 499) }
                                else if i == apex { amount } else { 0.70 * amount };
                            if sample % 2 == 0 { 0.5 * amount * toward_reference + offset } else { offset }
                        }
                        RepairWindow::Brake(_) => {
                            let room = problem.bounds[i][1] - problem.bounds[i][0];
                            let side = noise(id, if i == apex { 503 } else if i == approach { 509 } else { 521 });
                            0.12 * amount * room * side
                        }
                    };
                    anchor(i, delta)
                });
                let Some(line) = fit_anchored_line(problem, challenger, window, &anchors, sample % 3 == 0) else { continue; };
                if line.track.road == challenger.track.road { continue; }
                let family = match repair { RepairWindow::Edge(_) => "repair-exit-clearance", RepairWindow::Brake(_) => "repair-extra-brake" };
                trials.push(Trial { name: family, window, policy: preserve_pedals(challenger, &line) });
                match repair {
                    RepairWindow::Edge(hazard) if sample % 2 == 0 => {
                        let start = super::super::aggressive::metres_to_phase(metres, begin - 0.32 * reach).max(from as f32);
                        let finish = super::super::aggressive::metres_to_phase(metres, end + reach).min(to as f32);
                        if start < hazard.onset && hazard.onset < finish {
                            let gas = 0.60 + 0.34 * noise(id, 523).abs() as f32;
                            let edit = RouteEdit(start, finish, gas, 0., false, 0., 0., 0., None, None);
                            trials.push(Trial { name: family, window, policy: Policy {
                                track: line.track, actions: overlay_route(&challenger.actions, &[edit]),
                            }});
                        }
                    }
                    RepairWindow::Brake(brake) => {
                        let start = brake.begin.max(from as f32);
                        let finish = (brake.end + 1.).min(to as f32);
                        if start < finish {
                            let gas = if sample % 3 == 0 { 1. } else { 0.5 * noise(id, 541).abs() as f32 };
                            let edit = RouteEdit(start, finish, gas, 0., false, 0., 0., 0., None, None);
                            trials.push(Trial { name: family, window, policy: Policy {
                                track: line.track, actions: overlay_route(&challenger.actions, &[edit]),
                            }});
                        }
                    }
                    _ => {}
                }
            }
        }
    }
    trials
}

#[derive(Clone, Copy)]
enum RepairWindow {
    Edge(ExitHazard),
    Brake(BrakeDifference),
}

struct ContinuationRepairs {
    trials: Vec<Trial>,
    evidence: Value,
    edge_groups: Vec<Range<usize>>,
    failed_releases: Vec<usize>,
}

fn brake_placement(problem: &Problem<'_>, base: &Policy, whole: Window, trace: &[RouteTrace], stage: Stage,
                   link_station: Option<usize>) -> Vec<Trial> {
    use super::super::aggressive::{metres_to_phase, phase_to_metres};

    let grip = !matches!(stage, Stage::BrakePlacement);
    let replan_exit = stage.scores_handoff();
    let coupled = matches!(stage, Stage::CoupledBrakeExit);
    let Some(main) = strongest_brake_episode(trace, whole) else { return Vec::new(); };
    let entry = &main[0];
    // Include a second pressure application inside the same interruption.
    // The following bend can demand its own braking even below entry speed.
    let first = trace.iter().position(|row| std::ptr::eq(row, entry)).unwrap();
    let interrupted_until = interrupted_power(trace, whole).into_iter()
        .find(|&[start, end, _]| start <= entry.command_phase && entry.command_phase <= end).map(|span| span[1]);
    let braking = interrupted_until.and_then(|end| {
        trace[first..].iter().take_while(|row| row.command_phase <= end)
            .enumerate().filter(|(_, row)| row.brake_command > 0.05).last()
            .map(|(i, _)| &trace[first..=first + i])
    }).unwrap_or(main);
    let release = braking.last().unwrap();
    let coast = if coupled { coast_before_power(trace, first + braking.len() - 1, whole) } else { None };
    let active_release = coast.and_then(|_| base.actions.iter().find(|edit| {
        edit.0 <= release.command_phase && release.command_phase < edit.1
    })).copied().and_then(|edit| edit.9?.brake_release.map(|law| (edit, law)));
    let coast_speed_loss = coast.and_then(|[_, resume]| trace.iter().find(|row| row.command_phase >= resume))
        .map_or(0., |row| (release.speed - row.speed).max(0.));
    let distance = |phase| phase_to_metres(&problem.metres, phase);
    let phase = |metres| metres_to_phase(&problem.metres, metres);
    let [start_m, release_m] = [entry, release].map(|row| distance(row.command_phase));
    let span = release_m - start_m;
    if span <= 0. || release.speed >= entry.speed { return Vec::new(); }
    let preview = f64::from(crate::fleet::steering_preview_distance(entry.speed));
    let station = |metres| problem.metres.partition_point(|&value| value < metres);
    let fit_lead = if coupled { 1.65 * preview } else { preview };
    let from = station(start_m - fit_lead).max(whole.from);
    if from + KNOTS >= whole.to { return Vec::new(); }
    let earlier = trace[..first].iter().find(|row| row.command_phase >= whole.from as f32 && row.brake_command > 0.05)
        .and_then(|row| {
            let lead = f64::from(crate::fleet::steering_preview_distance(row.speed));
            let begin = station(distance(row.command_phase) - lead).max(whole.from);
            (begin < from).then_some(begin)
        });
    let [rear, front] = problem.ribbon.wheels.iter().map(|wheel| wheel[0]).fold([0.0_f64; 2],
        |[lo, hi], x| [lo.min(x), hi.max(x)]);
    let wheelbase = front - rear;
    let look_out = f64::from(crate::fleet::steering_preview_distance(release.speed));
    let turn_range = station(start_m).max(from + 2)..station(release_m + 2. * look_out).min(whole.to - 1);
    let Some((turn, angle)) = turn_range.map(|i| (i, survey_turn(problem, i, wheelbase)))
        .filter(|&(_, angle)| angle.is_finite() && angle != 0.)
        .max_by(|a, b| a.1.abs().total_cmp(&b.1.abs())) else { return Vec::new(); };
    let inside = usize::from(angle > 0.);
    let turn_m = problem.metres[turn];
    let toward = |i: usize, side: usize, amount: f64| {
        let offset = problem.ribbon.edges[i][0] - f64::from(base.track.edges[i][0]);
        offset + amount * (problem.bounds[i][side] - offset)
    };
    let peak = braking.iter().map(|row| row.brake_command).fold(0., f32::max);
    let room = braking_distance_reserve(&problem.metres, braking, peak).max(0.5 * look_out);
    let return_m = interrupted_until.map(distance).unwrap_or(release_m);
    let linked_power_end = if replan_exit {
        interrupted_power(trace, whole).into_iter().find(|&[begin, _, _]| distance(begin) > return_m)
            .map_or(whole.to as f32, |next| next[0])
    } else { whole.to as f32 };
    let sample = |id, channel| 0.5 * (1. + noise(id, channel));
    let mut trials = Vec::new();
    let standard_shapes = 30;
    let open_apex_shapes = if coupled { 18 } else { 0 };
    for shape in 0_usize..standard_shapes + open_apex_shapes {
        let open_apex = shape >= standard_shapes;
        let approach_start = if coupled { start_m - 0.30 * preview } else { start_m };
        let outside = station(approach_start + sample(shape, 301) * (turn_m - approach_start));
        let apex_lead = if open_apex { 0.15 } else { 0.40 };
        let apex = station(turn_m + (sample(shape, 311) - apex_lead) * look_out);
        let exit = station(turn_m.max(release_m) + (0.65 + sample(shape, 313)) * look_out);
        if !(outside < apex && apex < exit && exit < whole.to - 1) { continue; }
        let exit_m = problem.metres[exit];
        let localized = shape % 3 != 0;
        let begin = if shape % 3 == 2 { earlier.unwrap_or(from) } else { from };
        // Rejoin with a full steering preview beyond the edited exit. Keep
        // an alternative whose fit can extend to the common scoring guard.
        let to = if coupled && localized {
            // Refit through powered acceleration. Keep the clean downstream
            // guide available as a separate hypothesis from a full refit.
            station((exit_m + (3. + 2. * sample(shape, 333)) * look_out)
                .max(return_m + 3. * look_out)).min(whole.to)
        } else if localized && !grip {
            station((exit_m + 2. * look_out).max(return_m + 3. * look_out)).min(whole.to)
        } else { whole.to };
        if exit + 1 >= to { continue; }
        let window = Window { from: begin, to, ..whole };
        let end = to as f32;
        let finish_m = problem.metres[to];
        let scale = if coupled { [0.20, 0.50, 1.][shape % 3] }
            else if localized { 0.40 } else { 1. };
        // A shorter inside line can trade away more speed than it gains in
        // distance. Search a wider apex with its own brake and exit fit too.
        let apex_side = if open_apex { 1 - inside } else { inside };
        let approach = [
            (outside, toward(outside, 1 - inside, scale * (0.06 + 0.62 * sample(shape, 317)))),
            (apex, toward(apex, apex_side, scale * (0.06 + 0.66 * sample(shape, 319)))),
        ];
        let mut anchors = approach.to_vec();
        if replan_exit {
            let continuation = station(exit_m + (1. + sample(shape, 379)) * look_out).min(to - 2);
            // Two independent exit offsets let the car leave on different courses.
            // Refit through the linked guard, keeping the incoming preview fixed.
            for (i, channel) in [(exit, 331), (continuation, 383)] {
                if anchors.last().is_some_and(|&(previous, _)| i <= previous) { continue; }
                let offset = noise(shape, channel);
                anchors.push((i, toward(i, usize::from(offset > 0.), 0.80 * scale * offset.abs())));
            }
            if let Some(link) = link_station {
                let link_m = problem.metres[link];
                let position = noise(shape, 397);
                let course = noise(shape, 401);
                // Offset both sides of the powered split so arrival position
                // and course can vary independently of the apex.
                for (i, offset) in [(station(link_m - look_out), position - 0.5 * course),
                                    (station(link_m + look_out).min(to - 2), position + 0.5 * course)] {
                    if anchors.last().is_some_and(|&(previous, _)| i <= previous) { continue; }
                    anchors.push((i, toward(i, usize::from(offset > 0.), 0.5 * scale * offset.abs())));
                }
            }
        } else {
            anchors.push((exit, toward(exit, 1 - inside, scale * (0.06 + 0.70 * sample(shape, 331)))));
        }
        let fitted = if replan_exit && shape.is_multiple_of(3) {
            fit_anchored_line(problem, base, window, &anchors, true)
        } else { fit_anchors(problem, base, window, &anchors) };
        let Some(line) = fitted else { continue; };
        if !localized && let Some([coast_start, power_start]) = coast {
            // Sample near the feasible line before replacing the entire fit.
            // The common endpoint tangents and surveyed bounds survive blending.
            for strength in [0.06, 0.18, 0.42] {
                let mut track = base.track.clone();
                for i in window.from + 2..window.to - 1 {
                    let original = f64::from(base.track.edges[i][0]);
                    let fitted = f64::from(line.track.edges[i][0]);
                    let offset = problem.ribbon.edges[i][0] - original - strength * (fitted - original);
                    problem.set_offset(&mut track, i, offset);
                }
                if track.road == base.track.road { continue; }
                for advance in [0.12, 0.28, 0.50, 0.72] {
                    let power = power_start - advance * (power_start - coast_start);
                    let edit = RouteEdit(power, power_start, 1., 0., false, 0., 0., 0., None, None);
                    trials.push(Trial { name: "grip-exit-close-coast", window, policy: Policy {
                        track: track.clone(), actions: overlay_route(&base.actions, &[edit]),
                    }});
                    let Some((mut braking, law)) = active_release else { continue; };
                    // Search throttle and the existing continuous release law together.
                    // Keep the calibrated peak brake and the incumbent gearbox commands.
                    braking.0 = braking.0.max(window.from as f32);
                    braking.1 = braking.1.min(power);
                    if braking.0 >= braking.1 { continue; }
                    for (gas, release_gain) in [(0.30, 0.), (0.62, 0.), (0.45, 0.10), (0.78, 0.20)] {
                        let release_m_s = law.release_m_s + release_gain * coast_speed_loss;
                        let brake_release = crate::fleet::BrakeRelease { release_m_s, ..law };
                        if !brake_release.valid() { continue; }
                        let rules = braking.9.get_or_insert_with(Default::default);
                        rules.brake_release = Some(brake_release);
                        let power_edit = RouteEdit(power, power_start, gas, 0., false, 0., 0., 0., None, None);
                        trials.push(Trial { name: "grip-exit-balanced-power", window, policy: Policy {
                            track: track.clone(), actions: overlay_route(&base.actions, &[braking, power_edit]),
                        }});
                    }
                }
            }
        }
        for variant in 0..48 {
            let id = shape * 48 + variant;
            let shift = sample(id, 337);
            let displacement = if coupled {
                // An earlier brake can use less of the lateral grip budget.
                // Derive the search span from the observed approach speed.
                preview * (-0.90 + 1.45 * shift)
            } else {
                let delay = if grip { -0.45 + 1.70 * shift }
                    else if localized { 0.025 + 0.85 * shift * shift } else { 0.10 + 1.15 * shift };
                delay * room
            };
            let brake_m = start_m + displacement;
            let power_m = release_m + (sample(id, 347) - 0.30) * look_out;
            let [start, power] = [brake_m, power_m].map(phase);
            let powered_to = phase((exit_m + sample(id, 349) * look_out).min(finish_m));
            if !(window.from as f32 <= start && start < power && power < powered_to && powered_to <= end) { continue; }
            let release_m_s = release.speed * (0.66 + 0.52 * sample(id, 353) as f32);
            let full_m_s = release_m_s + (entry.speed - release_m_s) * (0.17 + 0.48 * sample(id, 359) as f32);
            let pressure = if coupled { (peak * (0.48 + 1.12 * sample(id, 367) as f32)).min(1.) }
                else if grip { (peak * (0.88 + 0.68 * sample(id, 367) as f32)).min(1.) }
                else { (peak * (0.94 + 0.43 * sample(id, 367) as f32)).min(1.) };
            let brake = crate::fleet::BrakeRelease::new(release_m_s, full_m_s, pressure);
            if !brake.valid() { continue; }
            let contact = crate::fleet::BrakeRelease { grip_reserve: (0.12 + 0.60 * sample(id, 373)) as f32, ..brake };
            if replan_exit {
                let pressure_law = if variant % 4 < 2 { brake } else { contact };
                let brake = RouteEdit(start, power, 0., 0., false, 0., 0., 0., None,
                    Some(EditFeedback { brake_release: Some(pressure_law), ..Default::default() }));
                let approach = RouteEdit(window.from as f32, start, 1., 0., false, 0., 0., 0., None, None);
                // Include power all the way through scoring so a short lift
                // in the parent cannot rule out a faster linked continuation.
                let acceleration_end = match variant % 3 {
                    0 => end,
                    1 => link_station.map(|link| (link as f32).max(powered_to))
                        .unwrap_or(linked_power_end).min(end).max(power),
                    _ => powered_to,
                };
                let acceleration_end = if acceleration_end > power { acceleration_end } else { powered_to };
                let power_on = RouteEdit(power, acceleration_end, 1., 0., false, 0., 0., 0., None, None);
                let mut gears: Vec<_> = (1..=problem.gear_count).filter_map(|gear| {
                    let torque = problem.drive.wheel_torque(f64::from(release_m_s), gear);
                    (torque > 0.).then_some((gear as u8, torque))
                }).collect();
                gears.sort_by(|a, b| b.1.total_cmp(&a.1));
                let [automatic, torque, alternate] = if open_apex {
                    ["open-apex-automatic", "open-apex-torque", "open-apex-alternate"]
                } else { ["grip-exit-automatic", "grip-exit-torque", "grip-exit-alternate"] };
                for (name, gear) in std::iter::once((automatic, None)).chain(
                    gears.into_iter().take(2).zip([torque, alternate])
                        .map(|((gear, _), name)| (name, Some(GearRequest::Spatial(gear))))) {
                    let mut braking = brake.clone();
                    braking.8 = gear;
                    let mut exit_power = power_on.clone();
                    exit_power.8 = gear;
                    let mut edits = Vec::with_capacity(4);
                    edits.extend([approach.clone(), braking]);
                    if gear.is_some() {
                        // Return gear selection to the normal controller during acceleration.
                        let keep = power + (powered_to.min(acceleration_end) - power) * (0.05 + 0.90 * sample(id, 389) as f32);
                        exit_power.1 = keep;
                        let mut resume = power_on.clone();
                        resume.0 = keep;
                        edits.extend([exit_power, resume]);
                    } else {
                        edits.push(exit_power);
                    }
                    trials.push(Trial { name, window, policy: Policy { track: line.track.clone(),
                        actions: overlay_route(&line.actions, &edits) } });
                }
                continue;
            }
            let families = [("brake-placement", brake), ("contact-brake-placement", contact)];
            for (name, brake_release) in families.into_iter().take(if grip { 2 } else { 1 }) {
                let mut edits = vec![RouteEdit(window.from as f32, start, 1., 0., false, 0., 0., 0., None, None),
                    RouteEdit(start, power, 0., 0., false, 0., 0., 0., None,
                        Some(EditFeedback { brake_release: Some(brake_release), ..Default::default() }))];
                if !grip && variant.is_multiple_of(2) {
                    let speed = f64::from(release_m_s);
                    let gear = (1..=problem.gear_count).max_by(|&a, &b| {
                        problem.drive.wheel_torque(speed, a).total_cmp(&problem.drive.wheel_torque(speed, b))
                    }).unwrap() as u8;
                    edits.extend(staged_gears([power, powered_to], gear, trace, &problem.drive, id, 1.));
                } else {
                    edits.push(RouteEdit(power, powered_to, 1., 0., false, 0., 0., 0., None, None));
                }
                trials.push(Trial { name, window, policy: Policy {
                    track: line.track.clone(), actions: overlay_route(&line.actions, &edits),
                }});
            }
        }
    }
    trials
}

#[test]
fn release_coast_is_measured_after_service_brake_fades() {
    let row = |command_phase, gas_command, brake_command| RouteTrace {
        command_phase, gas_command, brake_command, gear: 1, selected_gear: 1, ..Default::default()
    };
    let trace = [row(10., 0., 0.7), row(12., 0., 0.08), row(14., 0., 0.01), row(15., 0., 0.), row(17., 1., 0.)];
    let window = Window { from: 6, to: 24, gates: 1 };
    assert_eq!(coast_before_power(&trace, 1, window), Some([14., 17.]));
    assert_eq!(coast_before_power(&trace, 1, Window { to: 16, ..window }), None);
}

#[test]
fn brake_placement_reserve_counts_pressure_over_distance() {
    let row = |command_phase, brake_command| RouteTrace { command_phase, brake_command, ..Default::default() };
    let metres = [0., 4., 16., 40.];
    let trace = [row(0., 0.8), row(1., 0.8), row(2., 0.), row(3., 0.)];
    assert_eq!(braking_distance_reserve(&metres, &trace, 0.8), 30.);
    let full = trace.map(|mut row| { row.brake_command = 0.8; row });
    assert_eq!(braking_distance_reserve(&metres, &full, 0.8), 0.);
}

fn rotation_candidates(problem: &Problem<'_>, base: &Policy, whole: Window, braking: &[RouteTrace],
                       recover: bool) -> Vec<Trial> {
    use super::super::aggressive::{metres_to_phase, phase_to_metres, release_controls};

    let entry = &braking[0];
    let release = &braking[braking.len() - 1];
    let entry_m = phase_to_metres(&problem.metres, entry.command_phase);
    let release_m = phase_to_metres(&problem.metres, release.command_phase);
    let span = release_m - entry_m;
    let reach = f64::from(crate::fleet::steering_preview_distance(entry.speed));
    let from = problem.metres.partition_point(|&m| m < entry_m - reach).max(whole.from);
    if from + KNOTS >= whole.to || span <= 0. { return Vec::new(); }
    let window = Window { from, ..whole };
    let [rear, front] = problem.ribbon.wheels.iter().map(|wheel| wheel[0]).fold([0.0_f64; 2],
        |[lo, hi], x| [lo.min(x), hi.max(x)]);
    let wheelbase = front - rear;
    let phase = |fraction| metres_to_phase(&problem.metres, entry_m + span * fraction);
    let turn_range = (entry.command_phase.ceil() as usize).max(from + 2)..whole.to - 1;
    let turns: Vec<_> = turn_range.map(|i| (i, survey_turn(problem, i, wheelbase)))
        .filter(|&(_, angle)| angle.is_finite()).collect();
    let sum: f64 = turns.iter().map(|&(_, angle)| angle).sum();
    if sum.abs() <= f64::EPSILON { return Vec::new(); }
    let direction = sum.signum();
    let inside = usize::from(direction > 0.);
    let mut total = 0.;
    let progress: Vec<_> = turns.iter().map(|&(i, angle)| {
        total += (direction * angle).max(0.);
        (i, total)
    }).collect();
    let turn_at = |fraction| progress[progress.partition_point(|&(_, angle)| angle < fraction * total)].0;
    let toward = |i: usize, side: usize, fraction: f64| {
        let current = problem.ribbon.edges[i][0] - f64::from(base.track.edges[i][0]);
        current + fraction * (problem.bounds[i][side] - current)
    };
    let end = whole.to as f32;
    let controls = release_controls(&base.actions, from as f32, end);
    let gears: Vec<_> = base.actions.iter().filter_map(|row| {
        let start = row.0.max(from as f32);
        let finish = row.1.min(end);
        (start < finish && row.8.is_some()).then_some(RouteEdit(start, finish, -1., 0., false,
            0., 0., 0., row.8, None))
    }).collect();
    let controls = overlay_route(&controls, &gears);

    let mut lines = Vec::new();
    for outside_fraction in [0.12, 0.24] {
        let outside = turn_at(outside_fraction);
        for apex_fraction in [0.47, 0.60, 0.73] {
            let apex = turn_at(apex_fraction);
            if outside >= apex { continue; }
            for room in [0.28, 0.58] {
                if let Some(line) = fit_anchors(problem, base, window, &[
                    (outside, toward(outside, 1 - inside, room)),
                    (apex, toward(apex, inside, room)),
                ]) && line.track.road[from..=whole.to] != base.track.road[from..=whole.to] {
                    lines.push(line.track);
                }
            }
        }
    }
    let peak = braking.iter().map(|row| row.brake_command).fold(0., f32::max);
    let low = braking.iter().map(|row| row.speed).fold(release.speed, f32::min);
    let brake_starts: &[(f64, f32)] = if recover {
        &[(-0.15, 1.10), (-0.08, 0.84), (0., 0.96), (0.08, 1.12)]
    } else { &[(0., 1.), (0.08, 1.25), (0.16, 1.50)] };
    let throttle_starts: &[(f64, f32)] = if recover {
        &[(0.66, 1.23), (0.76, 1.19), (0.87, 1.12), (0.98, 1.08)]
    } else { &[(0.72, 1.21), (0.83, 1.15), (0.94, 1.09), (1.03, 1.03)] };
    let rotation: &[(_, _, _, _, _)] = if recover {
        &[("rotation-progressive", 0.41, 0., 0., 0.), ("rotation-progressive", 0.57, 0.07, 0., 0.),
          ("rotation-recovery", 0.45, 0.08, 0.20, 0.), ("rotation-recovery", 0.53, 0.13, 0.38, 0.),
          ("rotation-recovery", 0.62, 0.19, 0.52, 0.), ("rotation-recovery", 0.56, 0., 0.28, 0.)]
    } else {
        &[("rotation-pedals", 0.48, 0., 0., 0.), ("rotation-steer", 0.45, 0.08, 0., 0.),
          ("rotation-steer", 0.60, 0.16, 0., 0.), ("rotation-steer", 0.69, 0.27, 0., 0.),
          ("rotation-unwind", 0.45, 0.14, 0., 0.055), ("rotation-unwind", 0.58, 0.23, 0., 0.085)]
    };
    let changes_gear = recover && entry.gear > 0 && braking.iter().any(|row| row.gear != entry.gear);
    let mut trials = Vec::new();
    for track in lines {
        for &(start_fraction, pressure_scale) in brake_starts {
            let start = phase(start_fraction);
            for &(drive_fraction, release_speed_scale) in throttle_starts {
                let drive = phase(drive_fraction);
                if start <= from as f32 || drive >= end { continue; }
                let release_m_s = low * release_speed_scale;
                // Allow full braking well below entry speed and taper only
                // near the slower part of the manoeuvre.
                let full_m_s = if recover { release_m_s + (entry.speed - release_m_s) * 0.42 } else { entry.speed };
                let brake_release = crate::fleet::BrakeRelease::new(release_m_s, full_m_s, (peak * pressure_scale).min(1.));
                if !brake_release.valid() { continue; }
                for &(name, onset, bias, correction, unwind) in rotation {
                    let turn = phase(onset);
                    let recovery = if correction > 0. { end } else {
                        metres_to_phase(&problem.metres, entry_m + span * drive_fraction + 3. * wheelbase).min(end)
                    };
                    if !(start < turn && turn < drive && drive < recovery) { continue; }
                    let stability = (correction > 0.).then_some(crate::fleet::Stability { onset_deg: 6.,
                        full_deg: 17., steering: correction, throttle_cut: 0. });
                    let braking = |a, b, trim| RouteEdit(a, b, 0., 0., false, trim, 0., 0., None,
                        Some(EditFeedback { brake_release: Some(brake_release), ..Default::default() }));
                    let power = |a, b, trim, feedback| RouteEdit(a, b, 1., 0., false, trim, 0., 0., None, feedback);
                    let sign = direction as f32;
                    let mut edits = vec![power(from as f32, start, 0., None), braking(start, turn, 0.),
                        braking(turn, drive, sign * bias), power(drive, recovery, -sign * unwind, stability.map(EditFeedback::from))];
                    if recovery < end { edits.push(power(recovery, end, 0., None)); }
                    let actions = overlay_route(&controls, &edits);
                    if changes_gear {
                        // Compare engine braking and shift interruptions on the
                        // same changed line with the entry gear still connected.
                        let keep = RouteEdit(start, drive, -1., 0., false, 0., 0., 0.,
                            Some(GearRequest::Spatial(entry.gear as u8)), None);
                        let held = overlay_route(&actions, &[keep]);
                        if held != actions {
                            trials.push(Trial { name: "rotation-entry-gear", window,
                                policy: Policy { track: track.clone(), actions: held } });
                        }
                    }
                    trials.push(Trial { name, window, policy: Policy { track: track.clone(), actions } });
                }
            }
        }
    }
    trials
}

impl Context<'_> {
    fn continuation_repairs(&self, scene: &Scene, base: &Policy, baseline: &RouteEvaluation,
                            whole: Window, after: f32) -> SearchResult<ContinuationRepairs> {
        let challenger = self.challenger.ok_or("missing continuation challenger")?;
        let mut hazards = Vec::new();
        let mut braking = Vec::new();
        let mut evidence = Vec::new();
        let mut failed_releases = Vec::new();
        for (index, release) in std::iter::once(self.release).chain(self.qualification.iter().map(|(_, _, r)| r)).enumerate() {
            let result = trace_route(scene, self.segment, challenger, release)?;
            let trace = result.trace.as_deref().unwrap_or_default();
            if result.first_off_asphalt.is_some() {
                if let Some(hazard) = exit_hazard(trace, whole, after) {
                    evidence.push(json!({"release":index, "kind":"edge", "onset":hazard.onset,
                        "forecast_station":hazard.station, "inward_m":hazard.correction}));
                    hazards.push(hazard);
                    failed_releases.push(index);
                }
                continue;
            }
            let replay = (index > 0).then(|| trace_route(scene, self.segment, base, release)).transpose()?;
            let control = replay.as_ref().unwrap_or(baseline);
            if clean_time(control).is_none() { continue; }
            let reference = control.trace.as_deref().unwrap_or_default();
            if let Some(brake) = extra_brake(trace, reference, &challenger.actions, whole, after) {
                evidence.push(json!({"release":index, "kind":"unplanned-service", "begin":brake.begin,
                    "peak":brake.peak, "end":brake.end, "strength":brake.strength}));
                braking.push(brake);
            }
        }
        let mut trials = vec![Trial { name: "challenger", window: whole, policy: challenger.clone() }];
        hazards.sort_by(|a, b| b.correction.abs().total_cmp(&a.correction.abs()));
        let mut seen: Vec<(usize, f64)> = Vec::new();
        let mut edge_groups = Vec::new();
        for hazard in hazards {
            let metres = self.problem.metres[hazard.station];
            let reach = f64::from(crate::fleet::steering_preview_distance(hazard.speed));
            if seen.iter().any(|&(side, previous)| side == usize::from(hazard.correction > 0.)
                && (previous - metres).abs() <= reach) { continue; }
            seen.push((usize::from(hazard.correction > 0.), metres));
            let first = trials.len();
            trials.extend(repair_window_trials(self.problem, challenger, base, whole, RepairWindow::Edge(hazard)));
            if trials.len() > first { edge_groups.push(first + 1..trials.len() + 1); }
            if seen.len() == SURVIVORS { break; }
        }
        braking.sort_by(|a, b| b.strength.total_cmp(&a.strength));
        let mut intervals = Vec::<[f32; 2]>::new();
        for brake in braking {
            if intervals.iter().any(|&[start, end]| brake.begin <= end && start <= brake.end) { continue; }
            intervals.push([brake.begin, brake.end]);
            trials.extend(repair_window_trials(self.problem, challenger, base, whole, RepairWindow::Brake(brake)));
            if intervals.len() == SURVIVORS { break; }
        }
        Ok(ContinuationRepairs { trials, evidence: json!(evidence), edge_groups, failed_releases })
    }

    fn combine_exit_repairs(&self, gpu: &mut ColdGpu, trials: &[Trial], groups: &[Range<usize>], failures: &[usize],
                            primary: &[f64]) -> SearchResult<(Vec<Trial>, ScreenTiming)> {
        let mut timing = ScreenTiming::default();
        if groups.len() < 2 { return Ok((Vec::new(), timing)); }
        let control = &trials[0].policy.track;
        let seed = &trials[1].policy;
        let ids: Vec<_> = groups.iter().cloned().flatten().filter(|&id| primary[id].is_finite()).collect();
        if ids.is_empty() { return Ok((Vec::new(), timing)); }
        let neutral = vec![PreviewAction::default(); ids.len()];
        let mut covered = vec![vec![false; failures.len()]; trials.len()];
        for (case, &release) in failures.iter().enumerate() {
            let (packed, driver) = if release == 0 { (self.packed, self.driver) }
                else { let (packed, driver, _) = &self.qualification[release - 1]; (packed, *driver) };
            let profiles = ids.iter().map(|&id| {
                let policy = &trials[id].policy;
                (&policy.track.road[..], &policy.track.edges[..], &policy.actions[..])
            });
            let (scores, _, pass) = gpu.screen_observed_profiles((control.road.as_slice(), control.edges.as_slice()),
                profiles, packed, driver, &neutral, Some(self.range.clone()), self.segment.steering_transition, false, None)?;
            timing.add(&pass);
            for (&id, result) in ids.iter().zip(scores) {
                covered[id][case] = result.outcome.gates as usize == self.range.len() && result.outcome.off_asphalt == 0;
            }
        }
        let mut parents = Vec::new();
        for group in groups {
            let count = |id: usize| covered[id].iter().filter(|&&ok| ok).count();
            let mut viable: Vec<_> = group.clone().filter(|&id| count(id) > 0).collect();
            viable.sort_by(|&a, &b| count(b).cmp(&count(a)).then_with(|| primary[a].total_cmp(&primary[b])));
            let mut selected: Vec<_> = viable.iter().copied().take(SURVIVORS).collect();
            viable.sort_by(|&a, &b| primary[a].total_cmp(&primary[b]));
            for case in 0..failures.len() {
                for id in viable.iter().copied().filter(|&id| covered[id][case]).take(2) {
                    if !selected.contains(&id) { selected.push(id); }
                }
            }
            parents.push(selected);
        }
        let mut combined = Vec::new();
        for (group, earlier) in parents.iter().enumerate() {
            for later in &parents[group + 1..] {
                for (&a, &b) in earlier.iter().flat_map(|a| later.iter().map(move |b| (a, b))) {
                    if covered[a].iter().zip(&covered[b]).any(|(&x, &y)| !x && !y) { continue; }
                    let [first, second] = [&trials[a], &trials[b]];
                    let from = first.window.from.min(second.window.from);
                    let to = first.window.to.max(second.window.to);
                    for (left, right) in [(0.65, 1.), (1., 0.65), (0.85, 0.85), (1., 1.)] {
                        let mut track = seed.track.clone();
                        for i in from + 2..to - 1 {
                            let seed_edge = f64::from(seed.track.edges[i][0]);
                            let first_delta = seed_edge - f64::from(first.policy.track.edges[i][0]);
                            let second_delta = seed_edge - f64::from(second.policy.track.edges[i][0]);
                            let offset = self.problem.ribbon.edges[i][0] - seed_edge;
                            self.problem.set_offset(&mut track, i, offset + left * first_delta + right * second_delta);
                        }
                        for policy in [&first.policy, &second.policy] {
                            combined.push(Trial { name: "combined-exit-repair", window: Window { from, to, ..first.window },
                                policy: Policy { track: track.clone(), actions: policy.actions.clone() } });
                        }
                    }
                }
            }
        }
        Ok((combined, timing))
    }

    fn repair_join_continuations(&self, gpu: &mut ColdGpu, trials: &[Trial], parents: &[usize],
                                whole: Window, station: usize, join: (&Gate, usize), split: usize)
        -> SearchResult<(Vec<Trial>, usize, ScreenTiming)> {
        let mut samples = vec![[None::<(f32, JoinMotion, JoinMotion)>; 2]; parents.len()];
        let mut legal = vec![0; parents.len()];
        let mut timing = ScreenTiming::default();
        let mut work = 0;
        let base = (&trials[0].policy.track.road[..], &trials[0].policy.track.edges[..]);
        let profiles: Vec<_> = std::iter::once(&trials[0]).chain(parents.iter().map(|&id| &trials[id])).map(|trial| {
            (&trial.policy.track.road[..], &trial.policy.track.edges[..], &trial.policy.actions[..])
        }).collect();
        let neutral = vec![PreviewAction::default(); profiles.len()];
        for (packed, driver, _) in self.qualification {
            let (scores, _, motion, pass) = gpu.screen_observed_passages(base, profiles.iter().copied(), packed, *driver, &neutral,
                self.range.clone(), self.segment.steering_transition, split, Some(join))?;
            work += scores.len();
            timing.add(&pass);
            let clean = |i: usize| scores[i].outcome.gates as usize == self.range.len() && scores[i].outcome.off_asphalt == 0;
            if !clean(0) { continue; }
            for i in 0..parents.len() {
                if clean(i + 1) { legal[i] += 1; continue; }
                let Some([drift, _, _, _, _]) = join_difference(motion[0], motion[i + 1]) else { continue; };
                let side = usize::from(drift > 0.);
                let sample = &mut samples[i][side];
                if sample.is_none_or(|(worst, _, _)| drift.abs() > worst) {
                    *sample = Some((drift.abs(), motion[0], motion[i + 1]));
                }
            }
        }
        let mut failed: Vec<_> = (0..parents.len()).filter(|&i| samples[i].iter().any(Option::is_some)).collect();
        failed.sort_by_key(|&i| std::cmp::Reverse(legal[i]));
        let repairs = failed.into_iter().take(SURVIVORS).flat_map(|i| {
            samples[i].into_iter().flatten().flat_map(move |(_, reference, motion)| {
                join_course_trials(self.problem, &trials[parents[i]].policy, whole, station, reference, motion)
            })
        }).collect();
        Ok((repairs, work, timing))
    }

    fn forecast_motion(&self, whole: Window, trace: &[RouteTrace], stations: &[usize]) -> Option<Vec<Option<f64>>> {
        let entry = self.release.state.as_ref()?;
        let positions: Vec<_> = std::iter::once([entry.position[0], entry.position[2]])
            .chain(trace.iter().map(|row| row.position)).collect();
        let ribbon = self.problem.ribbon;
        let start = Gate::sector(ribbon.road[whole.from], ribbon.edges[whole.from]);
        let following = self.segment.gates.iter().zip(stations.iter().copied())
            .filter(|&(_, station)| station > whole.from);
        let (gates, stations): (Vec<_>, Vec<_>) = std::iter::once((start, whole.from))
            .chain(following.map(|(gate, station)| (gate.clone(), station))).unzip();
        motion_offsets(&MotionWitness { start_gate: 0, positions }, ribbon, &gates, &stations).ok()
    }

    fn candidates(&self, stage: Stage, whole: Window, base: &Policy, trace: &[RouteTrace],
                  stations: &[usize], forecast: Option<&[Option<f64>]>) -> (Vec<Trial>, Option<usize>) {
        let p = self.problem;
        let mut trials = Vec::new();
        let mut push = |name, window, policy| trials.push(Trial { name, window, policy });
        let mut extension = None;
        if matches!(stage, Stage::Gear | Stage::Continuity) {
            for (name, policy) in observed_proposals(p, base, trace, whole) {
                if matches!(stage, Stage::Gear) == (name == "keep-gear-through-return") {
                    push(name, whole, policy);
                }
            }
        }
        match stage {
            Stage::Exit => return (exit_trials(p, base, whole, trace), None),
            Stage::EdgeCourse => {
                let link = stations[self.handoff_count.unwrap() - 1];
                return (edge_course_trials(p, base, whole, trace, link), None);
            }
            Stage::LinkedCourse => {
                let link = stations[self.handoff_count.unwrap() - 1];
                return (linked_course_trials(p, base, whole, trace, link, self.motion), None);
            }
            Stage::PoweredLine | Stage::PoweredControls => return (powered_length_trials(p, base, whole, trace,
                matches!(stage, Stage::PoweredControls)), None),
            Stage::Rotation | Stage::RotationRecovery => return (rotation_trials(p, base, whole, trace,
                matches!(stage, Stage::RotationRecovery)), None),
            Stage::MotionBrakeExit => return (forecast.map_or_else(Vec::new,
                |motion| linked_motion_brake_trials(p, base, whole, trace, stations, motion)), None),
            Stage::CornerApproach => return (corner_approach_trials(p, base, whole,
                stations[self.handoff_count.unwrap() - 1], trace), None),
            Stage::CornerApproachRefine => return (refine_corner_approach(p, base, whole,
                stations[self.handoff_count.unwrap() - 1], trace, self.search_start,
                self.search_trials.unwrap_or(690)), None),
            Stage::ContinuationRepair => unreachable!("continuation repair uses matched traces"),
            Stage::BrakePlacement | Stage::GripBrakePlacement | Stage::GripExit | Stage::GripLink | Stage::CoupledBrakeExit => {
                let link = if matches!(stage, Stage::GripLink) {
                    self.handoff_count.and_then(|count| stations.get(count - 1)).copied()
                } else { None };
                let mut trials = brake_placement(p, base, whole, trace, stage, link);
                if let Some(motion) = forecast {
                    trials.extend(linked_motion_brake_trials(p, base, whole, trace, stations, motion));
                }
                return (trials, None);
            }
            Stage::ClutchDownshift => return (clutch_downshift_trials(p, base, whole, trace), None),
            Stage::DirectShiftCold | Stage::DirectShiftGrip | Stage::ControlledDrift =>
                return (direct_shift_cold(p, base, whole, trace, stage), None),
            Stage::Gear => {
                for edit in staged_downshifts(trace, whole) {
                    let window = self.windows.iter().copied().filter(|w| w.from as f32 <= edit.0 && edit.1 <= w.to as f32)
                        .min_by_key(|w| w.to - w.from).unwrap_or(whole);
                    let mut unchanged_guide = base.clone();
                    unchanged_guide.actions = overlay_route(&base.actions, &[edit]);
                    push("direct-downshift", window, unchanged_guide);
                    let mut linked = rebuild_linked_guide(p, base, window, None);
                    linked.actions = overlay_route(&linked.actions, &[edit]);
                    push("direct-downshift-linked", window, linked.clone());
                    if let Some([_, brake_release, next]) = interrupted_power(trace, window).into_iter()
                        .find(|&[start, end, _]| start <= edit.0 && edit.0 <= end) && brake_release < next {
                        linked.actions = overlay_route(&linked.actions, &[RouteEdit(brake_release, next, 1., 0., false,
                            0., 0., 0., None, None)]);
                        push("direct-downshift-linked-full-power", window, linked);
                    }
                }
            }
            Stage::Apex => {
                let [min, max] = p.ribbon.wheels.iter().map(|wheel| wheel[0]).fold([0.0_f64; 2],
                    |[lo, hi], x| [lo.min(x), hi.max(x)]);
                let turns: Vec<_> = (0..=whole.to).map(|i| if i > whole.from && i < whole.to {
                    survey_turn(p, i, max - min)
                } else { 0. }).collect();
                let mut bands = vec![whole.from];
                bands.extend(stations.iter().copied().filter(|&i| whole.from < i && i < whole.to));
                bands.dedup();
                bands.push(whole.to);
                for (band, pair) in bands.windows(2).enumerate() {
                    let [start, end] = [pair[0], pair[1]];
                    for direction in [-1., 1.] {
                        let Some(peak) = (start..end).filter(|&i| turns[i] * direction > f64::EPSILON)
                            .max_by(|&a, &b| (turns[a] * direction).total_cmp(&(turns[b] * direction))) else { continue; };
                        let from = bands[band.saturating_sub(1)];
                        let to = bands[(band + 2).min(bands.len() - 1)];
                        if from >= peak || peak >= to || from + KNOTS >= to { continue; }
                        let window = Window { from, to, ..whole };
                        let inside = p.bounds[peak][usize::from(direction > 0.)];
                        for fraction in [0.35, 0.65, 1.] {
                            let trial = guide_trial(p, base, window, peak, inside, fraction);
                            if trial.track.road[peak][..2] != base.track.road[peak][..2] {
                                push("inside-with-recorded-actions", window, preserve_pedals(base, &trial));
                                push("inside-with-replanned-actions", window, trial);
                            }
                            // A restriction elsewhere on the link can pin a broad
                            // pulse. Fit the apex independently within the same bounds.
                            if let Some(trial) = fit_apex(p, base, window, peak, inside, fraction) {
                                push("fitted-apex-with-recorded-actions", window, preserve_pedals(base, &trial));
                                push("fitted-apex-with-replanned-actions", window, trial);
                            }
                        }
                    }
                }
            }
            Stage::Continuity => {
                for [begin, end, _] in interrupted_power(trace, whole) {
                    // Power must be tested with geometry that can change on
                    // both sides of the measured interruption.
                    let window = self.windows.iter().copied()
                        .filter(|window| (window.from as f32) < begin && end < window.to as f32)
                        .min_by_key(|window| window.to - window.from);
                    if let Some(window) = window {
                        for trial in full_throttle_candidates(p, base, window, [begin, end], whole.to) {
                            push("full-power-with-replanned-exit", window, trial.policy);
                        }
                    }
                }
                for &window in self.windows {
                    if let Some(policy) = fit_linked_guide(p, base, window, None) {
                        push("linked-fit-with-recorded-actions", window, preserve_pedals(base, &policy));
                        push("linked-fit", window, policy);
                    }
                    let road = &p.ribbon.road[window.from..=window.to];
                    let bounds = &p.bounds[window.from..=window.to];
                    let point = |i: usize| [f64::from(base.track.road[i][0]), f64::from(base.track.road[i][1])];
                    if let Some(offsets) = chord_offsets(road, bounds, point(window.from), point(window.to)) {
                        let mut witness = vec![None; p.metres.len()];
                        for (row, offset) in witness[window.from..=window.to].iter_mut().zip(offsets) { *row = Some(offset); }
                        if let Some(policy) = fit_linked_guide(p, base, window, Some(&witness)) {
                            push("straight-chord-with-recorded-actions", window, preserve_pedals(base, &policy));
                            push("straight-chord-join", window, policy);
                        }
                    }
                }
            }
            Stage::Finish => {
                if let Some(last) = trace.last() {
                    let finish_m = p.metres[whole.to];
                    let reach = f64::from(crate::fleet::steering_preview_distance(last.speed));
                    let by_metres = |m| p.metres.partition_point(|&s| s < m).min(p.metres.len() - 1);
                    let next = by_metres(finish_m + reach);
                    if next > whole.to {
                        extension = Some(next);
                        for scale in [1., 2., 4.] {
                            let from = by_metres(finish_m - scale * reach).max(whole.from);
                            let to = by_metres(finish_m + scale * reach);
                            if from + KNOTS >= to || from >= whole.to { continue; }
                            let window = Window { from, to, ..whole };
                            let fitted = rebuild_linked_guide(p, base, window, None);
                            push("through-finish-fit", window, fitted.clone());
                            for side in p.bounds[whole.to] {
                                for fraction in [0.2, 0.45, 0.65] {
                                    push("through-finish-offset", window, guide_trial(p, base, window, whole.to, side, fraction));
                                    push("through-finish-fit-offset", window, guide_trial(p, &fitted, window, whole.to, side, fraction));
                                }
                            }
                        }
                    }
                }
            }
        }
        (trials, extension)
    }

    pub fn run(&self, scene: &Scene, gpu: &mut ColdGpu, stage: Stage, whole: Window,
               base: Policy, baseline: RouteEvaluation) -> SearchResult<Value> {
        if stage.scores_handoff() && (self.handoff_count.is_none() || !gpu.captures_observed_split()) {
            return Err("grip exit review needs a handoff gate and CUDA split capture".into());
        }
        let motion_only = matches!(stage, Stage::MotionBrakeExit);
        let approach = matches!(stage, Stage::CornerApproach | Stage::CornerApproachRefine);
        let continuation_repair = matches!(stage, Stage::ContinuationRepair);
        let coupled = motion_only || approach || continuation_repair || matches!(stage, Stage::CoupledBrakeExit);
        let score_link = coupled || matches!(stage, Stage::GripLink | Stage::EdgeCourse | Stage::LinkedCourse);
        let speed_split = self.handoff_count.filter(|_| coupled || matches!(stage, Stage::LinkedCourse));
        let trace = baseline.trace.as_deref().unwrap_or_default();
        let stations = gate_stations(&self.problem.ribbon.road, &self.segment.gates)?;
        let join_station = if coupled && !continuation_repair && !approach { motion_join_station(self.problem, whole, trace, &stations) } else { None };
        let join_plane = join_station.map(|i| Gate::sector(self.problem.ribbon.road[i], self.problem.ribbon.edges[i]));
        let join = join_station.zip(join_plane.as_ref()).map(|(i, plane)| (plane, stations.partition_point(|&s| s < i)));
        let forecast = if coupled && !continuation_repair && !approach && clean_time(&baseline).is_some() {
            self.forecast_motion(whole, trace, &stations)
        } else { None };
        let motion = if coupled { self.motion.or(forecast.as_deref()) } else { None };
        let (mut trials, extension, demands, groups, failures) = if continuation_repair {
            let handoff = stations[self.handoff_count.unwrap() - 1];
            let after = if handoff > whole.from {
                motion_join_station(self.problem, whole, trace, &stations).unwrap_or(whole.from)
            } else { whole.from };
            let repair = self.continuation_repairs(scene, &base, &baseline, whole, after as f32)?;
            (repair.trials, None, repair.evidence, repair.edge_groups, repair.failed_releases)
        } else {
            let (trials, extension) = self.candidates(stage, whole, &base, trace, &stations, motion);
            (trials, extension, Value::Null, Vec::new(), Vec::new())
        };
        let surface = (&base.track.road[..], &base.track.edges[..]);
        let transition = self.segment.steering_transition;
        let screen = |gpu: &mut ColdGpu, trials: &[Trial]| {
            let profiles = trials.iter().map(|trial| (&trial.policy.track.road[..], &trial.policy.track.edges[..],
                &trial.policy.actions[..]));
            let actions = vec![PreviewAction::default(); trials.len()];
            gpu.screen_observed_profiles_at_split(surface, profiles, self.packed, self.driver, &actions,
                Some(self.range.clone()), transition, false, None, self.handoff_count)
        };
        let incumbent = Trial { name: "incumbent", window: whole, policy: base.clone() };
        let mut sample_report = None;
        let (regular, regular_timing) = if let Some(sampling) = self.sampling {
            let features: Vec<_> = trials.iter().map(|trial| residual::features(&base, &trial.policy, whole,
                trial.window, &self.problem.metres)).collect();
            let (first, rest) = sampling.explore(trials.len());
            let mut candidates: Vec<_> = std::mem::take(&mut trials).into_iter().map(Some).collect();
            let mut selected = |indices: &[usize]| indices.iter().map(|&i| candidates[i].take().unwrap()).collect::<Vec<_>>();
            trials.push(incumbent);
            trials.extend(selected(&first));
            let (mut scores, _, mut timing) = screen(gpu, &trials)?;
            let labels: Vec<_> = scores[1..].iter().map(|row| {
                (row.outcome.gates as usize == self.range.len() && row.outcome.off_asphalt == 0
                    && row.split_s.is_finite() && row.split_s > 0. && row.outcome.time_s.is_finite())
                    .then_some(row.split_s + 0.15 * (row.outcome.time_s - row.split_s))
            }).collect();
            let further = sampling.follow_up(&first, rest, &features, &labels);
            if !further.is_empty() {
                let new_trials = selected(&further);
                let (new_scores, _, new_timing) = screen(gpu, &new_trials)?;
                scores.extend(new_scores);
                trials.extend(new_trials);
                timing.add(&new_timing);
            }
            sample_report = Some(json!({"sampling": sampling, "pool": features.len(), "first": first,
                "follow_up": further, "first_clean": labels.iter().flatten().count(), "cuda_rollouts": scores.len()}));
            (scores, timing)
        } else {
            trials.insert(0, incumbent);
            let (scores, _, timing) = screen(gpu, &trials)?;
            (scores, timing)
        };
        let mut speed_audit = None;
        let (mut scores, mut captured, mut join_captured, mut timing) = if let Some(split) = speed_split {
            let profiles = trials.iter().map(|trial| (&trial.policy.track.road[..], &trial.policy.track.edges[..],
                &trial.policy.actions[..]));
            let actions = vec![PreviewAction::default(); trials.len()];
            let (scores, speeds, motion, timing) = gpu.screen_observed_passages(surface, profiles, self.packed,
                self.driver, &actions, self.range.clone(), transition, split, join)?;
            let pairs = scores.iter().zip(&regular);
            let legality = pairs.clone().all(|(a, b)| a.outcome.gates == b.outcome.gates && a.outcome.off_asphalt == b.outcome.off_asphalt);
            let max_time_error = pairs.map(|(a, b)| (a.outcome.time_s - b.outcome.time_s).abs())
                .fold(0., f64::max);
            speed_audit = Some(json!({"gate_and_surface_match":legality, "max_time_delta_s":max_time_error,
                "regular_kernel_s":regular_timing.kernel_sync_s, "passages_kernel_s":timing.kernel_sync_s}));
            if !legality { return Err("CUDA crossing capture changed gate or surface outcomes".into()); }
            (scores, speeds, motion, timing)
        } else { (regular, Vec::new(), Vec::new(), regular_timing) };
        let mut course_refinement = 0;
        let mut repair_trials = 0;
        let mut repair_rollouts = 0;
        let mut combined_exit_trials = 0;
        if continuation_repair && let Some(split) = speed_split {
            let primary = scores.iter().map(|row| if row.outcome.gates as usize == self.range.len()
                && row.outcome.off_asphalt == 0 { row.outcome.time_s } else { f64::INFINITY }).collect::<Vec<_>>();
            let (combined, screening) = self.combine_exit_repairs(gpu, &trials, &groups, &failures, &primary)?;
            timing.add(&screening);
            if !combined.is_empty() {
                combined_exit_trials = combined.len();
                let profiles = combined.iter().map(|trial| (&trial.policy.track.road[..], &trial.policy.track.edges[..],
                    &trial.policy.actions[..]));
                let neutral = vec![PreviewAction::default(); combined.len()];
                let (outcomes, speeds, _, combined_timing) = gpu.screen_observed_passages(surface, profiles, self.packed,
                    self.driver, &neutral, self.range.clone(), transition, split, None)?;
                timing.add(&combined_timing);
                trials.extend(combined);
                scores.extend(outcomes);
                captured.extend(speeds);
            }
        }
        if let (Some(station), Some(split), Some(&reference)) = (join_station, speed_split, join_captured.first()) {
            let mut parents: Vec<_> = (1..trials.len()).filter(|&id| {
                let result = &scores[id].outcome;
                result.gates as usize == self.range.len() && result.off_asphalt == 0
                    && join_difference(reference, join_captured[id]).is_some()
            }).collect();
            parents.sort_by(|&a, &b| scores[a].outcome.time_s.total_cmp(&scores[b].outcome.time_s));
            let mut selected: Vec<_> = parents.iter().copied().take(SURVIVORS).collect();
            // Among the quickest continuations, also refine the strong forward-motion and low-drift parents.
            parents.truncate(FINISH_PORTFOLIO);
            for by_forward in [false, true] {
                let rank = |id| {
                    let [drift, _, forward, _, _] = join_difference(reference, join_captured[id]).unwrap();
                    if by_forward { -forward } else { drift.abs() }
                };
                parents.sort_by(|&a, &b| rank(a).total_cmp(&rank(b)));
                for &id in parents.iter().take(2) {
                    if !selected.contains(&id) { selected.push(id); }
                }
            }
            let adjustments: Vec<_> = selected.into_iter().flat_map(|id| {
                join_course_trials(self.problem, &trials[id].policy, whole, station, reference, join_captured[id])
            }).collect();
            if !adjustments.is_empty() {
                course_refinement = adjustments.len();
                let profiles = adjustments.iter().map(|trial| (&trial.policy.track.road[..], &trial.policy.track.edges[..],
                    &trial.policy.actions[..]));
                let neutral = vec![PreviewAction::default(); adjustments.len()];
                let (outcomes, speeds, motion, correction_timing) = gpu.screen_observed_passages(surface, profiles, self.packed,
                    self.driver, &neutral, self.range.clone(), transition, split, join)?;
                timing.add(&correction_timing);
                trials.extend(adjustments);
                scores.extend(outcomes);
                captured.extend(speeds);
                join_captured.extend(motion);
            }
        }
        if let (Some(station), Some(split), Some(join)) = (join_station, speed_split, join)
            && !self.qualification.is_empty() {
            let mut parents: Vec<_> = (1..trials.len()).filter(|&id| {
                let result = &scores[id].outcome;
                result.gates as usize == self.range.len() && result.off_asphalt == 0
            }).collect();
            parents.sort_by(|&a, &b| scores[a].outcome.time_s.total_cmp(&scores[b].outcome.time_s));
            parents.truncate(FINISH_PORTFOLIO);
            if !parents.is_empty() {
                let (repairs, work, screening) = self.repair_join_continuations(gpu, &trials, &parents, whole, station, join, split)?;
                repair_rollouts = work;
                timing.add(&screening);
                if !repairs.is_empty() {
                    repair_trials = repairs.len();
                    let profiles = repairs.iter().map(|trial| (&trial.policy.track.road[..], &trial.policy.track.edges[..],
                        &trial.policy.actions[..]));
                    let neutral = vec![PreviewAction::default(); repairs.len()];
                    let (outcomes, speeds, motion, correction_timing) = gpu.screen_observed_passages(surface, profiles, self.packed,
                        self.driver, &neutral, self.range.clone(), transition, split, Some(join))?;
                    timing.add(&correction_timing);
                    trials.extend(repairs);
                    scores.extend(outcomes);
                    captured.extend(speeds);
                    join_captured.extend(motion);
                }
            }
        }
        let extended = extension.map(|end| {
            let mut segment = self.segment.clone();
            segment.gates.push(Gate::sector(self.problem.ribbon.road[end], self.problem.ribbon.edges[end]));
            segment
        });
        let mut order: Vec<_> = (1..trials.len()).collect();
        let complete = |i: usize| scores[i].outcome.gates as usize == self.range.len() && scores[i].outcome.off_asphalt == 0;
        order.sort_by(|&a, &b| complete(b).cmp(&complete(a))
            .then_with(|| if (matches!(stage, Stage::DirectShiftCold) || stage.matched_review()) && !complete(a) && !complete(b) {
                scores[b].outcome.gates.cmp(&scores[a].outcome.gates)
                    .then_with(|| scores[b].outcome.progress.total_cmp(&scores[a].outcome.progress))
            } else { scores[a].outcome.time_s.total_cmp(&scores[b].outcome.time_s) }));
        let mut earliest = Vec::new();
        let mut continuation = Vec::new();
        if self.handoff_count.is_some() {
            earliest.extend(order.iter().copied().filter(|&id| {
                let score = &scores[id];
                complete(id) && score.split_s.is_finite() && (0. ..=score.outcome.time_s).contains(&score.split_s)
            }));
            continuation.clone_from(&earliest);
            earliest.sort_by(|&a, &b| scores[a].split_s.total_cmp(&scores[b].split_s));
            let linked = |id: usize| scores[id].outcome.time_s - scores[id].split_s;
            continuation.sort_by(|&a, &b| linked(a).total_cmp(&linked(b)));
        }
        let mut matched = vec![(0, 0_f64, 0_f32); trials.len()];
        let mut matched_split = vec![f64::INFINITY; trials.len()];
        let mut matched_guard_speed = vec![f32::NEG_INFINITY; trials.len()];
        let mut matched_split_speed = vec![f32::NEG_INFINITY; trials.len()];
        let mut paired = vec![PairedPassages::default(); if coupled { trials.len() } else { 0 }];
        let mut paired_join = vec![PairedJoin::default(); join_captured.len()];
        if let Some(&reference) = join_captured.first().filter(|_| complete(0)) {
            for (id, &state) in join_captured.iter().enumerate().filter(|&(id, _)| complete(id)) {
                paired_join[id].record(reference, state);
            }
        }
        let mut qualified_trials = 0;
        if stage.matched_review() && !self.qualification.is_empty() {
            let mut shortlist = vec![0];
            let complete_order = order.iter().copied().filter(|&i| complete(i));
            if coupled || matches!(stage, Stage::EdgeCourse | Stage::LinkedCourse) {
                // Neighboring control samples can have the same motion on the
                // first release and diverge once a different wheel nears an edge.
                shortlist.extend(complete_order);
            } else {
                let mut tracking: Vec<_> = complete_order.clone().collect();
                tracking.sort_by(|&a, &b| scores[a].outcome.tracking.score().rms_m
                    .total_cmp(&scores[b].outcome.tracking.score().rms_m));
                for id in complete_order.take(32).chain(tracking.into_iter().take(32))
                    .chain(earliest.iter().take(12).copied()).chain(continuation.iter().take(12).copied()) {
                    if !shortlist.contains(&id) { shortlist.push(id); }
                }
            }
            for &id in &shortlist {
                if coupled && !complete(id) { continue; }
                let reference = if coupled { 0. } else { scores[0].outcome.time_s };
                matched[id] = (1, scores[id].outcome.time_s - reference,
                    scores[id].outcome.tracking.score().rms_m);
                if score_link { matched_split[id] = scores[id].split_s - if coupled { 0. } else { scores[0].split_s }; }
                if let Some(speed) = captured.get(id) {
                    matched_guard_speed[id] = speed.guard_m_s - if coupled { 0. } else { captured[0].guard_m_s };
                    matched_split_speed[id] = speed.split_m_s;
                    if coupled && complete(0) {
                        paired[id].record(scores[id].split_s - scores[0].split_s,
                            scores[id].outcome.time_s - scores[0].outcome.time_s,
                            speed.guard_m_s - captured[0].guard_m_s);
                    }
                }
            }
            let neutral = vec![PreviewAction::default(); shortlist.len()];
            for (packed, driver, _) in self.qualification {
                let profiles = shortlist.iter().map(|&id| {
                    let policy = &trials[id].policy;
                    (&policy.track.road[..], &policy.track.edges[..], &policy.actions[..])
                });
                let (replays, speeds, motion) = if let Some(split) = speed_split {
                    let (runs, speeds, motion, _) = gpu.screen_observed_passages(surface, profiles, packed, *driver,
                        &neutral, self.range.clone(), transition, split, join)?;
                    (runs, speeds, motion)
                } else {
                    let (runs, _, _) = gpu.screen_observed_profiles_at_split(surface, profiles, packed, *driver,
                        &neutral, Some(self.range.clone()), transition, false, None, self.handoff_count.filter(|_| score_link))?;
                    (runs, Vec::new(), Vec::new())
                };
                qualified_trials += replays.len();
                let control = &replays[0];
                let pair = coupled && control.outcome.gates as usize == self.range.len() && control.outcome.off_asphalt == 0;
                for (i, (&id, result)) in shortlist.iter().zip(&replays).enumerate() {
                    if result.outcome.gates as usize == self.range.len() && result.outcome.off_asphalt == 0 {
                        if coupled && matched[id].0 == 0 {
                            matched_split[id] = 0.;
                            matched_guard_speed[id] = f32::INFINITY;
                            matched_split_speed[id] = f32::INFINITY;
                        }
                        matched[id].0 += 1;
                        let reference = if coupled { 0. } else { replays[0].outcome.time_s };
                        matched[id].1 = matched[id].1.max(result.outcome.time_s - reference);
                        matched[id].2 = matched[id].2.max(result.outcome.tracking.score().rms_m);
                        if score_link {
                            let reference = if coupled { 0. } else { replays[0].split_s };
                            matched_split[id] = matched_split[id].max(result.split_s - reference);
                        }
                        if let Some(speed) = speeds.get(i) {
                            let reference = if coupled { 0. } else { speeds[0].guard_m_s };
                            matched_guard_speed[id] = matched_guard_speed[id].min(speed.guard_m_s - reference);
                            matched_split_speed[id] = matched_split_speed[id].min(speed.split_m_s);
                            if pair {
                                paired[id].record(result.split_s - control.split_s,
                                    result.outcome.time_s - control.outcome.time_s, speed.guard_m_s - speeds[0].guard_m_s);
                            }
                        }
                        if pair && let Some(&state) = motion.get(i) {
                            paired_join[id].record(motion[0], state);
                        }
                    }
                }
            }
            order.sort_by(|&a, &b| matched[b].0.cmp(&matched[a].0)
                .then_with(|| if coupled {
                    paired[a].compare(paired[b])
                } else if score_link {
                    matched[a].1.max(matched_split[a]).total_cmp(&matched[b].1.max(matched_split[b]))
                } else { Ordering::Equal })
                .then_with(|| matched[a].1.total_cmp(&matched[b].1))
                .then_with(|| matched[a].2.total_cmp(&matched[b].2)));
            if score_link {
                earliest.retain(|&id| matched_split[id].is_finite());
                earliest.sort_by(|&a, &b| matched[b].0.cmp(&matched[a].0)
                    .then_with(|| {
                        if coupled {
                            paired[b].releases.cmp(&paired[a].releases)
                                .then_with(|| paired[a].worst_split.total_cmp(&paired[b].worst_split))
                        } else { Ordering::Equal }
                    }).then_with(|| matched_split[a].total_cmp(&matched_split[b])));
            }
        }
        let mut finalists = vec![0];
        finalists.extend(order.iter().copied().take(6));
        if !paired_join.is_empty() {
            let mut feasible: Vec<_> = order.iter().copied().filter(|&id| complete(id)
                && paired_join[id].releases == self.qualification.len() + 1).take(FINISH_PORTFOLIO).collect();
            for by_forward in [false, true] {
                let rank = |id: usize| if by_forward { -paired_join[id].min_forward_gain_m_s }
                    else { paired_join[id].worst_drift_m };
                feasible.sort_by(|&a, &b| rank(a).total_cmp(&rank(b)));
                for &id in feasible.iter().take(2) {
                    if !finalists.contains(&id) { finalists.push(id); }
                }
            }
        }
        let mut primary_gains = Vec::new();
        if (motion_only || approach || continuation_repair) && complete(0) {
            primary_gains.extend(order.iter().copied().filter(|&id| complete(id)
                && scores[id].outcome.time_s < scores[0].outcome.time_s));
            primary_gains.sort_by(|&a, &b| scores[a].outcome.time_s.total_cmp(&scores[b].outcome.time_s));
            for &id in primary_gains.iter().take(6) {
                if !finalists.contains(&id) { finalists.push(id); }
            }
        }
        if approach {
            let mut first_sector: Vec<_> = order.iter().copied().filter(|&id| complete(id)).collect();
            first_sector.sort_by(|&a, &b| scores[a].split_s.total_cmp(&scores[b].split_s));
            for id in first_sector.into_iter().take(6) {
                if !finalists.contains(&id) { finalists.push(id); }
            }
        }
        if speed_split.is_some() {
            let admitted = |id: usize| complete(id) && (self.qualification.is_empty() || matched[id].0 == self.qualification.len() + 1);
            let speed = |id: usize| match (coupled, self.qualification.is_empty()) {
                (true, true) => captured[id].split_m_s,
                (true, false) => matched_split_speed[id],
                (false, true) => captured[id].guard_m_s,
                (false, false) => matched_guard_speed[id],
            };
            let time = |id: usize| match (coupled, self.qualification.is_empty()) {
                (true, true) => scores[id].split_s,
                (true, false) => matched_split[id],
                (false, true) => scores[id].outcome.time_s,
                (false, false) => matched[id].1,
            };
            for through_guard in [false, true].into_iter().take(if coupled { 2 } else { 1 }) {
                let speed = |id: usize| if through_guard { paired[id].min_guard_speed } else { speed(id) };
                let time = |id: usize| if through_guard { paired[id].worst_guard } else { time(id) };
                let mut candidates: Vec<_> = order.iter().copied().filter(|&id| admitted(id)
                    && (!through_guard || paired[id].releases == self.qualification.len() + 1)).collect();
                candidates.sort_by(|&a, &b| time(a).total_cmp(&time(b)).then_with(|| speed(b).total_cmp(&speed(a))));
                let mut peak = f32::NEG_INFINITY;
                let mut frontier = Vec::new();
                for id in candidates {
                    if speed(id) > peak {
                        peak = speed(id);
                        frontier.push(id);
                    }
                }
                for &id in frontier.first().into_iter().chain(frontier.get(frontier.len() / 2)).chain(frontier.last()) {
                    if !finalists.contains(&id) { finalists.push(id); }
                }
            }
        }
        for pool in [&earliest, &continuation] {
            let target = finalists.len() + 2;
            for id in pool.iter().take(12).copied().filter(|&id| matched[id].0 == self.qualification.len() + 1
                || self.qualification.is_empty()) {
                if !finalists.contains(&id) { finalists.push(id); }
                if finalists.len() >= target { break; }
            }
        }
        for name in ["keep-gear-through-return", "straight-at-speed", "straight-and-keep-gear",
                     "late-apex-feedback", "late-apex-brake-and-power", "late-apex-parking-brake",
                     "rotation-pedals", "rotation-steer", "rotation-unwind", "rotation-progressive", "rotation-recovery",
                     "rotation-entry-gear", "full-power-with-replanned-exit", "brake-placement", "contact-brake-placement",
                     "open-clutch-service", "coupled-engine-brake", "open-clutch-no-service", "engine-brake-only",
                     "direct-shift-open-line", "direct-shift-right-exit", "direct-shift-right-line",
                     "direct-shift-countersteer", "direct-shift-progressive-recovery",
                     "grip-only", "yaw-recovery", "controlled-drift", "grip-exit-automatic", "grip-exit-torque", "grip-exit-alternate",
                     "open-apex-automatic", "open-apex-torque", "open-apex-alternate", "grip-exit-close-coast",
                     "grip-exit-balanced-power",
                     "motion-rebased-line", "motion-rebased-brake-power",
                     "powered-edge-course", "powered-edge-margin",
                     "powered-energy-line", "powered-linked-line", "powered-linked-shift", "powered-linked-full-throttle",
                     "linked-powered", "linked-witness-powered", "linked-physical-feedback", "linked-kept-gear", "linked-same-pedals"] {
            if let Some(&id) = order.iter().find(|&&id| trials[id].name == name)
                && !finalists.contains(&id) {
                finalists.push(id);
            }
        }
        if matches!(stage, Stage::Apex | Stage::Continuity) {
            // A fast proposal for one bend should not hide the strongest
            // trial in every other linked window from the inspection trace.
            let mut covered = std::collections::BTreeSet::new();
            for id in order {
                let window = trials[id].window;
                if complete(id) && covered.insert((window.from, window.to)) && !finalists.contains(&id) {
                    finalists.push(id);
                }
            }
        }
        let mut reports = Vec::new();
        for id in finalists {
            let Trial { name, window, policy } = &trials[id];
            let run = trace_route(scene, self.segment, policy, self.release)?;
            let extended_run = extended.as_ref().map(|route| trace_route(scene, route, policy, self.release)).transpose()?;
            let measured = MeasuredPolicy { policy: policy.clone(), run: Arc::new(run), counterturn: 0., body_contacts: 0 };
            let mut report = json!({"index":id, "name": name, "window":[window.from,window.to], "rust": measured.run.as_ref(),
                "continuation": extended_run, "counterturn_deg": linked_turns(&policy.track, &stations),
                "matched_cuda_releases": matched[id].0,
                "policy": measured.report_policy(name)});
            if let Some(count) = self.handoff_count {
                let start = self.release.state.as_ref().ok_or("grip exit review needs a measured entry")?;
                let state_at = |count| passage_with_state(&measured.run, &self.segment.gates[..count], start)
                    .map(|(passage, row)| json!({"passage":passage, "position":row.position, "velocity":row.velocity,
                        "heading":row.forward, "yaw_rate":row.yaw_rate, "gear":row.gear,
                        "selected_gear":row.selected_gear, "rpm":row.rpm, "clutch":row.clutch}));
                report["exit"] = json!(state_at(count));
                report["guard"] = json!(state_at(self.range.len()));
                if coupled && matched[id].0 > 0 {
                    report["matched_worst_sector_s"] = json!(matched_split[id]);
                    report["matched_worst_guard_s"] = json!(matched[id].1);
                    report["matched_min_sector_speed_m_s"] = json!(matched_split_speed[id]);
                    report["matched_min_guard_speed_m_s"] = json!(matched_guard_speed[id]);
                    if paired[id].releases > 0 {
                        report["paired_releases"] = json!(paired[id].releases);
                        report["paired_worst_split_delta_s"] = json!(paired[id].worst_split);
                        report["paired_worst_guard_delta_s"] = json!(paired[id].worst_guard);
                        report["paired_min_guard_speed_delta_m_s"] = json!(paired[id].min_guard_speed);
                    }
                } else if score_link && matched_split[id].is_finite() {
                    report["matched_worst_split_delta_s"] = json!(matched_split[id]);
                }
                if let Some(speed) = captured.get(id) {
                    let mut passage = json!({"split_speed_m_s":speed.split_m_s, "guard_speed_m_s":speed.guard_m_s});
                    if !coupled { passage["matched_min_guard_speed_delta_m_s"] = json!(matched_guard_speed[id]); }
                    report["cuda_passage"] = passage;
                }
            }
            if let Some(motion) = join_captured.get(id).filter(|row| row.speed_m_s > 0.) {
                let pair = paired_join[id];
                report["join_motion"] = json!({"position":motion.position, "velocity":motion.velocity, "speed_m_s":motion.speed_m_s,
                    "matched_releases":pair.releases, "worst_projected_drift_m":pair.worst_drift_m,
                    "worst_course_delta_deg":pair.worst_course_rad.to_degrees(),
                    "min_forward_delta_m_s":pair.min_forward_gain_m_s, "min_speed_delta_m_s":pair.min_speed_gain_m_s});
            }
            reports.push(report);
        }
        let field: Vec<_> = scores.iter().zip(&trials).map(|(score, trial)| json!({"name": trial.name,
            "window": [trial.window.from,trial.window.to], "gates": score.outcome.gates, "off_asphalt":score.outcome.off_asphalt,
            "time_s":score.outcome.time_s, "split_s":self.handoff_count.and_then(|_| (score.split_s >= 0.).then_some(score.split_s)),
            "wheel_minimum_m":score.wheel_minimum_m})).collect();
        let mut report = json!({"review": stage, "scored_gates": self.range.len(), "extension": extension, "timing":timing,
            "continuation_demands": demands,
            "combined_exit_trials": combined_exit_trials,
            "speed_capture_audit": speed_audit,
            "join_station": join_station, "course_refinement_trials": course_refinement,
            "course_repair_trials": repair_trials, "course_repair_rollouts": repair_rollouts,
            "motion_fit_stations": motion.map(|rows| rows[whole.from..=whole.to].iter().flatten().count()),
            "primary_gains": primary_gains,
            "qualified_cuda_trials": qualified_trials, "field": field, "finalists": reports});
        if let Some(sampling) = sample_report { report["review_sampling"] = sampling; }
        Ok(report)
    }
}

#[test]
fn powered_shift_trials_bracket_the_request_before_engagement() {
    let row = |command_phase, gear, selected_gear| RouteTrace { command_phase, gear, selected_gear, ..Default::default() };
    let trace = [row(3., 1, 1), row(5., 1, 1), row(6., 1, 2), row(9., 2, 2)];
    let window = Window { from: 2, to: 12, gates: 1 };
    let shifts = powered_shift_requests(&trace, window);
    assert_eq!(shifts, [2]);
    let early = retime_shift(&trace, window, &shifts, 0, |row| row.selected_gear).unwrap();
    let late = retime_shift(&trace, window, &shifts, 1, |row| row.selected_gear).unwrap();
    assert!(matches!(early.8, Some(GearRequest::Spatial(2))) && early.0 < 6.);
    assert!(matches!(late.8, Some(GearRequest::Spatial(1))) && late.0 < 6. && late.1 >= 6.);
}

#[test]
fn staged_downshifts_propose_the_final_gear_after_clutch_recovery() {
    let row = |phase, selected_gear, clutch| RouteTrace { command_phase: phase, selected_gear, clutch, ..Default::default() };
    let window = Window { from: 0, to: 8, gates: 1 };
    let mut trace = [row(1., 3, 1.), row(2., 2, 1.), row(3., 2, 0.2), row(4., 1, 0.2), row(5., 1, 0.8), row(6., 2, 1.)];
    let edits = staged_downshifts(&trace, window);
    assert_eq!(edits.len(), 1);
    assert!(matches!(edits[0], RouteEdit(1., 6., -1., _, _, _, _, _, Some(GearRequest::Spatial(1)), _)));
    trace[2].clutch = 1.;
    assert_eq!(staged_downshifts(&trace, window).len(), 1);
    trace[3].selected_gear = 3;
    assert!(staged_downshifts(&trace, window).is_empty());
}
