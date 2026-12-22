//! Numerically sensitive operations inside the native vehicle solver.
//! Keep the rounding residue of an accepted world position or tank level.
//! Never use a vehicle key as a pointer.
const LIMIT: usize = 1024;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Tank {
    vehicle: u64,
    tick: u64,
    exact: f64,
}

const _: () = assert!(size_of::<Tank>() == 24);

fn candidates(vehicle: u64) -> impl Iterator<Item = usize> {
    let key = (vehicle.wrapping_mul(0x9e3779b97f4a7c15) >> 32) as usize;
    (0..8).map(move |i| (key + i) & (LIMIT - 1))
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_fuel_step(tanks: &mut [Tank; LIMIT], vehicle: u64, tick: u64,
                                amount: f32, delta: f32) -> f32 {
    let mut slot = 0;
    let mut oldest = u64::MAX;
    let mut exact = amount as f64;
    for j in candidates(vehicle) {
        let t = &tanks[j];
        if t.vehicle == vehicle {
            slot = j;
            // A leaking tank also has a second consumer on this tick.
            if tick.wrapping_sub(t.tick) <= 1 && t.exact as f32 == amount {
                exact = t.exact;
            }
            break;
        }
        if t.tick < oldest {
            oldest = t.tick;
            slot = j;
        }
    }
    exact -= delta as f64;
    tanks[slot] = Tank { vehicle, tick, exact };
    exact as f32
}

// A digital actuator advances on a command for the current vehicle
// interval. The engine can send several commands for the same pedal
// in one AI pass. Count that interval once and honour a native reset.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Pedal {
    vehicle: u64,
    model: u64,
    tick: u64,
    elapsed: f64,
    cursor: f64,
    limit: f32,
    command: f32,
}
const _: () = assert!(size_of::<Pedal>() == 48);

#[unsafe(no_mangle)]
pub extern "C" fn mml_pedal_step(history: &mut [Pedal; LIMIT], vehicle: u64, model: u64,
                                 tick: u64, prior: f32, interval: f64, limit: f32, command: f32) -> f32 {
    let mut slot = 0;
    let mut oldest = u64::MAX;
    let mut elapsed = prior as f64;
    for j in candidates(vehicle) {
        let p = &mut history[j];
        if p.vehicle == vehicle && p.model == model {
            slot = j;
            if p.elapsed as f32 == prior {
                if p.tick == tick {
                    p.command = command;
                    p.limit = limit;
                    return prior;
                }
                if tick.wrapping_sub(p.tick) == 1 { elapsed = p.elapsed; }
            }
            break;
        }
        if p.tick < oldest { oldest = p.tick; slot = j; }
    }
    let cursor = elapsed;
    elapsed += interval;
    history[slot] = Pedal { vehicle, model, tick, elapsed, cursor, limit, command };
    elapsed as f32
}

// The setter publishes the end point of the digital ramp. Applying that
// level over the whole preceding interval over-brakes by half a step on
// a linear rise. Integrate the area including the saturation event, one
// native solver substep at a time. Never reinterpret an external command.
#[unsafe(no_mangle)]
pub extern "C" fn mml_pedal_mean(history: &mut [Pedal; LIMIT], vehicle: u64, model: u64,
                                 tick: u64, endpoint: f32, dt: f32) -> f32 {
    if !(endpoint > 0. && dt > 0.) { return endpoint; }
    for j in candidates(vehicle) {
        let p = &mut history[j];
        if p.vehicle != vehicle || p.model != model || tick != p.tick { continue; }
        let end = p.elapsed as f32;
        if !(p.limit > 0. && p.command > 0.) || end.min(p.limit) / p.limit * p.command != endpoint {
            return endpoint;
        }
        let begin = p.cursor;
        let limit = p.limit as f64;
        let step = (dt as f64).min(p.elapsed - begin);
        if !(step > 0. && begin >= 0. && begin < limit) { return endpoint; }
        p.cursor += step;
        let rise = step.min(limit - begin);
        let mean = ((begin + 0.5 * rise) / limit * rise + (step - rise)) / step;
        return (mean * p.command as f64) as f32;
    }
    endpoint
}

// The automatic gearbox samples speed below 1 m/s, a 2 ms reverse
// dwell, and a 0.5 m/s hold. It also compares engine and wheel speeds
// during clutch slip. A large change within one drive evaluation can
// skip a decision even if Engine subdivides Move. Resolve those changes
// inside the drive section only. The driver, audio, fuel and rest timers
// still run once, and there is no accumulator between game updates.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Drive {
    seconds: f32,
    speed: f32,
    gravity: f32,
    brake: f32,
    parking: f32,
    throttle: f32,
    idle: f32,
    inertia: f32,
    moment: f32,
    boost: f32,
    flags: u32,
    mass: f32,
    stiffness: [f32; 16],
}
const _: () = assert!(size_of::<Drive>() == 112);

#[unsafe(no_mangle)]
pub extern "C" fn mml_drive_parts(d: &Drive) -> u32 {
    let dt = d.seconds;
    let dwell = 0.002;
    if !(dt > dwell * 0.5 && dt <= 0.084 && d.speed >= 0. && d.gravity > 0.) { return 1; }
    let mut limit = dt;
    let changing = d.flags & 7 != 0;
    // The spring force computed at the end of one Move is applied by
    // the next. Bound the fractional change of a wheel deflection due
    // to the reaction acceleration: sum(k) * h^2 / mass <= 0.001.
    // Use the car's own suspension to resolve the approach to a pedal
    // event too. Otherwise the grip at that event depends on a hitch
    // that happened earlier, even at constant speed.
    let spring: f32 = d.stiffness.iter().sum();
    if d.mass > 0. && spring > 0. {
        use core::arch::x86_64::{_mm_cvtss_f32, _mm_set_ss, _mm_sqrt_ss};
        let value = 0.001 * d.mass / spring;
        let h = unsafe { _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(value))) };
        limit = limit.min(h.max(dwell * 0.5));
    }
    if d.parking > 0. || d.brake > 0. {
        // Resolve wheel speed to 1/10 of the hold threshold under 1 g.
        limit = limit.min(0.05 / d.gravity);
        if d.brake > 0.3 && d.speed < 1.0 + 2. * d.gravity * dt {
            limit = limit.min(dwell * 0.5);
        }
    }
    if changing || d.throttle > 0. && d.speed < 1. {
        // At full friction torque, resolve about 5% of idle RPS.
        let torque = d.moment * d.boost;
        if torque > 0. && d.inertia > 0. && d.idle > 0. {
            let h = d.idle * 0.05 * core::f32::consts::TAU * d.inertia / torque;
            limit = limit.min(h.max(dwell * 0.5));
        }
    }
    let ratio = dt / limit;
    let whole = ratio as u32;
    whole.saturating_add((ratio > whole as f32) as u32).clamp(1, 96)
}

// The native setter has already shaped the driver's command. Scale
// that same command with the speed now, rather than the last render.
// If the actuator reaches the centre, it switches from its return
// rate to its turning rate for the remaining part of this interval.
#[repr(C)]
#[derive(Default)]
pub struct Steering {
    seconds: f32,
    speed: f32,
    top: f32,
    slow: f32,
    fast: f32,
    return_slow: f32,
    return_fast: f32,
    angle: f32,
    command: f32,
    limit: f32,
    analog: u32,
    target: f32,
    centre: f32,
}
const _: () = assert!(size_of::<Steering>() == 52);

#[unsafe(no_mangle)]
pub extern "C" fn mml_steering(s: &mut Steering) -> u32 {
    if !(s.limit > 0. && s.top > 0. && s.speed >= 0. && s.seconds > 0. &&
         s.command.abs() <= s.limit && s.angle.is_finite()) { return 0; }
    let k = (1. - s.speed / s.top).max(0.);
    let limit = (s.slow - s.fast) * k + s.fast;
    if !(limit > 0. && limit.is_finite()) { return 0; }
    s.target = if limit == s.limit { s.command } else { (s.command / s.limit) * limit };
    s.centre = 0.;
    if s.analog == 0 && s.angle * s.target < 0. {
        let rate = (s.return_slow - s.return_fast) * k + s.return_fast;
        if rate.is_finite() && rate > 0. && s.angle.abs() < rate * s.seconds {
            let t = s.angle.abs() / rate;
            // Round towards the first representable instant at which
            // the native comparison snaps cleanly to the centre.
            s.centre = if t * rate < s.angle.abs() { t.next_up() } else { t };
            s.centre = s.centre.min(s.seconds);
        }
    }
    1
}

// A continuous native force interval ends before BodyCollision.
// Integrate its linear and angular motion using both endpoint speeds.
// Keep the end velocities for the next physical solve. The separate
// collision retry and gear hold are instantaneous engine decisions.
#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct Rates {
    linear: [f32; 3],
    angular: [f32; 3],
}
const _: () = assert!(size_of::<Rates>() == 24);

#[unsafe(no_mangle)]
pub extern "C" fn mml_drive_step(out: &mut Rates, start: &Rates, end: &Rates, dt: f32) -> f32 {
    use core::arch::x86_64::{_mm_cvtss_f32, _mm_set_ss, _mm_sqrt_ss};
    let hold = end.linear == [0.; 3];
    let mut square = 0.;
    for i in 0..3 {
        let v = if hold { 0. } else { (start.linear[i] + end.linear[i]) * 0.5 };
        out.linear[i] = v * dt;
        out.angular[i] = (start.angular[i] + end.angular[i]) * 0.5;
        square += out.linear[i] * out.linear[i];
    }
    // The native vector length returns zero for steps below 0.1 mm.
    unsafe { _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(square))) }
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Chassis {
    vehicle: u64,
    model: u64,
    tick: u64,
    before: [f64; 3],
    after: [f64; 3],
}

#[repr(C)]
#[derive(Default)]
pub struct Motion {
    vehicle: u64,
    model: u64,
    tick: u64,
    position: [f32; 3],
    pivot: [f32; 3],
    step: [f32; 3],
    retry: u32,
}

const _: () = assert!(size_of::<Chassis>() == 72 && size_of::<Motion>() == 64);

// Rounding a rotated world coordinate and then adding the opposite
// translation can consume the whole displacement. Rotate the short arm
// from the centre of mass instead. The orientation and linear step are
// precisely the ones selected by the native wheel and collision solver.
#[unsafe(no_mangle)]
pub extern "C" fn mml_chassis_step(history: &mut [Chassis; LIMIT], m: &mut Motion, matrix: &[f32; 16]) {
    let mut slot = 0;
    let mut oldest = u64::MAX;
    let mut before = m.position.map(f64::from);
    for j in candidates(m.vehicle) {
        let c = &history[j];
        if c.vehicle == m.vehicle {
            slot = j;
            if c.model == m.model && c.model != 0 && m.tick.wrapping_sub(c.tick) <= 1 {
                let prev = if m.retry != 0 && m.tick == c.tick { c.before } else { c.after };
                if prev.map(|v| v as f32) == m.position { before = prev; }
            }
            break;
        }
        if c.tick < oldest {
            oldest = c.tick;
            slot = j;
        }
    }
    let mut after = before;
    for i in 0..3 {
        let arm = m.position[i] as f64 - m.pivot[i] as f64;
        for j in 0..3 {
            let d = matrix[4*i+j] as f64 - if i == j { 1. } else { 0. };
            after[j] += arm * d;
        }
        after[i] += m.step[i] as f64;
    }
    history[slot] = Chassis { vehicle: m.vehicle, model: m.model, tick: m.tick, before, after };
    m.position = after.map(|v| v as f32);
}

unsafe extern "C" {
    fn atan2(y: f64, x: f64) -> f64;
}

// Measure the angle in the current road plane. acos(dot) loses small
// headings even for a visible turn, as the dot rounds to 1 in f32.
#[unsafe(no_mangle)]
pub extern "C" fn mml_car_turn(from: &[f32; 3], to: &[f32; 3], up: &[f32; 3]) -> f32 {
    let a = from.map(f64::from);
    let b = to.map(f64::from);
    let u = up.map(f64::from);
    let dot = |x: [f64; 3], y: [f64; 3]| x[0]*y[0]+x[1]*y[1]+x[2]*y[2];
    let cross = [a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]];
    let sin = dot(cross,u).abs();
    let cos = dot(a,b) - dot(a,u) * dot(b,u);
    if sin == 0. && cos >= 0. { return 0.; }
    unsafe { atan2(sin, cos) as f32 }
}

#[cfg(test)]
mod tests {
    use super::*;

    const ID: [f32; 16] = [1.,0.,0.,0., 0.,1.,0.,0., 0.,0.,1.,0., 0.,0.,0.,1.];

    #[test]
    fn pedal_uses_this_interval_once_and_takes_external_resets() {
        let mut h = [Pedal::default(); LIMIT];
        let mut t = 0.;
        let mut i = 0;
        for _ in 0..250 {
            for dt in [0.0001, 0.000125, 0.000275, 0.0005, 0.0015, 0.000125, 0.000375, 0.001] {
                i += 1;
                t = mml_pedal_step(&mut h, 5, 6, i, t, dt, 1., 1.);
                assert_eq!(mml_pedal_step(&mut h, 5, 6, i, t, dt, 1., 1.), t);
            }
        }
        assert_eq!(t, 1.);
        assert_eq!(mml_pedal_step(&mut h, 5, 6, i+1, 0., 0.05, 1., 1.), 0.05);
        assert_eq!(mml_pedal_step(&mut h, 5, 6, i+2, 0.05, 0.00015, 1., 1.), 0.05015);
        assert_eq!(mml_pedal_step(&mut h, 5, 6, i+2, 0., 0.00015, 1., 1.), 0.00015);
        assert_eq!(mml_pedal_step(&mut h, 5, 7, i+2, 0.00015, 0.00015, 1., 1.), 0.0003);
    }

    #[test]
    fn steering_reversal_changes_rate_at_the_centre_only() {
        let mut s = Steering { seconds: 0.05, speed: 10., top: 40., slow: 0.8, fast: 0.4,
            return_slow: 2., return_fast: 1., angle: 0.035, command: -0.2, limit: 0.8,
            ..Steering::default() };
        assert_eq!(mml_steering(&mut s), 1);
        assert!((s.target + 0.175).abs() < 1e-6);
        assert!((s.centre - 0.02).abs() < 1e-6 && s.centre * 1.75 >= s.angle);
        let long = (s.seconds - s.centre) * -0.7;
        s.seconds = 0.0005;
        for _ in 0..100 {
            assert_eq!(mml_steering(&mut s), 1);
            if s.centre > 0. {
                s.angle = -(s.seconds - s.centre) * 0.7;
            } else if s.angle > 0. {
                s.angle = (s.angle - 1.75 * s.seconds).max(0.);
            } else {
                s.angle -= 0.7 * s.seconds;
            }
        }
        assert!((s.angle - long).abs() < 1e-6);
        s.command = 0.5;
        s.seconds = 0.05;
        s.analog = 1;
        assert_eq!(mml_steering(&mut s), 1);
        assert_eq!(s.centre, 0.);
        s.command = 0.9;
        assert_eq!(mml_steering(&mut s), 0);
    }
    #[test]
    fn drive_parts_are_local_to_pending_changes() {
        let mut d = Drive { seconds: 0.05, speed: 10., gravity: 9.81, idle: 13.333, inertia: 0.3,
                            moment: 350., boost: 1., throttle: 1., ..Drive::default() };
        assert_eq!(mml_drive_parts(&d), 1);
        d.mass = 1500.;
        d.stiffness[..4].fill(65000.);
        let suspended = mml_drive_parts(&d);
        assert!(suspended > 1);
        d.mass *= 4.;
        assert!(mml_drive_parts(&d) < suspended);
        d.stiffness.fill(0.);
        d.flags = 4;
        let stiff = mml_drive_parts(&d);
        d.inertia *= 2.;
        assert!(mml_drive_parts(&d) < stiff);
        d.flags = 0;
        d.brake = 1.;
        d.throttle = 0.;
        let braking = mml_drive_parts(&d);
        assert!(braking > 1);
        d.speed = 1.15;
        assert!(mml_drive_parts(&d) > braking);
        for dt in [0.0001, 0.0005, 0.00075, 0.001, 0.00365, 0.016, 0.05, 0.083] {
            d.seconds = dt;
            d.speed = 0.99;
            let parts = mml_drive_parts(&d);
            let step = dt / parts as f32;
            if dt <= 0.001 { assert_eq!(parts, 1); }
            assert!(step > 0. && step <= 0.001001);
            assert!((parts as f64 * step as f64 - dt as f64).abs() < 1e-8);
        }
    }

    #[test]
    fn pedal_area_matches_at_2000_hz_and_over_substeps_with_saturation() {
        for (dt, frames, solves) in [(0.016, 75, 1), (0.0005, 2400, 1), (0.05, 24, 2)] {
            let mut h = [Pedal::default(); LIMIT];
            let mut prior = 0.;
            let mut area = 0.;
            for tick in 1..=frames {
                let t = mml_pedal_step(&mut h, 5, 6, tick, prior, dt, 0.9375, 0.75);
                prior = t.min(0.9375);
                let endpoint = prior / 0.9375 * 0.75;
                let sub = dt / solves as f64;
                assert_eq!(mml_pedal_mean(&mut h, 5, 6, tick, 1., sub as f32), 1.);
                for _ in 0..solves {
                    let mean = mml_pedal_mean(&mut h, 5, 6, tick, endpoint, sub as f32);
                    assert!(mean > 0. && mean <= endpoint);
                    area += mean as f64 * sub;
                }
            }
            assert!((area - 0.75 * (1.2 - 0.9375 * 0.5)).abs() < 1e-7);
        }
    }

    #[test]
    fn rolling_distance_includes_short_steps_and_constant_acceleration() {
        let mut delta = Rates::default();
        let creep = Rates { linear: [0.06, 0., -0.08], angular: [0.; 3] };
        assert!((mml_drive_step(&mut delta, &creep, &creep, 0.0001) - 0.00001).abs() < 1e-10);
        assert_eq!(mml_drive_step(&mut delta, &creep, &Rates::default(), 0.016), 0.);
        for (dt, count) in [(0.016, 125), (0.004, 500), (0.0005, 4000), (0.0001, 20000)] {
            let mut distance = 0.;
            let mut angle = 0.;
            let mut before = Rates::default();
            for i in 1..=count {
                let t = i as f32 * dt;
                let after = Rates { linear: [0., 0., 3.5*t], angular: [0., 0.2*t, 0.] };
                distance += mml_drive_step(&mut delta, &before, &after, dt) as f64;
                angle += (delta.angular[1] * dt) as f64;
                before = after;
            }
            assert!((distance - 7.).abs() < 1e-6 && (angle - 0.4).abs() < 1e-7);
        }
    }

    #[test]
    fn short_turn_uses_the_projected_direction() {
        let from = [0.,0.,1.];
        let up = [0.,1.,0.];
        for step in [0.016f32, 0.004, 0.0005, 0.0001] {
            let angle = 0.17 * step;
            let to = [angle.sin(),0.,angle.cos()];
            let r = mml_car_turn(&from, &to, &up);
            assert!((r - angle).abs() < 1e-8);
            assert!((6. * step / r - 6. / 0.17).abs() < 1e-5);
            assert_eq!(mml_car_turn(&to, &to, &up), 0.);
            assert_eq!(mml_car_turn(&to, &from, &up), r);
        }
        assert_eq!(mml_car_turn(&[0.,0.2,0.98], &from, &up), 0.);
    }

    #[test]
    fn tiny_chassis_steps_accumulate_and_contact_rolls_back() {
        let mut h = [Chassis::default(); LIMIT];
        let mut m = Motion { vehicle: 34, model: 71, position: [-1984., 7., 13.],
            step: [0.00002,0.,0.], ..Motion::default() };
        for i in 1..=2000 {
            m.tick = i;
            mml_chassis_step(&mut h, &mut m, &ID);
        }
        assert_eq!(m.position[0], -1983.96);
        let start = m.position;
        m.step = [0.2,0.3,1.];
        m.tick += 1;
        mml_chassis_step(&mut h, &mut m, &ID);
        m.retry = 1;
        m.position = start;
        m.step = [0.,0.1,0.];
        mml_chassis_step(&mut h, &mut m, &ID);
        assert_eq!(m.position, [-1983.96,7.1,13.]);
        m.tick += 1;
        m.retry = 0;
        m.position = [9.,0.,5.];
        m.pivot = [10.,0.,5.];
        m.step = [0.;3];
        let rot = [0.,0.,-1.,0., 0.,1.,0.,0., 1.,0.,0.,0., 5.,0.,15.,1.];
        mml_chassis_step(&mut h, &mut m, &rot);
        assert_eq!(m.position, [10.,0.,6.]);
    }

    #[test]
    fn idle_power_and_leak_agree_at_different_intervals() {
        for us in [16000, 6944, 4000, 1000, 500, 100] {
            let mut cars = [Tank::default(); LIMIT];
            let mut left = [60f32, 60., 60.];
            let mut elapsed = 0;
            let mut tick = 0;
            while elapsed < 8_000_000 {
                let step = us.min(8_000_000 - elapsed);
                let dt = step as f32 * 1e-6;
                tick += 1;
                elapsed += step;
                for (i, tank) in left.iter_mut().enumerate() {
                    let vehicle = 0x7ffac000 + i as u64 * 64;
                    let rate = if i == 0 { 0.00025 } else { 0.005 };
                    *tank = mml_fuel_step(&mut cars, vehicle, tick, *tank, dt * rate);
                    if i == 2 {
                        *tank = mml_fuel_step(&mut cars, vehicle, tick, *tank, dt * 0.5);
                    }
                }
            }
            assert_eq!(left, [59.998, 59.96, 55.96], "{us}");
        }
    }

    #[test]
    fn refuel_missed_tick_and_reused_slot() {
        let mut t = [Tank::default(); LIMIT];
        let half = 1.8e-6;
        let a = mml_fuel_step(&mut t, 3, 10, 60., half);
        assert_eq!(a, 60.);
        assert_eq!(mml_fuel_step(&mut t, 3, 12, a, half), 60.);
        assert!(mml_fuel_step(&mut t, 3, 13, a, half) < 60.);
        assert_eq!(mml_fuel_step(&mut t, 3, 13, 61., half), 61.);
        assert_eq!(mml_fuel_step(&mut t, 4, 13, 61., half), 61.);
        assert_eq!(mml_fuel_step(&mut t, 4, 14, 1., 0.1), 0.9);
    }
}
