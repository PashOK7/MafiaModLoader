use serde::{Deserialize, Serialize};

#[derive(Clone, Copy, Deserialize, Serialize, PartialEq)]
pub struct Command {
    pub(crate) ticks: usize,
    pub(crate) gas: f32,
    pub(crate) brake: f32,
    pub(crate) steer: f32,
    pub(crate) clutch: f32,
    pub(crate) handbrake: bool,
    pub(crate) gear: i32,
    #[serde(default, skip_serializing_if = "is_zero")]
    pub(crate) line_bias: f32,
}

fn is_zero(value: &f32) -> bool { *value == 0. }

#[derive(Deserialize)]
pub struct Proposal {
    parents: Vec<Vec<Command>>,
    count: usize,
    seed: u64,
    max_gear: i32,
    allow_clutch: bool,
    #[serde(default)]
    modeled_only: bool,
    #[serde(default)]
    forward_only: bool,
    #[serde(default)]
    pedals_only: bool,
    #[serde(default)]
    service_only: bool,
    #[serde(default)]
    spatial: bool,
    #[serde(default)]
    line_search: bool,
}

struct Random(u64);

impl Random {
    fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9e3779b97f4a7c15);
        let mut value = self.0;
        value = (value ^ (value >> 30)).wrapping_mul(0xbf58476d1ce4e5b9);
        value = (value ^ (value >> 27)).wrapping_mul(0x94d049bb133111eb);
        value ^ (value >> 31)
    }

    fn index(&mut self, length: usize) -> usize {
        (self.next() % length as u64) as usize
    }

    fn unit(&mut self) -> f32 {
        (self.next() >> 40) as f32 / 16777215.
    }
}

#[derive(Deserialize)]
pub struct CompositionRequest {
    intervals: Vec<[f64; 3]>,
    count: usize,
}

#[derive(Clone, Serialize)]
pub struct Composition {
    pub windows: Vec<usize>,
    pub predicted_gain_s: f64,
}

pub fn compose(request: CompositionRequest) -> Result<Vec<Composition>, &'static str> {
    if !(1..=16).contains(&request.count) || request.intervals.len() > 4096
        || request.intervals.iter().any(|&[start, end, gain]| {
            !start.is_finite() || !end.is_finite() || !gain.is_finite() || start >= end || gain <= 0.
        })
    {
        return Err("invalid action-composition intervals");
    }
    let mut intervals: Vec<_> = request.intervals.into_iter().enumerate().collect();
    intervals.sort_by(|a, b| a.1[1].total_cmp(&b.1[1]).then(a.0.cmp(&b.0)));
    let mut frontier = vec![vec![Composition { windows: Vec::new(), predicted_gain_s: 0. }]];
    for (i, &(id, [start, _, gain])) in intervals.iter().enumerate() {
        let before = intervals[..i].partition_point(|(_, item)| item[1] <= start);
        let mut merged = frontier[i].clone();
        merged.extend(frontier[before].iter().cloned().map(|mut set| {
            set.windows.push(id);
            set.predicted_gain_s += gain;
            set
        }));
        merged.sort_by(|a, b| b.predicted_gain_s.total_cmp(&a.predicted_gain_s).then(a.windows.cmp(&b.windows)));
        merged.truncate(request.count);
        frontier.push(merged);
    }
    Ok(frontier.pop().unwrap_or_default())
}

#[cfg(test)]
mod composition_tests {
    use super::*;

    #[test]
    fn two_useful_windows_beat_the_greedy_larger_window() {
        let intervals = vec![[0., 5., 3.], [0., 2., 2.], [2., 5., 2.]];
        let sets = compose(CompositionRequest { intervals, count: 2 }).unwrap();
        assert_eq!(sets[0].windows, [1, 2]);
        assert_eq!(sets[0].predicted_gain_s, 4.);
        assert_eq!(sets[1].windows, [0]);
    }
}

#[derive(Deserialize)]
pub struct Selection {
    candidates: Vec<Vec<Command>>,
    scores: Vec<Score>,
}

pub fn select(request: Selection) -> Result<Vec<usize>, &'static str> {
    rank(&request)
}

fn rank(request: &Selection) -> Result<Vec<usize>, &'static str> {
    if request.candidates.len() != request.scores.len() {
        return Err("native scores and candidates must correspond");
    }
    let mut order: Vec<_> = (0..request.scores.len())
        .filter(|&i| !request.scores[i].rejected)
        .collect();
    order.sort_by(|&a, &b| {
        let (a, b) = (&request.scores[a], &request.scores[b]);
        a.time_s
            .unwrap_or(f64::INFINITY)
            .total_cmp(&b.time_s.unwrap_or(f64::INFINITY))
            .then_with(|| b.progress_m.total_cmp(&a.progress_m))
    });
    let mut selected = Vec::new();
    for i in order {
        if selected
            .iter()
            .all(|&other| request.candidates[other] != request.candidates[i])
        {
            selected.push(i);
        }
    }
    Ok(selected)
}

pub fn propose(request: Proposal) -> Result<Vec<Vec<Command>>, &'static str> {
    let blocks = request
        .parents
        .first()
        .ok_or("no native search parent")?
        .len();
    if blocks < 2
        || !(1..=64).contains(&request.count)
        || !(1..=8).contains(&request.max_gear)
        || request.parents.iter().any(|plan| {
            plan.len() != blocks
                || plan
                    .iter()
                    .zip(&request.parents[0])
                    .any(|(a, b)| a.ticks == 0 || a.ticks != b.ticks)
                || !request.allow_clutch && plan.iter().any(|command| command.clutch != 0.)
        })
    {
        return Err("invalid native search population");
    }
    let mut rng = Random(request.seed);
    let channels: &[_] = if request.line_search {
        if request.service_only { &[0, 1, 2, 3, 6, 7] } else { &[0, 1, 2, 3, 4, 6, 7] }
    } else if request.spatial {
        if request.service_only {
            &[0, 1, 2, 3, 6]
        } else {
            &[0, 1, 2, 3, 4, 6]
        }
    } else if request.pedals_only {
        if request.service_only {
            &[0, 1]
        } else {
            &[0, 1, 4]
        }
    } else {
        match (request.allow_clutch, request.modeled_only) {
            (true, false) => &[0, 1, 2, 3, 4, 5],
            (false, false) => &[0, 1, 2, 4, 5],
            (true, true) => &[0, 2, 3, 5],
            (false, true) => &[0, 2, 5],
        }
    };
    let mut population = vec![request.parents[0].clone()];
    for index in 1..request.count {
        let mut plan = request.parents[rng.index(request.parents.len())].clone();
        for edit in 0..=rng.index(3) {
            let channel = if edit == 0 {
                channels[(index - 1) % channels.len()]
            } else {
                channels[rng.index(channels.len())]
            };
            let start = if index % 3 == 0 { 0 } else { rng.index(blocks) };
            let span = if channel == 7 { 32 } else if request.pedals_only {
                if channel == 4 || channel == 6 { 3 } else { 9 }
            } else {
                5
            };
            let length = 1 + rng.index((blocks - start).min(span));
            let amplitude = rng.unit();
            let direction = if rng.index(2) == 0 { -1. } else { 1. };
            let full_range = rng.index(3) == 0;
            let pedal = |value: f32| {
                if full_range {
                    amplitude
                } else {
                    (value + direction * amplitude * 0.45).clamp(0., 1.)
                }
            };
            if channel == 5 {
                let first = usize::from(request.modeled_only || request.forward_only);
                plan[start].gear = if rng.index(3) == 0 {
                    -2
                } else {
                    (first + rng.index(request.max_gear as usize + 1 - first)) as i32
                };
                continue;
            }
            for (position, command) in plan[start..start + length].iter_mut().enumerate() {
                match channel {
                    0 => command.gas = pedal(command.gas),
                    1 => command.brake = pedal(command.brake),
                    2 => {
                        command.steer =
                            (command.steer + direction * amplitude * 0.15).clamp(-1., 1.)
                    }
                    3 => command.clutch = pedal(command.clutch),
                    4 => command.handbrake = !command.handbrake,
                    6 => command.brake = if direction > 0. { 1. } else { amplitude },
                    7 => {
                        let phase = (position as f32 + 0.5) / length as f32;
                        let weight = (phase * std::f32::consts::PI).sin();
                        command.line_bias = (command.line_bias + direction * amplitude * weight).clamp(-1., 1.);
                    }
                    _ => unreachable!(),
                }
            }
        }
        population.push(plan);
    }
    Ok(population)
}

#[derive(Deserialize)]
pub struct Observation {
    #[serde(flatten)]
    line: FinishLine,
    traces: Vec<Trace>,
}

#[derive(Deserialize)]
struct Trace {
    // Native X, Z and grass contact mask at the release and after every tick.
    positions: Vec<[f64; 3]>,
    gear_refused: usize,
}

#[derive(Clone, Deserialize, Serialize)]
pub struct Score {
    time_s: Option<f64>,
    progress_m: f64,
    rejected: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    peak_sideslip_deg: Option<f64>,
}

#[derive(Clone, Copy, Deserialize)]
pub struct FinishLine {
    direction: [f64; 2],
    finish_m: f64,
    half_width_m: f64,
    #[serde(default)]
    exit: Option<Exit>,
    #[serde(default)]
    asphalt_corridor: bool,
    #[serde(default)]
    route: Option<RouteGoal>,
}

#[derive(Clone, Copy, Deserialize)]
struct RouteGoal {
    start: f64,
    end: f64,
    distance_m: f64,
}

#[derive(Clone, Copy, Deserialize)]
struct Exit {
    lateral_m: f64,
    tolerance_m: f64,
    min_speed_m_s: f64,
    min_alignment: f64,
}

pub(crate) struct StraightFinish {
    line: FinishLine,
    origin: [f64; 2],
    previous: f64,
    pub(crate) result: Score,
}

impl StraightFinish {
    fn new(origin: [f64; 2], mut line: FinishLine) -> Result<Self, &'static str> {
        let [x, z] = line.direction;
        let length = x.hypot(z);
        if !length.is_finite()
            || length <= 0.
            || !line.finish_m.is_finite()
            || !line.half_width_m.is_finite()
            || (line.route.is_none() && line.finish_m <= 0.)
            || line.half_width_m <= 0.
            || line.route.is_some_and(|route| {
                !route.start.is_finite()
                    || !route.end.is_finite()
                    || route.end <= route.start
                    || !route.distance_m.is_finite()
                    || route.distance_m <= 0.
            })
        {
            return Err("invalid straight finish");
        }
        line.direction = [x / length, z / length];
        Ok(Self {
            line,
            origin,
            previous: 0.,
            result: Score {
                time_s: None,
                progress_m: 0.,
                rejected: false,
                peak_sideslip_deg: None,
            },
        })
    }

    pub(crate) fn advance(
        &mut self,
        tick: usize,
        [px, pz]: [f64; 2],
        off_road: bool,
        index: Option<f32>,
    ) -> bool {
        let [x, z] = self.line.direction;
        let [x0, z0] = self.origin;
        let (progress, goal) = match self.line.route {
            Some(route) => (
                (f64::from(index.unwrap_or(f32::NAN)) - route.start) * route.distance_m
                    / (route.end - route.start),
                route.distance_m,
            ),
            None => ((px - x0) * x + (pz - z0) * z, self.line.finish_m),
        };
        let lateral = (px - x0) * z - (pz - z0) * x;
        if off_road
            || !progress.is_finite()
            || !lateral.is_finite()
            || !self.line.asphalt_corridor && lateral.abs() > self.line.half_width_m
        {
            self.result.rejected = true;
            return true;
        }
        self.result.progress_m = self.result.progress_m.max(progress);
        if progress >= goal {
            let fraction = (goal - self.previous) / (progress - self.previous);
            self.result.time_s = Some((tick as f64 - 1. + fraction) * 0.016);
            return true;
        }
        self.previous = progress;
        false
    }

    pub(crate) fn vehicle(&mut self, [x, z]: [f64; 2], forward: [f32; 2], velocity: [f32; 2]) {
        let Some(exit) = self.line.exit else { return };
        let [fx, fz] = forward.map(f64::from);
        let [vx, vz] = velocity.map(f64::from);
        let signed = (vx * fz - vz * fx).atan2(vx * fx + vz * fz);
        let slip = signed.abs().to_degrees();
        let peak = self.result.peak_sideslip_deg.get_or_insert(0.);
        *peak = (*peak).max(slip);
        if self.result.time_s.is_some() {
            let [dx, dz] = self.line.direction;
            let lateral = (x - self.origin[0]) * dz - (z - self.origin[1]) * dx;
            if (lateral - exit.lateral_m).abs() > exit.tolerance_m
                || vx * dx + vz * dz < exit.min_speed_m_s
                || fx * dx + fz * dz < exit.min_alignment
            {
                self.result.rejected = true;
                self.result.time_s = None;
            }
        }
    }

    pub(crate) fn reject(mut self) -> Score {
        self.result.rejected = true;
        self.result
    }
}

#[derive(Deserialize)]
pub struct OfflineRequest {
    #[serde(flatten)]
    line: FinishLine,
    baseline: Vec<Command>,
    #[serde(default)]
    comparison: Vec<Vec<Command>>,
    generations: usize,
    population: usize,
    workers: usize,
    max_gear: i32,
    allow_clutch: bool,
    #[serde(default)]
    pedals_only: bool,
    #[serde(default)]
    service_only: bool,
    #[serde(default)]
    stations: Option<Vec<f32>>,
    #[serde(default)]
    line_search: bool,
    #[serde(default)]
    steering_transition: f32,
}

#[derive(Serialize)]
pub struct OfflineResult {
    baseline: Score,
    comparison: Vec<Score>,
    finalists: Vec<Vec<Command>>,
    scores: Vec<Score>,
    evaluations: usize,
    seconds: f64,
}

pub fn offline(
    scene: &crate::rollout::Scene,
    request: OfflineRequest,
) -> Result<OfflineResult, &'static str> {
    if request.pedals_only {
        return Err("fixed-line pedal searches are disabled; use a coupled route search");
    }
    let start = std::time::Instant::now();
    if request.generations > 1000
        || !(4..=64).contains(&request.population)
        || request.workers == 0
        || request.max_gear < 1
        || request.max_gear as usize > scene.max_action_gear()
        || request.baseline.len() < 2
        || request
            .stations
            .as_ref()
            .is_some_and(|stations| !scene.valid_stations(stations, request.baseline.len()))
        || request.line.route.is_some() && request.stations.is_none()
        || request.line_search && request.stations.is_none()
        || !(0. ..=1.).contains(&request.steering_transition)
        || request.steering_transition > 0. && request.stations.is_none()
        || std::iter::once(&request.baseline)
            .chain(&request.comparison)
            .any(|plan| {
                plan.len() != request.baseline.len()
                    || plan.iter().zip(&request.baseline).any(|(c, base)| {
                        c.ticks == 0
                            || c.ticks > 256
                            || c.ticks != base.ticks
                            || !(0. ..=1.).contains(&c.brake)
                            || (!scene.has_brakes() && (c.brake != 0. || c.handbrake))
                            || !(0. ..=1.).contains(&c.gas)
                            || !(0. ..=1.).contains(&c.clutch)
                            || !(-1. ..=1.).contains(&c.steer)
                            || !(-1. ..=1.).contains(&c.line_bias)
                            || (!request.allow_clutch && c.clutch != 0.)
                            || !(c.gear == -2 || (1..=request.max_gear).contains(&c.gear))
                    })
            })
    {
        return Err("invalid offline action search or unmodeled brake/handbrake request");
    }
    let evaluate = |plan: &[Command]| {
        let finish = StraightFinish::new(scene.action_origin(), request.line)?;
        Ok(scene.evaluate_actions(plan, finish, request.stations.as_deref(), request.steering_transition))
    };
    let baseline = evaluate(&request.baseline)?;
    let comparison = request
        .comparison
        .iter()
        .map(|plan| evaluate(plan))
        .collect::<Result<_, _>>()?;
    let mut parents = vec![request.baseline.clone()];
    let mut scores = Vec::new();
    let mut evaluations = 1 + request.comparison.len();
    for generation in 0..request.generations {
        let candidates = propose(Proposal {
            parents,
            count: request.population,
            seed: 197 + generation as u64 * 919,
            max_gear: request.max_gear,
            allow_clutch: request.allow_clutch,
            modeled_only: !scene.has_brakes(),
            forward_only: true,
            pedals_only: false,
            service_only: request.service_only,
            spatial: request.stations.is_some(),
            line_search: request.line_search,
        })?;
        evaluations += candidates.len();
        let chunk = candidates
            .len()
            .div_ceil(request.workers.min(candidates.len()));
        let results: Vec<_> = std::thread::scope(|scope| {
            let jobs: Vec<_> = candidates
                .chunks(chunk)
                .map(|plans| {
                    scope.spawn(|| plans.iter().map(|plan| evaluate(plan)).collect::<Vec<_>>())
                })
                .collect();
            jobs.into_iter()
                .flat_map(|job| job.join().expect("action search worker"))
                .collect()
        });
        let selection = Selection {
            candidates,
            scores: results.into_iter().collect::<Result<_, _>>()?,
        };
        let order = rank(&selection)?;
        if order.is_empty() {
            return Err("every offline action candidate was rejected");
        }
        let (plans, selected) = order
            .into_iter()
            .take(4)
            .map(|index| {
                (
                    selection.candidates[index].clone(),
                    selection.scores[index].clone(),
                )
            })
            .unzip();
        parents = plans;
        scores = selected;
    }
    Ok(OfflineResult {
        baseline,
        comparison,
        finalists: parents,
        scores,
        evaluations,
        seconds: start.elapsed().as_secs_f64(),
    })
}

pub fn score(request: Observation) -> Result<Vec<Score>, &'static str> {
    if request.traces.iter().any(|trace| trace.positions.len() < 2) {
        return Err("invalid native finish observation");
    }
    request
        .traces
        .into_iter()
        .map(|trace| {
            let [x0, z0, _] = trace.positions[0];
            let mut finish = StraightFinish::new([x0, z0], request.line)?;
            if trace.gear_refused != 0 {
                return Ok(finish.reject());
            }
            for (i, [px, pz, grass]) in trace.positions.into_iter().enumerate().skip(1) {
                if finish.advance(i, [px, pz], grass != 0., None) {
                    break;
                }
            }
            Ok(finish.result)
        })
        .collect()
}

#[derive(Deserialize)]
pub struct Telemetry {
    samples: Vec<Vec<u32>>,
    forward: [usize; 2],
    velocity: [usize; 2],
    wheel_hubs: [[usize; 2]; 4],
    wheel_loads: [usize; 4],
    revolutions_per_second: usize,
    clutch: usize,
}

#[derive(Serialize)]
pub struct MeasuredDynamics {
    front_load_share: [f64; 2],
    left_load_share: [f64; 2],
    peak_sideslip_deg: f64,
    peak_rpm: f64,
    clutch_coupling: [f64; 2],
}

pub fn dynamics(trace: Telemetry) -> Result<MeasuredDynamics, &'static str> {
    let indices = trace
        .forward
        .into_iter()
        .chain(trace.velocity)
        .chain(trace.wheel_hubs.into_iter().flatten())
        .chain(trace.wheel_loads)
        .chain([trace.revolutions_per_second, trace.clutch]);
    let used: Vec<_> = indices.collect();
    if trace.samples.is_empty()
        || trace.samples.iter().any(|row| {
            used.iter().any(|&i| {
                row.get(i)
                    .is_none_or(|&value| !f32::from_bits(value).is_finite())
            })
        })
    {
        return Err("invalid native dynamics trace");
    }
    let read = |sample: &[u32], index| f64::from(f32::from_bits(sample[index]));
    let initial = &trace.samples[0];
    let [fx, fz] = trace.forward.map(|index| read(initial, index));
    let mut by_axle = [0, 1, 2, 3];
    let mut by_side = by_axle;
    let hubs = trace
        .wheel_hubs
        .map(|hub| hub.map(|index| read(initial, index)));
    by_axle.sort_by(|&a, &b| {
        let along = |i: usize| hubs[i][0] * fx + hubs[i][1] * fz;
        along(a).total_cmp(&along(b))
    });
    by_side.sort_by(|&a, &b| {
        let lateral = |i: usize| hubs[i][0] * fz - hubs[i][1] * fx;
        lateral(a).total_cmp(&lateral(b))
    });
    let mut front = [1.0_f64, 0.0_f64];
    let mut left = front;
    let mut clutch = front;
    let mut peak_sideslip_deg = 0.0_f64;
    let mut peak_rpm = 0.0_f64;
    for sample in &trace.samples {
        let loads = trace.wheel_loads.map(|index| read(sample, index).max(0.));
        let total = loads.iter().sum::<f64>();
        if total > 0. {
            let front_share = (loads[by_axle[2]] + loads[by_axle[3]]) / total;
            let left_share = (loads[by_side[0]] + loads[by_side[1]]) / total;
            front = [front[0].min(front_share), front[1].max(front_share)];
            left = [left[0].min(left_share), left[1].max(left_share)];
        }
        let [vx, vz] = trace.velocity.map(|index| read(sample, index));
        let [fx, fz] = trace.forward.map(|index| read(sample, index));
        if vx.hypot(vz) >= 2. {
            let slip = (vx * fz - vz * fx)
                .atan2(vx * fx + vz * fz)
                .abs()
                .to_degrees();
            peak_sideslip_deg = peak_sideslip_deg.max(slip);
        }
        peak_rpm = peak_rpm.max(read(sample, trace.revolutions_per_second) * 60.);
        let actual = read(sample, trace.clutch);
        clutch = [clutch[0].min(actual), clutch[1].max(actual)];
    }
    if front[0] > front[1] {
        return Err("no loaded native wheel samples");
    }
    Ok(MeasuredDynamics {
        front_load_share: front,
        left_load_share: left,
        peak_sideslip_deg,
        peak_rpm,
        clutch_coupling: clutch,
    })
}
