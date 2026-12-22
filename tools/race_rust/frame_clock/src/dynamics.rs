//! A scene rigid body can be pushed while asleep. Keep the 80 ms
//! eligibility delay independent of how many frames have elapsed since
//! that impulse. The engine still checks support, angle and both speeds.
//!
//! In free flight, integrate the linear force and the native velocity
//! drag together. Only retain precision across matching accepted poses.

#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct History {
    actor: u64,
    model: u64,
    stamp: u64,
    pose_stamp: u64,
    position: [f64; 3],
    velocity: [f64; 3],
    remaining: u32,
    delay: u32,
}

#[repr(C)]
#[derive(Default)]
pub struct Body {
    actor: u64,
    model: u64,
    tick: u64,
    pos: [f32; 3],
    velocity: [f32; 3],
    force: [f32; 3],
    inv_mass: f32,
    drag: f32,
    seconds: f32,
}

const CAPACITY: usize = 256;
const _: () = assert!(size_of::<History>() == 88 && size_of::<Body>() == 72);

fn body(table: &mut [History; CAPACITY], actor: u64, model: u64, tick: u64) -> &mut History {
    let index = (actor.wrapping_mul(0x9e3779b97f4a7c15) >> 56) as usize;
    let mut slot = index;
    for offset in 0..8 {
        let i = (index + offset) & (CAPACITY - 1);
        if table[i].actor == actor {
            slot = i;
            break;
        }
        if table[i].stamp < table[slot].stamp {
            slot = i;
        }
    }
    let h = &mut table[slot];
    if h.actor != actor || h.model != model || tick.wrapping_sub(h.stamp) > 1 {
        *h = History {
            actor,
            model,
            ..History::default()
        };
    }
    h.stamp = tick;
    h
}

// Counting half-nanoseconds keeps the two native passes of a long
// interval exact, including an odd nanosecond. Reserve the value 5 for
// a new impulse from either native caller, even during the first 16 ms.
#[unsafe(no_mangle)]
pub extern "C" fn mml_rigid_delay(
    table: &mut [History; CAPACITY],
    actor: u64,
    model: u64,
    tick: u64,
    requested: u32,
    elapsed: u32,
) -> u32 {
    const UNIT: u32 = 32_000_000;
    let h = body(table, actor, model, tick);
    if requested != h.delay || requested == 5 {
        h.remaining = requested.min(5) * UNIT;
    }
    h.remaining = h.remaining.saturating_sub(elapsed);
    h.delay = h.remaining.div_ceil(UNIT).min(4);
    h.delay
}

// Coefficients of acceleration for the velocity and position integrals.
// The series avoids cancellation as drag approaches zero. For large
// exponents compose two adjacent equal intervals using the same drag.
fn weights(drag: f64, seconds: f64) -> (f64, f64) {
    let mut t = seconds;
    let mut n = 0;
    while drag * t > 0.125 {
        t *= 0.5;
        n += 1;
    }
    let x = -drag * t;
    let mut dv = 1.;
    let mut dx = 0.5;
    let mut term = 1.;
    for i in 2..=10 {
        term *= x / i as f64;
        dv += term;
        dx += term / (i + 1) as f64;
    }
    dv *= t;
    dx *= t * t;
    for _ in 0..n {
        let decay = 1. - drag * dv;
        dx += t * dv + decay * dx;
        dv += decay * dv;
        t *= 2.;
    }
    (dv, dx)
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_rigid_arc(table: &mut [History; CAPACITY], b: &mut Body) -> bool {
    if !(b.seconds > 0.
        && b.seconds <= 0.083
        && b.drag.is_finite()
        && b.drag >= 0.
        && b.inv_mass.is_finite()
        && b.inv_mass > 0.)
    {
        return false;
    }
    let h = body(table, b.actor, b.model, b.tick);
    let same = b.tick.wrapping_sub(h.pose_stamp) <= 1
        && (0..3)
            .all(|i| h.position[i] as f32 == b.pos[i] && h.velocity[i] as f32 == b.velocity[i]);
    let t = b.seconds as f64;
    let k = b.drag as f64;
    let (dv, dx) = weights(k, t);
    for i in 0..3 {
        let (p, v) = if same {
            (h.position[i], h.velocity[i])
        } else {
            (b.pos[i] as f64, b.velocity[i] as f64)
        };
        // CalcForces already included drag at the rounded input velocity.
        let a = b.force[i] as f64 * b.inv_mass as f64 - k * (v - b.velocity[i] as f64);
        h.position[i] = p + v * t + a * dx;
        h.velocity[i] = v + a * dv;
        b.pos[i] = h.position[i] as f32;
        b.velocity[i] = h.velocity[i] as f32;
    }
    h.pose_stamp = b.tick;
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn support_delay_restarts_and_splits() {
        let mut h = [History::default(); CAPACITY];
        for step in [100, 500, 4000, 16000] {
            let mut view = 5;
            for i in 1..=80000 / step {
                view = mml_rigid_delay(&mut h, 17, 18, i as u64, view, step * 2000);
                assert_eq!(view == 0, i == 80000 / step);
                if step == 16000 {
                    assert_eq!(view, 5 - i);
                }
            }
        }
        let mut run = |tick, count, half| mml_rigid_delay(&mut h, 9, 8, tick, count, half);
        assert_eq!(run(1, 5, 1_000_000), 4);
        assert_eq!(run(2, 5, 79_999_999), 3);
        assert_eq!(run(2, 3, 79_999_999), 1);
        assert_eq!(run(3, 1, 2), 0);
    }

    #[test]
    fn analytic_drag_at_zero_and_large_exponents() {
        for k in [0., 0.0001, 0.32, 1., 50., 300.] {
            for t in [0.0001, 0.0005, 0.016, 0.083] {
                let (v, x) = weights(k, t);
                let a = if k == 0. { t } else { -(-k * t).exp_m1() / k };
                let z = if k == 0. { t * t * 0.5 } else { (t - a) / k };
                assert!((v - a).abs() < 1e-14 && (x - z).abs() < 1e-12);
            }
        }
    }

    #[test]
    fn contact_and_relocation_end_an_airborne_arc() {
        let mut h = [History::default(); CAPACITY];
        for us in [16000, 4000, 500, 100] {
            let mut b = Body {
                actor: 71,
                model: 12,
                pos: [1990., 8., 1.],
                velocity: [0.08, 4., 0.],
                drag: 0.32,
                inv_mass: 0.25,
                seconds: us as f32 * 1.0e-6,
                ..Body::default()
            };
            for i in 1..=800000 / us {
                b.tick = i;
                b.force = [
                    -4. * b.drag * b.velocity[0],
                    -4. * (9.81 + b.drag * b.velocity[1]),
                    0.,
                ];
                assert!(mml_rigid_arc(&mut h, &mut b));
            }
            let (dv, dx) = weights(0.32, 0.8);
            assert_eq!(b.pos[0], (1990. + 0.08 * dv) as f32);
            assert!((b.pos[1] as f64 - (8. + 4. * dv - 9.81 * dx)).abs() < 0.000002);
            b.tick += 1;
            b.pos = [3., 1., 0.];
            b.velocity = [1., 0., 0.];
            b.force = [0.; 3];
            b.drag = 0.;
            assert!(mml_rigid_arc(&mut h, &mut b));
            assert_eq!(b.pos, [3. + b.seconds, 1., 0.]);
        }
    }
}
