//! Continuous projectiles. Each test still uses the bone and mesh poses
//! in the native scene on this update. Do not extend the shot into the
//! future or postpone its collision until a larger segment is available.
use core::arch::x86_64::{_mm_cvtsd_f64, _mm_set_sd, _mm_sqrt_sd};

#[repr(C)]
#[derive(Default)]
pub struct Shot {
    origin: [f32; 3],
    direction: [f32; 3],
    range: f32,
    position: [f32; 3],
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Flight {
    key: u64,
    tick: u64,
    position: [f64; 3],
    origin: [f32; 3],
    direction: [f32; 3],
}

const LIMIT: usize = 512;
const _: () = assert!(size_of::<Flight>() == 64 && size_of::<Shot>() == 40);

pub(super) fn sqrt(n: f64) -> f64 {
    unsafe { _mm_cvtsd_f64(_mm_sqrt_sd(_mm_set_sd(n), _mm_set_sd(n))) }
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_flight_step(history: &mut [Flight; LIMIT], shot: &Shot, tick: u64,
                                  ms: f64, next: &mut [f32; 3]) {
    let key = shot as *const Shot as u64;
    let base = (key.wrapping_mul(0x9e3779b97f4a7c15) >> 32) as usize;
    let mut slot = 0;
    let mut oldest = u64::MAX;
    let mut pos = shot.position.map(f64::from);
    for i in 0..8 {
        let j = (base + i) & (LIMIT - 1);
        let f = &history[j];
        if f.key == key {
            slot = j;
            if tick.wrapping_sub(f.tick) == 1 && f.origin == shot.origin &&
                f.direction == shot.direction && f.position.map(|v| v as f32) == shot.position {
                pos = f.position;
            }
            break;
        }
        if f.tick < oldest {
            oldest = f.tick;
            slot = j;
        }
    }
    let dir = shot.direction.map(f64::from);
    let len = sqrt(dir[0]*dir[0] + dir[1]*dir[1] + dir[2]*dir[2]);
    if len > 0. {
        let amount = 0.3 * ms / len;
        for i in 0..3 { pos[i] += amount * dir[i]; }
    }
    // TickShoot performs the original range clamp and makes the sweep.
    history[slot] = Flight { key, tick, position: pos, origin: shot.origin, direction: shot.direction };
    *next = pos.map(|v| v as f32);
}

// A box proxy and its geometry need not begin on the same plane. Test
// the geometry again if the new segment starts inside the proxy. The
// native outside-only routine would have tested the entry face just once.
// Exclude the volume the shot was launched inside, e.g. the firing car.
#[unsafe(no_mangle)]
pub extern "C" fn mml_box_continuation(low: &[f32; 3], high: &[f32; 3], from: &[f32; 3],
        dir: &[f32; 3], origin: &[f32; 3], inverse: Option<&[f32; 16]>,
        normal: &mut [f32; 3]) -> u32 {
    let mut outside = false;
    let mut face = 3;
    let mut near = f64::NEG_INFINITY;
    for i in 0..3 {
        if !(low[i] <= from[i] && from[i] <= high[i]) { return 0; }
        let v = match inverse {
            None => origin[i] as f64,
            Some(m) => (0..3).fold(m[12+i] as f64, |a, j| a + m[j*4+i] as f64 * origin[j] as f64),
        };
        outside |= v < low[i] as f64 || v > high[i] as f64;
        if dir[i] == 0. { continue; }
        let bound = if dir[i] > 0. { low[i] } else { high[i] };
        let enter = (bound as f64 - from[i] as f64) / dir[i] as f64;
        if enter > near { near = enter; face = i; }
    }
    if !outside || face >= 3 { return 0; }
    *normal = [0.;3];
    normal[face] = if dir[face] > 0. { 1. } else { -1. };
    1
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn in_flight_positions_at_long_range_and_new_shot() {
        let mut history = [Flight::default(); LIMIT];
        let mut s = Shot { origin: [-1973.,-4.,-1984.], direction: [300.,0.,3.], ..Shot::default() };
        let mut end = [0.; 3];
        let mut tick = 0;
        for us in [16000, 6944, 4000, 1000, 500, 100] {
            s.position = s.origin;
            let mut t = 0;
            while t < 768000 {
                let step = us.min(768000-t);
                t += step;
                tick += 1;
                mml_flight_step(&mut history, &s, tick, step as f64 * 0.001, &mut end);
                s.position = end;
            }
            let x = 230.4f64 / 1.0001f64.sqrt();
            assert_eq!(end, [(-1973.+x) as f32,-4.,(-1984.+x*0.01) as f32]);
        }
    }

    #[test]
    fn box_entry_may_precede_the_mesh() {
        let low = [-1.;3];
        let high = [1.;3];
        let mut n = [0.;3];
        let from = [0.87,0.,0.];
        let d = [-0.15,0.,0.];
        let mut test = |p, o, inv| mml_box_continuation(&low, &high, &p, &d, &o, inv, &mut n);
        assert_eq!(test([1.01,0.,0.], [2.,0.,0.], None), 0);
        assert_eq!(test(from, [0.97,0.,0.], None), 0);
        assert_eq!(test(from, [2.,0.,0.], None), 1);
        let m = [0.,0.,1.,0., 0.,1.,0.,0., -1.,0.,0.,0., 10.,0.,0.,1.];
        assert_eq!(test(from, [0.,0.,9.1], Some(&m)), 0);
        assert_eq!(test(from, [0.,0.,8.], Some(&m)), 1);
        assert_eq!(n, [-1.,0.,0.]);
    }
}
