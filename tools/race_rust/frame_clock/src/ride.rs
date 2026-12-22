//! Diagnostic observer of every native vehicle solve. The dispatch path
//! only borrows a snapshot. All times are sums of the actual solver dt.
use super::sys::{MmlVehicleTelemetry, MML_TIRE_BOTTOMED, MML_TIRE_DRIVEN,
                 MML_TIRE_GROUNDED, MML_TIRE_LOCKED, MML_TIRE_SLIDE, MML_TIRE_SPIN};

#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct Row {
    at: f32, step: f32, speed: f32, yaw: f32, rpm: f32, brake: f32,
    clutch: f32, steer: f32, load: f32, vertical: f32, flags: u32,
    longitudinal: f32, gear: i32, effective: i32, commands: u32,
    locked: u32, material: [i32; 4], tire: [f32; 4], acceleration: f32,
}

#[repr(C)]
#[derive(Default)]
pub struct Ride {
    elapsed: f64,
    lost: f64,
    slip: f64,
    spin: f64,
    bottom: f64,
    moves: u32,
    invalid: u32,
    length: u32,
    high: f32,
    vertical: f32,
    last_step: f32,
    largest: Row,
    previous_step: f32,
    detail_from: f32,
    detail_to: f32,
}

const _: () = assert!(size_of::<Ride>() == 176 && size_of::<Row>() == 100);

#[unsafe(no_mangle)]
pub extern "C" fn mml_ride_sample(r: &mut Ride, rows: &mut [Row; 256], s: &MmlVehicleTelemetry, commands: u32) {
    if (s.size as usize) < size_of::<MmlVehicleTelemetry>() || s.wheel_count == 0 ||
        s.wheel_count as usize > s.wheels.len() || !s.dt.is_finite() || s.dt <= 0. {
        r.invalid += 1;
        return;
    }
    let mut load = 0_f32;
    let mut missing = false;
    let mut flags = 0;
    for w in s.wheels.iter().take(s.wheel_count as usize) {
        let f = w.contact.suspension_force;
        if !f.is_finite() || !w.length.is_finite() { r.invalid += 1; }
        if w.input_flags & MML_TIRE_GROUNDED != 0 {
            load = load.max(f);
        } else if w.input_flags & MML_TIRE_DRIVEN != 0 {
            missing = true;
        }
        flags |= w.flags;
    }
    if ![s.speed, s.rps, s.angular_velocity.y, s.velocity_after.y, s.clutch, s.steer]
        .iter().all(|v| v.is_finite()) { r.invalid += 1; return; }
    let dt = s.dt as f64;
    let y = s.velocity_after.y;
    if missing { r.lost += dt; }
    if flags & MML_TIRE_SLIDE != 0 { r.slip += dt; }
    if flags & MML_TIRE_SPIN != 0 { r.spin += dt; }
    if flags & MML_TIRE_BOTTOMED != 0 { r.bottom += dt; }
    let mut row = Row { at: r.elapsed as f32, step: s.dt, speed: s.speed, yaw: s.angular_velocity.y,
        rpm: s.rps * 60., brake: s.brake, clutch: s.clutch, steer: s.steer, load, vertical: y,
        flags: flags | ((missing as u32) << 31),
        longitudinal: s.forward.x*s.velocity.x + s.forward.y*s.velocity.y + s.forward.z*s.velocity.z,
        gear: s.gear, effective: s.effective_gear, commands, ..Row::default() };
    let detail = r.detail_to > r.detail_from;
    let in_window = !detail || row.at >= r.detail_from && row.at < r.detail_to;
    if detail && in_window {
        let a = s.forward;
        let (u, v) = (s.velocity, s.velocity_after);
        row.acceleration = ((v.x - u.x)*a.x + (v.y - u.y)*a.y + (v.z - u.z)*a.z) / s.dt;
        for (i,w) in s.wheels.iter().take(4.min(s.wheel_count as usize)).enumerate() {
            if w.flags & MML_TIRE_LOCKED != 0 { row.locked |= 1 << i; }
            row.material[i] = w.contact.material;
            let f = w.contact.tire_force;
            row.tire[i] = f.x*a.x + f.y*a.y + f.z*a.z;
        }
    }
    let n = r.length as usize;
    let transition = n > 0 && n < rows.len() && {
        let last = &rows[n-1];
        row.gear != last.gear || row.effective != last.effective || row.commands != last.commands ||
        row.locked != last.locked || row.material != last.material ||
        (row.clutch > 0.9) != (last.clutch > 0.9) ||
        (row.speed < 0.5) != (last.speed < 0.5) || (row.speed < 1.) != (last.speed < 1.)
    };
    let period = if detail { 0.00399 } else { 0.03999 };
    if in_window && n < rows.len() && (n == 0 || transition || row.at - rows[n - 1].at >= period) {
        rows[n] = row;
        r.length += 1;
    }
    if load > r.high {
        r.largest = row;
        r.high = load;
        r.previous_step = r.last_step;
    }
    // Between calls hold the duration of this solve for the next input.
    r.last_step = s.dt;
    r.vertical = r.vertical.max(y.abs());
    r.elapsed += dt;
    r.moves += 1;
}

// Optional digital-pedal test. Compare the native force input against
// the measured held time and this vehicle's own limits. The game can
// divide one command into several integrations without re-reading it.
#[repr(C)]
#[derive(Default)]
pub struct Ramp {
    tick: u64,
    elapsed: f64,
    duration: f32,
    maximum: f32,
    first_dt: f32,
    first_value: f32,
    error: f32,
    peak: f32,
    count: u32,
    presses: u32,
    reversed: u32,
    error_t: f32,
}
const _: () = assert!(size_of::<Ramp>() == 56);

#[unsafe(no_mangle)]
pub extern "C" fn mml_ride_ramp(r: &mut Ramp, tick: u64, step_ns: u64, command: f32, value: f32, reverse: u32) {
    if r.duration <= 0. || r.maximum <= 0. || tick == r.tick || step_ns == 0 { return; }
    if tick.wrapping_sub(r.tick) > 1 { r.elapsed = 0.; }
    r.tick = tick;
    // On automatic reverse the same pedal commands throttle. Count
    // these frames independently of the service brake ramp.
    if command == 1. && reverse != 0 { r.reversed += 1; }
    if command != 1. || reverse != 0 {
        r.elapsed = 0.;
        return;
    }
    if r.elapsed == 0. { r.presses += 1; }
    let dt = step_ns as f64 * 1e-9;
    r.elapsed += dt;
    let fraction = value / r.maximum;
    if r.count == 0 {
        r.first_dt = dt as f32;
        r.first_value = fraction;
    }
    let expected = (r.elapsed / r.duration as f64).min(1.) as f32;
    let error = (fraction - expected).abs();
    if error > r.error {
        r.error = error;
        r.error_t = r.elapsed as f32;
    }
    r.peak = r.peak.max(fraction);
    r.count += 1;
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn pedal_probe_counts_one_command_per_frame_and_detects_a_stale_interval() {
        let mut r = Ramp { duration: 0.2, maximum: 10000., ..Ramp::default() };
        mml_ride_ramp(&mut r, 44, 50000000, 1., 2500., 0);
        mml_ride_ramp(&mut r, 44, 50000000, 1., 2500., 0);
        mml_ride_ramp(&mut r, 45, 150000, 1., 2507.5, 0);
        assert_eq!((r.presses, r.count), (1, 2));
        assert!(r.error < 1e-6);
        mml_ride_ramp(&mut r, 46, 500000, 1., 0., 1);
        assert!(r.error < 1e-6 && r.reversed == 1);
        mml_ride_ramp(&mut r, 47, 150000, 1., 2500., 0);
        assert!(r.error > 0.249 && r.presses == 2);
    }

    #[test]
    fn report_native_substeps_and_loss_of_contact_in_seconds() {
        let mut r = Ride::default();
        let mut rows = [Row::default(); 256];
        // The SDK snapshot consists solely of numbers and vectors.
        let mut s: MmlVehicleTelemetry = unsafe { core::mem::zeroed() };
        s.size = size_of::<MmlVehicleTelemetry>() as u32;
        s.wheel_count = 1;
        s.dt = 0.0005;
        s.wheels[0].input_flags = MML_TIRE_DRIVEN;
        for _ in 0..400 { mml_ride_sample(&mut r, &mut rows, &s, 1); }
        s.wheels[0].input_flags |= MML_TIRE_GROUNDED;
        s.wheels[0].contact.suspension_force = 4200.;
        s.dt = 0.025;
        mml_ride_sample(&mut r, &mut rows, &s, 1);
        assert_eq!((r.moves, r.invalid, r.length), (401, 0, 6));
        assert_eq!(r.previous_step, 0.0005);
        assert!((r.elapsed - 0.225).abs() < 1e-6 && (r.lost - 0.2).abs() < 1e-6);
        assert_eq!((r.high, r.largest.load), (4200., 4200.));
        s.gear = -1;
        s.velocity.z = -0.3;
        s.forward.z = 1.;
        mml_ride_sample(&mut r, &mut rows, &s, 2);
        assert_eq!((r.length, rows[6].gear, rows[6].longitudinal, rows[6].commands), (7, -1, -0.3, 2));
    }
}
