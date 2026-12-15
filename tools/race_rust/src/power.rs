#[repr(C)]
#[derive(Clone, serde::Deserialize, serde::Serialize)]
pub struct Power {
    pub minimum_throttle: f32,
    pub drag: f32,
    pub health: f32,
    pub clutch_torque: f32,
    pub inertia: f32,
    pub redline: f32,
    pub launch_start: f32,
    pub launch_end: f32,
    pub crank_end: f32,
    pub clutch_target: f32,
    pub first_ratio: f32,
    pub first_divisor: f32,
    pub clutch_release: f32,
    pub clutch_recovery: f32,
}

fn rpm_to_rps(rpm: f64) -> f32 {
    (rpm / 60.0) as f32
}

fn moment(config: &Power, curve: &[[f32; 2]], rps: f32, throttle: f32) -> f32 {
    let capped = rps.max(curve[0][0]);
    let i = curve
        .partition_point(|p| p[0] <= capped)
        .saturating_sub(1)
        .min(curve.len() - 2);
    let [start, first] = curve[i];
    let [end, last] = curve[i + 1];
    let fraction = (capped - start) / (end - start);
    let full = first + (last - first) * fraction;
    let drag = (rps / curve[curve.len() - 1][0]) * config.drag;
    ((drag + full) * config.minimum_throttle.max(throttle)) - drag
}

pub fn prepare(
    config: &Power,
    curve: &[[f32; 2]],
    rpm: f64,
    speed: f32,
    gas: f32,
    clutch: f32,
    ratio: f32,
    divisor: f32,
    latch: f32,
    launching: bool,
) -> [f32; 7] {
    prepare_with_pedal(config, curve, rpm, speed, gas, clutch, ratio, divisor, latch, launching, None, None)
}

pub(crate) struct LaunchFreeze {
    pub(crate) frozen: bool,
    pub(crate) slowing: bool,
}

pub(crate) fn prepare_with_pedal(
    config: &Power,
    curve: &[[f32; 2]],
    rpm: f64,
    speed: f32,
    gas: f32,
    clutch: f32,
    ratio: f32,
    divisor: f32,
    latch: f32,
    launching: bool,
    pedal_limit: Option<f32>,
    mut freeze: Option<&mut LaunchFreeze>,
) -> [f32; 7] {
    let rps = rpm_to_rps(rpm);
    let motor = moment(config, curve, rps, gas);
    let throttle_active = gas > config.minimum_throttle;
    let synchronous = (speed / config.first_divisor) * config.first_ratio;
    let active = launching && throttle_active && synchronous < config.launch_end;
    let continuing = launching && (active || !throttle_active);
    let available = (config.first_ratio * config.clutch_torque) * config.health;
    let shaft = (motor * config.first_ratio) * config.health;
    let full = (shaft / available).clamp(0.0, config.clutch_target);
    let capture = active && rps >= config.crank_end && latch == 0.0;
    let mut latch = if capture { full } else { latch };
    let progress = if synchronous <= config.launch_start {
        0.0
    } else {
        1.0 - (config.crank_end - synchronous) / (config.crank_end - config.launch_start)
    };
    let blended = (1.0 - latch) * progress + latch;
    let half = shaft / (available + available);
    let mut coupling = (if capture {
        full
    } else if latch > 0.0 {
        blended
    } else {
        half
    })
    .clamp(0.0, config.clutch_target);
    if active && !capture && latch > 0. && let Some(history) = freeze.as_deref_mut() {
        if history.frozen {
            coupling = latch;
        } else if history.slowing {
            // Tick retains the current coupling while invalidating a stale
            // latch. The next eligible tick captures a fresh value.
            history.frozen = true;
            latch = 0.;
            coupling = clutch;
        }
    }
    let mut actual = if active { coupling } else { clutch };
    let mut active = active;
    let mut continuing = continuing;
    if let Some(pedal_limit) = pedal_limit {
        if active && actual > pedal_limit {
            // Tick clears launch bits and its crank latch when the pedal wins.
            actual = pedal_limit;
            latch = 0.0;
            active = false;
            continuing = false;
        } else if !active {
            actual = actual.min(pedal_limit);
        }
    }
    if let Some(history) = freeze {
        history.frozen &= continuing;
    }
    let limit = ((ratio * actual) * config.clutch_torque) * config.health;
    let slip = (rps / ratio) * divisor - speed;
    let torque = if slip.abs() > 2.0 {
        limit.copysign(slip)
    } else if limit.is_nan() || motor.is_nan() {
        f32::NAN
    } else {
        (motor * ratio).max(-limit).min(limit)
    };
    [
        motor,
        torque,
        actual,
        latch,
        coupling,
        u8::from(active).into(),
        u8::from(continuing).into(),
    ]
}

#[test]
fn launch_freeze_resets_recaptures_and_holds_until_release() {
    let config = Power {
        minimum_throttle: 0.02, drag: 10., health: 1., clutch_torque: 500., inertia: 1.,
        redline: 90., launch_start: 10., launch_end: 50., crank_end: 50., clutch_target: 1.,
        first_ratio: 4., first_divisor: 1., clutch_release: 3.75, clutch_recovery: 1.5,
    };
    let curve = [[10., 250.], [90., 250.]];
    let mut history = LaunchFreeze { frozen: false, slowing: true };
    let step = |clutch, latch, pedal, history: &mut LaunchFreeze| {
        prepare_with_pedal(&config, &curve, 3000., 8., 1., clutch, 4., 1., latch, true,
                           Some(pedal), Some(history))
    };
    let reset = step(0.7, 0.6, 1., &mut history);
    assert_eq!(reset[2..4], [0.7, 0.]);
    assert!(history.frozen);
    history.slowing = false;
    let fresh = step(reset[2], reset[3], 1., &mut history);
    assert_eq!(fresh[2..4], [0.5, 0.5]);
    let held = step(fresh[2], fresh[3], 1., &mut history);
    assert_eq!(held[2..4], [0.5, 0.5]);
    let released = step(held[2], held[3], 0.2, &mut history);
    assert_eq!(released[2..4], [0.2, 0.]);
    assert!(!history.frozen);
}

pub fn finish(
    config: &Power,
    rpm: f64,
    speed: f32,
    ratio: f32,
    divisor: f32,
    motor: f32,
    clutch: f32,
    dt: f32,
    grip: f32,
    waiting: bool,
    launch: bool,
    launch_clutch: f32,
) -> [f32; 3] {
    let rps = rpm_to_rps(rpm);
    let inverse = 1.0 / ratio;
    let synchronous = (ratio * speed) / divisor;
    let capacity = (config.clutch_torque * config.health) * clutch;
    let coupling = (inverse * grip).min(capacity);
    let crank = inverse * ((motor * ratio) * config.health);
    let direction = if synchronous > rps {
        1.0
    } else if synchronous < rps {
        -1.0
    } else {
        0.0
    };
    let inertia = config.inertia * 6.283185_f32;
    let mut next = rps + ((crank + direction * coupling) * dt) / inertia;
    if !launch || crank.abs() < coupling {
        if direction > 0.0 {
            next = next.min(synchronous + 0.1);
        }
        if direction < 0.0 {
            next = next.max(synchronous - 0.1);
        }
    }
    let rate = if waiting {
        -config.clutch_release
    } else {
        config.clutch_recovery
    };
    let advanced = (clutch + dt * rate).clamp(0.0, config.clutch_target);
    let engaged = waiting && advanced <= 0.0;
    [
        next.clamp(0.0, config.redline),
        if launch { launch_clutch } else { advanced },
        u8::from(engaged).into(),
    ]
}
