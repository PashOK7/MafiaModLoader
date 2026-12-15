use super::*;

#[derive(Deserialize)]
pub struct CutoffRequest {
    #[serde(flatten)]
    route: ObservedTraceRequest,
    geometry: Geometry,
    nominal_m: f64,
    tolerance_m: f64,
}

#[derive(Deserialize)]
pub struct SectorLayoutRequest {
    geometry: Geometry,
    timing_gate: Gate,
    start_m: f64,
    window_m: f64,
    nominal_overlap_m: f64,
    tolerance_m: f64,
    motion: Vec<CutoffMotion>,
}

#[derive(Deserialize)]
struct CutoffMotion {
    position: [f32; 2],
    velocity: [f32; 2],
    speed: f32,
    #[serde(default)]
    road_guard: bool,
}

fn turn(a: [f64; 2], b: [f64; 2]) -> f64 {
    (a[0] * b[1] - a[1] * b[0]).atan2(a[0] * b[0] + a[1] * b[1]).abs()
}

fn course_turn(points: impl Iterator<Item = [f64; 2]>) -> Vec<f64> {
    let mut total = 0.;
    let mut last = None;
    std::iter::once(0.).chain(points.map(|heading| {
        if heading != [0., 0.] {
            if let Some(before) = last { total += turn(before, heading); }
            last = Some(heading);
        }
        total
    })).collect()
}

#[derive(Clone, Serialize)]
struct Cutoff {
    station: usize,
    at_m: f64,
    offset_m: f64,
    speed_kmh: f32,
    preview_m: f64,
    guide_turn_deg: f64,
    driven_turn_deg: f64,
    road_guard: bool,
    gate: Gate,
}

impl Cutoff {
    fn relative_to(&self, nominal: f64) -> Self {
        Self { offset_m: self.at_m - nominal, ..self.clone() }
    }

    fn turn_score(&self) -> f64 { self.guide_turn_deg + self.driven_turn_deg }

    fn quality(&self, other: &Self) -> std::cmp::Ordering {
        self.road_guard.cmp(&other.road_guard)
            .then_with(|| self.turn_score().total_cmp(&other.turn_score()))
    }

    fn priority(&self, other: &Self) -> std::cmp::Ordering {
        self.quality(other).then_with(|| self.offset_m.abs().total_cmp(&other.offset_m.abs()))
    }
}

fn surveyed_metres(ribbon: &FlyingRibbon) -> Vec<f64> {
    std::iter::once(0.).chain(ribbon.road.windows(2).scan(0., |s, pair| {
            *s += (pair[1][0] - pair[0][0]).hypot(pair[1][1] - pair[0][1]);
            Some(*s)
    })).collect()
}

fn cutoff_choices(ribbon: &FlyingRibbon, metres: &[f64], guide_turn: &[f64], trace: &[CutoffMotion],
                  from_m: f64, through_m: f64) -> Vec<Cutoff> {
    let driven_turn = course_turn(trace.iter().map(|row| row.velocity.map(f64::from)));
    let driven_metres = std::iter::once(0.).chain(trace.windows(2).scan(0., |s, pair| {
        *s += f64::from((pair[1].position[0] - pair[0].position[0]).hypot(pair[1].position[1] - pair[0].position[1]));
        Some(*s)
    })).collect::<Vec<_>>();
    let first = metres.partition_point(|&s| s < from_m);
    let last = metres.partition_point(|&s| s <= through_m);
    let mut cursor = 0;
    let mut choices = Vec::new();
    for i in first..last {
        let gate = Gate::sector(ribbon.road[i], ribbon.edges[i]);
        let Some(tick) = (cursor..trace.len().saturating_sub(1)).find_map(|j| {
            gate.crossing(trace[j].position, trace[j + 1].position).map(|_| j + 1)
        }) else { continue; };
        cursor = tick - 1;
        let control = &trace[tick];
        let s = metres[i];
        let reach = f64::from(crate::fleet::steering_preview_distance(control.speed));
        let actual_s = driven_metres[tick];
        if actual_s < reach || actual_s + reach >= *driven_metres.last().unwrap() { continue; }
        let a = driven_metres.partition_point(|&m| m < actual_s - reach);
        let b = driven_metres.partition_point(|&m| m <= actual_s + reach);
        let g0 = metres.partition_point(|&m| m < s - reach);
        let g1 = metres.partition_point(|&m| m <= s + reach).saturating_sub(1);
        if g1 <= g0 || b <= a { continue; }
        choices.push(Cutoff { station: i, at_m: s, offset_m: 0., speed_kmh: control.speed * 3.6,
            preview_m: reach, guide_turn_deg: (guide_turn[g1] - guide_turn[g0]).to_degrees(),
            driven_turn_deg: (driven_turn[b] - driven_turn[a]).to_degrees(),
            road_guard: trace[a..b].iter().any(|row| row.road_guard), gate });
    }
    choices
}

#[derive(Serialize)]
struct SectorWindow {
    number: usize,
    from_m: f64,
    through_m: f64,
    next_start_m: Option<f64>,
    overlap_m: Option<f64>,
    cutoff: Option<Cutoff>,
    nominal_witness: Option<Cutoff>,
}

#[derive(Clone, Copy)]
struct LayoutTail {
    next: Option<usize>,
    count: usize,
    turn: f64,
    shift: f64,
}

struct LayoutBounds {
    finish: f64,
    window: f64,
    step: f64,
    tolerance: f64,
}

impl LayoutBounds {
    fn next_cutoffs(&self, candidates: &[Cutoff], from: f64) -> std::ops::Range<usize> {
        let nominal = from + self.step;
        candidates.partition_point(|c| c.at_m < nominal - self.tolerance)
            ..candidates.partition_point(|c| c.at_m <= nominal + self.tolerance)
    }

    fn greedy(&self, candidates: &[Cutoff], start: f64) -> Option<Vec<usize>> {
        let mut path = Vec::new();
        let mut from = start;
        while from + self.window < self.finish {
            let nominal = from + self.step;
            let next = self.next_cutoffs(candidates, from).min_by(|&a, &b| {
                candidates[a].quality(&candidates[b]).then_with(|| {
                    (candidates[a].at_m - nominal).abs().total_cmp(&(candidates[b].at_m - nominal).abs())
                })
            })?;
            path.push(next);
            from = candidates[next].at_m;
        }
        Some(path)
    }

    fn compact(&self, candidates: &[Cutoff], start: f64, maximum: Option<&Cutoff>) -> Option<Vec<usize>> {
        let best_tail = |from: f64, tails: &[Option<LayoutTail>]| {
            if from + self.window >= self.finish {
                return Some(LayoutTail { next: None, count: 1, turn: 0., shift: 0. });
            }
            self.next_cutoffs(candidates, from).filter_map(|i| {
                let choice = &candidates[i];
                if maximum.is_some_and(|upper| choice.quality(upper).is_gt()) { return None; }
                let tail = tails[i]?;
                Some(LayoutTail { next: Some(i), count: tail.count + 1, turn: tail.turn + choice.turn_score(),
                    shift: tail.shift + (choice.at_m - from - self.step).abs() })
            }).min_by(|a, b| a.count.cmp(&b.count).then_with(|| a.turn.total_cmp(&b.turn))
                .then_with(|| a.shift.total_cmp(&b.shift)))
        };
        // All edges advance by a positive distance. Traversing the potential
        // starts backwards solves the full layout while retaining the cut quality.
        let mut tails = vec![None; candidates.len()];
        for i in (0..candidates.len()).rev() {
            tails[i] = best_tail(candidates[i].at_m, &tails);
        }
        let mut tail = best_tail(start, &tails)?;
        let mut path = Vec::with_capacity(tail.count.saturating_sub(1));
        while let Some(i) = tail.next {
            path.push(i);
            tail = tails[i]?;
        }
        Some(path)
    }
}

impl Scene {
    pub fn layout_survey_sectors(request: SectorLayoutRequest) -> SearchResult<Value> {
        let ribbon = request.geometry.ribbon()?;
        let step = request.window_m - request.nominal_overlap_m;
        if ribbon.road.len() != ribbon.edges.len() || ribbon.road.len() < 3 || !request.timing_gate.valid()
            || [request.start_m, request.window_m, request.nominal_overlap_m, request.tolerance_m]
                .into_iter().any(|value| !value.is_finite() || value < 0.)
            || request.tolerance_m >= step.min(request.nominal_overlap_m)
            || ribbon.road.iter().flatten().chain(ribbon.edges.iter().flatten()).any(|x| !x.is_finite())
            || request.motion.len() < 3 || request.motion.iter().any(|row| {
                !row.speed.is_finite() || row.speed < 0.
                    || row.position.into_iter().chain(row.velocity).any(|x| !x.is_finite())
            })
        {
            return Err("sector layout requires finite survey data, motion and a positive overlapping advance".into());
        }
        let metres = surveyed_metres(&ribbon);
        let mut crossings = ribbon.road.windows(2).enumerate().filter_map(|(i, row)| {
            let fraction = request.timing_gate.crossing_points([row[0][0], row[0][1]], [row[1][0], row[1][1]])?;
            Some(metres[i] + fraction * (metres[i + 1] - metres[i]))
        }).filter(|&distance| distance >= request.start_m);
        let timing_m = crossings.next().ok_or("survey does not cross the timing line after the entry")?;
        let finish_m = crossings.next().ok_or("survey does not reach the timing line at the end of the lap")?;
        let guide_turn = course_turn(ribbon.road.windows(2).map(|p| [p[1][0] - p[0][0], p[1][1] - p[0][1]]));
        // The reference crosses gates cut from the survey. Its positions are
        // used to locate those measurements, never as the planning guide.
        let first = (request.start_m + step - request.tolerance_m).max(timing_m);
        let candidates = cutoff_choices(&ribbon, &metres, &guide_turn, &request.motion, first, finish_m);
        let bounds = LayoutBounds { finish: finish_m, window: request.window_m, step, tolerance: request.tolerance_m };
        let greedy = bounds.greedy(&candidates, request.start_m);
        let maximum = greedy.as_ref().and_then(|path| path.iter().map(|&i| &candidates[i]).max_by(|a, b| a.quality(b)));
        let path = bounds.compact(&candidates, request.start_m, maximum)
            .ok_or("no complete layout fits the observed cutoff ranges")?;
        let mut from = request.start_m;
        let mut windows = Vec::with_capacity(path.len() + 1);
        for &i in &path {
            let through = from + request.window_m;
            let nominal = from + step;
            let selected = candidates[i].relative_to(nominal);
            let nearest = bounds.next_cutoffs(&candidates, from).map(|j| &candidates[j])
                .min_by(|a, b| (a.at_m - nominal).abs().total_cmp(&(b.at_m - nominal).abs()));
            windows.push(SectorWindow { number: windows.len() + 1, from_m: from - request.start_m,
                through_m: through - request.start_m, next_start_m: Some(selected.at_m - request.start_m),
                overlap_m: Some(through - selected.at_m), cutoff: Some(selected.clone()),
                nominal_witness: nearest.map(|c| c.relative_to(nominal)) });
            from = selected.at_m;
        }
        windows.push(SectorWindow { number: windows.len() + 1, from_m: from - request.start_m,
            through_m: finish_m - request.start_m, next_start_m: None, overlap_m: None, cutoff: None, nominal_witness: None });
        Ok(json!({"entry_survey_m": request.start_m, "timing_line_from_entry_m": timing_m - request.start_m,
            "finish_from_entry_m": finish_m - request.start_m, "timed_length_m": finish_m - timing_m,
            "window_m": request.window_m, "nominal_overlap_m": request.nominal_overlap_m,
            "cutoff_tolerance_m": request.tolerance_m, "sector_count": windows.len(), "windows": windows,
            "greedy_sector_count": greedy.map(|path| path.len() + 1), "greedy_worst_turn_deg": maximum.map(Cutoff::turn_score),
            "timing_gate": request.timing_gate, "trajectory_source": "survey", "motion_use": "cutoff_evaluation"}))
    }

    pub fn choose_joint_cutoff(&mut self, request: CutoffRequest) -> SearchResult<Value> {
        let input = request.route;
        let ribbon = request.geometry.ribbon()?;
        let range = input.entry.next_gate..input.through_gate.saturating_add(1);
        if range.is_empty() || range.end > input.gates.len() || !request.nominal_m.is_finite()
            || !request.tolerance_m.is_finite() || request.tolerance_m < 0.
            || ribbon.road.len() != ribbon.edges.len()
        {
            return Err("a rolling cutoff needs a surveyed corridor, ordered gates and finite bounds".into());
        }
        let policy = input.policy.policy(input.wheels, ribbon.road.len(), &input.shift_model, input.max_ticks)?;
        self.track = Some(policy.track.clone());
        let (_, _, release) = input.entry.prepare(self, &policy)?;
        let route = WholeRoute { gates: input.gates[range].to_vec(), split_limit: None, measure_wheel_clearance: true,
            max_ticks: input.max_ticks, shift_model: input.shift_model, plans: vec![], launches: vec![],
            trace_policy: None, initial_pedal: 0., steering_transition: 0.75, tick_brake: None };
        let run = trace_route(self, &route, &policy, &release)?;
        let trace: Vec<_> = run.trace.ok_or("the observed route produced no motion trace")?.into_iter().map(|row| CutoffMotion {
            position: row.position, velocity: row.velocity, speed: row.speed,
            road_guard: row.edge_speed > 0. || row.edge_steer != 0.,
        }).collect();
        let metres = surveyed_metres(&ribbon);
        let guide_turn = course_turn(policy.track.road.windows(2).map(|p| {
            [f64::from(p[1][0] - p[0][0]), f64::from(p[1][1] - p[0][1])]
        }));
        let mut choices: Vec<_> = cutoff_choices(&ribbon, &metres, &guide_turn, &trace,
            request.nominal_m - request.tolerance_m, request.nominal_m + request.tolerance_m)
            .into_iter().map(|candidate| candidate.relative_to(request.nominal_m)).collect();
        choices.sort_by(Cutoff::priority);
        let selected = choices.first().ok_or("no driven cutoff with a full steering preview fits the requested range")?;
        let closest = choices.iter().min_by(|a, b| a.offset_m.abs().total_cmp(&b.offset_m.abs()));
        Ok(json!({"cutoff": selected, "nominal_witness": closest, "candidates": choices.len(),
            "nominal_m": request.nominal_m, "tolerance_m": request.tolerance_m}))
    }
}

#[test]
fn straight_line_has_zero_course_turn() {
    assert_eq!(course_turn([[1., 0.], [2., 0.], [0., 0.], [1., 0.]].into_iter()), [0.; 5]);
    assert!((course_turn([[1., 0.], [0., 2.]].into_iter())[2].to_degrees() - 90.).abs() < 1e-10);
}

#[test]
fn compact_layout_uses_fewer_windows_at_equal_cut_quality() {
    let candidates: Vec<_> = [5., 9., 10., 16.].into_iter().enumerate().map(|(station, at_m)| Cutoff {
        station, at_m, offset_m: 0., speed_kmh: 50., preview_m: 8., guide_turn_deg: 1.,
        driven_turn_deg: 1., road_guard: false, gate: Gate::sector([at_m, 0., 0., -1., 0.], [-3., 3.]),
    }).collect();
    let bounds = LayoutBounds { finish: 24., window: 10., step: 7., tolerance: 2. };
    assert_eq!(bounds.greedy(&candidates, 0.), Some(vec![0, 2, 3]));
    assert_eq!(bounds.compact(&candidates, 0., Some(&candidates[0])), Some(vec![1, 3]));
}
