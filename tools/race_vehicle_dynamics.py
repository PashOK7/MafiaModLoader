"""Vehicle-specific parameters and the planar tyre response used by the sector rollout."""

from dataclasses import dataclass, replace

import numpy as np


# Fit trajectory, yaw and slip at several horizons on manual feedback in 1.0.
# Each row is front/rear lateral acceleration per radian and front/rear yaw acceleration per radian.
TYRE_RESPONSE = {
    'taxi00': (19.894, 37.782, 6.824, 7.275),
    'thunderbird00': (22.177, 105.664, 13.771, 15.127),
}

@dataclass(frozen=True)
class PoseResponse:
    front: float
    rear: float
    front_yaw: float
    rear_yaw: float
    # Optional second fit at 30 m/s. The initial gains then apply at 10 m/s.
    high_speed: tuple[float, float, float, float] | None = None
    full_grip_slip_sine: float | None = None
    front_steer_scale: float = 1.
    residual_smoothing_s: tuple[float, float] = (.092, .092)
    residual_decay_s: float = .30

    def gains(self, speed):
        low_speed = (self.front, self.rear, self.front_yaw, self.rear_yaw)
        if self.high_speed is None:
            return low_speed
        blend = np.clip((speed - 10.) / 20., 0., 1.)
        return tuple(low + blend * (high - low) for low, high in zip(low_speed, self.high_speed))


# Effective planar response fitted to native 1.0 traces and checked against 1.2.
POSE_RESPONSE = {
    'taxi00': PoseResponse(29.680, 29.688, 21.559, 25.770),
    'thunderbird00': PoseResponse(46.52, 86.95, 26.38, 64.58, high_speed=(11.48, 120.17, 40.97, 41.84),
                                 full_grip_slip_sine=.13962623, residual_smoothing_s=(.022, .30),
                                 residual_decay_s=.105),
}

# Small-angle sprung-body response on asphalt. Each axis stores gain, natural
# angular frequency and damping ratio. It is calibrated for Bolt-Thrower.
ATTITUDE_RESPONSE = {
    'thunderbird00': ((.00595, 5.85, .20), (.00130, 19.79, .386)),
}


@dataclass(frozen=True)
class Steering:
    top_speed: float
    low_speed_lock: float
    high_speed_lock: float
    turn_in_low: float
    return_low: float
    turn_in_high: float
    return_high: float
    direct: bool
    linearity: float = 1.

    def fraction(self, speed):
        return np.clip(1 - speed / self.top_speed, 0., 1.)

    def lock(self, speed):
        return self.high_speed_lock + (self.low_speed_lock - self.high_speed_lock) * self.fraction(speed)

    def target(self, command, lock):
        if self.direct:
            command = command * (self.linearity + (1 - self.linearity) * np.abs(command))
        return command * lock

    def advance(self, angle, target, speed, dt):
        if self.direct:
            return target
        fraction = self.fraction(speed)
        turning_in = (angle * target >= 0) & (np.abs(target) >= np.abs(angle))
        low = np.where(turning_in, self.turn_in_low, self.return_low)
        high = np.where(turning_in, self.turn_in_high, self.return_high)
        travel = (high + (low - high) * fraction) * dt
        return angle + np.clip(target - angle, -travel, travel)

    def _native_fraction(self, speed):
        return np.maximum(np.float32(0), np.float32(1) -
                          np.asarray(speed, dtype=np.float32) / np.float32(self.top_speed))

    def native_target(self, command, speed):
        """SetSteer multiplies by the lock already stored on entry to the tick."""
        command = np.asarray(command, dtype=np.float32)
        low, high = np.float32(self.low_speed_lock), np.float32(self.high_speed_lock)
        lock = (low - high) * self._native_fraction(speed) + high
        if self.direct:
            magnitude = np.abs(command)
            curve = (np.float32(1) - magnitude) * np.float32(self.linearity) + magnitude
            command = command * curve
        return command * lock

    def native_advance(self, angle, target, speed, dt):
        """UpdateSteeringWheels uses the speed after the current body impulse."""
        if self.direct:
            return target
        angle = np.asarray(angle, dtype=np.float32)
        returning = (angle * target < 0) | (np.abs(target) < np.abs(angle))
        low = np.where(returning, np.float32(self.return_low), np.float32(self.turn_in_low))
        high = np.where(returning, np.float32(self.return_high), np.float32(self.turn_in_high))
        travel = ((low - high) * self._native_fraction(speed) + high) * np.asarray(dt, dtype=np.float32)
        delta = target - angle
        return np.where(np.abs(delta) <= travel, target, angle + np.copysign(travel, delta))


@dataclass(frozen=True)
class Engine:
    curve_rpm: tuple
    curve_torque: tuple
    inertia: float
    drag_at_redline: float
    clutch_torque: float
    synchronizing_limit: float
    minimum_throttle: float
    health: float
    raw_ratios: tuple

    def torque(self, rpm, throttle):
        full_torque = np.interp(rpm, self.curve_rpm, self.curve_torque)
        drag = self.drag_at_redline * rpm / self.curve_rpm[-1]
        return (drag + full_torque) * np.maximum(self.minimum_throttle, throttle) - drag

    def wheel_torque(self, rpm, speed, gear, rpm_per_speed, throttle, clutch, *, engine_moment=None):
        ratio = np.asarray(self.raw_ratios)[gear]
        limit = clutch * self.clutch_torque * self.health
        motor = self.torque(rpm, throttle) if engine_moment is None else engine_moment
        engine_torque = np.clip(motor * self.health, -limit, limit)
        slip_speed = rpm / rpm_per_speed - speed
        return ratio * np.where(np.abs(slip_speed) > 2., np.sign(slip_speed) * limit, engine_torque)

    def native_crank_moment(self, rpm, throttle):
        """ComputeMoment interpolates in revolutions per second."""
        rps = (np.asarray(rpm, dtype=float) / 60).astype(np.float32)
        corners = (np.asarray(self.curve_rpm, dtype=float) / 60).astype(np.float32)
        torque = np.asarray(self.curve_torque, dtype=np.float32)
        clamped = np.maximum(corners[0], rps)
        index = np.clip(np.searchsorted(corners, clamped, side='right') - 1, 0, len(corners) - 2)
        fraction = (clamped - corners[index]) / (corners[index + 1] - corners[index])
        full = torque[index] + (torque[index + 1] - torque[index]) * fraction
        drag = (rps / corners[-1]) * np.float32(self.drag_at_redline)
        gas = np.maximum(np.float32(self.minimum_throttle), np.asarray(throttle, dtype=np.float32))
        return ((drag + full) * gas) - drag

    def native_slip_speed(self, rpm, speed, gear, rpm_per_speed):
        """Compute the shaft-to-road speed difference used by the native clutch."""
        rps = (np.asarray(rpm, dtype=float) / 60).astype(np.float32)
        ratio = np.asarray(self.raw_ratios, dtype=np.float32)[gear]
        divisor = (60 * np.asarray(self.raw_ratios, dtype=float)[gear] / rpm_per_speed).astype(np.float32)
        return (rps / ratio) * divisor - np.asarray(speed, dtype=np.float32)

    def native_wheel_torque(self, rpm, speed, gear, rpm_per_speed, throttle, clutch, *, engine_moment=None):
        """Apply the clutch cap in the stock powered, forward Move path."""
        moment = self.native_crank_moment(rpm, throttle) if engine_moment is None else engine_moment
        ratio = np.asarray(self.raw_ratios, dtype=np.float32)[gear]
        limit = ((ratio * np.asarray(clutch, dtype=np.float32)) * np.float32(self.clutch_torque)) * np.float32(self.health)
        slip_speed = self.native_slip_speed(rpm, speed, gear, rpm_per_speed)
        return np.where(np.abs(slip_speed) > 2., np.copysign(limit, slip_speed), np.clip(moment * ratio, -limit, limit))

    def native_advance(self, rpm, speed, gear, rpm_per_speed, motor, clutch, dt, grip_moment, *, launch=False):
        """Advance MotorRot with the current driven wheels' longitudinal grip."""
        rps = (np.asarray(rpm, dtype=float) / 60).astype(np.float32)
        ratio = np.asarray(self.raw_ratios, dtype=np.float32)[gear]
        inverse = np.float32(1) / ratio
        divisor = (60 * np.asarray(self.raw_ratios, dtype=float)[gear] / rpm_per_speed).astype(np.float32)
        synchronous = (ratio * np.asarray(speed, dtype=np.float32)) / divisor
        health = np.float32(self.health)
        capacity = (np.float32(self.clutch_torque) * health) * np.asarray(clutch, dtype=np.float32)
        coupling = np.minimum(inverse * grip_moment, capacity)
        crank = inverse * ((motor * ratio) * health)
        direction = np.sign(synchronous - rps)
        inertia = np.float32(self.inertia) * np.float32(6.283185)
        next_rps = rps + ((crank + direction * coupling) * np.float32(dt)) / inertia
        clamp = ~np.asarray(launch) | (np.abs(crank) < coupling)
        overshoot = np.float32(.1)
        next_rps = np.where(clamp & (direction > 0), np.minimum(next_rps, synchronous + overshoot), next_rps)
        next_rps = np.where(clamp & (direction < 0), np.maximum(next_rps, synchronous - overshoot), next_rps)
        return np.clip(next_rps, np.float32(0), np.float32(self.curve_rpm[-1] / 60)).astype(float) * 60

    def advance(self, rpm, speed, gear, rpm_per_speed, motor, clutch, dt, *, launch=False):
        """Integrate MotorRot for the manual forward drivetrain."""
        ratio = np.asarray(self.raw_ratios)[gear]
        redline = self.curve_rpm[-1]
        capacity = clutch * self.clutch_torque * self.health
        synchronous_rpm = speed * rpm_per_speed
        direction = np.sign(synchronous_rpm - rpm)
        synchronizing = direction * np.minimum(capacity, self.synchronizing_limit / ratio)
        next_rpm = rpm + dt * (motor * self.health + synchronizing) * (60 / (2 * np.pi * self.inertia))
        # Native MotorRot permits a 0.1 rev/s overshoot when passing synchronous speed.
        clamp_sync = ~np.asarray(launch) | (np.abs(motor) < capacity)
        next_rpm = np.where((direction > 0) & clamp_sync, np.minimum(next_rpm, synchronous_rpm + 6.), next_rpm)
        next_rpm = np.where((direction < 0) & clamp_sync, np.maximum(next_rpm, synchronous_rpm - 6.), next_rpm)
        return np.clip(next_rpm, 0., redline)


@dataclass(frozen=True)
class ChassisDrive:
    mass: float
    wheel_radius: float
    aero_drag: float
    rolling_acceleration: float

    def acceleration(self, torque, speed):
        return torque / (self.wheel_radius * self.mass) - self.rolling_acceleration - self.aero_drag * speed ** 2


@dataclass(frozen=True)
class Drivetrain:
    rpm_per_speed: tuple
    clutch_release: float
    clutch_recovery: float
    clutch_target: float
    engine: Engine | None = None
    chassis: ChassisDrive | None = None
    launch_rpm: tuple[float, float] | None = None
    launch_crank_rpm: float | None = None

    def native_launch_coupling(self, rpm, speed, motor, latch, active):
        """Return the retained latch and the applied clutch on the powered first-gear path."""
        one = np.float32(1)
        start, end = (np.asarray(self.launch_rpm, dtype=float) / 60).astype(np.float32)
        ramp_end = np.float32(self.launch_crank_rpm / 60) if self.launch_crank_rpm is not None else end
        ratio = np.float32(self.engine.raw_ratios[1])
        divisor = np.float32(60 * self.engine.raw_ratios[1] / self.rpm_per_speed[1])
        synchronous = (np.asarray(speed, dtype=np.float32) / divisor) * ratio
        active = active & (synchronous < end)
        rps = (np.asarray(rpm, dtype=float) / 60).astype(np.float32)
        latch = np.asarray(latch, dtype=np.float32)
        health = np.float32(self.engine.health)
        available = (ratio * np.float32(self.engine.clutch_torque)) * health
        shaft = (motor * ratio) * health
        target = np.float32(self.clutch_target)
        full = np.clip(shaft / available, np.float32(0), target)
        establish = active & (rps >= ramp_end) & (latch == 0)
        latch = np.where(establish, full, latch)
        progress = np.where(synchronous <= start, np.float32(0),
                            one - (ramp_end - synchronous) / (ramp_end - start))
        blended = (one - latch) * progress + latch
        half = shaft / (available + available)
        coupling = np.where(latch > 0, blended, half)
        return active, latch, np.clip(np.where(establish, full, coupling), np.float32(0), target)


@dataclass(frozen=True)
class VehicleDynamics:
    steering: Steering
    drivetrain: Drivetrain
    tyre_response: tuple | None
    clutch_address: int
    pose_response: PoseResponse | None = None
    rotation_centre: tuple[float, float, float] = (0., 0., 0.)
    attitude_response: tuple | None = None
    keeps_small_rotations: bool = False

    def clutch(self, game):
        return game.tool('mem_read', addr=hex(self.clutch_address), size=4, **{'as': 'f32'})['value'][0]


def read_small_rotation_mode(game):
    if any(mod['id'] == 'fps_unlock' and mod['loaded'] for mod in game.call('mods.list')):
        return game.call('fps_unlock.status')['rotation'] == 'fixed: small rotations kept'
    return False


def read_dynamics(game, car):
    # C_Vehicle starts at C_car + 0x70. These fields were verified in both
    # SetSteer/UpdateSteeringWheels and MotorRot, including their 1.0 twins.
    vehicle = int(car['car'], 16) + 0x70
    delta = {'1.2': 0, '1.0': 0x7c}[game.build]

    def read(offset, count=1, kind='f32', *, offset10=None):
        native_offset = offset10 if delta and offset10 is not None else offset + delta
        return game.tool('mem_read', addr=hex(vehicle + native_offset), size=count * (1 if kind == 'u8' else 4),
                         **{'as': kind})['value']

    top_speed, = read(0x388)
    low_lock, high_lock, _, turn_in_low, return_low, turn_in_high, return_high = read(0x608, 7)
    direct, = read(0x4a8, kind='u8')
    raw_ratios = read(0x570, car['gear_max'] + 1)
    ratio_divisor, = read(0x5ac)
    recovery, release, _, _, target = read(0x5d4, 5)
    if not all(np.isfinite(value) and value > 0 for value in
               (top_speed, low_lock, high_lock, ratio_divisor, recovery, release, target, *raw_ratios[1:])):
        raise ValueError(f'invalid native steering or drivetrain parameters for {car["model"]}')
    linearity, = read(0x198, offset10=0x218)
    steering = Steering(top_speed, low_lock, high_lock, turn_in_low, return_low, turn_in_high, return_high,
                        bool(direct), linearity)
    m0, m1, m2, m3, r1, r2, r3 = read(0x474, 7)
    idle, = read(0x5ec)
    redline, = read(0x1f9c, offset10=0x1f18)
    inertia, = read(0x41c)
    drag, = read(0x5bc)
    capacity, = read(0x5d0)
    sync_limit, = read(0x554)
    min_throttle, = read(0x24, offset10=0x24)
    engine = None
    if 0 < idle < r1 <= r2 < r3 < redline and inertia > 0:
        engine = Engine(tuple(60 * rps for rps in (idle, r1, r2, r3, redline)), (m0, m1, m1, m2, m3),
                        inertia, drag, capacity, sync_limit, min_throttle, car['engine_health'], tuple(raw_ratios))
    mass, = read(0x5f4)
    wheel_radius, = read(0x5b0)
    drag_coefficient, frontal_area = read(0x538, 2)
    chassis = None
    if mass > 0 and wheel_radius > 0 and drag_coefficient >= 0 and frontal_area >= 0:
        # Move's ordinary dry rolling coefficients match the stock asphalt table for these tyres.
        wheels, = read(0xc38, kind='u32')
        count, = read(0x4c4, kind='u32')
        if wheels and 0 < count <= 6:
            pointers = game.tool('mem_read', addr=hex(wheels), size=count * 4, **{'as': 'u32'})['value']
            coefficients = []
            for pointer in pointers:
                if not pointer:
                    continue
                tyre = game.tool('mem_read', addr=hex(pointer + 0xe0), size=0x30, **{'as': 'f32'})['value']
                if tyre[-1] > 0:
                    coefficients.append(tyre[0] / tyre[-1])
            if len(coefficients) == count and all(np.isfinite(value) and 0 <= value < .2 for value in coefficients):
                chassis = ChassisDrive(mass, wheel_radius, .65 * drag_coefficient * frontal_area / mass,
                                       9.81 * sum(coefficients) / count)
    launch_start, launch_end = read(0x5c4, 2)
    launch_rpm = (60 * launch_start, 60 * launch_end) if 0 < launch_start < launch_end else None
    # In 1.0 Tick uses the torque curve's first knee to latch and ramp the clutch.
    launch_crank_rpm = 60 * r1 if game.build == '1.0' and launch_rpm and r1 > launch_start else None
    drivetrain = Drivetrain(tuple(60 * ratio / ratio_divisor for ratio in raw_ratios), release, recovery,
                            target, engine, chassis, launch_rpm, launch_crank_rpm)
    model = car['model'].lower().split('_mml', 1)[0]
    pose_response = POSE_RESPONSE.get(model)
    if pose_response and pose_response.full_grip_slip_sine:
        split, = read(0x62c)
        # Average the inner and outer front-wheel directions for the two-axle model.
        pose_response = replace(pose_response, front_steer_scale=1. - .5 * np.clip(split / low_lock, 0., 1.))
    # Move transforms this body-space point into its world-space rotation centre.
    rotation_centre = tuple(read(0x3f8, 3))
    if not all(np.isfinite(rotation_centre)) or np.linalg.norm(rotation_centre) > 5.:
        raise ValueError(f'invalid native rotation centre for {car["model"]}')
    return VehicleDynamics(steering, drivetrain, TYRE_RESPONSE.get(model), vehicle + 0x5dc + delta,
                           pose_response, rotation_centre, ATTITUDE_RESPONSE.get(model), read_small_rotation_mode(game))


def body_rotation(lean, pitch, lean_rate, pitch_rate, yaw_rate, dt, *, keeps_small_rotations=False):
    """Apply the native right, up and forward quaternion rotations to the body axes."""
    sin_lean, cos_lean = np.sin(lean), np.cos(lean)
    sin_pitch, cos_pitch = np.sin(pitch), np.cos(pitch)
    # Stored spring rates describe roll about the body forward and pitch about the flat right.
    flat_forward_rate = (-lean_rate - yaw_rate * sin_pitch) / cos_pitch
    upright_rate = yaw_rate * cos_pitch - flat_forward_rate * sin_pitch
    rx = -pitch_rate * cos_lean - upright_rate * sin_lean
    ry = -pitch_rate * sin_lean + upright_rate * cos_lean
    rz = -lean_rate
    half_angles = np.asarray((rx, ry, rz), dtype=np.float32) * np.float32(dt / 2)
    sx, sy, sz = np.sin(half_angles.astype(float)).astype(np.float32)
    cx, cy, cz = np.cos(half_angles.astype(float)).astype(np.float32)
    # LS3D composes the three single-precision quaternions before testing the scalar.
    w = cz * (cy * cx) + sz * (sy * sx)
    x = cz * (cy * sx) - sz * (sy * cx)
    y = cz * (sy * cx) + sz * (cy * sx)
    z = sz * (cy * cx) - cz * (sy * sx)
    rotates = keeps_small_rotations | (np.abs(w) < 1.)

    # Express the rotated forward and up in the original horizontal heading's frame.
    fx, fy, fz = 2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)
    ux, uy, uz = 2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x)
    forward_up = fy * cos_lean - fx * sin_lean
    up_up = uy * cos_lean - ux * sin_lean
    heading_change = np.arctan2(fx * cos_lean + fy * sin_lean, fz * cos_pitch - forward_up * sin_pitch)
    next_pitch = np.arcsin(np.clip(fz * sin_pitch + forward_up * cos_pitch, -1., 1.))
    next_lean = (ux * cos_lean + uy * sin_lean) * np.cos(heading_change)
    next_lean -= (uz * cos_pitch - up_up * sin_pitch) * np.sin(heading_change)
    next_lean = np.arcsin(np.clip(next_lean, -1., 1.))
    return (np.where(rotates, heading_change, 0.), np.where(rotates, next_lean, lean),
            np.where(rotates, next_pitch, pitch))


def axle_slip(angle, rotation, slip, speed, wheelbase):
    axle_rotation = rotation * wheelbase / (2 * speed)
    return angle - slip - axle_rotation, axle_rotation - slip


def cornering_drag(angle, rotation, slip, speed, wheelbase, response):
    """Longitudinal projection of the work done against lateral tyre slip."""
    front_gain, rear_gain, _, _ = response
    front, rear = axle_slip(angle, rotation, slip, np.maximum(6., speed), wheelbase)
    loss = front_gain * front ** 2 + rear_gain * rear ** 2
    # The rolling term is accounted for separately. The two-axle projection
    # uses the measured dry-asphalt scale for the aggregate contact forces.
    return np.where(speed > 6., .9 * loss, 0.)


def tyre_slip_response(slip, speed, full_grip_slip_sine):
    """Native slip magnitude multiplied by the transverse velocity capped at 1 m/s."""
    sine = np.sin(slip)
    return np.clip(sine, -full_grip_slip_sine, full_grip_slip_sine) * np.minimum(1., speed * np.abs(sine))


def lateral_rates(angle, rotation, slip, speed, wheelbase, response, *, front_arm=None):
    """Small-angle front/rear tyre slip with a low-speed kinematic limit."""
    front_gain, rear_gain, front_yaw, rear_yaw = response.gains(speed)
    rolling_speed = np.maximum(6., speed)
    front_arm = wheelbase / 2 if front_arm is None else front_arm
    front = response.front_steer_scale * angle - slip - rotation * front_arm / rolling_speed
    rear = rotation * (wheelbase - front_arm) / rolling_speed - slip
    if response.full_grip_slip_sine:
        front = tyre_slip_response(front, speed, response.full_grip_slip_sine)
        rear = tyre_slip_response(rear, speed, response.full_grip_slip_sine)
    slip_rate = (front_gain * front + rear_gain * rear) / rolling_speed - rotation
    yaw_acceleration = front_yaw * front - rear_yaw * rear
    blend = np.clip((speed - 4.) / 2., 0., 1.)
    kinematic_yaw = speed * np.tan(angle) / wheelbase
    return blend * slip_rate - (1 - blend) * slip / .15, blend * yaw_acceleration + (1 - blend) * (kinematic_yaw - rotation) / .15
