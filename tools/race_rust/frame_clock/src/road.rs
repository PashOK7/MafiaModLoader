//! Continuous contact with native rectangular road profiles. Distances
//! use metres. A wheel may span the end of one profile and the start
//! of the next. Keep only the preceding edge for that wheel.
const SLOTS: usize = 4096;

#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct Profile {
    car: u64,
    wheel: u64,
    model: u64,
    tick: u64,
    flat: f32,
    width: f32,
    value: f32,
    height: f32,
    position: f32,
    radius: f32,
    travel: f32,
    material: i32,
}

#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct Edge {
    car: u64,
    wheel: u64,
    model: u64,
    tick: u64,
    material: i32,
    tail: f32,
    end: f32,
    limit: f32,
    boundary: f32,
}

#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct Draw {
    wheel: u64,
    state: u32,
}

const _: () = assert!(size_of::<Profile>() == 64 && size_of::<Edge>() == 56 && size_of::<Draw>() == 16);

fn slot(wheel: u64) -> usize {
    (wheel.wrapping_mul(0x9e3779b97f4a7c15) >> 52) as usize
}

// Only the test fixture uses repeatable streams. Each physical wheel
// advances independently of scene RNG and unrelated traffic.
#[unsafe(no_mangle)]
pub extern "C" fn mml_road_draw(store: &mut [Draw; SLOTS], wheel: u64, index: u32, seed: u32) -> u32 {
    let n = slot(wheel);
    let mut at = n;
    for i in 0..8 {
        let j = (n+i) & (SLOTS-1);
        if store[j].wheel == 0 || store[j].wheel == wheel { at = j; break; }
    }
    let d = &mut store[at];
    if d.wheel != wheel {
        d.wheel = wheel;
        d.state = seed.wrapping_add(index.wrapping_mul(0x9e3779b9));
    }
    d.state = d.state.wrapping_mul(214013).wrapping_add(2531011);
    (d.state >> 16) & 32767
}

fn edge<'a>(all: &'a mut [Edge; SLOTS], p: &Profile) -> &'a mut Edge {
    let n = slot(p.wheel);
    let mut at = n;
    for i in 0..8 {
        let j = (n+i) & (SLOTS-1);
        if all[j].wheel == 0 || all[j].wheel == p.wheel { at = j; break; }
        if all[j].tick < all[at].tick { at = j; }
    }
    let e = &mut all[at];
    if e.car != p.car || e.wheel != p.wheel || e.model != p.model || e.material != p.material ||
       p.tick.wrapping_sub(e.tick) > 1 {
        *e = Edge { car: p.car, wheel: p.wheel, model: p.model, material: p.material, ..Edge::default() };
    }
    e
}

fn sqrt(x: f32) -> f32 {
    use core::arch::x86_64::{_mm_cvtss_f32, _mm_set_ss, _mm_sqrt_ss};
    unsafe { _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x))) }
}

// Sagitta of the rolling circle. Evaluate in relative coordinates.
fn sag(r: f32, d: f32) -> f32 {
    if d >= r { return r; }
    let square = d*d;
    let chord = sqrt((r*r - square).max(0.));
    square / (r + chord)
}

fn raised(r: f32, h: f32, gap: f32) -> f32 {
    if h <= 0. || gap*gap >= h*(2.*r - h) { return 0.; }
    (h - sag(r, gap)).max(0.)
}

fn envelope(r: f32, h: f32, start: f32, limit: f32, x: f32) -> f32 {
    if h > 0. {
        // Above the road, either edge can lift the tyre before its
        // centre is above the feature. Retain the native flat top.
        raised(r, h, (start-x).max(x-limit).max(0.))
    } else {
        // Inside a dip the closer lip supports the tyre. No penetration
        // below the bottom even for a very wide depression.
        let inside = (x-start).min(limit-x);
        if inside <= 0. { 0. } else { -sag(r, inside).min(-h) }
    }
}

// A material change can cut a profile in two. The last wheel height
// is already in the suspension. Follow the rolling circle to the new
// grade from either side. A clipped hollow meets the grade at its lip.
fn trailing(r: f32, h: f32, x: f32) -> f32 {
    if h >= 0. { return raised(r, h, x); }
    if x <= 0. { return h; }
    let span2 = -h * (2.*r + h);
    if x*x >= span2 { return 0.; }
    -sag(r, sqrt(span2)-x)
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_road_boundary(store: &mut [Edge; SLOTS], p: &Profile, surface: f32) {
    // At e3960 the wheel acquires a sentinel. Travel already includes
    // this particular solve. Engine adds ALL of it to the sentinel at
    // e4d82. Only the part after this contact belongs to the new road.
    let limit = p.flat + p.width;
    let boundary = p.position + p.travel;
    if !(p.position == limit + 1. && limit > 0. && p.travel >= 0. && boundary.is_finite() &&
         p.radius.is_finite() && surface.abs() < p.radius) { return; }
    let e = edge(store, p);
    e.tick = p.tick;
    e.limit = limit;
    e.end = boundary;
    e.boundary = boundary;
    e.tail = surface;
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_road_point(store: &mut [Edge; SLOTS], p: &Profile, rise: &mut f32) -> f32 {
    *rise = 0.;
    let end = p.position + p.travel;
    let limit = p.flat + p.width;
    if !(p.radius > 0. && p.radius.is_finite() && p.flat >= 0. && p.width > 0. && limit.is_finite() &&
         p.height.abs() < p.radius && p.position >= 0. &&
         p.travel >= 0. && end.is_finite()) {
        return p.value;
    }
    let e = edge(store, p);
    // Engine advances the profile cursor at the end of each drive
    // evaluation. Update rolls it over only after the final evaluation.
    // Accept a continuation past the trailing edge only when the last
    // local solve put this wheel at exactly this cursor, or if it is
    // accumulating travel since a known material transition. Leave
    // GameInit and external writes to the original code.
    let follows = e.tick == p.tick && e.limit == limit && e.end >= p.position && e.end <= end;
    if p.position > limit && !follows {
        return p.value;
    }
    // Travel is cumulative within one vehicle integration. Derive
    // this solve's exact height change, even after the first substep.
    let start = if follows { e.end } else { p.position };
    if !follows && e.boundary > 0. {
        e.tail = 0.;
        e.boundary = 0.;
    }
    e.end = end;
    e.limit = limit;
    e.tick = p.tick;
    let height = |x| {
        if e.boundary > 0. { return trailing(p.radius, e.tail, x - e.boundary); }
        let z = envelope(p.radius, p.height, p.flat, limit, x);
        let tail = trailing(p.radius, e.tail, x);
        if tail > 0. { z.max(tail) } else if tail < 0. && z == 0. { tail } else { z }
    };
    let value = height(end);
    *rise = value - height(start);
    value
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_road_restart(store: &mut [Edge; SLOTS], p: &Profile) -> f32 {
    let e = edge(store, p);
    if e.tick != p.tick || p.position != e.end || p.flat + p.width != e.limit ||
       !(e.limit > 0. && e.end > e.limit) {
        e.tail = 0.;
        e.boundary = 0.;
        return 0.;
    }
    let excess = if e.boundary > 0. {
        e.end - e.boundary
    } else {
        e.tail = p.height.max(0.);
        e.end - e.limit
    };
    e.boundary = 0.;
    e.end = 0.;
    excess
}

#[repr(C)]
#[derive(Default)]
pub struct Support {
    point: [f32; 3],
    normal: [f32; 3],
    centre: [f32; 3],
    up: [f32; 3],
    velocity: [f32; 3],
    rotation: [f32; 3],
    rise: f32,
    dt: f32,
    native: f32,
}
const _: () = assert!(size_of::<Support>() == 84);

fn dot(a: [f32; 3], b: [f32; 3]) -> f32 {
    a[0]*b[0] + a[1]*b[1] + a[2]*b[2]
}

// Differentiate the contact constraint relative to the local tangent
// plane. A static surface has zero normal speed. The point at the
// bottom of the wheel moves with the rigid body, suspension and tyre
// offset. No division of a world-space rounding error or an airborne
// gap by dt. Moving surfaces and hard stops stay with the native solver.
#[unsafe(no_mangle)]
pub extern "C" fn mml_road_velocity(s: &Support) -> f32 {
    let scale = dot(s.normal, s.up);
    if !(scale > 1e-6 && s.dt > 0.) { return s.native; }
    let [x,y,z] = core::array::from_fn(|i| s.point[i] - s.centre[i]);
    let [a,b,c] = s.rotation; // the game stores minus the angular velocity
    let v = [s.velocity[0] - (b*z-c*y), s.velocity[1] - (c*x-a*z), s.velocity[2] - (a*y-b*x)];
    let closure = -dot(s.normal, v) / scale + s.rise / s.dt;
    if closure.is_finite() { closure } else { s.native }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn rolling_contact_preserves_top_bottom_and_lips() {
        for h in [-0.015_f32, 0.015] {
            let at = |x| envelope(0.4, h, 1., 2., x);
            assert_eq!(at(1.5), h);
            assert_eq!(at(0.88), 0.);
            assert_eq!(at(2.12), 0.);
            for i in 1..=2400 {
                let x = i as f32 * 0.001;
                assert!((at(x) - at(x-0.001)).abs() <= 0.00029);
            }
        }
        assert!(envelope(0.4, -0.02, 0., 0.06, 0.03) > -0.002);
    }
    #[test]
    fn crossing_between_drive_evaluations_preserves_excess_and_contact() {
        let mut table = [Edge::default(); SLOTS];
        let mut p = Profile { car: 1, model: 2, wheel: 3, tick: 40, material: 2,
            flat: 1., width: 1., height: 0.01, radius: 0.4, position: 1.99, travel: 0.02, value: 0.01 };
        let before = mml_road_point(&mut table, &p, &mut 0.);
        p.position += p.travel;
        p.travel = 0.03;
        let mut rate = 0.;
        let after = mml_road_point(&mut table, &p, &mut rate);
        assert!(after > 0. && after < before && rate == after - before);
        p.position += p.travel;
        assert!((mml_road_restart(&mut table, &p) - 0.04).abs() < 1e-6);
        p.tick += 1;
        p.position = 1e6;
        assert_eq!(mml_road_point(&mut table, &p, &mut rate), p.value);
        assert_eq!(rate, 0.);
    }
    #[test]
    fn a_new_material_starts_at_contact_even_inside_one_large_frame() {
        for surface in [0.012, -0.012] {
            let run = |groups: &[&[f32]]| {
                let mut table = [Edge::default(); SLOTS];
                let mut p = Profile { car: 1, model: 2, wheel: 3, tick: 40, material: 2,
                    flat: 1., width: 1., height: surface, radius: 0.4,
                    position: 3., travel: 0.125, value: surface };
                mml_road_boundary(&mut table, &p, surface);
                let mut total = 0.;
                for steps in groups {
                    for &step in *steps {
                        p.travel += step;
                        let mut rise = 0.;
                        let z = mml_road_point(&mut table, &p, &mut rise);
                        total += rise;
                        assert!((z - surface - total).abs() < 1e-6);
                    }
                    p.position += p.travel;
                    p.travel = 0.;
                }
                p.position = mml_road_restart(&mut table, &p);
                assert!((p.position - 0.04).abs() < 1e-6);
                p.tick += 1;
                p.flat = 1.5;
                p.height = -0.01;
                let z = mml_road_point(&mut table, &p, &mut 0.);
                assert!(z.abs() < surface.abs() && z * surface > 0.);
                assert!((z - surface - total).abs() < 1e-6);
                z
            };
            let all = run(&[&[0.04]]);
            assert!((run(&[&[0.01, 0.01], &[0.02]]) - all).abs() < 1e-6);
        }
    }
    #[test]
    fn last_edge_survives_the_native_profile_change_only() {
        let mut table = [Edge::default(); SLOTS];
        let mut p = Profile { car: 1, model: 2, wheel: 3, tick: 40, material: 2,
            flat: 1., width: 1., height: 0.01, radius: 0.4, position: 1.99, travel: 0.02, value: 0. };
        let before = mml_road_point(&mut table, &p, &mut 0.);
        assert!(before > 0.009 && before < 0.01);
        p.position += p.travel;
        p.position = mml_road_restart(&mut table, &p);
        assert!((p.position - 0.01).abs() < 1e-6);
        p.travel = 0.;
        p.tick += 1;
        p.height = -0.012;
        assert_eq!(mml_road_point(&mut table, &p, &mut 0.), before);
        p.material += 1;
        assert_eq!(mml_road_point(&mut table, &p, &mut 0.), 0.);
        p.position = 3.;
        assert_eq!(mml_road_restart(&mut table, &p), 0.);
    }
    #[test]
    fn damper_uses_velocity_on_a_plane_and_at_touchdown() {
        let mut s = Support { normal: [0.,1.,0.], up: [0.,1.,0.], point: [2.,0.,0.],
            velocity: [0., -1., 0.], rotation: [0., 0., 0.5], native: 100., ..Support::default() };
        for dt in [0.0001, 0.0005, 0.016, 0.025] {
            s.dt = dt;
            s.rise = 0.;
            assert_eq!(mml_road_velocity(&s), 2.);
            s.rise = -3. * dt;
            assert!((mml_road_velocity(&s) + 1.).abs() < 1e-6);
        }
        s.rise = 0.;
        s.rotation = [0.;3];
        s.velocity = [2., 1., 0.];
        s.normal = [-0.4472136, 0.8944272, 0.];
        assert_eq!(mml_road_velocity(&s), 0.);
        s.normal = [-1.,0.,0.];
        assert_eq!(mml_road_velocity(&s), s.native);
    }
    #[test]
    fn one_profile_integrates_identically_across_native_substeps() {
        let mut table = [Edge::default(); SLOTS];
        let mut p = Profile { car: 1, model: 2, wheel: 3, tick: 40, material: 2,
            flat: 1., width: 1., height: 0.01, radius: 0.4, position: 0.9, travel: 0., value: 0. };
        for h in [0.01, -0.01] {
            p.tick += 1;
            p.height = h;
            let mut total = 0.;
            for i in [0.07, 0.12, 0.18, 0.23] {
                p.travel = i;
                let mut rise = 0.;
                mml_road_point(&mut table, &p, &mut rise);
                total += rise;
            }
            assert!((total-h).abs() < 1e-6);
        }
    }
}
