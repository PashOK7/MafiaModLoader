use super::*;
use crate::rollout::confirmation_audit::{Confirmation, RankedPolicy, ReleaseOutcome, compare_rank, rank};
use serde_json::Value;
use std::mem::size_of;
use std::path::Path;
use std::sync::{Condvar, Mutex};

const STREAM_NON_BLOCKING: u32 = 1;
const CUDA_NOT_READY: i32 = 600;
const BLOCK: u32 = 32;
const DEADLINES_MS: [u64; 7] = [250, 500, 1000, 2500, 5000, 7500, 10_000];

unsafe extern "system" {
    fn cuStreamCreate(stream: *mut Handle, flags: u32) -> i32;
    fn cuStreamDestroy_v2(stream: Handle) -> i32;
    fn cuStreamSynchronize(stream: Handle) -> i32;
    fn cuStreamQuery(stream: Handle) -> i32;
    fn cuMemAllocHost_v2(address: *mut Handle, bytes: usize) -> i32;
    fn cuMemFreeHost(address: Handle) -> i32;
    fn cuMemcpyDtoHAsync_v2(host: Handle, device: u64, bytes: usize, stream: Handle) -> i32;
}

struct Stream(Handle);

impl Stream {
    fn open() -> io::Result<Self> {
        let mut handle = null_mut();
        unsafe { check(cuStreamCreate(&mut handle, STREAM_NON_BLOCKING), "open rollout stream")?; }
        Ok(Self(handle))
    }
}

impl Drop for Stream {
    fn drop(&mut self) {
        unsafe {
            // Both the kernel and the DMA must finish before the job releases their buffers.
            cuStreamSynchronize(self.0);
            cuStreamDestroy_v2(self.0);
        }
    }
}

struct Pinned(Handle);

impl Pinned {
    fn allocate(bytes: usize) -> io::Result<Self> {
        let mut address = null_mut();
        unsafe { check(cuMemAllocHost_v2(&mut address, bytes), "allocate pinned rollout readback")?; }
        Ok(Self(address))
    }
}

impl Drop for Pinned {
    fn drop(&mut self) { unsafe { cuMemFreeHost(self.0); } }
}

struct Job {
    // Rust drops fields in order. Drain the stream before freeing any of these buffers.
    stream: Stream,
    host: Pinned,
    input: DeviceBuffer,
    output: DeviceBuffer,
    _profiles: DeviceBuffer,
    _edits: DeviceBuffer,
    ids: Vec<usize>,
    count: u32,
    kernel: Handle,
    branch: bool,
    pending: bool,
    label: &'static str,
}

impl Job {
    fn prepare(gpu: &mut ColdGpu, field: &Value, ids: Vec<usize>, label: &'static str, branch: bool) -> Result<Self> {
        let packet = profile::packet(field, &ids, branch)?;
        if gpu.data.update_field(&packet)? {
            return Err("independent delivery expects shared road and edges".into());
        }
        let profiles = DeviceBuffer::from_slice(&gpu.data.profiles)?;
        let edits = DeviceBuffer::from_slice(&gpu.data.edits)?;
        gpu.batch.profiles = Buffer { pointer: profiles.address, len: gpu.data.profiles.len() };
        gpu.batch.edits = Buffer { pointer: edits.address, len: gpu.data.edits.len() };
        let input = DeviceBuffer::from_slice(std::slice::from_ref(&gpu.batch))?;
        let count = u32::try_from(ids.len().checked_mul(gpu.batch.releases.len).ok_or("rollout count overflow")?)?;
        let record_bytes = if branch { size_of::<BranchOutcome>() } else { size_of::<Outcome>() };
        let bytes = (count as usize).checked_mul(record_bytes).ok_or("readback size overflow")?;
        let output = DeviceBuffer::allocate(bytes)?;
        let host = Pinned::allocate(bytes)?;
        let kernel = if branch { gpu.branch_kernels.ok_or("missing branch kernels")?.1 } else { gpu.kernel };
        Ok(Self { stream: Stream::open()?, host, input, output, _profiles: profiles, _edits: edits,
            ids, count, kernel, branch, pending: false, label })
    }

    fn submit(&mut self, prefix: Option<&DeviceBuffer>, capture: Option<(Handle, u32)>) -> Result<()> {
        if self.pending { return Err("rollout stream already owns an unfinished job".into()); }
        let mut input = self.input.address;
        let mut output = self.output.address;
        let mut count = self.count;
        let mut prefix = if self.branch { prefix.ok_or("missing rollout prefixes")?.address } else { 0 };
        if self.branch && let Some((kernel, mut releases)) = capture {
            let mut args = [(&mut input as *mut u64).cast(), (&mut prefix as *mut u64).cast(),
                            (&mut releases as *mut u32).cast()];
            unsafe {
                check(cuLaunchKernel(kernel, releases, 1, 1, 1, 1, 1, 0, self.stream.0,
                    args.as_mut_ptr(), null_mut()), "queue CUDA prefix capture")?;
            }
        }
        let mut args = vec![(&mut input as *mut u64).cast()];
        if self.branch { args.push((&mut prefix as *mut u64).cast()); }
        args.extend([(&mut output as *mut u64).cast(), (&mut count as *mut u32).cast()]);
        unsafe {
            check(cuLaunchKernel(self.kernel, count.div_ceil(BLOCK), 1, 1, BLOCK, 1, 1, 0, self.stream.0,
                args.as_mut_ptr(), null_mut()), "queue CUDA rollouts")?;
            check(cuMemcpyDtoHAsync_v2(self.host.0, self.output.address, self.output.bytes, self.stream.0),
                "queue pinned rollout readback")?;
        }
        self.pending = true;
        Ok(())
    }

    fn poll(&mut self, fallback: &[usize], releases: usize) -> Result<Option<Vec<Outcome>>> {
        if !self.pending { return Ok(None); }
        let code = unsafe { cuStreamQuery(self.stream.0) };
        if code == CUDA_NOT_READY { return Ok(None); }
        check(code, "complete CUDA rollout stream")?;
        self.pending = false;
        // A successful stream query completes the pinned readback. CUDA and Rust share
        // the repr(C) outcome layouts, which contain only numeric fields.
        let outcomes = if self.branch {
            let records = unsafe { std::slice::from_raw_parts(self.host.0.cast::<BranchOutcome>(), self.count as usize) };
            for (record, &id) in records.chunks_exact(releases).zip(&self.ids) {
                if fallback.contains(&id) && record.iter().any(|row| row.skipped_ticks != 0) {
                    return Err("changed launch reused a checkpoint".into());
                }
            }
            records.iter().map(|record| record.outcome).collect()
        } else {
            unsafe { std::slice::from_raw_parts(self.host.0.cast::<Outcome>(), self.count as usize).to_vec() }
        };
        Ok(Some(outcomes))
    }
}

#[derive(Default)]
struct Queue {
    ready: Vec<ConfirmationTask>,
    closed: bool,
}

impl Queue {
    fn sort(&mut self) {
        self.ready.sort_unstable_by(|a, b| compare_rank(&b.rank, &a.rank));
    }

    fn reconsider(&mut self, current: &mut ConfirmationTask) -> bool {
        if self.ready.last().is_none_or(|next| !compare_rank(&next.rank, &current.rank).is_lt()) {
            return false;
        }
        let next = self.ready.pop().unwrap();
        self.ready.push(std::mem::replace(current, next));
        self.sort();
        true
    }
}

struct ConfirmationTask {
    rank: RankedPolicy,
    rows: Vec<ReleaseOutcome>,
    began: Option<f64>,
}

struct Checked {
    id: usize,
    rows: Vec<ReleaseOutcome>,
    began: f64,
    finished: f64,
}

struct Pass<'a> {
    confirmation: &'a Confirmation,
    oracle: &'a [Outcome],
    fallback: &'a [usize],
    releases: usize,
    gates: usize,
}

fn score(row: &Outcome) -> ReleaseOutcome {
    ((row.time_s > 0. && row.time_s.is_finite()).then_some(row.time_s), row.gates as usize, row.off_asphalt != 0)
}

impl Pass<'_> {
    fn run(&self, jobs: &mut [&mut Job], prefix: Option<&DeviceBuffer>, capture: Option<(Handle, u32)>,
           workers: usize, release_priority: bool) -> Result<(Value, Vec<(usize, Vec<ReleaseOutcome>)>)> {
        let queue = Mutex::new(Queue::default());
        let changed = Condvar::new();
        let started = Instant::now();
        let mut deliveries = Vec::new();
        let (checked, switches) = std::thread::scope(|scope| -> Result<_> {
            let mut threads = Vec::new();
            for _ in 0..workers {
                threads.push(scope.spawn(|| -> std::result::Result<(Vec<Checked>, usize), String> {
                    let mut checked = Vec::new();
                    let mut switches = 0;
                    loop {
                        let task = {
                            let mut queue = changed.wait_while(queue.lock().unwrap(), |q| q.ready.is_empty() && !q.closed).unwrap();
                            queue.ready.pop()
                        };
                        let Some(mut task) = task else { break; };
                        while task.rows.len() < self.releases {
                            let id = task.rank.0;
                            task.began.get_or_insert_with(|| started.elapsed().as_secs_f64());
                            if release_priority {
                                let release = task.rows.len();
                                let row = self.confirmation.evaluate_release(id, release)
                                    .map_err(|error| format!("candidate {id}, release {release}: {error}"))?;
                                task.rows.push(row);
                                if task.rows.len() < self.releases && queue.lock().unwrap().reconsider(&mut task) {
                                    switches += 1;
                                }
                            } else {
                                task.rows = self.confirmation.evaluate(id).map_err(|error| format!("candidate {id}: {error}"))?;
                            }
                        }
                        checked.push(Checked { id: task.rank.0, rows: task.rows, began: task.began.unwrap(),
                            finished: started.elapsed().as_secs_f64() });
                    }
                    Ok((checked, switches))
                }));
            }
            let dispatch = (|| -> Result<()> {
                for job in &mut *jobs { job.submit(prefix, capture)?; }
                let mut remaining = jobs.len();
                while remaining > 0 {
                    let mut progressed = false;
                    for job in &mut *jobs {
                        let Some(outcomes) = job.poll(self.fallback, self.releases)? else { continue; };
                        let delivered = started.elapsed().as_secs_f64();
                        profile::check_subset(&outcomes, self.oracle, &job.ids, self.releases)?;
                        let ranked = rank(job.ids.iter().copied().zip(outcomes.chunks_exact(self.releases)
                            .map(|rows| rows.iter().map(score).collect())), self.gates);
                        let eligible = ranked.len();
                        let mut queue = queue.lock().unwrap();
                        queue.ready.extend(ranked.into_iter().map(|rank| ConfirmationTask {
                            rank, rows: Vec::new(), began: None,
                        }));
                        queue.sort();
                        changed.notify_all();
                        deliveries.push((job.label, delivered, job.ids.len(), eligible));
                        remaining -= 1;
                        progressed = true;
                    }
                    if !progressed { std::thread::sleep(Duration::from_millis(1)); }
                }
                Ok(())
            })();
            {
                let mut queue = queue.lock().unwrap();
                if dispatch.is_err() { queue.ready.clear(); }
                queue.closed = true;
                changed.notify_all();
            }
            let mut checked = Vec::new();
            let mut switches = 0;
            for thread in threads {
                let (rows, count) = thread.join().map_err(|_| "confirmation worker panicked")??;
                checked.extend(rows);
                switches += count;
            }
            dispatch?;
            Ok((checked, switches))
        })?;
        let wall = started.elapsed().as_secs_f64();
        let last_gpu = deliveries.iter().map(|row| row.1).fold(0., f64::max);
        let first_gpu_eligible = deliveries.iter().find(|row| row.3 > 0).map(|row| row.1);
        let rank_until = |deadline| rank(checked.iter().filter(|row| row.finished <= deadline)
            .map(|row| (row.id, row.rows.clone())), self.gates);
        let first_confirmed = checked.iter().filter(|row| row.rows.iter().all(|&(time, gates, off)|
            time.is_some_and(|time| time.is_finite() && time > 0.) && gates == self.gates && !off))
            .map(|row| row.finished).min_by(f64::total_cmp);
        let final_rank = rank_until(wall);
        let budgets: Vec<_> = DEADLINES_MS.iter().map(|&ms| {
            let deadline = ms as f64 / 1000.;
            let ranked = rank_until(deadline);
            json!({"ms": ms, "cuda_policies": deliveries.iter().filter(|row| row.1 <= deadline).map(|row| row.2).sum::<usize>(),
                "cuda_eligible": deliveries.iter().filter(|row| row.1 <= deadline).map(|row| row.3).sum::<usize>(),
                "rust_confirmed": ranked.len(), "winner": ranked.first()})
        }).collect();
        let first_cpu = checked.iter().map(|row| row.began).min_by(f64::total_cmp);
        let cpu_rows: Vec<_> = checked.into_iter().map(|row| (row.id, row.rows)).collect();
        if cpu_rows.len() != deliveries.iter().map(|row| row.3).sum::<usize>() {
            return Err("delivery did not confirm every eligible candidate".into());
        }
        let stats = json!({"wall_s": wall, "all_cuda_s": last_gpu, "first_cuda_eligible_s": first_gpu_eligible,
            "first_cpu_start_s": first_cpu, "first_rust_confirmed_s": first_confirmed,
            "rust_confirmed": final_rank.len(), "winner": final_rank.first(), "priority_switches": switches,
            "budgets": budgets,
            "batches": deliveries.iter().map(|&(label, time, count, eligible)|
                json!({"queue": label, "ready_s": time, "policies": count, "eligible": eligible})).collect::<Vec<_>>()});
        Ok((stats, cpu_rows))
    }
}

pub(super) fn run(scene: &[u8], request: &[u8], encoded: &[u8], image: &Path) -> Result<()> {
    let field: Value = serde_json::from_slice(encoded)?;
    let entrants = field["entrants"].as_array().ok_or("rollout delivery needs entrants")?;
    if entrants.len() < 2 || field["shared_road"].as_array().is_none_or(Vec::is_empty)
        || field["shared_edges"].as_array().is_none_or(Vec::is_empty) {
        return Err("rollout delivery requires at least two policies on shared geometry".into());
    }
    let first_release = field["first_release"].as_bool().ok_or("delivery needs first_release")?;
    let confirmation = Confirmation::open(scene, request, &field)?;
    let mut gpu = ColdGpu::open_bytes(scene, request, image, first_release)?;
    let releases = gpu.batch.releases.len;
    let gates = gpu.batch.gates.len;
    gpu.screen(encoded)?;
    let oracle = gpu.outcomes.clone();
    let ids: Vec<_> = (0..entrants.len()).collect();
    let has_checkpoint = !field["incumbent"].is_null();
    let fallback: Vec<_> = ids.iter().copied().filter(|&id| has_checkpoint &&
        entrants[id]["launch"] != field["incumbent"]["launch"]).collect();
    let (early, late): (Vec<_>, Vec<_>) = if has_checkpoint {
        ids.iter().copied().partition(|id| !fallback.contains(id))
    } else {
        let (early, late) = ids.split_at(ids.len() / 2);
        (early.to_vec(), late.to_vec())
    };
    if early.is_empty() || late.is_empty() { return Err("delivery comparison needs two nonempty groups".into()); }
    let mut full = Job::prepare(&mut gpu, &field, ids.clone(), "full", false)?;
    if has_checkpoint { gpu.enable_standing_checkpoints()?; }
    // Prefix storage is read only by the continuation stream; both full jobs start at release.
    let prefix_bytes = size_of::<Prefix>().checked_mul(releases).ok_or("checkpoint allocation overflow")?;
    let prefix = has_checkpoint.then(|| DeviceBuffer::allocate(prefix_bytes)).transpose()?;
    let mut mixed = has_checkpoint.then(|| Job::prepare(&mut gpu, &field, ids, "mixed", true)).transpose()?;
    let mut early = Job::prepare(&mut gpu, &field, early, "early", has_checkpoint)?;
    let mut late = Job::prepare(&mut gpu, &field, late, "full_replay", false)?;
    let mut warm_capture_s = None;
    let capture = if let Some(prefix) = prefix.as_ref() {
        let kernel = gpu.branch_kernels.unwrap().0;
        let count = u32::try_from(releases)?;
        let start = Instant::now();
        capture_prefix(kernel, early.input.address, prefix.address, Some(count))?;
        warm_capture_s = Some(start.elapsed().as_secs_f64());
        Some((kernel, count))
    } else { None };

    let pass = Pass { confirmation: &confirmation, oracle: &oracle, fallback: &fallback, releases, gates };
    let mut expected = None;
    let mut rows = Vec::new();
    let available = std::thread::available_parallelism().map_or(1, usize::from);
    let mut worker_counts = vec![1, available.min(4)];
    worker_counts.dedup();
    for workers in worker_counts {
        for repeat in 0..2 {
            let mut modes = ["full", "mixed", "independent", "independent_release_priority"];
            if repeat != 0 { modes.reverse(); }
            for mode in modes {
                let jobs: &mut [&mut Job] = match mode {
                    "full" => &mut [&mut full],
                    "mixed" => {
                        let Some(mixed) = mixed.as_mut() else { continue; };
                        &mut [mixed]
                    }
                    _ => &mut [&mut early, &mut late],
                };
                let mut capture_modes = vec![false];
                if has_checkpoint && mode != "full" { capture_modes.push(true); }
                for capture_now in capture_modes {
                    let capture_this_pass = if capture_now { capture } else { None };
                    let release_priority = mode == "independent_release_priority";
                    let (stats, mut checked) = pass.run(jobs, prefix.as_ref(), capture_this_pass, workers, release_priority)?;
                    checked.sort_unstable_by_key(|row| row.0);
                    if *expected.get_or_insert(checked.clone()) != checked {
                        return Err("independent delivery changed exact Rust confirmation".into());
                    }
                    rows.push(json!({"schedule": mode, "capture_included": capture_now, "workers": workers,
                        "repeat": repeat, "stats": stats}));
                }
            }
        }
    }
    println!("{}", serde_json::to_string_pretty(&json!({"gates": gates, "releases": releases,
        "fallback_ids": fallback, "warm_capture_s": warm_capture_s, "equal_gpu_outcomes": true,
        "equal_rust_outcomes": true, "runs": rows}))?);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn late_leader_keeps_the_displaced_candidates_completed_releases() {
        let task = |id, time| ConfirmationTask { rank: (id, vec![time; 2]), rows: Vec::new(), began: None };
        let mut current = task(0, 12.);
        current.rows.push((Some(12.), 6, false));
        current.began = Some(0.1);
        let mut queue = Queue { ready: vec![task(1, 13.)], closed: false };
        assert!(!queue.reconsider(&mut current));
        queue.ready.push(task(2, 11.));
        assert!(queue.reconsider(&mut current));
        assert_eq!(current.rank.0, 2);
        let displaced = queue.ready.pop().unwrap();
        assert_eq!(displaced.rank.0, 0);
        assert_eq!(displaced.rows, [(Some(12.), 6, false)]);
        assert_eq!(displaced.began, Some(0.1));
    }
}
