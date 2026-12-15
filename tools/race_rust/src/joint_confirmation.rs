use super::*;
use std::fs::{File, OpenOptions};
use std::path::PathBuf;
use std::sync::Condvar;

struct Trial {
    id: usize,
    policy: Policy,
    gpu_times: Vec<f64>,
    cpu_times: Vec<f64>,
    gpu_tracking: Option<TrackingScore>,
    cpu_tracking: Option<TrackingScore>,
    balance: f64,
    nominal: Score,
    measuring_shape: bool,
    shape: Option<joint_shape::Measurement>,
}

impl Trial {
    fn compare(&self, other: &Self) -> std::cmp::Ordering {
        (if self.gpu_tracking.is_some() && other.gpu_tracking.is_some() {
            self.balance.total_cmp(&other.balance)
        } else { std::cmp::Ordering::Equal })
            .then(other.measuring_shape.cmp(&self.measuring_shape))
            .then_with(|| aggressive::compare_flying_times(&self.gpu_times, &other.gpu_times))
            .then(self.id.cmp(&other.id))
    }
}

#[derive(Default)]
struct State {
    pending: Vec<Trial>,
    closed: bool,
    submitted: usize,
    finished: usize,
    work: Work,
}

impl State {
    fn order(&mut self) {
        self.pending.sort_unstable_by(|a, b| b.compare(a));
    }

    fn ahead(&self, trial: &Trial) -> bool {
        self.pending.last().is_some_and(|next| next.compare(trial).is_lt())
    }

    fn may_improve_incumbent(&self, trial: &Trial) -> bool {
        self.work.finish_archive.may_improve(trial.cpu_tracking, trial.cpu_times.iter().sum())
    }
}

#[derive(Default)]
pub(super) struct Queue {
    state: Mutex<State>,
    ready: Condvar,
}

impl Queue {
    pub(super) fn new(capture_parity: bool) -> Self {
        let state = State { work: Work { capture_parity, ..Default::default() }, ..Default::default() };
        Self { state: Mutex::new(state), ready: Condvar::new() }
    }

    pub(super) fn snapshot(&self) -> Option<(usize, usize)> {
        let state = self.state.try_lock().ok()?;
        Some((state.work.cpu_rollouts, state.submitted - state.finished))
    }

    pub(super) fn submit(&self, policies: &[Policy], scores: &[Option<Score>], releases: usize, shape_nominees: &[usize]) -> usize {
        let mut state = self.state.lock().unwrap();
        let ranked = rank_finishes(scores, releases);
        let count = ranked.len();
        for finish in ranked {
            let id = state.submitted;
            state.submitted += 1;
            state.pending.push(Trial { id, policy: policies[finish.id].clone(), gpu_times: finish.times,
                cpu_times: Vec::new(), gpu_tracking: finish.tracking, cpu_tracking: None, balance: finish.balance,
                nominal: scores[finish.id * releases].unwrap(),
                measuring_shape: shape_nominees.contains(&finish.id), shape: None });
        }
        state.order();
        self.ready.notify_all();
        count
    }

    pub(super) fn close(&self, drain: bool) {
        let mut state = self.state.lock().unwrap();
        state.closed = true;
        if !drain { state.pending.clear(); }
        self.ready.notify_all();
    }

    pub(super) fn update_best(&self, best: &mut Option<Incumbent>) {
        let state = self.state.lock().unwrap();
        *best = state.work.finish_archive.best().cloned();
    }

    pub(super) fn finish(&self, best: &mut Option<Incumbent>, work: &mut Work) {
        let mut state = self.state.lock().unwrap();
        *best = state.work.finish_archive.best().cloned();
        work.cpu_rollouts += state.work.cpu_rollouts;
        work.cpu_s += state.work.cpu_s;
        work.full_cpu_tested += state.work.full_cpu_tested;
        if state.work.max_finish_time_error_s > work.max_finish_time_error_s {
            work.max_finish_time_error_s = state.work.max_finish_time_error_s;
            work.parity = state.work.parity.take();
        }
        work.confirmation_unfinished = state.submitted - state.finished;
        work.confirmation_switches = state.work.confirmation_switches;
        work.first_confirmed_s = state.work.first_confirmed_s;
        work.shape_confirmed = state.work.shape_confirmed;
        work.shape_archive = std::mem::take(&mut state.work.shape_archive);
        work.finish_archive = std::mem::take(&mut state.work.finish_archive);
    }

    pub(super) fn shape_parent(&self) -> Option<(Policy, Vec<f64>)> {
        self.state.lock().unwrap().work.shape_archive.parent()
    }

    pub(super) fn selective_parent(&self, ordinary: &[Policy], ranges: &[std::ops::Range<usize>])
        -> Option<joint_shape::SelectiveParent>
    {
        self.state.lock().unwrap().work.shape_archive.selective_parent(ordinary, ranges)
    }

    pub(super) fn confirm(&self, scene: &Scene, route: &WholeRoute, releases: &[RouteRelease],
                          start: Option<usize>, began: Instant, deadline: Instant) -> Result<(), String> {
        while let Some(mut trial) = self.next(deadline) {
            loop {
                let i = trial.cpu_times.len();
                if Instant::now() >= deadline { return Ok(()); }
                let mut measured = Work::default();
                let result = replay(scene, route, &trial.policy, &releases[i], start, trial.measuring_shape, &mut measured)
                    .map_err(|error| error.to_string())?;
                let finished_at = Instant::now();
                let valid = result.time_s.map(|time| time - result.start_crossing_s.unwrap_or(0.))
                    .filter(|&time| time.is_finite() && time > 0. && result.first_off_asphalt.is_none()
                        && result.gates_crossed == route.gates.len() && (start.is_none() || result.start_crossing_s.is_some()));
                if valid.is_some() && trial.measuring_shape {
                    joint_shape::Measurement::include(&mut trial.shape, &result, scene, &releases[i], route, start);
                }
                let mut state = self.state.lock().unwrap();
                state.work.cpu_rollouts += measured.cpu_rollouts;
                state.work.cpu_s += measured.cpu_s;
                state.work.full_cpu_tested += usize::from(i == 0);
                if finished_at > deadline { return Ok(()); }
                let Some(time) = valid else { state.finished += 1; break; };
                state.work.note_finish_error(&trial.policy, i, trial.gpu_times[i], time);
                trial.cpu_times.push(time);
                if trial.gpu_tracking.is_some() {
                    trial.cpu_tracking = worst_tracking(trial.cpu_tracking,
                        Some(result.tracking.ok_or("missing Rust tracking score")?));
                }
                if trial.cpu_times.len() == releases.len() {
                    state.finished += 1;
                    let elapsed = finished_at.duration_since(began).as_secs_f64();
                    let first = state.work.first_confirmed_s.get_or_insert(elapsed);
                    *first = first.min(elapsed);
                    if let Some(shape) = trial.shape.filter(|row| row.complete(releases.len())) {
                        state.work.shape_confirmed += 1;
                        state.work.shape_archive.retain(&trial.policy, &trial.cpu_times, shape);
                    }
                    trial.nominal.tracking = trial.cpu_tracking;
                    state.work.finish_archive.retain(trial.policy, trial.cpu_times, trial.nominal);
                    break;
                }
                // Every remaining complete release contributes positive time.
                if !trial.measuring_shape && !state.may_improve_incumbent(&trial) {
                    state.finished += 1;
                    break;
                }
                if state.ahead(&trial) {
                    let next = state.pending.pop().unwrap();
                    state.pending.push(std::mem::replace(&mut trial, next));
                    state.order();
                    state.work.confirmation_switches += 1;
                }
            }
        }
        Ok(())
    }

    fn next(&self, deadline: Instant) -> Option<Trial> {
        let state = self.state.lock().unwrap();
        let (mut state, _) = self.ready.wait_timeout_while(state, deadline.saturating_duration_since(Instant::now()),
            |state| state.pending.is_empty() && !state.closed).unwrap();
        if Instant::now() < deadline { state.pending.pop() } else { None }
    }
}

pub(super) struct Evidence {
    dir: Option<PathBuf>,
    scores: Option<File>,
    last: Option<Vec<f64>>,
    exports: usize,
}

impl Evidence {
    pub(super) fn open() -> SearchResult<Self> {
        let dir = std::env::var_os("MML_JOINT_EVIDENCE").map(PathBuf::from);
        let scores = dir.as_ref().map(|dir| OpenOptions::new().write(true).create_new(true)
            .open(dir.join("matched-scores.jsonl"))).transpose()?;
        Ok(Self { dir, scores, last: None, exports: 0 })
    }

    pub(super) fn capture_parity(&self) -> bool {
        self.dir.is_some() && std::env::var_os("MML_JOINT_PARITY").is_some()
    }

    pub(super) fn parity(&self, scene: &Scene, gpu: &mut ColdGpu, route: &WholeRoute, releases: &[RouteRelease],
                         start: Option<usize>, witness: &ParityWitness) -> SearchResult<()> {
        let Some(dir) = &self.dir else { return Ok(()); };
        let report = Self::trace_parity(scene, gpu, route, releases, start, witness)?;
        let file = File::options().write(true).create_new(true).open(dir.join("finish-parity.json"))?;
        let mut writer = std::io::BufWriter::new(file);
        serde_json::to_writer(&mut writer, &report)?;
        writer.flush()?;
        Ok(())
    }

    pub(super) fn trace_parity(scene: &Scene, gpu: &mut ColdGpu, route: &WholeRoute, releases: &[RouteRelease],
                               start: Option<usize>, witness: &ParityWitness) -> SearchResult<serde_json::Value> {
        let ParityWitness { policy, release_index, cuda_s, rust_s } = witness;
        let release = &releases[*release_index];
        let mut initial = release.state.clone().unwrap_or_else(|| scene.state());
        initial.roughness.rng = release.rng;
        let input = serde_json::json!({"state": initial, "initial_pedal": release.initial_pedal});
        let cpu = replay(scene, route, policy, release, start, true, &mut Work::default())?;
        let mut trace = Vec::new();
        let mut cuda = None;
        // The observed kernel uses the preview tracker with adaptive steering disabled.
        if scene.preview_tracking && !scene.adaptive_steering {
            let (outcomes, mut steps, _) = gpu.screen_observed_preview(&policy.track.road, &policy.track.edges,
                std::slice::from_ref(&policy.actions), &input, joint_release_driver(release),
                &[PreviewAction::default()], None, route.steering_transition, true)?;
            let result = outcomes[0].outcome;
            steps.truncate(result.tick as usize);
            let mut gate = 0;
            let mut previous = [initial.position[0], initial.position[2]];
            let mut start_time = None;
            for (tick, step) in steps.iter().enumerate() {
                let [x, _, z] = step.xyz;
                if let Some(fraction) = route.gates[gate].crossing(previous, [x, z]) {
                    if start == Some(gate) { start_time = Some((tick as f64 + fraction) * STEP); }
                    gate += 1;
                    if gate == route.gates.len() { break; }
                }
                previous = [x, z];
            }
            cuda = Some(serde_json::json!({"gates": result.gates, "tick": result.tick, "off_asphalt": result.off_asphalt,
                "start_s": start_time, "finish_s": result.time_s}));
            trace = steps;
        }
        Ok(serde_json::json!({"release_index": release_index,
            "rust_timed_s": rust_s, "cuda_timed_s": cuda_s, "rust_trace_start_s": cpu.start_crossing_s, "cuda_observed": cuda,
            "route": {"road": policy.track.road, "edges": policy.track.edges, "actions": policy.actions},
            "rust_trace": cpu, "cuda_trace": trace}))
    }

    pub(super) fn scores(&mut self, scores: &[Option<Score>], releases: usize, began: Instant) -> SearchResult<()> {
        if let Some(file) = &mut self.scores {
            let times: Vec<_> = scores.iter().map(|score| score.map(|score| score.time)).collect();
            serde_json::to_writer(&mut *file, &serde_json::json!({"search_s": began.elapsed().as_secs_f64(),
                "matched_times_s": times.chunks_exact(releases).collect::<Vec<_>>()}))?;
            file.write_all(b"\n")?;
        }
        Ok(())
    }

    pub(super) fn shape_finalists(&self, archive: &joint_shape::Archive, gear_unlock_ticks: [u32; 8]) -> SearchResult<()> {
        let Some(dir) = &self.dir else { return Ok(()); };
        let file = File::options().write(true).create_new(true).open(dir.join("shape-finalists.json"))?;
        let mut out = std::io::BufWriter::new(file);
        let rows: Vec<_> = archive.finalists.iter().map(|row| serde_json::json!({"shape": row.shape,
            "protected_parent": archive.protected == Some(row.id),
            "road": row.policy.track.road, "edges": row.policy.track.edges, "plan": row.policy.actions,
            "times_s": row.times, "gear_unlock_ticks": gear_unlock_ticks})).collect();
        serde_json::to_writer(&mut out, &rows)?;
        out.flush()?;
        Ok(())
    }

    pub(super) fn control_family_finalists(&self, families: &[ControlFamily], gear_unlock_ticks: [u32; 8]) -> SearchResult<()> {
        let Some(dir) = self.dir.as_ref().filter(|_| families.len() > 1) else { return Ok(()); };
        let path = dir.join("matched-control-finalists.json");
        let mut writer = std::io::BufWriter::new(File::options().write(true).create_new(true).open(path)?);
        let rows: Vec<_> = families.iter().enumerate().map(|(i, family)| serde_json::json!({
            "family": i, "road": family.parent.track.road, "edges": family.parent.track.edges,
            "plan": family.parent.actions, "control": family.report, "gear_unlock_ticks": gear_unlock_ticks,
        })).collect();
        serde_json::to_writer(&mut writer, &rows)?;
        writer.flush()?;
        Ok(())
    }

    pub(super) fn tracking_candidates(&self, field: &[Policy], ranked: &[FinishScore], ids: std::ops::Range<usize>)
        -> SearchResult<()>
    {
        let Some(dir) = &self.dir else { return Ok(()); };
        let mut file = OpenOptions::new().write(true).create_new(true).open(dir.join("tracking-seeds.json"))?;
        let rows: Vec<_> = ranked.iter().filter(|row| ids.contains(&row.id)).map(|row| {
            let policy = &field[row.id];
            serde_json::json!({"id": row.id, "road": policy.track.road, "edges": policy.track.edges,
                "plan": policy.actions, "times_s": row.times})
        }).collect();
        serde_json::to_writer(&mut file, &rows)?;
        Ok(())
    }

    pub(super) fn chord_candidates(&self, field: &[Policy], scores: &[Option<Score>], releases: usize, first: usize,
                                   geometry: &[joint_chords::Geometry]) -> SearchResult<()> {
        let Some(dir) = &self.dir else { return Ok(()); };
        let file = OpenOptions::new().write(true).create_new(true).open(dir.join("chord-seeds.json"))?;
        let records = geometry.iter().enumerate().map(|(index, geometry)| {
            let id = first + index;
            let policy = &field[id];
            let times: Vec<_> = scores[id * releases..(id + 1) * releases].iter()
                .map(|score| score.map(|score| score.time)).collect();
            let mut record = serde_json::to_value(geometry)?;
            record["id"] = id.into();
            record["road"] = serde_json::to_value(&policy.track.road)?;
            record["edges"] = serde_json::to_value(&policy.track.edges)?;
            record["plan"] = serde_json::to_value(&policy.actions)?;
            record["times_s"] = serde_json::to_value(times)?;
            Ok::<_, serde_json::Error>(record)
        }).collect::<Result<Vec<_>, _>>()?;
        serde_json::to_writer(file, &records)?;
        Ok(())
    }

    pub(super) fn incumbent(&mut self, best: &Option<Incumbent>, began: Instant,
                            gear_unlock_ticks: [u32; 8]) -> SearchResult<()> {
        let (Some(dir), Some((policy, times, nominal))) = (&self.dir, best) else { return Ok(()); };
        if self.last.as_ref() == Some(times) { return Ok(()); }
        let path = dir.join(format!("confirmed-{:04}.json", self.exports));
        let temporary = path.with_extension("partial");
        let mut file = OpenOptions::new().write(true).create_new(true).open(&temporary)?;
        serde_json::to_writer(&mut file, &serde_json::json!({"search_s": began.elapsed().as_secs_f64(),
            "road": policy.track.road, "edges": policy.track.edges, "plan": policy.actions, "times_s": times,
            "gpu_time_s": nominal.time, "entry_kmh": nominal.entry * 3.6,
            "worst_rust_tracking": nominal.tracking, "gear_unlock_ticks": gear_unlock_ticks}))?;
        file.flush()?;
        drop(file);
        std::fs::rename(temporary, path)?;
        self.last = Some(times.clone());
        self.exports += 1;
        Ok(())
    }

    pub(super) fn finish_frontier(&self, archive: &FinishArchive) -> SearchResult<()> {
        let Some(dir) = &self.dir else { return Ok(()); };
        let file = OpenOptions::new().write(true).create_new(true).open(dir.join("finish-frontier.json"))?;
        let mut out = std::io::BufWriter::new(file);
        let balance = FinishBalance::observed(archive.rows.iter().map(|(_, times, score)| (score.tracking, times.as_slice())));
        let rows: Vec<_> = archive.rows.iter().map(|(policy, times, score)| serde_json::json!({
            "road": policy.track.road, "edges": policy.track.edges, "plan": policy.actions,
            "times_s": times, "worst_rust_tracking": score.tracking,
            "relative_loss": balance.score(score.tracking, times) - 1.,
        })).collect();
        serde_json::to_writer(&mut out, &rows)?;
        out.flush()?;
        Ok(())
    }
}
