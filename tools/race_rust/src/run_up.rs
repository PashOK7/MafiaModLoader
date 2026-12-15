use super::*;
use std::collections::{HashMap, HashSet, VecDeque};
use std::collections::hash_map::Entry;
use std::hash::{DefaultHasher, Hash, Hasher};

const RUN_UP_SURVIVORS: usize = 16;
const REPLAY_CACHE_SIZE: usize = 32;
const SCREEN_CACHE_WAVES: usize = 8;

#[derive(Serialize)]
pub struct RunUpReport {
    pub road: Vec<[f32; 5]>,
    pub edges: Vec<[f32; 2]>,
    pub actions: Vec<RouteEdit>,
    pub longitudinal: crate::fleet::LongitudinalModel,
    pub speeds_kmh: Vec<f64>,
    pub run_up_s: Vec<f64>,
    pub gates: usize,
    pub candidates: usize,
    pub cuda_rollouts: usize,
    pub cuda_batches: usize,
    pub proposal_waves: usize,
    pub matched_candidates: usize,
    pub cuda_cache_hits: usize,
    pub cuda_cache_hits_older_waves: usize,
    pub cuda_cache_peak_entries: usize,
    pub cuda_kernel_s: f64,
    pub rust_checks: usize,
    pub rust_cache_hits: usize,
    pub rust_replay_s: f64,
    pub rust_workers: usize,
    pub terminal_refinement_s: Option<f64>,
    pub terminal_refinement_candidates: usize,
    pub search_s: f64,
}

#[derive(Clone, PartialEq, Eq)]
struct ReplayKey {
    digest: u64,
    road: Vec<[u32; 5]>,
    edges: Vec<[u32; 2]>,
    actions: Vec<u8>,
}

impl ReplayKey {
    fn new(trial: &Candidate) -> Result<Self, serde_json::Error> {
        let road = trial.track.road.iter().map(|row| row.map(f32::to_bits)).collect();
        let edges = trial.track.edges.iter().map(|row| row.map(f32::to_bits)).collect();
        Ok(Self::from_bits(road, edges, serde_json::to_vec(&trial.actions)?))
    }

    fn from_bits(road: Vec<[u32; 5]>, edges: Vec<[u32; 2]>, actions: Vec<u8>) -> Self {
        let mut hasher = DefaultHasher::new();
        (&road, &edges, &actions).hash(&mut hasher);
        Self { digest: hasher.finish(), road, edges, actions }
    }
}

impl Hash for ReplayKey {
    fn hash<H: Hasher>(&self, state: &mut H) {
        state.write_u64(self.digest);
    }
}

fn remember<T>(cache: &mut VecDeque<T>, value: T) {
    if cache.len() == REPLAY_CACHE_SIZE { cache.pop_front(); }
    cache.push_back(value);
}

fn touch_replay<K: PartialEq, V>(cache: &mut VecDeque<(K, V)>, key: &K) -> bool {
    let Some(index) = cache.iter().position(|(existing, _)| existing == key) else { return false; };
    let entry = cache.remove(index).unwrap();
    cache.push_back(entry);
    true
}

fn measure_run_up_wave<J: Sync, R: Send>(jobs: &[J], workers: usize,
    measure: impl Fn(&J) -> Result<R, &'static str> + Sync) -> Result<Vec<R>, &'static str> {
    if jobs.len() <= 1 || workers == 1 { return jobs.iter().map(measure).collect(); }
    let per_worker = jobs.len().div_ceil(workers);
    std::thread::scope(|scope| {
        let handles: Vec<_> = jobs.chunks(per_worker).map(|chunk| {
            let measure = &measure;
            scope.spawn(move || chunk.iter().map(measure).collect::<Result<Vec<_>, _>>())
        }).collect();
        let mut measured = Vec::with_capacity(jobs.len());
        for handle in handles {
            measured.extend(handle.join().map_err(|_| "run-up replay panicked")??);
        }
        Ok(measured)
    })
}

struct RunUpScore {
    id: usize,
    worst: f32,
    speeds: Vec<f32>,
}

fn run_up_input(row: &Candidate) -> (&[[f32; 5]], &[[f32; 2]], &[RouteEdit]) {
    (&row.track.road, &row.track.edges, &row.actions)
}

struct CachedRunUp {
    speeds: Option<Vec<f32>>,
    last_wave: usize,
}

type ScreenedRunUps = HashMap<ReplayKey, CachedRunUp>;

#[derive(Default)]
struct RunUpWork {
    cuda_rollouts: usize,
    cuda_batches: usize,
    matched_candidates: usize,
    cuda_cache_hits: usize,
    cuda_cache_hits_older_waves: usize,
    cuda_cache_peak_entries: usize,
    timing: ScreenTiming,
    rust_checks: usize,
    rust_cache_hits: usize,
    rust_replay_s: f64,
    terminal_refinement_candidates: usize,
}

fn unscreened_run_ups(keys: &[ReplayKey], previous: &ScreenedRunUps) -> Vec<usize> {
    let mut distinct = HashSet::new();
    keys.iter().enumerate().filter_map(|(id, key)|
        (!previous.contains_key(key) && distinct.insert(key)).then_some(id)).collect()
}

fn rank_run_up_scores(keys: Vec<ReplayKey>, evaluated: Vec<Option<Option<Vec<f32>>>>,
                      screened: &mut ScreenedRunUps, wave: usize, distinct: bool, work: &mut RunUpWork)
    -> Result<Vec<RunUpScore>, &'static str> {
    let mut matched = Vec::new();
    // Keep the search order and multiplicity, including repeated candidates.
    for (id, (key, measured)) in keys.into_iter().zip(evaluated).enumerate() {
        let scored = match screened.entry(key) {
            Entry::Occupied(entry) => {
                if distinct && entry.get().last_wave == wave { continue; }
                entry.into_mut()
            }
            Entry::Vacant(entry) => entry.insert(CachedRunUp {
                speeds: measured.ok_or("run-up wave omitted an unscreened candidate")?, last_wave: wave,
            }),
        };
        if wave - scored.last_wave > 1 { work.cuda_cache_hits_older_waves += 1; }
        scored.last_wave = wave;
        if let Some(speeds) = &scored.speeds {
            let worst = speeds.iter().copied().fold(f32::INFINITY, f32::min);
            matched.push(RunUpScore { id, worst, speeds: speeds.clone() });
        }
    }
    screened.retain(|_, entry| wave - entry.last_wave < SCREEN_CACHE_WAVES);
    work.cuda_cache_peak_entries = work.cuda_cache_peak_entries.max(screened.len());
    matched.sort_by(|a, b| b.worst.total_cmp(&a.worst).then(a.id.cmp(&b.id)));
    matched.truncate(RUN_UP_SURVIVORS);
    Ok(matched)
}

fn screen_run_up_at_gate(gpu: &mut ColdGpu, population: &[Candidate], gate_count: usize, releases: usize,
                         screened: &mut ScreenedRunUps, wave: usize, distinct: bool, work: &mut RunUpWork)
    -> Result<Vec<RunUpScore>, Box<dyn std::error::Error>> {
    let base = &population[0].track;
    let road = (&base.road[..], &base.edges[..]);
    let keys = population.iter().map(ReplayKey::new).collect::<Result<Vec<_>, _>>()?;
    let pending = unscreened_run_ups(&keys, screened);
    work.cuda_cache_hits += keys.len() - pending.len();
    let mut evaluated = vec![None; keys.len()];
    if !pending.is_empty() {
        let (outcomes, speeds, timing) = gpu.screen_flying_matched(road,
            pending.iter().map(|&id| run_up_input(&population[id])), gate_count as u32)?;
        if outcomes.len() != pending.len() * releases || speeds.len() != outcomes.len() {
            return Err("resident run-up did not return every matched trial".into());
        }
        work.matched_candidates += pending.len();
        work.cuda_rollouts += outcomes.len();
        work.cuda_batches += 1;
        work.timing.add(&timing);
        for ((id, rows), speeds) in pending.into_iter().zip(outcomes.chunks_exact(releases))
            .zip(speeds.chunks_exact(releases)) {
            let legal = rows.iter().all(|row| row.outcome.gates as usize == gate_count && row.outcome.off_asphalt == 0)
                && speeds.iter().all(|speed| speed.is_finite() && *speed > 0.);
            evaluated[id] = Some(legal.then(|| speeds.to_vec()));
        }
    }
    Ok(rank_run_up_scores(keys, evaluated, screened, wave, distinct, work)?)
}

fn losses_carried_to_finish<'a>(trace: &'a [RouteTrace], crossing: f32, distances: &[f64],
                                drive: &Drive, gravity: f64) -> Vec<&'a [RouteTrace]> {
    let finish = phase_to_metres(distances, crossing);
    let mut ranked: Vec<_> = trace.windows(32).take_while(|rows| rows[31].phase < crossing).filter_map(|rows| {
        let last = &rows[31];
        if !rows.iter().any(|row| row.speed * row.yaw_rate.abs() > 2.)
            || rows.iter().any(|row| row.gear != rows[0].gear || row.selected_gear != row.gear) {
            return None;
        }
        let centre = phase_to_metres(distances, (rows[0].command_phase + last.phase) * 0.5);
        let remaining = (finish - phase_to_metres(distances, last.phase)).max(0.);
        // Quadratic drag reduces a speed-squared advantage over the remaining distance.
        // This estimate chooses where to propose a change. The full rollout scores it.
        let weight = (-2. * drive.aero * remaining).exp();
        let score = weight * energy_shortfall(rows, drive, gravity)?;
        Some((score, centre, rows))
    }).collect();
    ranked.sort_by(|a, b| b.0.total_cmp(&a.0));
    let mut windows: Vec<(f64, &[RouteTrace])> = Vec::new();
    for (_, centre, rows) in ranked {
        let preview = 0.48 * f64::from(rows[0].speed);
        if windows.iter().all(|&(other, _)| (other - centre).abs() >= preview) {
            windows.push((centre, rows));
            if windows.len() == 2 { break; }
        }
    }
    windows.into_iter().map(|(_, rows)| rows).collect()
}

// The control preview needs a tangent at the finish. Extend only the last
// approach chord and its cross-section. The surveyed exit is outside this solve.
fn terminal_ribbon(mut ribbon: FlyingRibbon, last: usize) -> FlyingRibbon {
    ribbon.road.truncate(last + 1);
    ribbon.edges.truncate(last + 1);
    ribbon.surface.clear();
    let row = ribbon.road[last];
    let before = ribbon.road[last - 1];
    let delta = [row[0] - before[0], row[1] - before[1]];
    let spacing = delta[0].hypot(delta[1]);
    let preview = (60. / spacing.max(0.5)).ceil() as usize;
    for i in 1..=preview {
        let mut sample = row;
        sample[0] += delta[0] * i as f64;
        sample[1] += delta[1] * i as f64;
        ribbon.road.push(sample);
        ribbon.edges.push(ribbon.edges[last]);
    }
    ribbon
}

impl Scene {
    pub fn search_run_up(&self, encoded: &[u8], ribbon: FlyingRibbon, mut route: WholeRoute,
                         finish: usize, samples: &[([u32; 171], [f32; WHEELS])], budget_s: u64,
                         image: &Path) -> Result<RunUpReport, Box<dyn std::error::Error>> {
        if !self.asphalt_only || ribbon.incumbent_offsets.is_some() || !self.preview_tracking
            || ribbon.road.len() != ribbon.edges.len() || !(5..=900).contains(&budget_s)
            || finish == 0 || finish >= route.gates.len() || !route.plans.iter().all(Vec::is_empty) {
            return Err("a run-up search needs a raw survey, an ordered finish and a 5–900 s budget".into());
        }
        let began = Instant::now();
        let deadline = began + Duration::from_secs(budget_s);
        let refinement_from = began + Duration::from_secs(budget_s) / 2;
        route.gates.truncate(finish + 1);
        route.split_limit = None;
        route.shift_model.longitudinal = self.longitudinal_model()?;
        let crossing = gate_phases(&ribbon.road, &route.gates[finish]).next()
            .filter(|phase| *phase >= 2.).ok_or("the reference never reaches the run-up finish")?;
        let terminal = crossing.ceil() as usize;
        let ribbon = terminal_ribbon(ribbon, terminal);
        let n = ribbon.road.len();
        let bounds = ribbon.centre_bounds().ok_or("the car footprint exceeds the surveyed approach")?;
        let mut distances = vec![0.];
        for pair in ribbon.road.windows(2) {
            let metres = (pair[1][0] - pair[0][0]).hypot(pair[1][1] - pair[0][1]);
            distances.push(distances.last().unwrap() + metres);
        }
        let rng = self.state().roughness.rng;
        let brakes = self.brakes.as_ref().ok_or("the run-up needs calibrated brakes")?;
        let release = RouteRelease { rng, state: None, initial_pedal: 0., driver: None };
        let extra: Vec<_> = samples.iter().map(|(words, ramps)| RouteRelease {
            state: Some(State::from_native_words(words, rng, *ramps, brakes, 0.)), ..release.clone()
        }).collect();
        let device_releases: Vec<_> = extra.iter().map(|release| serde_json::json!({"state": release.state,
            "rng": release.rng, "initial_pedal": release.initial_pedal})).collect();
        let request = serde_json::to_vec(&serde_json::json!({"geometry": {"road": ribbon.road, "wheels": ribbon.wheels},
            "gates": route.gates, "shift_model": route.shift_model, "max_ticks": route.max_ticks,
            "wheel_streams": [rng], "additional_releases": device_releases, "finish_index": n - 1}))?;
        let mut gpu = ColdGpu::open_bytes(encoded, &request, image, false)?;
        gpu.set_flying_materials(self.road_material_mask.unwrap_or(1 << 1))?;
        gpu.set_flying_steering(self.adaptive_steering.then_some(self.adaptive_steering_from), true)?;
        let gate_count = route.gates.len();
        let releases = extra.len() + 1;
        let replay = |trial: &Candidate, release: &RouteRelease, trace: bool| {
            self.evaluate_policy_replay(&route, std::slice::from_ref(&trial.actions), &route.launches,
                trace.then_some(0), Some(release), None, Some(&trial.track), PolicyReplay::Timed(finish))
        };
        let gravity = f64::from(self.chassis.gravity[1].abs() / self.chassis.mass);
        let grip = [f64::from(self.side_grip) * gravity, f64::from(self.long_grip) * gravity];
        let drive = route.shift_model.seed_drive();
        let create = |mut offsets: Vec<f64>| {
            let terminal_offset = offsets[terminal];
            offsets[terminal + 1..].fill(terminal_offset);
            ribbon.candidate(offsets, grip, vec![0.; n], self.initial.position)
        };
        let full_power = [RouteEdit(0., n as f32 - 1., 1., 0., false, 0., 0., 0., None, None)];
        let mut population = Vec::new();
        for (stride, centering) in [(6, 0.0004), (10, 0.0001), (16, 0.002), (25, 0.006)] {
            let line = multiscale_offsets(&ribbon.road, &bounds, centering, stride);
            for bias in [-0.75_f64, -0.5, -0.2, 0., 0.2, 0.5, 0.75] {
                let offsets = line.iter().zip(&bounds).map(|(&side, &limits)|
                    side + bias.abs() * (limits[usize::from(bias > 0.)] - side)).collect();
                let trial = create(offsets);
                let mut powered = trial.clone();
                powered.actions = full_power.to_vec();
                population.extend([trial, powered]);
            }
        }
        let rank = |speeds: &[f64]| speeds.iter().copied().fold(f64::INFINITY, f64::min);
        let mut leaders: Vec<(f64, Candidate)> = Vec::new();
        let mut best: Option<(Candidate, Vec<f64>, Vec<f64>)> = None;
        let (mut waves, mut candidates) = (0, 0);
        let mut work = RunUpWork::default();
        let workers = std::thread::available_parallelism().map_or(1, usize::from).min(8);
        let mut confirmations: VecDeque<(ReplayKey, Option<Vec<(f64, f64)>>)> = VecDeque::new();
        let mut parent_traces: VecDeque<(ReplayKey, Vec<RouteTrace>)> = VecDeque::new();
        let mut screened = ScreenedRunUps::new();
        let mut terminal_refinement_s = None;
        loop {
            let ranked = screen_run_up_at_gate(&mut gpu, &population, gate_count, releases, &mut screened, waves,
                terminal_refinement_s.is_some(), &mut work)?;
            waves += 1;
            candidates += population.len();
            let mut shortlist = Vec::new();
            for score in ranked.iter().take(6) {
                if best.as_ref().is_some_and(|(_, old, _)|
                    f64::from(score.worst) + ENTRY_SPEED_TOLERANCE_M_S <= rank(old)) { break; }
                if Instant::now() >= deadline { break; }
                shortlist.push((score, ReplayKey::new(&population[score.id])?));
            }
            let mut queued = HashSet::new();
            let pending: Vec<_> = shortlist.iter().filter(|(_, key)|
                !touch_replay(&mut confirmations, key) && queued.insert(key)).collect();
            work.rust_cache_hits += shortlist.len() - pending.len();
            let jobs: Vec<_> = pending.iter().flat_map(|(score, _)| {
                let trial = &population[score.id];
                std::iter::once(&release).chain(&extra).zip(&score.speeds)
                    .map(move |(start, &expected)| (trial, start, expected))
            }).collect();
            let clock = Instant::now();
            let measured = measure_run_up_wave(&jobs, workers, |&(trial, start, expected)| {
                let rows = replay(trial, start, false)?;
                let row = &rows[0];
                Ok(row.start_crossing_speed_m_s.zip(row.time_s).filter(|(speed, _)| row.first_off_asphalt.is_none()
                    && (speed - f64::from(expected)).abs() <= ENTRY_SPEED_TOLERANCE_M_S))
            })?;
            work.rust_checks += jobs.len();
            work.rust_replay_s += clock.elapsed().as_secs_f64();
            for ((_, key), measured) in pending.into_iter().zip(measured.chunks_exact(releases)) {
                remember(&mut confirmations, (key.clone(), measured.iter().copied().collect::<Option<Vec<_>>>()));
            }
            // Commit improvements in the original order regardless of worker completion order.
            for (RunUpScore { id, worst, .. }, key) in &shortlist {
                if best.as_ref().is_some_and(|(_, old, _)| f64::from(*worst) + ENTRY_SPEED_TOLERANCE_M_S <= rank(old)) { break; }
                let Some((_, Some(measured))) = confirmations.iter().find(|(old, _)| old == key) else { continue; };
                let (measured, times): (Vec<_>, Vec<_>) = measured.iter().copied().unzip();
                if best.as_ref().is_none_or(|(_, old, _)| rank(&measured) > rank(old)) {
                    eprintln!("Run-up: {:.3} km/h worst of {} releases, {candidates} CUDA candidates",
                        rank(&measured) * 3.6, releases);
                    best = Some((population[*id].clone(), measured, times));
                }
            }
            for RunUpScore { id, worst, .. } in ranked {
                if leaders.iter().all(|(_, old)| distinct_opening(&population[id], old, terminal, 0.20)
                    || old.actions != population[id].actions && old.offsets == population[id].offsets) {
                    leaders.push((f64::from(worst), population[id].clone()));
                }
            }
            leaders.sort_by(|a, b| b.0.total_cmp(&a.0));
            leaders.truncate(6);
            if Instant::now() >= deadline { break; }
            if leaders.is_empty() { return Err("the initial field found no legal crossing on the measured releases".into()); }
            if terminal_refinement_s.is_none() && Instant::now() >= refinement_from
                && let Some((_, speeds, _)) = &best {
                let elapsed = began.elapsed().as_secs_f64();
                terminal_refinement_s = Some(elapsed);
                eprintln!("Run-up terminal refinement from {:.3} km/h at {:.3} s", rank(speeds) * 3.6, elapsed);
            }
            let frontier = best.iter().map(|(trial, _, _)| trial).chain(leaders.iter().map(|(_, trial)| trial));
            let mut parents = Vec::new();
            for trial in frontier {
                let key = ReplayKey::new(trial)?;
                if terminal_refinement_s.is_some() && parents.iter().any(|(_, existing)| existing == &key) { continue; }
                parents.push((trial, key));
                if parents.len() == 5 { break; }
            }
            let mut queued = HashSet::new();
            let pending: Vec<_> = parents.iter().filter(|(_, key)|
                !touch_replay(&mut parent_traces, key) && queued.insert(key)).collect();
            work.rust_cache_hits += parents.len() - pending.len();
            let clock = Instant::now();
            let traces = measure_run_up_wave(&pending, workers, |&&(trial, _)| {
                let mut rows = replay(trial, &release, true)?;
                Ok(rows.remove(0).trace.unwrap_or_default())
            })?;
            work.rust_checks += pending.len();
            work.rust_replay_s += clock.elapsed().as_secs_f64();
            for ((_, key), trace) in pending.into_iter().zip(traces) {
                remember(&mut parent_traces, (key.clone(), trace));
            }
            let mut revised = Vec::new();
            for (parent, (trial, key)) in parents.iter().enumerate() {
                let (_, trace) = parent_traces.iter().find(|(old, _)| old == key)
                    .ok_or("the run-up wave needs its parent trace")?;
                approach_shift_trials(&mut revised, trial, trace, crossing);
                if let Some(loss) = approach_energy_loss(trace, crossing) {
                    smooth_power_line(&mut revised, &ribbon, trial, &bounds, &distances, loss, grip[1],
                        self.initial.position, [0.7, 1., 1.5][waves % 3]);
                }
                if parent == 0 && terminal_refinement_s.is_some() {
                    for loss in losses_carried_to_finish(trace, crossing, &distances, &drive, gravity) {
                        let first = &loss[0];
                        let end = loss.last().unwrap();
                        let centre = phase_to_metres(&distances, (first.command_phase + end.phase) * 0.5);
                        let speed = f64::from(first.speed);
                        let horizon = 0.48 * speed + speed * speed / (3. * grip[1].max(1.));
                        for scale in [0.65, 1., 1.45] {
                            let Some(offsets) = bridge_line(&ribbon, trial, &bounds, &distances[..=terminal],
                                centre, scale * horizon) else { continue; };
                            let mut child = create(offsets);
                            child.actions = trial.actions.clone();
                            revised.push(child);
                            work.terminal_refinement_candidates += 1;
                        }
                    }
                }
                for member in 0..26 {
                    let sequence = waves * 13 + parent * 7 + member;
                    let center = distances[terminal] * ((sequence as f64 * 0.618_033_988_75).fract());
                    let radius = [24., 44., 75., 120., 180.][sequence % 5];
                    let side = usize::from(sequence % 2 != 0);
                    let strength = [0.06, 0.15, 0.30, 0.52][(sequence / 2) % 4];
                    let mut line = trial.offsets.clone();
                    for (i, weight) in window(&distances, center, radius) {
                        line[i] += strength * weight * (bounds[i][side] - line[i]);
                    }
                    let mut child = create(line);
                    child.actions = if member % 2 == 0 { trial.actions.clone() } else { full_power.to_vec() };
                    revised.push(child);
                }
            }
            revised.retain(|trial| valid_route_edits(&trial.actions, n as f32 - 1.,
                route.shift_model.gear_count, route.max_ticks));
            if revised.is_empty() { return Err("run-up search exhausted its valid proposals".into()); }
            population = revised;
            if Instant::now() >= deadline { break; }
        }
        let (winner, speeds, times) = best.ok_or("no run-up passed both CUDA and Rust")?;
        Ok(RunUpReport { road: winner.track.road, edges: winner.track.edges, actions: winner.actions,
            longitudinal: route.shift_model.longitudinal, speeds_kmh: speeds.iter().map(|speed| speed * 3.6).collect(),
            run_up_s: times, gates: gate_count, candidates, cuda_rollouts: work.cuda_rollouts,
            cuda_batches: work.cuda_batches, proposal_waves: waves, matched_candidates: work.matched_candidates,
            cuda_cache_hits: work.cuda_cache_hits, cuda_cache_hits_older_waves: work.cuda_cache_hits_older_waves,
            cuda_cache_peak_entries: work.cuda_cache_peak_entries, cuda_kernel_s: work.timing.kernel_sync_s,
            rust_checks: work.rust_checks,
            rust_cache_hits: work.rust_cache_hits, rust_replay_s: work.rust_replay_s, rust_workers: workers,
            terminal_refinement_s, terminal_refinement_candidates: work.terminal_refinement_candidates,
            search_s: began.elapsed().as_secs_f64() })
    }
}

#[test]
fn terminal_ribbon_uses_only_the_approach_to_extend_the_tangent() {
    let rows = vec![[0., 0., 0., -1., 30.], [2., 0., 0., -1., 30.], [4., 7., 1., 0., 5.]];
    let ribbon = FlyingRibbon { road: rows.clone(), edges: vec![[-2., 3.], [-3., 4.], [-1., 1.]],
        wheels: [[0.; 2]; WHEELS], surface: Vec::new(), incumbent_offsets: None };
    let terminal = terminal_ribbon(ribbon, 1);
    assert_eq!(terminal.road[..2], rows[..2]);
    assert_eq!(terminal.road[2], [4., 0., 0., -1., 30.]);
    assert!(terminal.edges[2..].iter().all(|edge| *edge == [-3., 4.]));
}

#[test]
fn reuse_only_exact_scores_and_rejections() {
    let key = |x: f32, action| ReplayKey::from_bits(vec![[x.to_bits(), 0, 0, 0, 0]], Vec::new(), vec![action]);
    let mut screened = ScreenedRunUps::new();
    let mut work = RunUpWork::default();
    rank_run_up_scores(vec![key(0., 0), key(1., 0), key(2., 0)],
        vec![Some(None), Some(Some(vec![60.])), Some(Some(vec![70.]))], &mut screened, 0, false, &mut work).unwrap();
    let keys = vec![key(0., 0), key(-0., 0), key(-0., 0), key(1., 0), key(1., 1)];
    assert_eq!(unscreened_run_ups(&keys, &screened), [1, 4]);
    let scores = rank_run_up_scores(keys, vec![None, Some(Some(vec![61.])), None, None, Some(None)],
        &mut screened, 2, false, &mut work).unwrap();
    assert_eq!(scores.iter().map(|score| score.id).collect::<Vec<_>>(), [1, 2, 3]);
    assert_eq!(work.cuda_cache_hits_older_waves, 2);
    let scores = rank_run_up_scores(vec![key(1., 0), key(1., 0), key(-0., 0)], vec![None; 3],
        &mut screened, 3, true, &mut work).unwrap();
    assert_eq!(scores.iter().map(|score| score.id).collect::<Vec<_>>(), [2, 0]);
    rank_run_up_scores(Vec::new(), Vec::new(), &mut screened, SCREEN_CACHE_WAVES, true, &mut work).unwrap();
    assert_eq!(unscreened_run_ups(&[key(0., 0), key(1., 0), key(2., 0)], &screened), [2]);

    let mut collision = key(1., 1);
    collision.digest = key(1., 0).digest;
    assert_eq!(unscreened_run_ups(&[collision, key(1., 0)], &screened), [0]);
}

#[test]
fn parallel_measurements_preserve_job_order() {
    let jobs = [6, 2, 8, 1, 0, 4, 3];
    assert_eq!(measure_run_up_wave(&jobs, 3, |job| Ok(job * 2)).unwrap(), [12, 4, 16, 2, 0, 8, 6]);
}

#[test]
fn a_cached_replay_used_in_this_wave_survives_new_results() {
    let mut cache: VecDeque<_> = (0..REPLAY_CACHE_SIZE).map(|id| (id, ())).collect();
    assert!(touch_replay(&mut cache, &0));
    remember(&mut cache, (REPLAY_CACHE_SIZE, ()));
    assert!(!touch_replay(&mut cache, &1));
    assert!(touch_replay(&mut cache, &0));
}
