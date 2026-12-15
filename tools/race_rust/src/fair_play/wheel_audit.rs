use super::{WorldPoint, calibration::Sample};
use mml_race_kernels::line_tracking::LineTracking;
use serde::Serialize;

#[derive(Serialize)]
pub(super) struct Audit {
    source_tick: usize,
    by_tick: [Statistics; 4],
    by_station: [Statistics; 4],
    samples: Vec<WheelErrors>,
}

#[derive(Default, Serialize)]
struct Statistics {
    count: usize,
    rms_m: f64,
    peak_m: f64,
    peak_tick: Option<usize>,
}

impl Statistics {
    fn observe(&mut self, tick: usize, error: f64) {
        self.count += 1;
        self.rms_m += error * error;
        if self.peak_tick.is_none() || error > self.peak_m {
            self.peak_m = error;
            self.peak_tick = Some(tick);
        }
    }

    fn finish(&mut self) {
        if self.count > 0 { self.rms_m = (self.rms_m / self.count as f64).sqrt(); }
    }
}

#[derive(Serialize)]
struct WheelErrors {
    tick: usize,
    guide_station: f64,
    tick_error_m: [Option<f64>; 4],
    station_error_m: [Option<f64>; 4],
}

pub(super) fn compare(origin: usize, forecast: &[Sample], contacts: &[[Option<WorldPoint>; 4]],
                      tracking: &LineTracking) -> Audit {
    let mut reference: Vec<(f64, &Sample)> = Vec::new();
    for (phase, row) in tracking.forecast_stations.iter().copied().zip(forecast) {
        if reference.last().is_none_or(|last| last.0 <= phase) {
            reference.push((phase, row));
        }
    }
    let mut result = Audit { source_tick: origin, by_tick: Default::default(), by_station: Default::default(), samples: Vec::new() };
    for (i, (actual, line)) in contacts.iter().zip(tracking.samples.iter().skip(origin + 1)).enumerate() {
        let tick = origin + i + 1;
        let phase = line.guide_station;
        let index = reference.partition_point(|row| row.0 < phase);
        let error = |a: WorldPoint, b: WorldPoint| (a[0] - b[0]).hypot(a[2] - b[2]);
        let tick_error = std::array::from_fn(|wheel| {
            let predicted = forecast.get(i)?;
            let p = actual[wheel]?;
            predicted.wheel_loaded[wheel].then(|| error(p, predicted.wheel_positions[wheel]))
        });
        let station_error = std::array::from_fn(|wheel| {
            let p = actual[wheel]?;
            let &(upper_phase, upper) = reference.get(index)?;
            if upper_phase == phase {
                // A corner vertex can be the nearest point for several ticks.
                // That station does not identify a unique wheel contact.
                if reference.get(index + 1).is_some_and(|next| next.0 == phase) { return None; }
                return upper.wheel_loaded[wheel].then(|| error(p, upper.wheel_positions[wheel]));
            }
            let &(lower_phase, lower) = reference.get(index.checked_sub(1)?)?;
            if !lower.wheel_loaded[wheel] || !upper.wheel_loaded[wheel] { return None; }
            let t = (phase - lower_phase) / (upper_phase - lower_phase);
            let q = std::array::from_fn(|axis| lower.wheel_positions[wheel][axis]
                + t * (upper.wheel_positions[wheel][axis] - lower.wheel_positions[wheel][axis]));
            Some(error(p, q))
        });
        for wheel in 0..4 {
            if let Some(value) = tick_error[wheel] { result.by_tick[wheel].observe(tick, value); }
            if let Some(value) = station_error[wheel] { result.by_station[wheel].observe(tick, value); }
        }
        result.samples.push(WheelErrors { tick, guide_station: phase, tick_error_m: tick_error,
            station_error_m: station_error });
    }
    for stats in result.by_tick.iter_mut().chain(result.by_station.iter_mut()) {
        stats.finish();
    }
    result
}
