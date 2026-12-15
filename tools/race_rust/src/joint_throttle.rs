use super::joint_pairs::{Entry, Geometry, observed_route, trace_route};
use super::joint_validation::SavedPolicy;
use super::*;
use serde_json::{Value, json};

const MIN_INTERRUPTION_TICKS: usize = 15;
const MAX_GAP_TICKS: usize = 5;
const MIN_GAIN_S: f64 = 0.016;

#[derive(Deserialize)]
pub struct ThrottleRequest {
    geometry: Geometry,
    gates: Vec<Gate>,
    shift_model: crate::fleet::ShiftModel,
    max_ticks: usize,
    base: SavedPolicy,
    first_tick: u32,
    // Phase, accelerator and service brake, in native tick order.
    samples: Vec<[f32; 3]>,
    entries: Vec<Entry>,
    #[serde(default = "default_approach_m")]
    approach_m: [f64; 2],
}

fn default_approach_m() -> [f64; 2] { [18., 55.] }

pub(super) fn pedal_interruptions(samples: &[[f32; 3]]) -> Vec<std::ops::RangeInclusive<usize>> {
    let mut episodes = Vec::new();
    let mut lost = samples.iter().enumerate()
        .filter_map(|(i, &[_, gas, brake])| (gas < 0.95 || brake > 0.05).then_some(i)).peekable();
    while let Some(first) = lost.next() {
        let (mut last, mut count) = (first, 1);
        while lost.peek().is_some_and(|&next| next - last <= MAX_GAP_TICKS + 1) {
            last = lost.next().unwrap();
            count += 1;
        }
        if count >= MIN_INTERRUPTION_TICKS && samples[last][0] > samples[first][0] {
            episodes.push(first..=last);
        }
    }
    episodes
}

pub(super) struct PoweredPolicy {
    pub(super) policy: Policy,
    span: [f32; 2],
}

fn powered_spans([from, to]: [f32; 2], [begin, end]: [f32; 2]) -> Vec<[f32; 2]> {
    let mut spans = Vec::new();
    for span in [[from, to], [from, end], [begin, to], [begin, end]] {
        if !spans.contains(&span) { spans.push(span); }
    }
    spans
}

pub(super) fn full_throttle_candidates(problem: &Problem<'_>, base: &Policy, window: Window, [begin, end]: [f32; 2],
                                       scoring_finish: usize) -> Vec<PoweredPolicy> {
    let knots = problem.control_breaks(&base.track, window);
    let cluster_count = KNOTS - 2;
    let to = (window.to.min(scoring_finish) as f32).max(end);
    let spans = powered_spans([window.from as f32, to], [begin, end]);
    let mut field = Vec::new();
    for (sample, &demand) in SEED_DEMANDS[2..].iter().enumerate() {
        for geometry in 0..4 {
            let id = (1 + geometry * CONTROL_PROFILES) * cluster_count + sample;
            let change = Perturbation { demand, ..Problem::sample_perturbation(id, 0.48, true, None) };
            let guide = problem.apply_perturbation(base, &[], window, &knots, change);
            let changed = |range: std::ops::Range<usize>| range.into_iter()
                .any(|i| guide.track.road[i][..2] != base.track.road[i][..2]);
            if changed(window.from..begin.ceil() as usize) && changed(end.ceil() as usize..window.to) {
                for &span in &spans {
                    // This command owns both pedals throughout the powered interval.
                    let full_throttle = RouteEdit(span[0], span[1], 1., 0., false, 0., 0., 0., None, None);
                    let actions = overlay_route(&guide.actions, &[full_throttle]);
                    field.push(PoweredPolicy { policy: Policy { track: guide.track.clone(), actions }, span });
                }
            }
        }
    }
    field
}

#[derive(Default, Serialize)]
struct PedalUse {
    span_crossed: bool,
    ticks: usize,
    full_ticks: usize,
    peak_brake: f32,
    brake_s: f64,
}

impl PedalUse {
    fn measure(row: &RouteEvaluation, [begin, end]: [f32; 2]) -> Self {
        let trace = row.trace.as_deref().unwrap_or_default();
        let span_crossed = trace.first().is_some_and(|row| row.command_phase <= begin)
            && trace.last().is_some_and(|row| row.phase >= end);
        let mut use_ = Self { span_crossed, ..Self::default() };
        for sample in trace.iter().filter(|row| (begin..end).contains(&row.command_phase)) {
            use_.ticks += 1;
            use_.full_ticks += usize::from(sample.gas_command == 1. && sample.brake_command == 0.);
            use_.peak_brake = use_.peak_brake.max(sample.brake_command);
            if sample.brake_command > 0. { use_.brake_s += STEP; }
        }
        use_
    }

    fn is_full_throttle(&self) -> bool {
        self.span_crossed && self.ticks > 0 && self.full_ticks == self.ticks
    }
}

fn gains(old: [Option<f64>; 2], new: [Option<f64>; 2]) -> bool {
    old.into_iter().zip(new).all(|(a, b)| a.zip(b).is_some_and(|(a, b)| a - b >= MIN_GAIN_S))
}

struct MatchedEntry {
    exit: std::ops::Range<usize>,
    full: WholeRoute,
    packed: Value,
    driver: PreviewMemory,
    release: RouteRelease,
}

impl MatchedEntry {
    fn new(scene: &Scene, base: &Policy, route: &WholeRoute, entry: &Entry, after: usize) -> SearchResult<Self> {
        let (packed, driver, release) = entry.prepare(scene, base)?;
        let exit = entry.next_gate..after;
        let full = WholeRoute { split_limit: Some(SplitLimit { gate: exit.len(), max_s: 1., enforce: false }),
            ..observed_route(route, entry.next_gate..route.gates.len()) };
        Ok(Self { exit, full, packed, driver, release })
    }

    fn replay(&self, scene: &Scene, policy: &Policy) -> SearchResult<RouteEvaluation> {
        trace_route(scene, &self.full, policy, &self.release)
    }
}

fn screen(gpu: &mut ColdGpu, entries: &[MatchedEntry; 2], route: &WholeRoute,
                base: &Policy, candidates: &[&Policy], deadlines: [Option<usize>; 2])
    -> SearchResult<(Vec<[Option<f64>; 2]>, ScreenTiming)> {
    let actions = vec![PreviewAction::default(); candidates.len()];
    let mut local = vec![[None; 2]; candidates.len()];
    let mut timing = ScreenTiming::default();
    for (index, entry) in entries.iter().enumerate() {
        let (scores, _, measured) = gpu.screen_observed_profiles((&base.track.road, &base.track.edges),
            candidates.iter().map(|p| (p.track.road.as_slice(), p.track.edges.as_slice(), p.actions.as_slice())),
            &entry.packed, entry.driver, &actions, Some(entry.exit.clone()), route.steering_transition, false, deadlines[index])?;
        timing.add(&measured);
        for (result, score) in local.iter_mut().zip(scores) {
            let value = score.outcome;
            result[index] = (value.off_asphalt == 0 && value.gates as usize == entry.exit.len()
                && value.time_s.is_finite() && value.time_s >= 0.).then_some(f64::from(value.time_s));
        }
    }
    Ok((local, timing))
}

impl Scene {
    pub fn discover_joint_throttle(&mut self, encoded: &[u8], request: ThrottleRequest, image: &Path) -> SearchResult<Value> {
        let [near, far] = request.approach_m;
        if request.entries.len() < 2 || !(1..=12_000).contains(&request.max_ticks)
            || request.samples.len() > request.max_ticks || request.gates.len() < 2
            || request.first_tick.checked_add(request.samples.len() as u32).is_none()
            || !((0. ..=far).contains(&near) && near > 0. && far.is_finite() && near < far)
            || request.entries.iter().any(|entry| entry.next_gate >= request.gates.len() || !entry.driver.phase.is_finite())
        {
            return Err("throttle discovery needs native moving observations and a valid horizon".into());
        }
        let ribbon = request.geometry.ribbon()?;
        let stop = ribbon.road.len().saturating_sub(1);
        if request.samples.iter().any(|&[phase, gas, brake]| !(0. ..=stop as f32).contains(&phase)
            || !(0. ..=1.).contains(&gas) || !(0. ..=1.).contains(&brake)) {
            return Err("invalid pedal telemetry".into());
        }
        let stations = gate_stations(&ribbon.road, &request.gates)?;
        let wheels = ribbon.wheels.map(|row| row.map(|n| n as f32));
        let base = request.base.policy(wheels, ribbon.road.len(), &request.shift_model, request.max_ticks)?;
        self.track = Some(base.track.clone());
        let route = WholeRoute { gates: request.gates, split_limit: None, measure_wheel_clearance: true,
            max_ticks: request.max_ticks, shift_model: request.shift_model, plans: vec![], launches: vec![],
            trace_policy: None, initial_pedal: 0., steering_transition: 0.75, tick_brake: None };
        let problem = Problem::new(self, &ribbon, &route, true)?;
        if problem.control_mode != ControlMode::Independent { return Err("throttle discovery requires independent controls".into()); }
        let settings = serde_json::to_vec(&json!({"geometry": {"road": ribbon.road, "wheels": ribbon.wheels},
            "gates": route.gates, "shift_model": route.shift_model, "max_ticks": route.max_ticks,
            "wheel_streams": [request.entries[0].prepare(self, &base)?.2.rng], "finish_index": stop}))?;
        let mut gpu = ColdGpu::open_bytes(encoded, &settings, image, true)?;
        let mut episodes = Vec::new();
        let mut policies = Vec::new();
        for interruption in pedal_interruptions(&request.samples) {
            let interval @ [begin, end] = [request.samples[*interruption.start()][0], request.samples[*interruption.end()][0]];
            let start_tick = request.first_tick + *interruption.start() as u32;
            let mut receipt = json!({"phase": interval, "ticks": [start_tick, request.first_tick + *interruption.end() as u32]});
            let begin_m = problem.metres[begin as usize];
            let end_m = problem.metres[end.ceil() as usize];
            let mut entries: Vec<_> = request.entries.iter().filter(|entry| {
                let phase = entry.driver.phase.ceil() as usize;
                phase < begin as usize && entry.tick < start_tick && (near..=far).contains(&(begin_m - problem.metres[phase]))
            }).collect();
            entries.sort_by_key(|entry| entry.tick);
            let chosen = entries.first().zip(entries.last()).filter(|(a, b)| a.tick + 5 <= b.tick);
            let Some((first, last)) = chosen else {
                receipt["skip"] = json!("insufficient matched moving entries");
                episodes.push(receipt);
                continue;
            };
            let from = last.driver.phase.ceil() as usize;
            let needed = problem.metres.partition_point(|&m| m < end_m + 30.).min(stop);
            let window = linked_windows(&stations, stop).filter(|window| window.from <= from && window.to >= needed)
                .min_by_key(|window| window.to).map_or(Window { from, to: needed, gates: stations.len() },
                    |window| Window { from, ..window });
            let exit = stations.partition_point(|&station| station < window.to);
            let after = (exit + 2).min(stations.len());
            if first.next_gate >= after || last.next_gate >= after || window.to <= end.ceil() as usize + 1 {
                receipt["skip"] = json!("insufficient measured route beyond interruption");
                episodes.push(receipt);
                continue;
            }
            receipt["window"] = json!([window.from, window.to]);
            receipt["through_gate"] = json!(after - 1);
            receipt["moving_entries"] = json!([first.tick, last.tick]);
            let field = full_throttle_candidates(&problem, &base, window, interval, stations[stations.len() - 1]);
            if field.is_empty() {
                receipt["skip"] = json!("no regenerated guide covers both approach and exit");
                episodes.push(receipt);
                continue;
            }
            let entries = [MatchedEntry::new(self, &base, &route, first, after)?,
                MatchedEntry::new(self, &base, &route, last, after)?];
            let (scores, baseline_timing) = screen(&mut gpu, &entries, &route, &base, &[&base], [None; 2])?;
            let cuda_base = scores[0];
            receipt["cuda_base_s"] = json!(cuda_base);
            receipt["cuda_base_timing"] = json!(baseline_timing);
            if cuda_base.contains(&None) {
                receipt["skip"] = json!("CUDA baseline does not reach the linked exit on both inputs");
                episodes.push(receipt);
                continue;
            }
            // A candidate completing after the baseline's crossing tick cannot improve the exit time.
            let deadlines = cuda_base.map(|time| time.map(|s| ((s / STEP).ceil() as usize).clamp(1, route.max_ticks)));
            receipt["cuda_deadline_ticks"] = json!(deadlines);
            let candidates: Vec<_> = field.iter().map(|candidate| &candidate.policy).collect();
            let (local, timing) = screen(&mut gpu, &entries, &route, &base, &candidates, deadlines)?;
            receipt["cuda_local_s"] = json!(local);
            receipt["cuda_timing"] = json!(timing);
            receipt["powered_spans"] = json!(field.iter().map(|candidate| candidate.span).collect::<Vec<_>>());
            let mut rust_base = None;
            let mut checks = Vec::new();
            for (id, (PoweredPolicy { policy, span }, times)) in field.iter().zip(local).enumerate() {
                if !gains(cuda_base, times) { continue; }
                let baseline = match rust_base {
                    Some(times) => times,
                    None => {
                        let times = |entry: &MatchedEntry| -> SearchResult<_> {
                            let baseline = entry.replay(self, &base)?;
                            Ok([baseline.split_time_s, baseline.time_s])
                        };
                        let baseline = [times(&entries[0])?, times(&entries[1])?];
                        rust_base = Some(baseline);
                        receipt["rust_base_s"] = json!(baseline);
                        baseline
                    }
                };
                let mut passes = true;
                let mut rows = Vec::new();
                for (entry, old) in entries.iter().zip(baseline) {
                    let full = entry.replay(self, policy)?;
                    let pedals = PedalUse::measure(&full, *span);
                    let times = [full.split_time_s, full.time_s];
                    passes &= pedals.is_full_throttle() && gains(old, times);
                    rows.push(json!({"seconds": times, "pedals": pedals, "off_asphalt": full.first_off_asphalt}));
                }
                checks.push(json!({"id": id, "powered_span": span, "rust": rows, "accepted": passes}));
                if passes {
                    policies.push(json!({"id": format!("throttle-{start_tick}-{id}"), "phase": interval,
                        "powered_span": span, "window": [window.from, window.to], "road": policy.track.road,
                        "edges": policy.track.edges, "actions": policy.actions}));
                }
            }
            receipt["checks"] = json!(checks);
            episodes.push(receipt);
        }
        Ok(json!({"approach_m": request.approach_m, "episodes": episodes, "policies": policies}))
    }
}

#[test]
fn short_shifts_do_not_mask_sustained_lifting_or_braking() {
    let samples: Vec<_> = (0..100).map(|i| [i as f32, if (0..5).contains(&i) || (16..36).contains(&i) { 0.5 } else { 1. },
        if (55..64).contains(&i) || (67..76).contains(&i) { 0.2 } else { 0. }]).collect();
    assert_eq!(pedal_interruptions(&samples), [16..=35, 55..=75]);
}

#[test]
fn full_throttle_requires_every_tick_through_the_interruption() {
    assert!(!PedalUse::default().is_full_throttle());
    assert!(!PedalUse { ticks: 64, full_ticks: 64, ..Default::default() }.is_full_throttle());
    assert!(!PedalUse { span_crossed: true, ticks: 64, full_ticks: 63, ..Default::default() }.is_full_throttle());
    assert!(PedalUse { span_crossed: true, ticks: 64, full_ticks: 64, ..Default::default() }.is_full_throttle());
}

#[test]
fn powered_fields_cover_the_linked_window_and_both_asymmetric_extensions() {
    assert_eq!(powered_spans([2., 12.], [4., 7.]), [[2., 12.], [2., 7.], [4., 12.], [4., 7.]]);
    assert_eq!(powered_spans([2., 7.], [4., 7.]), [[2., 7.], [4., 7.]]);
}
