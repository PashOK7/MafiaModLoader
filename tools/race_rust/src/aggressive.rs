use super::*;

#[path = "corridor.rs"]
mod corridor;
use corridor::Corridor;
#[path = "sector_beam.rs"]
mod sector_beam;
pub(super) use sector_beam::SectorSearchReport;
#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
pub(super) use sector_beam::CircuitTrial;
#[path = "record_search.rs"]
mod record_search;
pub(super) use record_search::RecordSearch;
use record_search::pace_search::{feedback_pace, regenerate_suffix};
#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
pub(super) use record_search::pace_search::{join_timed_suffix, metres_to_phase, phase_to_metres, release_controls};

#[derive(Clone, Copy)]
struct Sector {
    turn: [f32; 2],
    start: usize,
    end: usize,
    apex_knots: [f32; 5],
}

const FAMILIES: usize = 4;
const STRATEGIES: [&str; 8] = [
    "speed envelope", "full throttle", "late braking", "rotation",
    "apex line and speed", "earlier exit throttle", "apex-timed braking", "apex rotation",
];

#[derive(Clone, Copy)]
struct Proposal {
    sector: usize,
    mode: usize,
    // Entry, apex and exit offsets and speed changes, then brake timing and controls.
    values: [f32; 12],
}

#[derive(Serialize)]
pub(super) struct CornerGain {
    stations: [f32; 2],
    strategy: &'static str,
    worst_gain_s: f64,
    mean_gain_s: f64,
}

#[derive(Default, Serialize)]
pub(super) struct AggressiveReport {
    sectors: Vec<[f32; 2]>,
    apex_stations: Vec<f32>,
    waves: usize,
    proposals: usize,
    cpu_first_release: usize,
    finalists: usize,
    accepted: Vec<CornerGain>,
}

impl Sector {
    fn find(trace: &[RouteTrace], corridor: &Corridor, finish: usize) -> Vec<Self> {
        let mut turns = corner_sectors(trace);
        let mut bends = Vec::<[f32; 2]>::new();
        for i in 5..finish.saturating_sub(5) {
            let a = corridor.sections[i - 5];
            let b = corridor.sections[i + 5];
            if (a[2] * b[3] - a[3] * b[2]).abs() < 0.16 { continue; }
            let phase = i as f32;
            if let Some(last) = bends.last_mut().filter(|last| phase - last[1] <= 2.) {
                last[1] = phase;
            } else {
                bends.push([phase, phase]);
            }
        }
        for [entry, exit] in bends {
            if exit - entry >= 3. && !turns.iter().any(|[a, b]| *a <= exit + 2. && entry <= *b + 2.) {
                turns.push([entry, exit]);
            }
        }
        turns.into_iter().filter_map(|turn @ [entry, exit]| {
            let span = exit - entry;
            let start = (entry - span * 0.75 - 6.).max(1.).floor() as usize;
            let end = ((exit + span * 0.85 + 8.).ceil() as usize).min(finish);
            if end <= start + 4 { return None; }
            // The braking detector ends on a speed floor. Follow the trace
            // through the bottom of the speed dip and into reacceleration.
            let limit = (exit + (span * 0.55).clamp(10., 24.)).min(finish as f32 - 2.);
            let entry_speed = trace.iter().find(|row| row.command_phase >= entry).map_or(0., |row| row.speed);
            let slowest = trace.iter().filter(|row| row.command_phase >= entry + span * 0.2 && row.command_phase <= limit)
                .min_by(|a, b| a.speed.total_cmp(&b.speed));
            let (apex, drive_out) = slowest.filter(|row| entry_speed - row.speed > 1.5).map_or(
                ((entry + exit) * 0.5, exit + 2.),
                |low| {
                    let apex = low.command_phase;
                    let edge = (apex + 15.).min(finish as f32 - 1.);
                    let recovered = low.speed + (entry_speed - low.speed) * 0.35;
                    let out = trace.iter().find(|row| row.command_phase > apex + 1. &&
                        row.command_phase <= edge && row.speed >= recovered).map_or(edge, |row| row.command_phase);
                    (apex, out)
                },
            );
            let precise_end = (drive_out + 6.).ceil().min(finish as f32);
            let apex = apex.clamp(start as f32 + 1., precise_end - 0.75);
            let approach = entry.clamp(start as f32 + 0.25, apex - 0.25);
            let exit = drive_out.clamp(apex + 0.25, precise_end - 0.25);
            Some(Self { turn, start, end, apex_knots: [start as f32, approach, apex, exit, precise_end] })
        }).collect()
    }
}

impl Proposal {
    fn bounds(self, sector: Sector) -> [usize; 2] {
        [sector.start, if self.mode < FAMILIES { sector.end } else { sector.apex_knots[4] as usize }]
    }

    fn trial(self, sector: Sector, corridor: &Corridor, base: &Track, incumbent: &[RouteEdit]) -> (Track, Vec<RouteEdit>) {
        let mut track = base.clone();
        let [start_index, end_index] = self.bounds(sector);
        let precise = self.mode >= FAMILIES;
        let [entry, apex, exit, entry_speed, apex_speed, exit_speed, brake_at, duration, pressure, trail, rotation, clutch] = self.values;
        let span = (end_index - start_index) as f32;
        let knots = if precise { sector.apex_knots } else {
            [start_index as f32, start_index as f32 + span * 0.25, start_index as f32 + span * 0.5,
             start_index as f32 + span * 0.75, end_index as f32]
        };
        corridor.solve(&mut track, start_index..=end_index, knots, [entry, apex, exit], rotation);
        let downstream = (sector.turn[0].ceil() as usize).max(start_index).min(end_index);
        if track.road[downstream..end_index].iter().zip(&base.road[downstream..end_index])
            .all(|(new, old)| new[..2] == old[..2]) { return (base.clone(), incumbent.to_vec()); }
        let actions = record_search::pace_search::release_controls(incumbent, start_index as f32, end_index as f32);
        corridor.speed(&mut track, start_index..=end_index, knots, [entry_speed, apex_speed, exit_speed],
            precise.then_some([pressure, trail]));
        let [from, to] = sector.turn;
        let span = (to - from).max(3.);
        let end = if precise { sector.apex_knots[3] + 2.0 } else { to + span * 0.55 + 2. }
            .min(end_index as f32);
        let start = (from - span * 0.22 - 1.).clamp(sector.start as f32, end - 0.5);
        let apex_phase = sector.apex_knots[2];
        let gas = |a, b| RouteEdit(a, b, 1., 0., false, 0., 0., 0., None, None);
        let plan = match self.mode {
            0 | 4 => actions,
            1 => overlay_route(&actions, &[gas(start, end)]),
            5 => {
                let open = (apex_phase + brake_at * 6.).clamp(start, end - 0.10);
                overlay_route(&actions, &[gas(open, end)])
            }
            mode => {
                let brake = if precise { from + brake_at * (apex_phase - from).clamp(2., 12.) * 0.65 }
                    else { from + (0.24 + brake_at * 0.33) * span };
                let brake = brake.clamp(start + 0.05, end - 0.30);
                let release = if precise { apex_phase + duration * 6. }
                    else { brake + (0.19 + duration * 0.14) * span };
                let release = release.clamp(brake + 0.10, end - 0.05);
                let split = brake + (release - brake) * (0.45 + trail * 0.24);
                let rotate = mode % FAMILIES == 3;
                overlay_route(&actions, &[
                    gas(start, brake),
                    RouteEdit(brake, split, 0., (0.71 + pressure * 0.29) * if rotate { 0.45 } else { 1. },
                        rotate, rotation * 0.10, if rotate { (clutch + 1.) * 0.5 } else { 0. }, 0., None, None),
                    RouteEdit(split, release, 0.10, 0.23 + trail * 0.18, false,
                        rotation * 0.05, 0., 0., None, None),
                    gas(release, end),
                ])
            }
        };
        (track, plan)
    }
}

fn sample(state: &mut u64) -> f32 {
    *state ^= *state >> 12;
    *state ^= *state << 25;
    *state ^= *state >> 27;
    ((state.wrapping_mul(0x2545_f491_4f6c_dd1d) >> 40) as f32 / 8388608.) - 1.
}

pub(super) fn compare_times(a: &[f64], b: &[f64]) -> std::cmp::Ordering {
    worst_finish(a).total_cmp(&worst_finish(b)).then_with(|| a.iter().sum::<f64>().total_cmp(&b.iter().sum()))
}

pub(super) fn compare_flying_times(a: &[f64], b: &[f64]) -> std::cmp::Ordering {
    debug_assert_eq!(a.len(), b.len());
    a.iter().sum::<f64>().total_cmp(&b.iter().sum()).then_with(|| worst_finish(a).total_cmp(&worst_finish(b)))
}

impl Scene {
    pub(super) fn optimize_corner_branches(
        &mut self, route: &mut WholeRoute, releases: &[RouteRelease], mut times: Vec<f64>,
        survey: &crate::fleet::ProfileInput,
    ) -> Result<(Vec<f64>, AggressiveReport), &'static str> {
        let mut report = AggressiveReport::default();
        if !cold_screen::has_budget_ms(1800) { return Ok((times, report)); }
        let trace = self.evaluate_policies(route, &route.plans, &route.launches, Some(0), releases.first())?;
        let track = self.track.as_ref().ok_or("corner branches need a surveyed track")?;
        let finish = track.finish_index.ok_or("corner branches need a finish")?;
        let corridor = Corridor::from_survey(survey, self)?;
        let sectors = Sector::find(trace[0].trace.as_deref().unwrap_or_default(), &corridor, finish);
        if sectors.is_empty() { return Ok((times, report)); }
        report.sectors = sectors.iter().map(|sector| sector.turn).collect();
        report.apex_stations = sectors.iter().map(|sector| sector.apex_knots[2]).collect();
        let workers = std::thread::available_parallelism().map_or(1, usize::from);
        let mut random = [0xd192_eda3_f763_33f7, 0x5d99_9caf_63e1_a2a7];
        let mut parents: Vec<Vec<Proposal>> = vec![Vec::new(); sectors.len() * STRATEGIES.len()];
        let mut pace = feedback_pace(trace[0].trace.as_deref().unwrap_or_default(), &track.road, &route.plans[0]);
        for wave in 0..64 {
            if !cold_screen::has_budget_ms(3200) { break; }
            let random = &mut random[wave % 2];
            let base = self.track.as_ref().unwrap();
            let mut proposals = Vec::new();
            for (sector, _) in sectors.iter().enumerate() {
                for mode in (wave % 2) * FAMILIES..(wave % 2 + 1) * FAMILIES {
                    let pool = &parents[sector * STRATEGIES.len() + mode];
                    for member in 0..32 {
                        let values = if let Some(parent) = pool.get(member % pool.len().max(1)).filter(|_| member % 4 != 0) {
                            let scale = [0.55, 0.35, 0.20, 0.80][wave / 2 % 4];
                            parent.values.map(|x| (x + sample(random) * scale).clamp(-1., 1.))
                        } else {
                            let mut values = std::array::from_fn(|_| sample(random));
                            if member < 4 {
                                let side = if member % 2 == 0 { -1. } else { 1. };
                                values[..3].copy_from_slice(&[0.85 * side, -0.90 * side, 0.80 * side]);
                                if member < 2 { values[3..6].fill(0.); }
                            }
                            values
                        };
                        proposals.push(Proposal { sector, mode, values });
                    }
                }
            }
            let trials: Vec<_> = proposals.iter().map(|p| {
                let (mut track, mut plan) = p.trial(sectors[p.sector], &corridor, base, &route.plans[0]);
                regenerate_suffix(base, &mut track, &pace, &route.plans[0], &mut plan);
                (track, plan)
            }).collect();
            let launch = route.launches[0];
            let score_cpu = |ids: &[usize]| -> Result<Vec<(usize, Option<f64>)>, &'static str> {
                let mut results = Vec::new();
                for ids in ids.chunks(workers * 3) {
                    if !cold_screen::has_budget_ms(500) { break; }
                    let chunk = ids.len().div_ceil(workers);
                    let rows = std::thread::scope(|scope| {
                        let jobs: Vec<_> = ids.chunks(chunk).map(|ids| {
                            let trials = &trials;
                            let scene = &*self;
                            let route = &*route;
                            scope.spawn(move || ids.iter().map(|&id| {
                                let (track, plan) = &trials[id];
                                let run = scene.evaluate_policy_batch(route, std::slice::from_ref(plan), &[launch],
                                    None, releases.first(), None, Some(track))?;
                                Ok((id, run[0].time_s))
                            }).collect::<Result<Vec<_>, &'static str>>())
                        }).collect();
                        jobs.into_iter().map(|job| job.join().expect("corner ranking worker"))
                            .collect::<Result<Vec<_>, &'static str>>()
                    })?;
                    results.extend(rows.into_iter().flatten());
                }
                cold_screen::count_cpu(results.len());
                Ok(results)
            };
            let gpu = cold_screen::screen_geometry(&trials, launch, None, None)?;
            let mut selected = Vec::new();
            if let Some(scores) = &gpu {
                for (group, rows) in scores.chunks(32).enumerate() {
                    let mut ranked: Vec<_> = rows.iter().enumerate().filter_map(|(i, &time)| time.map(|t| (i, t))).collect();
                    ranked.sort_by(|a, b| a.1.total_cmp(&b.1));
                    let cutoff = ranked.get(4.min(ranked.len().saturating_sub(1))).map_or(f64::INFINITY, |row| row.1 + 0.10);
                    selected.extend(ranked.into_iter().take_while(|row| row.1 <= cutoff).map(|row| group * 32 + row.0));
                    let probe = (wave + group) % rows.len();
                    if !selected.contains(&(group * 32 + probe)) { selected.push(group * 32 + probe); }
                }
            } else {
                selected.extend(0..proposals.len());
            }
            let mut measured = score_cpu(&selected)?;
            report.waves += 1;
            report.proposals += gpu.as_ref().map_or(measured.len(), Vec::len);
            report.cpu_first_release += measured.len();
            if let Some(scores) = &gpu && measured.iter().any(|&(id, cpu)| match (cpu, scores[id]) {
                (Some(a), Some(b)) => (a - b).abs() > 0.10,
                (None, None) => false,
                _ => true,
            }) {
                let mut missing = vec![true; proposals.len()];
                for &(id, _) in &measured { missing[id] = false; }
                let extra = score_cpu(&missing.iter().enumerate().filter_map(|(id, &m)| m.then_some(id)).collect::<Vec<_>>())?;
                report.cpu_first_release += extra.len();
                measured.extend(extra);
            }
            let mut ranked: Vec<Vec<(usize, f64)>> = vec![Vec::new(); proposals.len() / 32];
            for (id, score) in measured {
                if let Some(score) = score { ranked[id / 32].push((id, score)); }
            }
            let mut finalists = Vec::new();
            for (group, candidates) in ranked.iter_mut().enumerate() {
                candidates.sort_by(|a, b| a.1.total_cmp(&b.1).then(a.0.cmp(&b.0)));
                let representative = proposals[group * 32];
                parents[representative.sector * STRATEGIES.len() + representative.mode] =
                    candidates.iter().take(4).map(|row| proposals[row.0]).collect();
                finalists.extend(candidates.iter().take(3).filter(|row| row.1 < worst_finish(&times)).copied());
            }
            finalists.sort_by(|a, b| a.1.total_cmp(&b.1).then(a.0.cmp(&b.0)));
            let mut winners = Vec::new();
            for (id, first) in finalists {
                if !cold_screen::has_budget_ms(450) { break; }
                let (track, plan) = &trials[id];
                let mut scores = vec![first];
                report.finalists += 1;
                for release in &releases[1..] {
                    let rows = self.evaluate_policy_batch(route, std::slice::from_ref(plan), &[launch],
                        None, Some(release), None, Some(track))?;
                    let Some(time) = rows[0].time_s.filter(|&time| time < worst_finish(&times)) else { break; };
                    scores.push(time);
                }
                if scores.len() == releases.len() && scores.iter().sum::<f64>() < times.iter().sum() {
                    winners.push((id, scores));
                }
            }
            winners.sort_by(|a, b| compare_times(&a.1, &b.1).then(a.0.cmp(&b.0)));
            let mut occupied: Vec<[usize; 2]> = Vec::new();
            for (id, mut scores) in winners {
                let p = proposals[id];
                let sector = sectors[p.sector];
                let bounds = p.bounds(sector);
                if !cold_screen::has_budget_ms(400) || occupied.iter().any(|other| bounds[0] <= other[1] && other[0] <= bounds[1]) {
                    continue;
                }
                let (track, plan) = if occupied.is_empty() { trials[id].clone() } else {
                    let base = self.track.as_ref().unwrap();
                    let (mut track, mut plan) = p.trial(sector, &corridor, base, &route.plans[0]);
                    regenerate_suffix(base, &mut track, &pace, &route.plans[0], &mut plan);
                    (track, plan)
                };
                if !occupied.is_empty() {
                    let mut combined = Vec::new();
                    for release in releases {
                        let rows = self.evaluate_policy_batch(route, std::slice::from_ref(&plan), &[launch],
                            None, Some(release), None, Some(&track))?;
                        let Some(time) = rows[0].time_s.filter(|&time| time < worst_finish(&times)) else { break; };
                        combined.push(time);
                    }
                    scores = combined;
                }
                if scores.len() != releases.len() || compare_times(&scores, &times).is_ge()
                    || scores.iter().sum::<f64>() >= times.iter().sum() { continue; }
                report.accepted.push(CornerGain {
                    stations: sector.turn, strategy: STRATEGIES[p.mode],
                    worst_gain_s: worst_finish(&times) - worst_finish(&scores),
                    mean_gain_s: (times.iter().sum::<f64>() - scores.iter().sum::<f64>()) / releases.len() as f64,
                });
                self.track = Some(track);
                route.plans[0] = plan;
                times = scores;
                let trace = self.evaluate_policies(route, &route.plans, &route.launches, Some(0), releases.first())?;
                pace = feedback_pace(trace[0].trace.as_deref().unwrap_or_default(),
                    &self.track.as_ref().unwrap().road, &route.plans[0]);
                occupied.push(bounds);
                let start = p.sector * STRATEGIES.len();
                for pool in &mut parents[start..start + STRATEGIES.len()] { pool.clear(); }
            }
        }
        Ok((times, report))
    }
}
