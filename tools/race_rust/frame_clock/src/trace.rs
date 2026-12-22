//! Test observer linked by the x64 SDK probe. Read the model at the end of
//! every native update, during the draw and after Present. Track time in
//! double precision, without allocations or retaining any engine pointer.
type Point = [f32; 3];

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Sample {
    step: u64,
    valid: u32,
    whole_ms: u32,
    dt: f32,
    held: f32,
    pressed: f32,
    points: [Point; 6],
    speed: f32,
    steer: f32,
    action: i32,
    fall: f32,
    velocity: Point,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Track {
    samples: u32,
    changed: u32,
    pairs: u32,
    mismatches: u32,
    max_step: f32,
    distance: f32,
    exact_changes: u32,
    first: Point,
    chord: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Report {
    updates: u32,
    worlds: u32,
    frames: u32,
    repeats: u32,
    edges: u32,
    repeated_edges: u32,
    zeros: u32,
    whole_ms: u32,
    tick_min: f32,
    tick_max: f32,
    peak_speed: f32,
    peak_steer: f32,
    elapsed: f64,
    displayed: f64,
    held_seconds: f64,
    max_error_ms: f64,
    track: [Track; 6],
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Location {
    ms: f32,
    held: f32,
    pos: Point,
    speed: f32,
    steer: f32,
    action: i32,
    fall: f32,
    velocity: Point,
    eye: Point,
    forward: Point,
    step: u64,
}

#[derive(Default)]
pub struct Trace {
    tick: Sample,
    draw: Sample,
    out: Report,
    length: u32,
    last_edge: u64,
}

fn gap(a: Point, b: Point) -> f32 {
    (0..3).map(|k| (a[k] - b[k]).abs()).fold(0.0, f32::max)
}

impl Trace {
    fn update(&mut self, s: Sample, path: &mut [Location]) {
        self.tick = s;
        let r = &mut self.out;
        r.updates += 1;
        r.tick_min = if r.updates == 1 { s.dt } else { r.tick_min.min(s.dt) };
        r.tick_max = r.tick_max.max(s.dt);
        r.elapsed += s.dt as f64;
        if s.held > 0. { r.held_seconds += s.dt as f64; }
        r.whole_ms += s.whole_ms;
        r.max_error_ms = r.max_error_ms.max((r.elapsed * 1000. - r.whole_ms as f64).abs());
        if s.whole_ms == 0 { r.zeros += 1; }
        r.peak_speed = r.peak_speed.max(s.speed.abs());
        r.peak_steer = r.peak_steer.max(s.steer.abs());
        let ms = (1000. * r.elapsed) as f32;
        let n = self.length as usize;
        // Observe every tick. Bound the JSON trajectory to one point per
        // 16 ms plus input changes, independently of actual update rate.
        if n > 0 && n <= path.len() && ms - path[n - 1].ms < 15.99 && path[n - 1].held == s.held {
            return;
        }
        if let Some(row) = path.get_mut(n).filter(|_| s.valid & 1 != 0) {
            *row = Location { ms, held: s.held, pos: s.points[0], speed: s.speed, steer: s.steer,
                              action: s.action, fall: s.fall, velocity: s.velocity, step: s.step,
                              ..Location::default() };
            self.length += 1;
        }
    }

    fn world(&mut self, s: Sample, path: &mut [Location]) {
        // Pair only the original view drawn on this exact update.
        // A later world must never fill a missing camera observation.
        if s.valid & 48 == 48 && self.length > 0 {
            if let Some(row) = path.get_mut(self.length as usize - 1).filter(|r| r.step == s.step) {
                row.eye = s.points[4];
                row.forward = s.points[5];
            }
        }
        let r = &mut self.out;
        if r.worlds != 0 && s.step == self.draw.step { r.repeats += 1; }
        r.worlds += 1;
        for (i, t) in r.track.iter_mut().enumerate() {
            if s.valid & (1 << i) == 0 { continue; }
            if t.samples == 0 { t.first = s.points[i]; }
            t.chord = gap(t.first, s.points[i]);
            t.samples += 1;
            if self.draw.valid & (1 << i) != 0 {
                let d = gap(self.draw.points[i], s.points[i]);
                if self.draw.points[i] != s.points[i] { t.exact_changes += 1; }
                if d > 0.00001 { t.changed += 1; }
                t.max_step = t.max_step.max(d);
                t.distance += d;
            }
            if self.tick.step == s.step && self.tick.valid & (1 << i) != 0 {
                t.pairs += 1;
                if self.tick.points[i] != s.points[i] { t.mismatches += 1; }
            }
        }
        self.draw = s;
    }

    fn frame(&mut self, s: Sample) {
        let r = &mut self.out;
        r.frames += 1;
        r.displayed += s.dt as f64;
        if s.pressed != 0. {
            if r.edges > 0 && self.last_edge + 1 >= s.step { r.repeated_edges += 1; }
            self.last_edge = s.step;
            r.edges += 1;
        }
    }
}

const _: () = assert!(size_of::<Trace>() <= 768 && align_of::<Trace>() <= 8);
const _: () = assert!(size_of::<Sample>() == 128 && size_of::<Report>() == 344 && size_of::<Location>() == 80);

#[unsafe(no_mangle)]
pub extern "C" fn mml_trace_sample(trace: &mut Trace, kind: u32, s: &Sample,
                                  path: &mut [Location; 512], report: &mut Report) -> u32 {
    match kind {
        0 => trace.update(*s, path),
        1 => trace.world(*s, path),
        2 => trace.frame(*s),
        _ => *report = trace.out,
    }
    trace.length
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn native_frames_and_sub_ms_trace() {
        let mut t = Trace::default();
        let mut path = [Location::default(); 512];
        for i in 1..=2000 {
            let mut s = Sample { step: i, valid: 1, whole_ms: (i % 2 == 0) as u32, dt: 0.0005,
                                 held: (i > 12) as u32 as f32, ..Sample::default() };
            s.points[0][0] = i as f32 * 0.001;
            t.update(s, &mut path);
            s.valid |= 48;
            s.points[4] = [i as f32, 0., 0.];
            s.points[5] = [0., 0., 1.];
            t.world(s, &mut path);
            t.frame(s);
        }
        let r = t.out;
        assert_eq!((r.updates, r.zeros, r.whole_ms, r.repeats), (2000, 1000, 1000, 0));
        assert_eq!((r.track[0].pairs, r.track[0].changed, r.track[0].mismatches), (2000, 1999, 0));
        assert_eq!(r.track[0].exact_changes, 1999);
        assert!((r.track[0].chord - 1.999).abs() < 1e-6);
        assert!(r.max_error_ms < 0.501 && (r.held_seconds - 0.994).abs() < 1e-6);
        assert!(t.length < 70 && t.length >= 62 && path[1].held == 1.);
        for row in &path[..t.length as usize] {
            assert_eq!(row.eye[0], row.step as f32);
            assert_eq!(row.forward[2], 1.);
        }
        assert!((r.elapsed - 1.0).abs() < 1e-6);
    }
}
