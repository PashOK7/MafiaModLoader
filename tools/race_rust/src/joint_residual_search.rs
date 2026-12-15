use super::*;

#[derive(Clone, Copy, Deserialize, Serialize)]
#[serde(rename_all = "snake_case")]
pub(super) enum Mode {
    Uniform,
    Residual,
}

#[derive(Clone, Copy, Deserialize, Serialize)]
pub(super) struct Sampling {
    mode: Mode,
    pub budget: usize,
    seed: usize,
}

pub(super) type Features = [f64; 11];

impl Sampling {
    pub(super) fn explore(self, count: usize) -> (Vec<usize>, Vec<usize>) {
        let mut order: Vec<_> = (0..count).collect();
        order.sort_unstable_by(|&a, &b| noise(a, self.seed).total_cmp(&noise(b, self.seed)).then(a.cmp(&b)));
        let remaining = order.split_off(self.budget.min(count).div_ceil(2));
        (order, remaining)
    }

    pub(super) fn follow_up(self, first: &[usize], mut remaining: Vec<usize>, features: &[Features],
                            costs: &[Option<f64>]) -> Vec<usize> {
        let count = self.budget.min(features.len()) - first.len();
        let mut ranked: Vec<_> = first.iter().copied().zip(costs.iter().copied()).collect();
        ranked.sort_by(|a, b| a.1.unwrap_or(f64::INFINITY).total_cmp(&b.1.unwrap_or(f64::INFINITY)));
        let legal = ranked.iter().take_while(|row| row.1.is_some()).count();
        if matches!(self.mode, Mode::Uniform) || legal == 0 {
            remaining.truncate(count);
            return remaining;
        }
        let mut selected: Vec<_> = remaining.drain(..count / 4).collect();
        let predict = |id: usize| {
            let mut near: Vec<_> = ranked.iter().enumerate().map(|(rank, &(sample, result))| {
                let distance = features[id].iter().zip(features[sample]).map(|(a, b)| (a - b).powi(2)).sum::<f64>();
                let cost = result.map_or(1.25, |_| rank as f64 / legal as f64);
                (distance, cost)
            }).collect();
            near.sort_unstable_by(|a, b| a.0.total_cmp(&b.0).then(a.1.total_cmp(&b.1)));
            let (total, weights) = near.iter().take(7).fold((0., 0.), |(total, weights), &(distance, cost)| {
                let weight = 1. / (0.02 + distance).powi(2);
                (total + weight * cost, weights + weight)
            });
            total / weights + 0.06 * near[0].0.sqrt()
        };
        let mut scored: Vec<_> = remaining.into_iter().map(|id| (predict(id), id)).collect();
        scored.sort_unstable_by(|a, b| a.0.total_cmp(&b.0).then(a.1.cmp(&b.1)));
        selected.extend(scored.into_iter().take(count - selected.len()).map(|(_, id)| id));
        selected
    }
}

pub(super) fn features(base: &Policy, candidate: &Policy, whole: Window, window: Window, metres: &[f64]) -> Features {
    let start = metres[whole.from];
    let distance = metres[whole.to] - start;
    let phase = |i| (metres[i] - start) / distance;
    let span = |from: f32, to: f32| {
        let first = from.floor() as usize;
        let last = to.ceil() as usize;
        [phase(first), phase(last)]
    };
    let mut result = [0.; 11];
    result[..2].copy_from_slice(&[phase(window.from), phase(window.to)]);
    for (j, value) in result[2..6].iter_mut().enumerate() {
        let i = whole.from + (whole.to - whole.from) * (j + 1) / 5;
        *value = f64::from(base.track.edges[i][0] - candidate.track.edges[i][0]) * 0.35;
    }
    let pedals = |edit: &RouteEdit| [edit.2, edit.3, edit.5];
    for edit in &candidate.actions {
        if edit.2 < 0. || edit.1 <= window.from as f32 || edit.0 >= window.to as f32 { continue; }
        let at = (edit.0 + edit.1) * 0.5;
        let reference = base.actions.iter().find(|row| row.0 <= at && at < row.1 && row.2 >= 0.)
            .map_or([1., 0., 0.], pedals);
        let changes = std::array::from_fn::<_, 3, _>(|j| f64::from(pedals(edit)[j] - reference[j]));
        if changes.iter().all(|change| change.abs() < 1e-6) { continue; }
        let bounds = span(edit.0.max(window.from as f32), edit.1.min(window.to as f32));
        result[6] = if result[7] == 0. { bounds[0] } else { result[6].min(bounds[0]) };
        result[7] = result[7].max(bounds[1]);
        for (j, delta) in changes.into_iter().zip([1.5, 1.5, 6.]).map(|(n, weight)| n * weight).enumerate() {
            if delta.abs() > result[8 + j].abs() { result[8 + j] = delta; }
        }
    }
    result
}

#[test]
fn residual_sampling_uses_the_same_probe_and_budget_without_duplicates() {
    let a = Sampling { mode: Mode::Uniform, budget: 8, seed: 1 };
    let b = Sampling { mode: Mode::Residual, ..a };
    let (first, rest) = a.explore(40);
    assert_eq!((first.clone(), rest.clone()), b.explore(40));
    let mut features = vec![[0.; 11]; 40];
    for &i in &first[1..] { features[i][0] = 2.; }
    for &i in &rest[..5] { features[i][0] = 2.; }
    let costs = [Some(1.), None, None, None];
    let uniform = a.follow_up(&first, rest.clone(), &features, &costs);
    let mut chosen = b.follow_up(&first, rest, &features, &costs);
    assert_eq!(chosen.len(), uniform.len());
    assert!(chosen.iter().any(|&id| features[id][0] == 0.));
    chosen.extend(first);
    chosen.sort_unstable();
    chosen.dedup();
    assert_eq!(chosen.len(), a.budget);
}
