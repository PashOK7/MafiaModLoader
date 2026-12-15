//! Stamped, resident CUDA scoring for measured moving snapshots.
use super::*;
use crate::fleet::ShiftModel;
use crate::rollout::{PreviewAction, PreviewMemory, RouteEdit, Scene};
use crate::route_bound::Gate;
use std::io::{BufRead, Read, Write};

const MAX_POLICIES: usize = 96;
const MAX_LINE_BYTES: usize = 512 * 1024;

#[derive(Clone, Copy, Deserialize, serde::Serialize)]
struct Stamp {
    scene: u64,
    tick: u32,
}

fn rejection(expected_scene: u64, previous: Option<u32>, stamp: Stamp) -> Option<&'static str> {
    if stamp.scene != expected_scene { Some("scene_changed") }
    else if previous.is_some_and(|tick| stamp.tick <= tick) { Some("out_of_order") }
    else { None }
}

#[derive(Deserialize)]
struct Request {
    stamp: Stamp,
    gate: usize,
    words: Vec<u32>,
    rng: [u32; 4],
    spin_ramps: [f32; 4],
    #[serde(default)]
    previous_speed: Option<f32>,
    driver: PreviewMemory,
    #[serde(default)]
    policies: Vec<Vec<RouteEdit>>,
    guard: Option<Guard>,
}

#[derive(Deserialize)]
struct Guard {
    base: Vec<RouteEdit>,
    actions: Vec<PreviewAction>,
    transition: f32,
    #[serde(default)]
    audit: bool,
    #[serde(default)]
    probe_correction: bool,
}

struct Worker {
    scene: Scene,
    gpu: ColdGpu,
    road: Vec<[f32; 5]>,
    edges: Vec<[f32; 2]>,
    horizon: usize,
    gates: Vec<Gate>,
    shift: ShiftModel,
}

impl Worker {
    fn score(&mut self, request: &Request) -> Result<serde_json::Value> {
        let words = request.words.as_slice().try_into().map_err(|_| "expected 171 native vehicle words")?;
        if let Some(guard) = &request.guard {
            return self.score_guard(request, words, guard);
        }
        if !(1..=MAX_POLICIES).contains(&request.policies.len()) {
            return Err("unsupported candidate count".into());
        }
        let driver = request.driver.at_tick(request.stamp.tick);
        let release = self.scene.cuda_observation(words, request.rng, request.spin_ramps, request.previous_speed,
            driver, &request.policies)?;
        let actions = vec![PreviewAction::default(); request.policies.len()];
        let (outcomes, _, timing) = self.gpu.screen_observed_preview(&self.road, &self.edges, &request.policies,
            &release, driver, &actions, Some(request.gate), 0.75, false)?;
        let outcomes: Vec<_> = outcomes.iter().enumerate().map(|(id, row)| {
            let clearance = row.wheel_minimum_m.into_iter().fold(f32::INFINITY, f32::min);
            let reached_gate = row.outcome.gates == 1 && row.outcome.time_s.is_finite() && row.outcome.time_s >= 0.;
            let feasible = row.outcome.off_asphalt == 0 && clearance.is_finite() && clearance > 0.
                && (reached_gate || row.outcome.tick as usize == self.horizon);
            (id, reached_gate, feasible, clearance, row.outcome)
        }).collect();
        let selected = outcomes.iter().filter(|row| row.2).max_by(|a, b| {
            a.1.cmp(&b.1).then_with(|| if a.1 { b.4.time_s.total_cmp(&a.4.time_s) }
                else { a.4.progress.total_cmp(&b.4.progress) })
                .then_with(|| a.3.total_cmp(&b.3)).then_with(|| b.0.cmp(&a.0))
        }).map(|row| row.0);
        Ok(json!({
            "stamp": request.stamp, "status": "scored", "selected": selected, "timing": timing,
            "outcomes": outcomes.iter().map(|(id, gate, feasible, margin, row)| json!({
                "id": id, "gate": gate, "feasible": feasible, "clearance_m": margin, "ticks": row.tick,
                "elapsed_s": gate.then_some(row.time_s), "progress": row.progress, "off_asphalt_tick": row.off_asphalt,
            })).collect::<Vec<_>>(),
        }))
    }

    fn score_guard(&mut self, request: &Request, words: &[u32; 171], guard: &Guard) -> Result<serde_json::Value> {
        if !request.policies.is_empty() || !(1..=MAX_POLICIES).contains(&guard.actions.len())
            || guard.actions[0] != PreviewAction::default()
            || !Scene::valid_cuda_guard(request.driver, &guard.base, &guard.actions, self.horizon, guard.transition,
                self.shift.gear_count)
        {
            return Err("invalid relative-action candidate batch".into());
        }
        let gate = self.gates.get(request.gate).filter(|gate| gate.valid()).ok_or("invalid observation gate")?;
        let driver = request.driver.at_tick(request.stamp.tick);
        let plans = std::slice::from_ref(&guard.base);
        let release = self.scene.cuda_observation(words, request.rng, request.spin_ramps, request.previous_speed,
            driver, plans)?;
        let (gpu, trace, timing) = self.gpu.screen_observed_preview(&self.road, &self.edges, plans,
            &release, driver, &guard.actions, Some(request.gate), guard.transition, guard.audit)?;
        let cpu = if guard.audit { Some(self.scene.cuda_guard_reference(&release, driver, &guard.actions,
            &guard.base, gate.clone(), &self.shift, self.horizon, guard.transition)?) } else { None };
        let clearance = |row: &GuardedOutcome| row.wheel_minimum_m.into_iter().fold(f32::INFINITY, f32::min);
        let best = gpu.iter().enumerate().filter(|(index, row)| {
            (!guard.probe_correction || *index != 0)
                && row.outcome.off_asphalt == 0 && clearance(row).is_finite() && clearance(row) > 0.
                && (row.outcome.gates == 1 || row.outcome.tick as usize == self.horizon)
        }).max_by(|a, b| {
            a.1.outcome.gates.cmp(&b.1.outcome.gates)
                .then_with(|| if a.1.outcome.gates == 1 { b.1.outcome.time_s.total_cmp(&a.1.outcome.time_s) }
                    else { a.1.outcome.progress.total_cmp(&b.1.outcome.progress) })
                .then_with(|| clearance(a.1).total_cmp(&clearance(b.1)))
                .then_with(|| b.0.cmp(&a.0))
        }).map(|row| row.0);
        let audits: Option<Vec<_>> = cpu.map(|cpu| {
            gpu.iter().zip(trace.chunks_exact(self.horizon)).zip(cpu).map(|((row, trace), (cpu, off, margin))| {
                let steps = &trace[..(row.outcome.tick as usize).min(self.horizon)];
                let matched = steps.iter().zip(&cpu);
                let controls = |a: &[f32; 4], b: &[f32; 4]| a.iter().zip(b).map(|(x, y)| (x - y).abs()).fold(0., f32::max);
                let pose = |a: [f32; 3], b: [f32; 3]| a.into_iter().zip(b).map(|(x,y)| (x-y).powi(2)).sum::<f32>().sqrt();
                json!({
                    "cpu_ticks":cpu.len(), "gpu_ticks":steps.len(),
                    "exact_first_controls":steps.first().zip(cpu.first()).is_some_and(|(a,b)| a.controls.map(f32::to_bits)==b.controls.map(f32::to_bits)),
                    "first_cpu_controls":cpu.first().map(|step|step.controls), "first_gpu_controls":steps.first().map(|step|step.controls),
                    "max_control_error":matched.clone().map(|(a,b)|controls(&a.controls,&b.controls)).fold(0.,f32::max),
                    "max_position_error_m":matched.clone().map(|(a,b)|pose(a.xyz,b.xyz)).fold(0.,f32::max),
                    "max_speed_error_m_s":matched.clone().map(|(a,b)|(a.speed-b.speed).abs()).fold(0.,f32::max),
                    "gear_difference_ticks":matched.filter(|(a,b)|a.selected_gear!=b.selected_gear).count(),
                    "cpu_off_asphalt_tick":off, "gpu_off_asphalt_tick":row.outcome.off_asphalt,
                    "cpu_clearance_m":margin, "gpu_clearance_m":clearance(row)
                })
            }).collect()
        });
        let mut reply = json!({
            "stamp":request.stamp, "status":"guard_scored", "selected":best,
            "action":best.map(|index|guard.actions[index]), "timing":timing, "audit":audits,
            "outcomes":gpu.iter().map(|row|json!({"ticks":row.outcome.tick, "gates":row.outcome.gates,
                "progress":row.outcome.progress, "off_asphalt_tick":row.outcome.off_asphalt,
                "clearance_m":clearance(row)})).collect::<Vec<_>>(),
        });
        if request.previous_speed.is_some() {
            reply["previous_speed"] = release["state"]["previous_speed"].clone();
        }
        Ok(reply)
    }
}

pub fn run(scene_path: &str, request_path: &str, image: &str, revision: u64) -> Result<()> {
    let bytes = fs::read(scene_path)?;
    let scene = Scene::from_calibrated_bytes(&bytes)?;
    let encoded = fs::read(request_path)?;
    let fixed: serde_json::Value = serde_json::from_slice(&encoded)?;
    let geometry: serde_json::Value = serde_json::from_slice(&bytes)?;
    let road: Vec<[f32; 5]> = serde_json::from_value(geometry["track"]["road"].clone())?;
    let edges: Vec<[f32; 2]> = serde_json::from_value(geometry["track"]["edges"].clone())?;
    let request_road: Vec<[f32; 5]> = serde_json::from_value(fixed["geometry"]["road"].clone())?;
    let horizon = usize::try_from(fixed["max_ticks"].as_u64().ok_or("missing worker horizon")?)?;
    let gates: Vec<Gate> = serde_json::from_value(fixed["gates"].clone())?;
    let shift: ShiftModel = serde_json::from_value(fixed["shift_model"].clone())?;
    if !(1..=256).contains(&horizon) || road.len() != edges.len()
        || request_road != road
        || ["offset", "speed_offset", "shift_offset"].iter().any(|key| {
            geometry["track"].get(key).is_some_and(|value| value.as_f64() != Some(0.))
        })
        || fixed["geometry"]["wheels"] != geometry["track"]["wheels"]
        || fixed["finish_index"] != geometry["track"]["finish_index"]
    {
        return Err("worker needs one consistent surveyed track and an observation horizon up to 256 ticks".into());
    }
    let gpu = ColdGpu::open_bytes(&bytes, &encoded, std::path::Path::new(image), true)?;
    let worker = Worker { scene, gpu, road, edges, horizon, gates, shift };
    let mut stdout = io::BufWriter::new(io::stdout().lock());
    if std::env::var_os("MML_CUDA_WORKER_SOCKET").is_some() {
        let listener = std::net::TcpListener::bind((std::net::Ipv4Addr::LOCALHOST, 0))?;
        serde_json::to_writer(&mut stdout, &json!({"status":"ready","scene":revision,"port":listener.local_addr()?.port()}))?;
        stdout.write_all(b"\n")?;
        stdout.flush()?;
        let (socket, _) = listener.accept()?;
        socket.set_nodelay(true)?;
        return serve(worker, revision, io::BufReader::new(socket.try_clone()?), socket);
    }
    serde_json::to_writer(&mut stdout, &json!({"status":"ready","scene":revision}))?;
    stdout.write_all(b"\n")?;
    stdout.flush()?;
    serve(worker, revision, io::stdin().lock(), stdout)
}

fn serve(mut worker: Worker, revision: u64, mut input: impl BufRead, mut output: impl Write) -> Result<()> {
    let mut previous = None;
    loop {
        let mut line = Vec::new();
        if input.by_ref().take((MAX_LINE_BYTES + 1) as u64).read_until(b'\n', &mut line)? == 0 { break; }
        if line.len() > MAX_LINE_BYTES { return Err("oversized worker message".into()); }
        let answer = match serde_json::from_slice::<Request>(&line) {
            Ok(request) => {
                if let Some(reason) = rejection(revision, previous, request.stamp) {
                    json!({"stamp":request.stamp,"status":"rejected","reason":reason})
                } else {
                    match worker.score(&request) {
                        Ok(result) => { previous = Some(request.stamp.tick); result }
                        Err(error) => json!({"stamp":request.stamp,"status":"error","reason":error.to_string()}),
                    }
                }
            }
            Err(error) => json!({"status":"error","reason":error.to_string()}),
        };
        serde_json::to_writer(&mut output, &answer)?;
        output.write_all(b"\n")?;
        output.flush()?;
    }
    Ok(())
}

#[test]
fn stamps_reject_reordered_and_cross_scene_requests() {
    assert_eq!(rejection(4, Some(99), Stamp { scene: 4, tick: 98 }), Some("out_of_order"));
    assert_eq!(rejection(4, Some(99), Stamp { scene: 4, tick: 99 }), Some("out_of_order"));
    assert_eq!(rejection(4, Some(99), Stamp { scene: 0, tick: 100 }), Some("scene_changed"));
    assert_eq!(rejection(4, Some(99), Stamp { scene: 4, tick: 100 }), None);
}
