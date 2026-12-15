use super::*;

#[derive(Clone, Serialize)]
pub(super) struct LineWindow {
    pub(super) start_m: f32,
    pub(super) end_m: f32,
    pub(super) offset_m: f32,
}

#[derive(Serialize)]
struct Baseline {
    profiles_tested: usize,
}

#[derive(Clone, Serialize)]
struct Entrant {
    road: Vec<[f32; 5]>,
    edges: Vec<[f32; 2]>,
    plan: Vec<RouteEdit>,
    launch: Option<Launch>,
    seed: usize,
    temperature: f32,
    distinct: bool,
    times_s: Vec<f64>,
    lead_m: f32,
    offset_scale: f32,
    #[serde(skip_serializing_if = "Option::is_none")]
    pedals: Option<RecoveryPedals>,
    #[serde(skip_serializing_if = "Option::is_none")]
    splice: Option<RecoverySplice>,
}

#[derive(Clone, Copy, Serialize)]
#[serde(rename_all = "snake_case")]
enum RecoveryPedals {
    Feedback,
    GasCap(f32),
}

#[derive(Clone, Copy, Serialize)]
struct RecoverySplice {
    cut_station: usize,
    suffix_line: bool,
    suffix_controls: bool,
}

#[derive(Serialize)]
pub struct LineField {
    baseline: Baseline,
    entrants: Vec<Entrant>,
    windows: Vec<LineWindow>,
    gpu_rollouts: usize,
    cpu_rollouts: usize,
    cpu_s: f64,
    gpu_s: f64,
    gpu_audit_mismatches: usize,
}

pub(super) fn clearance_windows(samples: impl IntoIterator<Item = (f32, [[f32; 2]; WHEELS])>,
                                distance: &[f32], target: f32) -> Vec<LineWindow> {
    let mut windows = [Vec::<LineWindow>::new(), Vec::new()];
    for (phase, clearance) in samples {
        let index = phase as usize;
        let at = distance[index] + phase.fract() * (distance[(index + 1).min(distance.len() - 1)] - distance[index]);
        for (side, windows) in windows.iter_mut().enumerate() {
            let margin = clearance.iter().map(|wheel| wheel[side]).fold(f32::INFINITY, f32::min);
            if margin >= target { continue; }
            let offset = if side == 0 { target - margin } else { margin - target };
            if let Some(last) = windows.last_mut().filter(|window| at <= window.end_m + 5.) {
                last.end_m = at;
                if offset.abs() > last.offset_m.abs() { last.offset_m = offset; }
            } else {
                windows.push(LineWindow { start_m: at, end_m: at, offset_m: offset });
            }
        }
    }
    windows.into_iter().flatten().collect()
}

pub(super) fn shape(distance: f32, start: f32, end: f32, lead: f32) -> f32 {
    let p = ((distance - start + lead) / lead).min((end + lead - distance) / lead).clamp(0., 1.);
    p * p * (3. - 2. * p)
}

fn cap_direct_gas(plan: &[RouteEdit], from: f32, to: f32, cap: f32) -> Vec<RouteEdit> {
    let mut result = Vec::with_capacity(plan.len() + 2);
    for &edit in plan {
        let start = edit.0.max(from);
        let end = edit.1.min(to);
        if start >= end || edit.2 <= cap {
            result.push(edit);
            continue;
        }
        let mut part = edit;
        if edit.0 < start {
            part.1 = start;
            result.push(part);
        }
        (part.0, part.1, part.2) = (start, end, cap);
        result.push(part);
        if end < edit.1 {
            part = edit;
            part.0 = end;
            result.push(part);
        }
    }
    result
}

impl Scene {
    pub fn recover_record_line(&mut self, scene_path: &str, input: &[u8], seed: &[u8],
                               samples: Vec<WheelMatch>, image: Option<&Path>, clearance_m: f32, joint: bool,
                               safe_prefix: Option<&[u8]>)
        -> Result<LineField, Box<dyn std::error::Error>>
    {
        if !clearance_m.is_finite() || clearance_m <= 0. {
            return Err("line recovery requires a positive wheel clearance target".into());
        }
        let _ = scene_path;
        #[cfg(not(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64")))]
        if image.is_some() { return Err("this build has no resident CUDA support".into()); }
        let ColdRoute { geometry, gates, split_limit, shift_model, max_ticks, wheel_streams, additional_releases, .. } =
            serde_json::from_slice(input)?;
        let policy: Policy = serde_json::from_slice(seed)?;
        let corridor = Corridor::from_survey(&geometry, self)?;
        let count = geometry.road.len();
        if count < 5 || policy.road.len() != count || policy.edges.len() != count
            || policy.road.iter().flatten().any(|value| !value.is_finite())
            || policy.edges.iter().any(|[left, right]| !left.is_finite() || !right.is_finite() || left >= right)
            || gates.is_empty() || wheel_streams.is_empty() || additional_releases.iter().any(|release| release.driver.is_some())
            || samples.iter().any(|row| !(0. ..count as f32).contains(&row.phase)
                || row.native_m.iter().flatten().any(|margin| !margin.is_finite()))
            || samples.windows(2).any(|rows| rows[0].phase > rows[1].phase) {
            return Err("line recovery needs a matching survey, seed and ordered wheel trace".into());
        }
        let mut distance = vec![0.];
        for rows in geometry.road.windows(2) {
            let segment = (rows[1][0] - rows[0][0]).hypot(rows[1][1] - rows[0][1]) as f32;
            distance.push(distance.last().unwrap() + segment);
        }
        let [x, z] = gates.last().unwrap().centre_xz;
        let from_finish = |row: &[f64; 5]| (row[0] - x).powi(2) + (row[1] - z).powi(2);
        let finish = geometry.road.iter().enumerate()
            .min_by(|a, b| from_finish(a.1).total_cmp(&from_finish(b.1))).unwrap().0;
        let windows = clearance_windows(samples.iter().map(|sample| (sample.phase, sample.native_m)), &distance, clearance_m);
        if windows.is_empty() { return Err("no native wheel clearance shortfall in the supplied trace".into()); }
        let base = Track { road: policy.road, edges: policy.edges, wheels: geometry.wheels.map(|row| row.map(|v| v as f32)),
            offset: 0., speed_offset: 0., shift_offset: 0., finish_index: Some(finish) };
        let route = WholeRoute { gates, split_limit, measure_wheel_clearance: true, max_ticks, shift_model,
            plans: vec![policy.plan.clone()], launches: vec![policy.launch], trace_policy: None,
            initial_pedal: 0., steering_transition: 0.75, tick_brake: None };
        let releases: Vec<_> = wheel_streams.into_iter().map(|rng| RouteRelease {
            rng, state: None, initial_pedal: 0., driver: None,
        }).chain(additional_releases).collect();
        self.road_index = RoadIndex::new(&self.triangles);
        let mut variants = vec![(8., 0.9, None), (12., 1.1, None), (18., 1.1, None),
            (8., 1.6, None), (12., 1.6, None), (18., 1.6, None), (12., 2.2, None),
            (18., 2.2, None), (24., 2.2, None), (12., 3., None)];
        if joint {
            for lead in [4., 8., 12., 20.] {
                for scale in [0.8, 1.6] {
                    variants.extend([RecoveryPedals::GasCap(0.96), RecoveryPedals::GasCap(0.88),
                        RecoveryPedals::GasCap(0.70), RecoveryPedals::Feedback]
                        .map(|pedals| (lead, scale, Some(pedals))));
                }
            }
        }
        let phase_at = |at| distance.partition_point(|&metre| metre < at).min(finish) as f32;
        let (mut trials, mut variants): (Vec<_>, Vec<_>) = variants.into_iter().filter_map(|(lead, scale, pedals)| {
            let mut track = base.clone();
            for (i, &at) in distance.iter().enumerate().take(finish).skip(1) {
                let shift: f32 = windows.iter().map(|window| {
                    scale * window.offset_m * shape(at, window.start_m, window.end_m, lead)
                }).sum();
                if shift != 0. { corridor.shift_station(&mut track, i, shift); }
            }
            if track.road.iter().zip(&base.road).all(|(new, old)| new[..2] == old[..2]) { return None; }
            let mut plan = policy.plan.clone();
            if let Some(pedals) = pedals {
                for window in &windows {
                    let from = phase_at(window.start_m - lead);
                    let to = phase_at(window.end_m + lead * 0.25);
                    if from >= to { continue; }
                    plan = match pedals {
                        RecoveryPedals::Feedback => cold_robust::controller_pedals(&plan, from, to),
                        RecoveryPedals::GasCap(cap) => cap_direct_gas(&plan, from, to, cap),
                    };
                }
            }
            Some(((track, plan), (lead, scale, pedals)))
        }).unzip();
        let mut splices = vec![None; trials.len()];
        if let Some(safe_prefix) = safe_prefix {
            let safe: Policy = serde_json::from_slice(safe_prefix)?;
            if safe.road.len() != count || safe.edges.len() != count
                || safe.road.iter().flatten().any(|value| !value.is_finite())
                || safe.edges.iter().any(|[left, right]| !left.is_finite() || !right.is_finite() || left >= right)
                || serde_json::to_vec(&safe.launch)? != serde_json::to_vec(&policy.launch)? {
                return Err("safe prefix must use the same survey dimensions and launch".into());
            }
            let last_shortfall = |target| samples.iter().rev().find(|row| {
                row.native_m.iter().flatten().any(|&margin| margin < target)
            }).map(|row| row.phase as usize);
            let after = last_shortfall(0.).or_else(|| last_shortfall(clearance_m)).unwrap_or(0);
            let cut = (after + 1..finish).find(|&i| {
                safe.road[i] == base.road[i] && safe.edges[i] == base.edges[i]
                    && safe.plan.iter().chain(&policy.plan).all(|row| !(row.0 < i as f32 && (i as f32) < row.1))
            }).ok_or("no shared station after the native shortfall for a safe prefix")?;
            let mut safe_track = base.clone();
            safe_track.road = safe.road;
            safe_track.edges = safe.edges;
            let mut mixed_track = safe_track.clone();
            mixed_track.road[cut..].copy_from_slice(&base.road[cut..]);
            mixed_track.edges[cut..].copy_from_slice(&base.edges[cut..]);
            let mixed_plan = safe.plan.iter().filter(|row| row.1 <= cut as f32)
                .chain(policy.plan.iter().filter(|row| row.0 >= cut as f32)).copied().collect::<Vec<_>>();
            for (suffix_line, suffix_controls) in [(true, false), (false, true), (true, true)] {
                let track = if suffix_line { &mixed_track } else { &safe_track };
                let plan = if suffix_controls { &mixed_plan } else { &safe.plan };
                trials.push((track.clone(), plan.clone()));
                variants.push((0., 0., None));
                splices.push(Some(RecoverySplice { cut_station: cut, suffix_line, suffix_controls }));
            }
        }
        let entrant = |seed: usize, track: &Track, plan: &[RouteEdit], times_s| {
            let (lead_m, offset_scale, pedals) = variants[seed];
            Entrant { road: track.road.clone(), edges: track.edges.clone(), plan: plan.to_vec(),
                launch: policy.launch, seed, temperature: 0., distinct: true, times_s, lead_m, offset_scale, pedals,
                splice: splices[seed] }
        };
        let ids: Vec<_> = (0..trials.len()).collect();
        let started = std::time::Instant::now();
        let (rows, cpu_rollouts) = replay(self, &route, &releases, &trials, policy.launch, &ids, None)?;
        let cpu_s = started.elapsed().as_secs_f64();
        let mut entrants = Vec::new();
        for (id, row) in rows.iter().enumerate() {
            if let Some(score) = completed(row).filter(|score| score.deficit(Some(clearance_m)) == 0.) {
                entrants.push(entrant(id, &trials[id].0, &trials[id].1, score.times));
            }
        }
        if entrants.is_empty() { return Err("no correction passed the model wheel clearance target".into()); }
        #[allow(unused_mut)]
        let (mut gpu_rollouts, mut gpu_s, mut gpu_audit_mismatches) = (0, 0., 0);
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        if let Some(path) = image {
            let mut gpu = ColdGpu::open_for_releases(scene_path, input, path, false)?;
            let profiles = trials.iter().map(|(track, plan)| (track.road.as_slice(), track.edges.as_slice(), plan.as_slice()));
            let gate = split_limit.map_or(0, |limit| limit.gate as u32);
            let started = std::time::Instant::now();
            let (gpu_rows, _) = gpu.screen_guarded_trials((&base.road, &base.edges), profiles, &policy.launch, gate)?;
            gpu_s = started.elapsed().as_secs_f64();
            if gpu_rows.len() != trials.len() * releases.len() { return Err("incomplete CUDA line recovery matrix".into()); }
            for (id, (cpu_releases, gpu_releases)) in rows.iter().zip(gpu_rows.chunks_exact(releases.len())).enumerate() {
                for (cpu, gpu) in cpu_releases.iter().zip(gpu_releases) {
                    let gpu_time = gpu.outcome.time_s;
                    let finished = gpu_time.is_finite() && gpu_time > 0.
                        && split_limit.is_none_or(|limit| !limit.enforce || gpu.split_s > 0.
                            && gpu.split_s < limit.max_s + GPU_AUDIT_TOLERANCE_S);
                    let differs = cpu.as_ref().map_or(finished, |score| !finished
                        || (score.time_s - gpu_time).abs() > GPU_AUDIT_TOLERANCE_S
                        || score.wheel_minimum_m.into_iter().zip(gpu.wheel_minimum_m)
                            .any(|(a, b)| (a - b).abs() > GPU_AUDIT_TOLERANCE_M));
                    if differs {
                        if !joint && entrants.iter().any(|entry| entry.seed == id) {
                            return Err("CPU and CUDA disagree on a line recovery candidate".into());
                        }
                        gpu_audit_mismatches += 1;
                    }
                }
            }
            gpu_rollouts = gpu_rows.len();
        }
        Ok(LineField { baseline: Baseline { profiles_tested: policy.profiles_tested },
                       entrants, windows, gpu_rollouts, cpu_rollouts, cpu_s, gpu_s, gpu_audit_mismatches })
    }
}

#[cfg(test)]
#[test]
fn line_recovery_moves_away_from_the_limiting_wheel_on_either_side() {
    let sample = |phase, left, right| WheelMatch {
        phase, native_m: [[left, right], [0.8, 0.8], [0.8, 0.8], [0.8, 0.8]], forecast_m: None,
    };
    let distances: Vec<_> = (0..10).map(|i| i as f32 * 2.).collect();
    let result = clearance_windows([sample(2., 0.5, -0.2), sample(3., 0.6, -0.1), sample(8., 0., 0.6)]
        .into_iter().map(|row| (row.phase, row.native_m)), &distances, 0.1);
    assert_eq!(result.len(), 2);
    assert_eq!((result[0].start_m, result[0].offset_m), (16., 0.1));
    assert_eq!((result[1].start_m, result[1].end_m, result[1].offset_m), (4., 6., -0.3));
    assert_eq!(shape(6., 4., 6., 2.), 1.);
    assert_eq!(shape(8., 4., 6., 2.), 0.);
}

#[cfg(test)]
#[test]
fn gas_cap_preserves_gear_and_brake() {
    let gear = Some(GearRequest::Timed { gear: 2, tick: 40 });
    let edit = RouteEdit(10., 20., 1., 0.15, false, 0., 0.3, 0.2, gear, None);
    let parts = cap_direct_gas(&[edit], 13., 17., 0.88);
    assert!(parts == [
        RouteEdit(10., 13., 1., 0.15, false, 0., 0.3, 0.2, gear, None),
        RouteEdit(13., 17., 0.88, 0.15, false, 0., 0.3, 0.2, gear, None),
        RouteEdit(17., 20., 1., 0.15, false, 0., 0.3, 0.2, gear, None),
    ]);
}
