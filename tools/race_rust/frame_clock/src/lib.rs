//! Native frame intervals. Retain the fraction for integer-only consumers.
//! Positions and velocities use the interval itself. One call per native
//! iteration, no scheduling of additional renders or synthetic ticks.
#![cfg_attr(not(test), no_std)]

mod camera;
mod decisions;
mod dynamics;
mod follow;
mod fragments;
mod physics;
mod ride;
mod road;
mod scatter;
mod shot;
mod stats;
#[allow(dead_code, non_camel_case_types, non_snake_case, non_upper_case_globals)]
#[path = "../../../../sdk/rust/mml/src/sys.rs"]
mod sys;
mod trace;
mod travel;
mod vehicle;
mod wait;
mod weather;

#[cfg(not(test))]
#[panic_handler]
fn panic(_: &core::panic::PanicInfo<'_>) -> ! {
    unsafe { core::arch::asm!("ud2", options(noreturn, nostack)) }
}

const MS: u64 = 1_000_000;

#[repr(C)]
#[derive(Default)]
pub struct Clock {
    stamp: u64,
    deadline: u64,
    period: u64,
    pub elapsed: u32,
    pub carry: u32,
    pub whole: u32,
}

impl Clock {
    fn begin(&mut self, now: u64, cap: u32, first_ms: u32) {
        self.stamp = now;
        self.deadline = now;
        self.period = if cap == 0 { 0 } else { (1_000 * MS + cap as u64 / 2) / cap as u64 };
        self.whole = first_ms;
        self.elapsed = (first_ms as u64 * MS).min(u32::MAX as u64) as u32;
        self.carry = 0;
    }

    fn advance(&mut self, now: u64, limit: u32, fixture_ns: u32) {
        let dt = if fixture_ns == 0 { now.saturating_sub(self.stamp) } else { fixture_ns as u64 };
        self.stamp = now;
        let elapsed = dt.min(limit as u64 * MS).min(u32::MAX as u64);
        self.elapsed = elapsed as u32;
        let sum = elapsed + self.carry as u64;
        self.whole = (sum / MS) as u32;
        self.carry = (sum % MS) as u32;
        if self.period != 0 {
            self.deadline = self.deadline.saturating_add(self.period);
            if now >= self.deadline.saturating_add(self.period) { self.deadline = now; }
        }
    }
}

#[repr(C)]
#[derive(Default)]
pub struct Rates {
    start: u64,
    frames: u64,
    steps: u64,
    pub fps: f32,
    pub ticks: f32,
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_clock_start(clock: &mut Clock, now: u64, cap: u32, first_ms: u32) {
    clock.begin(now, cap, first_ms);
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_clock_step(clock: &mut Clock, now: u64, max_ms: u32, fixture_ns: u32) {
    clock.advance(now, max_ms, fixture_ns);
}

#[repr(C)]
#[derive(Clone,Copy,Default)]
struct SpeedKey {
    time: u32,
    position: i32,
    rate: f32,
}

#[repr(C)]
#[derive(Clone,Copy,Default)]
pub struct Tape {
    from: SpeedKey,
    to: SpeedKey,
    real: u32,
    previous: u32,
    current: u32,
    step: u32,
    fraction: u32,
}

const _: () = assert!(size_of::<Tape>() == 44);

impl SpeedKey {
    fn at(self, ns: u64) -> Option<u64> {
        let x = ns.checked_sub(self.time as u64 * MS)?;
        let y = self.position as f64 * MS as f64 + self.rate as f64 * x as f64;
        if self.rate < 0. || !self.rate.is_finite() || !(0. ..=u32::MAX as f64 * MS as f64).contains(&y) {
            return None;
        }
        Some((y + 0.5) as u64)
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_scaled_interval(c: &Clock, t: &mut Tape) -> u32 {
    // Both endpoints are absolute key positions, including fractions.
    // Multiplying only the final interval by the new rate loses the part
    // before a speed change. Multiplying only the source fraction loses
    // half a millisecond on every odd millisecond of a half-speed track.
    let end = t.real as u64 * MS + c.carry as u64;
    let Some(start) = end.checked_sub(c.elapsed as u64) else { return 0 };
    let Some(a) = t.from.at(start) else { return 0 };
    let Some(b) = t.to.at(end) else { return 0 };
    let Some(dt) = b.checked_sub(a) else { return 0 };
    let whole = (b / MS) as u32;
    // Keep explicit seeks, cuts, holds and backward steps native.
    let bound = 2. + f64::max(t.from.rate as f64,t.to.rate as f64);
    if dt == 0 || dt > u32::MAX as u64 || whole < t.previous ||
        (a/MS).abs_diff(t.previous as u64) as f64 > bound ||
        whole.abs_diff(t.current) as f64 > bound ||
        dt as f64 > c.elapsed as f64 * (bound - 2.) + 2. * MS as f64 {
        return 0;
    }
    t.step = whole - t.previous;
    t.current = whole;
    t.fraction = (b % MS) as u32;
    dt as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_clock_display(rates: &mut Rates, now: u64, frames: u64, steps: u64) {
    let ns = now.saturating_sub(rates.start);
    if rates.start == 0 || ns >= 500 * MS {
        if rates.start != 0 && ns <= 2_000 * MS {
            let factor = 1e9 / ns as f64;
            rates.fps = (frames.saturating_sub(rates.frames) as f64 * factor) as f32;
            rates.ticks = (steps.saturating_sub(rates.steps) as f64 * factor) as f32;
        } else {
            rates.fps = 0.0;
            rates.ticks = 0.0;
        }
        rates.start = now;
        rates.frames = frames;
        rates.steps = steps;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn two_thousand_real_steps_and_one_second() {
        let mut c = Clock::default();
        c.begin(0, 0, 1);
        let mut seconds = 0.;
        let mut ms = 0;
        for i in 1..=2000 {
            c.advance(i * 500_000, 83, 0);
            assert_eq!(c.elapsed, 500_000);
            assert_eq!(c.whole, (i % 2 == 0) as u32);
            assert_eq!(c.period, 0);
            ms += c.whole;
            seconds += c.elapsed as f64 * 1e-9;
        }
        assert_eq!(ms, 1000);
        assert!((seconds - 1.0).abs() < 1e-12);
    }

    #[test]
    fn one_minute_at_each_rate() {
        for hz in [20, 30, 59, 60, 62, 63, 72, 90, 120, 144, 165, 240, 360, 500, 999, 1000, 1440, 2000, 8000] {
            let mut c = Clock::default();
            c.begin(0, hz as u32, 1);
            let mut elapsed = 0u64;
            let mut precise = 0u64;
            for i in 1..=60 * hz {
                let t = i * 1_000_000_000 / hz;
                c.advance(t, 83, 0);
                assert!(c.elapsed > 0 && c.whole <= 83 && c.carry < MS as u32);
                elapsed += c.whole as u64;
                precise += c.elapsed as u64;
                assert_eq!(elapsed * MS + c.carry as u64, t);
                assert!(c.deadline.abs_diff(t) <= (i + 1) / 2);
            }
            assert_eq!((elapsed, precise), (60_000, 60_000 * MS));
        }
    }

    #[test]
    fn variable_rate_stall_and_new_epoch() {
        let mut c = Clock::default();
        c.begin(0, 0, 16);
        let mut t = 0;
        let mut sum = 0;
        for dt in [15_001, 15_002, 20, 300, 30_000, 40_012, 5, 800, 1_000, 4_090].into_iter().cycle().take(5000) {
            t += dt * 1000;
            c.advance(t, 83, 0);
            sum += c.whole as u64;
            assert_eq!(sum * MS + c.carry as u64, t);
        }
        for limit in [83, 200, 249] {
            t += 800 * MS;
            c.advance(t, limit, 0);
            assert_eq!(c.whole, limit);
            c.advance(t + MS, limit, 0);
            assert_eq!(c.whole, 1);
        }
        c.begin(t, 144, 1);
        assert_eq!((c.whole, c.carry), (1, 0));
        c.advance(t + 100 * MS, 83, 500_000);
        assert_eq!((c.elapsed, c.carry, c.whole), (500_000, 500_000, 0));
    }

    #[test]
    fn recorder_uses_absolute_time_without_rounding_each_update() {
        for rate in [0.125, 0.5, 0.875, 1., 1.5, 2.] {
            let mut total = 0;
            let mut duration = 0;
            let key = SpeedKey { rate, ..SpeedKey::default() };
            let mut c = Clock::default();
            for step in 1..=4_000 {
                c.advance(0,83,500_000);
                let track = ((step / 2) as f32 * rate) as u32;
                let mut t = Tape { from: key, to: key, real: step/2, previous:total, current:track, ..Tape::default() };
                duration += mml_scaled_interval(&c,&mut t) as u64;
                total += t.step;
                assert_eq!(total, t.current);
                assert_eq!(total as u64 * MS + t.fraction as u64,duration);
            }
            assert_eq!(total, (2_000. * rate) as u32);
            assert_eq!(duration, total as u64 * MS);
        }
        let c = Clock { elapsed: 7_000_000, ..Clock::default() };
        for (rate, current) in [(0., 0), (1., 2), (-1., 30), (f32::NAN, 42), (1., 10_000)] {
            let key = SpeedKey { rate, ..SpeedKey::default() };
            let mut t = Tape { from: key, to: key, real: 45, previous:38, current, step:7, fraction:0 };
            assert_eq!(mml_scaled_interval(&c,&mut t), 0);
            assert_eq!((t.step,t.current), (7,current));
        }
    }

    #[test]
    fn recorder_integrates_across_speed_keys() {
        // [98.25, 100.75] at half speed before 100, double after it.
        let c = Clock { elapsed: 2_500_000, carry:750_000, ..Clock::default() };
        let mut t = Tape { from: SpeedKey { time:0, position:0, rate:0.5 },
                           to: SpeedKey { time:100, position:50, rate:2. },
                           real:100, previous:49, current:50, step:1, fraction:0 };
        assert_eq!(mml_scaled_interval(&c,&mut t),2_375_000);
        assert_eq!((t.step,t.current,t.fraction),(2,51,500_000));
    }

    #[test]
    fn rates_and_loading_gap() {
        let mut r = Rates::default();
        mml_clock_display(&mut r, 1, 200, 125);
        mml_clock_display(&mut r, 1 + 800 * MS, 392, 317);
        assert_eq!((r.fps, r.ticks), (240.0, 240.0));
        mml_clock_display(&mut r, 1 + 4_000 * MS, 400, 180);
        assert_eq!(r.fps, 0.0);
    }
}
