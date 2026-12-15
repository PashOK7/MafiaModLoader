"""Predict a manual forward drive by advancing the cached wheel contacts every tick."""

from dataclasses import dataclass, replace
from functools import cached_property

import numpy as np
import race_rust

from race_contact_dynamics import (cached_road_hit, native_powered_tyre_force, native_speed, native_travel,
                                   powered_tyre_force, squared_length_zyx, suspension_load, suspension_support,
                                   wheel_contact_velocity)
from race_native_pose import advance_body_pose, frame_axes, inverse_frame, wheel_rolling_directions, world_point
from race_powertrain import RolloutPower
from race_vehicle_dynamics import body_rotation


@dataclass(frozen=True)
class WheelSetup:
    mounts: np.ndarray
    radius: np.ndarray
    free_length: np.ndarray
    stiffness: np.ndarray
    compression_damping: np.ndarray
    rebound_damping: np.ndarray
    driven: np.ndarray
    steered: np.ndarray
    steering_split: float
    rolling_distance: float
    longitudinal_grip: float
    lateral_grip: float
    force_limit: float
    full_grip_sine: float
    service_brake_force: np.ndarray | None = None

    @cached_property
    def rust_wheels(self):
        if self.mounts.ndim != 2 or self.mounts.shape[1] != 3 or not len(self.mounts):
            return None
        scalars = (self.radius, self.free_length, self.stiffness, self.compression_damping, self.rebound_damping)
        if not all(value.shape == (len(self.mounts),) for value in (*scalars, self.steered)):
            return None
        packed = np.ascontiguousarray(np.column_stack((self.mounts, *scalars)), dtype=np.float32)
        return packed, np.ascontiguousarray(self.steered, dtype=np.bool_)


@dataclass(frozen=True)
class WheelContacts:
    ground: np.ndarray
    hubs: np.ndarray
    normals: np.ndarray
    rolling: np.ndarray
    velocity: np.ndarray
    length: np.ndarray
    load: np.ndarray
    active_offset: np.ndarray
    travel_since_ray: np.ndarray


@dataclass(frozen=True)
class WheelRoughness:
    flat_m: np.ndarray
    bump_m: np.ndarray
    pending_m: np.ndarray
    travel_m: np.ndarray

    def advance(self, offset, distance):
        """Advance a sampled phase, using zero expected offset after its next unknown draw."""
        known = np.isfinite(self.flat_m)
        travelled = np.asarray(self.travel_m + distance, dtype=np.float32)
        length = np.asarray(self.flat_m + self.bump_m, dtype=np.float32)
        expires = known & (travelled > length)
        # Native Update retains the old wrapped offset for the tick that requests a new draw.
        cycles = np.divide(travelled, length, out=np.zeros_like(travelled), where=expires & (length > 0.))
        wrapped = travelled - np.floor(cycles) * np.where(expires, length, 0.)
        bumped = np.where(expires, (length > 0.) & (wrapped >= self.flat_m), travelled >= self.flat_m)
        next_offset = np.where(known & bumped, self.pending_m, np.where(known & ~expires, offset, 0.))
        return (WheelRoughness(np.where(expires, np.inf, self.flat_m), self.bump_m, self.pending_m,
                               np.where(known & ~expires, travelled, 0.)), next_offset)


def body_axes(heading, roll, pitch):
    forward_flat = np.array([np.sin(heading), 0., np.cos(heading)])
    right_flat = np.array([np.cos(heading), 0., -np.sin(heading)])
    vertical = np.array([0., 1., 0.])
    forward = forward_flat * np.cos(pitch) + vertical * np.sin(pitch)
    upright = vertical * np.cos(pitch) - forward_flat * np.sin(pitch)
    right = right_flat * np.cos(roll) - upright * np.sin(roll)
    up = upright * np.cos(roll) + right_flat * np.sin(roll)
    return np.stack((right, up, forward))


class ContactRollout:
    """Keep the body, drivetrain and prepared wheel contacts in their native step order."""

    def __init__(self, surface, chassis, wheel_setup, contacts, dynamics, powertrain, max_gear,
                 position, centre, axes, velocity, angular_velocity, speed, steer_angle, *, roughness=None):
        if powertrain.native is None or powertrain.native.engine is None:
            raise ValueError('contact rollout requires a native drivetrain')
        self.surface, self.chassis, self.setup, self.contacts = surface, chassis, wheel_setup, contacts
        self.dynamics = dynamics
        self.power = RolloutPower(powertrain, speed, max_gear, 1)
        self.position, self.centre, self.axes = position, centre, axes
        self.velocity, self.angular_velocity, self.steer_angle = velocity, angular_velocity, steer_angle
        self.roughness = roughness
        self._update_attitude()

    def _update_attitude(self):
        forward = self.axes[2].astype(float)
        self.heading = np.arctan2(forward[0], forward[2])
        self.pitch = np.arcsin(np.clip(forward[1], -1., 1.))
        flat_right = np.array([np.cos(self.heading), 0., -np.sin(self.heading)])
        self.roll = np.arcsin(np.clip(self.axes[1] @ flat_right, -1., 1.))

    def reanchor(self, state):
        """Use a coherent car.contact_state sample as the start of a powered forecast."""
        wheels = state['wheels']
        if len(wheels) != len(self.setup.radius) or not 1 <= state['gear_effective'] <= self.power.max_gear:
            raise ValueError('contact state does not match the configured forward drivetrain')
        ground, hubs, normals, rolling, tangent, length, load, cache = (
            np.array([wheel[key] for wheel in wheels], dtype=np.float32) for key in
            ('ground', 'hub', 'normal', 'rolling', 'velocity', 'length_m', 'load_n', 'travel_since_ray'))
        flat, bump, active, pending, travel = np.array([wheel['roughness'] for wheel in wheels], dtype=np.float32).T
        self.contacts = WheelContacts(ground, hubs, normals, rolling, tangent, length, load, active, cache)
        self.roughness = WheelRoughness(flat, bump, pending, travel)
        self.position, self.centre, self.axes, self.velocity, self.angular_velocity = (
            np.array(state[key], dtype=np.float32) for key in ('position', 'centre', 'axes', 'velocity', 'angular_velocity'))
        self.steer_angle = np.float32(state['steer_angle'])
        self.power.speed[0] = np.float32(state['speed'])
        self.power.rpm[0] = 60 * state['rps']
        self.power.clutch[0] = np.float32(state['clutch'])
        self.power.gear[0] = state['gear_effective']
        self.power.selected[0] = state['gear']
        if self.power.native.launch_rpm:
            self.power.launching[0] = bool(state['gearbox_flags'] & 4)
            self.power.launch_clutch[0] = max(0., state['launch_latch'])
        self._update_attitude()

    def _longitudinal_grip(self, load):
        precision = load.dtype.type
        return np.minimum(precision(self.setup.force_limit), precision(self.setup.longitudinal_grip) * load)

    def _motion(self, wheel_torque, dt, rolling):
        wheels, setup = self.contacts, self.setup
        speed = self.power.speed[0]
        native = self.chassis.build is not None
        precision = np.float32 if native else float
        load = wheels.load.astype(precision)
        long_limit = self._longitudinal_grip(load)
        side_limit = np.minimum(precision(setup.force_limit), precision(setup.lateral_grip) * load)
        radius = setup.radius.astype(precision)
        thrust = (wheel_torque[0] / precision(setup.driven.sum())) * setup.driven / radius
        tyre_force = native_powered_tyre_force if native else powered_tyre_force
        shape = rolling.shape[:-1]
        ratio = precision(setup.rolling_distance) / radius
        brake = self.power.brake[0]
        if brake > 0.:
            tyre = race_rust.tyre_force_braked(wheels.velocity, rolling, load, thrust, ratio,
                                              long_limit, side_limit, brake * np.asarray(setup.service_brake_force),
                                              setup.full_grip_sine)
        else:
            tyre = tyre_force(wheels.velocity, rolling, np.broadcast_to(load, shape), thrust, ratio,
                              np.broadcast_to(long_limit, shape), np.broadcast_to(side_limit, shape),
                              setup.full_grip_sine)
        support = suspension_support(load, wheels.normals, self.axes[1], native_precision=native)
        if native:
            magnitude = native_speed(self.velocity)
            direction = self.velocity.astype(np.float32) * (np.float32(1) / magnitude) if magnitude else np.zeros(3, np.float32)
        else:
            direction = self.velocity / max(1e-8, speed)
        return self.chassis.step(
            self.position, self.centre, self.axes, self.velocity, self.angular_velocity, speed, direction,
            wheels.ground, wheels.hubs, support, tyre, side_limit, dt)

    def _advance_motion(self, wheel_torque, dt):
        self.velocity, self.angular_velocity = self._motion(wheel_torque, dt, self.contacts.rolling)
        return np.array([native_speed(self.velocity) if self.chassis.build is not None else np.linalg.norm(self.velocity)])

    def _prepare_contacts(self, dt):
        setup, previous = self.setup, self.contacts
        if race_rust.KERNELS and race_rust.KERNELS.has_suspension and self.chassis.build is not None:
            result = self._prepare_rust_contacts(dt)
            if result is not None:
                self.contacts = WheelContacts(*result)
                return
        right, up, forward = self.axes
        mounts = self.position + setup.mounts @ self.axes
        radius = setup.radius + previous.active_offset
        reach = radius + setup.free_length
        if self.chassis.build is None:
            ground, normals = self.surface.intersect(mounts, up, reach)
        else:
            basis = frame_axes(self.axes)
            local_mounts = setup.mounts.astype(np.float32)
            native_mounts = world_point(local_mounts, basis, self.position)
            native_reach = (setup.radius.astype(np.float32) + setup.free_length.astype(np.float32))
            native_reach += previous.active_offset.astype(np.float32)
            ground, normals = self.surface.intersect_native(native_mounts, up, native_reach)
        reused = np.zeros(len(mounts), dtype=bool)
        # Both executables reuse the previous supporting plane at low speed until
        # a wheel exceeds the tangent-speed or accumulated-displacement limit.
        if (self.power.speed[0] < np.float32(1.5626)
                and not np.any(squared_length_zyx(previous.velocity) > 1.5625)
                and not np.any(squared_length_zyx(previous.travel_since_ray) > np.float32(.0025))):
            if self.chassis.build is None:
                projection = previous.normals @ up
                distance = np.divide(np.sum((mounts - previous.ground) * previous.normals, axis=-1),
                                     projection, out=np.full_like(reach, np.inf), where=projection > 1e-8)
                cached_hits = mounts - distance[:, None] * up
                valid = abs(distance) <= reach
            else:
                cached_hits, valid = cached_road_hit(native_mounts, previous.ground.astype(np.float32),
                                                     previous.normals.astype(np.float32), -native_reach[:, None] * up)
            reused = (previous.load > 0.) & valid
            ground[reused] = cached_hits[reused]
            normals[reused] = previous.normals[reused]
        grounded = np.isfinite(ground[:, 0])
        ground = np.where(grounded[:, None], ground, mounts - reach[:, None] * up)
        normals = np.where(grounded[:, None], normals, up)
        if self.chassis.build is None:
            hubs = ground + radius[:, None] * up
            length = np.maximum(0., (mounts - hubs) @ up)
        else:
            ground = ground.astype(np.float32)
            native_radius = setup.radius.astype(np.float32) + previous.active_offset.astype(np.float32)
            ray_offset = ground - native_mounts
            radius_vector = native_radius[:, None] * up
            hubs = (ray_offset + radius_vector) + native_mounts
            # The cache branch adds mount and radius before the offset for X only.
            hubs[reused, 0] = (native_mounts[reused, 0] + radius_vector[reused, 0]) + ray_offset[reused, 0]
            inverse, origin = inverse_frame(basis, self.position)
            local_hubs = world_point(hubs, inverse, origin)
            length = np.maximum(0., local_mounts[:, 1] - local_hubs[:, 1])
        load = suspension_load(length, previous.length, setup.free_length, setup.stiffness,
                               setup.compression_damping, setup.rebound_damping, dt,
                               native_precision=self.chassis.build is not None)
        load = np.where(grounded, load, 0.)

        outside = self.steer_angle * setup.mounts[:, 0] < 0.
        if self.chassis.build is None:
            angle = self.steer_angle * (1. - outside * setup.steering_split) * setup.steered
            cosine = np.cos(.5 * angle).astype(np.float32)
            sine = np.sin(.5 * angle).astype(np.float32)
            scale = np.float32(1.) / np.sqrt(cosine * cosine + sine * sine)
            cosine, sine = cosine * scale, sine * scale
            sine = np.where(np.abs(cosine) < 1., sine, np.float32(0.))
            wheel_forward = (1. - 2. * sine[:, None] ** 2) * forward + (2. * cosine * sine)[:, None] * right
            rolling = np.cross(np.cross(up, wheel_forward), normals)
            rolling /= np.maximum(1e-10, np.linalg.norm(rolling, axis=-1, keepdims=True))
        else:
            rolling = wheel_rolling_directions(self.axes, basis, normals, self.steer_angle, setup.steered, outside,
                                               self.dynamics.steering.low_speed_lock, setup.steering_split, self.chassis.build)
        contact_velocity = wheel_contact_velocity(self.velocity, self.angular_velocity, hubs - self.centre, normals)
        travel = np.where(reused[:, None], previous.travel_since_ray + (hubs - previous.hubs), 0.)
        self.contacts = WheelContacts(ground, hubs, normals, rolling, contact_velocity, length, load,
                                     previous.active_offset, travel)

    def _prepare_rust_contacts(self, dt):
        setup, previous = self.setup, self.contacts
        wheels, mesh = setup.rust_wheels, getattr(self.surface, 'rust_mesh', None)
        if (wheels is None or mesh is None or self.axes.shape != (3, 3) or self.axes.dtype != np.float32
                or not all(value.shape == (3,) and value.dtype == np.float32
                           for value in (self.position, self.centre, self.velocity, self.angular_velocity))
                or np.ndim(self.steer_angle) != 0 or np.ndim(dt) != 0 or not dt > 0):
            return None
        packed, steered = wheels
        count = len(packed)
        vectors = (previous.ground, previous.hubs, previous.normals, previous.velocity, previous.travel_since_ray)
        if (not all(value.shape == (count, 3) and value.dtype == np.float32 for value in vectors)
                or not all(value.shape == (count,) for value in (previous.length, previous.active_offset, previous.load))):
            return None
        outside = self.steer_angle * setup.mounts[:, 0] < 0.
        lock = self.dynamics.steering.low_speed_lock
        return race_rust.prepare_contacts(packed, steered, outside, previous, self.position, self.centre, self.axes,
                                          self.velocity, self.angular_velocity, self.power.speed[0], self.steer_angle,
                                          lock, setup.steering_split * lock, dt, self.chassis.build, mesh)

    def step(self, steering_command, throttle, shift, dt, *, brake=0.):
        """Run one native-sized step. Off-road and collision forces are outside this dry-road solver."""
        entry_speed = self.advance_body(throttle, shift, dt, brake=brake)
        self.finish_step(steering_command, entry_speed, dt)

    def _step_power(self, throttle, shift, dt, motion, brake):
        if not 0. <= brake <= 1.:
            raise ValueError('service brake must be in [0, 1]')
        if brake > 0.:
            forces = self.setup.service_brake_force
            if (forces is None or np.shape(forces) != np.shape(self.setup.radius)
                    or not np.all(np.isfinite(forces)) or not np.all(np.asarray(forces) >= 0.)):
                raise ValueError('braked contacts need calibrated per-wheel service brake forces')
            if race_rust.KERNELS is None or not race_rust.KERNELS.has_service_brake:
                raise RuntimeError('braked contacts require the Rust service-brake kernel')
        entry_speed = self.power.speed[0]
        grip_moment = None
        if self.chassis.build is not None:
            limit = self._longitudinal_grip(self.contacts.load.astype(np.float32))
            moments = limit * self.setup.radius.astype(np.float32)
            grip_moment = np.cumsum(moments[self.setup.driven][::-1])[-1]
        self.power.step(None, 0., dt, held=(throttle, brake, shift), native_motion=motion,
                        native_contact=self.chassis.build is not None, wheel_grip_moment=grip_moment)
        return entry_speed

    def advance_body(self, throttle, shift, dt, *, brake=0.):
        """Solve the prepared contacts and return the speed used to set steering."""
        entry_speed = self._step_power(throttle, shift, dt, self._advance_motion, brake)
        if self.chassis.build is None:
            self.centre = self.centre + self.velocity * dt
            flat_right = np.array([np.cos(self.heading), 0., -np.sin(self.heading)])
            increment, self.roll, self.pitch = body_rotation(
                self.roll, self.pitch, self.angular_velocity @ self.axes[2], self.angular_velocity @ flat_right,
                -self.angular_velocity[1], dt, keeps_small_rotations=self.dynamics.keeps_small_rotations)
            self.heading = self.heading + increment
            self.axes = body_axes(self.heading, self.roll, self.pitch)
            self.position = self.centre - self.dynamics.rotation_centre @ self.axes
        else:
            self.position, self.centre, self.axes = advance_body_pose(
                self.position, self.centre, self.axes, self.velocity, self.angular_velocity, dt,
                self.dynamics.rotation_centre, keeps_small_rotations=self.dynamics.keeps_small_rotations)
            self._update_attitude()
        return entry_speed

    def steering_responses(self, angles, throttle, shift, dt, *, continue_first=False, brake=0.):
        """Evaluate alternative rolling angles on the same prepared native contacts.

        Only the returned body predictions have a separate state for each
        candidate. To continue the first candidate, commit its body state
        and then finish the step before advancing again.
        """
        if self.chassis.build is None:
            raise ValueError('steering responses require native contacts')
        setup = self.setup
        outside = angles[:, None] * setup.mounts[:, 0] < 0.
        rolling = wheel_rolling_directions(self.axes, frame_axes(self.axes), self.contacts.normals, angles,
                                           setup.steered, outside, self.dynamics.steering.low_speed_lock,
                                           setup.steering_split, self.chassis.build)
        velocity = turn = None

        def motion(torque, step):
            nonlocal velocity, turn
            velocity, turn = self._motion(torque, step, rolling)
            return np.array([native_speed(velocity[0])])

        self._step_power(throttle, shift, dt, motion, brake)
        positions, centres, axes = advance_body_pose(self.position, self.centre, self.axes, velocity, turn, dt,
                                                      self.dynamics.rotation_centre,
                                                      keeps_small_rotations=self.dynamics.keeps_small_rotations)
        if continue_first:
            self.position, self.centre, self.axes = positions[0], centres[0], axes[0]
            self.velocity, self.angular_velocity = velocity[0], turn[0]
            self._update_attitude()
        return positions, axes, velocity, turn

    def continue_steering_response(self, response, throttle, shift, dt, *, brake=0.):
        """Continue a solved steering branch from the pre-impulse drivetrain."""
        self.position, self.axes, self.velocity, self.angular_velocity = response
        speed = native_speed(self.velocity)
        self._step_power(throttle, shift, dt, lambda _torque, _step: np.array([speed]), brake)
        self.centre = world_point(np.asarray(self.dynamics.rotation_centre, dtype=np.float32),
                                  frame_axes(self.axes), self.position)
        self._update_attitude()

    def prepare_contacts(self, dt):
        """Prepare contact geometry after a body update, before applying steering."""
        self._prepare_contacts(dt)

    def finish_step(self, steering_command, entry_speed, dt):
        """Prepare the next contacts, then advance steering and the roughness phase."""
        steering = self.dynamics.steering
        # The next impulse reads contacts prepared with the current angle, then the scalar angle advances.
        self._prepare_contacts(dt)
        if self.chassis.build is None:
            target = steering.target(steering_command, steering.lock(entry_speed))
            self.steer_angle = steering.advance(self.steer_angle, target, self.power.speed[0], dt)
        else:
            target = steering.native_target(steering_command, entry_speed)
            self.steer_angle = steering.native_advance(self.steer_angle, target, self.power.speed[0], dt)
        if self.roughness is not None:
            # Engine accumulates displacement after Move has prepared contacts. Update then
            # changes the radius for the next wheel solve, leaving the prepared contacts intact.
            if self.chassis.build is None:
                distance = self.power.speed[0] * dt
                distance = 0. if distance < 1e-4 else distance
            else:
                distance = native_travel(self.velocity, dt)
            self.roughness, offset = self.roughness.advance(self.contacts.active_offset, distance)
            self.contacts = replace(self.contacts, active_offset=offset)
