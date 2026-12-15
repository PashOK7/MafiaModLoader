use serde::{Deserialize, Serialize};

type Point = [f64; 2];

#[derive(Deserialize)]
pub struct Route {
    start: Point,
    gates: Vec<Gate>,
    speed_ceiling_m_s: Option<f64>,
    initial_speed_ceiling_m_s: Option<f64>,
    acceleration_ceiling_m_s2: Option<f64>,
    witness: Option<Witness>,
}

#[derive(Clone, Deserialize)]
#[cfg_attr(not(target_arch = "nvptx64"), derive(Serialize))]
pub(crate) struct Gate {
    pub(crate) centre_xz: Point,
    forward_xz: Point,
    bounds_m: [f64; 2],
}

#[derive(Serialize)]
pub struct Bound {
    distance_floor_m: f64,
    chord_path_m: f64,
    dual_gap_m: f64,
    #[serde(skip_serializing_if = "Option::is_none")]
    conditional_time_floor_s: Option<f64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    conditional_launch_time_floor_s: Option<f64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    witness: Option<PathAudit>,
}

#[derive(Deserialize)]
struct Witness {
    positions_xz: Vec<Point>,
    sample_period_s: f64,
}

#[derive(Serialize)]
struct PathAudit {
    distance_m: f64,
    distance_above_floor_m: f64,
    gates: Vec<PathLeg>,
}

#[derive(Serialize)]
struct PathLeg {
    time_s: f64,
    distance_m: f64,
    chord_m: f64,
}

fn minus(a: Point, b: Point) -> Point {
    [a[0] - b[0], a[1] - b[1]]
}

fn dot(a: Point, b: Point) -> f64 {
    a[0] * b[0] + a[1] * b[1]
}

fn unit([x, z]: Point) -> Point {
    let norm = x.hypot(z);
    if norm > 0. { [x / norm, z / norm] } else { [0.; 2] }
}

fn reachable_time(distance: f64, initial: f64, acceleration: f64, speed: Option<f64>) -> f64 {
    if distance == 0. {
        return 0.;
    }
    if let Some(speed) = speed {
        let reach_distance = (speed - initial) * (speed + initial) / (2. * acceleration);
        if distance >= reach_distance {
            // The acceleration phase loses this much time against an instantaneous launch at the cap.
            let reach_delay = (speed - initial) * (speed - initial) / (2. * acceleration * speed);
            return distance / speed + reach_delay;
        }
    }
    2. * distance / ((initial * initial + 2. * acceleration * distance).sqrt() + initial)
}

impl Gate {
    pub(crate) fn sector([x, z, nx, nz, _]: [f64; 5], bounds_m: [f64; 2]) -> Self {
        Self { centre_xz: [x, z], forward_xz: unit([-nz, nx]), bounds_m }
    }

    pub(crate) fn valid(&self) -> bool {
        self.centre_xz.iter().chain(&self.forward_xz).chain(&self.bounds_m).all(|x| x.is_finite())
            && self.bounds_m[0] <= self.bounds_m[1] && self.forward_xz != [0.; 2]
    }

    pub(crate) fn crossing(&self, before: [f32; 2], after: [f32; 2]) -> Option<f64> {
        self.crossing_points(before.map(f64::from), after.map(f64::from))
    }
    pub(crate) fn crossing_points(&self, before: Point, after: Point) -> Option<f64> {
        let before = minus(before, self.centre_xz);
        let after = minus(after, self.centre_xz);
        let entry = dot(before, self.forward_xz);
        let exit = dot(after, self.forward_xz);
        if entry >= 0. || exit < 0. { return None; }
        let fraction = -entry / (exit - entry);
        let side = self.side();
        let lateral = (1. - fraction) * dot(before, side) + fraction * dot(after, side);
        (self.bounds_m[0]..=self.bounds_m[1]).contains(&lateral).then_some(fraction)
    }
    fn side(&self) -> Point {
        [self.forward_xz[1], -self.forward_xz[0]]
    }

    fn point(&self, lateral: f64) -> Point {
        let side = self.side();
        std::array::from_fn(|i| self.centre_xz[i] + lateral * side[i])
    }

    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    pub(crate) fn endpoints(&self) -> [Point; 2] {
        self.bounds_m.map(|offset| self.point(offset))
    }
}

pub(crate) fn ordered_gate_stations(road: &[[f64; 5]], gates: &[Gate]) -> Result<Vec<usize>, &'static str> {
    let xz = |row: [f64; 5]| [row[0], row[1]];
    let mut previous = None;
    gates.iter().map(|gate| {
        let next = previous.map_or(0, |(i, _)| i);
        let crossing = road.windows(2).enumerate().skip(next).find_map(|(i, pair)| {
            let fraction = gate.crossing_points(xz(pair[0]), xz(pair[1]))?;
            previous.is_none_or(|(last, at)| i > last || fraction > at).then_some((i, fraction))
        }).ok_or("ordered timing gate does not cross the surveyed ribbon")?;
        previous = Some(crossing);
        Ok(crossing.0 + 1)
    }).collect()
}

#[cfg(test)]
#[test]
fn shared_timing_line_is_mapped_to_both_ordered_visits() {
    let road = [-2., 2., -2., 2.].map(|x| [x, 0., 0., -1., 1.]);
    let gate = Gate::sector([0., 0., 0., -1., 1.], [-1., 1.]);
    assert_eq!(ordered_gate_stations(&road, &[gate.clone(), gate]).unwrap(), [1, 3]);
}

fn audit_path(start: Point, gates: &[Gate], floor: f64, witness: Witness) -> Result<PathAudit, &'static str> {
    let Witness { positions_xz, sample_period_s } = witness;
    if positions_xz.first() != Some(&start) || !(2..=100_000).contains(&positions_xz.len())
        || !positions_xz.iter().flatten().all(|v| v.is_finite())
        || !sample_period_s.is_finite() || sample_period_s <= 0. {
        return Err("invalid route witness samples");
    }
    let mut legs = Vec::with_capacity(gates.len());
    let mut previous_point = start;
    let mut previous_distance = 0.;
    let mut distance = 0.;
    for (sample, pair) in positions_xz.windows(2).enumerate() {
        let [dx, dz] = minus(pair[1], pair[0]);
        let length = dx.hypot(dz);
        let mut previous_fraction = 0.;
        while let Some(fraction) = gates[legs.len()].crossing_points(pair[0], pair[1]) {
            if fraction < previous_fraction { break; }
            let covered = distance + length * fraction;
            let point = [pair[0][0] + dx * fraction, pair[0][1] + dz * fraction];
            let [chord_x, chord_z] = minus(point, previous_point);
            legs.push(PathLeg { time_s: (sample as f64 + fraction) * sample_period_s,
                distance_m: covered - previous_distance, chord_m: chord_x.hypot(chord_z) });
            if legs.len() == gates.len() {
                return Ok(PathAudit { distance_m: covered, distance_above_floor_m: covered - floor, gates: legs });
            }
            previous_point = point;
            previous_distance = covered;
            previous_fraction = fraction;
        }
        distance += length;
    }
    Err("route witness did not cross all ordered gates")
}

/// # Safety
/// `geometry` points to six doubles with the centre, forward vector and lateral bounds.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_gate_crossing(
    geometry: *const [f64; 6], before_x: f32, before_z: f32, after_x: f32, after_z: f32,
) -> f64 {
    let [x, z, dx, dz, left, right] = unsafe { *geometry };
    let gate = Gate { centre_xz: [x, z], forward_xz: [dx, dz], bounds_m: [left, right] };
    gate.crossing([before_x, before_z], [after_x, after_z]).unwrap_or(-1.)
}

pub fn solve(mut route: Route) -> Result<Bound, &'static str> {
    if route.gates.is_empty() || route.gates.len() > 1000 || !route.start.iter().all(|x| x.is_finite())
        || route.speed_ceiling_m_s.is_some_and(|speed| !speed.is_finite() || speed <= 0.)
        || route.gates.iter().any(|gate| !gate.valid())
    {
        return Err("invalid ordered route for geometric distance bound");
    }
    let launch = match (route.initial_speed_ceiling_m_s, route.acceleration_ceiling_m_s2) {
        (None, None) => None,
        (Some(initial), Some(acceleration)) if initial.is_finite() && initial >= 0.
            && acceleration.is_finite() && acceleration > 0.
            && route.speed_ceiling_m_s.is_none_or(|speed| initial <= speed) => Some((initial, acceleration)),
        _ => return Err("launch time bound requires valid initial speed and acceleration ceilings"),
    };
    for gate in &mut route.gates {
        gate.forward_xz = unit(gate.forward_xz);
    }
    let mut points = vec![route.start];
    points.extend(route.gates.iter().map(|gate| gate.point(0.0_f64.clamp(gate.bounds_m[0], gate.bounds_m[1]))));
    let mut best = 0.0_f64;
    let mut chord = f64::INFINITY;
    for _ in 0..256 {
        for (index, gate) in route.gates.iter().enumerate() {
            let i = index + 1;
            let [mut lo, mut hi] = gate.bounds_m;
            for _ in 0..32 {
                let mid = (lo + hi) * 0.5;
                let at = gate.point(mid);
                let mut gradient = dot(unit(minus(at, points[i - 1])), gate.side());
                if let Some(next) = points.get(i + 1) {
                    gradient += dot(unit(minus(at, *next)), gate.side());
                }
                if gradient >= 0. { hi = mid; } else { lo = mid; }
            }
            points[i] = gate.point((lo + hi) * 0.5);
        }
        let legs: Vec<_> = points.windows(2).map(|pair| minus(pair[1], pair[0])).collect();
        chord = legs.iter().map(|[dx, dz]| dx.hypot(*dz)).sum::<f64>().min(chord);
        let support: Vec<_> = legs.into_iter().map(unit).collect();
        // Each unit direction gives a linear minorant of the corresponding length.
        // Minimizing the resulting linear terms over the individual gates gives an admissible dual bound.
        let mut dual = -dot(support[0], route.start);
        for (i, gate) in route.gates.iter().enumerate() {
            let coefficient = minus(support[i], support.get(i + 1).copied().unwrap_or([0.; 2]));
            let endpoint = if dot(coefficient, gate.side()) >= 0. { gate.bounds_m[0] } else { gate.bounds_m[1] };
            dual += dot(coefficient, gate.point(endpoint));
        }
        best = best.max(dual - 1e-6);
        if chord - best <= 1.1e-6 { break; }
    }
    Ok(Bound {
        distance_floor_m: best,
        chord_path_m: chord,
        dual_gap_m: chord - best,
        conditional_time_floor_s: route.speed_ceiling_m_s.map(|limit| best / limit),
        conditional_launch_time_floor_s: launch.map(|(initial, acceleration)|
            reachable_time(best, initial, acceleration, route.speed_ceiling_m_s)),
        witness: route.witness.map(|witness| audit_path(route.start, &route.gates, best, witness)).transpose()?,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wide_gates_admit_the_shortest_straight_path() {
        let gates = [10., 20.].map(|x| Gate { centre_xz: [x, 2.], forward_xz: [1., 0.], bounds_m: [-5., 5.] });
        let result = solve(Route { start: [0., 0.], gates: gates.into(), speed_ceiling_m_s: Some(10.),
            initial_speed_ceiling_m_s: None, acceleration_ceiling_m_s2: None, witness: None }).unwrap();
        assert!((result.distance_floor_m - 20.).abs() < 2e-6);
        assert!((result.conditional_time_floor_s.unwrap() - 2.).abs() < 2e-7);
    }

    #[test]
    fn reachable_time_includes_acceleration_before_and_after_reaching_the_cap() {
        assert_eq!(reachable_time(9., 0., 2., None), 3.);
        assert_eq!(reachable_time(9., 0., 2., Some(10.)), 3.);
        assert_eq!(reachable_time(40., 2., 2., Some(10.)), 5.6);
        assert_eq!(reachable_time(40., 10., 2., Some(10.)), 4.);
        assert_eq!(reachable_time(0., 0., 2., None), 0.);
    }

    #[test]
    fn witness_clips_multiple_gates_to_their_interpolated_times() {
        let gates = [1., 3.].map(|x| Gate {
            centre_xz: [x, 0.], forward_xz: [1., 0.], bounds_m: [-1., 1.],
        });
        let witness = Witness { positions_xz: vec![[0., 0.], [4., 0.]], sample_period_s: 0.016 };
        let result = audit_path([0., 0.], &gates, 3., witness).unwrap();
        assert_eq!(result.distance_m, 3.);
        assert_eq!(result.gates[0].time_s, 0.004);
        assert_eq!(result.gates[1].time_s, 0.012);
        assert_eq!(result.gates[1].distance_m, 2.);
    }
}
