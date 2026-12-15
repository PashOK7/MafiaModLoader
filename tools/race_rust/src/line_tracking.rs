use serde::{Deserialize, Serialize};

type Point = [f64; 2];

#[derive(Deserialize)]
pub struct Request {
    pub guide: Vec<Point>,
    pub forecast: Vec<ForecastPoint>,
    pub actual: Vec<Point>,
}

#[derive(Clone, Copy, Deserialize)]
pub struct ForecastPoint {
    pub position: Point,
    pub wheel_clearance_m: [[Option<f64>; 2]; 4],
}

#[derive(Serialize)]
pub struct LineTracking {
    pub samples: Vec<TrackingSample>,
    #[serde(skip)]
    pub forecast_stations: Vec<f64>,
    pub first_exhausted_clearance_tick: Option<usize>,
    pub guide_peak: Peak,
    pub forecast_peak: Peak,
}

#[derive(Serialize)]
pub struct TrackingSample {
    pub tick: usize,
    pub guide_station: f64,
    pub actual_to_guide_m: f64,
    pub forecast_to_guide_m: Option<f64>,
    pub actual_to_forecast_m: Option<f64>,
    pub remaining_wheel_clearance_m: Option<f64>,
}

#[derive(Default, Serialize)]
pub struct Peak {
    pub tick: Option<usize>,
    pub absolute_m: f64,
}

impl Peak {
    fn observe(&mut self, tick: usize, signed_m: f64) {
        if self.tick.is_none() || signed_m.abs() > self.absolute_m {
            self.tick = Some(tick);
            self.absolute_m = signed_m.abs();
        }
    }
}

#[derive(Clone, Copy)]
struct Projection {
    phase: f64,
    lateral: f64,
    distance_squared: f64,
}

fn project(guide: &[Point], cursor: &mut usize, p: Point) -> Projection {
    let on_segment = |i: usize| {
        let [a, b] = [guide[i], guide[i + 1]];
        let [dx, dz] = [b[0] - a[0], b[1] - a[1]];
        let [x, z] = [p[0] - a[0], p[1] - a[1]];
        let length_squared = dx * dx + dz * dz;
        let t = ((x * dx + z * dz) / length_squared).clamp(0., 1.);
        Projection { phase: i as f64 + t, lateral: (x * dz - z * dx) / length_squared.sqrt(),
            distance_squared: (x - t * dx).powi(2) + (z - t * dz).powi(2) }
    };
    let mut best = on_segment(*cursor);
    // Follow consecutive segments to avoid matching a nearby return leg.
    while *cursor + 2 < guide.len() {
        let next = on_segment(*cursor + 1);
        if next.distance_squared >= best.distance_squared { break; }
        *cursor += 1;
        best = next;
    }
    if *cursor > 0 {
        let previous = on_segment(*cursor - 1);
        if previous.distance_squared < best.distance_squared { return previous; }
    }
    best
}

struct Reference {
    phase: f64,
    lateral: f64,
    clearance: [Option<f64>; 2],
}

pub fn audit(guide: &[Point], forecast: &[ForecastPoint], actual: &[Point]) -> Result<LineTracking, &'static str> {
    audit_from(guide, forecast, actual, 0)
}

pub fn audit_from(guide: &[Point], forecast: &[ForecastPoint], actual: &[Point],
                  forecast_station: usize) -> Result<LineTracking, &'static str> {
    if guide.len() < 2 || actual.is_empty() || guide.iter().chain(actual).flatten().any(|x| !x.is_finite())
        || guide.windows(2).any(|pair| pair[0] == pair[1]) || forecast.iter().any(|row| row.position.iter().any(|x| !x.is_finite()))
    {
        return Err("line tracking requires finite positions and nonzero guide segments");
    }
    let mut guide_cursor = forecast_station.min(guide.len() - 2);
    let mut reference: Vec<Reference> = Vec::new();
    let mut forecast_stations = Vec::with_capacity(forecast.len());
    for row in forecast {
        let Projection { phase, lateral, .. } = project(guide, &mut guide_cursor, row.position);
        forecast_stations.push(phase);
        if reference.last().is_some_and(|last| phase <= last.phase) { continue; }
        let clearance = std::array::from_fn(|side| {
            row.wheel_clearance_m.iter().try_fold(f64::INFINITY, |minimum, wheel| Some(minimum.min(wheel[side]?)))
        });
        reference.push(Reference { phase, lateral, clearance });
    }
    let mut result = LineTracking { samples: Vec::with_capacity(actual.len()), forecast_stations, first_exhausted_clearance_tick: None,
        guide_peak: Peak::default(), forecast_peak: Peak::default() };
    guide_cursor = 0;
    for (tick, &position) in actual.iter().enumerate() {
        let Projection { phase, lateral, .. } = project(guide, &mut guide_cursor, position);
        result.guide_peak.observe(tick, lateral);
        let index = reference.partition_point(|row| row.phase < phase);
        let matched = reference.get(index).filter(|row| row.phase == phase).map(|row| (row.lateral, row.clearance))
            .or_else(|| {
                let [a, b] = [reference.get(index.checked_sub(1)?)?, reference.get(index)?];
                let t = (phase - a.phase) / (b.phase - a.phase);
                let lateral = a.lateral + t * (b.lateral - a.lateral);
                let clearance = std::array::from_fn(|side| {
                    let [start, end] = [a.clearance[side]?, b.clearance[side]?];
                    Some(start + t * (end - start))
                });
                Some((lateral, clearance))
            });
        let actual_to_forecast = matched.map(|(forecast_lateral, _)| lateral - forecast_lateral);
        let remaining = matched.and_then(|(forecast_lateral, clearance)| {
            let error = lateral - forecast_lateral;
            Some((clearance[0]? + error).min(clearance[1]? - error))
        });
        if let Some(error) = actual_to_forecast { result.forecast_peak.observe(tick, error); }
        if remaining.is_some_and(|reserve| reserve <= 0.) { result.first_exhausted_clearance_tick.get_or_insert(tick); }
        result.samples.push(TrackingSample { tick, guide_station: phase, actual_to_guide_m: lateral,
            forecast_to_guide_m: matched.map(|(offset, _)| offset), actual_to_forecast_m: actual_to_forecast,
            remaining_wheel_clearance_m: remaining });
    }
    Ok(result)
}

#[test]
fn compares_at_the_same_station_and_reports_loss_of_wheel_reserve() {
    let guide = [[0., 0.], [4., 0.], [8., 0.], [12., 0.], [12., 1.], [0., 1.]];
    let planned = [[0., -0.5], [2., -0.5], [4., -0.5], [6., -0.5], [8., -0.5]]
        .map(|position| ForecastPoint { position, wheel_clearance_m: [[Some(0.7), Some(0.5)]; 4] });
    let positions = [[0., -0.5], [1., -0.51], [3., -1.], [10., -0.9]];
    let report = audit(&guide, &planned, &positions).unwrap();
    assert_eq!(report.forecast_stations, [0., 0.5, 1., 1.5, 2.]);
    assert_eq!(report.samples[1].guide_station, 0.25);
    assert!((report.samples[1].actual_to_forecast_m.unwrap() - 0.01).abs() < 1e-12);
    assert_eq!(report.first_exhausted_clearance_tick, Some(2));
    assert_eq!(report.samples[3].actual_to_forecast_m, None);
}
