use super::*;
use super::flying_search::lap_time;
use crate::cuda_road::resident::{ColdGpu, TickBrakeOutcome};
use std::path::Path;

const MAX_WINDOW_TICKS: usize = 512;
const LINK_TICKS: usize = 64;

#[derive(Serialize)]
pub struct TickBrakeReport {
    pub schedule: Option<TickBrake>,
    pub selected_s: f64,
    #[serde(skip_serializing)]
    pub actions: Vec<RouteEdit>,
    baseline_s: f64,
    gpu_s: f64,
    first_tick: usize,
    ticks: usize,
    candidates: usize,
    strides: Vec<usize>,
    polished_s: f64,
    thermal_rounds: Vec<ThermalRound>,
    exit_search: Vec<ExitRound>,
    changed_ticks: usize,
    elapsed_s: f64,
}

#[derive(Serialize)]
struct ThermalRound {
    temperature_s: f64,
    candidates: usize,
    explorer_s: f64,
    best_s: f64,
    accepted_slower: bool,
}

#[derive(Serialize)]
struct ExitRound {
    candidates: usize,
    qualified: usize,
    before_s: f64,
    best_s: f64,
}

fn exit_actions(base: &[RouteEdit], first: f32, last: f32, gas: f32, trim: f32) -> Vec<RouteEdit> {
    let mut patches = Vec::new();
    let mut cursor = first;
    let free = |lo, hi| RouteEdit(lo, hi, gas, 0., false, trim, 0., 0., None, None);
    for &edit in base {
        let lo = first.max(edit.0);
        let hi = last.min(edit.1);
        if hi <= lo { continue; }
        if cursor < lo { patches.push(free(cursor, lo)); }
        let mut changed = edit;
        changed.0 = lo;
        changed.1 = hi;
        changed.2 = gas;
        changed.3 = 0.;
        changed.5 = (edit.5 + trim).clamp(-1., 1.);
        patches.push(changed);
        cursor = hi;
    }
    if cursor < last { patches.push(free(cursor, last)); }
    overlay_route(base, &patches)
}

fn exit_trials(trace: &[RouteTrace], base: &[RouteEdit], brake: &TickBrake)
    -> (Vec<Vec<RouteEdit>>, Vec<f32>) {
    let mut actions = vec![base.to_vec()];
    let mut pressures = brake.pressures.clone();
    let Some(remaining) = trace.get(brake.first_tick..) else {
        return (actions, pressures);
    };
    let window = &remaining[..remaining.len().min(brake.pressures.len())];
    let Some(last_brake) = brake.pressures[..window.len()].iter().rposition(|&pressure| pressure > 0.05) else {
        return (actions, pressures);
    };
    let last = window.last().unwrap().command_phase;
    for advance in [0, 6, 12, 20, 32, 48, 64, 80] {
        let Some(index) = last_brake.checked_sub(advance) else { continue; };
        let first = window[index].command_phase;
        if last <= first { continue; }
        for retain in [0., 0.50, 1.] {
            for gas in [0.35, 0.70, 1.] {
                for trim in [0., -0.025, 0.025, -0.055, 0.055] {
                    actions.push(exit_actions(base, first, last, gas, trim));
                    pressures.extend(brake.pressures.iter().enumerate().map(|(tick, &pressure)| {
                        let blend = (tick.saturating_sub(index) as f32 / 10.).min(1.);
                        pressure * (1. - blend * (1. - retain))
                    }));
                }
            }
        }
    }
    (actions, pressures)
}

fn random_unit(state: &mut u64) -> f64 {
    *state ^= *state >> 12;
    *state ^= *state << 25;
    *state ^= *state >> 27;
    (state.wrapping_mul(0x2545_f491_4f6c_dd1d) >> 11) as f64 / (1u64 << 53) as f64
}

fn thermal_accept(delta_s: f64, temperature_s: f64, draw: f64) -> bool {
    delta_s <= 0. || temperature_s > 0. && draw < (-delta_s / temperature_s).exp()
}

fn thermal_trials(trials: &mut Vec<f32>, base: &[f32], spread: f32, rng: &mut u64) {
    for member in 0..80 {
        let first = trials.len();
        trials.extend_from_slice(base);
        let values = &mut trials[first..];
        let radius = (3. + f64::from(spread) * (30. + 100. * random_unit(rng))).round() as usize;
        let centre = (random_unit(rng) * base.len() as f64) as usize;
        let other = (random_unit(rng) * base.len() as f64) as usize;
        let amplitude = spread * (0.35 + 0.65 * random_unit(rng) as f32)
            * if member % 2 == 0 { 1. } else { -1. };
        let bump_count = 1 + usize::from(member % 3 == 2);
        for (point, sign) in [(centre, 1.), (other, -1.)].into_iter().take(bump_count) {
            let lo = point.saturating_sub(radius);
            let hi = (point + radius + 1).min(base.len());
            for (i, pressure) in values.iter_mut().enumerate().take(hi).skip(lo) {
                let distance = i.abs_diff(point) as f32 / radius as f32;
                let taper = (1. - distance * distance).powi(2);
                *pressure = (*pressure + sign * amplitude * taper).clamp(0., 1.);
            }
        }
    }
}

fn qualified_time(row: &TickBrakeOutcome) -> Option<f64> {
    let finish = row.outcome.time_s;
    (row.outcome.off_asphalt == 0 && row.split_s > 0. && finish.is_finite() && finish > row.split_s)
        .then_some(finish - row.split_s)
}

fn brake_window(pressures: &[f32], scored_from: usize) -> Option<std::ops::Range<usize>> {
    let mut runs = Vec::new();
    let mut start = None;
    for (tick, pressure) in pressures.iter().copied().enumerate().skip(scored_from)
        .chain(std::iter::once((pressures.len(), 0.))) {
        if pressure > 0.03 {
            start.get_or_insert(tick);
        } else if let Some(first) = start.take() {
            runs.push(first..tick);
        }
    }
    let strongest = runs.iter().max_by_key(|range| range.len()).filter(|range| range.len() >= 10)?;
    let mut first = strongest.start;
    let mut end = strongest.end.min(first + MAX_WINDOW_TICKS);
    for range in &runs {
        if range.start < first && range.end + LINK_TICKS >= first && end - range.start <= MAX_WINDOW_TICKS {
            first = range.start;
        }
        if range.start >= first && range.start <= end + LINK_TICKS && range.end - first <= MAX_WINDOW_TICKS {
            end = end.max(range.end);
        }
    }
    let first = first.saturating_sub(4).max(scored_from);
    Some(first..(end + 4).min(pressures.len()).min(first + MAX_WINDOW_TICKS))
}

fn trial_pressures(base: &[f32], stride: usize, step: f32, combined: Option<&[f32]>) -> Vec<f32> {
    let mut trials = base.to_vec();
    if let Some(combined) = combined { trials.extend_from_slice(combined); }
    for first in (0..base.len()).step_by(stride) {
        for delta in [-step, step] {
            let start = trials.len();
            trials.extend_from_slice(base);
            for pressure in &mut trials[start + first..start + (first + stride).min(base.len())] {
                *pressure = (*pressure + delta).clamp(0., 1.);
            }
        }
    }
    trials
}

impl Scene {
    pub fn search_tick_brake(&self, encoded: &[u8], mut route: WholeRoute, start: usize,
                             budget_s: u64, image: &Path) -> Result<TickBrakeReport, Box<dyn std::error::Error>> {
        if !self.asphalt_only || route.plans.len() != 1 || start >= route.gates.len().saturating_sub(1)
            || !(5..=900).contains(&budget_s) {
            return Err("tick-brake search needs one qualified asphalt plan, ordered gates and a 5–900 s budget".into());
        }
        let track = self.track.as_ref().ok_or("tick-brake search needs a road")?;
        let allowed_materials = self.road_material_mask.unwrap_or(1 << 1);
        let began = Instant::now();
        let deadline = began + Duration::from_secs(budget_s);
        route.trace_policy = Some(0);
        let baseline = self.evaluate_route_from_start(route.clone())?.remove(0);
        let baseline_s = lap_time(&baseline, &route.gates, start, self.initial.position)
            .ok_or("the reference did not complete an asphalt-only sector")?;
        let reference = route.tick_brake.clone();
        let mut schedule = if let Some(schedule) = reference.clone() {
            schedule
        } else {
            let trace = baseline.trace.as_ref().ok_or("missing brake trace")?;
            let pressures: Vec<_> = trace.iter().map(|row| row.brake_command).collect();
            let scored_from = ((baseline.time_s.unwrap() - baseline_s) / STEP).ceil() as usize;
            let window = brake_window(&pressures, scored_from).ok_or("no sustained brake application after the timing gate")?;
            TickBrake { first_tick: window.start, pressures: pressures[window].to_vec() }
        };
        let initial = schedule.pressures.clone();
        let length = initial.len();
        let args = (u32::try_from(schedule.first_tick)?, u32::try_from(length)?, u32::try_from(start + 1)?);
        let request = serde_json::to_vec(&serde_json::json!({
            "geometry": {"road": track.road, "wheels": track.wheels},
            "gates": route.gates, "shift_model": route.shift_model, "max_ticks": route.max_ticks,
            "wheel_streams": [self.state().roughness.rng], "finish_index": track.finish_index,
        }))?;
        let mut gpu = ColdGpu::open_bytes(encoded, &request, image, true)?;
        let launch = route.launches.first().copied().flatten();
        gpu.prepare_tick_brake(&track.road, &track.edges, &route.plans[0], &launch)?;
        let joint_exit = gpu.has_joint_tick_brake();
        let refine_until = if joint_exit {
            began + Duration::from_secs_f64(0.75 * budget_s as f64)
        } else {
            deadline
        };
        let mut actions = route.plans[0].clone();
        let mut selected_s = baseline_s;
        let mut gpu_s = baseline_s;
        let mut candidates = 0;
        let mut strides = Vec::new();
        let mut combined: Option<Vec<f32>> = None;
        let mut selected = reference;
        let evaluate = |route: &mut WholeRoute, schedule: &TickBrake| -> Result<Option<f64>, &'static str> {
            route.tick_brake = Some(schedule.clone());
            let row = self.evaluate_route_from_start(route.clone())?.remove(0);
            Ok(lap_time(&row, &route.gates, start, self.initial.position))
        };
        for (stride, step) in [(8, 0.04), (4, 0.035), (2, 0.025), (1, 0.02), (1, 0.01)] {
            if Instant::now() >= refine_until { break; }
            let before = schedule.pressures.clone();
            let trials = trial_pressures(&before, stride, step, combined.as_deref());
            let coordinate_start = 1 + usize::from(combined.is_some());
            let rows = gpu.screen_tick_brake(&trials, args.0, args.1, args.2, allowed_materials)?;
            candidates += rows.len();
            strides.push(stride);
            let incumbent_gpu = qualified_time(&rows[0]).ok_or("the tick-brake reference diverged on CUDA")?;
            if (incumbent_gpu - selected_s).abs() > 0.025 {
                return Err(format!("tick-brake reference differs between CPU and CUDA: {selected_s:.6} versus {incumbent_gpu:.6} s").into());
            }
            gpu_s = incumbent_gpu;
            let mut ranked: Vec<_> = rows.iter().enumerate().skip(1)
                .filter_map(|(index, row)| qualified_time(row).map(|time| (index, time)))
                .filter(|&(_, time)| time < incumbent_gpu - 0.000_01).collect();
            ranked.sort_unstable_by(|a, b| a.1.total_cmp(&b.1).then(a.0.cmp(&b.0)));
            for &(index, time) in ranked.iter().take(6) {
                schedule.pressures.copy_from_slice(&trials[index * length..(index + 1) * length]);
                if let Some(cpu) = evaluate(&mut route, &schedule)?
                    && (cpu - time).abs() <= 0.025 && cpu < selected_s - 0.000_01 {
                    selected_s = cpu;
                    gpu_s = time;
                    selected = Some(schedule.clone());
                    break;
                }
                schedule.pressures.copy_from_slice(&before);
            }
            let mut joined = schedule.pressures.clone();
            let mut applied = vec![false; length.div_ceil(stride)];
            for &(index, _) in ranked.iter().filter(|(index, _)| *index >= coordinate_start).take(16) {
                let group = (index - coordinate_start) / 2;
                if std::mem::replace(&mut applied[group], true) { continue; }
                let first = group * stride;
                let end = (first + stride).min(length);
                joined[first..end].copy_from_slice(&trials[index * length + first..index * length + end]);
            }
            combined = (joined != schedule.pressures).then_some(joined);
            eprintln!("Tick brake stride {stride}: {} candidates, best {selected_s:.6} s", rows.len());
        }
        let polished_s = selected_s;
        let mut champion = selected.as_ref().map_or_else(|| initial.clone(), |best| best.pressures.clone());
        let mut explorer = champion.clone();
        let mut explorer_s = selected_s;
        let mut thermal_rounds = Vec::new();
        let mut rng = 0x473c_ee50_db21_174b ^ (schedule.first_tick as u64);
        for round in 0..14 {
            if Instant::now() >= refine_until { break; }
            let cooling = 0.81_f64.powi(round);
            let temperature_s = (polished_s * 0.0035).clamp(0.008, 0.075) * cooling;
            let spread = (0.018 + 0.145 * cooling) as f32;
            let mut trials = Vec::with_capacity(160 * length);
            thermal_trials(&mut trials, &explorer, spread, &mut rng);
            let explorer_count = trials.len() / length;
            thermal_trials(&mut trials, &champion, spread, &mut rng);
            let rows = gpu.screen_tick_brake(&trials, args.0, args.1, args.2, allowed_materials)?;
            candidates += rows.len();
            let mut ranked: Vec<_> = rows.iter().enumerate()
                .filter_map(|(id, row)| qualified_time(row).map(|time| (id, time))).collect();
            ranked.sort_unstable_by(|a, b| a.1.total_cmp(&b.1).then(a.0.cmp(&b.0)));
            let mut accepted_slower = false;
            for &(id, time) in ranked.iter().take_while(|row| row.1 < selected_s - 0.000_01).take(5) {
                schedule.pressures.copy_from_slice(&trials[id * length..(id + 1) * length]);
                if let Some(cpu) = evaluate(&mut route, &schedule)?
                    && (cpu - time).abs() <= 0.025 && cpu < selected_s - 0.000_01 {
                    selected_s = cpu;
                    gpu_s = time;
                    champion.clone_from(&schedule.pressures);
                    selected = Some(schedule.clone());
                    break;
                }
            }
            let proposals: Vec<_> = ranked.iter().copied().filter(|&(id, time)| {
                id < explorer_count && time < explorer_s + 4. * temperature_s
                    && &trials[id * length..(id + 1) * length] != explorer.as_slice()
            }).take(24).collect();
            let proposal = (random_unit(&mut rng) * proposals.len() as f64) as usize;
            let acceptance_draw = random_unit(&mut rng);
            if let Some(&(id, time)) = proposals.get(proposal) {
                schedule.pressures.copy_from_slice(&trials[id * length..(id + 1) * length]);
                if let Some(cpu) = evaluate(&mut route, &schedule)?
                    && (cpu - time).abs() <= 0.025
                    && thermal_accept(cpu - explorer_s, temperature_s, acceptance_draw) {
                    accepted_slower = cpu > explorer_s + 0.000_01;
                    explorer_s = cpu;
                    explorer.clone_from(&schedule.pressures);
                    if cpu < selected_s - 0.000_01 {
                        selected_s = cpu;
                        gpu_s = time;
                        champion.clone_from(&schedule.pressures);
                        selected = Some(schedule.clone());
                    }
                }
            }
            thermal_rounds.push(ThermalRound { temperature_s, candidates: rows.len(), explorer_s,
                best_s: selected_s, accepted_slower });
            eprintln!("Brake temperature {:.4} s: explorer {explorer_s:.6} s, best {selected_s:.6} s", temperature_s);
        }
        let mut exit_search = Vec::new();
        let trace_schedule = TickBrake { first_tick: schedule.first_tick, pressures: initial.clone() };
        for _ in 0..3 {
            if Instant::now() >= deadline || !joint_exit { break; }
            let anchor = selected.as_ref().unwrap_or(&trace_schedule);
            route.tick_brake = Some(anchor.clone());
            route.plans[0].clone_from(&actions);
            let replay = self.evaluate_route_from_start(route.clone())?.remove(0);
            let trace = replay.trace.as_ref().ok_or("missing exit trace")?;
            let (plans, pressures) = exit_trials(trace, &actions, anchor);
            if plans.len() <= 1 { break; }
            gpu.prepare_tick_brake_profiles(&track.road, &track.edges, plans.iter().map(Vec::as_slice), &launch)?;
            let rows = gpu.screen_tick_brake(&pressures, args.0, args.1, args.2, allowed_materials)?;
            let before_s = selected_s;
            let incumbent_gpu = qualified_time(&rows[0]).ok_or("the exit reference diverged on CUDA")?;
            if (incumbent_gpu - before_s).abs() > 0.025 {
                return Err(format!("joint exit reference differs between CPU and CUDA: {before_s:.6} versus {incumbent_gpu:.6} s").into());
            }
            candidates += rows.len();
            let mut ranked: Vec<_> = rows.iter().enumerate().skip(1)
                .filter_map(|(id, row)| qualified_time(row).map(|time| (id, time))).collect();
            ranked.sort_unstable_by(|a, b| a.1.total_cmp(&b.1).then(a.0.cmp(&b.0)));
            for &(id, time) in ranked.iter().take_while(|row| row.1 < incumbent_gpu - 0.000_01).take(8) {
                route.plans[0].clone_from(&plans[id]);
                schedule.pressures.copy_from_slice(&pressures[id * length..(id + 1) * length]);
                if let Some(cpu) = evaluate(&mut route, &schedule)?
                    && (cpu - time).abs() <= 0.025 && cpu < selected_s - 0.000_01 {
                    selected_s = cpu;
                    gpu_s = time;
                    actions.clone_from(&plans[id]);
                    selected = Some(schedule.clone());
                    break;
                }
            }
            exit_search.push(ExitRound { candidates: rows.len() - 1, qualified: ranked.len(),
                before_s, best_s: selected_s });
            eprintln!("Joint exit: {} qualified, {before_s:.6} to {selected_s:.6} s", ranked.len());
            if selected_s == before_s { break; }
        }
        let changed_ticks = selected.as_ref().map_or(0, |result| result.pressures.iter().zip(&initial)
            .filter(|(a, b)| a != b).count());
        Ok(TickBrakeReport { schedule: selected, selected_s, actions, baseline_s, gpu_s,
            first_tick: args.0 as usize, ticks: length, candidates, strides, polished_s, thermal_rounds, exit_search, changed_ticks,
            elapsed_s: began.elapsed().as_secs_f64() })
    }
}

#[cfg(test)]
#[test]
fn exit_actions_preserve_other_controls_through_edits_and_gaps() {
    let old = RouteEdit(2., 5., 0., 0.3, true, 0.1, 0.4, 0.2, Some(GearRequest::Spatial(2)), None);
    let actions = exit_actions(&[old], 4., 6., 0.7, -0.02);
    assert_eq!(actions.len(), 3);
    assert_eq!((actions[0].0, actions[0].1, actions[0].2, actions[0].3), (2., 4., 0., 0.3));
    assert_eq!((actions[1].0, actions[1].1, actions[1].2, actions[1].6, actions[1].7), (4., 5., 0.7, 0.4, 0.2));
    assert!(actions[1].4 && matches!(actions[1].8, Some(GearRequest::Spatial(2))));
    assert_eq!((actions[2].0, actions[2].1, actions[2].2), (5., 6., 0.7));
}

#[cfg(test)]
#[test]
fn single_tick_pass_varies_every_tick_independently() {
    let pressures = [0.2, 0.3, 0.4];
    let trials = trial_pressures(&pressures, 1, 0.05, None);
    assert_eq!(trials.len(), 21);
    for (index, row) in trials.chunks_exact(3).skip(1).enumerate() {
        assert_eq!(row.iter().zip(pressures).enumerate().filter_map(|(i, (a, b))| (*a != b).then_some(i))
            .collect::<Vec<_>>(), [index / 2]);
    }
}

#[cfg(test)]
#[test]
fn warm_search_accepts_some_slower_moves_and_cold_search_rejects_them() {
    assert!(thermal_accept(0.01, 0.05, 0.7));
    assert!(!thermal_accept(0.01, 0.005, 0.7));
    assert!(!thermal_accept(0.01, 0., 0.));
    assert!(thermal_accept(-0.01, 0., 0.99));
}

#[cfg(test)]
#[test]
fn window_includes_linked_pulses_and_leaves_the_next_corner_out() {
    let mut pressures = [0.; 450];
    pressures[90..92].fill(0.22);
    pressures[121..260].fill(0.29);
    pressures[307..347].fill(0.20);
    pressures[425..449].fill(0.40);
    assert_eq!(brake_window(&pressures, 60), Some(86..351));
}
