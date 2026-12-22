//! Time-dependent quantities at the original Hf1 integration sites.
//! Positions and radii are in metres. Convert once, at the producer.
//! Cumulative timers and collision geometry have different units.
const REFERENCE: f32 = 0.016;
const SKIN: f32 = 0.01;
const RAISE: f32 = 0.005;
const AIM: f32 = 0.015;
const GRAVITY: f32 = 9.81;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Sweep {
    radii: [f32; 3],
    centers: [[f32; 3]; 3],
    direction: [f32; 3],
}

const _: () = assert!(size_of::<Sweep>() == 0x3c);

impl Sweep {
    // At rest on a plane, the sphere, the skin and the plane normal
    // define the center height. Preserve that height and the clearance
    // at a vertical wall when scaling the per-contact release velocity.
    fn shorten(&mut self, dt: f32, action: u32, local: bool, fall: f32) -> f32 {
        if !(0.0 < dt && dt < REFERENCE) { return 0.; }
        let [x, dy, z] = self.direction;
        let mut y = dy + AIM;
        if action == 1 && (x*x + y*y + z*z - 0.01).abs() < 1e-6 {
            return 0.; // standing uses a fixed 10 cm ground query
        }
        let k = dt / REFERENCE;
        if action == 3 {
            // Landing commits the endpoint of the cast on a hit. A
            // fixed 10 cm search therefore skips part of the slide when
            // a single airborne interval only travelled millimetres.
            let d2 = x*x + y*y + z*z;
            let minimum = 0.1 * k;
            if d2 > 0. && d2 < minimum * minimum {
                use core::arch::x86_64::{_mm_cvtss_f32, _mm_set_ss, _mm_sqrt_ss};
                let length = unsafe { _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(d2))) };
                let scale = minimum / length;
                self.direction[0] *= scale;
                self.direction[2] *= scale;
                y *= scale;
            }
        }
        let release = SKIN * k;
        for i in 0..3 {
            self.radii[i] += SKIN - release;
            if !local { self.centers[i][1] += RAISE * (k - 1.); }
        }
        // Ground contact restarts the falling speed on each hit. Keep its
        // normal approach speed. Do not modify a ballistic fall, a slope
        // component or vertical displacement from the animation.
        let drop = GRAVITY * dt * dt;
        let ground = action == 2 && (fall - GRAVITY * dt).abs() < 1e-6;
        self.direction[1] = y - AIM * k;
        if ground { self.direction[1] -= GRAVITY * REFERENCE * dt - drop; }
        release
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_sweep_short(s: &mut Sweep, dt: f32, action: u32, local: u32, fall: f32) -> f32 {
    s.shorten(dt, action, local != 0, fall)
}

fn matrix([w, x, y, z]: [f32; 4]) -> [f32; 16] {
    [
        1. - 2.*(y*y + z*z), 2.*(x*y - w*z), 2.*(x*z + w*y), 0.,
        2.*(x*y + w*z), 1. - 2.*(x*x + z*z), 2.*(y*z - w*x), 0.,
        2.*(x*z - w*y), 2.*(y*z + w*x), 1. - 2.*(x*x + y*y), 0.,
        0., 0., 0., 1.,
    ]
}

// The scalar component can round to one before the vector vanishes.
// Only handle the narrow unit range rejected by the native function.
// The adapter also compares the formula with a native, non-small turn.
#[unsafe(no_mangle)]
pub extern "C" fn mml_rotation(q: &[f32; 4], out: &mut [f32; 16], compare: u32) -> u32 {
    let [w, x, y, z] = *q;
    if compare == 0 {
        let v2 = x*x + y*y + z*z;
        if !(w.abs() >= 1. && w.abs() <= 1. + 2. * f32::EPSILON && v2 > 0. && v2 < 1e-6) {
            return 0;
        }
    }
    *out = matrix(*q);
    1
}

#[cfg(test)]
mod tests {
    use super::*;
    fn actor() -> Sweep {
        Sweep { radii: [0.4, 0.25, 0.35],
                centers: [[0.,0.405,0.], [0.,0.955,0.], [0.,1.405,0.]],
                direction: [0., -AIM, 0.] }
    }

    #[test]
    fn short_contacts_preserve_clearance_and_rates() {
        for us in [100, 500, 833, 1000, 2999, 4167, 6944, 8333, 12500, 15999] {
            let t = us as f32 * 1e-6;
            let mut s = actor();
            s.direction = [0., -AIM-GRAVITY*t*t, 1.5*t];
            let release = s.shorten(t, 2, false, GRAVITY*t);
            assert!((release/t - SKIN/REFERENCE).abs() < 1e-6);
            assert!((s.direction[1] + t*(AIM/REFERENCE + GRAVITY*REFERENCE)).abs() < 4e-9);
            for i in 0..3 {
                assert!((s.radii[i] + release - actor().radii[i] - SKIN).abs() < 1e-7);
                assert!((s.centers[i][1] - actor().centers[i][1] - RAISE*(t/REFERENCE-1.)).abs() < 1e-7);
            }
            assert_eq!(s.direction[2], 1.5*t);
        }
    }

    #[test]
    fn reference_step_air_and_fixed_probes() {
        let mut s = actor();
        for t in [0., 0.016, 0.083, f32::NAN] {
            assert_eq!(s.shorten(t, 2, false, 0.), 0.);
        }
        s.direction[1] -= 0.1;
        assert_eq!(s.shorten(0.0005, 1, false, 0.), 0.);
        assert_eq!(s.radii, actor().radii);
        assert!(s.shorten(0.0005, 3, true, 10.) > 0.);
        assert_eq!(s.centers, actor().centers);
        assert!((s.direction[1] + 0.1 + AIM/32.).abs() < 1e-7);
        let mut a = actor();
        a.direction[2] = 0.002;
        a.shorten(0.0005, 3, false, 1.);
        assert!((a.direction[2] - 0.1/32.).abs() < 1e-7);
        a.direction = [0., -AIM - 0.005, 0.];
        a.shorten(0.0005, 3, false, 10.);
        assert!((a.direction[1] + 0.005 + AIM/32.).abs() < 1e-7);
    }

    #[test]
    fn rounded_turn_matches_unrounded_limit() {
        let mut out = [0.; 16];
        for q in [[1., 0., 0., 0.], [0.9999, 0., 0.0001, 0.], [1., 0.1, 0., 0.],
                  [1.01, 0., 0.0001, 0.], [1., f32::NAN, 0., 0.]] {
            assert_eq!(mml_rotation(&q, &mut out, 0), 0);
        }
        for hz in [144, 500, 1000, 2000, 10000] {
            let theta = 0.02 / hz as f32;
            for k in [1., -1.] {
                assert_eq!(mml_rotation(&[k, 0., k * 0.5 * theta, 0.], &mut out, 0), 1);
                assert!((out[2] * hz as f32 - 0.02).abs() < 1e-8);
                assert_eq!(out[8], -out[2]);
                assert_eq!(out[15], 1.);
            }
        }
    }
}
