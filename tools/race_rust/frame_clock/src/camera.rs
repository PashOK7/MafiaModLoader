//! Continuous version of the Hf1 menu camera. Each coordinate obeys the
//! same two-dimensional linear recurrence in (position - goal, velocity).
//! The original updates position before speed, so the off-diagonal terms
//! must be integrated together. Blending the speed alone changes the curve.
type Matrix = [f64; 4];
const I: Matrix = [1., 0., 0., 1.];
const STEP: f64 = 0.016 * 0.3;
const K: f64 = 0.02;
const CHANGE: Matrix = [0., STEP, -K, -K * (1. + STEP)];

fn product([a,b,c,d]: Matrix, [e,f,g,h]: Matrix) -> Matrix {
    [a*e+b*g, a*f+b*h, c*e+d*g, c*f+d*h]
}

// (I + CHANGE)^(elapsed/16 ms), via the generalized binomial series.
// ||CHANGE||_inf < 0.041. At the maximum 249 ms the omitted tail is
// below 1e-14. No per-frame approximation of a target rate or substeps.
fn transition(ns: u32) -> Matrix {
    let fraction = ns as f64 / 16_000_000.;
    let mut total = I;
    let mut term = I;
    for n in 1..=13 {
        let c = (fraction - (n - 1) as f64) / n as f64;
        if c == 0. { break; }
        term = product(term, CHANGE).map(|x| x * c);
        for i in 0..4 { total[i] += term[i]; }
    }
    total
}

#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct Menu {
    pub position: [f32; 6],
    pub velocity: [f32; 6],
    pub goal: [f32; 6],
    pub angle: f32,
    pub amplitude: f32,
}

#[repr(C)]
#[derive(Default)]
pub struct Precision {
    position: [f64; 6],
    velocity: [f64; 6],
    angle: f64,
    amplitude: f64,
}

// Re-read every field on every call. Accept external changes (e.g.
// initial camera setup or native resets) in preference to saved fractions.
fn current(x: f32, exact: f64) -> f64 {
    if x == exact as f32 { exact } else { x as f64 }
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_menu_step(menu: &mut Menu, p: &mut Precision, ns: u32) -> u32 {
    if ns == 0 || ns > 249_000_000 ||
       !menu.position.iter().chain(&menu.velocity).chain(&menu.goal)
           .all(|v| v.is_finite() && v.abs() < 1e8) ||
       !(0. ..=core::f32::consts::TAU).contains(&menu.angle) ||
       !(0. ..=1.).contains(&menu.amplitude) {
        return 0;
    }
    let [a,b,c,d] = transition(ns);
    for i in 0..6 {
        let goal = menu.goal[i] as f64;
        let x = current(menu.position[i], p.position[i]) - goal;
        let v = current(menu.velocity[i], p.velocity[i]);
        p.position[i] = goal + a*x + b*v;
        p.velocity[i] = c*x + d*v;
        menu.position[i] = p.position[i] as f32;
        menu.velocity[i] = p.velocity[i] as f32;
    }
    p.angle = current(menu.angle, p.angle) + ns as f64 * 2e-10;
    if p.angle > core::f64::consts::TAU { p.angle -= core::f64::consts::TAU; }
    p.amplitude = (current(menu.amplitude, p.amplitude) + ns as f64 * 1e-10).min(1.0);
    menu.angle = p.angle as f32;
    menu.amplitude = p.amplitude as f32;
    1
}

// Recorded camera tracks use native eased Hermite keys. Combining two
// large absolute positions in f32 can move a stationary eye by several
// ulps. Evaluate the displacement about the first key. Keep the two
// results until the aim vector has been formed in a common coordinate
// system, even when one side is a fixed key at the end of its track.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Curve {
    point: [f64; 3],
    xyz: [f32; 3],
    lens: [f32; 2],
}

const _: () = assert!(size_of::<Curve>() == 48);

#[unsafe(no_mangle)]
pub extern "C" fn mml_camera_curve(from: &[f32; 9], to: &[f32; 9], eased: f32,
                                   lens_a: Option<&[f32; 2]>, lens_b: Option<&[f32; 2]>,
                                   out: &mut Curve) {
    let s = eased as f64;
    let b = s * s * (3. - 2. * s);
    let departure = s * (1. - s) * (1. - s);
    let arrival = s * s * (s - 1.);
    for i in 0..3 {
        let a = from[i] as f64;
        out.point[i] = a + (to[i] as f64 - a) * b
            + from[i+3] as f64 * departure + to[i+6] as f64 * arrival;
        out.xyz[i] = out.point[i] as f32;
    }
    if let (Some(a), Some(z)) = (lens_a, lens_b) {
        for i in 0..2 {
            out.lens[i] = (a[i] as f64 + (z[i] as f64 - a[i] as f64) * b) as f32;
        }
    }
}

fn point(x: [f32; 3], curve: Option<&Curve>) -> [f64; 3] {
    if let Some(c) = curve {
        if c.xyz == x { return c.point; }
    }
    x.map(f64::from)
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_camera_direction(eye: &[f32; 3], target: &[f32; 3],
                                       a: Option<&Curve>, b: Option<&Curve>, delta: &mut [f32; 3]) {
    let p = point(*eye, a);
    let q = point(*target, b);
    for i in 0..3 { delta[i] = (q[i] - p[i]) as f32; }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn distant_camera_preserves_fixed_direction_and_authored_tangents() {
        let from = [-1992.5, 0., 0., 0.125, 1., 0., 0., 0., 0.];
        let to = [-1992.375, 0., 0., 0., 0., 0., 0.125, -1., 0.];
        let mut a = Curve::default();
        let mut b = Curve::default();
        let mut aim = [0.; 3];
        let mut last = from[0];
        for frame in 0..=2000 {
            let s = frame as f32 / 2000.;
            let mut start = from;
            let mut end = to;
            start[0] += 3.;
            end[0] += 3.;
            mml_camera_curve(&from, &to, s, Some(&[1., 3.]), Some(&[3., 1.]), &mut a);
            mml_camera_curve(&start, &end, s, None, None, &mut b);
            mml_camera_direction(&a.xyz, &b.xyz, Some(&a), Some(&b), &mut aim);
            assert_eq!(aim, [3., 0., 0.]);
            assert!(a.xyz[0] >= last);
            last = a.xyz[0];
            if frame == 1000 {
                assert_eq!(a.xyz, [-1992.4375, 0.25, 0.]);
                assert_eq!(a.lens, [2., 2.]);
            }
        }
        assert_eq!(a.xyz, to[..3]);
        mml_camera_direction(&a.xyz, &to[..3].try_into().unwrap(), Some(&a), Some(&b), &mut aim);
        assert_eq!(aim, [0.; 3]);
    }
    #[test]
    fn exact_original_recurrence() {
        let mut m = Menu { position: [-4.; 6], velocity: [3.; 6], goal: [12.; 6], ..Menu::default() };
        let mut p = Precision::default();
        let mut x = -4.;
        let mut v = 3.;
        for _ in 0..1000 {
            x += STEP*v;
            v = 0.98*v + 0.02*(12.-x);
            assert_eq!(mml_menu_step(&mut m, &mut p, 16_000_000), 1);
            assert!((x-p.position[0]).abs() < 1e-12 && (v-p.velocity[0]).abs() < 1e-12);
        }
    }

    #[test]
    fn partition_independent_during_flight() {
        for ns in [100_000, 500_000, 1_000_000, 4_166_667, 8_333_333, 30_000_000, 249_000_000] {
            let mut m = Menu { position: [1000.; 6], goal: [1200.; 6], angle: 6.25, ..Menu::default() };
            let mut p = Precision::default();
            let mut reference = m;
            let mut full = Precision::default();
            for second in 0..12 {
                if second == 4 { m.goal[3] = 1700.; reference.goal[3] = 1700.; }
                if second == 8 { m.position[0] = 114.; reference.position[0] = 114.; }
                let mut left = 1_000_000_000;
                while left > 0 {
                    assert_eq!(mml_menu_step(&mut m, &mut p, ns.min(left)), 1);
                    left -= ns.min(left);
                }
                for _ in 0..125 { mml_menu_step(&mut reference, &mut full, 8_000_000); }
                for i in 0..6 {
                    assert!((full.position[i]-p.position[i]).abs() < 1e-7);
                    assert!((full.velocity[i]-p.velocity[i]).abs() < 1e-7);
                }
                assert_eq!((m.angle, m.amplitude), (reference.angle, reference.amplitude));
            }
        }
        let hi = transition(249_000_000);
        let lo = product(transition(20_000_000), transition(229_000_000));
        for i in 0..4 { assert!((hi[i]-lo[i]).abs() < 1e-14); }
    }
}
