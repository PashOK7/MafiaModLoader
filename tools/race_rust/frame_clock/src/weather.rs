//! World weather moves in simulation time. The native renderer still
//! owns allocation, visibility, clipping, respawn and vertex generation.
use core::slice;

unsafe extern "C" {
    fn sin(x: f64) -> f64;
    fn cos(x: f64) -> f64;
    fn exp(x: f64) -> f64;
    fn log(x: f64) -> f64;
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Drop {
    corners: [f32; 12],
    position: [f32; 3],
    lower: f32,
    angle: f32,
    phase: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Track {
    exact: [f64; 3],
    sine: f64,
    cosine: f64,
    phase: u32,
    valid: u32,
    lower: f32,
    lifetime: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Interval {
    end_ms: f64,
    ns: u32,
    snow: u32,
    wind: [f32; 3],
    density: f32,
}

const _: () = assert!(size_of::<Drop>() == 72 && size_of::<Track>() == 56 && size_of::<Interval>() == 32);

// An occluded drop used to be replaced at a random point on every draw,
// consuming three native random numbers per attempt. Integrate an escape
// rate instead. Seed the lifetime once from the native drop on entry,
// without consuming a second random stream or imposing a minimum step.
fn obscured_lifetime(drop: &Drop) -> f32 {
    let mut x = drop.phase;
    for v in drop.position { x = (x ^ v.to_bits()).wrapping_mul(0x9e3779b1).rotate_left(11); }
    let u = (x as f64 + 0.5) * (1. / 4294967296.);
    (-16. * unsafe { log(u) }) as f32
}

fn update(drops: &mut [Drop], tracks: &mut [Track], clock: Interval) -> f32 {
    if clock.ns == 0 { return 0.; }
    let ms = clock.ns as f64 * 1e-6;
    let base = clock.wind.map(|w| w as f64 * ms * clock.density as f64);
    // Exact integral of a sinusoidal velocity. The phase origin and
    // amplitude reproduce 4 mm times the original sine on a 16 ms span.
    // Split phase into a per-element part and a shared time part. Avoid
    // rounding a sum of a large random seed and a small clock to float.
    let mut sx = 0.;
    let mut cx = 0.;
    let mut sz = 0.;
    let mut cz = 0.;
    if clock.snow != 0 {
        let middle = (clock.end_ms - ms * 0.5 + 8.) * 0.002;
        unsafe {
            let gain = 0.004 * sin(ms * 0.001) / sin(0.016);
            sx = -gain * sin(middle);
            cx = -gain * cos(middle);
            sz = gain * sin(middle + 1.);
            cz = gain * cos(middle + 1.);
        }
    }
    for (p, state) in drops.iter_mut().zip(tracks) {
        let fresh = state.valid == 0 || state.phase != p.phase;
        let reset = fresh || state.exact.map(|v| v as f32) != p.position;
        if reset {
            state.exact = p.position.map(f64::from);
            state.lifetime = 0.;
        }
        // An occluded drop receives the sentinel from the native sector
        // or dummy test. Keep its tested lower bound until its next retry.
        // This only limits random reinsertion. Every drop still moves and
        // the native visibility test runs on every render.
        if p.lower == 1e6 && !reset && state.lower != 1e6 {
            if state.lifetime <= 0. { state.lifetime = obscured_lifetime(p); }
            state.lifetime -= ms as f32;
            if state.lifetime > 0. { p.lower = state.lower; }
        } else {
            state.lower = p.lower;
            state.lifetime = 0.;
        }
        if fresh || state.valid != 1 + clock.snow {
            state.phase = p.phase;
            state.valid = 1 + clock.snow;
            if clock.snow != 0 {
                let angle = p.phase as f64 * 0.002;
                state.sine = unsafe { sin(angle) };
                state.cosine = unsafe { cos(angle) };
            }
        }
        state.exact[0] += base[0] + state.sine * cx + state.cosine * sx;
        state.exact[1] += base[1];
        state.exact[2] += base[2] + state.sine * cz + state.cosine * sz;
        p.position = state.exact.map(|v| v as f32);
    }
    // A native rain direction retains 84 percent after 16 ms.
    (1. - unsafe { exp(-0.010897086696548611 * ms) }) as f32
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_weather_move(drops: *mut Drop, tracks: *mut Track, count: u32,
                                           clock: &Interval) -> f32 {
    if count == 0 || drops.is_null() || tracks.is_null() { return 0.; }
    unsafe {
        update(slice::from_raw_parts_mut(drops, count as usize),
               slice::from_raw_parts_mut(tracks, count as usize), *clock)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn exact_weather_phase_and_respawn() {
        let mut p = [Drop { position: [-1973., 1., 5.], lower: -4., phase: 3_155_813_002, ..Drop::default() }];
        let mut t = [Track::default()];
        let clock = Interval { end_ms: 1_000., ns: 16_000_000, snow: 1, wind: [0.,-1.,0.], density: 0.002 };
        let angle = (p[0].phase as f64 + clock.end_ms)*0.002;
        let a = update(&mut p, &mut t, clock);
        assert!((a-0.16).abs() < 1e-6);
        assert!((t[0].exact[0]+1973.+0.004*angle.sin()).abs() < 1e-10);
        assert!((t[0].exact[2]-5.-0.004*(angle+1.).sin()).abs() < 1e-10);
        p[0].position = [0.,0.,0.];
        let short = Interval { ns: 500000, snow: 0, ..clock };
        update(&mut p, &mut t, short);
        assert_eq!(p[0].position, [0.,-0.001,0.]);
        let lifetime = obscured_lifetime(&p[0]);
        let steps = (lifetime * 2.).ceil() as i32;
        for i in 1..=steps {
            p[0].lower = 1e6;
            update(&mut p, &mut t, short);
            assert_eq!(p[0].lower == 1e6, i == steps);
        }
    }

    #[test]
    fn short_snow_rain_and_direction_steps_compose() {
        for snow in [0,1] {
            let mut reference = [0.;3];
            for us in [16000, 6944, 4000, 1000, 500, 100] {
                let mut p = [Drop { position: [-1998., 10., 4.], phase: 4_100_000_000, ..Drop::default() }];
                let mut t = [Track::default()];
                let mut i = 0;
                let mut factor = 1.;
                while i < 1_280_000 {
                    let step = us.min(1_280_000-i);
                    i += step;
                    let a = update(&mut p, &mut t, Interval { end_ms: i as f64 * 0.001, ns: step*1000,
                        snow, wind: [0.2,-1.,0.01], density: 0.002 });
                    factor *= 1. - a as f64;
                    if i == 32000 { assert!((factor - 0.84*0.84).abs() < 1e-6); }
                }
                if us == 16000 { reference = t[0].exact; }
                for j in 0..3 {
                    assert!((t[0].exact[j]-reference[j]).abs() < 1e-8, "{us} {snow} {j}");
                }
            }
        }
    }
}
