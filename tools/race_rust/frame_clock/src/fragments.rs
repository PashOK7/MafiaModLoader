//! Free flight for debris, released glass and physical objects. Each native
//! collision path retains control of contact and response. A bounce or an
//! external edit ends the previous flight.

#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct History {
    frame: u64,
    tick: u64,
    position: [f64; 3],
    velocity: [f64; 3],
    written: [f32; 3],
}

#[repr(C)]
#[derive(Default)]
pub struct Fragment {
    frame: u64,
    tick: u64,
    dt: f64,
    native: f32,
    gravity: [f32; 3],
    start: [f32; 3],
    velocity: [f32; 3],
    movement: [f32; 3],
    mass: f32, // Zero when gravity is already an acceleration.
}

const CAPACITY: usize = 2048;
const _: () = assert!(size_of::<History>() == 80 && size_of::<Fragment>() == 80);

#[unsafe(no_mangle)]
pub extern "C" fn mml_fragment_step(history: &mut [History; CAPACITY], f: &mut Fragment) {
    let key = (f.frame.wrapping_mul(0x9e3779b97f4a7c15) >> 32) as usize;
    let mut slot = key & (CAPACITY - 1);
    for b in 0..8 {
        let i = (key + b) & (CAPACITY - 1);
        if history[i].frame == f.frame {
            slot = i;
            break;
        }
        if history[i].tick < history[slot].tick {
            slot = i;
        }
    }

    let h = &mut history[slot];
    // The native paths have applied gravity to the endpoint velocity.
    // Reproduce that f32 operation to detect a changed or replaced body.
    let body = f.mass > 0.;
    let scale = if body { f.dt / f.mass as f64 } else { f.dt };
    let same = h.frame == f.frame
        && (h.tick.wrapping_add(1) == f.tick || (body && h.tick == f.tick))
        && (0..3).all(|i| {
            h.written[i] == f.start[i]
                && h.velocity[i] as f32 + f.gravity[i] * f.native == f.velocity[i]
        });
    for i in 0..3 {
        let delta_v = f.gravity[i] as f64 * scale;
        let x = f.start[i] as f64;
        let v = f.velocity[i] as f64;
        let (start, end_speed) = if same {
            (h.position[i], h.velocity[i] + delta_v)
        } else {
            (x, v)
        };
        let end = start + (end_speed - 0.5 * delta_v) * f.dt;
        f.movement[i] = (end - x) as f32;
        // The game adds the rounded displacement to the previous f32.
        // At a halfway point this may differ by one ulp from end as f32.
        h.written[i] = f.start[i] + f.movement[i];
        f.velocity[i] = end_speed as f32;
        h.position[i] = end;
        h.velocity[i] = end_speed;
    }
    h.frame = f.frame;
    h.tick = f.tick;
}

#[cfg(test)]
mod tests {
    use super::*;

    fn advance(h: &mut [History; CAPACITY], f: &mut Fragment, us: u32) {
        f.tick += 1;
        f.dt = us as f64 * 1.0e-6;
        f.native = if f.mass > 0. {
            f.dt as f32 / f.mass
        } else {
            (us as f32 * 0.001) * 0.001
        };
        for i in 0..3 {
            f.velocity[i] += f.gravity[i] * f.native;
        }
        mml_fragment_step(h, f);
        for i in 0..3 {
            f.start[i] += f.movement[i];
        }
    }

    #[test]
    fn short_and_uneven_intervals_preserve_a_distant_arc() {
        let mut h = [History::default(); CAPACITY];
        for pattern in [
            &[16000][..],
            &[4000],
            &[500],
            &[100],
            &[400, 900, 2000, 600, 50000, 150, 10000, 12000, 350, 3600],
        ] {
            let mut f = Fragment {
                frame: 2,
                gravity: [0., -10., 0.],
                start: [-1985., -4., 23.],
                velocity: [0.0875, 6., 1.],
                ..Fragment::default()
            };
            let mut elapsed = 0;
            for &us in pattern.iter().cycle() {
                if elapsed >= 800000 {
                    break;
                }
                advance(&mut h, &mut f, us);
                elapsed += us;
            }
            assert_eq!(f.start[0], -1984.93);
            assert!((f.start[1] + 2.4).abs() < 0.000002);
            assert_eq!(f.start[2], 23.8);
            assert!((f.velocity[1] + 2.).abs() < 0.000002);
        }
    }

    #[test]
    fn body_substeps_apply_force_per_unit_mass_once() {
        let mut h = [History::default(); CAPACITY];
        for mass in [0.125, 1., 32., 83.5] {
            let mut f = Fragment {
                frame: 3,
                gravity: [0., -10. * mass, 0.],
                start: [2000., 12., 3.],
                velocity: [0.0625, -1., 0.],
                mass,
                ..Fragment::default()
            };
            for _ in 0..1000 {
                advance(&mut h, &mut f, 500);
                f.tick -= 1;
                advance(&mut h, &mut f, 500);
            }
            assert_eq!(f.start, [2000.0625, 6., 3.]);
            assert_eq!(f.velocity[1], -11.);
        }
    }

    #[test]
    fn bounce_and_relocation_reject_the_previous_arc() {
        let mut h = [History::default(); CAPACITY];
        let mut f = Fragment {
            frame: 17,
            start: [2000., 0., 0.],
            velocity: [0.1, -3., 0.],
            ..Fragment::default()
        };
        advance(&mut h, &mut f, 500);
        f.velocity[1] = 2.;
        advance(&mut h, &mut f, 500);
        assert_eq!(f.start[0], 2000.);
        assert!((f.start[1] + 0.0005).abs() < 1.0e-8);
        f.start = [-2000., 1., 0.];
        advance(&mut h, &mut f, 500);
        assert_eq!(f.start, [-2000., 1.001, 0.]);
    }
}
