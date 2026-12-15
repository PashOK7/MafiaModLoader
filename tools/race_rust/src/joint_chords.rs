use super::{Policy, Problem, SEED_DEMANDS, Serialize, chord_offsets, smooth};

type Point = [f64; 2];

fn dot(a: Point, b: Point) -> f64 {
    a[0] * b[0] + a[1] * b[1]
}

fn difference(a: Point, b: Point) -> Point {
    [a[0] - b[0], a[1] - b[1]]
}

fn mix(a: Point, b: Point, fraction: f64) -> Point {
    std::array::from_fn(|i| a[i] + fraction * (b[i] - a[i]))
}

fn section_point(row: [f64; 5], offset: f64) -> Point {
    [row[0] + row[2] * offset, row[1] + row[3] * offset]
}

fn clip(polygon: &[Point], normal: Point, bound: f64) -> Vec<Point> {
    let mut result = Vec::new();
    let Some(&last) = polygon.last() else { return result; };
    let mut a = last;
    let mut side_a = dot(a, normal) - bound;
    for &b in polygon {
        let side_b = dot(b, normal) - bound;
        if (side_a <= 0.) != (side_b <= 0.) {
            result.push(mix(a, b, side_a / (side_a - side_b)));
        }
        if side_b <= 0. { result.push(b); }
        a = b;
        side_a = side_b;
    }
    result
}

struct Frame {
    origin: Point,
    forward: Point,
    right: Point,
    length: f64,
}

impl Frame {
    fn new(road: &[[f64; 5]]) -> Option<Self> {
        let origin = section_point(*road.first()?, 0.);
        let axis = difference(section_point(*road.last()?, 0.), origin);
        let length = axis[0].hypot(axis[1]);
        if length <= f64::EPSILON { return None; }
        let forward = axis.map(|value| value / length);
        Some(Self { origin, forward, right: [forward[1], -forward[0]], length })
    }

    fn project(&self, point: Point) -> Point {
        let displacement = difference(point, self.origin);
        [dot(displacement, self.forward) / self.length, dot(displacement, self.right)]
    }

    fn world(&self, t: f64, lateral: f64) -> Point {
        std::array::from_fn(|i| self.origin[i] + t * self.length * self.forward[i] + lateral * self.right[i])
    }
}

fn chord(road: &[[f64; 5]], bounds: &[[f64; 2]], desired: [Point; 2]) -> Option<Vec<f64>> {
    let frame = Frame::new(road)?;
    let edges: Vec<_> = road.iter().zip(bounds).map(|(&row, band)| {
        band.map(|offset| frame.project(section_point(row, offset)))
    }).collect();
    let [first, last] = [*edges.first()?, *edges.last()?];
    let advance = last[0][0].min(last[1][0]) - first[0][0].max(first[1][0]);
    if advance <= f64::EPSILON { return None; }

    // The projected end sections bound the slope of every line joining
    // them. Use that slope to enclose both line parameters before clipping.
    let [low, high] = [first, last].into_iter().flatten().map(|p| p[1])
        .fold([f64::INFINITY, f64::NEG_INFINITY], |[lo, hi], y| [lo.min(y), hi.max(y)]);
    let slope = (high - low) / advance;
    let origin_pad = first[0][0].abs().max(first[1][0].abs()) * slope;
    let end_pad = (last[0][0] - 1.).abs().max((last[1][0] - 1.).abs()) * slope;
    let mut region = vec![[low - origin_pad, low - end_pad], [high + origin_pad, low - end_pad],
                          [high + origin_pad, high + end_pad], [low - origin_pad, high + end_pad]];
    for [[left_x, left_y], [right_x, right_y]] in edges {
        region = clip(&region, [left_x - 1., -left_x], -left_y);
        region = clip(&region, [1. - right_x, right_x], right_y);
        if region.is_empty() { return None; }
    }

    let offsets = |line: Point| {
        let a = frame.world(0., line[0]);
        let b = frame.world(1., line[1]);
        let ray = difference(b, a);
        let offsets = chord_offsets(road, bounds, a, b)?;
        let ordered = road.iter().copied().zip(&offsets)
            .map(|(row, &offset)| dot(difference(section_point(row, offset), a), ray));
        ordered.is_sorted_by(|prev, next| next > prev).then_some(offsets)
    };
    let [[ax, ay], [bx, by]] = desired.map(|point| frame.project(point));
    let gradient = if bx > ax { (by - ay) / (bx - ax) } else { 0. };
    let preferred = [ay - ax * gradient, ay + (1. - ax) * gradient];
    if let Some(line) = offsets(preferred) { return Some(line); }

    // The closest boundary point gives the smallest change to the entry
    // and exit estimates. Include the interior to cover a degenerate edge.
    let distance = |p| { let delta = difference(p, preferred); dot(delta, delta) };
    let mut options = Vec::with_capacity(region.len() + 1);
    for (&a, &b) in region.iter().zip(region.iter().cycle().skip(1)) {
        let edge = difference(b, a);
        let t = (dot(difference(preferred, a), edge) / dot(edge, edge).max(f64::EPSILON)).clamp(0., 1.);
        options.push(mix(a, b, t));
    }
    options.push(std::array::from_fn(|i| region.iter().map(|p| p[i]).sum::<f64>() / region.len() as f64));
    options.sort_by(|&a, &b| distance(a).total_cmp(&distance(b)));
    options.into_iter().find_map(offsets)
}

fn turn_cost(points: &[Point]) -> f64 {
    points.windows(3).map(|points| {
        let a = difference(points[1], points[0]);
        let b = difference(points[2], points[1]);
        let turn = (a[0] * b[1] - a[1] * b[0]).atan2(dot(a, b));
        turn.powi(2) / ((a[0].hypot(a[1]) + b[0].hypot(b[1])) * 0.5).max(0.01)
    }).sum()
}

struct Change {
    from: usize,
    to: usize,
    offsets: Vec<f64>,
    improvement: f64,
}

struct CurvatureTerm {
    indices: [usize; 5],
    coefficients: [Point; 5],
    reference: Point,
    weight: f64,
}

const CENTERING: f64 = 1. / 256.;

fn fit_fidelity(metres: &[f64], bounds: &[[f64; 2]], spans: &[[usize; 2]], wheelbase: f64) -> Vec<[f64; 2]> {
    // Moving toward a nearby edge uses more of the available fit corridor.
    let mut weights: Vec<_> = bounds.iter().map(|&[lo, hi]| {
        [(-lo).max(0.), hi.max(0.)].map(|room| CENTERING + (wheelbase / (wheelbase + room)).powi(2) / 16.)
    }).collect();
    for &[from, to] in spans {
        // Retain the straight interior of the chord while letting both ends
        // participate in the whole-route fit over the chord's blend distance.
        for i in from..=to {
            let distance_to_end = (metres[i] - metres[from]).min(metres[to] - metres[i]);
            let chord_weight = smooth((distance_to_end / (4. * wheelbase)).clamp(0., 1.));
            weights[i] = weights[i].map(|weight| weight + chord_weight);
        }
    }
    weights
}

fn continuous_offsets(road: &[[f64; 5]], metres: &[f64], bounds: &[[f64; 2]], fidelity: &[[f64; 2]],
                      wheelbase: f64) -> Vec<f64> {
    let n = road.len();
    let mut row_bound: Vec<_> = fidelity.iter().map(|[left, right]| left.max(*right)).collect();
    let mut terms = Vec::new();
    let sample = |at: f64| {
        let i = metres.partition_point(|&s| s <= at).saturating_sub(1).min(n - 2);
        (i, ((at - metres[i]) / (metres[i + 1] - metres[i])).clamp(0., 1.))
    };
    for scale in [1_f64, 4., 8.] {
        let weight = 1. / scale.powi(2);
        for (i, &s) in metres.iter().enumerate().skip(1).take(n - 2) {
            // Shrink the symmetric sample at the ends so the first and last
            // free sections contribute curvature just like interior sections.
            let radius = (scale * wheelbase).min(s).min(metres[n - 1] - s);
            let (left, a) = sample(s - radius);
            let (right, b) = sample(s + radius);
            let indices = [left, left + 1, i, right, right + 1];
            let weights = [1. - a, a, -2., 1. - b, b];
            let mut reference = [0.; 2];
            let coefficients = std::array::from_fn(|k| {
                let [x, z, nx, nz, _] = road[indices[k]];
                reference[0] += weights[k] * x;
                reference[1] += weights[k] * z;
                [weights[k] * nx, weights[k] * nz]
            });
            let magnitudes = coefficients.map(|[x, z]| x.hypot(z));
            let total = magnitudes.iter().sum::<f64>();
            for (&index, magnitude) in indices.iter().zip(magnitudes) {
                row_bound[index] += weight * total * magnitude;
            }
            terms.push(CurvatureTerm { indices, coefficients, reference, weight });
        }
    }

    // Every residual shares its stations with the neighboring residuals.
    // Project the whole route onto the measured corridor in each iteration.
    let step = 1. / row_bound.into_iter().fold(CENTERING, f64::max);
    let mut offsets = vec![0.; n];
    let mut ahead = offsets.clone();
    let mut gradient = vec![0.; n];
    for iteration in 0..800 {
        for ((&value, weights), g) in ahead.iter().zip(fidelity).zip(&mut gradient) {
            *g = weights[usize::from(value > 0.)] * value;
        }
        for term in &terms {
            let mut residual = term.reference;
            for (&i, [x, z]) in term.indices.iter().zip(term.coefficients) {
                residual[0] += x * ahead[i];
                residual[1] += z * ahead[i];
            }
            for (&i, tangent) in term.indices.iter().zip(term.coefficients) {
                gradient[i] += term.weight * dot(residual, tangent);
            }
        }
        let momentum = f64::from(iteration) / f64::from(iteration + 3);
        let mut largest: f64 = 0.;
        for i in 0..n {
            let proposal = (ahead[i] - step * gradient[i]).clamp(bounds[i][0], bounds[i][1]);
            let change = proposal - offsets[i];
            largest = largest.max(change.abs());
            ahead[i] = proposal + momentum * change;
            offsets[i] = proposal;
        }
        if largest < 1e-4 { break; }
    }
    offsets
}

fn fit_joins(problem: &Problem<'_>, candidate: &Policy, spans: &[[usize; 2]], preserve_chords: bool)
    -> Vec<(f64, f64)>
{
    let wheelbase = (problem.ribbon.wheels.iter().map(|wheel| wheel[0]).fold(0., f64::max)
        - problem.ribbon.wheels.iter().map(|wheel| wheel[0]).fold(0., f64::min)).max(1.);
    let road: Vec<_> = candidate.track.road.iter().map(|row| row.map(f64::from)).collect();
    let base: Vec<_> = candidate.track.edges.iter().zip(&problem.ribbon.edges)
        .map(|(edge, physical)| physical[0] - f64::from(edge[0])).collect();
    let mut bounds: Vec<_> = problem.bounds.iter().zip(&base)
        .map(|(&[lo, hi], &offset)| [lo - offset, hi - offset]).collect();
    bounds[0] = [0.; 2];
    let fidelity = if preserve_chords {
        fit_fidelity(&problem.metres, &bounds, spans, wheelbase)
    } else {
        vec![[CENTERING; 2]; road.len()]
    };
    let changes = continuous_offsets(&road, &problem.metres, &bounds, &fidelity, wheelbase);
    base.into_iter().zip(changes).collect()
}

fn choices(problem: &Problem<'_>, seed: &Policy, stations: &[usize]) -> Vec<Change> {
    let road = &problem.ribbon.road;
    let metres = &problem.metres;
    let wheels = problem.ribbon.wheels;
    let wheelbase = wheels.iter().map(|wheel| wheel[0]).fold(0., f64::max)
        - wheels.iter().map(|wheel| wheel[0]).fold(0., f64::min);
    let transition = 4. * wheelbase.max(1.);
    let points: Vec<_> = seed.track.road.iter().map(|row| [f64::from(row[0]), f64::from(row[1])]).collect();
    let first = road.len() - 1;
    let mut changes = Vec::new();
    let mut from = 0;
    while from + 2 < first {
        let gate = stations.partition_point(|&station| station <= from);
        let horizon = stations.get(gate + 1).copied().unwrap_or(first);
        let solve = |to| chord(&road[from..=to], &problem.bounds[from..=to], [points[from], points[to]]);
        let minimum = metres.partition_point(|&s| s < metres[from] + 2. * transition).max(from + 2);
        if minimum <= horizon {
            let mut lo = minimum;
            let mut hi = horizon;
            let mut best = None;
            // A longer admissible chord also passes through its prefix.
            while lo <= hi {
                let to = lo + (hi - lo) / 2;
                if let Some(offsets) = solve(to) {
                    best = Some((to, offsets));
                    lo = to + 1;
                } else {
                    hi = to - 1;
                }
            }
            if let Some((to, offsets)) = best {
                let offsets: Vec<_> = offsets.into_iter().enumerate().map(|(step, proposed)| {
                    let i = from + step;
                    let join = (metres[i] - metres[from]).min(metres[to] - metres[i]);
                    let base = problem.ribbon.edges[i][0] - f64::from(seed.track.edges[i][0]);
                    (base + (proposed - base) * smooth((join / transition).clamp(0., 1.)))
                        .clamp(problem.bounds[i][0], problem.bounds[i][1])
                }).collect();
                let revised: Vec<_> = road[from..=to].iter().zip(&offsets)
                    .map(|(&row, &offset)| section_point(row, offset)).collect();
                let improvement = turn_cost(&points[from..=to]) - turn_cost(&revised);
                if improvement > 0. {
                    changes.push(Change { from, to, offsets, improvement });
                }
            }
        }
        from = metres.partition_point(|&s| s < metres[from] + transition);
    }
    changes.sort_by(|a, b| b.improvement.total_cmp(&a.improvement).then(a.from.cmp(&b.from)));
    changes
}

#[derive(Clone, Serialize)]
pub(super) struct Geometry {
    spans: Vec<[usize; 2]>,
    continuity_fraction: f64,
}

pub(super) fn proposals(problem: &Problem<'_>, originals: &[Policy], stations: &[usize], continuous: bool,
                        preserve_chords: bool)
    -> Vec<(Policy, Geometry)>
{
    let mut field = Vec::new();
    for seed in originals.iter().step_by(SEED_DEMANDS.len()) {
        let mut spans: Vec<[usize; 2]> = Vec::new();
        let mut candidate = seed.clone();
        for change in choices(problem, seed, stations) {
            if spans.iter().any(|&[a, b]| a < change.to && b > change.from) { continue; }
            for (i, offset) in (change.from..=change.to).zip(change.offsets).skip(1).take(change.to - change.from - 1) {
                problem.set_offset(&mut candidate.track, i, offset);
            }
            spans.push([change.from, change.to]);
        }
        if spans.is_empty() && !continuous { continue; }
        spans.sort_unstable();
        let fit = if continuous { fit_joins(problem, &candidate, &spans, preserve_chords) } else { Vec::new() };
        let fractions: &[f64] = if continuous { &[1. / 8., 1. / 4., 1. / 2.] } else { &[0.] };
        let demands = if continuous { &SEED_DEMANDS[..3] } else { &SEED_DEMANDS };
        for &fraction in fractions {
            let mut proposal = candidate.clone();
            for (i, &(old, change)) in fit.iter().enumerate().skip(1) {
                problem.set_offset(&mut proposal.track, i, old + fraction * change);
            }
            let geometry = Geometry { spans: spans.clone(), continuity_fraction: fraction };
            for &demand in demands {
                let caps = problem.caps(&proposal.track, 0, proposal.track.road.len() - 1, demand);
                for (row, cap) in proposal.track.road.iter_mut().zip(caps) { row[4] = cap as f32; }
                field.push((proposal.clone(), geometry.clone()));
            }
        }
    }
    field
}

#[cfg(test)]
#[test]
fn curved_axis_allows_a_straight_path_but_a_physical_pinch_blocks_it() {
    let road = [[0., 0.], [20., 2.], [40., -2.], [60., 0.]].map(|[x, z]| [x, z, 0., -1., 1.]);
    let bounds = [[-3., 3.]; 4];
    assert_eq!(chord(&road, &bounds, [[0., 0.], [60., 0.]]).unwrap(), [0., 2., -2., 0.]);
    assert!(chord(&road, &[[-0.1, 0.1]; 4], [[0., 0.], [60., 0.]]).is_none());
}

#[cfg(test)]
#[test]
fn clipping_finds_a_diagonal_when_the_guide_endpoints_cannot_connect() {
    let road = [0., 20., 40., 60.].map(|x| [x, 0., 0., -1., 1.]);
    let bounds = [[-3., 3.], [-3., -0.5], [0.5, 3.], [-3., 3.]];
    let offsets = chord(&road, &bounds, [[0., 0.], [60., 0.]]).unwrap();
    assert!(offsets[1] <= -0.5 + 1e-4 && offsets[2] >= 0.5 - 1e-4);
    assert!((offsets[3] - 2. * offsets[2] + offsets[1]).abs() < 1e-9);
}

#[cfg(test)]
#[test]
fn global_fit_slides_both_sides_of_a_join_within_the_corridor() {
    let metres: Vec<_> = (0..100).map(|i| f64::from(i) * 2.).collect();
    let road: Vec<_> = metres.iter().map(|&x| [x, if x < 100. { 0. } else { 2. }, 0., -1., 1.]).collect();
    let mut bounds = vec![[-2., 2.]; road.len()];
    bounds[0] = [0.; 2];
    let offsets = continuous_offsets(&road, &metres, &bounds, &vec![[CENTERING; 2]; road.len()], 3.);
    assert_eq!(offsets[0], 0.);
    assert!(offsets[47] < -0.05 && offsets[52] > 0.05);
    assert!(offsets.iter().zip(bounds).all(|(&offset, [lo, hi])| (lo..=hi).contains(&offset)));
    let before: Vec<_> = road.iter().map(|&row| section_point(row, 0.)).collect();
    let after: Vec<_> = road.iter().zip(offsets).map(|(&row, offset)| section_point(row, offset)).collect();
    assert!(turn_cost(&after) < turn_cost(&before));
}

#[cfg(test)]
#[test]
fn chord_preservation_leaves_the_join_free_and_respects_asymmetric_room() {
    let metres = [0., 2., 4., 8., 12., 16., 20., 22., 24.];
    let bounds = [[-0.1, 2.]; 9];
    let weights = fit_fidelity(&metres, &bounds, &[[1, 7]], 2.);
    assert_eq!(weights[0], weights[1]);
    assert_eq!(weights[1], weights[7]);
    assert!(weights[1][0] < weights[2][0] && weights[2][0] < weights[3][0]);
    assert!(weights.iter().all(|[left, right]| left > right));
}

#[cfg(test)]
#[test]
fn fit_reduces_the_bend_at_the_first_free_section() {
    let metres: Vec<_> = (0..20).map(|i| f64::from(i) * 2.).collect();
    let mut road: Vec<_> = metres.iter().map(|&x| [x, 0., 0., -1., 1.]).collect();
    road[1][1] = 1.;
    let mut bounds = vec![[-2., 2.]; road.len()];
    bounds[0] = [0.; 2];
    let offsets = continuous_offsets(&road, &metres, &bounds, &vec![[CENTERING; 2]; road.len()], 3.);
    let fitted = std::array::from_fn::<_, 3, _>(|i| section_point(road[i], offsets[i]));
    assert_eq!(offsets[0], 0.);
    assert!(turn_cost(&fitted) < 0.01);
}
