use super::*;
use line_recovery::{LineWindow, clearance_windows, shape};

#[derive(Clone, Copy, Serialize)]
struct GearHold {
    from: f32,
    to: f32,
    gear: u8,
    #[serde(skip_serializing_if = "Option::is_none")]
    tick: Option<u32>,
}

#[derive(Clone, Copy, Serialize)]
struct Forecast {
    time_s: Option<f64>,
    progress: f32,
    missed_split: bool,
    wheel_minimum_m: [f32; WHEELS],
}

impl Forecast {
    fn cpu(result: &RouteEvaluation) -> Self {
        Self { time_s: result.time_s, progress: result.progress_index, missed_split: result.missed_split_s.is_some(),
            wheel_minimum_m: result.wheel_minimum_m.unwrap_or([f32::NEG_INFINITY; WHEELS]) }
    }

    fn clearance(&self) -> f32 {
        self.wheel_minimum_m.into_iter().fold(f32::INFINITY, f32::min)
    }
}

struct Grade {
    late: usize,
    unfinished: usize,
    progress: f32,
    deficit: f32,
    spread_excess: f32,
    worst_time: f64,
    total_time: f64,
}

impl Grade {
    fn of(rows: &[Forecast], target: f32) -> Self {
        let worst_margin = rows.iter().map(Forecast::clearance).fold(f32::INFINITY, f32::min);
        Self {
            late: rows.iter().filter(|row| row.missed_split).count(),
            unfinished: rows.iter().filter(|row| row.time_s.is_none()).count(),
            progress: rows.iter().filter(|row| row.time_s.is_none()).map(|row| row.progress).fold(f32::INFINITY, f32::min),
            deficit: (target - worst_margin).max(0.),
            spread_excess: 0.,
            worst_time: rows.iter().filter_map(|row| row.time_s).fold(0., f64::max),
            total_time: rows.iter().filter_map(|row| row.time_s).sum(),
        }
    }

    fn qualified(&self) -> bool {
        self.late == 0 && self.unfinished == 0 && self.deficit == 0. && self.spread_excess == 0.
    }

    fn compare(&self, other: &Self) -> std::cmp::Ordering {
        self.late.cmp(&other.late).then(self.unfinished.cmp(&other.unfinished))
            .then_with(|| other.progress.total_cmp(&self.progress))
            .then_with(|| self.deficit.total_cmp(&other.deficit))
            .then_with(|| self.spread_excess.total_cmp(&other.spread_excess))
            .then_with(|| self.worst_time.total_cmp(&other.worst_time))
            .then_with(|| self.total_time.total_cmp(&other.total_time))
    }
}

#[derive(Serialize)]
struct StepReport {
    wave: usize,
    window_m: Option<[f32; 2]>,
    gear_hold: Option<GearHold>,
    forecasts: Vec<Forecast>,
    #[serde(skip_serializing_if = "Option::is_none")]
    line_spread_m: Option<f32>,
}

#[derive(Serialize)]
pub struct RobustLine {
    #[serde(flatten)]
    policy: Policy,
    times_s: Vec<f64>,
    lateral_grip_scales: Vec<f32>,
    clearance_m: f32,
    seed_forecasts: Vec<Forecast>,
    forecasts: Vec<Forecast>,
    changes: Vec<StepReport>,
    gear_policies: usize,
    gear_search_steps: Vec<i32>,
    gear_unlock_ticks: [u32; 8],
    gpu_rollouts: usize,
    cpu_rollouts: usize,
    gpu_kernel_s: f64,
    #[serde(skip_serializing_if = "Option::is_none")]
    seed_line_spread_m: Option<f32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    line_spread_m: Option<f32>,
    elapsed_s: f64,
}

#[derive(Clone)]
struct Trial {
    track: Track,
    plan: Vec<RouteEdit>,
    window_m: Option<[f32; 2]>,
    gear_hold: Option<GearHold>,
}

pub(super) fn controller_pedals(plan: &[RouteEdit], from: f32, to: f32) -> Vec<RouteEdit> {
    let mut result = Vec::with_capacity(plan.len() + 2);
    for &edit in plan {
        if edit.1 <= from || edit.0 >= to || edit.2 < 0. {
            result.push(edit);
            continue;
        }
        if edit.0 < from {
            let mut before = edit;
            before.1 = from;
            result.push(before);
        }
        let mut inside = edit;
        inside.0 = edit.0.max(from);
        inside.1 = edit.1.min(to);
        if inside.7 != 0. || inside.8.is_some() || inside.9.is_some() {
            inside.2 = -1.;
            result.push(inside);
        }
        if edit.1 > to {
            let mut after = edit;
            after.0 = to;
            result.push(after);
        }
    }
    result
}

fn line_trials(base: &Trial, corridor: &Corridor, metres: &[f32], window: &LineWindow, finish: usize, out: &mut Vec<Trial>) {
    let end = window.end_m.max(window.start_m + 8.);
    let phase_at = |distance: f32| metres.partition_point(|&at| at < distance) as f32;
    let hold_nearby = base.plan.iter().any(|edit| edit.8.is_some()
        && edit.0 < phase_at(end + 12.) && edit.1 > phase_at(window.start_m - 35.));
    let changes = [(0., false), (0.8, false), (1.4, true), (2.4, true), (3.6, true), (5., true)];
    let changes = if hold_nearby { &changes[..] } else { &changes[..2] };
    for lead in [8., 16., 24., 32.] {
        for amount in [0.25, 0.45, 0.65, 0.85, 1.05] {
            for &(speed_drop, use_feedback) in changes {
                let mut trial = base.clone();
                for (i, &at) in metres.iter().enumerate().take(finish).skip(1) {
                    let weight = shape(at, window.start_m, end, lead);
                    if weight != 0. {
                        corridor.shift_station(&mut trial.track, i, weight * amount * window.offset_m.signum());
                    }
                    // The speed controller has more distance to brake when the
                    // entry target is moved earlier than the contact window.
                    let approach = shape(at + lead * 0.5, window.start_m, end, lead);
                    trial.track.road[i][4] = (trial.track.road[i][4] - approach * speed_drop).max(0.);
                }
                if trial.track.road.iter().zip(&base.track.road).all(|(new, old)| new[..2] == old[..2]) { continue; }
                if use_feedback {
                    let from = phase_at(window.start_m - 1.5 * lead);
                    let to = phase_at(end + 0.25 * lead).min(finish as f32);
                    trial.plan = controller_pedals(&trial.plan, from, to);
                }
                trial.window_m = Some([window.start_m, end]);
                out.push(trial);
            }
        }
    }
}

const GEAR_POLICIES_PER_WAVE: usize = 96;
const GEAR_STEPS: [i32; 3] = [5, 2, 1];
const GEAR_POLICY_BUDGETS: [usize; 3] = [288, 112, 112];

fn gear_trials(
    base: &Trial, corridor: &Corridor, metres: &[f32], trace: &[RouteTrace],
    finish: usize, shift: &crate::fleet::ShiftModel, grip: [f32; 2], step: i32,
    wave: usize, budget: usize, out: &mut Vec<Trial>,
) {
    let mut events = Vec::new();
    for (i, pair) in trace.windows(2).enumerate() {
        let [before, after] = [&pair[0], &pair[1]];
        if before.selected_gear != after.selected_gear {
            events.push((i + 1, true));
        } else if step == 5 && i >= 8 && before.gas_command < 0.8 && after.gas_command >= 0.8
            && trace[i - 8].gas_command < 0.4 {
            events.push((i + 1, false));
        }
    }
    let mut proposals = Vec::new();
    for (index, &(tick, changing)) in events.iter().enumerate() {
        let prior = &trace[tick - 1];
        let centre = trace[tick].command_phase;
        if prior.gear == 0 || prior.gear != prior.selected_gear || centre < 1. || centre >= finish as f32 {
            continue;
        }
        let requested = trace[tick].selected_gear;
        let previous = index.checked_sub(1).map_or(0, |i| events[i].0);
        let next = events.get(index + 1).map_or(trace.len() - 1, |event| event.0);
        let start = trace[tick.saturating_sub(24).max(previous + 1).min(tick)].command_phase;
        let end = trace[(tick + 40).min(next)].command_phase.min(finish as f32);
        if start >= end { continue; }
        if changing && step == 5 {
            proposals.push((vec![GearHold { from: start, to: end, gear: 0, tick: None }], centre));
        }
        for gear in 1..=shift.gear_count {
            if gear == prior.gear || (step < 5 && gear != requested) { continue; }
            let mut timing = Vec::new();
            for offset in [-step, 0, step] {
                if offset == 0 && changing && gear == requested { continue; }
                let Some(at) = tick.checked_add_signed(offset as isize) else { continue; };
                if at <= previous || at >= next || trace[at].command_phase < start || trace[at].command_phase >= end {
                    continue;
                }
                if !shift.gear_available(gear, at)
                    || !crate::fleet::legal_gear(shift, (trace[at - 1].rpm / 60.) as f32, prior.gear, gear) {
                    continue;
                }
                timing.push(GearHold { from: start, to: end, gear: gear as u8, tick: Some(at as u32) });
            }
            if !timing.is_empty() { proposals.push((timing, centre)); }
        }
    }

    let mut capacity = budget.min(GEAR_POLICIES_PER_WAVE) / 2;
    let total: usize = proposals.iter().map(|(timing, _)| timing.len()).sum();
    let stride = total.div_ceil(capacity.max(1)).max(1);
    let mut random = 0x2718_2818_2845_9045;
    for (timing, centre) in proposals.into_iter().skip(wave % stride).step_by(stride) {
        if timing.len() > capacity { continue; }
        capacity -= timing.len();
        let middle = centre as usize;
        let start = metres.partition_point(|&at| at < metres[middle] - 24.);
        let end = metres.partition_point(|&at| at < metres[middle] + 72.).min(finish);
        let retuned = (start < middle && middle < end).then(|| {
            let span = pace_search::Span { start, middle, end };
            pace_search::trial(&base.track, &base.plan, corridor, metres, span,
                3 + 4 * (wave % 4), wave, grip, &mut random)
        });
        for hold in timing {
            let request = hold.tick.map_or(GearRequest::Spatial(hold.gear),
                |tick| GearRequest::Timed { gear: hold.gear, tick });
            let override_gear = [RouteEdit(hold.from, hold.to, -1., 0., false, 0., 0., 0., Some(request), None)];
            out.push(Trial { plan: overlay_route(&base.plan, &override_gear),
                gear_hold: Some(hold), window_m: None, ..base.clone() });
            if let Some((track, plan)) = &retuned {
                out.push(Trial { track: track.clone(), plan: overlay_route(plan, &override_gear),
                    window_m: Some([metres[start], metres[end]]), gear_hold: Some(hold) });
            }
        }
    }
}

fn traces(scene: &mut Scene, route: &WholeRoute, releases: &[RouteRelease], scales: &[f32],
          trial: &Trial, trace: bool) -> Result<Vec<RouteEvaluation>, &'static str> {
    let nominal = scene.side_grip;
    let output = (|| {
        let mut rows = Vec::with_capacity(releases.len() * scales.len());
        for &scale in scales {
            scene.side_grip = nominal * scale;
            for release in releases {
                rows.extend(scene.evaluate_policy_batch(route, std::slice::from_ref(&trial.plan), &route.launches,
                    trace.then_some(0), Some(release), None, Some(&trial.track))?);
            }
        }
        Ok(rows)
    })();
    scene.side_grip = nominal;
    output
}

fn lateral_samples(trace: &[RouteTrace], road: &[[f32; 5]], finish: usize) -> Vec<f32> {
    let mut tick = 0;
    road.iter().take(finish + 1).enumerate().map(|(index, [x, z, nx, nz, _])| {
        let station = index as f32;
        while tick + 1 < trace.len() && trace[tick + 1].phase < station { tick += 1; }
        let Some(after) = trace.get(tick + 1) else { return f32::NAN; };
        let before = &trace[tick];
        let fraction = (station - before.phase) / (after.phase - before.phase).max(f32::EPSILON);
        let [px, pz] = std::array::from_fn(|i| {
            before.position[i] + fraction.clamp(0., 1.) * (after.position[i] - before.position[i])
        });
        (px - x) * nx + (pz - z) * nz
    }).collect()
}

fn spread_by_station(evidence: &[RouteEvaluation], track: &Track, finish: usize) -> Vec<f32> {
    let mut traces = evidence.iter().filter_map(|row| row.trace.as_deref());
    let Some(nominal) = traces.next() else { return Vec::new(); };
    let centre = lateral_samples(nominal, &track.road, finish);
    let mut spread = vec![0.0_f32; finish + 1];
    for trace in traces {
        for ((spread, reference), offset) in spread.iter_mut().zip(&centre).zip(lateral_samples(trace, &track.road, finish)) {
            *spread = spread.max((offset - reference).abs());
        }
    }
    spread
}

fn trackability_trials(base: &Trial, corridor: &Corridor, metres: &[f32], finish: usize,
                       spread: &[f32], limit: f32, grip: [f32; 2], wave: usize, trials: &mut Vec<Trial>) {
    let mut peaks: Vec<_> = spread.iter().enumerate().filter(|(_, gap)| **gap > limit).collect();
    peaks.sort_unstable_by(|a, b| b.1.total_cmp(a.1));
    let mut treated: Vec<usize> = Vec::new();
    let mut random = 0x28a9_8df0_3b67_4c93;
    for (peak, _) in peaks {
        if treated.iter().any(|&i| i.abs_diff(peak) < 18) { continue; }
        let start = peak.saturating_sub(34);
        let end = (peak + 19).min(finish);
        if end < start + 12 { continue; }
        let middle = peak.clamp(start + 6, end - 6);
        let span = pace_search::Span { start, middle, end };
        treated.push(peak);
        for member in 0..176 {
            let (track, plan) = pace_search::trial(&base.track, &base.plan, corridor, metres, span, member, wave, grip, &mut random);
            trials.push(Trial { track, plan, window_m: Some([metres[start], metres[end]]), gear_hold: None });
        }
        if treated.len() >= 4 { break; }
    }
}

impl Scene {
    pub fn optimize_robust_line(&mut self, scene_path: &str, input: &[u8], seed: Option<&[u8]>, image: Option<&Path>,
                                clearance_m: f32, scales: Vec<f32>, waves: usize, spread_limit: Option<f32>)
        -> Result<RobustLine, Box<dyn std::error::Error>> {
        let started = Instant::now();
        if !clearance_m.is_finite() || clearance_m <= 0. || scales.first() != Some(&1.)
            || !(2..=8).contains(&scales.len()) || scales.iter().any(|scale| !(0.5..=1.).contains(scale))
            || scales.windows(2).any(|rows| rows[0] <= rows[1]) || !(1..=48).contains(&waves) {
            return Err("need a nominal and weaker lateral-grip scenarios, positive clearance and a wave budget".into());
        }
        let _ = scene_path;
        if spread_limit.is_some_and(|value| !value.is_finite() || value <= 0.) {
            return Err("the line spread limit must be positive and finite".into());
        }
        #[cfg(not(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64")))]
        if image.is_some() { return Err("this build has no resident CUDA support".into()); }
        let ColdRoute { geometry, gates, split_limit, shift_model, max_ticks, wheel_streams, additional_releases, .. } =
            serde_json::from_slice(input)?;
        let count = geometry.road.len();
        if count < 5 || gates.is_empty() || wheel_streams.is_empty()
            || additional_releases.iter().any(|release| release.driver.is_some()) {
            return Err("robust search needs a survey, finish and stationary releases".into());
        }
        let corridor = Corridor::from_survey(&geometry, self)?;
        let mut metres = vec![0.];
        for rows in geometry.road.windows(2) {
            let length = (rows[1][0] - rows[0][0]).hypot(rows[1][1] - rows[0][1]) as f32;
            metres.push(metres.last().unwrap() + length);
        }
        let [x, z] = gates.last().unwrap().centre_xz;
        let distance = |row: &[f64; 5]| (row[0] - x).powi(2) + (row[1] - z).powi(2);
        let finish = geometry.road.iter().enumerate().min_by(|a, b| distance(a.1).total_cmp(&distance(b.1))).unwrap().0;
        let make_trial = |policy: &Policy| Trial {
            track: Track { road: policy.road.clone(), edges: policy.edges.clone(),
                wheels: geometry.wheels.map(|row| row.map(|v| v as f32)),
                offset: 0., speed_offset: 0., shift_offset: 0., finish_index: Some(finish) },
            plan: policy.plan.clone(), window_m: None, gear_hold: None,
        };
        let mut route = WholeRoute { gates, split_limit, measure_wheel_clearance: true, max_ticks, shift_model,
            plans: Vec::new(), launches: vec![None], trace_policy: None, initial_pedal: 0., steering_transition: 0.75, tick_brake: None };
        let releases: Vec<_> = wheel_streams.into_iter().map(|rng| RouteRelease {
            rng, state: None, initial_pedal: 0., driver: None,
        }).chain(additional_releases).collect();
        self.road_index = RoadIndex::new(&self.triangles);
        let cases = releases.len() * scales.len();
        let mut cpu_rollouts = 0;
        let mut policy: Policy = if let Some(seed) = seed {
            let policy: Policy = serde_json::from_slice(seed)?;
            if policy.road.len() != count || policy.edges.len() != count
                || policy.road.iter().flatten().any(|value| !value.is_finite())
                || policy.edges.iter().any(|[left, right]| !left.is_finite() || !right.is_finite() || left >= right) {
                return Err("robust search seed does not match the survey".into());
            }
            policy
        } else {
            let gravity = f64::from(self.chassis.gravity[1].abs()) / f64::from(self.chassis.mass);
            let profiles = geometry.calibrated_candidates(
                gravity * f64::from(self.side_grip), gravity * f64::from(self.long_grip));
            let mut best: Option<(Grade, Policy)> = None;
            let mut profiles_tested = 0;
            for input in profiles {
                let profile = crate::fleet::profile(input)?;
                profiles_tested += 1;
                let candidate = Policy { road: profile.road.into_iter().map(|row| row.map(|x| x as f32)).collect(),
                    edges: profile.edges.into_iter().map(|row| row.map(|x| x as f32)).collect(),
                    plan: Vec::new(), launch: None, profiles_tested: 0 };
                let scores: Vec<_> = traces(self, &route, &releases, &scales, &make_trial(&candidate), false)?
                    .iter().map(Forecast::cpu).collect();
                cpu_rollouts += cases;
                let grade = Grade::of(&scores, clearance_m);
                if best.as_ref().is_none_or(|(current, _)| grade.compare(current).is_lt()) {
                    best = Some((grade, candidate));
                }
            }
            let (_, mut policy) = best.ok_or("no calibrated starting profile")?;
            policy.profiles_tested = profiles_tested;
            policy
        };
        route.launches[0] = policy.launch;
        let mut incumbent = make_trial(&policy);
        let mut evidence = traces(self, &route, &releases, &scales, &incumbent, true)?;
        let spread = |rows: &[RouteEvaluation], track: &Track| {
            spread_limit.map(|_| spread_by_station(rows, track, finish).into_iter().fold(0., f32::max))
        };
        let seed_line_spread_m = spread(&evidence, &incumbent.track);
        let mut line_spread_m = seed_line_spread_m;
        let gravity = self.chassis.gravity[1].abs() / self.chassis.mass;
        let grip = [self.side_grip * gravity, self.long_grip * gravity];
        let seed_forecasts: Vec<_> = evidence.iter().map(Forecast::cpu).collect();
        let mut forecasts = seed_forecasts.clone();
        cpu_rollouts += cases;
        #[allow(unused_mut)]
        let mut gpu_rollouts = 0;
        #[allow(unused_mut)]
        let mut gpu_kernel_s = 0.;
        let mut changes = Vec::new();
        let mut gear_level = 0;
        let mut gear_remaining = GEAR_POLICY_BUDGETS;
        let mut gear_search_steps = Vec::new();
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        let mut gpu = image.map(|path| ColdGpu::open_for_releases(scene_path, input, path, false)).transpose()?;
        for wave in 0..waves {
            if spread_limit.zip(line_spread_m).is_some_and(|(limit, measured)| measured <= limit)
                && Grade::of(&forecasts, clearance_m).qualified() { break; }
            let mut windows = Vec::new();
            for row in &evidence {
                if let Some(trace) = &row.trace {
                    windows.extend(clearance_windows(trace.iter().map(|row| (row.phase, row.wheel_clearance_m)),
                        &metres, clearance_m));
                }
            }
            windows.sort_unstable_by(|a, b| b.offset_m.abs().total_cmp(&a.offset_m.abs()));
            let mut active = Vec::<LineWindow>::new();
            for window in windows {
                if !active.iter().any(|other| (other.start_m - window.start_m).abs() < 8.
                    && other.offset_m.is_sign_positive() == window.offset_m.is_sign_positive()) {
                    active.push(window);
                }
                if active.len() >= 8 { break; }
            }
            let mut trials = Vec::new();
            if let Some(limit) = spread_limit {
                let samples = spread_by_station(&evidence, &incumbent.track, finish);
                trackability_trials(&incumbent, &corridor, &metres, finish, &samples, limit, grip, wave, &mut trials);
            }
            #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
            let pace_count = trials.len();
            for window in &active {
                line_trials(&incumbent, &corridor, &metres, window, finish, &mut trials);
            }
            if let Some(step) = GEAR_STEPS.get(gear_level) {
                let count = trials.len();
                if let Some(trace) = evidence[0].trace.as_ref() {
                    gear_trials(&incumbent, &corridor, &metres, trace, finish, &route.shift_model,
                        grip, *step, wave, gear_remaining[gear_level], &mut trials);
                }
                gear_remaining[gear_level] -= trials.len() - count;
                gear_search_steps.push(*step);
            }
            if trials.is_empty() {
                gear_level += 1;
                if gear_level < GEAR_STEPS.len() { continue; }
                break;
            }

            #[allow(unused_mut)]
            let mut ids: Vec<_> = (0..trials.len()).collect();
            #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
            if let Some(gpu) = gpu.as_mut() {
                #[derive(Serialize)]
                struct Entrant<'a> { road: &'a [[f32; 5]], edges: &'a [[f32; 2]], plan: &'a [RouteEdit], launch: Option<Launch> }
                #[derive(Serialize)]
                struct Field<'a> { entrants: Vec<Entrant<'a>> }
                let field = serde_json::to_vec(&Field { entrants: trials.iter().map(|trial| Entrant {
                    road: &trial.track.road, edges: &trial.track.edges, plan: &trial.plan, launch: policy.launch,
                }).collect() })?;
                let mut matrix = vec![Vec::with_capacity(cases); trials.len()];
                for &scale in &scales {
                    let (rows, stats) = gpu.screen_guarded_at_grip(&field, split_limit.map_or(0, |limit| limit.gate as u32), scale)?;
                    if rows.len() != trials.len() * releases.len() { return Err("incomplete CUDA robustness matrix".into()); }
                    gpu_rollouts += rows.len();
                    gpu_kernel_s += stats.kernel_sync_s;
                    for (scores, rows) in matrix.iter_mut().zip(rows.chunks_exact(releases.len())) {
                        scores.extend(rows.iter().map(|row| {
                            let missed_split = split_limit.is_some_and(|limit| limit.enforce && row.split_s >= limit.max_s);
                            Forecast { time_s: (!missed_split && row.outcome.time_s > 0.).then_some(row.outcome.time_s),
                                progress: row.outcome.progress, missed_split, wheel_minimum_m: row.wheel_minimum_m }
                        }));
                    }
                }
                let grades: Vec<_> = matrix.iter().map(|rows| Grade::of(rows, clearance_m)).collect();
                ids.sort_unstable_by(|&a, &b| grades[a].compare(&grades[b]).then(a.cmp(&b)));
                let mut sampled = Vec::new();
                if spread_limit.is_some() {
                    let qualified: Vec<_> = (0..pace_count).filter(|&i| grades[i].qualified()).collect();
                    sampled.extend(qualified.iter().step_by(qualified.len().div_ceil(24).max(1)).copied());
                }
                ids.truncate(24);
                ids.extend(sampled);
                ids.sort_unstable();
                ids.dedup();
            }
            let mut best = None;
            let mut grade = Grade::of(&forecasts, clearance_m);
            grade.spread_excess = spread_limit.zip(line_spread_m).map_or(0., |(limit, measured)| (measured - limit).max(0.));
            for id in ids {
                let timing = trials[id].gear_hold.filter(|hold| hold.tick.is_some());
                let rows = traces(self, &route, &releases, &scales, &trials[id], spread_limit.is_some() || timing.is_some())?;
                cpu_rollouts += cases;
                if let Some(hold) = timing {
                    let tick = hold.tick.unwrap() as usize;
                    let trace = rows[0].trace.as_deref().unwrap_or_default();
                    if !trace.get(tick).is_some_and(|row| row.selected_gear == usize::from(hold.gear))
                        || trace[tick - 1].selected_gear == usize::from(hold.gear) { continue; }
                }
                let candidate_spread = spread(&rows, &trials[id].track);
                let rows: Vec<_> = rows.iter().map(Forecast::cpu).collect();
                let mut ranked = Grade::of(&rows, clearance_m);
                ranked.spread_excess = spread_limit.zip(candidate_spread).map_or(0., |(limit, measured)| (measured - limit).max(0.));
                if ranked.compare(&grade).is_lt() {
                    grade = ranked;
                    best = Some((id, rows, candidate_spread));
                }
            }
            if gear_level < GEAR_STEPS.len()
                && (gear_remaining[gear_level] < 2 || best.as_ref().is_none_or(|(id, _, _)| trials[*id].gear_hold.is_none())) {
                gear_level += 1;
            }
            let Some((id, rows, measured)) = best else {
                if gear_level < GEAR_STEPS.len() { continue; }
                break;
            };
            incumbent = trials.swap_remove(id);
            forecasts = rows;
            line_spread_m = measured;
            changes.push(StepReport { wave, window_m: incumbent.window_m, gear_hold: incumbent.gear_hold,
                forecasts: forecasts.clone(), line_spread_m });
            eprintln!("wave {}: {} unfinished, {} late, {:.3} m deficit, {:.3} s worst finish, line {:?}, hold {}",
                wave + 1, grade.unfinished, grade.late, grade.deficit, grade.worst_time,
                incumbent.window_m, incumbent.gear_hold.map_or(0, |hold| hold.gear));
            evidence = traces(self, &route, &releases, &scales, &incumbent, true)?;
            cpu_rollouts += cases;
        }
        if !Grade::of(&forecasts, clearance_m).qualified() {
            return Err("the search did not find a qualifying line under the supplied grip scenarios".into());
        }
        if spread_limit.zip(line_spread_m).is_some_and(|(limit, measured)| measured > limit) {
            return Err(format!("remaining line spread {:.3} m exceeds the requested limit", line_spread_m.unwrap()).into());
        }
        policy.road = incumbent.track.road;
        policy.edges = incumbent.track.edges;
        policy.plan = incumbent.plan;
        let times_s = forecasts.iter().filter_map(|row| row.time_s).collect();
        Ok(RobustLine { policy, times_s, lateral_grip_scales: scales, clearance_m,
            seed_forecasts, forecasts, changes, gear_search_steps,
            gear_unlock_ticks: route.shift_model.gear_unlock_ticks,
            gear_policies: GEAR_POLICY_BUDGETS.iter().sum::<usize>() - gear_remaining.iter().sum::<usize>(),
            gpu_rollouts, cpu_rollouts, gpu_kernel_s,
            seed_line_spread_m, line_spread_m, elapsed_s: started.elapsed().as_secs_f64() })
    }
}

#[cfg(test)]
#[test]
fn a_faster_nominal_drive_cannot_hide_a_failed_grip_scenario() {
    let safe = Forecast { time_s: Some(90.), progress: 100., missed_split: false,
        wheel_minimum_m: [0.25; WHEELS] };
    let fast = Forecast { time_s: Some(80.), ..safe };
    let short = Forecast { time_s: None, progress: 80., wheel_minimum_m: [0.05; WHEELS], ..safe };
    let late = Forecast { missed_split: true, ..short };
    let complete = Grade::of(&[safe, safe], 0.12);
    let incomplete = Grade::of(&[fast, short], 0.12);
    assert!(complete.qualified());
    assert!(!incomplete.qualified());
    assert!(complete.compare(&incomplete).is_lt());
    assert!(incomplete.compare(&Grade::of(&[fast, late], 0.12)).is_lt());
}

#[cfg(test)]
#[test]
fn releasing_pedal_overrides_preserves_the_gear_through_the_whole_window() {
    let edit = RouteEdit(10., 40., 1., 0., false, 0., 0., 0.25, Some(GearRequest::Spatial(2)), None);
    let parts = controller_pedals(&[edit], 15., 35.);
    let channels: Vec<_> = parts.iter().map(|row| (row.0, row.1, row.2, row.7, row.8.map(|gear| gear.at(0)))).collect();
    assert_eq!(channels, [(10., 15., 1., 0.25, Some(2)),
        (15., 35., -1., 0.25, Some(2)), (35., 40., 1., 0.25, Some(2))]);
    let plain = RouteEdit(10., 40., 1., 0., false, 0., 0., 0., None, None);
    let parts = controller_pedals(&[plain], 15., 35.);
    assert_eq!(parts.iter().map(|row| (row.0, row.1)).collect::<Vec<_>>(), [(10., 15.), (35., 40.)]);
    let mut biased = plain;
    biased.7 = 0.25;
    let parts = controller_pedals(&[biased], 15., 35.);
    assert_eq!((parts[1].2, parts[1].7), (-1., 0.25));
}
