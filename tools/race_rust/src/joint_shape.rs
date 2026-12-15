use super::{FinishScore, Gate, Policy, RouteEvaluation, RouteRelease, RouteTrace, STEP, Scene, Serialize, WholeRoute, aggressive};
use std::ops::Range;

pub(super) type Point = [f64; 2];

pub(super) fn mix(a: Point, b: Point, t: f64) -> Point {
    std::array::from_fn(|i| a[i] + t * (b[i] - a[i]))
}

pub(super) fn counterturn(points: &[Point]) -> f64 {
    let mut distance = vec![0.];
    for pair in points.windows(2) {
        distance.push(distance.last().unwrap() + (pair[1][0] - pair[0][0]).hypot(pair[1][1] - pair[0][1]));
    }
    let total = *distance.last().unwrap();
    if total == 0. { return 0.; }
    let at = |s: f64| {
        let b = distance.partition_point(|&d| d <= s);
        if b == distance.len() { return points[b - 1]; }
        mix(points[b - 1], points[b], (s - distance[b - 1]) / (distance[b] - distance[b - 1]))
    };
    // Same physical spacing and tangent support as the whole-route audit.
    let directions = (total / 2.).ceil() as usize;
    let heading = |i| {
        let s = total * i as f64 / directions as f64;
        let a = at((s - 4.).max(0.));
        let b = at((s + 4.).min(total));
        (b[1] - a[1]).atan2(b[0] - a[0])
    };
    let mut previous = heading(0);
    let (mut positive, mut negative) = (0_f64, 0_f64);
    for i in 1..=directions {
        let angle = heading(i);
        let difference = angle - previous;
        let turn = if difference.abs() > std::f64::consts::PI {
            difference - std::f64::consts::TAU.copysign(difference)
        } else { difference };
        positive += turn.max(0.);
        negative += (-turn).max(0.);
        previous = angle;
    }
    positive.min(negative).to_degrees()
}

fn guide_shape(policy: &Policy, stations: &[usize], start: Option<usize>) -> f64 {
    let points: Vec<_> = policy.track.road.iter().map(|row| [f64::from(row[0]), f64::from(row[1])]).collect();
    let first = start.map_or(0, |gate| stations[gate]);
    let rest = &stations[start.map_or(0, |gate| gate + 1)..];
    std::iter::once(first).chain(rest.iter().copied()).zip(rest.iter().copied())
        .map(|(a, b)| counterturn(&points[a..=b])).sum()
}

pub(super) fn nominate(field: &[Policy], ranked: &[FinishScore], stations: &[usize], start: Option<usize>) -> Vec<usize> {
    let Some(fastest) = ranked.first() else { return Vec::new(); };
    let smoothest = ranked.iter().map(|row| (guide_shape(&field[row.id], stations, start), row.id))
        .min_by(|a, b| a.0.total_cmp(&b.0)).unwrap().1;
    if fastest.id == smoothest { vec![fastest.id] } else { vec![fastest.id, smoothest] }
}

#[derive(Clone, Copy, Default, Serialize)]
pub(super) struct Shape {
    approach_deg: f64,
    scored_deg: f64,
}

pub(super) fn chord_deviation(points: &[Point]) -> Option<f64> {
    let &[x, z] = points.first()?;
    let &[end_x, end_z] = points.last()?;
    let (dx, dz) = (end_x - x, end_z - z);
    let length = dx.hypot(dz);
    (length > 0.).then(|| points.iter().map(|&[px, pz]| ((px - x) * dz - (pz - z) * dx).abs() / length)
        .fold(0., f64::max))
}

#[derive(Clone, Copy, Serialize)]
struct Passage {
    counterturn_deg: f64,
    chord_deviation_m: Option<f64>,
    elapsed_s: f64,
}

impl Passage {
    fn measure(points: &[Point], elapsed_s: f64) -> Self {
        Self { counterturn_deg: counterturn(points), chord_deviation_m: chord_deviation(points), elapsed_s }
    }

    fn no_worse(self, other: Self) -> bool {
        let chord = match (self.chord_deviation_m, other.chord_deviation_m) {
            (Some(value), Some(reference)) => value <= reference,
            (None, None) => true,
            _ => false,
        };
        self.counterturn_deg <= other.counterturn_deg && chord
    }
}

fn forecast(trace: &[RouteTrace], release: [f32; 2], gates: &[Gate], start: Option<usize>)
    -> Option<(Shape, Vec<Passage>)>
{
    let mut previous = release.map(f64::from);
    let mut segment = vec![previous];
    let mut previous_segment = Vec::new();
    let mut joined = Vec::new();
    let (mut segment_start, mut join_start) = (0., 0.);
    let mut passages = Vec::with_capacity(2 * gates.len());
    let mut shape = Shape::default();
    let mut gate = 0;
    for (tick, row) in trace.iter().enumerate() {
        let point = row.position.map(f64::from);
        if let Some(t) = gates[gate].crossing_points(previous, point) {
            let crossing = mix(previous, point, t);
            segment.push(crossing);
            let seconds = (tick as f64 + t) * STEP;
            let passage = Passage::measure(&segment, seconds - segment_start);
            let value = passage.counterturn_deg;
            passages.push(passage);
            if gate >= 2 {
                joined.clear();
                joined.extend_from_slice(&previous_segment);
                joined.extend_from_slice(&segment[1..]);
                passages.push(Passage::measure(&joined, seconds - join_start));
            }
            if start.is_some_and(|line| gate <= line) { shape.approach_deg += value; }
            else { shape.scored_deg += value; }
            gate += 1;
            if gate == gates.len() { return Some((shape, passages)); }
            join_start = segment_start;
            segment_start = seconds;
            std::mem::swap(&mut previous_segment, &mut segment);
            segment.clear();
            segment.push(crossing);
        }
        segment.push(point);
        previous = point;
    }
    None
}

#[derive(Serialize)]
pub(super) struct Measurement {
    nominal: Shape,
    worst: Shape,
    // Each release carries its gate intervals, with the joined interval after each applicable gate.
    by_release: Vec<Vec<Passage>>,
}

impl Measurement {
    fn record(measured: &mut Option<Self>, shape: Shape, passages: Vec<Passage>) {
        let values = measured.get_or_insert_with(|| Self { nominal: shape, worst: shape, by_release: Vec::new() });
        values.worst.scored_deg = values.worst.scored_deg.max(shape.scored_deg);
        values.worst.approach_deg = values.worst.approach_deg.max(shape.approach_deg);
        values.by_release.push(passages);
    }

    pub(super) fn include(measured: &mut Option<Self>, result: &RouteEvaluation, scene: &Scene,
                          release: &RouteRelease, route: &WholeRoute, start: Option<usize>) {
        let [x, _, z] = release.state.as_ref().map_or(scene.initial.position, |body| body.position);
        if let Some((shape, passages)) = result.trace.as_ref().and_then(|trace| forecast(trace, [x, z], &route.gates, start)) {
            Self::record(measured, shape, passages);
        }
    }

    pub(super) fn complete(&self, releases: usize) -> bool {
        self.by_release.len() == releases
    }

    fn no_worse(&self, other: &Self) -> bool {
        self.worst.scored_deg <= other.worst.scored_deg
            && self.by_release.len() == other.by_release.len()
            && self.by_release.iter().zip(&other.by_release).all(|(actual, reference)| {
                actual.len() == reference.len()
                    && actual.iter().zip(reference).all(|(&a, &b)| a.no_worse(b))
            })
    }

    fn improves_join(&self, other: &Self, gate: usize) -> bool {
        let index = 2 * gate - 1;
        if self.by_release.is_empty() || self.by_release.len() != other.by_release.len() { return false; }
        let mut better_shape = false;
        let mut faster = false;
        let mut slower = false;
        for (a, b) in self.by_release.iter().zip(&other.by_release) {
            let Some((a, b)) = a.get(index).zip(b.get(index)) else { return false; };
            if !a.no_worse(*b) { return false; }
            better_shape |= !b.no_worse(*a);
            faster |= a.elapsed_s < b.elapsed_s;
            slower |= a.elapsed_s > b.elapsed_s;
        }
        better_shape || (faster && !slower)
    }
}

pub(super) struct Finalist {
    pub(super) id: usize,
    pub(super) policy: Policy,
    pub(super) times: Vec<f64>,
    pub(super) shape: Measurement,
}

fn dominates(a: &Finalist, shape: &Measurement, times: &[f64]) -> bool {
    a.shape.no_worse(shape) && aggressive::compare_flying_times(&a.times, times).is_le()
}

#[derive(Default)]
pub(super) struct Archive {
    pub(super) finalists: Vec<Finalist>,
    pub(super) protected: Option<usize>,
    next_id: usize,
}

pub(super) struct SelectiveParent {
    pub(super) policy: Policy,
    pub(super) times: Vec<f64>,
    pub(super) joins: Vec<Option<usize>>,
    pub(super) used_other_reference: bool,
}

pub(super) fn same_policy(a: &Policy, b: &Policy) -> bool {
    a.track.road == b.track.road && a.track.edges == b.track.edges && a.actions == b.actions
}

impl Archive {
    pub(super) fn retain(&mut self, policy: &Policy, times: &[f64], shape: Measurement) {
        if self.finalists.iter().any(|current| dominates(current, &shape, times)) { return; }
        let candidate = Finalist { id: self.next_id, policy: policy.clone(), times: times.to_vec(), shape };
        self.next_id += 1;
        self.finalists.retain(|current| {
            let superseded = dominates(&candidate, &current.shape, &current.times);
            if superseded && self.protected == Some(current.id) { self.protected = Some(candidate.id); }
            !superseded
        });
        self.finalists.push(candidate);
    }

    fn protect(&mut self) -> Option<&Finalist> {
        let parent = if let Some(id) = self.protected {
            self.finalists.iter().find(|row| row.id == id)
        } else {
            self.finalists.iter().min_by(|a, b| {
                a.shape.worst.scored_deg.total_cmp(&b.shape.worst.scored_deg)
                    .then_with(|| aggressive::compare_flying_times(&a.times, &b.times))
            })
        }?;
        self.protected = Some(parent.id);
        Some(parent)
    }

    pub(super) fn parent(&mut self) -> Option<(Policy, Vec<f64>)> {
        let parent = self.protect()?;
        Some((parent.policy.clone(), parent.times.clone()))
    }

    pub(super) fn selective_parent(&mut self, ordinary: &[Policy], ranges: &[Range<usize>]) -> Option<SelectiveParent> {
        let protected = self.protect()?.id;
        let displaced = ordinary.last()?;
        let parent = self.finalists.iter().find(|row| row.id == protected)?;
        if ordinary.iter().any(|row| same_policy(row, &parent.policy)) { return None; }
        let measured = self.finalists.iter().find(|row| same_policy(&row.policy, displaced));
        let used_other_reference = measured.is_none();
        let reference = measured.or_else(|| self.finalists.iter().filter(|row| row.id != protected)
            .min_by(|a, b| aggressive::compare_flying_times(&a.times, &b.times)))?;
        // The pace leader supplies measurements when the displaced parent was not nominated.
        let joins: Vec<_> = ranges.iter().map(|range| {
            (range.start + 2..range.end).find(|&gate| parent.shape.improves_join(&reference.shape, gate))
        }).collect();
        joins.iter().any(Option::is_some).then(|| SelectiveParent {
            policy: parent.policy.clone(), times: parent.times.clone(), joins, used_other_reference,
        })
    }
}

#[test]
fn measure_distinguishes_a_single_continuous_bend_and_a_weave() {
    assert_eq!(counterturn(&[[0., 0.], [10., 0.], [10., 0.], [20., 0.]]), 0.);
    assert!(counterturn(&[[0., 0.], [20., 0.], [40., 20.]]) < 1e-10);
    assert!(counterturn(&[[0., 0.], [20., 0.], [40., 20.], [60., 20.]]) > 40.);
}

#[test]
fn a_faster_and_globally_smoother_branch_cannot_replace_the_parent_after_a_local_regression() {
    let policy = Policy { track: super::Track { road: Vec::new(), edges: Vec::new(), wheels: [[0.; 2]; 4],
        offset: 0., speed_offset: 0., shift_offset: 0., finish_index: None }, actions: Vec::new() };
    let mut archive = Archive::default();
    let shape = |scored_deg, chord_on_second_release| {
        let total = Shape { approach_deg: 0., scored_deg };
        let passage = |chord| vec![Passage { counterturn_deg: scored_deg, chord_deviation_m: Some(chord), elapsed_s: 2. }];
        Measurement { nominal: total, worst: total, by_release: vec![passage(1.), passage(chord_on_second_release)] }
    };
    archive.retain(&policy, &[12., 12.], shape(15., 2.));
    assert_eq!(archive.parent().unwrap().1, [12., 12.]);
    archive.retain(&policy, &[10., 10.], shape(5., 3.));
    archive.retain(&policy, &[9., 9.], shape(4., 4.));
    assert_eq!(archive.finalists.len(), 3);
    assert_eq!(archive.parent().unwrap().1, [12., 12.]);
    archive.retain(&policy, &[11., 11.], shape(10., 1.));
    assert_eq!(archive.finalists.len(), 3);
    assert_eq!(archive.parent().unwrap().1, [11., 11.]);
}

#[test]
fn joined_advantage_must_hold_on_every_release_with_an_earlier_and_later_gate() {
    let passage = |deviation, elapsed_s| Passage { counterturn_deg: 0., chord_deviation_m: Some(deviation), elapsed_s };
    let measure = |a, b| Measurement { nominal: Shape::default(), worst: Shape::default(),
        by_release: vec![vec![a; 4], vec![b; 4]] };
    let ordinary = measure(passage(1., 2.), passage(1., 2.));
    assert!(measure(passage(0.5, 3.), passage(1., 3.)).improves_join(&ordinary, 2));
    assert!(measure(passage(1., 1.), passage(1., 1.)).improves_join(&ordinary, 2));
    assert!(!measure(passage(0.5, 1.), passage(2., 1.)).improves_join(&ordinary, 2));
    assert!(!measure(passage(1., 1.), passage(1., 3.)).improves_join(&ordinary, 2));
}
