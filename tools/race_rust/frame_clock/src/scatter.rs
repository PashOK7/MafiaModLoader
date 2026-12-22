//! Evaluate the damped lean of a native scatter object. Treat the two
//! samples as displacement and momentum. Keep the native representation
//! at call boundaries so an owner change does not lose momentum.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Lean {
    direction: [f32; 3],
    previous: [f32; 3],
    force: [f32; 3],
    stiffness: f32,
}

const _: () = assert!(size_of::<Lean>() == 40);
const DAMP: f64 = 0.93f32 as f64;
const REF2: f64 = 0.016 * 0.016;

// Q advances (x, x - last) in the reference sample. For Y = Q - I,
// Y^2 = trace(Y) Y - k I. Evaluate Q^s as a I + b Y. Across the native
// stiffness range [0.25, 2.25] both eigenvalues of Y are below 0.108 in
// magnitude. Computing the scalar coefficients avoids dividing by the
// difference of the two nearly coincident roots of a soft spring.
fn weights(k: f64, s: f64) -> (f64, f64) {
    let tr = DAMP - 1. - k;
    let (mut a, mut b) = (1., 0.);
    let (mut x, mut y) = (1., 0.);
    for n in 1..=18 {
        let term = (s + 1. - n as f64) / n as f64;
        if term == 0. { break; }
        (x, y) = (-term * k * y, term * (x + tr*y));
        a += x;
        b += y;
    }
    (a, b)
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_lean_step(lean: &mut Lean, ms: f64) {
    if [lean.direction, lean.previous, lean.force].iter().all(|v| v[0] == 0. && v[2] == 0.) {
        lean.previous[1] = lean.direction[1];
        lean.direction[1] = 1.;
        lean.force[1] = -20. * lean.stiffness;
        return;
    }
    let k = 20. * lean.stiffness as f64 * REF2;
    let (a,b) = weights(k, ms / 16.);
    for i in [0,2] {
        let x = lean.direction[i] as f64;
        let spring = -lean.direction[i] * 20. * lean.stiffness;
        // A hit is an impulse, independent of how short the following
        // frame will be. Q maps (0, f/DAMP) to (f, f).
        let added = (lean.force[i] - spring) as f64 * REF2;
        let v = (x - lean.previous[i] as f64) + added / DAMP;
        let y = DAMP*v - k*x;
        let next = a*x + b*y;
        let speed = a*v + b*(y-v);
        lean.direction[i] = next as f32;
        lean.previous[i] = (next-speed) as f32;
        lean.force[i] = -lean.direction[i] * 20. * lean.stiffness;
    }
    lean.previous[1] = lean.direction[1];
    lean.direction[1] = 1.;
    lean.force[1] = -20. * lean.stiffness;
}

// The dynamic grid can report a sphere on every segment travelling
// through it. Apply a single contact on entry, including a shot starting
// inside. Keep the native force cap. Supply a unit direction so the
// impulse does not disappear on a very short segment.
#[unsafe(no_mangle)]
pub extern "C" fn mml_lean_hit(center: &[f32; 4], origin: &[f32; 3], from: &[f32; 3],
                               delta: &[f32; 3], dir: &mut [f32; 3]) -> u32 {
    let mut dist = 0.;
    let mut dot = 0.;
    let mut norm = 0.;
    for i in 0..3 {
        let x = (center[i] - from[i]) as f64;
        let d = delta[i] as f64;
        dist += x*x;
        dot += x*d;
        norm += d*d;
    }
    if norm <= 0. { return 0; }
    let radius = center[3] as f64;
    let offset = dist - radius*radius;
    if offset <= 0. {
        if origin != from { return 0; }
    } else {
        let t = (dot/norm).clamp(0.,1.);
        if offset > t*(2.*dot - t*norm) { return 0; }
    }
    let len = super::shot::sqrt(norm);
    *dir = delta.map(|v| (v as f64 / len) as f32);
    1
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn native_step_and_spring_decay() {
        for stiffness in [0.25, 1., 2.25] {
            let init = Lean { stiffness, force: [5.,0.,-2.], ..Lean::default() };
            let mut reference = init;
            mml_lean_step(&mut reference, 16.);
            assert!((reference.direction[0] - 5.*0.016*0.016).abs() < 1e-8);
            for _ in 1..64 {
                for i in [0,2] {
                    let p = reference.direction[i];
                    reference.direction[i] += (p - reference.previous[i]) * 0.93 +
                                              reference.force[i] * 0.016 * 0.016;
                    reference.previous[i] = p;
                    reference.force[i] = -reference.direction[i] * 20. * stiffness;
                }
            }
            for us in [83000, 16000, 6944, 4000, 1000, 500, 100] {
                let mut m = init;
                let mut elapsed = 0;
                while elapsed < 1024000 {
                    let next = us.min(1024000 - elapsed);
                    elapsed += next;
                    mml_lean_step(&mut m, next as f64 * 0.001);
                }
                for i in [0,2] {
                    assert!((reference.direction[i] - m.direction[i]).abs() < 3e-6,
                            "{us} {stiffness} {} {}", reference.direction[i], m.direction[i]);
                }
            }
        }
    }

    #[test]
    fn one_contact_at_all_intervals() {
        let center = [1.,0.1,0.,0.4];
        for ms in [16., 4., 1., 0.5, 0.1] {
            let mut hits = 0;
            let mut from = [0.;3];
            let delta = [0.3*ms,0.,0.];
            let mut dir = [0.;3];
            while from[0] < 2. {
                hits += mml_lean_hit(&center, &[0.;3], &from, &delta, &mut dir);
                from[0] += delta[0];
            }
            assert_eq!(hits, 1);
            assert_eq!(dir, [1.,0.,0.]);
        }
    }
}
