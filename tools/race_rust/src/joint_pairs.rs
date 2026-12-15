use super::joint_shape::{chord_deviation, counterturn};
use super::joint_validation::SavedPolicy;
use super::*;
use serde_json::{Value, json};

#[path = "joint_cutoff.rs"]
mod cutoff;

#[derive(Deserialize)]
#[serde(untagged)]
pub(super) enum Geometry {
    Ribbon { road: Vec<[f64; 5]>, edges: Vec<[f64; 2]>, wheels: [[f64; 2]; WHEELS],
        #[serde(default)] surface: Vec<[f64; 2]> },
    Survey(crate::fleet::ProfileInput),
}

impl Geometry {
    pub(super) fn ribbon(self) -> SearchResult<FlyingRibbon> {
        let (road, edges, wheels, surface) = match self {
            Self::Ribbon { road, edges, wheels, surface } => (road, edges, wheels, surface),
            Self::Survey(input) => {
                let edges = crate::fleet::asphalt_bounds(&input)?;
                (input.road, edges, input.wheels, Vec::new())
            }
        };
        Ok(FlyingRibbon { road, edges, wheels, surface, incumbent_offsets: None })
    }
}

#[derive(Deserialize)]
pub struct PairedRequest {
    geometry: Geometry,
    gates: Vec<Gate>,
    shift_model: crate::fleet::ShiftModel,
    max_ticks: usize,
    base: SavedPolicy,
    protected: SavedPolicy,
    entries: Vec<Entry>,
}

#[derive(Deserialize)]
pub(super) struct Entry {
    id: String,
    pub(super) next_gate: usize,
    pub(super) tick: u32,
    #[serde(flatten)]
    source: EntrySource,
    pub(super) driver: PreviewMemory,
}

#[derive(Deserialize)]
#[serde(untagged)]
enum EntrySource {
    Model { model_state: State },
    Native { words: Vec<u32>, rng: [u32; WHEELS], spin_ramps: [f32; WHEELS], previous_speed: Option<f32> },
}

impl Entry {
    pub(super) fn prepare(&self, scene: &Scene, plan: &Policy) -> SearchResult<(Value, PreviewMemory, RouteRelease)> {
        let driver = self.driver.at_tick(self.tick);
        let plans = std::slice::from_ref(&plan.actions);
        let (packed, initial) = match &self.source {
            EntrySource::Native { words, rng, spin_ramps, previous_speed } => {
                let words = words.as_slice().try_into().map_err(|_| "invalid native entry word count")?;
                let packed = scene.cuda_observation(words, *rng, *spin_ramps, *previous_speed, driver, plans)?;
                let initial = serde_json::from_value(packed["state"].clone())?;
                (packed, initial)
            }
            EntrySource::Model { model_state } => {
                scene.validate_observed_state(model_state, driver, plans)?;
                (json!({"state": model_state, "initial_pedal": driver.pedal}), model_state.clone())
            }
        };
        let release = RouteRelease { rng: initial.roughness.rng, state: Some(initial), initial_pedal: driver.pedal, driver: Some(driver) };
        Ok((packed, driver, release))
    }
}

#[derive(Deserialize)]
pub struct ObservedTraceRequest {
    gates: Vec<Gate>,
    shift_model: crate::fleet::ShiftModel,
    max_ticks: usize,
    wheels: [[f32; 2]; WHEELS],
    policy: SavedPolicy,
    entry: Entry,
    through_gate: usize,
}

#[derive(Deserialize)]
pub struct CheckpointRequest {
    #[serde(flatten)]
    route: ObservedTraceRequest,
    checkpoint_gate: usize,
}

#[derive(Deserialize)]
pub struct ContinuationRequest {
    #[serde(flatten)]
    observed: ObservedTraceRequest,
    scoring_gate: usize,
    alternatives: Vec<SavedPolicy>,
    #[serde(default)]
    committed_through: Option<usize>,
}

fn controls_before(actions: &[RouteEdit], station: f32) -> impl Iterator<Item = RouteEdit> + '_ {
    actions.iter().copied().take_while(move |edit| edit.0 < station).map(move |mut edit| {
        edit.1 = edit.1.min(station);
        edit
    })
}

#[test]
fn continuation_preserves_the_active_control_until_the_shared_plane() {
    let active = RouteEdit(0., 8., 1., 0., false, 0., 0., 0., None, None);
    let mut candidate = active;
    candidate.1 = 6.;
    assert!(controls_before(&[active], 5.).eq(controls_before(&[candidate], 5.)));
    candidate.2 = 0.6;
    assert!(!controls_before(&[active], 5.).eq(controls_before(&[candidate], 5.)));
}

fn committed_guide_end(policy: &Policy, driver: PreviewMemory, initial: &State, model: &crate::fleet::ShiftModel,
                       direct_brake: bool, reserved: Option<usize>) -> SearchResult<usize> {
    let track = &policy.track;
    let last = track.road.len() - 1;
    let at = (driver.phase.floor() as usize).min(last);
    let mut memory = track.start(initial.position);
    let cursor = policy.actions.partition_point(|edit| edit.1 <= driver.phase);
    memory.line_bias = transition_value(&policy.actions, cursor, driver.phase, 0.75, |edit| edit.7);
    let bounds = [track.wheels.iter().map(|w| w[1]).fold(0., f32::min),
        track.wheels.iter().map(|w| w[1]).fold(0., f32::max)];
    let point = |i| crate::fleet::active_guide_point(track.road[i], track.edges[i], bounds, &memory);
    let mut remaining = crate::fleet::steering_preview_distance(initial.speed);
    let mut end = at;
    for i in at..last {
        let [a, b] = [point(i), point(i + 1)];
        remaining -= (b[0] - a[0]).hypot(b[1] - a[1]);
        end += 1;
        if remaining <= 0. { break; }
    }
    let brake = crate::fleet::energy_preview_last_read(point, last,
        driver.phase, initial.speed, model, direct_brake).unwrap_or(at);
    let required = end.saturating_add(2).max(brake).max(reserved.unwrap_or(at));
    if required >= last { return Err("the committed guide must end before the route finish".into()); }
    Ok(required)
}

fn branch_window(stations: &[usize], finish: usize, first: usize, last: usize) -> Option<Window> {
    let span = linked_windows(stations, finish).filter(|span| span.from <= first && span.to >= last + 12)
        .max_by_key(|span| span.from)?;
    Some(Window { from: last, ..span })
}

fn transplant_guide(problem: &Problem<'_>, base: &Policy, protected: &Policy, window: Window) -> Policy {
    let mut result = base.clone();
    let first = problem.metres[window.from];
    let length = problem.metres[window.to] - first;
    for i in window.from + 1..window.to {
        let phase = (problem.metres[i] - first) / length;
        let weight = smooth((6. * phase.min(1. - phase)).min(1.));
        let edge = problem.ribbon.edges[i][0];
        let current = edge - f64::from(base.track.edges[i][0]);
        let target = edge - f64::from(protected.track.edges[i][0]);
        problem.set_offset(&mut result.track, i, current + weight * (target - current));
    }
    result
}

pub(super) fn observed_route(route: &WholeRoute, gates: std::ops::Range<usize>) -> WholeRoute {
    WholeRoute { gates: route.gates[gates].to_vec(), ..route.clone() }
}

pub(super) fn trace_route(scene: &Scene, route: &WholeRoute, policy: &Policy, release: &RouteRelease) -> SearchResult<RouteEvaluation> {
    scene.evaluate_policy_replay(route, std::slice::from_ref(&policy.actions), &[], Some(0), Some(release),
        None, Some(&policy.track), PolicyReplay::Full)?.into_iter().next().ok_or_else(|| "missing paired CPU replay".into())
}

fn passage(row: &RouteEvaluation, initial: &State) -> Value {
    let [x, _, z] = initial.position;
    let trace = row.trace.as_deref().unwrap_or_default();
    let points: Vec<_> = std::iter::once([f64::from(x), f64::from(z)])
        .chain(trace.iter().map(|row| row.position.map(f64::from))).collect();
    let end = trace.last().map(|row| json!({"point_xz": row.position, "velocity_xz": row.velocity, "speed_m_s": row.speed,
        "yaw_rate": row.yaw_rate, "gear": row.gear}));
    json!({"elapsed_s": row.time_s, "gates": row.gates_crossed, "first_off_asphalt": row.first_off_asphalt,
        "ticks": row.tick, "wheel_minimum_m": row.wheel_minimum_m, "counterturn_deg": counterturn(&points),
        "chord_deviation_m": chord_deviation(&points), "last_tick_state": end})
}

fn confirm_field(scene: &Scene, route: &WholeRoute, field: &[Policy], release: &RouteRelease)
    -> SearchResult<Vec<RouteEvaluation>>
{
    let workers = std::thread::available_parallelism().map_or(1, usize::from);
    std::thread::scope(|scope| {
        let jobs: Vec<_> = field.chunks(field.len().div_ceil(workers)).map(|chunk| {
            scope.spawn(move || chunk.iter().map(|policy| trace_route(scene, route, policy, release)
                .map_err(|error| error.to_string())).collect::<Result<Vec<_>, _>>())
        }).collect();
        let mut results = Vec::new();
        for job in jobs {
            results.extend(job.join().map_err(|_| "paired Rust worker failed")??);
        }
        Ok(results)
    })
}

impl Scene {
    pub fn choose_joint_continuation(&mut self, encoded: &[u8], request: ContinuationRequest, image: &Path) -> SearchResult<Value> {
        let input = request.observed;
        let first = input.entry.next_gate;
        let through = input.through_gate;
        let split = request.scoring_gate;
        if !(1..=12_000).contains(&input.max_ticks) || first > split || split >= through || through >= input.gates.len() {
            return Err("the continuation needs ordered scoring and following gates after the observed state".into());
        }
        let base = input.policy.policy(input.wheels, input.policy.point_count(), &input.shift_model, input.max_ticks)?;
        self.track = Some(base.track.clone());
        let (packed, driver, release) = input.entry.prepare(self, &base)?;
        let initial = release.state.as_ref().ok_or("the continuation needs an observed vehicle state")?;
        let committed = committed_guide_end(&base, driver, initial, &input.shift_model,
            self.secondary_controls, request.committed_through)?;
        let transition = 0.75;
        let controls = driver.phase + 1.;
        let mut alternatives = vec![(0, base.clone())];
        let mut rejected = Vec::new();
        for (i, saved) in request.alternatives.iter().enumerate() {
            let policy = saved.policy(input.wheels, base.track.road.len(), &input.shift_model, input.max_ticks)?;
            if policy.track.road[..=committed] != base.track.road[..=committed]
                || policy.track.edges[..=committed] != base.track.edges[..=committed]
                || !controls_before(&policy.actions, controls).eq(controls_before(&base.actions, controls)) {
                rejected.push(i + 1);
                continue;
            }
            alternatives.push((i + 1, policy));
        }
        let route = WholeRoute { gates: input.gates, split_limit: None, measure_wheel_clearance: true,
            max_ticks: input.max_ticks, shift_model: input.shift_model, plans: vec![], launches: vec![],
            trace_policy: None, initial_pedal: 0., steering_transition: transition, tick_brake: None };
        let settings = serde_json::to_vec(&json!({"geometry": {"road": base.track.road, "wheels": base.track.wheels},
            "gates": route.gates, "shift_model": route.shift_model, "max_ticks": route.max_ticks,
            "wheel_streams": [release.rng], "finish_index": base.track.road.len() - 1}))?;
        let mut gpu = ColdGpu::open_bytes(encoded, &settings, image, true)?;
        let range = first..through + 1;
        let profiles = alternatives.iter().map(|(_, p)| (p.track.road.as_slice(), p.track.edges.as_slice(), p.actions.as_slice()));
        let (scores, speeds, _, timing) = gpu.screen_observed_passages((&base.track.road, &base.track.edges), profiles,
            &packed, driver, &vec![PreviewAction::default(); alternatives.len()], range.clone(), transition,
            split - first + 1, None)?;
        let clean = |i: usize| scores[i].outcome.gates as usize == range.len() && scores[i].outcome.off_asphalt == 0
            && scores[i].split_s.is_finite() && scores[i].split_s > 0. && scores[i].outcome.time_s.is_finite();
        let mut valid: Vec<_> = (0..scores.len()).filter(|&i| clean(i)).collect();
        let within_tick = valid.iter().map(|&i| scores[i].split_s).fold(f64::INFINITY, f64::min) + STEP;
        valid.sort_by(|&a, &b| (scores[b].split_s <= within_tick).cmp(&(scores[a].split_s <= within_tick))
            .then_with(|| if scores[a].split_s <= within_tick && scores[b].split_s <= within_tick {
                scores[a].outcome.time_s.total_cmp(&scores[b].outcome.time_s)
                    .then(speeds[b].guard_m_s.total_cmp(&speeds[a].guard_m_s))
            } else { scores[a].split_s.total_cmp(&scores[b].split_s) })
            .then(speeds[b].split_m_s.total_cmp(&speeds[a].split_m_s)));
        let segment = observed_route(&route, range.clone());
        let mut chosen = None;
        for i in valid {
            let (id, policy) = &alternatives[i];
            let replay = trace_route(self, &segment, policy, &release)?;
            if replay.gates_crossed == range.len() && replay.first_off_asphalt.is_none()
                && replay.time_s.is_some_and(|time| (time - scores[i].outcome.time_s).abs() <= STEP) {
                chosen = Some((*id, replay));
                break;
            }
        }
        let rows: Vec<_> = (0..scores.len()).map(|i| json!({"candidate": alternatives[i].0, "clean": clean(i),
            "sector_s": clean(i).then_some(scores[i].split_s), "finish_s": clean(i).then_some(scores[i].outcome.time_s),
            "sector_speed_kmh": clean(i).then_some(speeds[i].split_m_s * 3.6),
            "finish_speed_kmh": clean(i).then_some(speeds[i].guard_m_s * 3.6),
            "gates": scores[i].outcome.gates, "off_asphalt": scores[i].outcome.off_asphalt})).collect();
        Ok(json!({"entry": input.entry.id, "tick": input.entry.tick, "committed_through": committed,
            "rejected_prefixes": rejected, "candidates": rows, "selected": chosen.as_ref().map(|(id, _)| id),
            "rust": chosen.map(|(_, trace)| trace), "timing": timing}))
    }

    pub fn capture_joint_checkpoint(&mut self, request: CheckpointRequest) -> SearchResult<Value> {
        let input = request.route;
        let target = request.checkpoint_gate;
        if target < input.entry.next_gate || target >= input.through_gate || input.through_gate >= input.gates.len() {
            return Err("the checkpoint gate must precede the scoring finish in the observed route".into());
        }
        let policy = input.policy.policy(input.wheels, input.policy.point_count(), &input.shift_model, input.max_ticks)?;
        self.track = Some(policy.track.clone());
        let (_, driver, release) = input.entry.prepare(self, &policy)?;
        let route = WholeRoute { gates: input.gates, split_limit: None, measure_wheel_clearance: true,
            max_ticks: input.max_ticks, shift_model: input.shift_model, plans: vec![], launches: vec![],
            trace_policy: None, initial_pedal: 0., steering_transition: 0.75, tick_brake: None };
        let segment = observed_route(&route, input.entry.next_gate..input.through_gate + 1);
        let mut captured = None;
        let mut result = self.evaluate_policy_replay(&segment, std::slice::from_ref(&policy.actions), &[],
            Some(0), Some(&release), None, Some(&policy.track),
            PolicyReplay::CaptureAfterGate(target - input.entry.next_gate, &mut captured))?;
        let snapshot = captured.ok_or("the supplied policy did not reach the checkpoint legally")?;
        let tick = u32::try_from(snapshot.tick)?.checked_add(input.entry.tick).ok_or("checkpoint tick overflow")?;
        let driver = PreviewMemory { phase: snapshot.phase, brake_ramp: snapshot.state.brake as f32,
            pedal: snapshot.memory.pedal, previous_brake: result[0].trace.as_ref().and_then(|trace| {
                snapshot.tick.checked_sub(1).and_then(|i| trace.get(i)).map(|row| row.brake_command)
            }).unwrap_or(driver.previous_brake), station: u32::try_from(snapshot.memory.index)?,
            cursor: u32::try_from(snapshot.cursor)?, command_tick: tick };
        let entry = json!({"id": format!("{}-after-gate-{target}", input.entry.id), "next_gate": target + 1,
            "tick": tick, "driver": driver, "model_state": snapshot.state});
        let decoded: Entry = serde_json::from_value(entry.clone())?;
        let (_, _, continuation) = decoded.prepare(self, &policy)?;
        let next = observed_route(&route, decoded.next_gate..input.through_gate + 1);
        let resumed = trace_route(self, &next, &policy, &continuation)?;
        let full = result.pop().ok_or("missing checkpoint source rollout")?;
        let full_trace = full.trace.as_deref().ok_or("missing source checkpoint trace")?;
        let source = &full_trace[snapshot.tick..];
        let track = &policy.track;
        let initial = release.state.as_ref().ok_or("missing checkpoint release state")?;
        let mut memory = track.start(initial.position);
        let wheel_bounds = [track.wheels.iter().map(|w| w[1]).fold(0., f32::min),
            track.wheels.iter().map(|w| w[1]).fold(0., f32::max)];
        let before_speed = std::iter::once(initial.speed).chain(full_trace.iter().map(|row| row.speed));
        let brake_preview_through = full_trace.iter().zip(before_speed).take(snapshot.tick + 1)
            .filter_map(|(row, speed)| {
                memory.line_bias = row.line_bias;
                let point = |i| crate::fleet::active_guide_point(track.road[i], track.edges[i], wheel_bounds, &memory);
                crate::fleet::energy_preview_last_read(point, track.road.len() - 1, row.command_phase,
                                                      speed, &route.shift_model, self.secondary_controls)
            }).max();
        let replayed = resumed.trace.as_deref().ok_or("missing resumed checkpoint trace")?;
        let mut max_position_m = 0.0_f32;
        let mut max_control_delta = 0.0_f32;
        let mut discrete_changes = 0;
        for (a, b) in source.iter().zip(replayed) {
            max_position_m = max_position_m.max((a.position[0] - b.position[0]).hypot(a.position[1] - b.position[1]));
            for delta in [a.steer_command - b.steer_command, a.gas_command - b.gas_command,
                          a.brake_command - b.brake_command, a.clutch_command - b.clutch_command] {
                max_control_delta = max_control_delta.max(delta.abs());
            }
            discrete_changes += usize::from(a.gear != b.gear || a.selected_gear != b.selected_gear || a.handbrake != b.handbrake);
        }
        Ok(json!({"entry": entry, "checkpoint_gate": target, "relative_tick": snapshot.tick,
            "speed_kmh": snapshot.state.speed * 3.6, "position_xz": [snapshot.state.position[0], snapshot.state.position[2]],
            "brake_preview_through": brake_preview_through,
            "replay": {"expected_ticks": source.len(), "observed_ticks": replayed.len(), "max_position_m": max_position_m,
                "max_control_delta": max_control_delta, "discrete_changes": discrete_changes,
                "expected_gates": full.gates_crossed.saturating_sub(snapshot.gates), "observed_gates": resumed.gates_crossed,
                "finish_difference_s": full.time_s.zip(resumed.time_s).map(|(whole, part)| whole - part - snapshot.tick as f64 * STEP)}}))
    }

    pub fn trace_joint_observation(&mut self, encoded: &[u8], request: ObservedTraceRequest, image: &Path) -> SearchResult<Value> {
        let policy = request.policy.policy(request.wheels, request.policy.point_count(), &request.shift_model, request.max_ticks)?;
        let gate_range = request.entry.next_gate..request.through_gate.saturating_add(1);
        if !(1..=12_000).contains(&request.max_ticks) || gate_range.is_empty() || gate_range.end > request.gates.len() {
            return Err("invalid horizon or gate range for observed trace".into());
        }
        self.track = Some(policy.track.clone());
        let (packed, driver, release) = request.entry.prepare(self, &policy)?;
        let route = WholeRoute { gates: request.gates, split_limit: None, measure_wheel_clearance: true,
            max_ticks: request.max_ticks, shift_model: request.shift_model, plans: vec![], launches: vec![],
            trace_policy: None, initial_pedal: 0., steering_transition: 0.75, tick_brake: None };
        let settings = serde_json::to_vec(&json!({"geometry": {"road": policy.track.road, "wheels": policy.track.wheels},
            "gates": route.gates, "shift_model": route.shift_model, "max_ticks": route.max_ticks,
            "wheel_streams": [release.rng], "finish_index": policy.track.road.len()-1}))?;
        let mut gpu = ColdGpu::open_bytes(encoded, &settings, image, true)?;
        let segment = observed_route(&route, gate_range.clone());
        let (scores, mut trace, timing) = gpu.screen_observed_profiles((&policy.track.road, &policy.track.edges),
            std::iter::once((policy.track.road.as_slice(), policy.track.edges.as_slice(), policy.actions.as_slice())),
            &packed, driver, &[PreviewAction::default()], Some(gate_range), route.steering_transition, true, None)?;
        let score = scores[0];
        trace.truncate(score.outcome.tick as usize);
        let rust = trace_route(self, &segment, &policy, &release)?;
        let elapsed = (score.outcome.gates as usize == segment.gates.len() && score.outcome.off_asphalt == 0
            && score.outcome.time_s.is_finite() && score.outcome.time_s >= 0.).then_some(score.outcome.time_s);
        Ok(json!({"entry": request.entry.id, "input": packed, "driver": driver, "rust": rust, "cuda": {
            "gates": score.outcome.gates, "ticks": score.outcome.tick, "first_off_asphalt": score.outcome.off_asphalt,
            "elapsed_s": elapsed, "trace": trace, "timing": timing,
            "tracking": (route.shift_model.longitudinal.service_ramp > 0.).then(|| score.outcome.tracking.score())}}))
    }

    pub fn check_paired_continuations(&mut self, encoded: &[u8], request: PairedRequest, image: &Path) -> SearchResult<Value> {
        if request.entries.is_empty() || !(1..=12_000).contains(&request.max_ticks)
            || request.entries.iter().any(|entry| entry.next_gate >= request.gates.len())
        {
            return Err("paired search needs moving entries and a valid horizon".into());
        }
        let ribbon = request.geometry.ribbon()?;
        let stations = gate_stations(&ribbon.road, &request.gates)?;
        let wheels = ribbon.wheels.map(|row| row.map(|n| n as f32));
        let base = request.base.policy(wheels, ribbon.road.len(), &request.shift_model, request.max_ticks)?;
        let protected = request.protected.policy(wheels, ribbon.road.len(), &request.shift_model, request.max_ticks)?;
        self.track = Some(base.track.clone());
        let route = WholeRoute { gates: request.gates, split_limit: None, measure_wheel_clearance: true,
            max_ticks: request.max_ticks, shift_model: request.shift_model, plans: vec![], launches: vec![],
            trace_policy: None, initial_pedal: 0., steering_transition: 0.75, tick_brake: None };
        let problem = Problem::new(self, &ribbon, &route, true)?;
        if problem.control_mode != ControlMode::Independent { return Err("paired search requires independent controls".into()); }
        let mut snapshots = Vec::new();
        for input in &request.entries { snapshots.push(input.prepare(self, &base)?); }
        let first = snapshots.iter().map(|(_, driver, _)| driver.phase.floor() as usize).min().unwrap();
        let last = snapshots.iter().map(|(_, driver, _)| driver.phase.ceil() as usize).max().unwrap();
        let window = branch_window(&stations, ribbon.road.len() - 1, first, last)
            .ok_or("measured entries do not fit a common linked window")?;
        let exit = stations.partition_point(|&station| station < window.to).min(stations.len() - 1);
        if request.entries.iter().any(|input| input.next_gate > exit) || exit + 1 >= stations.len() {
            return Err("paired window needs a following scoring gate after its exit".into());
        }
        let following = exit + 1;
        let settings = serde_json::to_vec(&json!({"geometry": {"road": ribbon.road, "wheels": ribbon.wheels},
            "gates": route.gates, "shift_model": route.shift_model, "max_ticks": route.max_ticks,
            "wheel_streams": [snapshots[0].2.rng], "finish_index": ribbon.road.len() - 1}))?;
        let mut gpu = ColdGpu::open_bytes(encoded, &settings, image, true)?;
        let basis = observed_route(&route, request.entries[0].next_gate..following + 1);
        let donor = transplant_guide(&problem, &base, &protected, window);
        let breaks = problem.control_breaks(&base.track, window);
        let mut sources = Vec::new();
        for parent in [&base, &donor] {
            // Recompute the speed envelope and let each line's feedback set its own commands.
            let change = Problem::sample_perturbation(KNOTS - 2, 0.36, true, None);
            let seed = problem.apply_perturbation(parent, &[], window, &breaks, change);
            let trace = trace_route(self, &basis, &seed, &snapshots[0].2)?.trace
                .ok_or("missing feedback trace for paired control proposals")?;
            sources.push((parent, trace));
        }
        let mut pairs = Vec::new();
        let mut field = vec![base.clone()];
        for profile in 0..CONTROL_PROFILES {
            let sequence = profile * (KNOTS - 2);
            let proposals: Vec<_> = sources.iter().map(|(parent, trace)| {
                let change = Perturbation { tick_origin: request.entries[0].tick as usize,
                    ..Problem::sample_perturbation(sequence, 0.36, true, None) };
                problem.apply_perturbation(parent, trace, window, &breaks, change)
            }).collect();
            if proposals.iter().all(|p| valid_route_edits(&p.actions, (ribbon.road.len() - 1) as f32,
                route.shift_model.gear_count, route.max_ticks)) {
                pairs.push([field.len(), field.len() + 1]);
                field.extend(proposals);
            }
        }
        let actions = vec![PreviewAction::default(); field.len()];
        let mut entries = Vec::new();
        for (input, (packed, driver, release)) in request.entries.iter().zip(&snapshots) {
            let initial = release.state.as_ref().unwrap();
            let ranges = [input.next_gate..exit + 1, input.next_gate..following + 1, input.next_gate..stations.len()];
            let mut scopes = Vec::new();
            for range in ranges {
                let segment = observed_route(&route, range.clone());
                let profiles = field.iter().map(|p| (p.track.road.as_slice(), p.track.edges.as_slice(), p.actions.as_slice()));
                let (scores, _, timing) = gpu.screen_observed_profiles((&base.track.road, &base.track.edges), profiles,
                    packed, *driver, &actions, Some(range.clone()), route.steering_transition, false, None)?;
                let mut results = Vec::new();
                let confirmed = confirm_field(self, &segment, &field, release)?;
                for (id, (cpu, gpu)) in confirmed.iter().zip(scores).enumerate() {
                    let outcome = gpu.outcome;
                    let elapsed = (outcome.gates as usize == segment.gates.len() && outcome.off_asphalt == 0
                        && outcome.time_s.is_finite() && outcome.time_s >= 0.).then_some(outcome.time_s);
                    results.push(json!({"id": id, "rust": passage(cpu, initial),
                        "cuda": {"gates": outcome.gates, "ticks": outcome.tick, "first_off_asphalt": outcome.off_asphalt,
                            "elapsed_s": elapsed, "wheel_minimum_m": gpu.wheel_minimum_m}}));
                }
                scopes.push(json!({"through_gate": range.end - 1, "timing": timing, "results": results}));
            }
            entries.push(json!({"id": input.id, "tick": input.tick, "driver": driver, "input": packed, "scopes": scopes}));
        }
        let policies: Vec<_> = field.iter().enumerate().map(|(id, policy)| json!({"id": id,
            "road": policy.track.road, "edges": policy.track.edges, "actions": policy.actions})).collect();
        Ok(json!({"window": [window.from, window.to], "exit_gate": exit, "following_gate": following, "pairs": pairs,
            "geometry_differs": !joint_shape::same_policy(&base, &donor), "entries": entries, "policies": policies}))
    }
}

#[test]
fn paired_window_leaves_the_measured_entries_before_its_first_edit() {
    let gates: Vec<_> = (1..=12).map(|i| i * 30).collect();
    let window = branch_window(&gates, 400, 60, 67).unwrap();
    assert_eq!(window.from, 67);
    assert!(window.to > gates[3]);
}
