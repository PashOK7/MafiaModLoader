//! Offline comparison of a verified portfolio and a fresh search on the same observation.
use super::*;
use std::thread;

const TRIALS: usize = 32;
const RETAIN: usize = 3;
const GUARD_TICKS: usize = 16;
// Diagnostic validity window. Every admitted branch is still replayed on the observed state.
const VELOCITY_WINDOW: f32 = 1.25;
const YAW_WINDOW: f32 = 0.15;

#[derive(Clone, Copy)]
struct Stamp { tick: usize, scene: u64 }

impl Stamp {
    fn rejection(self, demand: Self) -> Option<&'static str> {
        if self.scene != demand.scene { return Some("scene_changed"); }
        match demand.tick.checked_sub(self.tick) {
            None => Some("future_result"),
            Some(age) if age > 1 => Some("expired"),
            _ => None,
        }
    }
}

struct Bank<'a> {
    measured: &'a PolicyCheckpoint,
    stamp: Stamp,
    policies: Vec<Policy>,
}

impl Bank<'_> {
    fn rejection(&self, demand: Stamp, observed: &PolicyCheckpoint) -> Option<&'static str> {
        if let Some(reason) = self.stamp.rejection(demand) { return Some(reason); }
        let difference = sub(observed.state.velocity, self.measured.state.velocity);
        let speed_delta = difference.into_iter().map(|v| v * v).sum::<f32>().sqrt();
        let yaw_delta = (observed.state.angular[1] - self.measured.state.angular[1]).abs();
        if observed.gates != self.measured.gates || observed.state.position != self.measured.state.position
            || !speed_delta.is_finite() || !yaw_delta.is_finite() || speed_delta > VELOCITY_WINDOW || yaw_delta > YAW_WINDOW
        {
            return Some("entry_outside_window");
        }
        None
    }
}

struct Qualified {
    id: usize,
    time: f64,
    clearance: f32,
    exit: [f32; 2],
    speed: f32,
    first: [f32; 3],
    trace: Vec<RouteTrace>,
}

fn project(
    scene: &Scene, route: &WholeRoute, policy: &Policy, observed: &PolicyCheckpoint,
) -> SearchResult<RouteEvaluation> {
    let rows = scene.evaluate_policy_replay(route, std::slice::from_ref(&policy.actions), &[None], Some(0),
        None, None, Some(&policy.track), PolicyReplay::Observed(observed))?;
    Ok(rows.into_iter().next().ok_or("missing observed rollout")?)
}

fn pavement_margin(result: &RouteEvaluation) -> Option<f32> {
    let margin = result.wheel_minimum_m?.into_iter().fold(f32::INFINITY, f32::min);
    (result.first_off_asphalt.is_none() && margin.is_finite() && margin > 0.).then_some(margin)
}

fn guard(scene: &Scene, route: &WholeRoute, policies: &[Policy], observed: &PolicyCheckpoint)
    -> SearchResult<Option<(usize, usize, f32)>>
{
    let mut prefix = route.clone();
    prefix.max_ticks = prefix.max_ticks.min(observed.tick + GUARD_TICKS);
    for (id, policy) in policies.iter().enumerate() {
        let result = project(scene, &prefix, policy, observed)?;
        if (result.tick == prefix.max_ticks || result.time_s.is_some()) && let Some(clearance) = pavement_margin(&result) {
            return Ok(Some((id, result.tick - observed.tick, clearance)));
        }
    }
    Ok(None)
}

fn exact(
    scene: &Scene, route: &WholeRoute, policies: &[Policy], observed: &PolicyCheckpoint,
) -> SearchResult<Vec<Qualified>> {
    if policies.is_empty() { return Ok(Vec::new()); }
    let threads = thread::available_parallelism().map_or(1, usize::from);
    let size = policies.len().div_ceil(threads);
    let mut ranked = thread::scope(|scope| {
        let jobs: Vec<_> = policies.chunks(size).enumerate().map(|(block, policies)| {
            scope.spawn(move || -> Result<Vec<Qualified>, String> {
                let mut valid = Vec::new();
                for (i, policy) in policies.iter().enumerate() {
                    let result = project(scene, route, policy, observed).map_err(|error| error.to_string())?;
                    let Some(time) = result.time_s else { continue; };
                    let Some(clearance) = pavement_margin(&result) else { continue; };
                    if result.gates_crossed != route.gates.len() { continue; }
                    let trace = result.trace.unwrap_or_default();
                    let (Some(first), Some(exit)) = (trace.first(), trace.last()) else { continue; };
                    valid.push(Qualified { id: block * size + i, time: time - observed.tick as f64 * STEP,
                        clearance, exit: exit.position, speed: exit.speed, first: [first.steer_command,
                        first.gas_command, first.brake_command], trace });
                }
                Ok(valid)
            })
        }).collect();
        let mut valid = Vec::new();
        for job in jobs {
            valid.extend(job.join().map_err(|_| "observed rollout worker panicked".to_owned())??);
        }
        Ok::<_, String>(valid)
    })?;
    ranked.sort_by(|a, b| a.time.total_cmp(&b.time).then(b.clearance.total_cmp(&a.clearance)).then(a.id.cmp(&b.id)));
    Ok(ranked)
}

fn perturb(observed: &PolicyCheckpoint, lateral: f32, yaw: f32, speed_scale: f32) -> PolicyCheckpoint {
    let mut sample = observed.clone();
    let state = &mut sample.state;
    state.velocity = add(scale(state.velocity, speed_scale), scale(state.axes[0], lateral));
    state.speed = state.velocity.into_iter().map(|v| v * v).sum::<f32>().sqrt();
    state.angular[1] += yaw;
    sample
}

struct Search<'a> {
    fixture: &'a Fixture<'a>,
    parent: &'a Policy,
    decoder: ProposalDecoder<TRIALS>,
    window: Window,
}

impl Search<'_> {
    fn proposals(&mut self, scene: &Scene, observed: &PolicyCheckpoint, sequence: usize) -> SearchResult<Vec<Policy>> {
        let problem = &self.fixture.problem;
        let trace = project(scene, &self.fixture.route, self.parent, observed)?.trace.unwrap_or_default();
        let breaks = problem.control_breaks(&self.parent.track, self.window);
        self.decoder.update_weights(&basis(problem, &breaks, &trace))?;
        let ([guide, brake], _) = self.decoder.decode(sequence, true)?;
        Ok(guide.into_iter().zip(brake).enumerate().map(|(i, (row, brake))| {
            problem.apply_perturbation(self.parent, &trace, self.window, &breaks, perturbation(row, brake, sequence + i, observed.tick))
        }).collect())
    }

    fn report(&self, policies: &[Policy], ranked: &[Qualified], latency: f64) -> Value {
        let winner = ranked.first().map(|row| json!({"remaining_s": row.time, "clearance_m": row.clearance,
            "exit_xz": row.exit, "exit_kmh": row.speed * 3.6, "first_steer_gas_brake_in_model": row.first,
            "straight_motion": straight_motion(&self.fixture.problem, &policies[row.id].track, &row.trace)}));
        json!({"trials": policies.len(), "legal": ranked.len(), "elapsed_ms": latency * 1000.,
            "within_one_tick": winner.is_some() && latency <= STEP, "winner": winner})
    }
}

impl Fixture<'_> {
    pub(super) fn compare_continuations(&self, scene: &Scene, gpu: &mut ColdGpu, image: &Path,
        stations: &[usize]) -> SearchResult<Value>
    {
        let mut work = Work::default();
        let seeds = self.problem.seeds();
        let order = rank(&screen(gpu, &seeds, &self.route.gates, self.start, &mut work)?, false);
        let &(id, _) = order.first().ok_or("no asphalt-valid surveyed anchor through the evaluation gate")?;
        let parent = &seeds[id];
        let mut snapshots = Vec::new();
        scene.evaluate_policy_replay(&self.route, std::slice::from_ref(&parent.actions), &[None], None,
            Some(self.release), None, Some(&parent.track), PolicyReplay::Capture(&mut snapshots))?;
        let after = self.start.map_or(0, |gate| stations[gate]);
        let target = after + (self.window.to - after) / 2;
        let observed = snapshots.iter().find(|state| state.phase >= target as f32
            && self.start.is_none_or(|gate| state.gates > gate)).ok_or("missing observation after the target gate")?;
        let from = (observed.phase.ceil() as usize).saturating_add(1);
        if from + 12 > self.window.to { return Err("observation leaves insufficient distance to replan".into()); }
        let decoder = ProposalDecoder::<TRIALS>::load(image, &[[[0.; 16]; 16]; 2])?;
        let mut search = Search { fixture: self, parent, decoder, window: Window { from, ..self.window } };
        let begin = Instant::now();
        let mut proposals = search.proposals(scene, observed, 0)?;
        proposals.push(parent.clone());
        let ranked = exact(scene, &self.route, &proposals, observed)?;
        let mut portfolio = Vec::<&Qualified>::new();
        for candidate in &ranked {
            if portfolio.iter().all(|other| {
                (other.exit[0] - candidate.exit[0]).hypot(other.exit[1] - candidate.exit[1]) >= 0.3
                    || (other.speed - candidate.speed).abs() >= 0.5
            }) {
                portfolio.push(candidate);
                if portfolio.len() == RETAIN { break; }
            }
        }
        for candidate in &ranked {
            if portfolio.len() == RETAIN { break; }
            if !portfolio.iter().any(|other| other.id == candidate.id) { portfolio.push(candidate); }
        }
        let exit_catalog: Vec<_> = portfolio.iter().map(|row| json!({
            "id": row.id, "clearance_m": row.clearance, "exit_xz": row.exit, "exit_kmh": row.speed * 3.6
        })).collect();
        let stamp = Stamp { tick: observed.tick, scene: 1 };
        let bank = Bank { measured: observed, stamp, policies: portfolio.iter().map(|row| proposals[row.id].clone()).collect() };
        let prepare_ms = begin.elapsed().as_secs_f64() * 1000.;
        let mut cases = Vec::new();
        for (index, (name, lateral, yaw, speed_scale, scene_version, offset)) in [
            ("nominal", 0., 0., 1., 1, 0),
            ("lateral_left", -0.75, -0.08, 1., 1, 0),
            ("lateral_right", 0.75, 0.08, 1., 1, 0),
            ("combined_disturbance", -0.85, -0.12, 0.98, 1, 0),
            ("speed_loss", 0., 0., 0.85, 1, 0),
            ("expired_result", 0., 0., 1., 1, 2),
            ("scene_changed", 0., 0., 1., 2, 0),
            ("future_result", 0., 0., 1., 1, -1),
        ].into_iter().enumerate() {
            let sample = perturb(observed, lateral, yaw, speed_scale);
            let tag = Stamp { tick: observed.tick.checked_add_signed(offset).ok_or("invalid observation tick")?, scene: scene_version };
            let begin = Instant::now();
            let rejection = bank.rejection(tag, &sample);
            let checked = if rejection.is_some() { None } else { guard(scene, &self.route, &bank.policies, &sample)? };
            let guard_s = begin.elapsed().as_secs_f64();
            let begin = Instant::now();
            let reuse = if rejection.is_some() { Vec::new() } else { exact(scene, &self.route, &bank.policies, &sample)? };
            let reuse_s = begin.elapsed().as_secs_f64();
            let begin = Instant::now();
            let mut new = search.proposals(scene, &sample, TRIALS * (index + 1))?;
            new[0] = parent.clone();
            let fresh = exact(scene, &self.route, &new, &sample)?;
            let fresh_s = begin.elapsed().as_secs_f64();
            let choose_reuse = reuse.first().is_some() && reuse_s <= STEP
                && (fresh.first().is_none() || fresh_s > STEP || reuse_s <= fresh_s);
            let guard_report = checked.map(|(id, ticks, clearance)| {
                let full = reuse.iter().find(|row| row.id == id);
                json!({"id": id, "ticks": ticks, "clearance_m": clearance, "elapsed_ms": guard_s * 1000.,
                    "within_one_tick": guard_s <= STEP, "reaches_eval_gate": full.is_some(),
                    "full_remaining_s": full.map(|row| row.time), "first_steer_gas_brake_in_model": full.map(|row| row.first),
                    "covers_fresh_search_latency": fresh.first().is_some() && fresh_s <= ticks as f64 * STEP})
            });
            cases.push(json!({"case": name, "lateral_impulse_m_s": lateral, "yaw_impulse_rad_s": yaw,
                "speed_scale": speed_scale, "request_scene_version": tag.scene, "request_tick": tag.tick,
                "cache_rejection": rejection, "prefix_guard": guard_report,
                "reuse": search.report(if rejection.is_none() { &bank.policies } else { &[] }, &reuse, reuse_s),
                "fresh": search.report(&new, &fresh, fresh_s), "first_within_tick": if choose_reuse { Some("reuse") }
                else if fresh.first().is_some() && fresh_s <= STEP { Some("fresh") } else { None }}));
        }
        Ok(json!({"anchor_id": id, "observation_tick": observed.tick, "scene_version": stamp.scene,
            "observation_gates": observed.gates, "observation_speed_kmh": observed.state.speed * 3.6,
            "replan_station": from, "edit_end_station": self.window.to, "eval_gate": self.window.gates,
            "portfolio_build_ms": prepare_ms, "portfolio": exit_catalog, "initial_legal": ranked.len(),
            "initial_trials": proposals.len(), "initial_gpu_work": work, "cases": cases}))
    }
}

#[test]
fn stamped_results_expire_and_reject_a_different_scene() {
    let result = Stamp { tick: 40, scene: 7 };
    assert_eq!(result.rejection(Stamp { tick: 39, scene: 7 }), Some("future_result"));
    assert_eq!(result.rejection(Stamp { tick: 40, scene: 8 }), Some("scene_changed"));
    assert_eq!(result.rejection(Stamp { tick: 41, scene: 7 }), None);
    assert_eq!(result.rejection(Stamp { tick: 42, scene: 7 }), Some("expired"));
}
