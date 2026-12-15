//! Paired proposal benchmark. Geometry, controls and full rollout scoring share the joint search.
use super::*;
use crate::cuda_road::tensor::Decoder;
use serde_json::{Value, json};

const ROUNDS: usize = 3;
const POPULATION: usize = 96;
const SCALE: f64 = 0.65;

#[path = "joint_continuation_bench.rs"]
mod continuation;

type Tile = [[f32; 16]; 16];
type Latent<const N: usize> = [[[f32; 16]; N]; 2];

fn basis(problem: &Problem<'_>, breaks: &[f64; KNOTS + 1], trace: &[RouteTrace]) -> [Tile; 2] {
    let mut weights = [[0.; 16]; 16];
    let mut brake = [[0.; 16]; 16];
    for k in 0..KNOTS {
        let before = k.saturating_sub(1);
        let after = (k + 1).min(KNOTS - 1);
        weights[k][k] += 0.5;
        weights[before][k] += 0.25;
        weights[after][k] += 0.25;
        weights[k + KNOTS][k + KNOTS] = 0.5;
        weights[before + KNOTS][k + KNOTS] += 0.125;
        weights[after + KNOTS][k + KNOTS] += 0.125;
        brake[k][k] += 0.5;
        brake[before][k] += 0.125;
        brake[after][k] += 0.125;
        let middle = (breaks[k] + breaks[k + 1]) * 0.5;
        let station = problem.metres.partition_point(|&s| s < middle) as f32;
        if let Some(sample) = trace.iter().find(|row| row.command_phase >= station) {
            weights[15][k + KNOTS] = -0.25 * sample.brake_command.clamp(0., 1.);
            brake[15][k] = 0.25 * sample.brake_command.clamp(0., 1.);
        }
    }
    for (column, row) in (12..16).zip([12, 13, 14, 14]) {
        weights[row][column] = if column < 14 { 1. } else { 0.75 };
    }
    weights[12][14] = 0.25;
    weights[13][15] = 0.25;
    [weights, brake]
}

struct ProposalDecoder<const N: usize> {
    tiles: [Decoder<N>; 2],
}

impl<const N: usize> ProposalDecoder<N> {
    fn load(image: &Path, weights: &[Tile; 2]) -> SearchResult<Self> {
        Ok(Self { tiles: [Decoder::load(image, &weights[0])?, Decoder::load(image, &weights[1])?] })
    }

    fn update_weights(&mut self, weights: &[Tile; 2]) -> SearchResult<()> {
        for (tile, weights) in self.tiles.iter_mut().zip(weights) { tile.update_weights(weights)?; }
        Ok(())
    }

    fn decode(&self, sequence: usize, tensor: bool) -> SearchResult<(Latent<N>, [f64; 2])> {
        let input = |page: usize| std::array::from_fn(|i| std::array::from_fn(|j| {
            if j == 15 { 1. } else { noise(sequence + i, page * 16 + j) as f32 }
        }));
        let (guide, guide_time) = self.tiles[0].decode(&input(0), tensor)?;
        let (brake, brake_time) = self.tiles[1].decode(&input(1), tensor)?;
        let rows = [guide, brake];
        if rows.iter().flatten().flatten().any(|v| !v.is_finite()) { return Err("nonfinite GPU proposal".into()); }
        Ok((rows, std::array::from_fn(|i| guide_time[i] + brake_time[i])))
    }
}

fn perturbation(row: [f32; 16], brake: [f32; 16], id: usize, tick_origin: usize) -> Perturbation {
    let value = |i: usize| f64::from(row[i].clamp(-1., 1.));
    let knots = std::array::from_fn(|k| {
        let slope_change = (value(k.saturating_sub(1)) + value((k + 1).min(KNOTS - 1))) * 0.5 - value(k);
        Knot {
            offset: value(k) * SCALE,
            steer: (slope_change.clamp(-1., 1.) * 0.16 * SCALE) as f32,
            pedal: (value(k + KNOTS) * 0.66 * SCALE) as f32,
            brake: brake[k].clamp(-1., 1.),
            onset: 0.17 + 0.15 * value(12),
            release: 0.78 + 0.17 * value(13),
        }
    });
    Perturbation { knots, demand: [0.68 + 0.30 * value(14), 0.74 + 0.24 * value(15)],
        sequence: id, scale: SCALE, tick_origin, linked_span: false, probe: None }
}

fn decoded_error(fp32: &Latent<POPULATION>, tensor: &Latent<POPULATION>) -> f32 {
    fp32.iter().flatten().flatten().zip(tensor.iter().flatten().flatten())
        .map(|(a, b)| (a - b).abs()).fold(0., f32::max)
}

fn straight_motion(problem: &Problem<'_>, track: &Track, trace: &[RouteTrace]) -> Vec<Value> {
    problem.straights.iter().filter_map(|&[a, b]| {
        let low = problem.metres[a] + 5.;
        let high = problem.metres[b] - 5.;
        let begin = problem.metres.partition_point(|&s| s < low) as f32;
        let end = problem.metres.partition_point(|&s| s <= high).saturating_sub(1) as f32;
        let ([x, z, ..], [bx, bz, ..]) = (track.road[a], track.road[b]);
        let (dx, dz) = (bx - x, bz - z);
        let length = dx.hypot(dz);
        if length == 0. || !trace.last().is_some_and(|last| last.phase > end) {
            return None;
        }
        let (mut lo, mut hi, mut sign, mut reversals, mut samples) = (f32::INFINITY, f32::NEG_INFINITY, 0, 0, 0);
        for row in trace.iter().filter(|row| row.phase >= begin && row.phase <= end) {
            let [px, pz] = row.position;
            let error = ((px - x) * dz - (pz - z) * dx) / length;
            lo = lo.min(error);
            hi = hi.max(error);
            samples += 1;
            if row.steer_command.abs() > 0.02 {
                let next_sign = if row.steer_command > 0. { 1 } else { -1 };
                reversals += usize::from(sign != 0 && sign != next_sign);
                sign = next_sign;
            }
        }
        (samples > 1).then(|| json!({"stations": [a, b], "samples": samples,
            "lateral_span_m": hi - lo, "steering_reversals": reversals}))
    }).collect()
}

fn winner(
    scene: &Scene, fixture: &Fixture<'_>, policy: &Policy, score: Score, work: &mut Work,
) -> SearchResult<Value> {
    let result = replay(scene, &fixture.route, policy, fixture.release, fixture.start, true, work)?;
    let time = result.time_s.map(|time| time - result.start_crossing_s.unwrap_or(0.));
    let trace = result.trace.as_deref().unwrap_or_default();
    let legal = time.is_some_and(|t| (t - score.time).abs() <= 0.1)
        && result.first_off_asphalt.is_none() && result.gates_crossed == fixture.route.gates.len()
        && (fixture.start.is_none() || result.start_crossing_s.is_some());
    let minimum = result.wheel_minimum_m.map(|values| values.into_iter().fold(f32::INFINITY, f32::min));
    Ok(json!({
        "cuda_s": score.time, "cpu_s": time, "verified": legal, "gates": result.gates_crossed,
        "first_off_asphalt": result.first_off_asphalt, "control_intervals": policy.actions.len(),
        "exit_kmh": trace.last().map(|row| row.speed * 3.6), "start_kmh": fixture.start.map(|_| score.entry * 3.6),
        "exit_xz": score.exit_xz, "peak_sideslip_deg": result.peak_sideslip_deg,
        "min_wheel_clearance_m": minimum, "straight_motion": straight_motion(&fixture.problem, &policy.track, trace),
    }))
}

struct Fixture<'a> {
    problem: Problem<'a>,
    route: WholeRoute,
    start: Option<usize>,
    release: &'a RouteRelease,
    window: Window,
}

impl Scene {
    pub fn benchmark_standing_proposals(&self, encoded: &[u8], request: ColdRoute,
        images: (&Path, &Path), gates: [usize; 2], reuse: bool) -> SearchResult<Value>
    {
        let (ribbon, route, releases) = standing_inputs(self, request)?;
        let release = releases.first().ok_or("missing standing release")?;
        self.benchmark_proposals(encoded, ribbon, route, None, release, images, gates, reuse)
    }

    pub fn benchmark_flying_proposals(&self, encoded: &[u8], ribbon: FlyingRibbon, route: WholeRoute,
        start: usize, images: (&Path, &Path), gates: [usize; 2], reuse: bool) -> SearchResult<Value>
    {
        if ribbon.incumbent_offsets.is_some() || route.plans.iter().any(|plan| !plan.is_empty()) || !self.asphalt_only {
            return Err("proposal comparison requires a raw survey and standing release".into());
        }
        let release = RouteRelease { rng: self.state().roughness.rng, state: None, initial_pedal: 0., driver: None };
        self.benchmark_proposals(encoded, ribbon, route, Some(start), &release, images, gates, reuse)
    }

    fn benchmark_proposals(&self, encoded: &[u8], ribbon: FlyingRibbon, mut route: WholeRoute,
        start: Option<usize>, release: &RouteRelease, images: (&Path, &Path), [edit, end]: [usize; 2], reuse: bool,
    ) -> SearchResult<Value> {
        if edit == 0 || edit >= end || end > route.gates.len() || start.is_some_and(|gate| edit <= gate + 1) {
            return Err("choose an edit gate and a later evaluation gate after timing starts".into());
        }
        let stations = gate_stations(&ribbon.road, &route.gates[..end])?;
        let to = stations[edit - 1];
        if to < 12 { return Err("proposal window is too short".into()); }
        route.gates.truncate(end);
        route.split_limit = None;
        route.measure_wheel_clearance = true;
        let problem = Problem::new(self, &ribbon, &route, false)?;
        let request = serde_json::to_vec(&json!({
            "geometry": {"road": ribbon.road, "wheels": ribbon.wheels},
            "gates": route.gates, "shift_model": route.shift_model, "max_ticks": route.max_ticks,
            "wheel_streams": [release.rng], "finish_index": ribbon.road.len() - 1,
        }))?;
        let mut gpu = ColdGpu::open_bytes(encoded, &request, images.0, true)?;
        gpu.set_flying_materials(self.road_material_mask.unwrap_or(1 << 1))?;
        gpu.set_flying_steering(self.adaptive_steering.then_some(self.adaptive_steering_from), self.preview_tracking)?;
        let fixture = Fixture { problem, route, start, release, window: Window { from: 0, to, gates: end } };
        if reuse { fixture.compare_continuations(self, &mut gpu, images.1, &stations) }
        else { fixture.compare(self, &mut gpu, images.1, edit) }
    }
}

impl Fixture<'_> {
    fn compare(&self, scene: &Scene, gpu: &mut ColdGpu, image: &Path, edit: usize) -> SearchResult<Value> {
        let Self { problem, route, start, release, window } = self;
        let mut common = Work::default();
        let seeds = problem.seeds();
        let ranked = rank(&screen(gpu, &seeds, &route.gates, *start, &mut common)?, false);
        let (parent_id, parent_score) = ranked.first().map_or((0, None), |&(id, score)| (id, Some(score)));
        let parent = &seeds[parent_id];
        let reference = replay(scene, route, parent, release, *start, true, &mut common)?;
        let trace = reference.trace.as_deref().ok_or("missing feedback trace")?;
        let breaks = problem.control_breaks(&parent.track, *window);
        let decoder = ProposalDecoder::<POPULATION>::load(image, &basis(problem, &breaks, trace))?;
        let names = ["current", "fp32_basis", "tensor_basis"];
        let mut reports = Vec::new();
        for round in 0..ROUNDS {
            let first_id = round * POPULATION;
            let mut rows = [[[[0.; 16]; POPULATION]; 2]; 2];
            let mut methods = Vec::new();
            for mode in (0..names.len()).map(|i| (i + round) % names.len()) {
                let clock = Instant::now();
                let mut decode_s = [0.; 2];
                if mode != 0 {
                    let (decoded, timing) = decoder.decode(first_id, mode == 2)?;
                    rows[mode - 1] = decoded;
                    decode_s = timing;
                }
                let policies: Vec<_> = (0..POPULATION).map(|i| {
                    let id = first_id + i;
                    if mode == 0 {
                        problem.propose(parent, trace, *window, &breaks, id, SCALE)
                    } else {
                        let [guide, brake] = &rows[mode - 1];
                        problem.apply_perturbation(parent, trace, *window, &breaks, perturbation(guide[i], brake[i], id, 0))
                    }
                }).collect();
                if policies.iter().any(|p| !valid_route_edits(&p.actions, (problem.ribbon.road.len() - 1) as f32,
                    route.shift_model.gear_count, route.max_ticks))
                {
                    return Err("invalid policy would violate the matched rollout budget".into());
                }
                let generation_s = clock.elapsed().as_secs_f64();
                let mut work = Work::default();
                let scores = screen(gpu, &policies, &route.gates, *start, &mut work)?;
                let batch_s = clock.elapsed().as_secs_f64();
                let ranked = rank(&scores, false);
                let improve = |score: Score| parent_score.is_none_or(|parent| score.time < parent.time);
                let improved = ranked.iter().filter(|(_, score)| improve(*score)).count();
                let leading = ranked.first().map(|&(i, score)| -> SearchResult<Value> {
                    let mut record = winner(scene, self, &policies[i], score, &mut work)?;
                    record["id"] = json!(first_id + i);
                    Ok(record)
                }).transpose()?;
                let verified_improvement = improved > 0 && leading.as_ref().is_some_and(|v| v["verified"] == true);
                methods.push(json!({
                    "method": names[mode], "legal": ranked.len(), "improved": improved,
                    "first_improvement_visible_s": (improved > 0).then_some(batch_s),
                    "verified_improvement_s": verified_improvement.then(|| clock.elapsed().as_secs_f64()),
                    "winner": leading, "generation_s": generation_s, "decode_transfer_inclusive_s": decode_s[0],
                    "decode_kernel_sync_s": decode_s[1], "complete_batch_s": batch_s, "work": work,
                }));
            }
            reports.push(json!({"round": round, "methods": methods, "maximum_decode_difference": decoded_error(&rows[0], &rows[1])}));
        }
        Ok(json!({
            "edit_gate": edit, "evaluate_gate": window.gates, "edit_end_station": window.to,
            "distance_m": problem.metres[window.to], "straight_spans": problem.straights,
            "parent_id": parent_id, "parent_cuda_s": parent_score.map(|x| x.time),
            "parent_first_off_asphalt": reference.first_off_asphalt, "parent_gates": reference.gates_crossed,
            "parent_work": common, "rounds": reports,
        }))
    }
}

#[test]
fn decoding_keeps_all_knots_in_the_existing_legal_parameter_ranges() {
    for row in [[-1.0001; 16], [1.0001; 16]] {
        let proposal = perturbation(row, [1.01; 16], 95, 10);
        for knot in proposal.knots {
            assert!(knot.offset.abs() <= SCALE && knot.steer.abs() <= (0.16 * SCALE) as f32);
            assert!(knot.pedal.abs() <= (0.66 * SCALE) as f32 && knot.onset < knot.release);
            assert_eq!(knot.brake, 1.);
        }
        assert!(proposal.demand.into_iter().all(|d| d > 0. && d <= 1.));
        assert_eq!((proposal.sequence, proposal.tick_origin), (95, 10));
    }
}
