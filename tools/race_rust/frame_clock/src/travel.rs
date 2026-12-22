//! Continuous displacement inside the native human movement and sweep.
//! The actor and frame keys are identities only. No engine pointer is
//! retained for dereference. The caller owns all state on the game thread.
use core::arch::x86_64::{_mm_cvtsd_f64, _mm_set_sd, _mm_sqrt_sd};

const G: f64 = 9.81;
const RUN_JUMP: u32 = 11;
const FALL: u32 = 3;
const LIMIT: usize = 2048;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Step {
    movement: [f32; 3],
    fall: f32,
    ground: f32,
    surface: u32,
    dt: f32,
    action: u32,
    position: [f32; 3],
    residual: [f32; 3],
    attempt: [f32; 3],
    contact: u32,
    normal: [f32; 3],
    ran: u32,
    actor: u64,
    model: u64,
    frame: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct History {
    actor: u64,
    model: u64,
    frame: u64,
    position: [f32; 3],
    residual: [f32; 3],
}

const _: () = assert!(size_of::<Step>() == 112 && size_of::<History>() == 48);

// Integrate the linear speed ramp over the actual interval, including
// the constant-speed portion after a saturation. Leave the final ramp
// and the actor's public instantaneous velocity to C_human::Update.
#[unsafe(no_mangle)]
pub extern "C" fn mml_stride_mean(begin: f32, end: f32, dt: f32, rising: u32,
                                  last: &[f32; 3], result: &mut [f32; 3]) -> u32 {
    if !(dt > 0. && dt.is_finite() && (0.0..=1.0).contains(&begin)) { return 0; }
    let sign = if rising != 0 { 1. } else { -1. };
    let expected = (begin + sign * (4. * dt)).clamp(0., 1.);
    if !((end - expected).abs() <= 4. * f32::EPSILON) { return 0; }
    let distance = if rising != 0 { 1. - begin } else { begin };
    let change = (4. * dt).min(distance);
    let mean = begin + sign * change * (1. - change / (8. * dt));
    for (out, v) in result.iter_mut().zip(last) { *out = v * mean; }
    1
}

impl Step {
    // At 40 cm above the ground the original test raises the fall
    // accumulator to at least 3 m/s. Split the displacement at the time
    // this happens. Otherwise the overshoot depends on the frame length.
    fn jump(&mut self) {
        let t = self.dt as f64;
        let v = self.movement[1] as f64 / t;
        let fall = (self.fall as f64 - G*t).max(0.);
        let mut y = (v - fall - 0.5 * G*t) * t;
        let distance = 0.4 - (self.position[1] as f64 - self.ground as f64);
        if self.surface != 0 && fall < 3. && distance >= 0. && y > distance {
            let from = v - fall;
            let d = (from * from - 2. * G * distance).max(0.);
            let root = unsafe { _mm_cvtsd_f64(_mm_sqrt_sd(_mm_set_sd(d), _mm_set_sd(d))) };
            let remaining = (t - 2. * distance / (from + root)).clamp(0., t);
            y = distance + (v - 3. - 0.5 * G * remaining) * remaining;
            self.fall = (3. + G * remaining) as f32;
        }
        self.movement[1] = y as f32;
    }

    fn candidates(&self) -> impl Iterator<Item = usize> + use<> {
        let key = self.actor.wrapping_mul(0x9e3779b97f4a7c15) >> 32;
        (0..8).map(move |i| ((key as usize).wrapping_add(i)) & (LIMIT - 1))
    }

    // Only the same model on the immediately following simulation step
    // can consume this error. A teleport, a pause, a new policy, an actor
    // change or a missed step starts a new trajectory.
    fn begin(&mut self, entries: &[History; LIMIT]) {
        for slot in self.candidates() {
            let record = &entries[slot];
            if record.actor == self.actor && record.model == self.model &&
                self.frame.wrapping_sub(record.frame) == 1 && self.position == record.position {
                self.residual = record.residual;
                return;
            }
        }
    }

    fn remember(&self, entries: &mut [History; LIMIT], actual: [f32; 3]) {
        if self.ran == 0 || self.contact > 1 { return; }
        let mut error = [0.; 3];
        for i in 0..3 {
            error[i] = self.attempt[i] - (actual[i] - self.position[i]);
        }
        if self.contact == 1 {
            // Keep only the sub-ulp remainder tangent to a single
            // supporting plane. Never accumulate a blocked displacement.
            let n = self.normal;
            let d = n[0]*n[0] + n[1]*n[1] + n[2]*n[2];
            if !(n[1] > 0. && (d - 1.).abs() < 0.001) { return; }
            let normal = (error[0]*n[0] + error[1]*n[1] + error[2]*n[2]) / d;
            error[0] -= normal*n[0];
            error[1] = 0.;
            error[2] -= normal*n[2];
        }
        for i in 0..3 {
            // A plane intersection and two additions can each round.
            // Anything larger is a real change, including a push or snap.
            let bound = 3. * f32::EPSILON * actual[i].abs().max(1.);
            if !(error[i].abs() <= bound) { error[i] = 0.; }
        }
        for slot in self.candidates() {
            let entry = &mut entries[slot];
            if entry.actor == self.actor || self.frame.wrapping_sub(entry.frame) > 1 || entry.actor == 0 {
                *entry = History { actor: self.actor, model: self.model, frame: self.frame,
                                   position: actual, residual: error };
                return;
            }
        }
        // A full bucket drops a rounding remainder. It never evicts
        // another active actor or substitutes a different actor's state.
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_travel_begin(step: &mut Step, entries: &[History; LIMIT]) {
    step.begin(entries);
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_travel_integrate(step: &mut Step) {
    if step.action == RUN_JUMP {
        step.jump();
    } else {
        step.movement[1] -= step.fall * step.dt;
        if step.action == FALL {
            step.movement[1] += (0.5 * G) as f32 * step.dt * step.dt;
        }
    }
    for i in 0..3 { step.movement[i] += step.residual[i]; }
    step.attempt = step.movement;
    step.ran = 1;
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_travel_contact(step: &mut Step, start: &[f32; 3], dir: &[f32; 3],
                                     normal: &[f32; 3]) {
    // The world sweep reports the final sphere center. The caller puts
    // the actor 40 cm below it. Express the request in actor coordinates.
    step.attempt = *dir;
    for (i, &v) in start.iter().enumerate() {
        step.attempt[i] += (v - step.position[i]) - if i == 1 { 0.4 } else { 0. };
    }
    step.normal = *normal;
    step.contact = 1;
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_travel_finish(step: &Step, entries: &mut [History; LIMIT], actual: &[f32; 3]) {
    step.remember(entries, *actual);
}

// Traffic walkers do not use C_human movement. This is the last add,
// after the game has already made its blocking and detour decisions.
#[unsafe(no_mangle)]
pub extern "C" fn mml_pedestrian_step(step: &mut Step, entries: &mut [History; LIMIT], continuous: u32) {
    if continuous != 0 && step.model != 0 { step.begin(entries); }
    let mut actual = step.position;
    for (i,p) in actual.iter_mut().enumerate() {
        step.attempt[i] = step.movement[i] + step.residual[i];
        *p += step.attempt[i];
    }
    step.ran = 1;
    if step.model != 0 { step.remember(entries,actual); }
    step.position = actual;
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn exact_ramp_area_including_last_frame() {
        for span in [83, 16, 5, 1] {
            for up in [0, 1] {
                let mut ramp = if up == 1 { 0. } else { 1. };
                let mut total = 0.;
                let mut i = 0;
                while i < 500 {
                    let dt = (500 - i).min(span) as f32 * 0.001;
                    let next = (ramp + if up == 1 { 4.*dt } else { -4.*dt }).clamp(0., 1.);
                    let mut out = [0.;3];
                    assert_eq!(mml_stride_mean(ramp, next, dt, up, &[5.,0.,0.], &mut out), 1);
                    total += out[0]*dt;
                    ramp = next;
                    i += span;
                }
                let expected = if up == 1 { 1.875 } else { 0.625 };
                assert!((total-expected).abs() < 2e-5, "{span} {up} {total}");
            }
        }
        let mut v = [0.;3];
        assert_eq!(mml_stride_mean(0.5, 0., 0.01, 1, &[1.;3], &mut v), 0);
    }

    #[test]
    fn jump_splits_the_native_height_event() {
        let at = (6. - (36. - 0.8*G).sqrt()) / G;
        let t = 0.4 - at;
        let y = 0.4 + (3. - 0.5*G*t)*t;
        for us in [83000, 16000, 6944, 4167, 1000, 500, 100] {
            let mut s = Step { action: RUN_JUMP, surface: 1, ..Step::default() };
            let mut i = 0;
            while i < 400000 {
                s.dt = (400000 - i).min(us) as f32 * 1e-6;
                s.fall = (s.fall as f64 + G*s.dt as f64) as f32;
                s.movement = [0.,6.*s.dt,0.];
                mml_travel_integrate(&mut s);
                s.position[1] += s.movement[1];
                i += us;
            }
            assert!((s.position[1] as f64 - y).abs() < 0.00015, "{us} {}", s.position[1]);
        }
    }

    #[test]
    fn pedestrian_carries_small_world_steps_until_a_real_reposition() {
        let mut table = [History::default(); LIMIT];
        for us in [16000,4000,500,125] {
            let mut p = [-2200.,-5.,25.];
            for frame in 1..=4_000_000/us {
                let mut step = Step { actor: 8, model: 15, frame, position: p,
                    movement: [us as f32 * 0.0000014, 0., us as f32 * 0.000000031], ..Step::default() };
                mml_pedestrian_step(&mut step,&mut table,u32::from(frame > 1));
                p = step.position;
            }
            assert!((p[0] + 2194.4).abs() <= 0.00025 && (p[2] - 25.124).abs() < 0.000003);
            let mut s = Step { actor: 8, model: 15, frame: 4_000_000/us + 1,
                               position: [1.,2.,3.], ..Step::default() };
            mml_pedestrian_step(&mut s,&mut table,1);
            assert_eq!(s.position,[1.,2.,3.]);
        }
    }

    #[test]
    fn position_feedback_stops_at_walls_teleports_and_reused_actors() {
        let mut table = [History::default(); LIMIT];
        let mut pos = [-1973., 0., 0.];
        let mut s = Step::default();
        for index in 1..=4000 {
            s = Step { actor: 8, model: 15, frame: index, action: 2, position: pos,
                       movement: [0.0025,0.,0.], dt: 0.0005, ..Step::default() };
            s.begin(&table);
            mml_travel_integrate(&mut s);
            pos[0] += s.movement[0];
            s.contact = 1;
            s.normal[1] = 1.;
            s.attempt[1] -= 0.0005;
            s.remember(&mut table, pos);
        }
        assert!((pos[0] + 1963.).abs() < 0.00013);
        s.position = pos;
        s.frame += 1;
        s.attempt[0] = 0.0001;
        s.remember(&mut table, pos);
        let mut next = Step { frame: s.frame+1, residual: [0.;3], ..s };
        next.begin(&table);
        assert!(next.residual[0] > 0.);
        for mut trial in [Step { position: [0.;3], ..next }, Step { model: 16, ..next },
                          Step { actor: 66, ..next }, Step { frame: next.frame+1, ..next }] {
            trial.residual = [0.;3];
            trial.begin(&table);
            assert_eq!(trial.residual, [0.;3]);
        }
        next.contact = 2;
        next.remember(&mut table, pos);
        let mut later = Step { frame: next.frame+1, residual: [0.;3], ..next };
        later.begin(&table);
        assert_eq!(later.residual, [0.;3]);
    }
}
