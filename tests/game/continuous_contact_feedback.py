"""Drive the fixed-step Bolt schedule continuously with next-tick steering feedback."""

from concurrent.futures import ProcessPoolExecutor
from copy import copy, deepcopy
import ctypes as ct
import json
import mmap
import os
from pathlib import Path
import tempfile
from threading import Event, Thread
import time

import numpy as np

import live_contact_forecast as live
from race_contact_dynamics import native_powered_tyre_force, wheel_contact_velocity
from race_native_pose import advance_body_pose


fixture, contact, current = live.fixture, live.contact, live.current
ROOT = live.ROOT
SCHEDULE = Path(os.environ.get('BOLT_FEEDBACK_SCHEDULE', str(live.SCHEDULE)))
F3 = ct.c_float * 3


class Wheel(ct.Structure):
    _fields_ = [(key, F3) for key in ('hub', 'ground', 'support', 'normal', 'velocity', 'rolling', 'travel')]
    _fields_ += [('spring', ct.c_float * 2), ('roughness', ct.c_float * 5), ('flags', ct.c_uint32)]


class Body(ct.Structure):
    _fields_ = [('car', ct.c_uint32)] + [(key, F3) for key in ('position', 'centre', 'velocity', 'turn')]
    _fields_ += [('axes', F3 * 3)]
    _fields_ += [(key, ct.c_float) for key in ('speed', 'rps', 'steer', 'step', 'clutch', 'launch_latch')]
    _fields_ += [('gear', ct.c_int32), ('effective_gear', ct.c_int32), ('gearbox_flags', ct.c_uint32),
                 ('wheel_count', ct.c_uint32), ('wheels', Wheel * 16)]


class Stream(ct.Structure):
    _fields_ = [('version', ct.c_uint32), ('active', ct.c_int32), ('state_sequence', ct.c_int32),
                ('input_sequence', ct.c_int32), ('for_state', ct.c_int32), ('steering', ct.c_float),
                ('pending_applied', ct.c_uint32), ('pending_steering', ct.c_float),
                ('applied', ct.c_uint32), ('last_steering', ct.c_float), ('state_qpc', ct.c_int64), ('body', Body),
                ('accelerator', ct.c_float), ('pending_accelerator', ct.c_float), ('last_accelerator', ct.c_float)]


k32 = ct.WinDLL('kernel32', use_last_error=True)
k32.OpenEventW.argtypes = (ct.c_uint32, ct.c_int, ct.c_wchar_p)
k32.OpenEventW.restype = ct.c_void_p
k32.WaitForSingleObject.argtypes = (ct.c_void_p, ct.c_uint32)
k32.WaitForSingleObject.restype = ct.c_uint32
k32.CloseHandle.argtypes = (ct.c_void_p,)
qpc_frequency = ct.c_int64()
k32.QueryPerformanceFrequency(ct.byref(qpc_frequency))
STEP = .016
STEERING_COST = float(os.getenv('BOLT_STEERING_COST', '.12'))
SLEW_COST = float(os.getenv('BOLT_STEERING_SLEW_COST', '.8'))
PREVIEW_TICKS = int(os.getenv('BOLT_STEERING_PREVIEW_TICKS', '12'))
CONTACT_SLOPES = os.getenv('BOLT_STEERING_CONTACT_SLOPES', '1') == '1'
OBSERVED_STEPS = int(os.getenv('BOLT_STEERING_OBSERVED_IMPULSE', '2' if PREVIEW_TICKS >= 2 else '0'))
if OBSERVED_STEPS not in (0, 1, 2) or OBSERVED_STEPS > PREVIEW_TICKS:
    raise ValueError('observed impulse count must be 0, 1 or 2 within the steering preview')
ACTIVE_CONTACT = os.getenv('BOLT_STEERING_ACTIVE_CONTACT', '0') == '1'
ACCELERATOR_CONTROL = os.getenv('BOLT_ACCELERATOR_CONTROL', '0') == '1'
CLUTCH_MODE = os.getenv('BOLT_CLUTCH_CHALLENGE', '0')
if CLUTCH_MODE not in ('0', '1', 'mixed'):
    raise ValueError('clutch challenge must be 0, 1 or mixed')
CLUTCH_CHALLENGE = CLUTCH_MODE != '0'
CLUTCH_ISOLATED = CLUTCH_MODE == '1'
LONGITUDINAL_WEIGHT = float(os.getenv('BOLT_STEERING_LONGITUDINAL_WEIGHT', '0'))
if not np.isfinite(LONGITUDINAL_WEIGHT) or LONGITUDINAL_WEIGHT < 0.:
    raise ValueError('longitudinal steering weight must be finite and nonnegative')
if LONGITUDINAL_WEIGHT and not (ACTIVE_CONTACT and CLUTCH_MODE == 'mixed'):
    raise ValueError('longitudinal steering comparison requires active contact and the mixed clutch challenge')
POSE_PREVIEW = os.getenv('BOLT_STEERING_POSE_PREVIEW', '0') == '1'
if POSE_PREVIEW and not LONGITUDINAL_WEIGHT:
    raise ValueError('pose preview comparison requires longitudinal steering cost')
FOURTH_STEP = os.getenv('BOLT_STEERING_FOURTH_STEP', '0') == '1'
if FOURTH_STEP and (not LONGITUDINAL_WEIGHT or POSE_PREVIEW or PREVIEW_TICKS < 4):
    raise ValueError('fourth-step comparison requires joint steering with a preview of at least four steps')
CANDIDATE_FOURTH = os.getenv('BOLT_STEERING_CANDIDATE_FOURTH', '0') == '1'
if CANDIDATE_FOURTH and not FOURTH_STEP:
    raise ValueError('candidate comparison requires the fourth-step preview')
MINIMAX_PEAK = os.getenv('BOLT_STEERING_MINIMAX_PEAK', '0') == '1'
if MINIMAX_PEAK and (not LONGITUDINAL_WEIGHT or POSE_PREVIEW or FOURTH_STEP):
    raise ValueError('minimax comparison requires the three-step joint policy')
LONGITUDINAL_FORCE = os.getenv('BOLT_STEERING_LONGITUDINAL_FORCE', '0') == '1'
if LONGITUDINAL_FORCE and (not LONGITUDINAL_WEIGHT or not CONTACT_SLOPES or POSE_PREVIEW
                           or FOURTH_STEP or MINIMAX_PEAK or PREVIEW_TICKS < 4):
    raise ValueError('longitudinal force comparison requires native slopes and a three-step joint solve')
LIVE_REAR_SLOPES = os.getenv('BOLT_STEERING_LIVE_REAR_SLOPES', '0') == '1'
if LIVE_REAR_SLOPES and not LONGITUDINAL_FORCE:
    raise ValueError('live rear slope comparison requires the longitudinal force preview')
RETAIN_REAR_SLOPES = os.getenv('BOLT_STEERING_RETAIN_REAR_SLOPES', '0') == '1'
if RETAIN_REAR_SLOPES and not LIVE_REAR_SLOPES:
    raise ValueError('retaining rear slopes requires the live rear slope preview')
FAST_FALLBACK = os.getenv('BOLT_STEERING_FAST_FALLBACK', '0') == '1'
CLUTCH_CHALLENGE_TICK = 464
if CLUTCH_CHALLENGE and not ACCELERATOR_CONTROL:
    raise ValueError('the clutch challenge requires accelerator control')
if ACTIVE_CONTACT and (OBSERVED_STEPS != 2 or PREVIEW_TICKS < 3):
    raise ValueError('active contact requires two observed impulses and a three-tick preview')
CORRECTION_LIMIT = .14


def body_state(body):
    return {**{key: getattr(body, key) for key in ('position', 'centre', 'velocity', 'speed', 'rps', 'gear',
                                                  'clutch', 'launch_latch', 'gearbox_flags')},
            'angular_velocity': body.turn, 'axes': [body.axes[1], body.axes[2], body.axes[0]],
            'steer_angle': body.steer, 'gear_effective': body.effective_gear,
            'wheels': [{**{key: getattr(wheel, key) for key in ('hub', 'ground', 'normal', 'velocity', 'rolling', 'roughness')},
                        'travel_since_ray': wheel.travel, 'load_n': wheel.spring[0], 'length_m': wheel.spring[1]}
                       for wheel in body.wheels[:body.wheel_count]]}


def select_wheels(game, car):
    wheels = [int(wheel['wheel'], 16) for wheel in car['wheels']]
    seed = 583863 if current.making_reference or CLUTCH_ISOLATED else 993749
    assert game.call('bolt_roughness_control.select', wheels=wheels, seed=seed)


def snapshot(game, car, road, dynamics):
    if CLUTCH_CHALLENGE:
        # SaveVehicleState omits the displacement accumulated by each wheel
        # since its last ray. Match those caches on the paused release state.
        addresses = [hex(int(wheel['wheel'], 16) + 0x70) for wheel in car['wheels']]

        def read_travel(addr):
            return game.tool('mem_read', addr=addr, size=12, **{'as': 'u32'})['value']

        travel = [read_travel(addr) for addr in addresses]
        replaced = 0
        if current.making_reference:
            current.clutch_release_travel = travel
        else:
            for addr, actual, target in zip(addresses, travel, current.clutch_release_travel, strict=True):
                if actual != target:
                    assert read_travel(addr) == actual, addr
                    game.tool('mem_write', addr=addr, values=target, **{'as': 'u32'})
                    assert read_travel(addr) == target, addr
                    replaced += 1
        release = game.call('car.contact_state')
        del release['car']
        current.clutch_releases.append({'state': release, 'travel_replaced': replaced})
    return live.snapshot(game, car, road, dynamics)


def forecasts(model, segments):
    baseline = contact.predict(deepcopy(model), segments)
    if current.pass_index == 0 and not ACCELERATOR_CONTROL:
        return baseline, baseline, []
    current.forecast = tuple(part.copy() for part in baseline)
    return current.forecast, baseline, []


def expanded(segments):
    for segment in segments:
        held, pressed = segment.get('held', {}), segment.get('pressed', {})
        steering = held.get('Steer Right', 0.) - held.get('Steer Left', 0.)
        shift = bool(pressed.get('Gear Up')) - bool(pressed.get('Gear Down'))
        for tick in range(segment['ticks']):
            yield steering, held['Accelerate'], shift if tick == 0 else 0


def slip_at(power):
    gear = power.gear[0]
    return power.native.engine.native_slip_speed(power.rpm[0], power.speed[0], gear, power.ratios[gear])


def pedal_probe(model, command, shift):
    candidate = copy(model)
    candidate.power = deepcopy(model.power)
    candidate.advance_body(command, shift, STEP)
    return candidate


def match_clutch_branch(model, scheduled, shift, target):
    full_slip = slip_at(pedal_probe(model, scheduled, shift).power)
    if full_slip <= 2.:
        return scheduled
    lower = max(0., scheduled - .12)
    lower_slip = slip_at(pedal_probe(model, lower, shift).power)
    if not 0. <= lower_slip < 2.:
        return scheduled
    target = max(lower_slip, min(target, 1.9998))
    command = ct.c_float(lower + (scheduled - lower) * (target - lower_slip) / (full_slip - lower_slip)).value
    return command if 0. <= slip_at(pedal_probe(model, command, shift).power) <= 2. else scheduled


def wheel_force_slopes(model, rows, moves, forward, right, angles, yaw, speed):
    """Local planar derivatives of the native tyre law along a measured reference."""
    setup, chassis = model.setup, model.chassis
    entry = np.maximum(0, np.arange(len(rows)) - 1)
    cached = angles[np.maximum(0, entry - 1), None]
    split = setup.steered * (1 - setup.steering_split * (cached * setup.mounts[:, 0] < 0))
    velocity = np.array([row['after_native']['velocity'] for row in rows])[entry][:, [0, 2]]
    velocity_side = np.sum(velocity * right[entry], axis=1)
    velocity_forward = np.sum(velocity * forward[entry], axis=1)
    loads = np.array([row['wheels_load_n_compression_m_flags'] for row in rows])[entry, :, 0]
    # Use the static hub lever in this reduced planar plant. The full forecast
    # still uses the native snapshot's actual wheel axes, levers and contacts.
    arm = (setup.mounts - model.dynamics.rotation_centre)[:, [0, 2]]
    epsilon = np.array([.030, .0015, .015, .0025])
    perturb = np.diag(epsilon)
    dv, dh, dy, ds = np.r_[-perturb, perturb].T[..., None]
    c, s = np.cos(dh), np.sin(dh)
    x, z = c * arm[:, 0] + s * arm[:, 1], c * arm[:, 1] - s * arm[:, 0]
    rotation = yaw[entry, None, None] + dy
    slip_x = (velocity_side[:, None, None] + dv) + rotation * z
    slip_z = velocity_forward[:, None, None] - rotation * x
    tangential = np.stack((slip_x, np.zeros_like(slip_x), slip_z), axis=-1)
    wheel_angle = cached[:, None] * split[:, None] + ds * split[:, None] + dh
    rolling = np.stack((np.sin(wheel_angle), np.zeros_like(wheel_angle), np.cos(wheel_angle)), axis=-1)
    gear = np.array([row['gear_effective'] for row in rows])[entry]
    rpm = np.array([row['rpm'] for row in rows])[entry]
    throttle = np.array([move[1] for move in moves])
    drive = model.power.native
    torque = drive.engine.native_wheel_torque(rpm, speed[entry], gear, model.power.ratios[gear], throttle,
                                              drive.clutch_target)
    thrust = torque[:, None] * setup.driven / (setup.driven.sum() * setup.radius)
    loads = np.broadcast_to(loads[:, None], slip_x.shape)
    lateral_limit = np.minimum(setup.force_limit, setup.lateral_grip * loads)
    longitudinal_limit = np.minimum(setup.force_limit, setup.longitudinal_grip * loads)
    tyre = native_powered_tyre_force(tangential, rolling, loads, thrust[:, None], setup.rolling_distance / setup.radius,
                                    longitudinal_limit, lateral_limit, setup.full_grip_sine)
    lateral = tyre[..., 0].sum(axis=-1) / chassis.mass
    rotation = (tyre[..., 0] * z - tyre[..., 2] * x).sum(axis=-1) * chassis.inverse_inertia[1]
    longitudinal = tyre[..., 2].sum(axis=-1) / chassis.mass
    driven_longitudinal = tyre[..., setup.driven, 2].sum(axis=-1) / chassis.mass
    response = np.stack((lateral, rotation, longitudinal, driven_longitudinal), axis=1)
    return (response[..., 4:] - response[..., :4]) / (2 * epsilon)


class SteeringPreview:
    """Time-varying lateral feedback with the two-stage native steering state."""

    def __init__(self, model, rows, moves, longitudinal_weight=0., pose_preview=False, fourth_step=False,
                 candidate_fourth=False, minimax_peak=False, longitudinal_force=False, live_rear_slopes=False,
                 retain_rear_slopes=False):
        self.position = np.array([row['position_after_native'] for row in rows])[:, [0, 2]]
        forward = np.array([row['forward_after_native'] for row in rows])[:, [0, 2]]
        forward /= np.linalg.norm(forward, axis=1)[:, None]
        self.forward = forward
        self.longitudinal_weight = longitudinal_weight
        self.pose_preview = pose_preview
        self.fourth_step = fourth_step
        self.candidate_fourth = candidate_fourth
        self.minimax_peak = minimax_peak
        self.minimax_selection = []
        self.longitudinal_force = longitudinal_force
        self.live_rear_slopes = live_rear_slopes
        self.retain_rear_slopes = retain_rear_slopes
        self.right = forward[:, [1, 0]] * [1, -1]
        velocity = np.array([row['after_native']['velocity'] for row in rows])
        self.velocity = velocity[:, [0, 2]]
        self.yaw = -np.array([row['after_native']['turn'][1] for row in rows])
        if pose_preview:
            self.rotation_offset = model.dynamics.rotation_centre
            up = np.asarray([row['up_after_native'] for row in rows])
            facing = np.asarray([row['forward_after_native'] for row in rows])
            axes = np.stack((np.cross(up, facing), up, facing), axis=1)
            turn = np.array([row['after_native']['turn'] for row in rows])
            self.pivot_velocity = np.cross(turn, self.rotation_offset @ axes)[:, [0, 2]]
        self.angle = np.array([row['steering_angle_rad'] for row in rows])
        self.steering = model.dynamics.steering
        self.speed = np.linalg.norm(velocity, axis=1)
        gears = np.array([row['gear_effective'] for row in rows])
        rpm = np.array([row['rpm'] for row in rows])
        self.shaft_slip = model.power.native.engine.native_slip_speed(rpm, self.speed, gears, model.power.ratios[gears])
        self.commands = np.array([move[0] for move in moves])
        native_slopes = (wheel_force_slopes(model, rows, moves, forward, self.right, self.angle, self.yaw, self.speed)
                         if CONTACT_SLOPES else None)
        limits = np.clip(self.commands[:, None] + [-CORRECTION_LIMIT, CORRECTION_LIMIT], -1., 1.)
        entry_speed = np.r_[self.speed[0], self.speed[:-1]]
        if longitudinal_force:
            self.long_force_slopes = np.zeros((len(rows), 6))
            blend = np.clip((entry_speed - 6.) / 6., 0., 1.)
            self.long_force_slopes[:, [1, 2, 3, 5]] = native_slopes[:, 2] * blend[:, None]
            if live_rear_slopes:
                self.driven_long_slopes = native_slopes[:, 3][:, [0, 2]]
        self.target_bounds = self.steering.native_target(limits, entry_speed[:, None])
        front, rear = (model.setup.mounts[mask, 2].mean() - model.dynamics.rotation_centre[2]
                       for mask in (model.setup.steered, ~model.setup.steered))
        self.gain = np.zeros((len(rows), 6))
        self.state = np.empty((len(rows), 6, 6))
        self.value = np.empty((len(rows) + 1, 6, 6))
        self.cost = np.array([1., .008, .20, .003, .02, .02])
        cost = np.diag(self.cost)
        future = cost.copy()
        # Errors are lateral position, lateral velocity, heading, yaw rate,
        # the actual scalar steer angle and the angle in the prepared contact.
        # The current solve uses the latter. Contact preparation copies the
        # scalar angle before the actuator can apply this tick's new request.
        control = np.array([0., 0., 0., 0., 1., 0.])
        # Penalize changes in steering error, preserving scheduled changes
        # along the reference even when correction needs to be less abrupt.
        slew = SLEW_COST * control
        cost += np.outer(slew, control)
        for i in range(len(rows) + 63, -1, -1):
            k = min(i, len(rows) - 1)
            rolling = max(3., entry_speed[k])
            front_force, rear_force, front_yaw, rear_yaw = model.dynamics.pose_response.gains(rolling)
            front_slip = np.array([0., -1 / rolling, 1., -front / rolling, 0.,
                                   1 - model.setup.steering_split / 2])
            rear_slip = np.array([0., -1 / rolling, 1., -rear / rolling, 0., 0.])
            lateral = front_force * front_slip + rear_force * rear_slip
            yaw_rate = front_yaw * front_slip - rear_yaw * rear_slip
            if native_slopes is not None:
                blend = np.clip((rolling - 6.) / 6., 0., 1.)
                cols = [1, 2, 3, 5]
                lateral[cols] += blend * (native_slopes[k, 0] - lateral[cols])
                yaw_rate[cols] += blend * (native_slopes[k, 1] - yaw_rate[cols])
            state = np.eye(6)
            state[1] += STEP * lateral
            state[3] += STEP * yaw_rate
            state[0] += STEP * state[1]
            state[2] += STEP * state[3]
            state[4] = 0.
            state[5] = [0., 0., 0., 0., 1., 0.]
            if i == len(rows) - 1:
                self.value[-1] = future
            response = control @ future
            linear = response @ state - slew
            gain = linear / (STEERING_COST + SLEW_COST + response @ control)
            future = cost + state.T @ future @ state - np.outer(linear, gain)
            future = (future + future.T) * .5
            self.gain[k] = gain
            self.state[k] = state
            self.value[k] = future

    def reachable(self, tick, angle, entry_speed=None, exit_speed=None):
        targets = self.target_bounds[tick]
        speed = self.speed[tick]
        if entry_speed is not None:
            scheduled = self.commands[tick]
            limits = np.clip([scheduled - CORRECTION_LIMIT, scheduled + CORRECTION_LIMIT], -1., 1.)
            targets = self.steering.native_target(limits, entry_speed)
            speed += entry_speed - self.speed[tick - 1]
        if exit_speed is not None:
            speed = exit_speed
        return self.steering.native_advance(np.asarray(angle)[..., None], targets, speed, STEP)

    def preview(self, tick, error, speed, scalar_angle, observed, active_response, *, audit=None):
        """Search reachable first angles and score their clamped continuation."""
        low, high = self.reachable(tick, scalar_angle, speed, observed[0][1] if observed else None)
        desired = self.angle[tick] - self.gain[tick] @ error
        first = np.r_[np.clip(desired, low, high), np.linspace(low, high, 9)]
        response = active_response(first) if active_response is not None else (None, None, None)
        active_state, longitudinal, fourth = response[:3]
        rear_adjustment = response[3] if len(response) > 3 else None
        terminal = min(tick + PREVIEW_TICKS, len(self.angle))
        state = np.broadcast_to(error, (len(first), len(error)))
        cost = np.zeros(len(first))
        peak = np.zeros(len(first))
        force_preview = self.longitudinal_force and longitudinal is not None and longitudinal.shape[1] > 1
        if force_preview:
            along = longitudinal[:, 0].copy()
            along_speed = (longitudinal[:, 1] - along) / STEP
        angle = first
        for j in range(tick, terminal):
            ahead = j - tick
            if j > tick:
                previous_speed = observed[ahead - 1][1] if ahead <= len(observed) else None
                exit_speed = observed[ahead][1] if ahead < len(observed) else None
                bounds = self.reachable(j, self.angle[j - 1] + state[:, 4], previous_speed, exit_speed)
                desired = self.angle[j] - state @ self.gain[j]
                angle = np.clip(desired, bounds[:, 0], bounds[:, 1])
            control = angle - self.angle[j]
            cost += (state * state) @ self.cost + STEERING_COST * control ** 2
            cost += SLEW_COST * (control - state[:, 4]) ** 2
            if force_preview and ahead > 2:
                acceleration = state @ self.long_force_slopes[j]
                if rear_adjustment is not None:
                    weight = 1. if self.retain_rear_slopes else (terminal - j) / (terminal - tick - 3)
                    acceleration += weight * (state[:, [1, 3]] @ rear_adjustment)
                along_speed += STEP * acceleration
                along += STEP * along_speed
                longitudinal[:, ahead - 2] = along
            state = state @ self.state[j].T
            if ahead < len(observed):
                # The new steering request cannot change this pose or impulse.
                state[:, :4] = observed[ahead][0]
            elif ahead == 2 and active_state is not None:
                state[:, :4] = active_state
            elif ahead == 3 and fourth is not None:
                state[:, :4] += fourth
            state[:, 4] = control
            if audit is not None:
                audit['angles'].append(angle.copy())
            if longitudinal is not None and ahead >= 2:
                peak = np.maximum(peak, state[:, 0] ** 2 + longitudinal[:, ahead - 2] ** 2)
                if audit is not None and 'positions' in audit:
                    audit['positions'].append(np.column_stack((state[:, 0], longitudinal[:, ahead - 2])))
        cost += np.sum((state @ self.value[terminal]) * state, axis=1)
        if longitudinal is not None:
            longitudinal_cost = self.longitudinal_weight * np.sum(longitudinal ** 2, axis=1)
            original_limit = peak[np.argmin(cost)]
            joint_cost = cost + longitudinal_cost
            if audit is not None:
                audit['peaks'] = np.sqrt(peak)
            if self.minimax_peak:
                original = np.argmin(np.where(peak <= original_limit, joint_cost, np.inf))
                original_peak = np.sqrt(peak[original])
                best_peak = max(.001, np.sqrt(peak.min()))
                # A small modeled change can be smaller than the road
                # coordinate's float32 spacing. Preserve the joint choice
                # unless another candidate reduces the peak by 0.15 mm.
                selected = original
                if original_peak - best_peak > .00015:
                    limit = min(original_peak - .00015, best_peak + .00015)
                    selected = np.argmin(np.where(peak <= limit ** 2, joint_cost, np.inf))
                self.minimax_selection.append((first[original] != first[selected],
                                               np.sqrt(peak[selected]) - original_peak))
                return first[selected]
            cost = np.where(peak <= original_limit, joint_cost, np.inf)
        return first[np.argmin(cost)]

    def body_error(self, i, position, axes, velocity, turn):
        right = self.right[i]
        return np.stack(((position[..., [0, 2]] - self.position[i]) @ right,
                         (velocity[..., [0, 2]] - self.velocity[i]) @ right,
                         axes[..., 2, :][..., [0, 2]] @ right, -turn[..., 1] - self.yaw[i]), axis=-1)

    def longitudinal_preview(self, i, position, axes, velocity, turn):
        forward = self.forward[i]
        displacement = position[..., [0, 2]] - self.position[i]
        speed_difference = velocity[..., [0, 2]] - self.velocity[i]
        remaining = min(PREVIEW_TICKS - 2, len(self.angle) - i)
        elapsed = STEP * np.arange(remaining)
        if self.pose_preview:
            # The origin moves as the body rotates about its centre of mass.
            # Use the measured angular response for the short preview.
            pivot = np.cross(turn, self.rotation_offset @ axes)[:, [0, 2]]
            rate = speed_difference + pivot - self.pivot_velocity[i]
            projected = displacement[:, None, :] + rate[:, None, :] * elapsed[None, :, None]
            return np.sum(projected * self.forward[i:i + remaining], axis=-1)
        # Propagate the immediate candidate-dependent speed difference over
        # the remaining preview, with the same gas and shift schedule.
        return (displacement @ forward)[:, None] + (speed_difference @ forward)[:, None] * elapsed

    def error(self, i, model, cached_angle):
        body = self.body_error(i, model.position, model.axes, model.velocity, model.angular_velocity)
        return np.r_[body, model.steer_angle - self.angle[i], cached_angle - self.angle[max(0, i - 1)]]

    def rear_slope_adjustment(self, tick, model, throttle):
        """Re-anchor lateral-speed and yaw derivatives on the prepared driven contacts."""
        speed = model.power.speed[0]
        if speed < 6.:
            return None
        setup, wheels, power = model.setup, model.contacts, model.power
        driven = setup.driven
        gear = power.gear
        torque = power.native.engine.native_wheel_torque(
            power.rpm, power.speed, gear, power.ratios[gear], throttle, power.clutch)
        radius = setup.radius[driven].astype(np.float32)
        right_x, right_z = self.right[tick]
        right = np.array([right_x, 0., right_z], dtype=np.float32)
        epsilon = np.array([.030, .015], dtype=np.float32)
        perturb = np.diag(epsilon)
        dv, dy = np.r_[-perturb, perturb].T
        velocity = model.velocity + dv[:, None] * right
        turn = model.angular_velocity + dy[:, None] * np.array([0., -1., 0.], dtype=np.float32)
        slip = wheel_contact_velocity(velocity, turn, wheels.hubs[driven] - model.centre, wheels.normals[driven])
        load = np.broadcast_to(wheels.load[driven].astype(np.float32), slip.shape[:-1])
        lateral_cap = np.minimum(np.float32(setup.force_limit), np.float32(setup.lateral_grip) * load)
        longitudinal_cap = model._longitudinal_grip(load)
        force = native_powered_tyre_force(
            slip, wheels.rolling[driven], load, (np.float32(torque[0]) / np.float32(driven.sum())) / radius,
            np.float32(setup.rolling_distance) / radius, longitudinal_cap, lateral_cap, setup.full_grip_sine)
        acceleration = (force.sum(axis=1)[:, [0, 2]] @ self.forward[tick]) / model.chassis.mass
        current = (acceleration[2:] - acceleration[:2]) / (2 * epsilon)
        return np.clip((speed - 6.) / 6., 0., 1.) * (current - self.driven_long_slopes[tick])

    def fourth_residual(self, tick, model, entry_speed, next_angle, previous_body, moves):
        model.finish_step(moves[tick - 1][0], entry_speed, STEP)
        _, throttle, shift = moves[tick]
        model.advance_body(throttle, shift, STEP)
        nominal = np.r_[previous_body, model.steer_angle - self.angle[tick - 1], next_angle - self.angle[tick - 2]]
        exact = self.error(tick, model, next_angle)[:4]
        return exact - self.state[tick, :4] @ nominal

    def accelerator(self, tick, model, scheduled, shift):
        """Keep the next clutch impulse on the reference torque branch."""
        speed = float(model.power.speed[0])
        if tick == 0 or speed < 8. or scheduled == 0.:
            return scheduled
        target_slip = self.shaft_slip[tick]
        crossing = 0. <= target_slip <= 2. and (self.shaft_slip[tick - 1] > 2. or target_slip >= 1.95)
        return match_clutch_branch(model, scheduled, shift, target_slip) if crossing else scheduled

    def correct(self, tick, error, speed, scalar_angle, observed, active_response=None, *, fast=False):
        scheduled = self.commands[tick]
        if error is None:
            return scheduled
        if fast:
            bounds = self.reachable(tick, scalar_angle, speed)
            angle = np.clip(self.angle[tick] - self.gain[tick] @ error, *bounds)
        else:
            angle = (self.preview(tick, error, speed, scalar_angle, observed, active_response) if PREVIEW_TICKS else
                     self.angle[tick] - self.gain[tick] @ error)
        command = angle / float(self.steering.native_target(1., speed))
        return max(-1., scheduled - CORRECTION_LIMIT, min(1., scheduled + CORRECTION_LIMIT, command))


def publish_controls(shared, sequence, command, throttle):
    if shared.state_sequence != sequence or not shared.active:
        return False
    shared.input_sequence += 1
    shared.for_state = sequence
    shared.steering = command
    shared.accelerator = throttle
    shared.input_sequence += 1
    return True


def worker(mapping, wake, model, moves, controller, output, telemetry, pedals, ready, stop):
    shared = Stream.from_buffer(mapping)
    try:
        sequence = 0
        fixed_steering = CLUTCH_ISOLATED or controller is None
        observed_steps = 0 if fixed_steering else OBSERVED_STEPS
        previous_tick, previous_angle = -1, model.steer_angle
        while shared.active and not stop.is_set():
            next_sequence = shared.state_sequence
            if next_sequence == sequence or next_sequence & 1:
                k32.WaitForSingleObject(wake, 100)
                continue
            start = time.perf_counter()
            sample = Stream.from_buffer_copy(mapping)
            if next_sequence != shared.state_sequence:
                continue
            sequence = next_sequence
            tick = sequence // 2 - 1
            state_time = sample.state_qpc / qpc_frequency.value
            telemetry['sample_time'][tick] = state_time
            if LONGITUDINAL_WEIGHT:
                telemetry['native_body'][tick] = bytes(sample.body)
            if tick:
                telemetry['steering'][tick - 1] = sample.last_steering
                if pedals:
                    telemetry['accelerator'][tick - 1] = sample.last_accelerator
                if sample.applied and telemetry['refined'].get(tick - 1) == sample.last_steering:
                    telemetry['refined_used'] += 1
            if tick >= len(moves):
                stop.set()
                break
            model.reanchor(body_state(sample.body))
            scheduled, throttle, shift = moves[tick]
            if pedals:
                if controller is not None:
                    throttle = controller.accelerator(tick, model, throttle, shift)
                elif tick == CLUTCH_CHALLENGE_TICK:
                    throttle = match_clutch_branch(model, throttle, shift, 1.9998)
                telemetry['predicted_accelerator'][tick] = throttle
            cached_angle = previous_angle if tick == previous_tick + 1 else model.steer_angle
            speed = float(model.power.speed[0])
            scalar_angle = model.steer_angle
            previous_angle, previous_tick = scalar_angle, tick
            error = (controller.error(tick - 1, model, cached_angle)
                     if not fixed_steering and tick and speed >= 2. else None)
            observed = []
            active_response = None
            second = observed_steps == 2 and tick + 1 < len(moves)
            if observed_steps == 2:
                first_command = controller.correct(tick, error, speed, scalar_angle, (), fast=FAST_FALLBACK)
                publish_controls(shared, sequence, first_command, throttle)
                sent = time.perf_counter()
            if observed_steps:
                model.advance_body(throttle, shift, STEP)
                observed.append((controller.error(tick, model, cached_angle)[:4], model.power.speed[0]))
                if second:
                    # Preparing the next contacts precedes the scalar steering
                    # update. That cached geometry completely determines the
                    # next impulse, so the placeholder angle cannot affect it.
                    model.finish_step(scheduled, speed, STEP)
                    first_body = model.position[[0, 2]], model.heading
                    first_wheels = model.contacts.ground.tolist()
                    _, next_throttle, next_shift = moves[tick + 1]
                    second_entry_speed = model.advance_body(next_throttle, next_shift, STEP)
                    observed.append((controller.error(tick + 1, model, scalar_angle)[:4], model.power.speed[0]))
                    telemetry['two_tick_positions'][tick + 1] = model.position[[0, 2]]
                    if ACTIVE_CONTACT and error is not None and tick + 2 < len(moves):
                        def active_response(angles):
                            lock = float(controller.steering.native_target(1., speed))
                            commands = np.r_[angles / lock, first_command].astype(np.float32)
                            targets = controller.steering.native_target(commands, speed)
                            achieved = controller.steering.native_advance(scalar_angle, targets, observed[0][1], STEP)
                            fourth = None
                            continue_first = (controller.fourth_step and tick + 3 < len(moves) and
                                              time.perf_counter() - state_time < .009)
                            if continue_first:
                                model.steer_angle = achieved[0]
                                next_command = moves[tick + 1][0]
                                model.finish_step(next_command, second_entry_speed, STEP)
                                next_angle = model.steer_angle
                                third_entry_speed = model.power.speed[0]
                                alternative = None
                                if controller.candidate_fourth:
                                    alternative_index = np.argmax(abs(achieved[:-1] - achieved[0]))
                                    angle_range = achieved[alternative_index] - achieved[0]
                                    if angle_range:
                                        alternative = copy(model)
                                        alternative.power = deepcopy(model.power)
                            else:
                                model.prepare_contacts(STEP)
                            _, third_throttle, third_shift = moves[tick + 2]
                            rear_adjustment = (controller.rear_slope_adjustment(tick + 2, model, third_throttle)
                                               if controller.live_rear_slopes else None)
                            if rear_adjustment is not None:
                                telemetry['rear_slope_adjustment'].append(rear_adjustment)
                            states = model.steering_responses(achieved, third_throttle, third_shift, STEP,
                                                              continue_first=continue_first)
                            body = controller.body_error(tick + 2, *states)
                            candidate_positions = states[0][:, [0, 2]]
                            telemetry['active_candidates'][tick] = dict(zip(commands.tolist(), candidate_positions))
                            if continue_first:
                                fourth_tick = tick + 3
                                fourth = controller.fourth_residual(fourth_tick, model, third_entry_speed,
                                                                    next_angle, body[0], moves)
                                telemetry['fourth_residual'].append(fourth)
                                telemetry['fourth_nominal'][tick] = (commands[0], next_angle, model.position)
                                if alternative is not None:
                                    age = time.perf_counter() - state_time
                                    telemetry['fourth_candidate_age'].append(age * 1000)
                                if alternative is not None and age < .013:
                                    target = controller.steering.native_target(next_command, second_entry_speed)
                                    alt_next_angle = controller.steering.native_advance(
                                        achieved[alternative_index], target, third_entry_speed, STEP)
                                    alternative.steer_angle = alt_next_angle
                                    response = tuple(part[alternative_index] for part in states)
                                    alternative.continue_steering_response(response, third_throttle, third_shift, STEP)
                                    alt_fourth = controller.fourth_residual(fourth_tick, alternative, third_entry_speed,
                                                                            alt_next_angle, body[alternative_index], moves)
                                    adjustment = alt_fourth - fourth
                                    fraction = np.clip((achieved[:-1] - achieved[0]) / angle_range, 0., 1.)
                                    fourth = fourth + fraction[:, None] * adjustment
                                    telemetry['fourth_candidate_adjustment'].append(adjustment)
                                    telemetry['fourth_alternative'][tick] = (
                                        commands[alternative_index], alt_next_angle, alternative.position)
                            return (body[:-1],
                                    controller.longitudinal_preview(tick + 2, *states)[:-1]
                                    if controller.longitudinal_weight else None, fourth, rear_adjustment)
            command = (scheduled if fixed_steering else
                       controller.correct(tick, error, speed, scalar_angle, observed, active_response))
            if observed_steps == 2:
                requested = ct.c_float(command).value
                if requested != ct.c_float(first_command).value and publish_controls(shared, sequence, command, throttle):
                    telemetry['refined'][tick] = requested
            else:
                publish_controls(shared, sequence, command, throttle)
                sent = time.perf_counter()
            telemetry['sent_ms'].append((sent - start) * 1000)
            if tick:
                telemetry['delivery_ms'].append((sent - telemetry['sample_time'][tick]) * 1000)
            if not second:
                if observed_steps:
                    model.finish_step(command, speed, STEP)
                else:
                    model.step(command, throttle, shift, STEP)
                first_body = model.position[[0, 2]], model.heading
                first_wheels = model.contacts.ground.tolist()
            output[0][tick + 1] = ((tick + 1) * STEP, *first_body)
            output[1][tick] = first_wheels
            telemetry['forecast_ticks'].append(tick)
            telemetry['compute_ms'].append((time.perf_counter() - start) * 1000)
            ready.set()
    except Exception as error:
        telemetry['errors'].append(error)
        ready.set()
    finally:
        del shared


def drive(game, segments, baseline, on_progress=None):
    current.pass_index += 1
    challenge_reference = CLUTCH_CHALLENGE and current.making_reference
    if current.pass_index == 1 and (current.making_reference or not ACCELERATOR_CONTROL) and not challenge_reference:
        return live.drive_continuous(game, segments, baseline, on_progress)
    pedals = challenge_reference or (ACCELERATOR_CONTROL and (current.pass_index > 1 or LONGITUDINAL_WEIGHT > 0.))
    moves = list(expanded(segments))
    if challenge_reference:
        forecasts(current.model, segments)
    joint = current.pass_index > 1 or POSE_PREVIEW or FOURTH_STEP or MINIMAX_PEAK or LONGITUDINAL_FORCE
    controller = (None if challenge_reference else SteeringPreview(current.model, current.target, moves,
                  LONGITUDINAL_WEIGHT if joint else 0., POSE_PREVIEW and current.pass_index > 1,
                  FOURTH_STEP and (CANDIDATE_FOURTH or current.pass_index > 1),
                  CANDIDATE_FOURTH and current.pass_index > 1, MINIMAX_PEAK and current.pass_index > 1,
                  LONGITUDINAL_FORCE and (LIVE_REAR_SLOPES or current.pass_index > 1),
                  LIVE_REAR_SLOPES and (RETAIN_REAR_SLOPES or current.pass_index > 1),
                  RETAIN_REAR_SLOPES and current.pass_index > 1))
    result = game.call('car.contact_stream', start=True)
    assert result['bytes'] == ct.sizeof(Stream), result
    wake = k32.OpenEventW(0x00100000, False, result['wake'])
    assert wake, ct.WinError(ct.get_last_error())
    ready, stop = Event(), Event()
    telemetry = current.telemetry = {'sample_time': {}, 'steering': {}, 'sent_ms': [], 'delivery_ms': [],
                                     'compute_ms': [], 'errors': [], 'forecast_ticks': [], 'two_tick_positions': {},
                                     'refined': {}, 'refined_used': 0, 'active_candidates': {},
                                     'accelerator': {}, 'predicted_accelerator': {}, 'native_body': {},
                                     'fourth_residual': [], 'fourth_nominal': {}, 'fourth_alternative': {},
                                     'fourth_candidate_adjustment': [], 'fourth_candidate_age': [],
                                     'rear_slope_adjustment': []}
    rows = {}
    try:
        with mmap.mmap(-1, result['bytes'], tagname=result['name'], access=mmap.ACCESS_WRITE) as mapping:
            thread = Thread(target=worker, args=(mapping, wake, current.model, moves, controller, current.forecast,
                                                  telemetry, pedals, ready, stop))
            thread.start()
            try:
                assert ready.wait(4) and not telemetry['errors'], telemetry['errors']
                options = {'contact_accelerator': True} if pedals else {}
                state = game.call('input.replay', segments=segments, contact_steering=True, **options)
                assert state['state'] == 'running', state
                deadline, captured = time.monotonic() + 40, 0.
                while time.monotonic() < deadline:
                    state = game.call('input.replay')
                    if on_progress:
                        on_progress(state['ticks'])
                    now = time.monotonic()
                    if now - captured >= .6 or state['state'] == 'completed':
                        fixture.append_trace(game, rows, baseline)
                        captured = now
                    if state['state'] != 'running':
                        break
                assert state['state'] == 'completed' and state['ticks'] == len(moves), state
                current.status = state
            finally:
                stop.set()
                thread.join(timeout=4)
                assert not thread.is_alive()
    finally:
        k32.CloseHandle(wake)
        game.call('car.contact_stream', stop=True)
    assert not telemetry['errors'], telemetry['errors']
    if LONGITUDINAL_WEIGHT:
        current.native_body_tapes.append(telemetry['native_body'])
    if controller is not None and controller.minimax_peak:
        telemetry['minimax_selection'] = controller.minimax_selection
    if ACCELERATOR_CONTROL and not current.making_reference and current.pass_index == 1:
        current.comparison_steering = telemetry['steering']
        current.comparison_status = current.status
    return fixture.validate_trace(rows, baseline, segments, accelerator=telemetry['accelerator'])


def path_errors(rows, target):
    actual = np.asarray([row['position_after_native'] for row in rows])[:, [0, 2]]
    reference = np.asarray([row['position_after_native'] for row in target])[:, [0, 2]]
    forward = np.asarray([row['forward_after_native'] for row in target])[:, [0, 2]]
    forward /= np.linalg.norm(forward, axis=1)[:, None]
    right = forward[:, [1, 0]] * [1, -1]
    difference = actual - reference
    components = {'lateral': abs(np.sum(difference * right, axis=1)),
                  'longitudinal': abs(np.sum(difference * forward, axis=1)),
                  'planar': np.linalg.norm(difference, axis=1)}
    return {f'{axis}_m_p50_p95_max_finish': np.percentile(err, [50, 95, 100]).tolist() + [float(err[-1])]
            for axis, err in components.items()}


def tail_drift(reference, actual, offset, forward, start=740):
    """Explain measured motion in the direction of the final reference tangent."""
    ticks = [i for i in sorted(reference.keys() & actual.keys())
             if i > start and i - 1 in reference and i - 1 in actual]
    if not ticks:
        return {'compared_steps': 0, 'exact_steps': 0}
    tangent = np.array(forward, dtype=float)
    tangent[1] = 0.
    tangent /= np.linalg.norm(tangent)

    def components(tape):
        before, after = ([Body.from_buffer_copy(tape[i - delay]) for i in ticks] for delay in (1, 0))
        p0, p1 = (np.array([row.position for row in rows], dtype=np.float32) for rows in (before, after))
        axes0, axes1 = (np.asarray([[row.axes[1], row.axes[2], row.axes[0]] for row in rows], dtype=np.float32)
                        for rows in (before, after))
        centre = np.asarray([row.centre for row in before], dtype=np.float32)
        velocity = np.asarray([row.velocity for row in after], dtype=np.float32)
        turn = np.asarray([row.turn for row in after], dtype=np.float32)
        settings = {'keeps_small_rotations': True}
        predicted, _, _ = advance_body_pose(p0, centre, axes0, velocity, turn, STEP, offset, **settings)
        pivot, _, _ = advance_body_pose(p0, centre, axes0, np.zeros_like(velocity), turn, STEP, offset, **settings)
        observed = p1.astype(float) - p0.astype(float)
        translation = velocity.astype(float) * float(np.float32(STEP))
        geometric_rotation = np.asarray(offset) @ (axes0.astype(float) - axes1.astype(float))
        pivot_rounding = pivot.astype(float) - p0.astype(float) - geometric_rotation
        translation_rounding = p1.astype(float) - pivot.astype(float) - translation
        terms = np.stack((observed, translation, geometric_rotation, pivot_rounding, translation_rounding))
        return terms, np.all(predicted == p1, axis=1)

    base, base_exact = components(reference)
    found, found_exact = components(actual)
    exact = base_exact & found_exact
    signed = (found[:, exact] - base[:, exact]).sum(axis=1) @ tangent
    names = ('observed', 'translation', 'geometric_rotation', 'pivot_rounding', 'translation_rounding')
    return {'first_snapshot': ticks[0] - 1, 'last_snapshot': ticks[-1], 'compared_steps': len(ticks),
            'exact_steps': int(exact.sum()), 'components_mm': dict(zip(names, (signed * 1000).tolist()))}


def lab(build, destination, video):
    live.select_wheels = select_wheels
    fixture.replay = live.replay
    fixture.drive_replay = drive
    contact.snapshot = snapshot
    contact.compare_roughness = forecasts
    game = fixture.Game(build, fixture.PROFILES[build])
    pid = None
    try:
        assert not game.tool('game_status')['running']
        pid = game.tool('game_launch', profile=fixture.PROFILES[build], go='freeride', kind='countryside',
                        background=True, fullscreen=False, resolution=[1280, 720], police=0, pedestrians=0, traffic=0,
                        wait_s=60)['started']
        assert game.call('vehicle.trace', wheel_surfaces=True)['wheel_surfaces']
        current.pass_index = 0
        current.making_reference = True
        current.clutch_releases = []
        current.native_body_tapes = []

        def use_reference(rows):
            current.target = rows
            current.making_reference = False
            current.pass_index = 0

        report, clips = fixture.trial(game, 'Bolt-Thrower', destination, video, SCHEDULE, False,
                                      contact_model=True, tracking_reference=use_reference,
                                      tracking_snapshot=CLUTCH_CHALLENGE)
        timing = current.telemetry['sample_time']
        times = np.asarray(sorted(timing.items()))
        samples = times[:, 0] > 0
        times = times[samples]
        spacing = np.diff(times[:, 1]) / np.diff(times[:, 0])
        forecast_ticks = current.telemetry['forecast_ticks']
        frames = report['traces'][1]
        moves = list(expanded(report['segments']))
        if ACCELERATOR_CONTROL:
            forecast_ticks = [i for i in forecast_ticks
                              if abs(current.telemetry['predicted_accelerator'][i] - frames[i]['accelerator']) < 1e-6]
        predicted = np.asarray([current.forecast[0][i + 1][1] for i in forecast_ticks], dtype=np.float32)
        actual = np.asarray([frames[i]['position_after_native'] for i in forecast_ticks], dtype=np.float32)[:, [0, 2]]
        predicted_wheels = np.asarray([current.forecast[1][i] for i in forecast_ticks], dtype=np.float32)
        actual_wheels = np.asarray([[point if point is not None else [np.nan] * 3
                                     for point in frames[i]['wheel_contacts_x_y_z']] for i in forecast_ticks],
                                   dtype=np.float32)
        supported = np.isfinite(actual_wheels).all(axis=2)
        p0 = np.array(report['tracking_reference']['initial']['pos'])
        metrics = {'replay': current.status, 'sample_count': len(timing), 'steering_cost': STEERING_COST,
                   'steering_slew_cost': SLEW_COST, 'steering_preview_ticks': PREVIEW_TICKS,
                   'steering_contact_slopes': CONTACT_SLOPES,
                   'steering_observed_impulse': 0 if CLUTCH_ISOLATED else OBSERVED_STEPS,
                   'steering_active_contact': ACTIVE_CONTACT,
                   'steering_longitudinal_weight': LONGITUDINAL_WEIGHT,
                   'steering_pose_preview': POSE_PREVIEW,
                   'steering_fourth_step': FOURTH_STEP,
                   'steering_candidate_fourth': CANDIDATE_FOURTH,
                   'steering_minimax_peak': MINIMAX_PEAK,
                   'steering_longitudinal_force': LONGITUDINAL_FORCE,
                   'steering_live_rear_slopes': LIVE_REAR_SLOPES,
                   'steering_retain_rear_slopes': RETAIN_REAR_SLOPES,
                   'steering_fast_fallback': FAST_FALLBACK,
                   'accelerator_control': ACCELERATOR_CONTROL,
                   'forecast_ticks': len(predicted), 'exact_forecast_positions': int(np.count_nonzero(np.all(actual == predicted, axis=1))),
                   'forecast_max_m': float(np.max(np.linalg.norm(actual - predicted, axis=1))),
                   'wheel_forecast_max_m': float(np.max(np.linalg.norm(actual_wheels[supported] -
                                                                     predicted_wheels[supported], axis=1))),
                   'unobserved_wheel_contacts': int(supported.size - supported.sum()),
                   'start_error_m': [float(np.linalg.norm(p0 - np.array(car['pos']))) for car in report['initial']],
                   'mean_native_hz': float(1 / np.mean(spacing)),
                   'native_interval_ms_p50_p95_p99': np.percentile(spacing * 1000, [50, 95, 99]).tolist(),
                   'send_ms_p50_p95_p99': np.percentile(current.telemetry['sent_ms'], [50, 95, 99]).tolist(),
                   'delivery_ms_p50_p95_p99': np.percentile(current.telemetry['delivery_ms'], [50, 95, 99]).tolist(),
                   'compute_ms_p50_p95_p99': np.percentile(current.telemetry['compute_ms'], [50, 95, 99]).tolist()}
        path = [path_errors(rows, current.target) for rows in report['traces']]
        metrics.update({axis: [trial[axis] for trial in path] for axis in path[0]})
        if LONGITUDINAL_WEIGHT:
            reference_body, lateral_body, joint_body = current.native_body_tapes
            offset = current.model.dynamics.rotation_centre
            forward = current.target[-1]['forward_after_native']
            metrics['tail_drift'] = [tail_drift(reference_body, tape, offset, forward)
                                     for tape in (lateral_body, joint_body)]
        if FOURTH_STEP:
            residual = np.asarray(current.telemetry['fourth_residual'])
            valid = set(forecast_ticks)

            def checked_fourth(key):
                errors = []
                for tick, (command, next_angle, position) in current.telemetry[key].items():
                    if (command == current.telemetry['steering'].get(tick)
                            and next_angle == np.float32(frames[tick + 1]['steering_angle_rad'])
                            and tick in valid
                            and all(abs(frames[i]['accelerator'] - moves[i][1]) < 1e-6
                                    for i in range(tick + 1, tick + 4))):
                        native = np.asarray(frames[tick + 3]['position_after_native'], dtype=np.float32)
                        errors.append(float(np.linalg.norm(native - position)))
                return {'checked': len(errors), 'exact': errors.count(0.), 'max_m': max(errors, default=None)}

            metrics['fourth_step'] = {'samples': len(residual), 'lateral_mm_p95':
                                      float(np.percentile(abs(residual[:, 0]), 95) * 1000) if len(residual) else None,
                                      **checked_fourth('fourth_nominal')}
            if CANDIDATE_FOURTH:
                candidates = np.asarray(current.telemetry['fourth_candidate_adjustment'])
                metrics['fourth_step']['alternative_samples'] = len(candidates)
                metrics['fourth_step']['alternative_lateral_mm_p95'] = (
                    float(np.percentile(abs(candidates[:, 0]), 95) * 1000) if len(candidates) else None)
                metrics['fourth_step']['alternative'] = checked_fourth('fourth_alternative')
                ages = current.telemetry['fourth_candidate_age']
                metrics['fourth_step']['alternative_age_ms_p50_p95'] = (
                    np.percentile(ages, [50, 95]).tolist() if ages else [])
        if MINIMAX_PEAK:
            decisions = np.asarray(current.telemetry['minimax_selection']).reshape(-1, 2)
            changed = decisions[decisions[:, 0] == 1., 1] * 1000
            metrics['minimax_selection'] = {
                'compared': len(decisions), 'changed': len(changed),
                'lower_peak': int(np.count_nonzero(changed < 0.)),
                'peak_delta_mm_p05_p50_p95': np.percentile(changed, [5, 50, 95]).tolist() if len(changed) else [],
            }
        if LIVE_REAR_SLOPES:
            updates = np.asarray(current.telemetry['rear_slope_adjustment']).reshape(-1, 2)
            metrics['rear_slope_adjustment'] = {
                'samples': len(updates),
                'absolute_p95': np.percentile(abs(updates), 95, axis=0).tolist() if len(updates) else [],
            }
        if current.telemetry['two_tick_positions']:
            valid = set(forecast_ticks)
            indices, positions = zip(*[(i, point) for i, point in current.telemetry['two_tick_positions'].items()
                                       if i - 1 in valid and abs(frames[i]['accelerator'] - moves[i][1]) < 1e-6])
            native = np.asarray([frames[i]['position_after_native'] for i in indices], dtype=np.float32)[:, [0, 2]]
            delta = np.linalg.norm(native - np.asarray(positions), axis=1)
            metrics['two_tick_planar'] = {'covered': len(native), 'exact': int(np.count_nonzero(delta == 0.)),
                                          'max_m': float(delta.max())}
            metrics['refined_steering'] = {'published': len(current.telemetry['refined']),
                                           'observed_applied': current.telemetry['refined_used']}
        if current.telemetry['active_candidates']:
            active_errors = []
            for tick, candidates in current.telemetry['active_candidates'].items():
                accepted = current.telemetry['steering'].get(tick)
                if accepted in candidates and all(abs(frames[i]['accelerator'] - moves[i][1]) < 1e-6
                                                  for i in (tick + 1, tick + 2)) and tick in forecast_ticks:
                    native = np.asarray(frames[tick + 2]['position_after_native'], dtype=np.float32)[[0, 2]]
                    active_errors.append(np.linalg.norm(native - candidates[accepted]))
            metrics['active_contact_planar'] = {'covered': len(active_errors),
                                               'exact': int(np.count_nonzero(np.asarray(active_errors) == 0)),
                                               'max_m': float(max(active_errors, default=0.))}
        if ACCELERATOR_CONTROL:
            applied = [row['accelerator'] for row in frames]
            metrics['accelerator_trim'] = {'ticks': sum(value < move[1] - 1e-6 for value, move in zip(applied, moves)),
                                           'minimum': min(applied)}
            metrics['comparison_replay' if LONGITUDINAL_WEIGHT else 'fixed_pedal_replay'] = current.comparison_status
        if CLUTCH_CHALLENGE:
            tick = CLUTCH_CHALLENGE_TICK
            engine = current.model.power.native.engine
            ratios = current.model.power.ratios
            results = []
            for trace in (current.target, *report['traces']):
                row = trace[tick]
                gear = row['gear_effective']
                speed = np.linalg.norm(row['after_native']['velocity'])
                next_speed = np.linalg.norm(trace[tick + 1]['after_native']['velocity'])
                results.append({'gas': row['accelerator'], 'shaft_slip_m_s': float(
                    engine.native_slip_speed(row['rpm'], speed, gear, ratios[gear])),
                    'next_speed_step_m_s': float(next_speed - speed)})
            initial = current.clutch_releases[0]['state']
            metrics['clutch_challenge'] = {'tick': tick, 'mixed_wheel_streams': not CLUTCH_ISOLATED,
                                           ('reference_lateral_joint' if LONGITUDINAL_WEIGHT else
                                            'reference_fixed_corrected'): results,
                                           'release_states': current.clutch_releases,
                                           'equal_contact_snapshot': [initial == item['state']
                                                                      for item in current.clutch_releases]}
        summary = metrics
        if CLUTCH_CHALLENGE:
            challenge = {key: value for key, value in metrics['clutch_challenge'].items() if key != 'release_states'}
            summary = dict(metrics, clutch_challenge=challenge)
        print(build, summary, flush=True)
        with (destination / f'{build}-feedback.json').open('x', encoding='utf-8') as output:
            json.dump(metrics, output)
        for index, clip in enumerate(clips):
            correction = 'Упреждение с пределом руля' if PREVIEW_TICKS else 'Коррекция с упреждением'
            if CONTACT_SLOPES:
                correction += ' и сцеплением колёс'
            if ACTIVE_CONTACT:
                correction = 'Упреждение с откликом на руль'
            elif OBSERVED_STEPS == 2:
                correction = 'Упреждение по двум импульсам'
            elif OBSERVED_STEPS:
                correction = 'Упреждение по фактическому контакту'
            if ACCELERATOR_CONTROL:
                correction += ' и коррекция газа'
            baseline_label = 'Коррекция руля, записанный газ' if ACCELERATOR_CONTROL else 'Записанный руль'
            if CLUTCH_ISOLATED:
                baseline_label, correction = 'Записанный газ', 'Коррекция порога сцепления'
            elif POSE_PREVIEW:
                baseline_label, correction = 'Боковая и продольная коррекция', 'Коррекция с учётом вращения кузова'
            elif CANDIDATE_FOURTH:
                baseline_label, correction = 'Один угол на 4-м шаге', 'Два угла на 4-м шаге'
            elif MINIMAX_PEAK:
                baseline_label, correction = 'Прежний критерий', 'Минимум пиковой ошибки'
            elif RETAIN_REAR_SLOPES:
                baseline_label, correction = 'Поправка силы с затуханием', 'Поправка силы на всём горизонте'
            elif LIVE_REAR_SLOPES:
                baseline_label, correction = 'Силы шин по эталону', 'Силы задних шин по состоянию'
            elif LONGITUDINAL_FORCE:
                baseline_label, correction = 'Прежний прогноз', 'Прогноз продольной силы шин'
            elif FOURTH_STEP:
                baseline_label, correction = 'Три шага физики', 'Четыре шага физики'
            elif LONGITUDINAL_WEIGHT:
                baseline_label, correction = 'Боковая коррекция', 'Боковая и продольная коррекция'
            clip['label'] = f'{build} · Bolt-Thrower · ' + (correction if index else baseline_label)
            steering = (current.telemetry['steering'] if index else
                        current.comparison_steering if ACCELERATOR_CONTROL else {})
            # The feedback receipt joins separate short predictions. The
            # start-of-run rollout is the coherent trajectory to the finish.
            clip['full_forecast'] = clip.pop('full_baseline')
            for row in clip['rows']:
                tick = row['wheel_trace_index']
                row['steer_command'] = steering.get(tick, row['steer_command'])
                row['forecast_wheels'] = row.pop('held_roughness_wheels')
                row['forecast_label'] = 'Прогноз со старта'
        assert all('rejected' not in report[key] for key in ('reference', 'replay')), (report['reference'], report['replay'])
        assert OBSERVED_STEPS == 2 or current.status['steering_used'] > len(current.target) * .95, current.status
        return clips
    finally:
        try:
            if pid and any(row['game'] == build and row.get('pid') == pid for row in game.tool('game_status')['labs']):
                game.tool('game_close')
        finally:
            game.close()


def main():
    directory = Path(tempfile.mkdtemp(prefix='bolt-continuous-contact-', dir=ROOT / 'build'))
    print(directory, flush=True)
    output = ROOT / 'build/sector-measurement.mp4'
    previous = live.fingerprint(output)
    with tempfile.TemporaryDirectory(prefix='.bolt-continuous-contact-', dir=ROOT / 'build') as video:
        with ProcessPoolExecutor(len(fixture.PROFILES)) as pool:
            runs = [pool.submit(lab, build, directory, Path(video)) for build in fixture.PROFILES]
            clips = [clip for run in runs for clip in run.result()]
        live.publish(clips, Path(video), output, previous, include_approach=True)


if __name__ == '__main__':
    main()
