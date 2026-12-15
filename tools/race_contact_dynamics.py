"""The moving, powered dry-asphalt contact step for the native car model."""

from dataclasses import dataclass
from functools import cached_property

import numpy as np
import race_rust

from race_native_pose import frame_axes, inverse_frame, transform_in_place, world_point


def dot(a, b):
    return np.sum(a * b, axis=-1, keepdims=True)


def squared_length_zyx(vector):
    x, y, z = np.moveaxis(vector * vector, -1, 0)
    return (z + y) + x


def native_speed(vector):
    x, y, z = np.moveaxis(np.asarray(vector, dtype=np.float32), -1, 0)
    return _native_length((x * x + y * y) + z * z)


def native_travel(velocity, dt):
    displacement = np.asarray(velocity, dtype=np.float32) * np.float32(dt)
    return _native_length(squared_length_zyx(displacement))


def _native_length(squared):
    return np.where(squared < np.float32(1e-8), np.float32(0),
                    np.where(abs(squared - 1.) < 1e-8, np.float32(1), np.sqrt(squared)))


def cached_road_hit(mount, last_hit, normal, ray):
    """Intersect the supporting plane reconstructed from the previous wheel hit."""
    x, y, z = np.moveaxis(last_hit * normal, -1, 0)
    offset = -((z + y) + x)
    x, y, z = np.moveaxis(mount * normal, -1, 0)
    height = ((z + y) + x) + offset
    x, y, z = np.moveaxis(ray * normal, -1, 0)
    projection = (x + z) + y
    height, projection = np.broadcast_arrays(height, projection)
    fraction = np.divide(-height, projection, out=np.full_like(height, np.nan), where=abs(projection) >= 1e-8)
    hit = mount + fraction[..., None] * ray
    difference = hit - mount
    x, y, z = np.moveaxis(difference * difference, -1, 0)
    return hit, ((y + z) + x) <= squared_length_zyx(ray)


class RoadContactMesh:
    """Cast a wheel's suspension ray against the upward road triangles."""

    def __init__(self, triangles, planes=None):
        self.planes = None if planes is None else np.asarray(planes, dtype=np.float32)
        self.corner = triangles[:, 0]
        self.u, self.v = triangles[:, 1] - self.corner, triangles[:, 2] - self.corner
        area = self.u[:, 0] * self.v[:, 2] - self.u[:, 2] * self.v[:, 0]
        self.area = np.where(abs(area) > 1e-8, area, np.nan)
        normal = np.cross(self.u, self.v) if planes is None else planes[:, :3]
        direction = np.where(normal[:, 1:2] >= 0., 1., -1.)
        scale = direction / np.maximum(np.linalg.norm(normal, axis=-1, keepdims=True), 1e-12)
        self.normal = scale * normal
        self.plane_error = (np.zeros(len(triangles)) if planes is None else
                            ((dot(self.corner, normal) + planes[:, 3:4]) * scale)[:, 0])

    def intersect(self, mounts, body_up, reach):
        """Return the nearest point and surface normal, or NaNs when a wheel has no contact."""
        # For each suspension ray, intersect the planes before testing triangle bounds.
        start = (mounts[..., None, :] - self.corner)
        towards_road = body_up @ self.normal.T
        towards_road = np.where(towards_road > 1e-8, towards_road, np.nan)
        distance = (dot(start, self.normal)[..., 0] + self.plane_error) / towards_road[..., None, :]
        local = start - distance[..., None] * body_up[..., None, None, :]
        x, z = local[..., 0], local[..., 2]
        alpha = (x * self.v[:, 2] - z * self.v[:, 0]) / self.area
        beta = (self.u[:, 0] * z - self.u[:, 2] * x) / self.area
        intersects = ((distance >= 0.) & (distance <= np.asarray(reach)[..., None])
                      & (alpha >= -1e-6) & (beta >= -1e-6) & (alpha + beta <= 1. + 1e-6))
        nearest = np.where(intersects, distance, np.inf).argmin(axis=-1)
        found = intersects.any(axis=-1, keepdims=True)
        travel = np.take_along_axis(distance, nearest[..., None], axis=-1)
        points = mounts - travel * body_up[..., None, :]
        return np.where(found, points, np.nan), np.where(found, self.normal[nearest], np.nan)

    @cached_property
    def rust_mesh(self):
        planes = getattr(self, 'planes', None)
        if (planes is not None and len(planes) and planes.shape == (len(self.corner), 4)
                and self.corner.dtype == self.u.dtype == self.v.dtype == self.area.dtype == np.float64):
            triangles = np.ascontiguousarray(np.column_stack(
                (self.corner[:, [0, 2]], self.u[:, [0, 2]], self.v[:, [0, 2]], self.area)))
            return np.require(planes, dtype=np.float32, requirements=('C', 'A')), triangles
        return None

    def intersect_native(self, mounts, body_up, reach):
        """Resolve dry road hits with the stored world plane and a float32 ray."""
        planes = getattr(self, 'planes', None)
        if planes is None:
            return self.intersect(mounts, body_up, reach)
        if (race_rust.KERNELS and self.rust_mesh is not None and np.ndim(mounts) == 2 and np.shape(mounts)[1] == 3
                and np.shape(body_up) == (3,) and np.shape(reach) == (len(mounts),)):
            return race_rust.road_hits(mounts, body_up, reach, *self.rust_mesh)
        origin = np.asarray(mounts, dtype=np.float32)[..., None, :]
        direction = np.asarray(body_up, dtype=np.float32)[..., None, :]
        delta = -(np.asarray(reach, dtype=np.float32)[..., None] * direction)[..., None, :]
        normal = planes[:, :3]
        x, y, z = np.moveaxis(delta * normal, -1, 0)
        divisor = (z + y) + x
        x, y, z = np.moveaxis(origin * normal, -1, 0)
        numerator = ((y + z) + x) + planes[:, 3]
        travel = np.divide(-numerator, divisor, out=np.full_like(numerator, np.nan), where=abs(divisor) >= 1e-8)
        points = origin + travel[..., None] * delta
        local = points - self.corner
        x, z = local[..., 0], local[..., 2]
        alpha = (x * self.v[:, 2] - z * self.v[:, 0]) / self.area
        beta = (self.u[:, 0] * z - self.u[:, 2] * x) / self.area
        hit = (travel >= 0.) & (travel <= 1.) & (alpha >= 0.) & (beta >= 0.) & (alpha + beta <= 1.)
        nearest = np.where(hit, travel, np.inf).argmin(axis=-1)
        found = hit.any(axis=-1, keepdims=True)
        point = np.take_along_axis(points, nearest[..., None, None], axis=-2)[..., 0, :]
        nx, ny, nz = np.moveaxis(normal[nearest], -1, 0)
        # TestLineV normalizes the returned plane in X/Y/Z order.
        squared = (nx * nx + ny * ny) + nz * nz
        scale = np.where(abs(squared - 1.) < 1e-8, np.float32(1), np.float32(1) / np.sqrt(squared))
        scale = np.copysign(scale, ny)
        return np.where(found, point, np.nan), np.where(found, normal[nearest] * scale[..., None], np.nan)


def wheel_contact_velocity(velocity, angular_velocity, hub_lever, surface_normal):
    """Tangential velocity at the hub. Angular velocity has the game's sign."""
    velocity = np.asarray(velocity, dtype=np.float32)
    angular_velocity = np.asarray(angular_velocity, dtype=np.float32)
    hub_lever = np.asarray(hub_lever, dtype=np.float32)
    surface_normal = np.asarray(surface_normal, dtype=np.float32)
    if (race_rust.KERNELS and race_rust.KERNELS.has_impulses and velocity.shape == angular_velocity.shape == (3,)
            and hub_lever.shape == surface_normal.shape and hub_lever.ndim == 2 and hub_lever.shape[1] == 3):
        return race_rust.wheel_velocity(velocity, angular_velocity, hub_lever, surface_normal)
    hub_velocity = velocity[..., None, :] + np.cross(hub_lever, angular_velocity[..., None, :])
    # DoWheelsCollision projects with two cross products at native precision.
    return np.cross(surface_normal, np.cross(hub_velocity, surface_normal))


def suspension_load(length, previous_length, free_length, stiffness, compression_damping, rebound_damping, dt,
                    *, resolved_normal_impact=False, native_precision=False):
    """Spring and damper along the suspension axis, sampled during wheel collision."""
    if native_precision:
        length, previous_length, free_length, stiffness, compression_damping, rebound_damping, dt = (
            np.asarray(value, dtype=np.float32) for value in
            (length, previous_length, free_length, stiffness, compression_damping, rebound_damping, dt))
    compression_rate = (previous_length - length) / dt
    damping = np.where(compression_rate < 0., rebound_damping,
                       np.where(resolved_normal_impact, 0., compression_damping))
    return np.maximum(0., (free_length - length) * stiffness + compression_rate * damping)


def suspension_support(spring_load, surface_normal, body_up, *, native_precision=False):
    """Convert suspension-axis loads to forces along the contact normals."""
    if native_precision:
        spring_load, surface_normal, body_up = (
            np.asarray(value, dtype=np.float32) for value in (spring_load, surface_normal, body_up))
        x, y, z = np.moveaxis(surface_normal * body_up[..., None, :], -1, 0)
        scale = np.float32(1) / np.maximum(np.float32(.5), (z + y) + x)
        return (surface_normal * spring_load[..., None]) * scale[..., None]
    alignment = dot(surface_normal, body_up[..., None, :])
    return surface_normal * spring_load[..., None] / np.maximum(.5, alignment)


def _ls3d_angle_cosine(first, second):
    x, y, z = np.moveaxis(first * second, -1, 0)
    denominator = native_speed(first) * native_speed(second)
    cosine = np.divide((x + z) + y, denominator, out=np.ones_like(denominator), where=denominator >= 1e-8)
    return np.clip(cosine, np.float32(-1), np.float32(1))


def ls3d_slip_sine(rolling, velocity):
    """Use the float32 operation order of LS3D AngleTo before taking the sine."""
    cosine = _ls3d_angle_cosine(np.asarray(rolling, dtype=np.float32), np.asarray(velocity, dtype=np.float32)).astype(float)
    return np.sqrt(np.maximum(0., (1. - cosine) * (1. + cosine)))


def powered_tyre_force(contact_velocity, rolling, spring_load, thrust, rolling_ratio,
                       longitudinal_limit, side_limit, full_grip_sine, *, limit_drive_with_slip=True):
    """Combine dry road slip, rolling resistance and forward driveline force at the hub."""
    rolling_speed = dot(contact_velocity, rolling)[..., 0]
    across = contact_velocity - rolling_speed[..., None] * rolling
    transverse_speed = np.linalg.norm(across, axis=-1)
    slip_sine = ls3d_slip_sine(rolling, contact_velocity)
    lateral = (-across / np.maximum(1., transverse_speed)[..., None]
               * (side_limit * np.minimum(1., slip_sine / full_grip_sine))[..., None])
    fraction_side = np.divide(np.linalg.norm(lateral, axis=-1), side_limit,
                              out=np.zeros_like(transverse_speed), where=side_limit > 0.)
    if limit_drive_with_slip:
        allowed_thrust = longitudinal_limit * np.sqrt(np.maximum(0., 1. - fraction_side ** 2))
        thrust = np.minimum(thrust, allowed_thrust)
    resistance = np.where(rolling_speed < 0., 1., -1.) * rolling_ratio * spring_load
    along = thrust + resistance
    fraction_along = np.divide(along, longitudinal_limit, out=np.zeros_like(transverse_speed),
                               where=longitudinal_limit > 0.)
    force = lateral + along[..., None] * rolling
    friction = np.maximum(1., np.hypot(fraction_along, fraction_side))
    supported = (longitudinal_limit > 0.) & (side_limit > 0.)
    return np.where(supported[..., None], force / friction[..., None], 0.)


def native_powered_tyre_force(velocity, rolling, load, thrust, rolling_ratio, long_limit, side_limit, full_grip_sine):
    """Apply the powered dry-asphalt forces and the directional grip limit in Move."""
    velocity, rolling, load, thrust, rolling_ratio, long_limit, side_limit = (
        np.asarray(value, dtype=np.float32) for value in (velocity, rolling, load, thrust, rolling_ratio, long_limit, side_limit))
    if (race_rust.KERNELS and rolling.ndim == 2 and rolling.shape == velocity.shape and rolling.shape[1] == 3
            and all(array.shape == (len(rolling),) for array in (load, thrust, rolling_ratio, long_limit, side_limit))
            and np.ndim(full_grip_sine) == 0):
        return race_rust.tyre_force(velocity, rolling, load, thrust, rolling_ratio, long_limit, side_limit, full_grip_sine)
    one = np.float32(1)
    x, y, z = np.moveaxis(velocity * rolling, -1, 0)
    rolling_speed = (z + y) + x
    transverse = rolling_speed[..., None] * rolling - velocity
    x, y, z = np.moveaxis(transverse * transverse, -1, 0)
    reciprocal = one / np.maximum(one, _native_length((y + z) + x))
    cosine = _ls3d_angle_cosine(rolling, velocity)
    # The rounded product inside the CRT's acos is reflected in the stored sine.
    slip = np.sqrt((one - cosine) * (one + cosine))
    fraction = np.minimum(one, slip / np.float32(full_grip_sine))
    side = ((transverse * reciprocal[..., None]) * fraction[..., None]) * side_limit[..., None]

    x, y, z = np.moveaxis(side * side, -1, 0)
    side_length = _native_length((y + z) + x)
    long_sq, side_sq = long_limit * long_limit, side_limit * side_limit
    available = long_sq * side_sq - (long_sq * side_length) * side_length
    drive_cap = np.sqrt(np.maximum(np.float32(0), np.divide(available, side_sq, out=np.zeros_like(side_sq),
                                                           where=side_sq > 0)))
    thrust = np.minimum(thrust, drive_cap)
    resistance = np.where(rolling_speed < 0, rolling_ratio, -rolling_ratio) * load
    force = (side + resistance[..., None] * rolling) + thrust[..., None] * rolling

    x, y, z = np.moveaxis(force * force, -1, 0)
    magnitude = _native_length((y + z) + x)
    angle = np.arccos(_ls3d_angle_cosine(force, rolling).astype(float))
    offset = (angle - float(np.float32(np.pi / 2))).astype(np.float32)
    tangent = np.tan(offset.astype(float)).astype(np.float32)
    ellipse = (side_sq * tangent) * tangent + long_sq
    ratio = np.divide(long_limit, ellipse, out=np.zeros_like(ellipse), where=ellipse > 0)
    lateral_cap = (ratio * np.sqrt(ellipse)) * side_limit
    cap = np.sqrt(lateral_cap * lateral_cap + (lateral_cap * tangent) ** 2)
    limited = magnitude > cap
    reciprocal = np.divide(one, magnitude, out=np.zeros_like(magnitude), where=limited & (magnitude > 0))
    return np.where(limited[..., None], (force * reciprocal[..., None]) * cap[..., None], force)


@dataclass(frozen=True)
class ContactChassis:
    mass: float
    inverse_inertia: np.ndarray
    constant_force: np.ndarray
    drag: float
    downforce: np.ndarray
    downforce_points: np.ndarray
    build: str | None = None

    @cached_property
    def _rust_setup(self):
        return np.array([self.mass, self.drag / .65, *self.constant_force, *self.inverse_inertia,
                         *(self.downforce / .65), *self.downforce_points.ravel()], dtype=np.float32)

    def step(self, position, mass_centre, axes, velocity, angular_velocity, speed, motion_direction,
             ground_points, hubs, support, tyre, side_limit, dt):
        """Advance linear and angular velocity for one powered step without a body collision."""
        if self.build is not None:
            return self._native_step(position, mass_centre, axes, velocity, angular_velocity, speed, motion_direction,
                                     ground_points, hubs, support, tyre, side_limit, dt)
        speed, dt = np.asarray(speed), np.asarray(dt)
        right, up, _ = np.moveaxis(axes, -2, 0)
        aero_force = -up[..., None, :] * (speed[..., None] ** 2 * self.downforce)[..., None]
        normal_force = support.sum(axis=-2)
        force = (normal_force + tyre.sum(axis=-2) + self.constant_force + aero_force.sum(axis=-2)
                 - motion_direction * (self.drag * speed ** 2)[..., None])

        # At low speed Move removes a fraction of the lateral support and gravity force.
        side_cap = side_limit.sum(axis=-1, keepdims=True)
        sideways = np.clip(dot(normal_force + self.constant_force, right), -side_cap, side_cap)
        force -= right * sideways * np.maximum(0., 1. - speed / 3.)[..., None]

        updated_velocity = velocity + force * (dt / self.mass)[..., None]
        ground_lever = ground_points - mass_centre[..., None, :]
        hub_lever = hubs - mass_centre[..., None, :]
        aero_lever = (position - mass_centre)[..., None, :] + self.downforce_points @ axes
        moment = (np.cross(support, ground_lever) + np.cross(tyre, hub_lever)).sum(axis=-2)
        moment += np.cross(aero_force, aero_lever).sum(axis=-2)
        local_moment = dot(axes, moment[..., None, :])[..., 0] * self.inverse_inertia
        updated_turn = angular_velocity + np.sum(axes * local_moment[..., :, None], axis=-2) * dt[..., None]
        return updated_velocity, updated_turn

    def _native_step(self, position, centre, axes, velocity, angular, speed, direction, ground, hubs,
                     support, tyre, side_limits, dt):
        position, centre, axes, velocity, angular, speed, direction, ground, hubs, support, tyre, side_limits, dt = (
            np.asarray(value, dtype=np.float32) for value in
            (position, centre, axes, velocity, angular, speed, direction, ground, hubs, support, tyre, side_limits, dt))
        if (race_rust.KERNELS and race_rust.KERNELS.has_impulses and axes.shape == (3, 3) and speed.ndim == dt.ndim == 0
                and all(vector.shape == (3,) for vector in (position, centre, velocity, angular, direction))
                and ground.ndim == 2 and ground.shape[1] == 3 and ground.shape == hubs.shape == support.shape == tyre.shape
                and side_limits.shape == (len(ground),) and self.constant_force.shape == self.inverse_inertia.shape == (3,)
                and self.downforce.shape == (2,) and self.downforce_points.shape == (2, 3)):
            return race_rust.body_impulse(self._rust_setup, position, centre, axes, velocity, angular, direction,
                                          speed, dt, self.build, ground, hubs, support, tyre, side_limits)
        basis = frame_axes(axes)
        aero_points = world_point(self.downforce_points.astype(np.float32), basis[..., None, :, :], position[..., None, :])
        # Stored coefficients include density. Engine multiplies by it after the speed squared.
        speed_squared = speed * speed
        downforce = (self.downforce / .65).astype(np.float32) * speed_squared[..., None] * np.float32(.65)
        drag = np.float32(self.drag / .65) * speed_squared * np.float32(.65)
        aero_force = -axes[..., 1, None, :] * downforce[..., None]
        aero = np.cross(aero_force, aero_points - centre[..., None, :])
        suspension = np.cross(support, ground - centre[..., None, :])
        tyre_moment = np.cross(tyre, hubs - centre[..., None, :])
        moment = aero[..., 0, :] + aero[..., 1, :]
        force = (aero_force[..., 0, :] + aero_force[..., 1, :]) - drag[..., None] * direction
        normal_force = np.zeros_like(force)
        side_cap = np.zeros_like(speed)
        for index in range(suspension.shape[-2] - 1, -1, -1):
            moment = (moment + suspension[..., index, :]) + tyre_moment[..., index, :]
            force = (force + support[..., index, :]) + tyre[..., index, :]
            normal_force += support[..., index, :]
            side_cap += side_limits[..., index]

        zero = np.zeros_like(position)
        origin = position if self.build == '1.0' else zero
        inverse, translation = inverse_frame(basis, origin)
        gravity = self.constant_force.astype(np.float32)
        lateral = (world_point(normal_force, inverse, zero) + world_point(gravity, inverse, zero))[..., 0]
        lateral = np.clip(lateral, -side_cap, side_cap)
        damp = np.maximum(np.float32(0), np.float32(1) - speed * np.float32(1 / 3))
        correction = np.stack((-damp * lateral, np.zeros_like(speed), np.zeros_like(speed)), axis=-1)
        force = (force + transform_in_place(correction, basis, zero)) + gravity
        velocity = velocity + force * (dt / np.float32(self.mass))[..., None]
        inertia = self.inverse_inertia.astype(np.float32)
        if self.build == '1.0':
            # 1.0 composes the affine matrices, scaling only the inverse linear block.
            linear = world_point(inverse * inertia, basis[..., None, :, :], np.zeros_like(basis))
            shift = world_point(translation, basis, origin)
            acceleration = transform_in_place(moment, linear, shift)
        else:
            local = transform_in_place(moment, inverse, translation) * inertia
            acceleration = transform_in_place(local, basis, origin)
        return velocity, angular + acceleration * dt[..., None]
