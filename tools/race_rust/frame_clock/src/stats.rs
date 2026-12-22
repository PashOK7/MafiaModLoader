//! Frame statistics for both engine ports. The presenting thread owns all
//! storage. Sampling is constant time. Sort at most once per queried frame.
use super::sys::MmlFrameStats;

const WINDOW: usize = 600;

#[repr(C)]
#[derive(Default)]
pub struct Cost {
    sample: f64,
    mean: f64,
}

#[repr(C)]
pub struct Frames {
    samples: [f32; WINDOW],
    next: u32,
    count: u32,
    total: u32,
    dirty: u32,
    cache: MmlFrameStats,
}

const _: () = assert!(size_of::<Frames>() == 2452 && size_of::<Cost>() == 16);

#[unsafe(no_mangle)]
pub extern "C" fn mml_cost_tick(cost: &mut Cost) {
    cost.mean += (cost.sample - cost.mean) * (1.0 / 60.0);
    cost.sample = 0.0;
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_stats_push(history: &mut Frames, seconds: f64) {
    let ms = (seconds * 1000.0) as f32;
    if !(ms.is_finite() && ms > 0.0) {
        return; // device attach or replacement has no interval
    }
    history.samples[history.next as usize] = ms;
    history.next = (history.next + 1) % WINDOW as u32;
    history.count = (history.count + 1).min(WINDOW as u32);
    history.total = history.total.saturating_add(1);
    history.dirty = 1;
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_stats_read(
    history: &mut Frames,
    owner: &Cost,
    views: &Cost,
    bridge: &Cost,
    out: &mut MmlFrameStats,
) {
    let n = history.count as usize;
    if history.dirty != 0 && n > 0 {
        let mut copy = history.samples;
        let window = &mut copy[..n];
        window.sort_unstable_by(f32::total_cmp);
        let value = &mut history.cache;
        value.avg_ms = (window.iter().map(|&x| x as f64).sum::<f64>() / n as f64) as f32;
        value.median_ms = window[n / 2];
        value.p95_ms = window[n * 95 / 100];
        value.last_ms = history.samples[(history.next as usize + WINDOW - 1) % WINDOW];
        value.frames = history.total;
        history.dirty = 0;
    }
    *out = history.cache;
    out.size = size_of::<MmlFrameStats>() as u32;
    out.mod_ms = owner.mean as f32;
    out.views_ms = views.mean as f32;
    out.bridge_ms = bridge.mean as f32;
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn ring_and_owner() {
        let mut frames: Frames = unsafe { core::mem::zeroed() };
        let mut owner = Cost::default();
        let other = Cost::default();
        let mut out = MmlFrameStats::default();
        for bad in [0.0, -0.5, f64::NAN, f64::INFINITY] {
            mml_stats_push(&mut frames, bad);
        }
        mml_stats_read(&mut frames, &owner, &other, &other, &mut out);
        assert_eq!((out.frames, out.avg_ms), (0, 0.0));
        for n in 1..=700 {
            mml_stats_push(&mut frames, n as f64 / 1000.0);
        }
        owner.sample = 30.0;
        mml_cost_tick(&mut owner);
        mml_stats_read(&mut frames, &owner, &other, &other, &mut out);
        assert_eq!((out.frames, out.avg_ms, out.last_ms), (700, 400.5, 700.0));
        assert_eq!((out.median_ms, out.p95_ms, out.mod_ms), (401.0, 671.0, 0.5));
        mml_stats_read(&mut frames, &other, &owner, &other, &mut out);
        assert_eq!((out.mod_ms, out.views_ms, out.bridge_ms), (0.0, 0.5, 0.0));
        mml_cost_tick(&mut owner);
        assert!(owner.mean < 0.5 && owner.mean > 0.49 && owner.sample == 0.0);
    }
}
