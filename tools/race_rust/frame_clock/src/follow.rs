//! Native following cameras. Preserve the 16 ms recurrence for a
//! stationary target AND the lag when that target moves at constant
//! speed. Interpolate the forcing term inside the elapsed interval.
//! Nothing here delays input, simulation or display.
unsafe extern "C" {
    fn exp(x: f64) -> f64;
    fn log(x: f64) -> f64;
}

#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct History {
    last: [f64; 3],
    input: [f64; 3],
    actor: u64,
    tick: u64,
    mode: u32,
    channel: u32,
}

#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct Sample {
    actor: u64,
    tick: u64,
    mode: u32,
    channel: u32,
    old: [f32; 3],
    input: [f32; 3],
    seconds: f32,
    filter: f32,
    speed: f32,
    stability: f32,
    changed: u32,
    height: f32,
}
const _: () = assert!(size_of::<History>() == 72 && size_of::<Sample>() == 72);

const WALK_POSITION: u32 = 0;
const WALK_DIRECTION: u32 = 1;
const WALK_DISTANCE: u32 = 2;
const CAR_POSITION: u32 = 3;
const CAR_DIRECTION: u32 = 4;
const CAR_PITCH: u32 = 5;
const CABIN: u32 = 6;

// At the reference interval T, old += a * (target - old). For
// constant velocity v its steady lag is T*(1-a)/a times v. Carry
// that error with retention (1-a)^(dt/T). The result is a weighted
// correction for the remaining error and one for the input delta.
fn weights(a: f64, t: f64) -> (f64, f64) {
    if a <= 0. { return (0., 0.); }
    if a >= 1. { return (1., 0.); }
    if t == 1. { return (a, 0.); }
    if a < 1e-5 {
        // Avoid subtracting nearly equal numbers twice near rest.
        let second = (1.-t) * a * 0.5;
        let third = second * (2.-t) * a / 3.;
        return (a * t * (1. + second + third), second * (1. + (1.-2.*t)*a/3.));
    }
    let gain = 1. - unsafe { exp(log(1. - a) * t) };
    (gain, 1. - gain - (gain / t) * ((1. - a) / a))
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_camera_follow(h: &mut History, s: &Sample, out: &mut [f32; 3]) -> u32 {
    if !(s.seconds > 0. && s.seconds <= 0.25 && s.speed.is_finite() &&
         s.stability.is_finite() && s.filter.is_finite() && s.channel <= CABIN) ||
       s.input.iter().chain(&s.old).any(|x| !x.is_finite()) { return 0; }
    let mut input = s.input.map(f64::from);
    if s.channel == CAR_POSITION {
        if !s.height.is_finite() { return 0; }
        input = [-input[0], s.height as f64 * 10. - input[1], -input[2]];
    }
    let active = h.actor == s.actor && h.tick.checked_add(1) == Some(s.tick) &&
                 h.mode == s.mode && h.channel == s.channel && s.changed == 0;
    let rate = s.filter as f64;
    let a = match s.channel {
        WALK_POSITION | WALK_DIRECTION | CAR_POSITION => 0.64 * rate,
        WALK_DISTANCE => rate,
        CAR_DIRECTION | CAR_PITCH => {
            let v = s.speed as f64 / 15.;
            let stability = (s.stability as f64).clamp(0., 1.);
            let f = if s.changed != 0 { 1. } else { (0.64 * rate * v*v * stability).clamp(0., 1.) };
            if s.channel == CAR_PITCH {
                // In the native height equation stability multiplies
                // the entire sum, including the previous height.
                let a = (1. - stability) + stability*f;
                if a > 0. { input[0] *= stability * f / a; }
                a
            } else { f }
        }
        CABIN => 0.1,
        _ => return 0,
    };
    let (gain, delta) = weights(a, s.seconds as f64 / 0.016_f32 as f64);
    let around = s.mode == 10 && matches!(s.channel, CAR_POSITION | CAR_DIRECTION);
    for i in 0..3 {
        let known = active && s.old[i] == h.last[i] as f32;
        let prev = if known { h.last[i] } else { s.old[i] as f64 };
        let change = if known { input[i] - h.input[i] } else { 0. };
        let value = if around && i != 1 { input[i] } else {
            prev + gain * (input[i]-prev) + delta * change
        };
        h.last[i] = value;
        out[i] = value as f32;
    }
    h.actor = s.actor;
    h.tick = s.tick;
    h.mode = s.mode;
    h.channel = s.channel;
    h.input = input;
    1
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn reference_and_variable_intervals_match_on_a_ramp() {
        for a in [0.0, 0.00000018, 0.025, 0.1, 0.64, 0.99, 1.] {
            assert_eq!(weights(a, 1.), (a, 0.));
            let (mut value, mut time) = (0.5, 0.);
            for span in [0.00625, 0.025, 0.03125, 0.1875, 0.75, 3.125, 0.875] {
                let (gain, delta) = weights(a, span);
                time += span;
                value += gain * (1. + time - value) + delta * span;
            }
            let mut reference = 0.5;
            for k in 1..=5 { reference += a * (1. + k as f64 - reference); }
            assert!((value - reference).abs() < 1e-11, "{a} {value} {reference}");
        }
    }
    #[test]
    fn all_channels_preserve_history_and_external_resets() {
        for channel in WALK_POSITION..=CABIN {
            let mut s = Sample { actor: 8, tick: 40, mode: 7, channel, old: [1.,2.,3.],
                input: [3.,2.,1.], filter: 0.75, speed: 15., stability: 0.6,
                seconds: 0.016, changed: 0, height: 0.4 };
            let mut h = History::default();
            let mut x = [0.;3];
            assert_eq!(mml_camera_follow(&mut h, &s, &mut x), 1);
            let want = match channel {
                WALK_DISTANCE => 2.5,
                CAR_DIRECTION => 1. + 2. * 0.48 * 0.6,
                CAR_PITCH => (1. + 2. * 0.48 * 0.6) * 0.6,
                CAR_POSITION => 1. - 4. * 0.48,
                CABIN => 1.2,
                _ => 1.96,
            };
            assert!((x[0] - want).abs() < 1e-6);
            s.tick += 1;
            s.old[0] = 50.;
            s.input[0] = 4.;
            s.seconds = 0.0005;
            let mut clean = [0.;3];
            assert_eq!(mml_camera_follow(&mut h, &s, &mut x), 1);
            assert_eq!(mml_camera_follow(&mut History::default(), &s, &mut clean), 1);
            assert_eq!(x[0], clean[0]);
        }
    }
    #[test]
    fn around_tracks_horizontal_components_and_cabin_keeps_the_same_time_constant() {
        let mut h = History::default();
        let mut s = Sample { mode: 10, actor: 4, tick: 1, channel: CAR_DIRECTION,
            input: [2., 4., 8.], seconds: 0.0005, ..Sample::default() };
        let mut x = [0.;3];
        assert_eq!(mml_camera_follow(&mut h, &s, &mut x), 1);
        assert_eq!(x, [2., 0., 8.]);
        s.channel = CABIN;
        for _ in 0..32 {
            s.tick += 1;
            assert_eq!(mml_camera_follow(&mut h, &s, &mut x), 1);
            s.old = x;
        }
        assert_eq!(x, [0.2,0.4,0.8]);
    }
}
