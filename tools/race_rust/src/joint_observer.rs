use super::*;
use crate::search_telemetry::{self as wire, Batch, Candidate, Event, Leader, PathSpan, Pavement, Phase, Point, Sample, Trace};
use std::fs::OpenOptions;
use std::io::{BufWriter, Write};
use std::sync::mpsc::{SyncSender, TrySendError, sync_channel};
use std::thread::JoinHandle;

#[derive(Clone, Copy)]
pub(super) struct Outcome {
    pub end: Point,
    pub gates: usize,
    pub off_road: u32,
}

pub(super) struct Observer {
    sender: Option<SyncSender<Event>>,
    writer: Option<JoinHandle<()>>,
    last: Option<Instant>,
    dropped: usize,
}

fn xz([x, z, ..]: [f32; 5]) -> Point { [x, z] }

impl Observer {
    pub(super) fn open(scene: &Scene, problem: &Problem<'_>, route: &WholeRoute,
                       timing_gate: Option<usize>, releases: usize, budget_s: u64) -> Option<Self> {
        let path = std::env::var_os("MML_JOINT_TELEMETRY")?;
        let file = match OpenOptions::new().write(true).create_new(true).open(&path) {
            Ok(file) => file,
            Err(error) => { eprintln!("Search telemetry unavailable at {path:?}: {error}"); return None; }
        };
        let allowed = scene.road_material_mask.unwrap_or(1 << 1);
        let stations = problem.ribbon.road.iter().zip(&problem.ribbon.edges).map(|(&[x, z, nx, nz, _], edges)| {
            let [lo, hi] = edges.map(|d| [(x + nx * d) as f32, (z + nz * d) as f32]);
            [[x as f32, z as f32], lo, hi]
        }).collect();
        let proposal_bounds = problem.ribbon.road.iter().zip(&problem.bounds).map(|(&[x, z, nx, nz, _], bounds)| {
            bounds.map(|d| [(x + nx * d) as f32, (z + nz * d) as f32])
        }).collect();
        let pavement = scene.triangles.iter().enumerate().map(|(i, &[x, z, u, v, s, t, _])| Pavement {
            corners: [[x, z], [x + u, z + v], [x + s, z + t]].map(|point| point.map(|value| value as f32)),
            material: scene.triangle_materials.get(i).copied().unwrap_or(1),
        }).collect();
        let name = std::env::var("MML_JOINT_ROUTE_LABEL").unwrap_or_else(|_| {
            if timing_gate.is_some() { "Flying lap".into() } else { "Standing start".into() }
        });
        let route = wire::Route { name, budget_s, releases, timing_gate, stations, proposal_bounds,
            gates: route.gates.iter().map(|gate| gate.endpoints().map(|p| p.map(|x| x as f32))).collect(),
            pavement, materials: (0..64).filter(|&bit| allowed & (1 << bit) != 0).collect() };
        let (sender, receiver) = sync_channel(2);
        let writer = std::thread::spawn(move || {
            let mut file = BufWriter::new(file);
            let mut write = |event: Event| -> SearchResult<()> {
                serde_json::to_writer(&mut file, &event)?;
                file.write_all(b"\n")?;
                file.flush()?;
                Ok(())
            };
            let result = write(Event::Start { version: wire::VERSION, route })
                .and_then(|_| receiver.into_iter().try_for_each(&mut write));
            if let Err(error) = result { eprintln!("Search telemetry writer stopped: {error}"); }
        });
        Some(Self { sender: Some(sender), writer: Some(writer), last: None, dropped: 0 })
    }

    pub(super) fn due(&self) -> bool {
        self.sender.is_some() && self.last.is_none_or(|last| last.elapsed() >= Duration::from_millis(250))
    }

    pub(super) fn publish(&mut self, batch: Batch) {
        self.last = Some(Instant::now());
        if let Some(sender) = &self.sender {
            match sender.try_send(Event::Batch { batch }) {
                Ok(()) => {},
                Err(TrySendError::Full(_)) => self.dropped += 1,
                Err(TrySendError::Disconnected(_)) => self.sender = None,
            }
        }
    }

    pub(super) fn finish(&mut self, batch: Batch, qualified: bool) {
        if let Some(sender) = self.sender.take() {
            let _ = sender.send(Event::Finish { batch, qualified, dropped: self.dropped });
        }
    }
}

impl Drop for Observer {
    fn drop(&mut self) {
        self.sender.take();
        if let Some(writer) = self.writer.take() { let _ = writer.join(); }
    }
}

pub(super) fn trace(rollout: &RouteEvaluation, target_gates: usize) -> Option<Trace> {
    let rows = rollout.trace.as_deref()?;
    let stride = rows.len().div_ceil(480).max(1);
    let samples = rows.iter().enumerate().take_while(|(_, row)| {
        row.position.into_iter().chain(row.wheel_positions.into_iter().flatten())
            .chain([row.speed * 3.6, row.steer, row.gas_command, row.brake_command]).all(f32::is_finite)
    }).filter(|(i, _)| i % stride == 0 || *i + 1 == rows.len())
        .map(|(i, row)| Sample { tick: i + 1, center: row.position,
            wheels: row.wheel_positions.map(|[x, _, z]| [x, z]), speed_kmh: row.speed * 3.6,
            steer: row.steer, throttle: row.gas_command, brake: row.brake_command, gear: row.gear }).collect();
    Some(Trace { samples, target_gates, off_road_tick: rollout.first_off_asphalt })
}

pub(super) fn statistics(work: &Work, best: &Option<(Policy, Vec<f64>, Score)>,
                         queue: Option<&joint_confirmation::Queue>, began: Instant) -> Batch {
    let confirmation = queue.and_then(joint_confirmation::Queue::snapshot);
    Batch { elapsed_s: began.elapsed().as_secs_f64(), proposals: work.generated,
        cuda_batches: work.gpu_batches, cuda_rollouts: work.gpu_rollouts,
        rust_rollouts: if queue.is_some() { confirmation.map(|row| work.cpu_rollouts + row.0) }
            else { Some(work.cpu_rollouts) },
        rust_pending: if queue.is_some() { confirmation.map(|row| row.1) } else { Some(0) },
        gpu_kernel_ms: work.timing.kernel_sync_s * 1000.,
        gpu_transfer_ms: (work.timing.upload_s + work.timing.readback_s) * 1000.,
        leader: best.as_ref().map(|(policy, times, _)| Leader { guide: policy.track.road.iter().copied().map(xz).collect(),
            times_s: times.clone() }), ..Batch::default() }
}

pub(super) fn show_field(batch: &mut Batch, phase: Phase, sweep: usize, target_gates: usize, windows: &[Window],
                         policies: &[Policy], scores: &[Option<Score>], raw: &[Outcome], parent: Option<Trace>) {
    batch.phase = phase;
    batch.sweep = sweep;
    batch.target_gates = target_gates;
    batch.windows = windows.iter().map(|window| [window.from, window.to]).collect();
    batch.batch_policies = raw.len();
    batch.batch_passed = scores.iter().flatten().count();
    batch.batch_off_road = raw.iter().filter(|row| row.off_road > 0).count();
    batch.parent = parent;
    let accepted = rank(scores, false).into_iter().take(6).map(|(i, _)| i);
    let rejects = scores.iter().enumerate().filter_map(|(i, score)| score.is_none().then_some(i));
    let rejected = rejects.step_by((raw.len() - batch.batch_passed).div_ceil(6).max(1)).take(6);
    batch.candidates = accepted.chain(rejected).filter_map(|i| {
        let outcome = raw[i];
        if !outcome.end.iter().all(|p| p.is_finite()) { return None; }
        let track = &policies[i].track.road;
        let build_span = |from: usize, to: usize| {
            let step = (to - from + 1).div_ceil(170).max(1);
            let mut points: Vec<_> = track[from..=to].iter().step_by(step).copied().map(xz).collect();
            if points.last() != Some(&xz(track[to])) { points.push(xz(track[to])); }
            PathSpan { points }
        };
        let guide = if windows.is_empty() { vec![build_span(0, track.len() - 1)] }
            else { windows.iter().map(|window| build_span(window.from, window.to)).collect() };
        Some(Candidate { guide, end: outcome.end, gates: outcome.gates,
            off_road_tick: (outcome.off_road > 0).then_some(outcome.off_road), time_s: scores[i].map(|s| s.time) })
    }).collect();
}
