use super::joint_shape::{Point, chord_deviation, counterturn, mix};
use super::{Deserialize, Gate, Launch, Policy, RouteEdit, RouteRelease, RouteTrace, Scene,
    SearchResult, Serialize, SplitLimit, State, STEP, Track, WHEELS, WholeRoute, Work, replay,
    valid_route_edits};

#[derive(Deserialize)]
pub struct CheckRequest {
    gates: Vec<Gate>,
    start_gate: Option<usize>,
    max_ticks: usize,
    shift_model: crate::fleet::ShiftModel,
    split_limit: Option<SplitLimit>,
    wheels: [[f32; 2]; WHEELS],
    samples: Vec<MeasuredRelease>,
    #[serde(default)]
    windows: Vec<FixedWindow>,
    policies: Vec<SavedPolicy>,
}

#[derive(Deserialize)]
struct MeasuredRelease {
    id: String,
    words: Vec<u32>,
    spin_ramps: [f32; WHEELS],
    rng: [u32; WHEELS],
}

#[derive(Deserialize)]
pub(super) struct SavedPolicy {
    id: String,
    road: Vec<[f32; 5]>,
    edges: Vec<[f32; 2]>,
    actions: Vec<RouteEdit>,
    launch: Option<Launch>,
}

impl SavedPolicy {
    pub(super) fn point_count(&self) -> usize { self.road.len() }

    pub(super) fn policy(&self, wheels: [[f32; 2]; WHEELS], points: usize,
                         shift: &crate::fleet::ShiftModel, ticks: usize) -> SearchResult<Policy> {
        if self.launch.is_some() || self.road.len() < 12 || self.road.len() != points || self.road.len() != self.edges.len()
            || !valid_route_edits(&self.actions, (self.road.len() - 1) as f32, shift.gear_count, ticks)
        {
            return Err(format!("invalid joint policy {}", self.id).into());
        }
        Ok(Policy { track: Track { road: self.road.clone(), edges: self.edges.clone(), wheels,
            offset: 0., speed_offset: 0., shift_offset: 0., finish_index: Some(self.road.len() - 1) },
            actions: self.actions.clone() })
    }
}

#[derive(Deserialize)]
struct FixedWindow {
    id: String,
    entry: Gate,
    exit: Gate,
    after_gate: Option<usize>,
    through_gate: usize,
}

#[derive(Clone, Copy, Serialize)]
struct Crossing {
    point: Point,
    time_s: f64,
    speed_m_s: f64,
    #[serde(skip)]
    sample: usize,
}

struct Drive {
    points: Vec<Point>,
    speeds: Vec<f64>,
}

impl Drive {
    fn crossing(&self, gate: &Gate, from: usize, through: usize) -> Option<Crossing> {
        (from.max(1)..=through).find_map(|sample| {
            let a = self.points[sample - 1];
            let b = self.points[sample];
            let fraction = gate.crossing_points(a, b)?;
            let before = self.speeds[sample - 1];
            let after = self.speeds[sample];
            Some(Crossing { point: mix(a, b, fraction), time_s: (sample as f64 - 1. + fraction) * STEP,
                speed_m_s: before + fraction * (after - before), sample })
        })
    }

    fn gates(&self, gates: &[Gate]) -> Vec<Crossing> {
        let mut crossings = Vec::new();
        let mut from = 1;
        // The simulator checks at most one ordered scoring gate per tick.
        for gate in gates {
            let Some(crossing) = self.crossing(gate, from, self.points.len() - 1) else { break; };
            crossings.push(crossing);
            from = crossing.sample + 1;
        }
        crossings
    }

    fn shape(&self, entry: Crossing, exit: Crossing) -> Passage {
        let mut points = vec![entry.point];
        points.extend_from_slice(&self.points[entry.sample..exit.sample]);
        points.push(exit.point);
        Passage { entry, exit, counterturn_deg: counterturn(&points), chord_deviation_m: chord_deviation(&points) }
    }

    fn window(&self, window: &FixedWindow, crossings: &[Crossing]) -> Option<Passage> {
        let from = window.after_gate.map_or(Some(1), |i| crossings.get(i).map(|row| row.sample + 1))?;
        let through = crossings.get(window.through_gate)?.sample;
        let entry = self.crossing(&window.entry, from, through)?;
        let exit = self.crossing(&window.exit, entry.sample, through)?;
        (entry.time_s < exit.time_s).then(|| self.shape(entry, exit))
    }
}

#[derive(Serialize)]
struct Passage {
    entry: Crossing,
    exit: Crossing,
    counterturn_deg: f64,
    chord_deviation_m: Option<f64>,
}

#[derive(Serialize)]
struct Check {
    policy: String,
    release: String,
    gates_crossed: usize,
    first_off_asphalt: Option<usize>,
    timed_s: Option<f64>,
    start_crossing_s: Option<f64>,
    scored_counterturn_deg: Option<f64>,
    approach_counterturn_deg: f64,
    #[serde(skip_serializing_if = "Option::is_none")]
    tracking: Option<crate::fleet::TrackingScore>,
    // Index i describes the passage ending at scoring gate i.
    sectors: Vec<Passage>,
    // Index i describes the passage between gates i and i+2.
    joins: Vec<Passage>,
    windows: Vec<(String, Option<Passage>)>,
}

fn check_trace(result: super::RouteEvaluation, initial: &State, input: &CheckRequest,
               policy: &str, release: &str) -> SearchResult<Check> {
    let trace = result.trace.ok_or("joint validation did not return a forecast trace")?;
    let sample_point = |row: &RouteTrace| row.position.map(f64::from);
    let [x, _, z] = initial.position;
    let points = std::iter::once([f64::from(x), f64::from(z)]).chain(trace.iter().map(sample_point)).collect();
    let speeds = std::iter::once(f64::from(initial.speed)).chain(trace.iter().map(|row| f64::from(row.speed))).collect();
    let path = Drive { points, speeds };
    let mut crossings = path.gates(&input.gates);
    // A trace includes the last physics step even if its contact invalidated that step.
    crossings.truncate(result.gates_crossed);
    if crossings.len() != result.gates_crossed { return Err("forecast trace disagrees with scored gate crossings".into()); }
    let origin = Crossing { point: path.points[0], time_s: 0., speed_m_s: path.speeds[0], sample: 0 };
    let sectors: Vec<_> = std::iter::once(&origin).chain(&crossings).zip(&crossings)
        .map(|(&entry, &exit)| path.shape(entry, exit)).collect();
    let joins = crossings.windows(3).map(|gates| path.shape(gates[0], gates[2])).collect();
    let windows = input.windows.iter().map(|window| (window.id.clone(), path.window(window, &crossings))).collect();
    let approach = input.start_gate.map_or(0, |gate| gate + 1).min(sectors.len());
    let timed_s = result.time_s.map(|seconds| seconds - result.start_crossing_s.unwrap_or(0.));
    Ok(Check { policy: policy.to_string(), release: release.to_string(), gates_crossed: result.gates_crossed,
        first_off_asphalt: result.first_off_asphalt, timed_s, start_crossing_s: result.start_crossing_s,
        scored_counterturn_deg: timed_s.map(|_| sectors[approach..].iter().map(|row| row.counterturn_deg).sum()),
        approach_counterturn_deg: sectors[..approach].iter().map(|row| row.counterturn_deg).sum(),
        tracking: result.tracking, sectors, joins, windows })
}

impl Scene {
    pub fn check_joint_releases(&self, input: CheckRequest) -> SearchResult<impl Serialize> {
        if !self.asphalt_only || !self.preview_tracking || input.gates.len() < 2
            || input.gates.iter().any(|gate| !gate.valid())
            || input.start_gate.is_some_and(|gate| gate >= input.gates.len() - 1)
            || input.windows.iter().any(|w| w.through_gate >= input.gates.len()
                || w.after_gate.is_some_and(|gate| gate >= w.through_gate) || !w.entry.valid() || !w.exit.valid())
            || input.samples.is_empty() || input.policies.is_empty()
        {
            return Err("joint validation needs an asphalt preview scene, valid gates, policies and measured releases".into());
        }
        let brakes = self.brakes.as_ref().ok_or("missing brake calibration")?;
        let samples: Vec<_> = input.samples.iter().map(|sample| {
            let words = sample.words.as_slice().try_into().map_err(|_| "invalid measured release word count")?;
            let state = State::from_native_words(words, sample.rng, sample.spin_ramps, brakes, 0.);
            Ok::<_, &str>((sample, RouteRelease { rng: sample.rng, state: Some(state), initial_pedal: 0., driver: None }))
        }).collect::<Result<_, _>>()?;
        let route = WholeRoute {
            gates: input.gates.clone(), split_limit: input.split_limit, measure_wheel_clearance: false,
            max_ticks: input.max_ticks, shift_model: input.shift_model.clone(), plans: vec![Vec::new()],
            launches: vec![None], trace_policy: None, initial_pedal: 0., steering_transition: 0.75, tick_brake: None,
        };
        let mut results = Vec::new();
        let mut work = Work::default();
        for saved in &input.policies {
            let policy = saved.policy(input.wheels, saved.road.len(), &route.shift_model, route.max_ticks)?;
            for (sample, release) in &samples {
                let result = replay(self, &route, &policy, release, input.start_gate, true, &mut work)?;
                results.push(check_trace(result, release.state.as_ref().unwrap(), &input, &saved.id, &sample.id)?);
            }
        }
        Ok(results)
    }
}

#[test]
fn joined_passage_sees_counterturn_split_between_adjacent_gate_sectors() {
    let gate = |x| Gate::sector([x, 0., 0., -1., 0.], [-10., 10.]);
    let points = vec![[0., 0.], [10., 0.], [20., 5.], [30., 5.], [40., 5.], [50., 5.]];
    let drive = Drive { speeds: vec![20.; points.len()], points };
    let crossed = drive.gates(&[gate(5.), gate(20.), gate(45.)]);
    let across = drive.shape(crossed[0], crossed[2]);
    assert!(across.counterturn_deg > 10.);
    assert!(across.chord_deviation_m.unwrap() > 2.);
    assert!(drive.window(&FixedWindow { id: "partial".into(), entry: gate(20.), exit: gate(55.),
        after_gate: Some(0), through_gate: 2 }, &crossed).is_none());
}
