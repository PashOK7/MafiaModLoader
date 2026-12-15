"""Estimate the native car's longitudinal response from the controls it sees."""

import math
from functools import cached_property

import numpy as np
import race_rust

SHIFT_DELAY_S = .216  # initial estimate from native selected-to-effective timings
COUPLING_RECOVERY_S = .12  # provisional force model after effective engagement


def pedals(target, speed, *, brake_target=None):
    braking_speed = target if brake_target is None else brake_target
    return np.clip(.35 * (target - speed), 0, 1), np.clip(.48 * (speed - braking_speed), 0, 1)


def shift_step(gear, rpm, throttle, max_gear, redline, wait, lug, dt):
    wait = np.maximum(0, wait - dt)
    lugging = (rpm <= .53 * redline) & (gear > 1) & (throttle > .6)
    lug = np.where(lugging, lug + dt, 0)
    up = (wait <= 0) & (rpm >= .91 * redline) & (gear < max_gear) & (throttle > .15)
    down = (wait <= 0) & (lug >= .12)
    shift = np.where(up, 1, np.where(down, -1, 0))
    return shift, np.where(shift != 0, .85, wait), np.where(shift != 0, 0, lug)


class Powertrain:
    """Track input response and drivetrain state, then copy it for a candidate rollout."""

    def __init__(self, redline=None, native=None):
        self.redline = redline
        self.native = native
        self.clutch = None
        self.sample = None
        self.dt = 0.
        self.acceleration = 0.
        self.native_residual = 0.
        self.native_acceleration = None
        self.throttle = self.brake = 0.
        self.brake_gain = 6.
        self.drive = {}
        self.ratios = {}
        self.wait = self.lug = 0.
        self.selected = self.effective = None
        self.engaged_at = self.selected_at = None
        self.shift_delay = {}

    def observe(self, now, speed, gear, rpm, grade, *, effective=None, clutch=None, corner_drag=0.):
        self.clutch = clutch
        effective = gear if effective is None else effective
        old_selected, old_effective = self.selected, self.effective
        self.selected, self.effective = gear, effective
        native_acceleration = None
        if self.native and self.native.engine and self.native.chassis and clutch is not None and effective > 0:
            torque = self.native.engine.wheel_torque(rpm, speed, effective, self.native.rpm_per_speed[effective],
                                                     self.throttle, clutch)
            native_acceleration = (self.native.chassis.acceleration(torque, speed) - self.brake_gain * self.brake
                                   - 9.81 * grade - corner_drag)
        if gear != old_selected or self.selected_at is None:
            self.selected_at = now if self.sample is None else (self.sample[0] + now) * .5
        if old_effective is not None and effective != old_effective:
            self.engaged_at = (self.sample[0] + now) * .5
            delay = self.engaged_at - self.selected_at
            if effective == gear and .10 <= delay <= .36:
                pair = old_effective, gear
                self.shift_delay[pair] = .5 * (delay + self.shift_delay.get(pair, delay))
        if self.sample is not None:
            before, old_speed, old_gear, _, old_grade = self.sample
            self.dt = now - before
            if .012 <= self.dt <= .2:
                observed = float(np.clip((speed - old_speed) / self.dt, -12, 8))
                blend = 1 - math.exp(-self.dt / .095)
                self.acceleration += blend * (observed - self.acceleration)
                if native_acceleration is not None and self.native_acceleration is not None and min(speed, old_speed) > 2:
                    # Filter the model error, so torque cut during a shift is already in the baseline.
                    expected = .5 * (self.native_acceleration + native_acceleration)
                    residual = float(np.clip(observed - expected, -5, 5))
                    self.native_residual += blend * (residual - self.native_residual)
                coupled = (clutch >= .98 * self.native.clutch_target if clutch is not None and self.native
                           else self.recovery_left(now) == 0)
                if effective == old_gear == gear and gear > 0 and coupled:
                    if speed > 4 and rpm > 1000:
                        ratio = rpm / speed
                        self.ratios[gear] = .92 * self.ratios.get(gear, ratio) + .08 * ratio
                    if self.throttle >= .65 and self.brake < .05:
                        estimate = float(np.clip((observed + .18 + 9.81 * old_grade) / self.throttle, .1, 8))
                        self.drive[gear] = .91 * self.drive.get(gear, estimate) + .09 * estimate
                    elif self.brake > .25 and self.throttle < .05 and observed < -.5:
                        estimate = float(np.clip((-observed - .18 - 9.81 * old_grade) / self.brake, 2, 14))
                        self.brake_gain = .94 * self.brake_gain + .06 * estimate
        self.sample = now, speed, effective, rpm, grade
        self.native_acceleration = native_acceleration

    def recovery_left(self, now):
        return 0. if self.engaged_at is None else max(0., COUPLING_RECOVERY_S - (now - self.engaged_at))

    def request(self, throttle, brake, max_gear):
        self.throttle, self.brake = throttle, brake
        if self.redline is None:
            return 0
        _, _, _, rpm, _ = self.sample
        shift, wait, lug = shift_step(self.selected, rpm, throttle if self.selected == self.effective else 0.,
                                      max_gear, self.redline, self.wait, self.lug, self.dt)
        self.wait, self.lug = float(wait), float(lug)
        return int(shift)


class RolloutPower:
    def __init__(self, model, speed, max_gear, count, *, corner_drag=0.):
        now, _, gear, rpm, grade = model.sample
        self.redline, self.max_gear = model.redline, max_gear
        self.native = model.native
        self.native_force = bool(self.native and self.native.engine and self.native.chassis)
        self.gear, self.rpm = np.full(count, max(1, gear)), np.full(count, rpm, dtype=float)
        self.drive = np.array([model.drive.get(g, model.drive.get(gear, 2.3) * (max(1, gear) / max(1, g)) ** .65)
                               for g in range(max_gear + 1)])
        current_ratio = model.ratios.get(gear, max(40., rpm / max(4., speed)))
        self.ratios = np.array([model.ratios.get(g, current_ratio * .73 ** (g - max(1, gear)))
                                for g in range(max_gear + 1)])
        if self.native:
            self.ratios = np.asarray(self.native.rpm_per_speed)
            self.clutch = np.full(count, self.native.clutch_target if model.clutch is None else model.clutch)
        if self.native and self.native.launch_rpm:
            start, end = self.native.launch_rpm
            ramp_end = self.native.launch_crank_rpm or end
            synchronous = speed * self.ratios[1]
            couplings = speed < .2 or (model.clutch is not None and model.clutch < self.native.clutch_target)
            self.launching = np.full(count, gear == model.selected == 1 and synchronous < end and couplings)
            blend = np.clip((synchronous - start) / (ramp_end - start), 0., .99)
            starting_clutch = (self.clutch - blend * self.native.clutch_target) / (1. - blend)
            coupling_observed = (self.clutch > .5) & (self.clutch < self.native.clutch_target) & (speed >= .2)
            self.launch_clutch = np.where(self.launching & coupling_observed, np.maximum(0., starting_clutch), 0.)
        self.selected = np.full(count, max(1, model.selected))
        self.delay = np.full((max_gear + 1, max_gear + 1), SHIFT_DELAY_S)
        for (old, new), delay in model.shift_delay.items():
            self.delay[old, new] = delay
        pending = max(0., self.delay[max(1, gear), max(1, model.selected)] - (now - model.selected_at))
        self.pending = np.full(count, pending if model.selected != gear else 0.)
        self.recovery = np.full(count, model.recovery_left(now))
        self.wait, self.lug = (np.full(count, value) for value in (model.wait, model.lug))
        self.throttle, self.brake = (np.full(count, value, dtype=float) for value in (model.throttle, model.brake))
        self.speed = np.full(count, speed, dtype=float)
        self.brake_gain = model.brake_gain
        self.origin_grade = grade
        if self.native_force:
            self.residual = np.full(count, model.native_residual, dtype=float)
        else:
            initial = self.force(self.throttle, self.brake, self.origin_grade, corner_drag)
            self.residual = np.clip(model.acceleration - initial, -5, 5)

    @cached_property
    def _rust_power(self):
        drive = self.native
        engine = drive.engine
        if len(engine.curve_rpm) < 2 or len(engine.curve_rpm) != len(engine.curve_torque) or self.max_gear < 1:
            return None
        curve = np.ascontiguousarray(np.column_stack((np.asarray(engine.curve_rpm, float) / 60,
                                                       engine.curve_torque)), dtype=np.float32)
        raw_ratios = np.asarray(engine.raw_ratios, dtype=float)
        if raw_ratios.shape != self.ratios.shape or len(raw_ratios) <= self.max_gear:
            return None
        divisors = np.divide(60 * raw_ratios, self.ratios, out=np.zeros_like(raw_ratios), where=self.ratios != 0)
        start, end = drive.launch_rpm
        crank = drive.launch_crank_rpm if drive.launch_crank_rpm is not None else end
        config = np.array([engine.minimum_throttle, engine.drag_at_redline, engine.health, engine.clutch_torque,
                           engine.inertia, engine.curve_rpm[-1] / 60, start / 60, end / 60, crank / 60,
                           drive.clutch_target, raw_ratios[1], divisors[1], drive.clutch_release,
                           drive.clutch_recovery], dtype=np.float32)
        if (not np.all(np.isfinite(config)) or not np.all(np.isfinite(curve)) or
                not np.all(np.diff(curve[:, 0]) > 0) or not np.all(raw_ratios[1:] > 0) or
                not np.all(divisors[1:] > 0) or min(config[2:6]) <= 0 or drive.clutch_target <= 0):
            return None
        return config, curve, raw_ratios.astype(np.float32), divisors.astype(np.float32)

    def _step_rust_power(self, held, dt, motion, grip, speed_steps):
        throttle, brake, requested_shift = held
        config, curve, ratios, divisors = self._rust_power
        before = self.speed.copy()
        self.update_shift(throttle, dt, requested_shift)
        self.update_pedals(throttle, brake, dt)
        gear = self.gear[0]
        ratio, divisor = ratios[gear], divisors[gear]
        motor, torque, clutch, latch, coupling, active, launching = race_rust.power_prepare(
            config, curve, self.rpm[0], before[0], self.throttle[0], self.clutch[0], ratio, divisor,
            self.launch_clutch[0], self.launching[0] and self.selected[0] == 1)
        self.launching[0] = bool(launching)
        self.launch_clutch = np.array([latch], dtype=np.float32)
        # Move sees the launch-adjusted clutch before MotorRot reads its resulting speed.
        if active:
            self.clutch = np.full_like(self.clutch, clutch)
        self.speed = motion(np.array([torque], dtype=np.float32), dt)
        rps, clutch, engaged = race_rust.power_finish(
            config, self.rpm[0], self.speed[0], ratio, divisor, motor, clutch, dt, grip,
            self.selected[0] != gear, active, coupling)
        self.rpm[0] = float(rps) * 60.
        self.clutch = np.array([clutch], dtype=np.float32)
        if engaged:
            self.gear[0] = self.selected[0]
        if speed_steps is not None:
            speed_steps.append(self.speed)
        distance = np.zeros_like(before)
        distance += .5 * (before + self.speed) * dt
        return distance / dt

    def force(self, throttle, brake, grade, corner_drag, *, engine_moment=None):
        if self.native_force:
            torque = self.native.engine.wheel_torque(self.rpm, self.speed, self.gear, self.ratios[self.gear],
                                                     throttle, self.clutch, engine_moment=engine_moment)
            return self.native.chassis.acceleration(torque, self.speed) - self.brake_gain * brake - 9.81 * grade - corner_drag
        if self.native:
            coupling = np.clip(self.clutch / self.native.clutch_target, 0., 1.)
        else:
            coupling = np.where(self.selected != self.gear, .18, 1. - .82 * self.recovery / COUPLING_RECOVERY_S)
        drive = self.drive[self.gear] * coupling
        return drive * throttle - self.brake_gain * brake - .18 - 9.81 * grade

    def update_shift(self, throttle, dt, requested_shift):
        waiting = self.selected != self.gear
        if requested_shift is None:
            shift, self.wait, self.lug = shift_step(self.selected, self.rpm, np.where(waiting, 0., throttle), self.max_gear, self.redline,
                                                    self.wait, self.lug, dt)
        else:
            shift = np.where(waiting, 0, np.clip(self.selected + requested_shift, 1, self.max_gear) - self.selected)
            self.wait = np.where(shift, .85, np.maximum(0., self.wait - dt))
            lugging = (throttle > .6) & ~waiting & (self.selected > 1) & (self.rpm <= .53 * self.redline)
            self.lug = np.where(lugging & (shift == 0), self.lug + dt, 0.)
        self.selected += shift
        if not self.native:
            self.pending = np.where(shift != 0, self.delay[self.gear, self.selected], self.pending)

    def step(self, target, grade, dt, *, brake_target=None, corner_drag=0., held=None, speed_steps=None, native_motion=None,
             native_contact=False, wheel_grip_moment=None):
        if (race_rust.KERNELS and race_rust.KERNELS.has_power and held is not None and native_contact
                and native_motion is not None and wheel_grip_moment is not None and self.native_force
                and self.native.launch_rpm and self.speed.shape == (1,) and 0 < dt < .024
                and all(np.ndim(value) == 0 for value in held) and np.ndim(wheel_grip_moment) == 0
                and self._rust_power is not None):
            return self._step_rust_power(held, dt, native_motion, wheel_grip_moment, speed_steps)
        if held is None:
            throttle, brake = pedals(target, self.speed, brake_target=brake_target)
            requested_shift = None
        else:
            throttle, brake, requested_shift = held
        if self.native and self.native.engine:
            # The pedals are held over the interval. Gear requests run at the live controller's tick cadence.
            count = 4 if held is None else max(1, round(dt / .016))
            step = dt / count
            distance = np.zeros_like(self.speed)
            engine = self.native.engine
            crank_capacity = engine.clutch_torque * engine.health
            launch_rpm = self.native.launch_rpm if crank_capacity > 0. else None
            native_rpm = wheel_grip_moment is not None
            for tick in range(count):
                before = self.speed.copy()
                self.update_shift(throttle, step, requested_shift if tick == 0 or held is None else 0)
                self.update_pedals(throttle, brake, step)
                # Tick computes crank torque and launch coupling before Move.
                motor = (engine.native_crank_moment(self.rpm, self.throttle) if native_rpm
                         else engine.torque(self.rpm, self.throttle))
                launch = False
                if launch_rpm:
                    self.launching &= self.selected == 1
                    throttle_active = self.throttle > engine.minimum_throttle
                    if native_rpm:
                        active, self.launch_clutch, coupling = self.native.native_launch_coupling(
                            self.rpm, self.speed, motor, self.launch_clutch, self.launching & throttle_active)
                        self.launching &= active | ~throttle_active
                        launch = active
                    else:
                        start, end = launch_rpm
                        ramp_end = self.native.launch_crank_rpm or end
                        synchronous = self.speed * self.ratios[1]
                        self.launching &= synchronous < end
                        launch = self.launching & throttle_active
                        full = np.clip(motor / crank_capacity, 0., self.native.clutch_target)
                        establish = launch & (self.rpm >= ramp_end) & (self.launch_clutch == 0.)
                        self.launch_clutch = np.where(establish, full, self.launch_clutch)
                        progress = np.clip((synchronous - start) / (ramp_end - start), 0., 1.)
                        coupling = self.launch_clutch + progress * (self.native.clutch_target - self.launch_clutch)
                        coupling = np.where(self.launch_clutch > 0., coupling, .5 * full)
                        coupling = np.where(establish, full, coupling)
                    self.clutch = np.where(launch, coupling, self.clutch)
                # Move applies tyre forces before MotorRot uses the resulting speed.
                if native_motion is None:
                    self.advance_speed(grade, step, corner_drag, engine_moment=motor)
                else:
                    drive = (self.rpm, self.speed, self.gear, self.ratios[self.gear], self.throttle, self.clutch)
                    wheel_torque = (engine.native_wheel_torque(*drive, engine_moment=motor if native_rpm else None)
                                    if native_contact
                                    else engine.wheel_torque(*drive, engine_moment=motor))
                    self.speed = native_motion(wheel_torque, step)
                rotation = (self.rpm, self.speed, self.gear, self.ratios[self.gear], motor, self.clutch, step)
                if native_rpm:
                    self.rpm = engine.native_advance(*rotation, wheel_grip_moment, launch=launch)
                else:
                    self.rpm = engine.advance(*rotation, launch=launch)
                self.advance_clutch(step, native_precision=native_rpm)
                if launch_rpm:
                    self.clutch = np.where(launch, coupling, self.clutch)
                if speed_steps is not None:
                    speed_steps.append(self.speed)
                distance += .5 * (before + self.speed) * step
            return distance / dt
        before = self.speed.copy()
        self.update_shift(throttle, dt, requested_shift)
        self.update_pedals(throttle, brake, dt)
        self.advance_speed(grade, dt, corner_drag)
        expected = np.clip(self.speed * self.ratios[self.gear], .2 * self.redline, self.redline)
        self.rpm += (1 - math.exp(-dt / .17)) * (expected - self.rpm)
        if self.native:
            self.advance_clutch(dt)
        else:
            self.pending = np.maximum(0., self.pending - dt)
            engaged = (self.pending <= 0) & (self.selected != self.gear)
            self.gear = np.where(engaged, self.selected, self.gear)
            self.recovery = np.where(engaged, COUPLING_RECOVERY_S, np.maximum(0., self.recovery - dt))
        return (before + self.speed) * .5

    def update_pedals(self, throttle, brake, dt):
        if self.native_force:
            self.throttle[:] = throttle
        else:
            self.throttle += (1 - math.exp(-dt / .09)) * (throttle - self.throttle)
        self.brake += (1 - math.exp(-dt / .11)) * (brake - self.brake)

    def advance_speed(self, grade, dt, corner_drag, *, engine_moment=None):
        self.residual *= math.exp(-dt / (.18 if self.native_force else .45))
        acceleration = self.force(self.throttle, self.brake, grade, corner_drag, engine_moment=engine_moment) + self.residual
        self.speed = np.maximum(0., self.speed + acceleration * dt)

    def advance_clutch(self, dt, *, native_precision=False):
        waiting = self.selected != self.gear
        precision = np.float32 if native_precision else float
        rate = np.where(waiting, precision(-self.native.clutch_release), precision(self.native.clutch_recovery))
        self.clutch = np.clip(self.clutch.astype(precision) + precision(dt) * rate,
                              precision(0), precision(self.native.clutch_target))
        self.gear = np.where(waiting & (self.clutch <= 0.), self.selected, self.gear)
