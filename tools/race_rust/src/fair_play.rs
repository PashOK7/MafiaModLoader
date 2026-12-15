//! Survey and time a native flying lap on the solo 1.2 Fair Play circuit.
use crate::Result;
use mml_race_kernels::fleet::{nearest_asphalt_section, nearest_paved_strip, profile, Profile};
use mml_race_kernels::rollout::{NativeRouteObservation, RouteEdit, native_wheel_contacts};
use serde::{Deserialize, Serialize, de::DeserializeOwned};
use serde_json::{Value, json};
use std::{
    fs::{File, OpenOptions},
    io::{BufRead, BufReader, BufWriter, Write},
    net::TcpStream,
    path::Path,
    thread,
    time::{Duration, Instant},
};

mod calibration;
mod wheel_audit;

type Point = [f64; 2];
type WorldPoint = [f64; 3];
const STEP: f64 = 0.016;
const DEFAULT_RUN_UP_M: f64 = 1000.;
const REFERENCE_LAP_S: f64 = 80.090696569;
const SEED: u32 = 583863;
const TICKS: usize = 12000;
const MANUAL_GHOST: &str = "re/race-baselines/fair-play-2026-11-29/manual-80.090697-ghost.json";
const MANUAL_WITNESS: &str = "build/fair-play-manual-vs-own-20261129.jsonl";
const MANUAL_WITNESS_TICKS: [u32; 2] = [147531, 152519];
const MANUAL_WHEEL_COLOR: u32 = 0xFFFFE976;
const MANUAL_BRAKE_COLOR: u32 = 0xFFFF3333;

struct Bridge {
    stream: BufReader<TcpStream>,
    id: u64,
}

impl Bridge {
    fn open() -> Result<Self> {
        let config: Value = read("mml.config.json")?;
        let directory = config["labs"]["1.2"].as_str().ok_or("missing configured 1.2 lab")?;
        let info: Value = read(Path::new(directory).join("mml/bridge.json"))?;
        let port = u16::try_from(info["port"].as_u64().ok_or("missing bridge port")?)?;
        let stream = TcpStream::connect(("127.0.0.1", port))?;
        stream.set_read_timeout(Some(Duration::from_secs(15)))?;
        stream.set_write_timeout(Some(Duration::from_secs(15)))?;
        let mut bridge = Self { stream: BufReader::new(stream), id: 0 };
        bridge.call("hello", json!({"token": info["token"].as_str().ok_or("missing bridge token")?}))?;
        let game = bridge.call("game", json!({}))?;
        if game["build"] != "1.2" || game["mission_name"] != "mise06-autodrom" {
            return Err("open the solo Fair Play circuit in the configured Mafia 1.2 lab first".into());
        }
        Ok(bridge)
    }

    fn call(&mut self, method: &str, params: Value) -> Result<Value> {
        self.id += 1;
        let stream = self.stream.get_mut();
        serde_json::to_writer(&mut *stream, &json!({"id": self.id, "method": method, "params": params}))?;
        stream.write_all(b"\n")?;
        let mut line = String::new();
        self.stream.read_line(&mut line)?;
        let reply: Value = serde_json::from_str(&line)?;
        if let Some(message) = reply["error"]["message"].as_str() {
            return Err(format!("{method}: {message}").into());
        }
        if reply["id"] != self.id {
            return Err("unexpected bridge response id".into());
        }
        Ok(reply["result"].clone())
    }

    fn memory(&mut self, address: u64, words: usize, kind: &str) -> Result<Value> {
        Ok(self.call("mem.read", json!({"addr": format!("{address:#x}"), "size": words * 4, "as": kind}))?["value"].clone())
    }

    fn floats(&mut self, address: u64, count: usize) -> Result<Vec<f64>> {
        Ok(serde_json::from_value(self.memory(address, count, "f32")?)?)
    }

    fn replay(&mut self, mut ticks: usize) -> Result<()> {
        while ticks != 0 {
            let count = ticks.min(3000);
            self.call("input.replay", json!({"segments": [{"ticks": count, "ms": 16}]}))?;
            let timeout = Duration::from_secs(90);
            let mut deadline = Instant::now() + timeout;
            loop {
                thread::sleep(Duration::from_millis(100));
                let status = self.call("input.replay", json!({}))?;
                if status["state"] == "completed" && status["ticks"] == count {
                    break;
                }
                if status["state"] == "running" && status["paused"] == true {
                    deadline = Instant::now() + timeout;
                } else if status["state"] != "running" || Instant::now() >= deadline {
                    return Err(format!("native replay stopped: {status}").into());
                }
            }
            ticks -= count;
        }
        Ok(())
    }
}

fn read<T: DeserializeOwned>(path: impl AsRef<Path>) -> Result<T> {
    Ok(serde_json::from_reader(BufReader::new(File::open(path)?))?)
}

fn write(path: &Path, data: impl Serialize) -> Result<()> {
    let file = OpenOptions::new().write(true).create_new(true).open(path)?;
    let mut writer = BufWriter::new(file);
    serde_json::to_writer(&mut writer, &data)?;
    Ok(writer.flush()?)
}

struct CudaProbeChild(std::process::Child);

impl Drop for CudaProbeChild {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

fn launch_cuda_probe(model: &Value, gate: usize, output: &Path) -> Result<(CudaProbeChild, Value)> {
    use std::process::{Command, Stdio};
    let program = std::env::var_os("MML_NATIVE_CUDA_EXE").ok_or("missing native CUDA executable")?;
    let image = std::env::var_os("MML_NATIVE_CUDA_IMAGE").ok_or("missing native CUDA image")?;
    let track = &model["scene"]["track"];
    let scene = output.with_extension("cuda-scene.json");
    let request = output.with_extension("cuda-request.json");
    write(&scene, &model["scene"])?;
    let wheel_streams = [[SEED; 4]];
    write(&request, json!({"geometry":{"road":track["road"],"wheels":track["wheels"]},
        "finish_index":track["finish_index"],"gates":model["gates"],"shift_model":model["shift_model"],
        "max_ticks":model["max_ticks"],"wheel_streams":wheel_streams}))?;
    let revision = std::process::id();
    let mut child = CudaProbeChild(Command::new(program).arg("cuda-continuation-worker")
        .arg(scene).arg(request).arg(image).arg(revision.to_string())
        .env("MML_CUDA_WORKER_SOCKET", "1").stdin(Stdio::null()).stdout(Stdio::piped()).spawn()?);
    let pipe = child.0.stdout.take().ok_or("missing CUDA startup pipe")?;
    let (sender, receiver) = std::sync::mpsc::sync_channel(1);
    thread::spawn(move || {
        let mut line = String::new();
        let result = BufReader::new(pipe).read_line(&mut line).map(|_| line);
        let _ = sender.send(result);
    });
    let ready: Value = serde_json::from_str(&receiver.recv_timeout(Duration::from_secs(30))??)?;
    if ready["status"] != "ready" || ready["scene"] != revision || !ready["port"].as_u64().is_some_and(|p| (1..=65535).contains(&p)) {
        return Err("invalid CUDA startup receipt".into());
    }
    Ok((child, json!({"port":ready["port"],"scene":revision,"gate":gate})))
}

fn address(value: &Value) -> Result<u64> {
    Ok(u64::from_str_radix(value.as_str().ok_or("missing actor address")?.trim_start_matches("0x"), 16)?)
}

fn xz([x, _, z]: [f64; 3]) -> Point { [x, z] }
fn subtract(a: Point, b: Point) -> Point { [a[0] - b[0], a[1] - b[1]] }
fn dot(a: Point, b: Point) -> f64 { a[0] * b[0] + a[1] * b[1] }
fn right([x, z]: Point) -> Point { [z, -x] }
fn norm([x, z]: Point) -> f64 { x.hypot(z) }
fn unit(v: Point) -> Point { v.map(|x| x / norm(v)) }
fn lerp(a: Point, b: Point, fraction: f64) -> Point {
    std::array::from_fn(|i| a[i] + (b[i] - a[i]) * fraction)
}

#[derive(Deserialize)]
struct Reference {
    complete: bool,
    gates: Vec<NativeGate>,
    samples: Vec<Sample>,
}

#[derive(Deserialize)]
struct NativeGate { a: [f64; 3], b: [f64; 3], number: usize }

#[derive(Deserialize)]
struct Sample { gate: usize, pos: [f64; 3] }

struct Line { stations: Vec<f64>, points: Vec<Point> }

impl Line {
    fn new(points: impl IntoIterator<Item = Point>) -> Result<Self> {
        let mut line = Self { stations: vec![], points: vec![] };
        for point in points {
            let step = line.points.last().map_or(0., |&p| norm(subtract(point, p)));
            if line.points.is_empty() || step >= 0.05 {
                line.stations.push(line.length() + step);
                line.points.push(point);
            }
        }
        if line.points.len() < 4 { return Err("not enough distinct course points".into()); }
        Ok(line)
    }

    fn length(&self) -> f64 { self.stations.last().copied().unwrap_or(0.) }

    fn point(&self, station: f64) -> Point {
        let station = station.clamp(0., self.length());
        let i = (self.stations.partition_point(|&s| s <= station) - 1).min(self.points.len() - 2);
        lerp(self.points[i], self.points[i + 1], (station - self.stations[i]) / (self.stations[i + 1] - self.stations[i]))
    }

    fn direction(&self, station: f64) -> Point {
        unit(subtract(self.point(station + 3.), self.point(station - 3.)))
    }
}

#[derive(Clone, Copy, Deserialize, PartialEq, Serialize)]
struct Gate { centre_xz: Point, forward_xz: Point, bounds_m: Point }

impl Gate {
    fn crossing(self, before: Point, after: Point) -> Option<f64> {
        let a = dot(subtract(before, self.centre_xz), self.forward_xz);
        let b = dot(subtract(after, self.centre_xz), self.forward_xz);
        if a >= 0. || b < 0. { return None; }
        let fraction = -a / (b - a);
        let side = dot(subtract(lerp(before, after, fraction), self.centre_xz), right(self.forward_xz));
        (self.bounds_m[0]..=self.bounds_m[1]).contains(&side).then_some(fraction)
    }
}

fn course(reference: Reference, run_up_m: f64) -> Result<(Line, Gate, f64)> {
    if !reference.complete || reference.gates.len() != 27 {
        return Err("a complete 27-gate reference lap is required".into());
    }
    let gate = reference.gates.iter().find(|gate| gate.number == 0).ok_or("missing native finish line")?;
    let [a, b] = [xz(gate.a), xz(gate.b)];
    let centre_xz = lerp(a, b, 0.5);
    let forward_xz = right(unit(subtract(b, a)));
    let finish = Gate { centre_xz, forward_xz, bounds_m: [-norm(subtract(b, a)) / 2., norm(subtract(b, a)) / 2.] };
    let transitions: Vec<_> = reference.samples.windows(2).enumerate()
        .filter_map(|(i, pair)| (pair[0].gate != pair[1].gate).then_some(i + 1)).collect();
    let [first, last] = [*transitions.first().ok_or("missing reference gate transitions")?,
                         *transitions.get(27).ok_or("incomplete reference gates")?];
    let points: Vec<_> = reference.samples[first..=last].iter().map(|s| xz(s.pos)).collect();
    let cycle = Line::new(points[..points.len() - 1].iter().copied().chain([points[0]]))?;
    if !(run_up_m.is_finite() && run_up_m > 0. && run_up_m < cycle.length()) {
        return Err("the survey approach must be between zero and one reference lap".into());
    }
    let station = cycle.points.windows(2).enumerate().find_map(|(i, pair)| {
        finish.crossing(pair[0], pair[1]).map(|f| cycle.stations[i] + f * (cycle.stations[i + 1] - cycle.stations[i]))
    }).ok_or("the reference missed the physical start-finish line")?;
    let at = |s: f64| cycle.point((station - run_up_m + s).rem_euclid(cycle.length()));
    let length = cycle.length() + run_up_m + 20.;
    let n = (length / 2.).ceil() as usize;
    let line = Line::new((0..=n).map(|i| {
        let s = i as f64 * length / n as f64;
        lerp(at(s), lerp(at(s - 2.), at(s + 2.), 0.5), 0.5)
    }))?;
    Ok((line, finish, cycle.length()))
}

#[derive(Deserialize)]
struct Shapes { count: usize, shapes: Vec<Shape> }

#[derive(Deserialize)]
struct Shape {
    kind: String,
    surface: Option<u8>,
    normal: Option<[f64; 3]>,
    corners: Option<[[f64; 3]; 3]>,
    plane: Option<[f32; 4]>,
}

fn survey_mesh(game: &mut Bridge, line: &Line, padding: f64, asphalt_only: bool) -> Result<Vec<calibration::Face>> {
    let mut seen = std::collections::HashSet::new();
    let mut triangles = Vec::new();
    for (start, _) in line.points.iter().enumerate().step_by(26) {
        let end = (start + 26).min(line.points.len() - 1);
        let mut lo = [f64::INFINITY; 2];
        let mut hi = [f64::NEG_INFINITY; 2];
        for p in &line.points[start..=end] {
            for i in 0..2 {
                lo[i] = lo[i].min(p[i] - padding);
                hi[i] = hi[i].max(p[i] + padding);
            }
        }
        let reply: Shapes = serde_json::from_value(game.call("world.shapes", json!({
            "lo": [lo[0], -60., lo[1]], "hi": [hi[0], 60., hi[1]], "what": "static",
            "max": 5000, "native_triangles": true
        }))?)?;
        if reply.count >= 5000 { return Err("truncated track geometry".into()); }
        for shape in reply.shapes {
            if shape.kind == "triangle"
                && shape.normal.is_some_and(|n| n[1] > 0.5)
                && let Some(vertices) = shape.corners
                && let (Some(material), Some(plane)) = (shape.surface, shape.plane)
                && (!asphalt_only || material == 1)
                && seen.insert((vertices.map(|p| p.map(f64::to_bits)), material))
            {
                triangles.push(calibration::Face { vertices, material, plane });
            }
        }
    }
    Ok(triangles)
}

fn pavement(mesh: &[calibration::Face]) -> Vec<[WorldPoint; 3]> {
    mesh.iter().filter(|face| matches!(face.material, 1 | 6)).map(|face| face.vertices).collect()
}

fn motor(game: &mut Bridge, car: &Value) -> Result<Value> {
    let vehicle = address(&car["car"])? + 0x70;
    let count = car["gear_max"].as_u64().filter(|n| (2..8).contains(n)).ok_or("invalid gear count")? as usize;
    let mut read = |offset, size| game.floats(vehicle + offset, size);
    let divisor = read(0x5ac, 1)?[0];
    let mut ratios: Vec<_> = read(0x570, count + 1)?.into_iter().map(|v| [v, divisor]).collect();
    ratios.resize(8, [0.; 2]);
    let crank = read(0x5c4, 2)?;
    let coupling = read(0x5d4, 5)?;
    let torque = read(0x474, 7)?;
    let idle = read(0x5ec, 1)?[0];
    let redline = read(0x1f9c, 1)?[0];
    let mass = read(0x5f4, 1)?[0];
    let radius = read(0x5b0, 1)?[0];
    let aero = read(0x538, 2)?;
    let power = [read(0x24, 1)?[0], read(0x5bc, 1)?[0], car["engine_health"].as_f64().ok_or("missing engine health")?,
                 read(0x5d0, 1)?[0], read(0x41c, 1)?[0], redline, crank[0], crank[1], crank[1],
                 coupling[4], ratios[1][0], divisor, coupling[1], coupling[0]];
    let mut rolling = 0.;
    let wheels = car["wheels"].as_array().ok_or("missing wheels")?;
    for wheel in wheels {
        let data = game.floats(address(&wheel["wheel"])? + 0xe0, 12)?;
        rolling += data[0] / data[11];
    }
    Ok(json!({"power": power, "ratios": ratios, "gear_count": count, "mass_radius": mass * radius,
        "rolling": 9.81 * rolling / wheels.len() as f64, "aero": 0.65 * aero[0] * aero[1] / mass,
        "curve": [[idle, torque[0]], [torque[4], torque[1]], [torque[5], torque[1]],
                  [torque[6], torque[2]], [redline, torque[3]]]}))
}

fn footprint(game: &mut Bridge, car: &Value) -> Result<Vec<Point>> {
    let axes: [[f64; 3]; 3] = serde_json::from_value(car["axes"].clone())?;
    let origin: [f64; 3] = serde_json::from_value(car["pos"].clone())?;
    car["wheels"].as_array().ok_or("missing wheels")?.iter().map(|wheel| {
        let frame = game.call("frame", json!({"addr": wheel["frame_address"]}))?;
        let position: [f64; 3] = serde_json::from_value(frame["pos"].clone())?;
        let relative: [f64; 3] = std::array::from_fn(|i| position[i] - origin[i]);
        Ok([axes[2], axes[0]].map(|axis| (0..3).map(|i| axis[i] * relative[i]).sum()))
    }).collect()
}

#[derive(Clone, Serialize, Deserialize)]
struct PlanAlternative {
    road: Vec<[f32; 5]>,
    edges: Vec<[f32; 2]>,
    actions: Vec<RouteEdit>,
}

#[derive(Clone, Serialize, Deserialize)]
struct ExitPortfolio {
    after_gate: usize,
    scoring_gate: usize,
    committed_through: usize,
    alternatives: Vec<PlanAlternative>,
}

#[derive(Clone, Serialize, Deserialize)]
struct Plan {
    road: Vec<[f64; 5]>,
    edges: Vec<Point>,
    start: Point,
    direction: Point,
    wheels: Vec<Point>,
    gates: Vec<Gate>,
    lap_start: usize,
    shift: Value,
    #[serde(default)]
    predicted_lap_s: Option<f64>,
    #[serde(default)]
    asphalt_only: bool,
    #[serde(default)]
    adaptive_steering: bool,
    #[serde(default)]
    adaptive_steering_from: u32,
    #[serde(default)]
    preview_tracking: bool,
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    joint_policy: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    road_material_mask: Option<u64>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    contact_survey_path: Vec<Point>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    actions: Vec<RouteEdit>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    release_alternatives: Vec<PlanAlternative>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    exit_portfolio: Option<ExitPortfolio>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    tick_brake: Option<mml_race_kernels::rollout::TickBrake>,
    #[serde(skip)]
    overlay: Vec<OverlayPath>,
}

impl Plan {
    fn refresh_native_motor(&mut self, mut measured: Value) {
        if let Some(longitudinal) = self.shift.get("longitudinal") {
            measured["longitudinal"] = longitudinal.clone();
        }
        self.shift = measured;
    }

    fn uses_physical_pedals(&self) -> bool {
        self.shift["longitudinal"]["service_ramp"].as_f64().is_some_and(|ramp| ramp > 0.)
    }
}

#[derive(Clone, Deserialize, Serialize)]
struct OverlayPath {
    points: Vec<Option<WorldPoint>>,
    stations: Vec<f64>,
    phase: OverlayPhase,
    color: u32,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    colors: Vec<u32>,
    #[serde(default)]
    dashed: bool,
    range_m: f64,
    fade_m: f64,
}

#[derive(Clone, Copy, Deserialize, Serialize)]
#[serde(rename_all = "snake_case")]
enum OverlayPhase { All, Future }

fn pavement_height([x, z]: Point, triangles: &[[WorldPoint; 3]]) -> Option<f64> {
    let cross = |[ax, az]: Point, [bx, bz]: Point| ax * bz - az * bx;
    let mut height: Option<f64> = None;
    for &[[ax, ay, az], [bx, by, bz], [cx, cy, cz]] in triangles {
        if x < ax.min(bx).min(cx) || x > ax.max(bx).max(cx)
            || z < az.min(bz).min(cz) || z > az.max(bz).max(cz) { continue; }
        let ab = [bx - ax, bz - az];
        let ac = [cx - ax, cz - az];
        let ap = [x - ax, z - az];
        let area = cross(ab, ac);
        if area.abs() < 1e-9 { continue; }
        let u = cross(ap, ac) / area;
        let v = cross(ab, ap) / area;
        if u >= -1e-6 && v >= -1e-6 && u + v <= 1. + 1e-6 {
            let y = ay + u * (by - ay) + v * (cy - ay);
            height = Some(height.map_or(y, |previous| previous.max(y)));
        }
    }
    height
}

fn route_overlay(road: &[[f64; 5]], display_mesh: &[calibration::Face], paved: &[[WorldPoint; 3]]) -> Result<Vec<OverlayPath>> {
    if !(2..=4096).contains(&road.len()) {
        return Err("the route overlay needs at least two road stations".into());
    }
    let asphalt: Vec<_> = display_mesh.iter().filter(|face| face.material == 1).map(|face| face.vertices).collect();
    let mut left = Vec::with_capacity(road.len());
    let mut right = Vec::with_capacity(road.len());
    let mut line = Vec::with_capacity(road.len());
    for &row @ [x, z, nx, nz, _] in road {
        let section = nearest_asphalt_section(&asphalt, row, 1.);
        let sides = section.map(|ends| ends.map(|[offset, y]| [x + nx * offset, y + 0.075, z + nz * offset]));
        left.push(sides.map(|points| points[0]));
        right.push(sides.map(|points| points[1]));
        line.push(pavement_height([x, z], paved).map(|y| [x, y + 0.075, z]));
    }
    let make_path = |points: Vec<Option<WorldPoint>>, phase, color| OverlayPath {
        points, stations: (0..road.len()).map(|i| i as f64).collect(), phase, color, colors: Vec::new(),
        dashed: false, range_m: 106., fade_m: 30.,
    };
    if [&left, &right, &line].iter().any(|points| !points.windows(2).any(|pair| pair.iter().all(Option::is_some))) {
        return Err("the route overlay is missing an asphalt edge or a planned line".into());
    }
    Ok(vec![make_path(left, OverlayPhase::All, 0xFFFF6CF0),
            make_path(right, OverlayPhase::All, 0xFFFF6CF0),
            make_path(line, OverlayPhase::Future, 0xFF5DF5FF)])
}

fn forecast_crossing(plan: &Plan, forecast: &calibration::Forecast, target: usize) -> Option<(f64, f64, f64)> {
    forecast_crossing_from(plan, forecast, target, (plan.start, 0., 0.), 0)
}

fn forecast_crossing_from(plan: &Plan, forecast: &calibration::Forecast, target: usize,
                          mut previous: (Point, f64, f64), mut gate: usize) -> Option<(f64, f64, f64)> {
    for (tick, sample) in forecast.trace.iter().enumerate() {
        if let Some(fraction) = plan.gates.get(gate)?.crossing(previous.0, sample.position) {
            if gate == target {
                return Some(((tick as f64 + fraction) * STEP, previous.1 + fraction * (sample.phase - previous.1),
                    previous.2 + fraction * (sample.speed - previous.2)));
            }
            gate += 1;
        }
        previous = (sample.position, sample.phase, sample.speed);
    }
    None
}

fn predicted_run_up(plan: &Plan, forecast: &calibration::Forecast) -> Option<f64> {
    forecast_crossing(plan, forecast, plan.lap_start).map(|crossing| crossing.0)
}

fn forecast_line(path: &mut OverlayPath, trace: &[calibration::Sample], asphalt: &[[WorldPoint; 3]]) {
    let stride = trace.len().div_ceil(4096).max(1);
    let mut station = 0_f64;
    let (stations, points): (Vec<_>, Vec<_>) = trace.iter().step_by(stride).map(|sample| {
        station = station.max(sample.phase.min(*path.stations.last().unwrap()));
        let [x, z] = sample.position;
        (station, pavement_height([x, z], asphalt).map(|y| [x, y + 0.075, z]))
    }).unzip();
    if points.windows(2).any(|pair| pair.iter().all(Option::is_some)) {
        path.stations = stations;
        path.points = points;
    }
}

fn forecast_wheels(trace: &[calibration::Sample], max_station: f64) -> impl Iterator<Item = OverlayPath> + '_ {
    let stride = trace.len().div_ceil(4096).max(1);
    (0..4).map(move |wheel| {
        let mut station = 0_f64;
        let mut path = OverlayPath { points: Vec::new(), stations: Vec::new(), phase: OverlayPhase::Future,
            color: 0xFFB8BDC7, colors: Vec::new(), dashed: false, range_m: 106., fade_m: 30. };
        for sample in trace.iter().step_by(stride) {
            station = station.max(sample.phase.min(max_station));
            let [x, y, z] = sample.wheel_positions[wheel];
            path.stations.push(station);
            path.points.push(Some([x, y + 0.075, z]));
            path.colors.push(if sample.handbrake { 0xFFFF587D }
                else if sample.brake_command > 0. { 0xFFFFAE57 }
                else if sample.clutch_command > 0. { 0xFF65B9FF }
                else if sample.gas_command > 0. { 0xFF63F2B5 }
                else { path.color });
        }
        path
    })
}

#[derive(Deserialize)]
struct ManualContactSample {
    tick: u32,
    mission_step_ms: u32,
    position_after_native: WorldPoint,
    wheel_contacts_x_y_z: [Option<WorldPoint>; 4],
    brake: f64,
}

fn manual_wheel_paths(plan: &Plan) -> Result<Vec<OverlayPath>> {
    #[derive(Deserialize)]
    struct Batch { #[serde(default)] samples: Vec<Value> }
    let [start, finish] = MANUAL_WITNESS_TICKS;
    let mut samples: Vec<ManualContactSample> = Vec::new();
    for line in BufReader::new(File::open(MANUAL_WITNESS)?).lines() {
        let batch: Batch = serde_json::from_str(&line?)?;
        for sample in batch.samples.into_iter().filter(|sample|
            sample["tick"].as_u64().is_some_and(|tick| (u64::from(start)..=u64::from(finish)).contains(&tick)))
        {
            let sample: ManualContactSample = serde_json::from_value(sample)?;
            if sample.tick != start + samples.len() as u32 || sample.mission_step_ms == 0
                || !sample.brake.is_finite() || sample.wheel_contacts_x_y_z.iter().flatten().flatten().any(|x| !x.is_finite())
            {
                return Err("the manual wheel witness is missing consecutive finite samples".into());
            }
            samples.push(sample);
        }
        if samples.last().is_some_and(|sample| sample.tick == finish) { break; }
    }
    if samples.len() != (finish - start + 1) as usize { return Err("the manual wheel witness is incomplete".into()); }
    let xz = |[x, _, z]: WorldPoint| [x, z];
    let mix = |a: WorldPoint, b: WorldPoint, t: f64| std::array::from_fn(|i| a[i] + t * (b[i] - a[i]));
    let line = |a: usize, b: usize, gate: Gate| -> Result<_> {
        let a = &samples[a];
        let b = &samples[b];
        let t = gate.crossing(xz(a.position_after_native), xz(b.position_after_native))
            .ok_or("the recorded wheels do not bracket the manual ghost's timing line")?;
        Ok((mix(a.position_after_native, b.position_after_native, t), std::array::from_fn(|wheel| {
            a.wheel_contacts_x_y_z[wheel].zip(b.wheel_contacts_x_y_z[wheel]).map(|(a, b)| mix(a, b, t))
        })))
    };
    let n = samples.len();
    let ghost: Value = read(MANUAL_GHOST)?;
    let poses = ghost["poses"].as_array().ok_or("missing manual ghost poses")?;
    if poses.len() < 2 { return Err("incomplete manual ghost poses".into()); }
    for (index, (position, contacts), pose) in [
        (0, line(0, 1, plan.gates[plan.lap_start])?, &poses[0]),
        (n - 1, line(n - 2, n - 1, *plan.gates.last().unwrap())?, poses.last().unwrap()),
    ] {
        if position.iter().enumerate().any(|(i, value)| pose[i].as_f64().is_none_or(|ghost| (ghost - value).abs() > 0.01)) {
            return Err("the recorded wheel paths do not match the manual ghost lap".into());
        }
        samples[index].position_after_native = position;
        samples[index].wheel_contacts_x_y_z = contacts;
    }
    let timed_gate = plan.gates[plan.lap_start];
    let mut station = plan.road.windows(2).position(|row| {
        timed_gate.crossing([row[0][0], row[0][1]], [row[1][0], row[1][1]]).is_some()
    }).ok_or("the manual wheel paths need a route timing station")? as f64;
    let mut paths: Vec<_> = (0..4).map(|_| OverlayPath {
        points: Vec::new(), stations: Vec::new(), colors: Vec::new(), phase: OverlayPhase::Future,
        color: MANUAL_WHEEL_COLOR, dashed: true, range_m: 106., fade_m: 30.,
    }).collect();
    let mark = |sample: &ManualContactSample| (sample.brake > 0.05, sample.wheel_contacts_x_y_z.map(|p| p.is_some()));
    for (i, sample) in samples.iter().enumerate() {
        if i % 2 != 0 && i + 1 < n && mark(&samples[i - 1]) == mark(sample) && mark(sample) == mark(&samples[i + 1]) { continue; }
        let [x, z] = xz(sample.position_after_native);
        let first = (station as usize).saturating_sub(3);
        let last = (station as usize + 16).min(plan.road.len() - 2);
        if let Some((at, _)) = (first..=last).map(|j| {
            let [ax, az, ..] = plan.road[j];
            let [bx, bz, ..] = plan.road[j + 1];
            let [dx, dz] = [bx - ax, bz - az];
            let t = (((x - ax) * dx + (z - az) * dz) / (dx * dx + dz * dz).max(0.001)).clamp(0., 1.);
            (j as f64 + t, (x - ax - t * dx).hypot(z - az - t * dz))
        }).min_by(|a, b| a.1.total_cmp(&b.1)) {
            station = station.max(at);
        }
        for (path, point) in paths.iter_mut().zip(sample.wheel_contacts_x_y_z) {
            path.stations.push(station);
            path.points.push(point.map(|[x, y, z]| [x, y + 0.095, z]));
            path.colors.push(if sample.brake > 0.05 { MANUAL_BRAKE_COLOR } else { MANUAL_WHEEL_COLOR });
        }
    }
    if paths.iter().any(|path| path.points.len() > 4096 || !path.colors.contains(&MANUAL_BRAKE_COLOR)
        || !path.points.windows(2).any(|pair| pair.iter().all(Option::is_some)))
    {
        return Err("the manual recording needs four drawable wheel paths and braking samples".into());
    }
    Ok(paths)
}

fn wait_for_recorder(directory: &Path, file: &str) -> Result<()> {
    let deadline = Instant::now() + Duration::from_secs(45);
    while !directory.join(file).is_file() {
        if directory.join("abort").is_file() || Instant::now() >= deadline {
            return Err(format!("Fair Play recorder did not signal {file}").into());
        }
        thread::sleep(Duration::from_millis(50));
    }
    Ok(())
}

fn native_ghost(game: &mut Bridge, actor: &Value, car: &Value, route: &[Value],
                contact_origin: Option<usize>) -> Result<(Value, Vec<[Option<WorldPoint>; 4]>)> {
    let file = game.call("model.file", json!({"actor": actor}))?;
    let model = file["file"].as_str().and_then(|file| file.rsplit(['/', '\\']).next())
        .ok_or("the native ghost has no car model")?;
    let wheels = car["wheels"].as_array().filter(|wheels| wheels.len() == 4)
        .ok_or("the native ghost needs four wheels")?;
    let mut radius = 0.;
    for wheel in wheels {
        let value = game.floats(address(&wheel["wheel"])? + 0x10c, 1)?[0];
        if !value.is_finite() || value <= 0. { return Err("invalid native ghost wheel radius".into()); }
        radius += value * 0.25;
    }
    let mut poses = Vec::with_capacity(route.len());
    let mut motion = Vec::with_capacity(route.len());
    let mut contacts = Vec::new();
    let mut phase = 0.;
    for start in (0..route.len()).step_by(250) {
        let limit = (route.len() - start).min(250);
        let block = game.call("bolt_pair.trace", json!({"lane": 0, "start": start, "limit": limit}))?;
        let rows = block["samples"].as_array().filter(|rows| rows.len() == limit)
            .ok_or("incomplete native ghost trace")?;
        for (i, row) in rows.iter().enumerate() {
            let words = row.as_array().filter(|words| words.len() == 171).ok_or("invalid native ghost sample")?;
            let mut sample = [0.; 26];
            for (value, word) in sample.iter_mut().zip(words) {
                *value = f32::from_bits(word.as_u64().ok_or("invalid native ghost word")? as u32);
                if !value.is_finite() { return Err("nonfinite native ghost sample".into()); }
            }
            let tick = start + i;
            if contact_origin.is_some_and(|origin| tick > origin) {
                let mut native = [0; 171];
                for (value, word) in native.iter_mut().zip(words) {
                    *value = word.as_u64().ok_or("invalid native contact word")? as u32;
                }
                contacts.push(native_wheel_contacts(&native).map(|p| p.map(|p| p.map(f64::from))));
            }
            if tick > 0 {
                if (sample[25] - STEP as f32).abs() > 1e-6 { return Err("invalid native ghost timestep".into()); }
                let speed = sample[3..6].iter().zip(&sample[12..15]).map(|(&v, &f)| f64::from(v * f)).sum::<f64>();
                phase = (phase + speed * STEP / radius).rem_euclid(std::f64::consts::TAU);
            }
            let pose: Vec<_> = sample[..3].iter().chain(&sample[15..21]).chain(&sample[12..15]).copied().collect();
            let braking = route[tick][9].as_f64().ok_or("missing native ghost brake command")? > 0.05;
            poses.push(pose);
            motion.push(json!([sample[23], phase, braking]));
        }
    }
    Ok((json!({"model": model, "step_ms": 16, "pose_source": "native_body", "poses": poses, "motion": motion}), contacts))
}

fn observer_parking(game: &mut Bridge, plan: &Plan, height: f64) -> Result<WorldPoint> {
    let stride = (plan.road.len() / 8).max(1);
    for &[x, z, ..] in plan.road.iter().step_by(stride) {
        for radius in [30., 60., 120.] {
            for heading in 0..8 {
                let (sin, cos) = (f64::from(heading) * std::f64::consts::FRAC_PI_4).sin_cos();
                let [px, pz] = [x + radius * cos, z + radius * sin];
                let clear = plan.road.iter().zip(&plan.edges).all(|(point, &[left, right])| {
                    (point[0] - px).hypot(point[1] - pz) > left.abs().max(right.abs()) + 20.
                });
                if !clear { continue; }
                let ground = game.call("world.ground", json!({"at": [px, height + 80., pz], "depth": 160.}))?;
                if let Some(y) = ground["height"].as_f64().filter(|y| y.is_finite())
                    && ground["normal"][1].as_f64().is_some_and(|normal| normal >= 0.94)
                {
                    return Ok([px, y + 0.4, pz]);
                }
            }
        }
    }
    Err("no ground outside the race corridor for the observer car".into())
}

fn stage_manual_ghost(game: &mut Bridge, plan: &Plan, actor: &Value, parked_car: &Value, parking: WorldPoint) -> Result<()> {
    let mut ghost: Value = read(MANUAL_GHOST)?;
    let expected = ghost["model"].as_str().ok_or("the manual reference has no car model")?.to_owned();
    let lap_s = ghost["lap_s"].as_f64().filter(|time| (time - REFERENCE_LAP_S).abs() < 0.001)
        .ok_or("the manual reference is not the verified 80.091 second lap")?;
    let mut geometry = None;
    for candidate in [actor, parked_car] {
        let file = game.call("model.file", json!({"actor": candidate}))?;
        if file["file"].as_str().and_then(|file| file.rsplit(['/', '\\']).next())
            .is_some_and(|model| model.eq_ignore_ascii_case(&expected)) {
            geometry = Some(candidate.clone());
            break;
        }
    }
    let donor = if geometry.is_none() {
        let spawned = game.call("world.spawn", json!({"car": "Brubaker 4WD", "color": 0,
            "at": [parking[0], parking[1] + 5., parking[2]], "dir": [1., 0., 0.], "ground": false}))?;
        Some(spawned["actor"].clone())
    } else { None };
    let stage = (|| -> Result<()> {
        ghost["geometry_actor"] = json!(address(geometry.as_ref().or(donor.as_ref()).unwrap())?);
        let geometry_actor = ghost["geometry_actor"].clone();
        ghost["start_gate_sync"] = json!({"actor": address(actor)?, "gates": &plan.gates[..=plan.lap_start]});
        let armed = game.call("race_ghost.start", ghost)?;
        if armed["active"] != true || armed["waiting_for_start_gate"] != true || armed["visible"] != false
            || armed["tick"] != 0 || armed["animated_wheels"] != 4 {
            return Err("the manual ghost was not armed hidden with four animated wheels".into());
        }
        eprintln!("Manual reference {lap_s:.3} s armed at the timing line");
        if let Some(path) = std::env::var_os("MML_FAIR_PLAY_ARCHIVE_GHOST") {
            let mut archive: Value = read(Path::new(&path))?;
            if archive["model"].as_str().is_none_or(|model| !model.eq_ignore_ascii_case(&expected)) {
                return Err("the archive ghost must use the verified reference car model".into());
            }
            archive["geometry_actor"] = geometry_actor;
            let armed = game.call("race_ghost.add", archive)?;
            let extra = &armed["comparisons"][0];
            if armed["ghosts"] != 2 || extra["visible"] != false || extra["animated_wheels"] != 4 {
                return Err(format!("the archive ghost did not arm on the shared start trigger: {armed}").into());
            }
        }
        Ok(())
    })();
    let removal = donor.map(|actor| game.call("world.remove", json!({"actor": actor}))).transpose();
    stage.and(removal.map(|_| ()))
}

impl Plan {
    fn race_timing(&self) -> Result<Value> {
        let mut timing = json!({"gates": self.gates});
        if self.lap_start + 1 < self.gates.len() {
            timing["lap_start"] = json!(self.lap_start);
        }
        if let Some(seconds) = self.predicted_lap_s {
            if !seconds.is_finite() || seconds <= 0. {
                return Err("the predicted lap time must be positive and finite".into());
            }
            timing["target_s"] = json!(seconds);
        }
        Ok(timing)
    }
}

fn prepare(game: &mut Bridge, source: &str, output: &Path, run_up_m: f64) -> Result<()> {
    let (reference, finish, distance) = course(read(source)?, run_up_m)?;
    let asphalt = pavement(&survey_mesh(game, &reference, 18., false)?);
    let mut sampled = Vec::new();
    for (&[x, z], &station) in reference.points.iter().zip(&reference.stations) {
        let [nx, nz] = right(reference.direction(station));
        let [lo, hi] = nearest_paved_strip(&asphalt, [x,z,nx,nz,0.], 4.)
            .filter(|[lo, hi]| lo.max(-hi) <= 10.)
            .ok_or_else(|| format!("no paved racing strip at {station:.1} m ({x:.1}, {z:.1})"))?;
        // A reference wheel can ride a kerb. Use an interior car centre as the geometry seed.
        let offset = 0_f64.clamp(lo + 2., hi - 2.);
        sampled.push([x + nx * offset, z + nz * offset]);
    }
    let line = Line::new(sampled)?;
    let car = game.call("car", json!({}))?;
    let wheels = footprint(game, &car)?;
    let shift = motor(game, &car)?;
    let road: Vec<_> = line.points.iter().zip(&line.stations).map(|(&[x, z], &s)| {
        let [nx, nz] = right(line.direction(s));
        [x, z, nx, nz, 30.]
    }).collect();
    let gates_in = |begin: usize, end: usize| (begin..end).step_by(85).map(|s| Gate {
        centre_xz: line.point(s as f64), forward_xz: line.direction(s as f64), bounds_m: [-12., 12.],
    }).collect::<Vec<_>>();
    let first_crossing_m = line.points.windows(2).enumerate().find_map(|(i, pair)| {
        finish.crossing(pair[0], pair[1]).map(|fraction| line.stations[i] + fraction * (line.stations[i + 1] - line.stations[i]))
    }).ok_or("the surveyed line missed the first finish crossing")?;
    let mut gates = gates_in(75, (first_crossing_m - 20.) as usize);
    let lap_start = gates.len();
    gates.push(finish);
    gates.extend(gates_in((first_crossing_m + 50.) as usize, (line.length() - 45.) as usize));
    gates.push(finish);
    eprintln!("Fair Play {distance:.1} m, {first_crossing_m:.1} m measured run-up, {} paved triangles, {} ordered gates", asphalt.len(), gates.len());
    let result: Profile = profile(serde_json::from_value(json!({"road": road, "asphalt": asphalt,
        "stations": line.stations, "wheels": wheels, "expanded_search": false,
        "limits": {"lateral": 9.5, "braking": 8.0}}))?)?;
    let result = serde_json::to_value(result)?;
    let road: Vec<[f64; 5]> = serde_json::from_value(result["road"].clone())?;
    let edges: Vec<Point> = serde_json::from_value(result["edges"].clone())?;
    write(output, Plan {
        road, edges, overlay: Vec::new(),
        start: line.points[0], direction: line.direction(0.), wheels, gates, lap_start, shift,
        predicted_lap_s: None, asphalt_only: false, adaptive_steering: false, adaptive_steering_from: 0,
        preview_tracking: false, joint_policy: false,
        road_material_mask: None, contact_survey_path: Vec::new(),
        actions: Vec::new(), release_alternatives: Vec::new(), exit_portfolio: None, tick_brake: None,
    })
}

struct SearchOptions<'a> { image: &'a Path, budget_s: u64, allow_kerbs: bool, refine: bool, prepare_only: bool, joint: bool }

type SettledSample = ([u32; 171], [f32; 4]);

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
#[derive(Serialize, Deserialize)]
struct PreparedSearch {
    plan: Plan,
    scene: Value,
    road: Vec<[f64; 5]>,
    edges: Vec<Point>,
    surface: Vec<Point>,
    incumbent: bool,
    samples: Vec<(Vec<u32>, [f32; 4])>,
}

fn settle(game: &mut Bridge, actor: &Value) -> Result<(Value, [u32; 171])> {
    let number = address(actor)?;
    game.call("bolt_pair.arm", json!({"cars": [{"actor": number, "seed": SEED}],
        "common": [{"ticks": 75, "gas": 0., "gear": 1}], "secondary_controls": true}))?;
    game.replay(75)?;
    game.call("bolt_pair.arm", json!({"cars": [{"actor": number, "seed": SEED}],
        "common": [{"gas": 1., "gear": 1}], "secondary_controls": true}))?;
    let native = game.call("car", json!({"car": actor}))?;
    Ok((native, calibration::capture_release(game)?))
}

fn sample_release(game: &mut Bridge, spawn: &Value) -> Result<SettledSample> {
    let actor = game.call("world.spawn", spawn.clone())?["actor"].clone();
    let result: Result<SettledSample> = (|| {
        let (native, release) = settle(game, &actor)?;
        let wheels = native["wheels"].as_array().filter(|w| w.len() == 4).ok_or("missing sampled wheels")?;
        let mut spin = [0.; 4];
        for (ramp, wheel) in spin.iter_mut().zip(wheels) {
            *ramp = game.floats(address(&wheel["wheel"])? + 0xc8, 1)?[0] as f32;
        }
        Ok((release, spin))
    })();
    let disarm = game.call("bolt_pair.disarm", json!({}));
    let remove = game.call("world.remove", json!({"actor": actor}));
    let sample = result?;
    disarm?;
    remove?;
    Ok(sample)
}

struct MatchedRelease {
    model: String,
    staging: WorldPoint,
    direction: WorldPoint,
    wheels: [[u32; 12]; 4],
}

fn prepare_matched_release(game: &mut Bridge, plan: &Plan, car_name: &str) -> Result<MatchedRelease> {
    let [x, z] = plan.start;
    let ground = game.call("world.ground", json!({"at": [x, 45., z], "depth": 100}))?;
    if ground["surface"] != 1 { return Err("matched release requires surveyed asphalt".into()); }
    let y = ground["height"].as_f64().ok_or("missing release elevation")?;
    let direction = [plan.direction[0], 0., plan.direction[1]];
    let actor = game.call("world.spawn", json!({"car": car_name, "color": 0, "ground": false,
        "at": [x, y + 6., z], "dir": direction}))?["actor"].clone();
    let result = (|| -> Result<MatchedRelease> {
        let placed = game.call("world.teleport", json!({"actor": actor,
            "to": [x, y + 0.5, z], "dir": direction, "repair": false}))?;
        if placed["actor"] != actor { return Err("could not place the matched release donor".into()); }
        let model = game.call("model.file", json!({"actor": actor}))?;
        let model = model["file"].as_str().and_then(|path| path.rsplit(['/', '\\']).next())
            .ok_or("missing matched release model")?.to_owned();
        let number = address(&actor)?;
        game.call("bolt_pair.arm", json!({"cars": [{"actor": number, "seed": SEED}],
            "common": [{"ticks": 76, "gas": 0., "gear": 1}], "secondary_controls": true}))?;
        game.replay(76)?;
        let trace = game.call("bolt_pair.trace", json!({}))?;
        if trace["wrong_step"] != false || !trace["draws"].as_array().is_some_and(|draws|
            draws.iter().any(|draw| draw.as_u64().unwrap_or(0) > 0)) {
            return Err("matched release did not settle with native seeded wheel contacts".into());
        }
        game.call("bolt_pair.disarm", json!({}))?;
        game.call("bolt_pair.save_release", json!({"actor": number}))?;
        game.call("bolt_pair.arm", json!({"cars": [{"actor": number, "seed": SEED}],
            "common": [{"gas": 0.}], "secondary_controls": true}))?;
        let words = calibration::capture_release(game)?;
        let wheels = std::array::from_fn(|wheel| {
            let base = 35 + 34 * wheel;
            std::array::from_fn(|i| words[base + if i < 3 { 18 + i } else { 22 + i }])
        });
        Ok(MatchedRelease { model, staging: [x + 10. * direction[0], y + 10., z + 10. * direction[2]],
            direction, wheels })
    })();
    let disarm = game.call("bolt_pair.disarm", json!({}));
    let remove = game.call("world.remove", json!({"actor": actor}));
    let release = result?;
    disarm?;
    remove?;
    game.replay(1)?;
    Ok(release)
}

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
fn search_plan(game: &mut Bridge, mut plan: Plan, mesh: &[calibration::Face], native_car: &Value,
               release: &[u32; 171], samples: &[SettledSample], options: &SearchOptions<'_>, output: &Path) -> Result<()> {
    if plan.tick_brake.is_some() {
        return Err("a recorded tick-brake plan can be replayed; search requires a geometry survey or a spatial plan".into());
    }
    let mut road = plan.road.clone();
    let incumbent_offsets = plan.asphalt_only.then(|| vec![0.; road.len()]);
    let survey_edges = !plan.asphalt_only || options.allow_kerbs && plan.road_material_mask.is_none();
    if options.allow_kerbs {
        plan.road_material_mask = Some((1 << 1) | (1 << 4));
    }
    let mut surface = Vec::new();
    let edges = if !survey_edges {
        // The contact mesh is fresh, but changing the saved feedback edges
        // changes the incumbent's commands even when its centre line is identical.
        plan.edges.clone()
    } else {
        let allowed = plan.road_material_mask.unwrap_or(1 << 1);
        let pavement: Vec<_> = mesh.iter()
            .filter(|face| 1u64.checked_shl(face.material.into()).unwrap_or(0) & allowed != 0)
            .map(|face| face.vertices).collect();
        let mut edges = Vec::with_capacity(road.len());
        for (index, row) in road.iter_mut().enumerate() {
            let [[lo, y_lo], [hi, y_hi]] = nearest_asphalt_section(&pavement, *row, 2.)
                .ok_or_else(|| format!("no surveyed legal pavement at station {index}"))?;
            let center = if index == 0 || plan.asphalt_only { 0. } else { (lo + hi) * 0.5 };
            let bank = (y_hi - y_lo) / (hi - lo).max(0.01);
            surface.push([y_lo + (center - lo) * bank, bank]);
            row[0] += center * row[2];
            row[1] += center * row[3];
            edges.push([lo - center, hi - center]);
        }
        let last = plan.gates.len() - 1;
        for (index, gate) in plan.gates.iter_mut().enumerate() {
            if index == plan.lap_start || index == last { continue; }
            let [x, z] = gate.centre_xz;
            let [nx, nz] = right(gate.forward_xz);
            if let Some(section) = nearest_asphalt_section(&pavement, [x, z, nx, nz, 0.], 2.) {
                gate.bounds_m = section.map(|point| point[0]);
            }
        }
        edges
    };
    plan.asphalt_only = true;
    let (mut scene, encoded) = calibration::scene(game, native_car, &plan, mesh, release)?;
    if options.prepare_only {
        return write(output, PreparedSearch { plan, scene: serde_json::from_slice(&encoded)?, road, edges, surface,
            incumbent: incumbent_offsets.is_some(),
            samples: samples.iter().map(|(words, ramps)| (words.to_vec(), *ramps)).collect() });
    }
    let wheels = plan_wheels(&plan)?;
    finish_search(&mut scene, &encoded, plan, mml_race_kernels::rollout::FlyingRibbon {
        wheels, road, edges, surface, incumbent_offsets,
    }, samples, options, output)
}

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
fn plan_wheels(plan: &Plan) -> Result<[Point; 4]> {
    Ok(plan.wheels.as_slice().try_into().map_err(|_| "the optimizer needs four wheels")?)
}

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
fn finish_search(scene: &mut mml_race_kernels::rollout::Scene, encoded: &[u8], mut plan: Plan,
                 ribbon: mml_race_kernels::rollout::FlyingRibbon,
                 samples: &[SettledSample], options: &SearchOptions<'_>, output: &Path) -> Result<()> {
    if options.joint {
        let report = scene.search_joint_flying(encoded, ribbon, &plan.road, calibration::request(&plan)?,
            plan.lap_start, samples, options.budget_s, options.image)?;
        plan.road = report.road.iter().map(|row| row.map(f64::from)).collect();
        plan.edges = report.edges.iter().map(|row| row.map(f64::from)).collect();
        plan.actions = report.plan.clone();
        plan.shift["longitudinal"] = serde_json::to_value(report.longitudinal)?;
        plan.joint_policy = true;
        plan.release_alternatives.clear();
        plan.predicted_lap_s = report.times_s.first().copied();
        let mut saved = serde_json::to_value(plan)?;
        let mut stats = serde_json::to_value(report)?;
        if let Some(record) = stats.as_object_mut() { record.remove("road"); record.remove("edges"); record.remove("plan"); }
        saved["joint_search"] = stats.clone();
        write(output, saved)?;
        println!("{stats}");
        return Ok(());
    }
    let report = scene.search_flying_lap(encoded, ribbon, calibration::request(&plan)?,
        plan.lap_start, options.budget_s, options.image, samples, options.refine)?;
    plan.road = report.road.iter().map(|row| row.map(f64::from)).collect();
    plan.edges = report.edges.iter().map(|row| row.map(f64::from)).collect();
    plan.actions = report.actions.clone();
    plan.release_alternatives = report.release_alternatives.iter().map(|option| PlanAlternative {
        road: option.road.clone(), edges: option.edges.clone(), actions: option.actions.clone(),
    }).collect();
    plan.predicted_lap_s = Some(report.lap_s);
    let mut saved = serde_json::to_value(plan)?;
    let mut stats = serde_json::to_value(&report)?;
    if let Some(record) = stats.as_object_mut() { record.remove("road"); record.remove("edges"); record.remove("actions"); }
    saved["cuda_search"] = stats.clone();
    write(output, saved)?;
    println!("{stats}");
    Ok(())
}

#[cfg(not(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64")))]
fn search_plan(_: &mut Bridge, _: Plan, _: &[calibration::Face], _: &Value,
               _: &[u32; 171], _: &[SettledSample], options: &SearchOptions<'_>, _: &Path) -> Result<()> {
    Err(format!("{} requires the CUDA build ({} s requested)", options.image.display(), options.budget_s).into())
}

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
fn choose_native_exit(scene: &mut mml_race_kernels::rollout::Scene, encoded: &[u8], plan: &Plan,
                      options: &ExitPortfolio, sample: &Value, gate: usize) -> Result<Value> {
    let phase = sample["phase"].as_f64().ok_or("missing continuation phase")?;
    let tick = sample["tick"].as_u64().ok_or("missing continuation tick")?;
    let actions = json!(plan.actions);
    let cursor = actions.as_array().ok_or("missing continuation actions")?
        .partition_point(|edit| edit[1].as_f64().is_some_and(|end| end <= phase));
    let mut alternatives = json!(options.alternatives);
    for (i, option) in alternatives.as_array_mut().ok_or("missing exit alternatives")?.iter_mut().enumerate() {
        option["id"] = json!(format!("exit-{}", i + 1));
    }
    let request = json!({"gates": plan.gates, "max_ticks": TICKS, "shift_model": plan.shift, "wheels": plan.wheels,
        "policy": {"id":"armed", "road":plan.road, "edges":plan.edges, "actions":actions},
        "entry": {"id":"native-exit", "next_gate":gate, "tick":tick, "words":sample["words"], "rng":sample["rng"],
            "spin_ramps":sample["wheel_spin_ramps"], "previous_speed":sample["previous_speed"],
            "driver":{"phase":phase,"brake_ramp":0.,"pedal":sample["pedal"],"previous_brake":sample["previous_brake"],
                "station":sample["station"],"cursor":cursor,"command_tick":tick}},
        "through_gate":plan.gates.len()-1, "scoring_gate":options.scoring_gate,
        "committed_through":options.committed_through, "alternatives":alternatives});
    let image = std::env::var_os("MML_FAIR_PLAY_EXIT_CUDA_IMAGE").ok_or("missing CUDA image for exit selection")?;
    scene.choose_joint_continuation(encoded, serde_json::from_value(request)?, Path::new(&image))
}

#[cfg(not(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64")))]
fn choose_native_exit(_: &mut mml_race_kernels::rollout::Scene, _: &[u8], _: &Plan, _: &ExitPortfolio,
                      _: &Value, _: usize) -> Result<Value> {
    Err("exit selection requires the CUDA build".into())
}

fn drive(game: &mut Bridge, mut plan: Plan, mesh: &[calibration::Face], car_name: &str, mode: &str,
         search: Option<SearchOptions<'_>>, output: &Path, film: Option<&Path>, matched: Option<&MatchedRelease>) -> Result<()> {
    let manual_film = film.is_some_and(|directory| directory.join("manual-reference").is_file());
    let run_up_only = mode == "drive-run-up";
    let manual_wheels = film.is_some_and(|directory| directory.join("manual-wheel-paths").is_file());
    if manual_wheels && !manual_film { return Err("manual wheel paths need the verified manual ghost".into()); }
    let release_selection = (mode == "drive" || manual_film) && !plan.joint_policy;
    let car = game.call("car", json!({}))?;
    let [x, z] = plan.start;
    let ground = game.call("world.ground", json!({"at": [x, 45., z], "depth": 100}))?;
    if ground["surface"] != 1 { return Err("the run-up start is not on asphalt".into()); }
    let y = ground["height"].as_f64().ok_or("missing run-up elevation")?;
    let dir = [plan.direction[0], 0., plan.direction[1]];
    let spawn = json!({"car": car_name, "color": 0, "at": [x, y + 0.5, z], "dir": dir, "ground": false});
    let mut actor = None;
    let mut overlay_active = false;
    let result = (|| -> Result<()> {
        let parking = observer_parking(game, &plan, y)?;
        game.call("world.teleport", json!({"actor": car["car"], "to": parking, "dir": [1., 0., 0.]}))?;
        let samples = if search.is_some() {
            (0..2).map(|_| sample_release(game, &spawn)).collect::<Result<Vec<_>>>()?
        } else { Vec::new() };
        let actor = actor.insert(if let Some(matched) = matched {
            let group = game.call("bolt_pair.spawn_group", json!({"count": 1,
                "model": matched.model, "staging": matched.staging, "direction": matched.direction}))?;
            json!(format!("0x{:X}", group[0].as_u64().ok_or("missing matched release actor")?))
        } else {
            game.call("world.spawn", spawn)?["actor"].clone()
        });
        let number = address(actor)?;
        let (native_car, release) = if let Some(matched) = matched {
            game.call("bolt_pair.arm", json!({"cars": [{"actor": number, "seed": SEED, "wheel_release": matched.wheels}],
                "common": [{"ticks": 4, "gas": 0., "gear": 1}], "secondary_controls": true}))?;
            game.replay(3)?;
            game.call("bolt_pair.arm", json!({"cars": [{"actor": number, "seed": SEED, "wheel_release": matched.wheels}],
                "common": [{"gas": 1., "gear": 1}], "secondary_controls": true}))?;
            (game.call("car", json!({"car": actor}))?, calibration::capture_release(game)?)
        } else {
            settle(game, actor)?
        };
        plan.wheels = footprint(game, &native_car)?;
        plan.refresh_native_motor(motor(game, &native_car)?);
        let started = Instant::now();
        if let Some(options) = search {
            return search_plan(game, plan, mesh, &native_car, &release, &samples, &options, output);
        }
        if mode == "snapshot" {
            let (_, encoded) = calibration::scene(game, &native_car, &plan, mesh, &release)?;
            let scene: Value = serde_json::from_slice(&encoded)?;
            return write(output, json!({"scene": scene, "request": calibration::request_value(&plan),
                "release": release.as_slice(), "plan": plan}));
        }
        let mut rolling_scene = if game.call("bolt_pair.rolling", json!({}))?["staged"] == true {
            Some(calibration::scene(game, &native_car, &plan, mesh, &release)?)
        } else { None };
        let exit_options = plan.exit_portfolio.clone();
        if let Some(options) = &exit_options {
            if rolling_scene.is_none() || run_up_only || film.is_some()
                || !(plan.lap_start < options.after_gate && options.after_gate < options.scoring_gate
                    && options.scoring_gate < plan.gates.len() - 1) || options.alternatives.is_empty() {
                return Err("exit selection requires a rolling drive and ordered decision, scoring and guard gates".into());
            }
        }
        let prediction = rolling_scene.is_none().then(||
            calibration::forecast(game, &native_car, &mut plan, mesh, &release, release_selection));
        let calibration_s = started.elapsed().as_secs_f64();
        let (mut forecast, failure) = match prediction {
            Some(Ok(forecast)) => {
                let run_up = predicted_run_up(&plan, &forecast);
                plan.predicted_lap_s = forecast.time_s.zip(run_up).filter(|_| !run_up_only)
                    .map(|(finish, start)| finish - start);
                if forecast.time_s.is_some() {
                    if let Some(line) = plan.overlay.iter_mut().find(|path| matches!(path.phase, OverlayPhase::Future)) {
                        forecast_line(line, &forecast.trace, &pavement(mesh));
                    }
                    if let Some(lap) = plan.predicted_lap_s {
                        eprintln!("Rust predicts a {lap:.3} s flying lap from the captured release ({calibration_s:.2} s)");
                    } else if let Some((_, _, speed)) = forecast_crossing(&plan, &forecast, plan.lap_start) {
                        eprintln!("Rust predicts {:.3} km/h at the run-up finish from the captured release ({calibration_s:.2} s)", speed * 3.6);
                    }
                } else {
                    eprintln!("Rust forecast stopped after {} ticks (first off-road tick {:?})", forecast.trace.len(), forecast.first_off_asphalt);
                }
                (Some(forecast), None)
            }
            Some(Err(error)) => {
                plan.predicted_lap_s = None;
                eprintln!("Vehicle forecast unavailable: {error}");
                (None, Some(error.to_string()))
            }
            None => {
                plan.predicted_lap_s = None;
                (None, None)
            }
        };
        let mut rolling_origin = None;
        let mut forecast_origin = None;
        let mut exit_choice = None;
        let mut prediction = json!({"seconds": calibration_s, "error": failure,
            "source": if rolling_scene.is_some() { "handoff_pending" } else { "standing_release" },
            "run_up_s": forecast.as_ref().and_then(|f| predicted_run_up(&plan, f)),
            "start_speed_kmh": forecast.as_ref().and_then(|f| forecast_crossing(&plan, f, plan.lap_start))
                .map(|(_, _, speed)| speed * 3.6),
            "first_off_asphalt": forecast.as_ref().and_then(|f| f.first_off_asphalt),
            "release_repair": forecast.as_ref().is_some_and(|f| f.release_repair),
            "release_alternative": forecast.as_ref().and_then(|f| f.release_alternative),
            "release_alternative_baseline": forecast.as_ref().and_then(|f| f.release_alternative_baseline)
                .map(|(entry, lap_s)| json!({"entry_kmh": entry * 3.6, "lap_s": lap_s})),
            "ticks": forecast.as_ref().map(|f| f.trace.len())});
        if mode == "calibrate" {
            let receipt = json!({"car": car_name, "predicted_lap_s": plan.predicted_lap_s, "prediction": prediction});
            write(output, &receipt)?;
            println!("{receipt}");
            return if let Some(failure) = prediction["error"].as_str() { Err(failure.to_owned().into()) } else { Ok(()) };
        }
        if let Some(directory) = film {
            if rolling_scene.is_none() {
                let forecast = forecast.as_ref().filter(|forecast| forecast.time_s.is_some())
                    .ok_or("the film needs a complete forecast for its wheel paths")?;
                plan.overlay.retain(|path| matches!(path.phase, OverlayPhase::All));
                plan.overlay.extend(forecast_wheels(&forecast.trace, (plan.road.len() - 1) as f64));
            }
            if manual_wheels { plan.overlay.extend(manual_wheel_paths(&plan)?); }
            overlay_active = true;
            if manual_film {
                stage_manual_ghost(game, &plan, actor, &car["car"], parking)?;
            } else {
                let mut ghost: Value = read(directory.join("ghost.json"))?;
                ghost["geometry_actor"] = json!(number);
                game.call("race_ghost.start", ghost)?;
            }
        } else {
            overlay_active = true;
            stage_manual_ghost(game, &plan, actor, &car["car"], parking)?;
        }
        let mut lane = json!({"actor": number, "seed": SEED,
            "draft": {"finish_index": plan.road.len() - 1, "handbrake_index": 1, "handbrake_ticks": 0,
                      "speed_offset": 0., "shift_offset": 0.}});
        if let Some(matched) = matched { lane["wheel_release"] = json!(matched.wheels); }
        let guarded_probe = std::env::var("MML_FAIR_PLAY_GUARDED_PROBE").ok();
        let sustained_stall = guarded_probe.as_deref() == Some("stalled-stop");
        let cuda_probe = guarded_probe.as_deref() == Some("cuda");
        if guarded_probe.as_deref().is_some_and(|mode| !matches!(mode, "active" | "stalled" | "stalled-stop" | "cuda"))
            || guarded_probe.is_some() && (!plan.asphalt_only || plan.tick_brake.is_some() || film.is_some())
        {
            return Err("guarded probe requires an asphalt policy without a tick schedule or video capture".into());
        }
        let live_recovery = guarded_probe.is_some() || release_selection && plan.asphalt_only && plan.tick_brake.is_none()
            && std::env::var_os("MML_FAIR_PLAY_LIVE_RECOVERY").is_some();
        if !plan.actions.is_empty() || live_recovery {
            lane["spatial_pedal_edits"] = json!(plan.actions);
            lane["steering_transition"] = json!(calibration::ACTION_TRANSITION);
        }
        if live_recovery { lane["preview_mode"] = json!(2); }
        if let Some(brake) = &plan.tick_brake {
            let capabilities = game.call("bolt_pair.fleet", json!({}))?;
            if capabilities["tick_brake_supported"] != true {
                return Err("the native driver needs tick-brake support".into());
            }
            lane["tick_brake"] = json!(brake);
        }
        if let Some(options) = &exit_options {
            lane["exit_continuations"] = json!(options.alternatives);
        }
        let mut arm = json!({"cars": [lane],
            "common": [{"ticks": TICKS, "gas": 1., "gear": 1}], "secondary_controls": true,
            "adaptive_steering": plan.adaptive_steering,
            "adaptive_steering_from": plan.adaptive_steering_from,
            "preview_tracking": plan.preview_tracking,
            "road": plan.road, "edges": plan.edges, "wheel_footprint": plan.wheels, "shift_model": plan.shift,
            "main_audio": true, "capture_audio": film.is_some(), "race_hud": true, "race_timing": plan.race_timing()?});
        let mut cuda_worker = None;
        if live_recovery {
            let gate_offset = if guarded_probe.is_some() { 1 } else { 4 };
            let (_, opening, _) = forecast.as_ref().and_then(|forecast| forecast_crossing(&plan, forecast, plan.lap_start + gate_offset))
                .ok_or("live recovery needs a forecast through the complete opening")?;
            let finish = (plan.road.len() - 1) as f64;
            if opening >= finish { return Err("the recovery range is after the route finish".into()); }
            let mut model = calibration::live_recovery_model(game, &native_car, &plan, mesh, &release)?;
            if let Some(mode) = guarded_probe.as_deref() {
                let width = if sustained_stall { 65. } else if cuda_probe { 25. } else { 3. };
                arm["preview_range"] = json!([opening, (opening + width).min(finish)]);
                arm["preview_every"] = json!(1);
                model.as_object_mut().ok_or("missing guarded preview model")?.remove("recovery_recheck_ticks");
                model["max_ticks"] = json!(32);
                model["guarded_recovery"] = json!(true);
                model["probe_stalled_planner"] = json!(matches!(mode, "stalled" | "stalled-stop"));
                model["adaptive_search"] = json!(true);
                if cuda_probe {
                    model["max_ticks"] = json!(16);
                    let (child, link) = launch_cuda_probe(&model, plan.lap_start + 2, output)?;
                    cuda_worker = Some(child);
                    model["cuda_probe"] = link;
                }
            } else {
                arm["preview_range"] = json!([opening, finish]);
                arm["preview_every"] = json!(calibration::LIVE_RECOVERY_CADENCE);
            }
            arm["preview_model"] = model;
        }
        let _cuda_worker = cuda_worker;
        game.call("bolt_pair.arm", arm)?;
        if plan.preview_tracking && game.call("bolt_pair.fleet", json!({}))?["preview_tracking"] != true {
            return Err("the native fixture did not arm preview route tracking".into());
        }
        let physical_pedals = game.call("bolt_pair.fleet", json!({}))?["physical_pedals"].as_bool().unwrap_or(false);
        if physical_pedals != plan.uses_physical_pedals() {
            return Err("the native fixture did not arm the requested pedal feedback".into());
        }
        if plan.adaptive_steering {
            let feedback = game.call("bolt_pair.fleet", json!({}))?;
            if feedback["adaptive_steering"] != true || feedback["adaptive_steering_from"] != plan.adaptive_steering_from {
                return Err("the native fixture did not arm the requested adaptive steering interval".into());
            }
        }
        if forecast.is_some() && release != calibration::capture_release(game)? {
            return Err("the live release changed since the forecast was captured".into());
        }
        let camera = game.call("camera.game", json!({"follow": actor, "mode": 9}))?;
        let road_xz: Vec<Point> = plan.road.iter().map(|row| [row[0], row[1]]).collect();
        let active_paths: Vec<_> = plan.overlay.iter()
            .filter(|path| rolling_scene.is_none() || matches!(path.phase, OverlayPhase::All)).collect();
        let drawn = game.call("race_ghost.paths", json!({"anchor_actor": number, "road_xz": road_xz,
            "paths": active_paths, "route_legend": rolling_scene.is_none() && (film.is_none() || manual_film)}))?;
        if manual_wheels && drawn["path_count"] != 10 {
            return Err("the film did not arm both sets of wheel paths and the pavement edges".into());
        }
        overlay_active = true;
        if let Some(directory) = film {
            write(&directory.join("ready.json"), camera)?;
            wait_for_recorder(directory, "go")?;
        }
        let mut crossings = Vec::new();
        let mut previous = None;
        let mut grass = None;
        let mut non_asphalt = None;
        let allowed = plan.road_material_mask.unwrap_or(1 << 1);
        let mut tick = 0;
        let mut stop_ticks = 0;
        let mut stopped = false;
        let mut path = Vec::new();
        while !stopped && tick < TICKS && crossings.len() < plan.gates.len() && grass.is_none() && non_asphalt.is_none() {
            if film.is_some_and(|directory| directory.join("abort").is_file()) {
                return Err("Fair Play recording stopped".into());
            }
            let block = if run_up_only && let Some(finish) = prediction["run_up_s"].as_f64() {
                ((finish / STEP).floor() as usize).saturating_sub(tick + 4).clamp(1, 250)
            } else if exit_choice.is_none() && exit_options.as_ref().is_some_and(|options| crossings.len() >= options.after_gate) {
                1
            } else if rolling_scene.is_some() && rolling_origin.is_none() { 64 } else if exit_choice.is_none() && exit_options.is_some() {
                32
            } else { 250 };
            game.replay((TICKS - tick).min(block))?;
            let receipt = game.call("bolt_pair.trace", json!({"lane": 0, "route": true,
                "wheel_materials": plan.asphalt_only, "wheel_material_mask": plan.road_material_mask.is_some(),
                "start": tick + usize::from(tick != 0), "limit": 251}))?;
            let rows = receipt["route"].as_array().ok_or("missing native path")?;
            if rows.is_empty() { return Err("the native car did not tick".into()); }
            for row in rows {
                let p = [row[0].as_f64().ok_or("missing path X")?, row[2].as_f64().ok_or("missing path Z")?];
                path.push(row.clone());
                if let Some(last) = previous {
                    tick += 1;
                    if row[6].as_u64().is_some_and(|mask| mask != 0) {
                        grass = Some(tick);
                    }
                    if plan.asphalt_only {
                        let materials = row[17].as_array().filter(|m| m.len() == 4).ok_or("native fixture did not report wheel materials")?;
                        let solve_mask = if plan.road_material_mask.is_some() {
                            row[18].as_u64().ok_or("native fixture did not report accumulated wheel materials")?
                        } else { 0 };
                        if solve_mask & !allowed != 0 || materials.iter().any(|m| m.as_u64()
                            .is_some_and(|material| material >= 64 || (1u64 << material) & allowed == 0)) {
                            non_asphalt = Some(json!({"tick": tick, "materials": materials, "solve_mask": solve_mask}));
                        }
                    }
                    if grass.is_some() || non_asphalt.is_some() { break; }
                    if sustained_stall && crossings.len() > plan.lap_start + 1 {
                        stop_ticks = if row[3].as_f64().is_some_and(|speed| (0. ..=0.2).contains(&speed))
                            && row[8] == 0. && row[9].as_f64().is_some_and(|brake| brake > 0.) { stop_ticks + 1 } else { 0 };
                        if stop_ticks >= 12 {
                            stopped = true;
                            break;
                        }
                    }
                    if let Some(fraction) = plan.gates[crossings.len()].crossing(last, p) {
                        crossings.push((tick as f64 - 1. + fraction) * STEP);
                        if crossings.len() == plan.gates.len() { break; }
                    }
                }
                previous = Some(p);
            }
            if let Some((scene, _)) = &rolling_scene && rolling_origin.is_none() {
                let handoff = game.call("bolt_pair.rolling", json!({}))?;
                if !handoff["entry"].is_null() {
                    let observed: NativeRouteObservation = serde_json::from_value(handoff["entry"].clone())?;
                    let origin = observed.tick as usize;
                    if origin > tick { return Err("the rolling forecast source is ahead of the native trace".into()); }
                    let start = origin as f64 * STEP;
                    let gate = crossings.partition_point(|&time| time <= start);
                    let timer = Instant::now();
                    let aligned = calibration::observed_forecast(scene, &plan, &observed, gate)?;
                    let position = [observed.words[0], observed.words[2]].map(|word| f64::from(f32::from_bits(word)));
                    let run_up = forecast_crossing_from(&plan, &aligned, plan.lap_start,
                        (position, f64::from(observed.phase), f64::from(observed.speed_m_s)), gate);
                    plan.predicted_lap_s = aligned.time_s.zip(run_up).map(|(finish, (line, _, _))| finish - line);
                    if let Some(line) = plan.overlay.iter_mut().find(|line| matches!(line.phase, OverlayPhase::Future)) {
                        forecast_line(line, &aligned.trace, &pavement(mesh));
                    }
                    if film.is_some() {
                        plan.overlay.extend(forecast_wheels(&aligned.trace, (plan.road.len() - 1) as f64));
                    }
                    let station = observed.phase.floor() as usize;
                    game.call("race_ghost.paths", json!({"anchor_actor": number, "anchor_station": station, "road_xz": road_xz,
                        "paths": plan.overlay, "route_legend": film.is_none() || manual_film}))?;
                    prediction["source"] = json!("native_handoff");
                    prediction["origin_tick"] = json!(origin);
                    prediction["drawn_at_tick"] = json!(tick);
                    prediction["first_off_asphalt"] = json!(aligned.first_off_asphalt);
                    prediction["seconds"] = json!(timer.elapsed().as_secs_f64());
                    prediction["run_up_s"] = json!(run_up.map(|(line, _, _)| start + line));
                    prediction["start_speed_kmh"] = json!(run_up.map(|(_, _, speed)| 3.6 * speed));
                    prediction["ticks"] = json!(aligned.trace.len());
                    rolling_origin = Some((origin, station));
                    forecast_origin = rolling_origin;
                    forecast = Some(aligned);
                }
            }
            if let Some(options) = &exit_options && exit_choice.is_none() && crossings.len() > options.after_gate
                && crossings.len() <= options.scoring_gate && grass.is_none() && non_asphalt.is_none()
                && let Some((scene, encoded)) = &mut rolling_scene {
                let observed = game.call("bolt_pair.continuation", json!({}))?;
                if observed["tick"].as_u64() != Some(tick as u64) {
                    return Err("the exit observation tick differs from the native path".into());
                }
                let started = Instant::now();
                let mut choice = choose_native_exit(scene, encoded, &plan, options, &observed, crossings.len())?;
                choice["wall_s"] = json!(started.elapsed().as_secs_f64());
                let replay = choice.as_object_mut().and_then(|row| row.remove("rust"));
                if let Some(id) = choice["selected"].as_u64() {
                    let applied = game.call("bolt_pair.continuation", json!({"select":id,"tick":tick,
                        "committed_through":choice["committed_through"]}))?;
                    if applied["selected"] != id || applied["tick"] != tick as u64 {
                        return Err("the native exit continuation did not apply at the measured tick".into());
                    }
                    if id > 0 {
                        let option = &options.alternatives[id as usize - 1];
                        plan.road = option.road.iter().map(|row| row.map(f64::from)).collect();
                        plan.edges = option.edges.iter().map(|row| row.map(f64::from)).collect();
                        plan.actions.clone_from(&option.actions);
                        let selected: calibration::Forecast = serde_json::from_value(replay.ok_or("missing chosen exit forecast")?)?;
                        let station = observed["phase"].as_f64().ok_or("missing chosen exit phase")? as usize;
                        if let Some(line) = plan.overlay.iter_mut().find(|line| matches!(line.phase, OverlayPhase::Future)) {
                            forecast_line(line, &selected.trace, &pavement(mesh));
                        }
                        let road_xz: Vec<Point> = plan.road.iter().map(|row| [row[0], row[1]]).collect();
                        game.call("race_ghost.paths", json!({"anchor_actor": number, "anchor_station": station,
                            "road_xz": road_xz, "paths": plan.overlay, "route_legend": true}))?;
                        forecast_origin = Some((tick, station));
                        forecast = Some(selected);
                    }
                } else {
                    // The native clock is paused at this captured tick. Keep
                    // the failed diagnostic there when no continuation qualifies.
                    stopped = true;
                }
                choice["observation"] = observed;
                exit_choice = Some(choice);
            }
        }
        let status = game.call("bolt_pair.fleet", json!({}))?;
        let overlay = game.call("race_ghost.status", json!({}))?;
        if status["wrong_step"] == true || status["feedback_backend"] != "rust" {
            return Err("native replay did not run the Rust driver at 16 ms".into());
        }
        let run_up_s = crossings.get(plan.lap_start).copied();
        if (film.is_none() || manual_film) && let Some(start) = run_up_s {
            let matched = overlay["start_gate_s"].as_f64().is_some_and(|time| (time - start).abs() <= STEP);
            if !matched || overlay["visible"] != true || overlay["animated_wheels"] != 4 {
                return Err(format!("manual ghost did not match the native start gate at {start:.6} s: {overlay}").into());
            }
            if std::env::var_os("MML_FAIR_PLAY_ARCHIVE_GHOST").is_some() {
                let extra = &overlay["comparisons"][0];
                if extra["start_gate_s"] != overlay["start_gate_s"] || extra["visible"] != true
                    || extra["animated_wheels"] != 4
                    || !run_up_only && extra["tick"].as_u64().unwrap_or(0) == 0
                {
                    return Err(format!("the archive ghost did not follow the shared race clock: {overlay}").into());
                }
            }
        }
        let completed = crossings.len() == plan.gates.len() && grass.is_none() && non_asphalt.is_none();
        let lap = (completed && !run_up_only)
            .then(|| crossings[crossings.len() - 1] - crossings[plan.lap_start]);
        let start_speed_kmh = run_up_s.and_then(|time| {
            let tick = time / STEP;
            let before = path.get(tick.floor() as usize)?.get(3)?.as_f64()?;
            let after = path.get(tick.floor() as usize + 1)?.get(3)?.as_f64()?;
            Some(3.6 * (before + tick.fract() * (after - before)))
        });
        let position_error = |tick: usize| {
            let origin = forecast_origin.map_or(0, |(origin, _)| origin);
            let model = forecast.as_ref()?.trace.get(tick.checked_sub(origin + 1)?)?;
            let native = path.get(tick)?;
            Some(norm(subtract(model.position, [native[0].as_f64()?, native[2].as_f64()?])))
        };
        prediction["position_error_m_at_tick_96"] = json!(position_error(96));
        prediction["position_error_m_at_last_shared_tick"] = json!(forecast.as_ref().and_then(|forecast| {
            let origin = forecast_origin.map_or(0, |(origin, _)| origin);
            position_error((origin + forecast.trace.len()).min(path.len().saturating_sub(1)))
        }));
        let line_tracking = if physical_pedals {
            let guide: Vec<_> = plan.road.iter().map(|row| [row[0], row[1]]).collect();
            let modeled: Vec<_> = forecast.as_ref().into_iter().flat_map(|forecast| &forecast.trace)
                .map(|row| mml_race_kernels::line_tracking::ForecastPoint { position: row.position,
                    wheel_clearance_m: row.wheel_clearance_m.map(|wheel| wheel.map(|side| side.map(f64::from))) }).collect();
            let actual: Option<Vec<_>> = path.iter().map(|row| Some([row[0].as_f64()?, row[2].as_f64()?])).collect();
            Some(mml_race_kernels::line_tracking::audit_from(&guide, &modeled, &actual.ok_or("missing native line samples")?,
                forecast_origin.map_or(0, |(_, station)| station))?)
        } else { None };
        if let Some(failure) = &mut non_asphalt {
            let block = game.call("bolt_pair.trace", json!({"lane": 0, "start": tick, "limit": 1}))?;
            let words = block["samples"][0].as_array().filter(|words| words.len() == 171)
                .ok_or("missing native wheel contacts at the surface failure")?;
            let contacts = std::array::from_fn::<_, 4, _>(|wheel| {
                std::array::from_fn::<_, 3, _>(|axis| words[38 + 34 * wheel + axis].as_u64()
                    .map(|bits| f32::from_bits(bits as u32)).filter(|value| value.is_finite()))
            });
            failure["contact_xyz"] = json!(contacts);
        }
        let mut brake_ticks_verified = 0;
        if lap.is_some() && let Some(brake) = &plan.tick_brake {
            let applied = path.len().saturating_sub(brake.first_tick + 1).min(brake.pressures.len());
            if applied == 0 { return Err("the native run finished before the tick-brake schedule".into()); }
            for (i, &expected) in brake.pressures[..applied].iter().enumerate() {
                if path.get(brake.first_tick + i + 1).and_then(|row| row[9].as_f64())
                    .is_none_or(|actual| (actual - f64::from(expected)).abs() > 1e-5) {
                    return Err(format!("native brake command differs at tick {}", brake.first_tick + i).into());
                }
                brake_ticks_verified += 1;
            }
        }
        let contact_origin = forecast_origin.map(|(origin, _)| origin);
        let (ghost, contacts) = if lap.is_some() {
            let (ghost, contacts) = native_ghost(game, actor, &native_car, &path, contact_origin)?;
            (Some(ghost), contacts)
        } else { (None, Vec::new()) };
        let mut receipt = json!({"car": car_name, "lap_s": lap, "reference_lap_s": REFERENCE_LAP_S,
            "run_up_s": run_up_s, "start_speed_kmh": start_speed_kmh,
            "predicted_lap_s": plan.predicted_lap_s, "gates": crossings, "first_grass_tick": grass,
            "prediction": prediction, "asphalt_only": plan.asphalt_only, "road_material_mask": plan.road_material_mask,
            "adaptive_steering": plan.adaptive_steering,
            "adaptive_steering_from": plan.adaptive_steering_from,
            "preview_tracking": plan.preview_tracking, "physical_pedals": physical_pedals, "observer_parking": parking,
            "first_non_asphalt": non_asphalt,
            "actions": plan.actions, "tick_brake": plan.tick_brake, "brake_ticks_verified": brake_ticks_verified,
            "hud": status["race_timing"], "overlay": overlay, "path": path, "native_ghost": ghost});
        if let Some(choice) = exit_choice { receipt["exit_choice"] = choice; }
        if mode == "repeat" || run_up_only {
            receipt["release_words"] = json!(release.as_slice());
        }
        if run_up_only {
            receipt["run_up_completed"] = json!(completed);
            if let Some(seconds) = run_up_s.filter(|_| completed) {
                let samples = game.call("bolt_pair.trace", json!({"lane": 0, "start": tick - 1, "limit": 2}))?;
                let words = samples["samples"].as_array().filter(|rows| rows.len() == 2
                    && rows.iter().all(|row| row.as_array().is_some_and(|values| values.len() == 171)))
                    .ok_or("the native run-up needs the vehicle states on both sides of the line")?;
                receipt["run_up_finish"] = json!({"tick": tick, "fraction": seconds / STEP - (tick - 1) as f64,
                    "before_words": words[0], "after_words": words[1]});
            }
        }
        if let Some(tracking) = line_tracking {
            if let (Some(origin), Some(forecast)) = (contact_origin, forecast.as_ref()) {
                receipt["wheel_forecast_audit"] = serde_json::to_value(wheel_audit::compare(origin, &forecast.trace, &contacts, &tracking))?;
            }
            receipt["line_tracking"] = serde_json::to_value(tracking)?;
        }
        let capture_wheels = std::env::var_os("MML_RACE_TEST_WHEEL_AUDIT").is_some();
        if matched.is_some() || capture_wheels {
            let first = if matched.is_some() { 0 } else { rolling_origin.map_or(0, |(tick, _)| tick as usize) };
            let mut native_words = Vec::with_capacity(path.len() - first);
            for start in (first..path.len()).step_by(250) {
                let limit = (path.len() - start).min(250);
                let chunk = game.call("bolt_pair.trace", json!({"lane": 0, "start": start, "limit": limit}))?;
                let rows = chunk["samples"].as_array().filter(|rows| rows.len() == limit)
                    .ok_or("incomplete native trace")?;
                for row in rows {
                    if !row.as_array().is_some_and(|words| words.len() == release.len()) {
                        return Err("invalid native trace sample".into());
                    }
                    native_words.push(row.clone());
                }
            }
            if matched.is_some() {
                if native_words.first() != receipt.get("release_words") {
                    return Err("matched native trace does not begin at the measured release".into());
                }
                receipt["actor"] = json!(number);
                receipt["model_trace"] = json!(forecast.as_ref().map(|forecast| &forecast.trace));
            }
            receipt["native_trace_words"] = json!(native_words);
            if capture_wheels { receipt["native_trace_first_tick"] = json!(first); }
        }
        if manual_wheels { receipt["manual_wheel_paths"] = json!(4); }
        if forecast.as_ref().is_some_and(|forecast| forecast.release_repair) {
            receipt["repaired_plan"] = serde_json::to_value(&plan)?;
        }
        if forecast.as_ref().is_some_and(|forecast| forecast.release_alternative.is_some()) {
            receipt["selected_alternative_plan"] = serde_json::to_value(&plan)?;
        }
        let mut recovery_verified = true;
        if live_recovery {
            let recovery = &status["previews"][0];
            let observations = recovery["observations"].as_array().ok_or("missing native recovery observations")?;
            let corrections: Vec<_> = observations.iter().filter(|row| row["selected"].as_i64().is_some_and(|id| id > 0)).collect();
            let warnings: Vec<_> = observations.iter().filter(|row| row["warning"] == true).collect();
            let first_warning_error = warnings.first().and_then(|row| row["tick"].as_u64())
                .and_then(|tick| position_error(tick as usize));
            let peak_us = observations.iter().filter_map(|row| row["compute_us"].as_f64()).fold(0., f64::max);
            recovery_verified = recovery["mode"] == 2 && recovery["errors"] == 0 && !observations.is_empty();
            receipt["live_recovery"] = json!({"calls": observations.len(), "warnings": warnings.len(), "warning_events": warnings,
                "position_error_m_at_first_warning": first_warning_error, "errors": recovery["errors"],
                "peak_compute_us": peak_us, "corrections": corrections});
            if let Some(mode) = guarded_probe.as_deref() {
                let applicable: Vec<_> = observations.iter().filter(|row| row["tick"].as_u64().is_some_and(|t| t < tick as u64))
                    .collect();
                let verified = applicable.iter().filter(|row| if cuda_probe { row["cuda_applied"] == true }
                    else { row["selected"].as_i64().is_some_and(|id| id >= 18) })
                    .filter(|row| row["tick"].as_u64().and_then(|tick| path.get(tick as usize + 1))
                        .is_some_and(|applied| applied[8] == 0.
                            && applied[9].as_f64().zip(row["action"]["brake"].as_f64())
                                .is_some_and(|(actual, minimum)| actual + 1e-5 >= minimum)))
                    .count();
                recovery_verified &= applicable.iter().all(|row| row["guarded"] == true)
                    && (mode == "active" || verified > 0)
                    && (!cuda_probe || verified == 1
                        && applicable.iter().any(|row| row["cuda_reply_rejected"] == true)
                        && applicable.iter().any(|row| row["cuda_request_dropped"] == true)
                        && applicable.iter().all(|row| row["cuda_link_failed"] != true))
                    && (!sustained_stall || stopped && verified == applicable.len() && non_asphalt.is_none() && grass.is_none());
                receipt["guarded_probe"] = json!({"mode": mode, "observations": applicable,
                    "brake_applied_next_tick": verified, "stop_tick": stopped.then_some(tick), "verified": recovery_verified});
            }
        }
        write(output, &receipt)?;
        if let Some(directory) = film.filter(|_| lap.is_some()) {
            let tail = (tick + 120).min(TICKS).saturating_sub(status["ticks"][0].as_u64().unwrap_or(0) as usize);
            game.replay(tail)?;
            write(&directory.join("finish.json"), json!({"ticks": tick, "lap_s": lap}))?;
            wait_for_recorder(directory, "collected")?;
        }
        println!("{}", json!({"lap_s": lap, "gates": crossings.len(), "first_grass_tick": grass, "first_non_asphalt": non_asphalt,
            "run_up_s": run_up_s, "start_speed_kmh": start_speed_kmh,
            "hud": status["race_timing"], "overlay": overlay}));
        if plan.asphalt_only && !completed && !stopped { return Err("the native run did not complete its asphalt test".into()); }
        if !recovery_verified { return Err("the native run did not verify live recovery".into()); }
        if !["peak_future_segments", "peak_static_segments"].iter()
            .all(|key| overlay[*key].as_u64().is_some_and(|count| count > 0)) {
            return Err("the native renderer did not submit both route and pavement segments".into());
        }
        Ok(())
    })();
    let overlay_cleanup = if overlay_active {
        game.call("race_ghost.stop", json!({})).map(|_| ())
    } else { Ok(()) };
    let disarm = game.call("bolt_pair.disarm", json!({}));
    let camera = game.call("camera.game", json!({"follow": "player", "mode": 9}));
    let remove = if matched.is_some() {
        game.call("bolt_pair.remove_group", json!({})).map(Some)
    } else {
        actor.map(|actor| game.call("world.remove", json!({"actor": actor}))).transpose()
    };
    let restore = game.call("world.teleport", json!({"actor": car["car"], "to": car["pos"], "dir": car["axes"][2]}));
    result.and(overlay_cleanup).and(disarm).and(camera).and(remove).and(restore).map(|_| ())
}

pub fn run(mode: &str, input: &str, output: &str, car: Option<&str>) -> Result<()> {
    run_inner(mode, input, output, car, None, None)
}

pub fn compare_matched(input: &str, candidate: &str, timed_entry_gate: usize, output: &str,
                       car: Option<&str>) -> Result<()> {
    let control: Plan = read(input)?;
    let candidate: Plan = read(candidate)?;
    let entry = control.lap_start.checked_add(timed_entry_gate)
        .filter(|&index| index < control.gates.len().saturating_sub(1))
        .ok_or("matched entry gate must precede the finish")?;
    if !control.joint_policy || !candidate.joint_policy
        || !control.asphalt_only || !candidate.asphalt_only
        || control.start != candidate.start || control.direction != candidate.direction
        || control.lap_start != candidate.lap_start || control.gates != candidate.gates
        || control.road_material_mask != candidate.road_material_mask
        || control.contact_survey_path.is_empty() || control.contact_survey_path != candidate.contact_survey_path
    {
        return Err("matched comparison needs two joint asphalt policies on the same release, gates and contact survey".into());
    }
    run_inner("repeat-matched", input, output, car, None, Some((control, candidate, entry)))
}

fn matched_entry_report(first: &Value, second: &Value, entry: usize) -> Value {
    let crossing = first["gates"][entry].as_f64();
    let gates_equal = first["gates"].as_array().zip(second["gates"].as_array())
        .is_some_and(|(first, second)| {
            first.get(..=entry).is_some_and(|prefix| second.get(..=entry) == Some(prefix))
        });
    let tick = crossing.map(|time| (time / STEP).ceil() as usize);
    let prefix_equal = tick.is_some_and(|tick| {
        first["native_trace_words"].as_array().zip(second["native_trace_words"].as_array())
            .is_some_and(|(first, second)| {
                first.get(..=tick).is_some_and(|prefix| second.get(..=tick) == Some(prefix))
            })
    });
    json!({"gate_index": entry, "tick": tick, "gate_time_s": crossing,
        "gate_prefix_equal": gates_equal, "native_prefix_equal": prefix_equal,
        "entry_equal": gates_equal && prefix_equal,
        "gates_s": [first["gates"], second["gates"]]})
}

pub fn run_search(mode: &str, input: &str, output: &str, image: &str, budget_s: u64, car: Option<&str>) -> Result<()> {
    if !cfg!(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64")) {
        return Err("fair-play search requires the CUDA build".into());
    }
    let image = Path::new(image);
    if !image.is_file() { return Err("the flying-lap CUDA image is missing".into()); }
    run_inner("search", input, output, car, Some(SearchOptions {
        image, budget_s, allow_kerbs: mode != "search", refine: matches!(mode, "refine-kerbs" | "prepare-refinement"),
        prepare_only: matches!(mode, "prepare-refinement" | "prepare-joint"), joint: matches!(mode, "search-joint" | "prepare-joint"),
    }), None)
}

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
pub fn benchmark_tensor_proposals(input: &str, rollout: &Path, tensor: &Path, gates: [usize; 2], reuse: bool) -> Result<Value> {
    use mml_race_kernels::rollout::{FlyingRibbon, Scene};
    let PreparedSearch { plan, scene, road, edges, surface, incumbent, .. } = read(input)?;
    if incumbent || !plan.asphalt_only || plan.tick_brake.is_some() {
        return Err("benchmark requires the raw asphalt survey and measured standing release".into());
    }
    let encoded = serde_json::to_vec(&scene)?;
    let scene = Scene::from_calibrated_bytes(&encoded)?;
    let ribbon = FlyingRibbon { wheels: plan_wheels(&plan)?, incumbent_offsets: None, road, edges, surface };
    scene.benchmark_flying_proposals(&encoded, ribbon, calibration::request(&plan)?, plan.lap_start,
        (rollout, tensor), gates, reuse)
}

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
pub fn run_prepared(mode: &str, input: &str, output: &str, image: &str, budget_s: u64) -> Result<()> {
    use mml_race_kernels::rollout::{FlyingRibbon, Scene};
    if Path::new(output).exists() { return Err("the Fair Play output already exists".into()); }
    let PreparedSearch { mut plan, scene, road, edges, surface, incumbent, samples } = read(input)?;
    let joint = matches!(mode, "joint-prepared" | "run-up-prepared");
    if incumbent == joint || !plan.asphalt_only || plan.tick_brake.is_some()
        || samples.len() < 2 || !joint && samples.len() != 2 {
        return Err("prepared search needs the matching raw or incumbent standing-release capture".into());
    }
    let samples = samples.into_iter().map(|(words, ramps)| {
        let words = words.try_into().map_err(|_| "invalid calibrated release word count")?;
        Ok((words, ramps))
    }).collect::<std::result::Result<Vec<SettledSample>, &str>>()?;
    let encoded = serde_json::to_vec(&scene)?;
    let mut scene = Scene::from_calibrated_bytes(&encoded)?;
    let ribbon = FlyingRibbon { wheels: plan_wheels(&plan)?, incumbent_offsets: incumbent.then(|| vec![0.; road.len()]), road, edges, surface };
    let image = Path::new(image);
    if mode == "run-up-prepared" {
        let report = scene.search_run_up(&encoded, ribbon, calibration::request(&plan)?, plan.lap_start,
            &samples, budget_s, image)?;
        plan.road = report.road.iter().map(|row| row.map(f64::from)).collect();
        plan.edges = report.edges.iter().map(|edge| edge.map(f64::from)).collect();
        plan.actions.clone_from(&report.actions);
        plan.shift["longitudinal"] = serde_json::to_value(report.longitudinal)?;
        plan.gates.truncate(report.gates);
        plan.joint_policy = true;
        plan.release_alternatives.clear();
        plan.predicted_lap_s = None;
        let mut stats = serde_json::to_value(report)?;
        if let Some(record) = stats.as_object_mut() { record.remove("road"); record.remove("edges"); record.remove("actions"); }
        let mut saved = serde_json::to_value(plan)?;
        saved["run_up_search"] = stats.clone();
        write(Path::new(output), saved)?;
        println!("{stats}");
        return Ok(());
    }
    if mode == "benchmark-batches" {
        let report = scene.benchmark_flying_batches(&encoded, &ribbon, calibration::request(&plan)?, plan.lap_start, image)?;
        return write(Path::new(output), report);
    }
    let options = SearchOptions { image, budget_s, allow_kerbs: true, refine: !joint, prepare_only: false, joint };
    finish_search(&mut scene, &encoded, plan, ribbon, &samples, &options, Path::new(output))
}

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
pub fn audit_prepared(input: &str, capture: &str, image: &str, output: &str) -> Result<()> {
    if Path::new(output).exists() { return Err("the Fair Play output already exists".into()); }
    let PreparedSearch { plan, scene, road, edges, surface, samples, .. } = read(input)?;
    let samples = samples.into_iter().map(|(words, ramps)| {
        let words = words.try_into().map_err(|_| "invalid calibrated release word count")?;
        Ok((words, ramps))
    }).collect::<std::result::Result<Vec<SettledSample>, &str>>()?;
    let encoded = serde_json::to_vec(&scene)?;
    let scene = mml_race_kernels::rollout::Scene::from_calibrated_bytes(&encoded)?;
    let ribbon = mml_race_kernels::rollout::FlyingRibbon { road, edges, surface, wheels: plan_wheels(&plan)?, incumbent_offsets: None };
    let report = scene.audit_joint_flying(&encoded, ribbon, &plan.road, calibration::request(&plan)?, plan.lap_start,
        &samples, read(capture)?, Path::new(image))?;
    write(Path::new(output), report)
}

fn run_inner(mode: &str, input: &str, output: &str, car: Option<&str>, search: Option<SearchOptions<'_>>,
             comparison: Option<(Plan, Plan, usize)>) -> Result<()> {
    if Path::new(output).exists() { return Err("the Fair Play output already exists".into()); }
    let mut game = Bridge::open()?;
    let mods = game.call("mods.list", json!({}))?;
    if !mods.as_array().is_some_and(|mods| mods.iter().any(|m| m["id"] == "bolt_pair" && m["loaded"] == true)) {
        game.call("mod.load", json!({"id": "bolt_pair"}))?;
    }
    if mode == "survey" {
        let run_up_m = car.map(str::parse::<f64>).transpose()?.unwrap_or(DEFAULT_RUN_UP_M);
        return prepare(&mut game, input, Path::new(output), run_up_m);
    }
    if !matches!(mode, "drive" | "repeat" | "repeat-matched" | "drive-run-up" | "calibrate" | "film" | "snapshot") && search.is_none() {
        return Err("fair-play survey REFERENCE PLAN [RUN_UP_M] | fair-play drive|repeat|drive-run-up|calibrate PLAN RECEIPT [CAR] | fair-play repeat-matched PLAN OUTPUT-DIRECTORY [CAR] | fair-play search|search-kerbs PLAN OUTPUT CUDA_IMAGE SECONDS [CAR]".into());
    }
    let calibration_only = matches!(mode, "calibrate" | "snapshot") || search.is_some();
    let (mut plan, mut comparison) = match comparison {
        Some((control, candidate, entry)) => (control, Some((candidate, entry))),
        None => (read(input)?, None),
    };
    if let Some(options) = &search {
        if !options.refine { plan.preview_tracking = true; }
        match std::env::var("MML_FAIR_PLAY_ADAPTIVE_STEERING").as_deref() {
            Ok("1") => plan.adaptive_steering = true,
            Ok("timed") => {
                let gate = plan.lap_start.checked_add(1).and_then(|index| plan.gates.get(index))
                    .ok_or("adaptive timed steering needs the first gate after the timing line")?;
                let crossing = plan.road.windows(2).position(|road| {
                    gate.crossing([road[0][0], road[0][1]], [road[1][0], road[1][1]]).is_some()
                }).ok_or("adaptive timed steering gate does not cross the surveyed line")?;
                plan.adaptive_steering = true;
                plan.adaptive_steering_from = u32::try_from(crossing + 1)?;
            }
            _ => {}
        }
    }
    if plan.adaptive_steering_from > 0 && (!plan.adaptive_steering || plan.adaptive_steering_from as usize >= plan.road.len()) {
        return Err("invalid adaptive steering interval".into());
    }
    if search.as_ref().is_some_and(|options| options.refine && !plan.asphalt_only) {
        return Err("Fair Play refinement requires a complete spatial policy".into());
    }
    if search.as_ref().is_some_and(|options| !options.refine) && mml_race_kernels::FAIR_PLAY_REQUIRE_FRESH_RUN_UP && plan.asphalt_only {
        return Err("Fair Play search requires a fresh geometry survey without a saved run-up".into());
    }
    if plan.road_material_mask.is_some_and(|mask| !plan.asphalt_only || mask != (1 << 1) | (1 << 4)) {
        return Err("invalid Fair Play surface policy".into());
    }
    if mode == "drive-run-up" {
        if !plan.asphalt_only || plan.gates.len() < 2 || plan.lap_start != plan.gates.len() - 1 {
            return Err("the run-up must finish at the start line under the asphalt rules".into());
        }
        plan.contact_survey_path.truncate(plan.road.len());
    } else if plan.lap_start >= plan.gates.len().saturating_sub(1) {
        return Err("the flying lap needs ordered start and finish gates".into());
    }
    if !calibration_only {
        if !mods.as_array().is_some_and(|mods| mods.iter().any(|m| m["id"] == "race_ghost" && m["loaded"] == true)) {
            game.call("mod.load", json!({"id": "race_ghost"}))?;
        }
        let overlay = game.call("race_ghost.status", json!({}))?;
        if overlay["active"] == true || overlay["manual"] == true || overlay["path_count"].as_u64() != Some(0) {
            return Err("the racing renderer needs the current build and an idle overlay".into());
        }
    }
    let line = Line::new(plan.road.iter().map(|row| [row[0], row[1]]))?;
    if search.is_some() && plan.contact_survey_path.is_empty() {
        plan.contact_survey_path.clone_from(&line.points);
    }
    let contact_line = if plan.contact_survey_path.is_empty() { None } else {
        Some(Line::new(plan.contact_survey_path.iter().copied())?)
    };
    let mesh = survey_mesh(&mut game, contact_line.as_ref().unwrap_or(&line),
        if plan.asphalt_only || search.is_some() { 44. } else { 18. }, false)?;
    if !calibration_only {
        // The contact survey is centred on the car's path, which can be close
        // to one edge of wide straights. Survey the opposite asphalt separately.
        let display_mesh = survey_mesh(&mut game, &line, 44., true)?;
        let paved = pavement(&mesh);
        plan.overlay = route_overlay(&plan.road, &display_mesh, &paved)?;
        if let Some((candidate, _)) = &mut comparison {
            let candidate_line = Line::new(candidate.road.iter().map(|row| [row[0], row[1]]))?;
            let candidate_mesh = survey_mesh(&mut game, &candidate_line, 44., true)?;
            candidate.overlay = route_overlay(&candidate.road, &candidate_mesh, &paved)?;
        }
    }
    game.call("input.release", json!({}))?;
    game.call("state.time", json!({"scale": 0}))?;
    let output = Path::new(output);
    let film = (mode == "film").then(|| output.parent().unwrap_or(Path::new(".")));
    let car = car.unwrap_or("Brubaker 4WD");
    let result = if mode == "repeat-matched" {
        (|| -> Result<()> {
            std::fs::create_dir(output)?;
            let matched = prepare_matched_release(&mut game, &plan, car)?;
            let mut reports = Vec::<Value>::new();
            let mut errors = Vec::new();
            let (second_plan, entry) = match comparison {
                Some((candidate, entry)) => (candidate, Some(entry)),
                None => (plan.clone(), None),
            };
            for (name, policy) in [("run-1.json", plan), ("run-2.json", second_plan)] {
                let receipt = output.join(name);
                let run = drive(&mut game, policy, &mesh, car, "repeat", None, &receipt, None, Some(&matched));
                if !receipt.is_file() {
                    run?;
                    return Err("matched native run did not write its receipt".into());
                }
                if let Err(error) = run { errors.push(error.to_string()); }
                reports.push(read(&receipt)?);
            }
            let [first, second] = reports.as_slice() else { return Err("missing matched run receipts".into()); };
            let release_equal = first["release_words"] == second["release_words"];
            let path_equal = first["path"] == second["path"];
            let native_trace_equal = first["native_trace_words"] == second["native_trace_words"];
            let gates_equal = first["gates"] == second["gates"];
            let contacts_equal = first["first_non_asphalt"] == second["first_non_asphalt"]
                && first["first_grass_tick"] == second["first_grass_tick"];
            let mut summary = json!({"release_equal": release_equal,
                "path_equal": path_equal, "native_trace_equal": native_trace_equal,
                "gates_equal": gates_equal, "first_contact_rejection_equal": contacts_equal,
                "laps_s": [first["lap_s"], second["lap_s"]], "errors": errors});
            let equivalent = if let Some(entry) = entry {
                summary["entry"] = matched_entry_report(first, second, entry);
                summary["entry"]["entry_equal"] == true
            } else {
                path_equal && native_trace_equal && gates_equal && contacts_equal
            };
            write(&output.join("comparison.json"), summary)?;
            if !release_equal {
                return Err("matched native releases differ; see comparison.json".into());
            }
            if !equivalent {
                let error = if entry.is_some() { "matched native runs did not reach a verified common entry" }
                    else { "matched native runs diverged" };
                return Err(format!("{error}; see comparison.json").into());
            }
            if !errors.is_empty() { return Err(errors.join("; ").into()); }
            Ok(())
        })()
    } else {
        drive(&mut game, plan, &mesh, car, mode, search, output, film, None)
    };
    let unpause = game.call("state.time", json!({"scale": 1}));
    result.and(unpause.map(|_| ()))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn native_motor_refresh_keeps_the_saved_pedal_calibration() -> Result<()> {
        let mut plan: Plan = serde_json::from_value(json!({"road": [], "edges": [], "start": [0., 0.],
            "direction": [1., 0.], "wheels": [], "gates": [], "lap_start": 5, "shift": {}}))?;
        plan.refresh_native_motor(json!({"gear_count": 4}));
        assert!(!plan.uses_physical_pedals());
        assert!(plan.shift.get("longitudinal").is_none());

        let wheels = [[1., 2., 3., 4., 5., 6.]; 4];
        let longitudinal = json!({"service_ramp": 0.2, "wheels": wheels});
        plan.shift["longitudinal"] = longitudinal.clone();
        plan.refresh_native_motor(json!({"gear_count": 5}));
        assert!(plan.uses_physical_pedals());
        assert_eq!(plan.shift["longitudinal"], longitudinal);
        assert_eq!(plan.shift["gear_count"], 5);
        Ok(())
    }

    #[test]
    fn matched_native_entry_checks_the_sample_after_crossing() {
        let control = json!({"gates": [0.022], "native_trace_words": [[0], [1], [2], [3]]});
        let mut candidate = control.clone();
        candidate["native_trace_words"][3][0] = json!(4);
        assert_eq!(matched_entry_report(&control, &candidate, 0)["entry_equal"], true);
        candidate["native_trace_words"][2][0] = json!(5);
        assert_eq!(matched_entry_report(&control, &candidate, 0)["entry_equal"], false);
        assert_eq!(matched_entry_report(&control, &candidate, 1)["entry_equal"], false);
    }

    #[test]
    fn live_overlay_projects_line_and_both_edges_to_sloped_pavement() -> Result<()> {
        let road = [[1., 0., 0., 1., 0.], [2., 0., 0., 1., 0.]];
        let face = |material, vertices| calibration::Face { vertices, plane: [0.; 4], material };
        let mesh = [face(1, [[0., 0., -4.], [12., 12., -4.], [0., 0., 8.]]),
            face(6, [[0., 0., -4.], [0., 0., -8.], [12., 12., -4.]])];
        let paths = route_overlay(&road, &mesh, &pavement(&mesh))?;
        assert_eq!(paths[0].points[0], Some([1., 1.075, -4.]));
        assert_eq!(paths[1].points[1], Some([2., 2.075, 6.]));
        assert_eq!(paths[2].points[1], Some([2., 2.075, 0.]));
        assert_eq!(paths[2].stations, [0., 1.]);
        assert_eq!(serde_json::to_value(&paths[2])?["phase"], "future");
        Ok(())
    }

    #[test]
    fn asphalt_edge_crosses_a_mesh_seam_without_jumping_into_the_lane() -> Result<()> {
        let road = [[1., 0., 0., 1., 0.], [2., 0., 0., 1., 0.]];
        let strip = |left, right| {
            let a = [0., 0., left];
            let b = [3., 0., left];
            let c = [3., 0., right];
            let d = [0., 0., right];
            [[a, b, c], [a, c, d]].map(|vertices| calibration::Face { vertices, plane: [0.; 4], material: 1 })
        };
        let mesh: Vec<_> = [strip(-12., -4.07), strip(-4., 4.)].into_iter().flatten().collect();
        let paths = route_overlay(&road, &mesh, &pavement(&mesh))?;
        assert_eq!(paths[0].points, [Some([1., 0.075, -12.]), Some([2., 0.075, -12.])]);
        Ok(())
    }

    #[test]
    fn hud_target_comes_from_the_current_lap_prediction() -> Result<()> {
        let mut plan: Plan = serde_json::from_value(json!({"road": [], "edges": [], "start": [0., 0.],
            "direction": [1., 0.], "wheels": [], "gates": [], "lap_start": 5, "shift": {}}))?;
        assert_eq!(plan.race_timing()?.get("target_s"), None);
        plan.predicted_lap_s = Some(104.25);
        assert_eq!(plan.race_timing()?["target_s"], json!(104.25));
        plan.predicted_lap_s = Some(0.);
        assert!(plan.race_timing().is_err());
        Ok(())
    }
}
