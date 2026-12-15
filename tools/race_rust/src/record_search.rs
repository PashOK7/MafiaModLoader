use super::*;
use std::path::Path;
use std::time::Duration;

#[path = "line_recovery.rs"]
mod line_recovery;
#[path = "cold_robust.rs"]
mod cold_robust;
#[path = "pace_search.rs"]
pub(super) mod pace_search;

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
use crate::cuda_road::resident::ColdGpu;

#[derive(Clone, Deserialize, Serialize)]
struct Policy {
    road: Vec<[f32; 5]>,
    edges: Vec<[f32; 2]>,
    plan: Vec<RouteEdit>,
    launch: Option<Launch>,
    profiles_tested: usize,
}

#[derive(Serialize)]
struct Accepted {
    wave: usize,
    stations: [usize; 2],
    full_throttle_exit: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    proposal: Option<&'static str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    joint_controls: Option<JointControls>,
    times_s: Vec<f64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    wheel_minimum_m: Option<[f32; WHEELS]>,
}

#[derive(Serialize)]
struct ContinuationFinalist {
    #[serde(flatten)]
    policy: Policy,
    wave: usize,
    stations: [usize; 2],
    times_s: Vec<f64>,
    wheel_minimum_m: [f32; WHEELS],
}

#[derive(Default, Serialize)]
struct Screening {
    candidates: usize,
    joint_candidates: usize,
    joint_handbrake: usize,
    joint_clutch: usize,
    joint_gear: usize,
    pace_candidates: usize,
    pace_windows_per_wave: Vec<usize>,
    paired_candidates: usize,
    coupled_pace_candidates: usize,
    continuation_candidates: usize,
    continuation_wins: usize,
    focused_absolute_candidates: usize,
    shift_candidates: usize,
    cpu_rollouts: usize,
    cuda_rollouts: usize,
    cuda_batches: usize,
    cuda_s: f64,
    cuda_kernel_s: f64,
    cuda_upload_bytes: usize,
    max_cuda_batch: usize,
    cpu_s: f64,
    checked_rollouts: usize,
    eligibility_mismatches: usize,
    max_time_error_s: f64,
    max_clearance_error_m: f32,
    timing_band_rechecks: usize,
    timing_band_rollouts: usize,
    grip_validation_rollouts: usize,
    full_cpu_rescreens: usize,
}

#[derive(Serialize)]
pub struct RecordSearch {
    #[serde(flatten)]
    policy: Policy,
    seed_times_s: Vec<f64>,
    times_s: Vec<f64>,
    accepted: Vec<Accepted>,
    sector_gap_m: Option<f64>,
    sector_lengths_m: Vec<f64>,
    split_limit: Option<SplitLimit>,
    wheel_clearance_m: Option<f32>,
    seed_wheel_minimum_m: Option<[f32; WHEELS]>,
    wheel_minimum_m: Option<[f32; WHEELS]>,
    screening: Screening,
    #[serde(skip_serializing_if = "Option::is_none")]
    continuation_finalist: Option<ContinuationFinalist>,
    weaker_grip_scales: Vec<f32>,
    first_wave: u16,
    elapsed_s: f64,
}

impl RecordSearch {
    pub(in crate::rollout) fn route_policy(&self) -> (&[[f32; 5]], &[[f32; 2]], &[RouteEdit], &[f64]) {
        (&self.policy.road, &self.policy.edges, &self.policy.plan, &self.times_s)
    }

    pub(in crate::rollout) fn work(&self) -> (usize, usize, usize, f64) {
        (self.screening.cpu_rollouts, self.screening.cuda_rollouts,
            self.screening.cuda_batches, self.screening.cuda_s)
    }
}

const GPU_AUDIT_TOLERANCE_S: f64 = 0.002;
const GPU_AUDIT_TOLERANCE_M: f32 = 0.005;
const MAX_TIMING_BAND_DRIFT_S: f64 = 0.05;

fn full_throttle_exit(member: usize) -> bool {
    member >= 24 && member % 4 == 0
}

#[derive(Clone, Copy)]
struct BrakingWindow {
    start: f32,
    release: f32,
    gear: usize,
}

#[derive(Clone, Copy, Serialize)]
struct JointControls {
    brake_at: f32,
    gas_at: f32,
    handbrake: bool,
    clutch: f32,
    gear: Option<u8>,
}

fn braking_windows(trace: &[RouteTrace]) -> Vec<BrakingWindow> {
    let braking = |row: &RouteTrace| row.brake_command > 0.03;
    trace.chunk_by(|a, b| braking(a) == braking(b))
        .filter(|rows| rows.len() >= 8 && braking(&rows[0]))
        .filter_map(|rows| {
            let start = rows[0].command_phase;
            let release = rows.last()?.command_phase;
            (release - start >= 1.).then_some(BrakingWindow { start, release, gear: rows[0].selected_gear })
        }).collect()
}

fn joint_trial(base: &Track, plan: &[RouteEdit], corridor: &Corridor, sector: Sector, window: BrakingWindow,
               member: usize, radius: f32, random: &mut u64, max_gear: usize) -> (Track, Vec<RouteEdit>, JointControls) {
    let index = (member - 24) / 4;
    let mode = member % 4;
    let mut values = std::array::from_fn(|_| sample(random) * radius);
    if index % 4 == 0 { values[..6].fill(0.); }
    if index % 4 == 1 { values[3..6].fill(0.); }
    // Reuse the corner line and three-knot speed search. The pedal schedule
    // below is measured from the current policy's actual brake window.
    let proposal = Proposal { sector: 0, mode: 4, values };
    let (track, _) = proposal.trial(sector, corridor, base, plan);
    let span = window.release - window.start;
    let brake_at = window.start + span * [0.08, 0.22, 0.38, 0.52][index % 4];
    let gas_at = window.release - span * [0.04, 0.14, 0.27][(index / 4 + mode) % 3];
    let taper = brake_at + (gas_at - brake_at) * 0.65;
    let exit = (window.release + (span * 0.35).clamp(1., 6.)).min(sector.apex_knots[4]);
    let pressure = [0.48, 0.72, 1.][(index + mode) % 3];
    let propulsion = [0., 0.25, 0.55, 1.][(index / 3 + mode) % 4];
    let handbrake = mode == 2;
    let clutch = if mode == 3 || handbrake && index % 2 == 1 { [0.35, 0.7, 1.][index % 3] } else { 0. };
    let requested = [None, Some(window.gear), window.gear.checked_sub(1), window.gear.checked_add(1)]
        [(index / 2 + mode) % 4];
    let gear = requested.filter(|g| (1..=max_gear).contains(g)).map(|g| g as u8);
    let pulse = if handbrake || clutch > 0. {
        (brake_at + ((gas_at - brake_at) * 0.18).clamp(0.12, 1.2)).min(taper)
    } else {
        brake_at
    };
    let brake = |from, to, amount, parking, pedal| {
        RouteEdit(from, to, propulsion, amount, parking, 0., pedal, 0., gear.map(GearRequest::Spatial), None)
    };
    let schedule = [
        RouteEdit(window.start, brake_at, [0.82, 1.][index % 2], 0., false, 0., 0., 0., None, None),
        brake(brake_at, pulse, pressure * if handbrake { 0.45 } else { 1. }, handbrake, clutch),
        brake(pulse, taper, pressure, false, 0.),
        brake(taper, gas_at, pressure * 0.35, false, 0.),
        RouteEdit(gas_at, exit, 1., 0., false, 0., 0., 0., gear.map(GearRequest::Spatial), None),
    ];
    let edits: Vec<_> = schedule.into_iter().filter(|edit| edit.0 < edit.1).collect();
    let replaced_line = track.road.iter().zip(&base.road).any(|(new, old)| new[..2] != old[..2]);
    let actions = if replaced_line { overlay_route(plan, &edits) } else { plan.to_vec() };
    (track, actions, JointControls { brake_at, gas_at, handbrake, clutch, gear })
}

fn clearance_sectors(trace: &[RouteTrace], target: f32, finish: usize) -> Vec<Sector> {
    let mut dips = Vec::<(f32, f32)>::new();
    let mut last_phase = f32::NEG_INFINITY;
    for row in trace {
        let clearance = row.wheel_clearance_m.into_iter().flatten().fold(f32::INFINITY, f32::min);
        if clearance >= target || row.phase < 3. || row.phase > finish as f32 - 5. { continue; }
        if row.phase > last_phase + 12. {
            dips.push((row.phase, clearance));
        } else if clearance < dips.last().expect("active clearance dip").1 {
            *dips.last_mut().unwrap() = (row.phase, clearance);
        }
        last_phase = row.phase;
    }
    dips.into_iter().map(|(phase, _)| {
        let start = (phase - 44.).max(1.).floor() as usize;
        let entry = (phase - 22.).max(start as f32 + 0.5);
        let end = (phase.ceil() as usize + 14).min(finish);
        Sector { turn: [entry, phase], start, end,
            apex_knots: [start as f32, entry, phase, phase + 2., end as f32] }
    }).collect()
}

fn recover_clearance(base: &Track, corridor: &Corridor, sector: Sector, member: usize) -> Track {
    let mut track = base.clone();
    let phase = sector.turn[1];
    let entry = (phase - 12. - 4. * (member % 6) as f32).max(sector.start as f32);
    let end = (phase + 6. + 2. * ((member / 6) % 4) as f32).min(sector.end as f32);
    let speed_drop = 0.65 + 0.75 * ((member / 24) % 5) as f32;
    let lateral = [0., -0.25, 0.25, -0.55, 0.55][(member / 6) % 5];
    for i in entry.ceil() as usize..end as usize {
        let i_phase = i as f32;
        let taper = ((i_phase - entry) / 5.).min((end - i_phase) / 5.).clamp(0., 1.);
        track.road[i][4] = (track.road[i][4] - taper * speed_drop).max(0.);
        if lateral != 0. { corridor.shift_station(&mut track, i, taper * lateral); }
    }
    track
}

fn recovery_sectors(scene: &Scene, route: &WholeRoute, policy: &Policy, base: &Track,
                    releases: &[RouteRelease], target: f32, finish: usize) -> Result<Vec<Sector>, &'static str> {
    let mut sectors = Vec::new();
    for release in releases {
        let rows = scene.evaluate_policy_batch(route, std::slice::from_ref(&policy.plan), &route.launches,
            Some(0), Some(release), None, Some(base))?;
        sectors.extend(clearance_sectors(rows[0].trace.as_deref().unwrap_or_default(), target, finish));
    }
    sectors.sort_unstable_by(|a, b| a.turn[1].total_cmp(&b.turn[1]));
    sectors.dedup_by(|a, b| (a.turn[1] - b.turn[1]).abs() < 3.);
    Ok(sectors)
}

fn candidate(
    base: &Track, plan: &[RouteEdit], corridor: &Corridor, sector: Sector, member: usize,
    radius: f32, random: &mut u64, measure_wheels: bool,
) -> (Track, Vec<RouteEdit>) {
    let mut track = base.clone();
    let knots = sector.apex_knots;
    let start = knots[0] as usize;
    let end = knots[4] as usize;
    let mut values: [f32; 12] = std::array::from_fn(|_| sample(random));
    // Include single-axis line moves alongside changes to pace and controls.
    if member < 24 {
        let axis = member / 2;
        values.fill(0.);
        values[axis] = if member % 2 == 0 { -1. } else { 1. };
    }
    if matches!(member % 8, 5 | 6) && member >= 24 { values[6..].fill(0.); }
    if member % 8 == 7 && member >= 24 { values[..6].fill(0.); }
    let exit_trial = full_throttle_exit(member);
    if exit_trial && member % 8 == 0 { values[..6].fill(0.); }
    if values[..3].iter().all(|&value| value == 0.) {
        let side = if member % 2 == 0 { -1. } else { 1. };
        values[..3].copy_from_slice(&[0.25 * side, -0.55 * side, 0.45 * side]);
    }
    let speed = [0., values[3], values[4], values[5], 0.];
    let lateral = [0., values[0], values[1], values[2], 0.];
    for i in start + 2..end - 1 {
        let segment = knots.partition_point(|&k| k <= i as f32).saturating_sub(1).min(3);
        let t = (i as f32 - knots[segment]) / (knots[segment + 1] - knots[segment]);
        let phase = (segment as f32 + t) * 0.25;
        let delta = corner_curve(lateral, phase) * radius;
        if delta != 0. { corridor.shift_station(&mut track, i, delta); }
        track.road[i][4] = (track.road[i][4] + 3. * radius * corner_curve(speed, phase)).max(0.);
    }
    if exit_trial {
        // Vary brake release around the measured low speed point. The
        // complete physics replay decides whether this exit can use full gas.
        let before = (knots[2] - knots[1]).min(6.);
        let after = (knots[3] - knots[2]).min(6.);
        let opening = if measure_wheels {
            // Cover the entire release interval, including a second speed
            // dip caused by edge feedback well after the first apex.
            let fraction = ((member / 4) % 9) as f32 / 8.;
            let first = knots[1].max(knots[2] - 24.);
            first + fraction * (knots[2] + after * 0.5 - first) + values[6] * radius
        } else {
            knots[2] + values[6] * radius * if values[6] < 0. { before } else { after }
        };
        let from = opening.clamp(knots[0], knots[4] - 0.25);
        let to = (knots[3] + values[7] * radius * 4.).clamp(from + 0.25, knots[4]);
        return (track, overlay_route(plan, &[RouteEdit(from, to, 1., 0., false, 0., 0., 0., None, None)]));
    }
    let mut edits = plan.to_vec();
    if values[6..].iter().all(|&v| v == 0.) { return (track, edits); }
    let target = knots[2] + values[11] * (knots[3] - knots[1]) * 0.5;
    let selected = edits.iter().enumerate().filter(|(_, edit)| {
        edit.0 >= knots[0] && edit.1 <= knots[4] && edit.2 >= 0. && edit.8.is_none() && edit.9.is_none()
    }).min_by(|(_, a), (_, b)| {
        let distance = |p: &RouteEdit| (0.5 * (p.0 + p.1) - target).abs();
        distance(a).total_cmp(&distance(b))
    });
    if let Some((i, &original)) = selected {
        let lo = if i == 0 { knots[0] } else { knots[0].max(edits[i - 1].1) };
        let hi = edits.get(i + 1).map_or(knots[4], |next| next.0.min(knots[4]));
        let min_span = (original.1 - original.0).min(0.12);
        let mut edit = original;
        edit.0 = (edit.0 + values[6] * radius * 2.).clamp(lo, edit.1 - min_span);
        edit.1 = (edit.1 + values[7] * radius * 2.).clamp(edit.0 + min_span, hi.max(edit.0 + min_span));
        edit.2 = (edit.2 + values[8] * radius * 0.35).clamp(0., 1.);
        edit.3 = (edit.3 + values[9] * radius * 0.35).clamp(0., 1.);
        edit.6 = (edit.6 + values[10] * radius * 0.65).clamp(0., 1.);
        edits[i] = edit;
    } else {
        // Explore the controller-only parts of the line as well as existing edits.
        let from = (target + values[6] * radius * 2.).clamp(knots[0], knots[4] - 0.5);
        let to = (from + 0.65 + (1. + values[7]) * radius * 1.1).min(knots[4]);
        let edit = RouteEdit(from, to, (0.8 + values[8] * 0.2).clamp(0., 1.),
            values[9].max(0.) * 0.3, false, values[10] * radius * 0.08, 0., 0., None, None);
        if !edits.iter().any(|x| x.0 < to && from < x.1) {
            edits = overlay_route(&edits, &[edit]);
        }
    }
    (track, edits)
}

#[derive(Clone, Copy)]
struct ReleaseScore {
    time_s: f64,
    wheel_minimum_m: [f32; WHEELS],
}

struct Score {
    times: Vec<f64>,
    wheel_minimum_m: [f32; WHEELS],
}

impl Score {
    fn deficit(&self, target: Option<f32>) -> f32 {
        target.map_or(0., |target| {
            (target - self.wheel_minimum_m.into_iter().fold(f32::INFINITY, f32::min)).max(0.)
        })
    }

    fn compare(&self, other: &Self, target: Option<f32>) -> std::cmp::Ordering {
        self.deficit(target).total_cmp(&other.deficit(target))
            .then_with(|| compare_times(&self.times, &other.times))
    }
}

fn completed(row: &[Option<ReleaseScore>]) -> Option<Score> {
    let mut score = Score { times: Vec::with_capacity(row.len()), wheel_minimum_m: [f32::INFINITY; WHEELS] };
    for release in row.iter().copied() {
        let release = release?;
        score.times.push(release.time_s);
        for (minimum, margin) in score.wheel_minimum_m.iter_mut().zip(release.wheel_minimum_m) {
            *minimum = minimum.min(margin);
        }
    }
    Some(score)
}

type ReplayScores = (Vec<Vec<Option<ReleaseScore>>>, usize);

fn replay(
    scene: &Scene, route: &WholeRoute, releases: &[RouteRelease], trials: &[(Track, Vec<RouteEdit>)],
    launch: Option<Launch>, ids: &[usize], rescreen: Option<(&[Option<ReleaseScore>], f64)>,
) -> Result<ReplayScores, &'static str> {
    let evaluate = |id: usize, release: usize| {
        let (track, plan) = &trials[id];
        scene.evaluate_policy_batch(route, std::slice::from_ref(plan), &[launch],
            None, Some(&releases[release]), None, Some(track)).map(|rows| rows[0].time_s.map(|time_s| ReleaseScore {
                time_s, wheel_minimum_m: rows[0].wheel_minimum_m.unwrap_or([f32::INFINITY; WHEELS]),
            }))
    };
    let workers = std::thread::available_parallelism().map_or(1, usize::from);
    if let Some((gpu, bound)) = rescreen {
        let chunk_size = ids.len().div_ceil(workers).max(1);
        return std::thread::scope(|scope| {
            let handles: Vec<_> = ids.chunks(chunk_size).map(|ids| {
                let evaluate = &evaluate;
                scope.spawn(move || {
                    let mut count = 0;
                    let mut rows = Vec::with_capacity(ids.len());
                    let mut order: Vec<_> = (0..releases.len()).collect();
                    for &id in ids {
                        let guesses = &gpu[id * releases.len()..][..releases.len()];
                        let time = |index: usize| guesses[index].map_or(f64::INFINITY, |score| score.time_s);
                        order.sort_unstable_by(|&a, &b| time(b).total_cmp(&time(a)).then(a.cmp(&b)));
                        let mut row = vec![None; releases.len()];
                        for &release in &order {
                            count += 1;
                            let Some(score) = evaluate(id, release)?.filter(|score| score.time_s <= bound) else { break; };
                            row[release] = Some(score);
                        }
                        rows.push(row);
                    }
                    Ok::<_, &'static str>((rows, count))
                })
            }).collect();
            let mut rows = Vec::with_capacity(ids.len());
            let mut count = 0;
            for handle in handles {
                let (part, measured): ReplayScores = handle.join().expect("record rescreen worker")?;
                rows.extend(part);
                count += measured;
            }
            Ok((rows, count))
        });
    }
    let jobs = ids.len() * releases.len();
    let chunk_size = jobs.div_ceil(workers).max(1);
    let scores = std::thread::scope(|scope| {
        let handles: Vec<_> = (0..jobs).step_by(chunk_size).map(|start| {
            let evaluate = &evaluate;
            scope.spawn(move || {
                (start..(start + chunk_size).min(jobs)).map(|job| {
                    evaluate(ids[job / releases.len()], job % releases.len())
                }).collect::<Result<Vec<_>, &'static str>>()
            })
        }).collect();
        handles.into_iter().map(|thread| thread.join().expect("record replay worker"))
            .collect::<Result<Vec<_>, &'static str>>()
    })?;
    let mut flat = scores.into_iter().flatten();
    Ok((ids.iter().map(|_| flat.by_ref().take(releases.len()).collect()).collect(), jobs))
}

fn shortlist(scores: &[Option<ReleaseScore>], releases: usize, wave: usize, group_size: usize,
             incumbent: &Score, target: Option<f32>) -> Vec<usize> {
    let mut finishers: Vec<_> = scores.chunks_exact(releases).enumerate().filter_map(|(id, row)| {
        completed(row).map(|score| (id, score))
    }).collect();
    let mut ids = Vec::new();
    if incumbent.deficit(target) > 0. {
        finishers.sort_unstable_by(|a, b| a.1.compare(&b.1, target).then(a.0.cmp(&b.0)));
        ids.extend(finishers.iter().take(16).map(|(id, _)| *id));
    } else {
        finishers.retain(|(_, score)| score.deficit(target) <= GPU_AUDIT_TOLERANCE_M);
        let best = finishers.iter().filter(|(_, score)| score.deficit(target) == 0.)
            .map(|(_, score)| worst_finish(&score.times)).fold(f64::INFINITY, f64::min);
        let cutoff = (best + 2. * GPU_AUDIT_TOLERANCE_S)
            .min(worst_finish(&incumbent.times) + GPU_AUDIT_TOLERANCE_S);
        ids.extend(finishers.iter().filter(|(_, score)| worst_finish(&score.times) <= cutoff).map(|(id, _)| *id));
    }
    for group in 0..scores.len() / (group_size * releases) {
        ids.push(group * group_size + (wave * 23 + group * 7) % group_size);
    }
    ids.sort_unstable();
    ids.dedup();
    ids
}

fn timing_finalists(scores: &[Option<ReleaseScore>], releases: usize, checked: &[usize],
                    bound: f64, target: f32, drift_s: f64) -> Vec<usize> {
    let cutoff = bound + 4. * drift_s;
    scores.chunks_exact(releases).enumerate().filter_map(|(id, row)| {
        if checked.binary_search(&id).is_ok() { return None; }
        let score = completed(row)?;
        (score.deficit(Some(target)) <= GPU_AUDIT_TOLERANCE_M && worst_finish(&score.times) <= cutoff)
            .then_some(id)
    }).collect()
}

fn verify_grip(scene: &mut Scene, route: &WholeRoute, releases: &[RouteRelease], trials: &[(Track, Vec<RouteEdit>)],
               launch: Option<Launch>, finalists: &mut Vec<usize>, target: Option<f32>, scales: &[f32])
               -> Result<usize, &'static str> {
    let nominal = scene.side_grip;
    let mut measured = 0;
    for &scale in scales {
        if finalists.is_empty() { break; }
        scene.side_grip = nominal * scale;
        let result = replay(scene, route, releases, trials, launch, finalists, None);
        scene.side_grip = nominal;
        let (rows, count) = result?;
        measured += count;
        let mut rows = rows.into_iter();
        finalists.retain(|_| completed(&rows.next().expect("each grip finalist has a score"))
            .is_some_and(|score| score.deficit(target) == 0.));
    }
    Ok(measured)
}

impl Scene {
    pub fn search_route_record(
        &mut self, scene_path: &str, input: &[u8], seed: &[u8], waves: usize, image: Option<&Path>, group_size: usize,
        sector_gap_m: Option<f64>, wheel_clearance_m: Option<f32>, grip_scales: &[f32],
        first_wave: u16, deadline: Option<Instant>,
    ) -> Result<RecordSearch, Box<dyn std::error::Error>> {
        let started = Instant::now();
        if waves > 512 { return Err("record search supports at most 512 waves".into()); }
        if !(24..=512).contains(&group_size) { return Err("record search requires 24 to 512 candidates per corner".into()); }
        if sector_gap_m.is_some_and(|gap| !(14. ..=2000.).contains(&gap)) {
            return Err("sector separation must be between 14 and 2000 m".into());
        }
        if wheel_clearance_m.is_some_and(|distance| !distance.is_finite() || distance < 0.) {
            return Err("wheel clearance must be finite and nonnegative".into());
        }
        if (!grip_scales.is_empty() && wheel_clearance_m.is_none()) || grip_scales.len() > 7
            || grip_scales.iter().any(|&scale| !(0.5..1.).contains(&scale)) {
            return Err("weaker grip validation needs a wheel margin and up to seven scales in [0.5, 1)".into());
        }
        #[cfg(not(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64")))]
        if image.is_some() { return Err("this build has no resident CUDA support".into()); }
        let _ = scene_path;
        let ColdRoute { geometry, gates, split_limit, shift_model, max_ticks, wheel_streams, additional_releases,
            record_replan_window, record_replan_ribbon, record_replan_controls, .. } =
            serde_json::from_slice(input)?;
        let mut policy: Policy = serde_json::from_slice(seed)?;
        if geometry.road.len() < 5 || policy.road.len() != geometry.road.len() || policy.edges.len() != policy.road.len()
            || policy.road.iter().flatten().any(|x| !x.is_finite())
            || policy.edges.iter().any(|edge| !edge.iter().all(|x| x.is_finite()) || edge[0] >= edge[1])
            || wheel_streams.is_empty() || wheel_streams.len() + additional_releases.len() > 12
            || additional_releases.iter().any(|release| release.driver.is_some())
        { return Err("record seed and release set must match the surveyed cold route".into()); }
        let [x, z] = gates.last().ok_or("record search needs finish gates")?.centre_xz;
        let distance = |row: &[f64; 5]| (row[0] - x).powi(2) + (row[1] - z).powi(2);
        let finish = if record_replan_window.is_some() {
            *crate::route_bound::ordered_gate_stations(&geometry.road, &gates)?.last().unwrap()
        } else {
            geometry.road.iter().enumerate().min_by(|(_, a), (_, b)| distance(a).total_cmp(&distance(b)))
                .unwrap().0
        };
        let focus = record_replan_window.map(|[start, middle, end]| {
            if start < middle && middle < end && end <= finish {
                Ok(pace_search::Span { start, middle, end })
            } else {
                Err("record replan window needs three increasing stations before or at the finish")
            }
        }).transpose()?;
        if focus.is_none() && (record_replan_controls || record_replan_ribbon.is_some()) {
            return Err("a focused ribbon or control profile needs a replan window".into());
        }
        let mut base = Track { road: policy.road.clone(), edges: policy.edges.clone(),
            wheels: geometry.wheels.map(|row| row.map(|v| v as f32)), offset: 0., speed_offset: 0.,
            shift_offset: 0., finish_index: Some(finish) };
        let route = WholeRoute { gates, split_limit, measure_wheel_clearance: wheel_clearance_m.is_some(),
            max_ticks, shift_model, plans: vec![policy.plan.clone()],
            launches: vec![policy.launch], trace_policy: None, initial_pedal: 0., steering_transition: 0.75, tick_brake: None };
        let releases: Vec<_> = wheel_streams.into_iter().map(|rng| RouteRelease {
            rng, state: None, initial_pedal: 0., driver: None,
        }).chain(additional_releases).collect();
        self.road_index = RoadIndex::new(&self.triangles);
        let (seed_scores, _) = replay(self, &route, &releases, &[(base.clone(), policy.plan.clone())], policy.launch, &[0], None)?;
        let mut incumbent = completed(&seed_scores[0]).ok_or("record seed did not finish every release")?;
        let seed_times_s = incumbent.times.clone();
        let seed_wheel_minimum_m = wheel_clearance_m.map(|_| incumbent.wheel_minimum_m);
        let corridor = if let Some(ribbon) = record_replan_ribbon {
            Corridor::from_ribbon(&geometry.road, ribbon.edges, &geometry.wheels, &ribbon.surface, self)?
        } else {
            Corridor::from_survey(&geometry, self)?
        };
        let mut metres = vec![0.];
        for rows in corridor.sections.windows(2) {
            let segment = (rows[1][0] - rows[0][0]).hypot(rows[1][1] - rows[0][1]) as f32;
            metres.push(metres.last().unwrap() + segment);
        }
        let gravity = self.chassis.gravity[1].abs() / self.chassis.mass;
        let grip = [self.side_grip * gravity, self.long_grip * gravity];
        let trace = self.evaluate_policy_batch(&route, &route.plans, &route.launches, Some(0), releases.first(), None, Some(&base))?;
        let trace = trace[0].trace.as_deref().unwrap_or_default();
        let mut feedback_pace = pace_search::feedback_pace(trace, &base.road, &policy.plan);
        let mut sectors = Sector::find(trace, &corridor, finish);
        let mut continuation_turns = sectors.clone();
        let mut brake_windows = braking_windows(trace);
        let mut shift_spans = pace_search::shift_spans(trace);
        let mut pace_landmarks = wheel_clearance_m.map(|_| pace_search::landmarks(trace, finish));
        let mut recovery = Vec::new();
        let mut sector_lengths_m = Vec::new();
        if let Some(gap) = sector_gap_m {
            let (stages, distances) = sector_beam::partition(sectors, &corridor, finish, gap);
            sector_lengths_m = stages.iter().map(|stage| distances[stage.end] - distances[stage.start]).collect();
            sectors = stages.iter().flat_map(|stage| {
                stage.corners.iter().filter_map(|&corner| sector_beam::clip(corner, stage))
            }).collect();
        }
        if focus.is_some() { sectors.clear(); }
        let mut random = 0x1973_4898_1a2b_b21e ^ u64::from(first_wave).wrapping_mul(0x9e37_79b9_7f4a_7c15);
        let mut screening = Screening { cpu_rollouts: releases.len() + 1, ..Default::default() };
        if !grip_scales.is_empty() {
            let mut ids = vec![0];
            screening.grip_validation_rollouts += verify_grip(self, &route, &releases,
                &[(base.clone(), policy.plan.clone())], policy.launch, &mut ids, wheel_clearance_m, grip_scales)?;
            if ids.is_empty() || incumbent.deficit(wheel_clearance_m) > 0. {
                return Err("record seed failed the configured grip validation".into());
            }
        }
        if let Some(target) = wheel_clearance_m.filter(|&target| focus.is_none() && incumbent.deficit(Some(target)) > 0.) {
            recovery = recovery_sectors(self, &route, &policy, &base, &releases, target, finish)?;
            screening.cpu_rollouts += releases.len();
        }
        let mut accepted = Vec::new();
        let mut continuation_finalist: Option<ContinuationFinalist> = None;
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        let mut gpu = image.map(|path| ColdGpu::open_for_releases(scene_path, input, path, false)).transpose()?;
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        let enforced_split = split_limit.filter(|limit| limit.enforce);
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        let split_gates = enforced_split.map(|limit| serde_json::to_vec(&route.gates[..limit.gate])).transpose()?;
        let mut wave_reserve = Duration::from_secs(2);
        for wave in usize::from(first_wave)..usize::from(first_wave) + waves {
            if deadline.is_some_and(|end| end.saturating_duration_since(Instant::now()) <= wave_reserve) { break; }
            let wave_started = Instant::now();
            let pace = if let Some(span) = focus { vec![span] } else {
                pace_landmarks.as_ref().map_or_else(Vec::new, |landmarks| pace_search::spans(landmarks, wave))
            };
            let continuation_ends: Vec<_> = pace.iter().map(|&span| {
                if focus.is_some() { span.end } else { pace_search::continuation_end(span, &continuation_turns, finish) }
            }).collect();
            screening.pace_windows_per_wave.push(pace.len());
            if sectors.is_empty() && recovery.is_empty() && pace.is_empty() { break; }
            let radius = [0.65, 0.30, 1.00, 0.15, 0.48, 0.08][wave % 6];
            let mut trials = Vec::with_capacity((sectors.len() + recovery.len() + pace.len() + shift_spans.len()) * group_size);
            let mut joint = Vec::with_capacity(trials.capacity());
            for &sector in &sectors {
                let window = brake_windows.iter().filter(|w| w.start >= sector.start as f32
                    && w.release < sector.apex_knots[4] - 0.25)
                    .max_by(|a, b| (a.release - a.start).total_cmp(&(b.release - b.start)));
                for member in 0..group_size {
                    if let Some(&window) = window.filter(|_| member >= 24 && member % 8 >= 5) {
                        let (track, plan, controls) = joint_trial(&base, &policy.plan, &corridor, sector, window,
                            member, radius, &mut random, self.max_action_gear());
                        screening.joint_candidates += 1;
                        screening.joint_handbrake += usize::from(controls.handbrake);
                        screening.joint_clutch += usize::from(controls.clutch > 0.);
                        screening.joint_gear += usize::from(controls.gear.is_some());
                        trials.push((track, plan));
                        joint.push(Some(controls));
                    } else {
                        trials.push(candidate(&base, &policy.plan, &corridor, sector, member, radius, &mut random,
                            wheel_clearance_m.is_some()));
                        joint.push(None);
                    }
                }
            }
            for &sector in &recovery {
                for member in 0..group_size {
                    trials.push((recover_clearance(&base, &corridor, sector, member), policy.plan.clone()));
                    joint.push(None);
                }
            }
            let legacy_groups = sectors.len() + recovery.len();
            for (&span, &end) in pace.iter().zip(&continuation_ends) {
                let shift = shift_spans.iter().find(|shift| {
                    let [start, end] = shift.bounds(finish);
                    start >= span.start && end <= span.end
                });
                for member in 0..group_size {
                    let coupled = member % 4 >= 2;
                    let continuation = focus.is_some() || member % 8 >= 6;
                    let (track, mut plan) = if continuation {
                        screening.continuation_candidates += 1;
                        if focus.is_some() {
                            let (track, mut plan) = pace_search::focused_trial(&base, &policy.plan, &corridor, &metres, span,
                                &feedback_pace, member, wave, &mut random);
                            if record_replan_controls && member % 2 == 1 {
                                pace_search::append_focused_controls(&mut plan, span, member, wave, self.max_action_gear());
                                screening.focused_absolute_candidates += 1;
                            }
                            (track, plan)
                        } else {
                            pace_search::continuation_trial(&base, &policy.plan, &corridor, &metres, span, end,
                                member / 8 * 2 + member % 2 + wave * 11, grip, &mut random)
                        }
                    } else if coupled {
                        let variant = member / 4 * 2 + member % 2;
                        pace_search::coupled_trial(&base, &policy.plan, &corridor, &metres, span,
                            variant, wave, grip, self.max_action_gear(), &mut random)
                    } else {
                        pace_search::trial(&base, &policy.plan, &corridor, &metres, span,
                            member / 4 * 2 + member % 2, wave, grip, &mut random)
                    };
                    if let Some(shift) = shift.filter(|_| !continuation && !coupled && member % 3 == 0) {
                        plan = shift.policy(&plan, member + wave * 7, finish);
                    }
                    trials.push((track, plan));
                    joint.push(None);
                    screening.pace_candidates += 1;
                    screening.paired_candidates += usize::from(!continuation && !coupled && member % 8 == 4);
                    screening.coupled_pace_candidates += usize::from(!continuation && coupled);
                }
            }
            let shifts = if focus.is_none() && wheel_clearance_m.is_some() { &shift_spans[..] } else { &[] };
            for &shift in shifts {
                for member in 0..group_size {
                    trials.push((base.clone(), shift.policy(&policy.plan, member + wave * 7, finish)));
                    joint.push(None);
                    screening.shift_candidates += 1;
                }
            }
            screening.candidates += trials.len();
            for (track, plan) in &mut trials {
                pace_search::regenerate_suffix(&base, track, &feedback_pace, &policy.plan, plan);
            }
            let continuation_group = |id: usize| {
                let group = id / group_size;
                (focus.is_some() || id % group_size % 8 >= 6).then_some(group)
                    .and_then(|group| group.checked_sub(legacy_groups))
                    .filter(|&index| index < pace.len())
            };
            #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
            let gpu_scores = if let Some(gpu) = gpu.as_mut() {
                let start = Instant::now();
                let (scores, stats) = if wheel_clearance_m.is_some() {
                    let gate = split_limit.map_or(0, |limit| limit.gate as u32);
                    let profiles = trials.iter().map(|(track, plan)| {
                        (track.road.as_slice(), track.edges.as_slice(), plan.as_slice())
                    });
                    let (rows, timing) = gpu.screen_guarded_trials((&base.road, &base.edges), profiles,
                        &policy.launch, gate)?;
                    let scores = rows.iter().map(|row| {
                        let time_s = row.outcome.time_s;
                        (time_s.is_finite() && time_s > 0.
                            && enforced_split.is_none_or(|limit| row.split_s > 0.
                                && row.split_s < limit.max_s + GPU_AUDIT_TOLERANCE_S))
                            .then_some(ReleaseScore { time_s, wheel_minimum_m: row.wheel_minimum_m })
                    }).collect::<Vec<_>>();
                    (scores, timing)
                } else {
                    #[derive(Serialize)]
                    struct Entrant<'a> { road: &'a [[f32; 5]], edges: &'a [[f32; 2]], plan: &'a [RouteEdit], launch: Option<Launch> }
                    #[derive(Serialize)]
                    struct Field<'a> { entrants: Vec<Entrant<'a>> }
                    let input = serde_json::to_vec(&Field { entrants: trials.iter().map(|(t, p)| Entrant {
                        road: &t.road, edges: &t.edges, plan: p, launch: policy.launch,
                    }).collect() })?;
                    let (mut times, mut stats) = gpu.screen(&input)?;
                    if let (Some(limit), Some(gates)) = (enforced_split, &split_gates) {
                        let (splits, timing) = gpu.screen_until(&input, gates)?;
                        if splits.len() != times.len() { return Err("incomplete CUDA split matrix".into()); }
                        for (time, split) in times.iter_mut().zip(splits) {
                            if split.is_none_or(|s| s >= limit.max_s + GPU_AUDIT_TOLERANCE_S) {
                                *time = None;
                            }
                        }
                        stats.add(&timing);
                        screening.cuda_rollouts += times.len();
                    }
                    (times.into_iter().map(|time| time.map(|time_s| ReleaseScore {
                        time_s, wheel_minimum_m: [f32::INFINITY; WHEELS],
                    })).collect(), stats)
                };
                if scores.len() != trials.len() * releases.len() { return Err("incomplete CUDA release matrix".into()); }
                screening.cuda_s += start.elapsed().as_secs_f64();
                screening.cuda_kernel_s += stats.kernel_sync_s;
                screening.cuda_upload_bytes += stats.upload_bytes;
                screening.max_cuda_batch = screening.max_cuda_batch.max(scores.len());
                screening.cuda_rollouts += scores.len();
                screening.cuda_batches += 1;
                Some(scores)
            } else { None };
            #[cfg(not(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64")))]
            let gpu_scores: Option<Vec<Option<ReleaseScore>>> = None;
            let cpu_start = Instant::now();
            let mut ids: Vec<_> = gpu_scores.as_ref().map_or_else(|| (0..trials.len()).collect(),
                |scores| shortlist(scores, releases.len(), wave, group_size, &incumbent, wheel_clearance_m));
            if let Some(scores) = &gpu_scores {
                let mut downstream: Vec<_> = scores.chunks_exact(releases.len()).enumerate()
                    .filter(|(id, _)| continuation_group(*id).is_some())
                    .filter_map(|(id, row)| completed(row).map(|score| (id, score)))
                    .filter(|(_, score)| score.deficit(wheel_clearance_m) <= GPU_AUDIT_TOLERANCE_M)
                    .collect();
                downstream.sort_unstable_by(|a, b| a.1.compare(&b.1, wheel_clearance_m).then(a.0.cmp(&b.0)));
                ids.extend(downstream.iter().take(8).map(|(id, _)| *id));
            }
            if let Some(scores) = gpu_scores.as_ref().filter(|_| !grip_scales.is_empty()) {
                let mut ranked: Vec<_> = scores.chunks_exact(releases.len()).enumerate().filter_map(|(id, row)| {
                    let score = completed(row)?;
                    (score.compare(&incumbent, wheel_clearance_m).is_lt()
                        && score.deficit(wheel_clearance_m) <= GPU_AUDIT_TOLERANCE_M).then_some((id, score))
                }).collect();
                ranked.sort_unstable_by(|a, b| a.1.compare(&b.1, wheel_clearance_m).then(a.0.cmp(&b.0)));
                let mut groups = vec![false; trials.len() / group_size];
                ids.extend(ranked.iter().filter_map(|(id, _)| {
                    (!std::mem::replace(&mut groups[*id / group_size], true)).then_some(*id)
                }).take(32));
                ids.extend(ranked.iter().take(16).map(|(id, _)| *id));
            }
            ids.sort_unstable();
            ids.dedup();
            let (mut exact, measured) = replay(self, &route, &releases, &trials, policy.launch, &ids, None)?;
            screening.cpu_rollouts += measured;
            if let Some(scores) = &gpu_scores {
                let mut rescreen = false;
                let mut timing_drift: f64 = 0.;
                for (&id, row) in ids.iter().zip(&exact) {
                    for (&cpu, &gpu) in row.iter().zip(&scores[id * releases.len()..][..releases.len()]) {
                        screening.checked_rollouts += 1;
                        match (cpu, gpu) {
                            (Some(a), Some(b)) => {
                                let error = (a.time_s - b.time_s).abs();
                                screening.max_time_error_s = screening.max_time_error_s.max(error);
                                timing_drift = timing_drift.max(error);
                                if wheel_clearance_m.is_some() {
                                    let error = a.wheel_minimum_m.into_iter().zip(b.wheel_minimum_m)
                                        .map(|(a, b)| (a - b).abs()).fold(0., f32::max);
                                    screening.max_clearance_error_m = screening.max_clearance_error_m.max(error);
                                    rescreen |= error > GPU_AUDIT_TOLERANCE_M;
                                }
                            }
                            (None, None) => (),
                            _ => { screening.eligibility_mismatches += 1; rescreen = true; }
                        }
                    }
                }
                // An eligible incumbent and small time-only drift admit a
                // wider shortlist. Clearance and finish mismatches still
                // force the full audit, as do larger timing divergences.
                let band = wheel_clearance_m.filter(|&target| incumbent.deficit(Some(target)) == 0.
                    && timing_drift <= MAX_TIMING_BAND_DRIFT_S);
                rescreen |= timing_drift > GPU_AUDIT_TOLERANCE_S && band.is_none();
                if rescreen || timing_drift > GPU_AUDIT_TOLERANCE_S {
                    let eligible_bound = |score: &Score| {
                        if score.deficit(wheel_clearance_m) == 0. { worst_finish(&score.times) }
                        else { f64::INFINITY }
                    };
                    let bound = exact.iter().filter_map(|row| completed(row)).map(|row| eligible_bound(&row))
                        .fold(eligible_bound(&incumbent), f64::min);
                    let missing = if rescreen {
                        (0..trials.len()).filter(|id| ids.binary_search(id).is_err()).collect::<Vec<_>>()
                    } else {
                        timing_finalists(scores, releases.len(), &ids, bound, band.unwrap(), timing_drift)
                    };
                    let (extra, measured) = replay(self, &route, &releases, &trials, policy.launch, &missing,
                        rescreen.then_some((scores.as_slice(), bound)))?;
                    exact.extend(extra);
                    screening.cpu_rollouts += measured;
                    if rescreen {
                        screening.full_cpu_rescreens += 1;
                    } else {
                        screening.timing_band_rechecks += 1;
                        screening.timing_band_rollouts += measured;
                    }
                    ids.extend(missing);
                }
            }
            screening.cpu_s += cpu_start.elapsed().as_secs_f64();
            let mut ranked: Vec<_> = ids.into_iter().zip(exact)
                .filter_map(|(id, row)| completed(&row).map(|score| (id, score))).collect();
            ranked.sort_unstable_by(|a, b| a.1.compare(&b.1, wheel_clearance_m).then(a.0.cmp(&b.0)));
            let mut downstream_ids: Vec<_> = ranked.iter().filter(|(id, score)| {
                continuation_group(*id).is_some() && score.deficit(wheel_clearance_m) == 0.
                    && continuation_finalist.as_ref().is_none_or(|best| compare_times(&score.times, &best.times_s).is_lt())
            }).take(8).map(|(id, _)| *id).collect();
            let downstream_started = Instant::now();
            screening.grip_validation_rollouts += verify_grip(self, &route, &releases, &trials,
                policy.launch, &mut downstream_ids, wheel_clearance_m, grip_scales)?;
            screening.cpu_s += downstream_started.elapsed().as_secs_f64();
            if let Some(&id) = downstream_ids.first() {
                let index = continuation_group(id).expect("continuation finalist range");
                let (track, plan) = &trials[id];
                let score = &ranked.iter().find(|(other, _)| *other == id).expect("continuation finalist score").1;
                continuation_finalist = Some(ContinuationFinalist {
                    policy: Policy { road: track.road.clone(), edges: track.edges.clone(), plan: plan.clone(),
                        launch: policy.launch, profiles_tested: policy.profiles_tested },
                    wave, stations: [pace[index].start, continuation_ends[index]],
                    times_s: score.times.clone(), wheel_minimum_m: score.wheel_minimum_m,
                });
            }
            let better: Vec<_> = ranked.into_iter().filter(|(_, score)| score.compare(&incumbent, wheel_clearance_m).is_lt()).collect();
            let mut finalist_ids = better.iter().map(|(id, _)| *id).collect::<Vec<_>>();
            let grip_started = Instant::now();
            screening.grip_validation_rollouts += verify_grip(self, &route, &releases, &trials,
                policy.launch, &mut finalist_ids, wheel_clearance_m, grip_scales)?;
            screening.cpu_s += grip_started.elapsed().as_secs_f64();
            let winner = better.into_iter().find(|(id, _)| Some(id) == finalist_ids.first());
            if let Some((id, scores)) = winner {
                let group = id / group_size;
                let (stations, proposal) = if let Some(sector) = sectors.iter().chain(&recovery).nth(group) {
                    ([sector.start, sector.apex_knots[4] as usize], None)
                } else if let Some(span) = pace.get(group - legacy_groups) {
                    let member = id % group_size;
                    if focus.is_some() || member % 8 >= 6 {
                        screening.continuation_wins += 1;
                        ([span.start, continuation_ends[group - legacy_groups]], Some("downstream continuation"))
                    } else {
                        let proposal = if member % 4 >= 2 { "coupled pace" }
                        else if member % 8 == 4 { "paired windows" } else { "route window" };
                        ([span.start, span.end], Some(proposal))
                    }
                } else {
                    (shifts[group - legacy_groups - pace.len()].bounds(finish), Some("gear hold"))
                };
                let (track, plan) = trials.swap_remove(id);
                base = track;
                policy.plan = plan;
                accepted.push(Accepted { wave, stations, proposal,
                    full_throttle_exit: group < sectors.len() && full_throttle_exit(id % group_size),
                    joint_controls: joint[id],
                    times_s: scores.times.clone(), wheel_minimum_m: wheel_clearance_m.map(|_| scores.wheel_minimum_m) });
                incumbent = scores;
                eprintln!("wave {}: stations {}–{}, worst {:.6} s, clearance deficit {:.4} m", wave + 1,
                    stations[0], stations[1], worst_finish(&incumbent.times), incumbent.deficit(wheel_clearance_m));
                recovery.clear();
                let trace = self.evaluate_policy_batch(&route, std::slice::from_ref(&policy.plan), &route.launches,
                    Some(0), releases.first(), None, Some(&base))?;
                let trace = trace[0].trace.as_deref().unwrap_or_default();
                feedback_pace = pace_search::feedback_pace(trace, &base.road, &policy.plan);
                continuation_turns = Sector::find(trace, &corridor, finish);
                brake_windows = braking_windows(trace);
                shift_spans = pace_search::shift_spans(trace);
                pace_landmarks = wheel_clearance_m.map(|_| pace_search::landmarks(trace, finish));
                screening.cpu_rollouts += 1;
                if let Some(target) = wheel_clearance_m.filter(|&target| focus.is_none() && incumbent.deficit(Some(target)) > 0.) {
                    recovery = recovery_sectors(self, &route, &policy, &base, &releases, target, finish)?;
                    screening.cpu_rollouts += releases.len();
                }
            }
            wave_reserve = wave_reserve.max(wave_started.elapsed());
        }
        policy.road = base.road;
        policy.edges = base.edges;
        let wheel_minimum_m = wheel_clearance_m.map(|_| incumbent.wheel_minimum_m);
        if incumbent.deficit(wheel_clearance_m) > 0. {
            return Err(format!("no policy met the wheel clearance target; remaining deficit {:.4} m",
                incumbent.deficit(wheel_clearance_m)).into());
        }
        Ok(RecordSearch { policy, seed_times_s, times_s: incumbent.times, accepted, sector_gap_m,
            sector_lengths_m, split_limit, wheel_clearance_m, seed_wheel_minimum_m, wheel_minimum_m,
            screening, continuation_finalist, weaker_grip_scales: grip_scales.to_vec(),
            first_wave, elapsed_s: started.elapsed().as_secs_f64() })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fastest_first_release_alone_does_not_qualify() {
        let mut scores = vec![None; 24 * 2];
        for (score, time) in scores.iter_mut().zip([31.5, 32.2, 31.8, 31.9, 31.91]) {
            *score = Some(ReleaseScore { time_s: time, wheel_minimum_m: [f32::INFINITY; WHEELS] });
        }
        let incumbent = Score { times: vec![32.], wheel_minimum_m: [f32::INFINITY; WHEELS] };
        assert_eq!(shortlist(&scores, 2, 1, 24, &incumbent, None), [1, 23]);
    }

    #[test]
    fn timing_drift_rechecks_nearby_unchecked_qualifiers() {
        let safe = ReleaseScore { time_s: 60.06, wheel_minimum_m: [0.2; WHEELS] };
        let slow = ReleaseScore { time_s: 60.20, ..safe };
        let short = ReleaseScore { wheel_minimum_m: [0.12; WHEELS], ..safe };
        let scores = [Some(safe), Some(short), Some(safe), Some(slow), None];
        assert_eq!(timing_finalists(&scores, 1, &[0], 60., 0.15, 0.022), [2]);
    }

    #[test]
    fn one_wheel_on_one_release_can_disqualify_the_fastest_drive() {
        let clean = ReleaseScore { time_s: 30., wheel_minimum_m: [0.2; WHEELS] };
        let wet_edge = ReleaseScore { time_s: 29., wheel_minimum_m: [0.2, 0.18, 0.16, 0.02] };
        let fast = completed(&[Some(clean), Some(wet_edge)]).unwrap();
        let slow = completed(&[Some(ReleaseScore { time_s: 31., ..clean }); 2]).unwrap();
        assert!(fast.compare(&slow, None).is_lt());
        assert!(slow.compare(&fast, Some(0.12)).is_lt());
        assert!(fast.deficit(Some(0.12)) > 0.09);
        assert!(fast.compare(&slow, Some(0.02)).is_lt());
    }
}
