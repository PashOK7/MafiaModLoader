"""Single-precision LS3D math for the dry-road body and contact rollout."""

import numpy as np
import race_rust


def world_point(point, axes, origin):
    """Apply S_vector::operator*, including its addition order."""
    x, y, z = np.moveaxis(point[..., :, None] * axes, -2, 0)
    return ((x + origin) + y) + z


def transform_in_place(vector, axes, origin):
    """Apply the arithmetic of S_vector::operator*= and return the result."""
    x, y, z = np.moveaxis(vector[..., :, None] * axes, -2, 0)
    return np.stack(((z + y + x)[..., 0], (z + x + y)[..., 1], (z + x + y)[..., 2]), axis=-1) + origin


def _normal_scale(squared):
    return np.where(abs(squared - 1.) < 1e-8, np.float32(1), np.float32(1) / np.sqrt(squared))


def frame_axes(axes):
    """Build the LS3D frame from the non-degenerate forward and up of a car."""
    if race_rust.KERNELS and isinstance(axes, np.ndarray) and axes.shape == (3, 3) and axes.dtype == np.float32:
        return race_rust.frame_axes(axes)
    _, up, forward = np.moveaxis(axes, -2, 0)

    def scalar(left, right):
        x, y, z = np.moveaxis(left * right, -1, 0)
        return (z + y) + x

    def normalize(vector):
        return vector * _normal_scale(scalar(vector, vector))[..., None]

    facing = normalize(forward)
    projected_up = up - scalar(up, facing)[..., None] * facing
    return np.stack((normalize(np.cross(projected_up, forward)), normalize(projected_up), facing), axis=-2)


def inverse_frame(axes, position):
    """Invert the linear block and translation of an LS3D car frame."""
    if (race_rust.KERNELS and isinstance(axes, np.ndarray) and isinstance(position, np.ndarray)
            and axes.shape == (3, 3) and position.shape == (3,) and
            axes.dtype == position.dtype == np.float32):
        return race_rust.inverse_frame(axes, position)
    x, y, z = np.moveaxis(axes, -2, 0)
    adjugate = np.stack((np.cross(y, z), np.cross(z, x), np.cross(x, y)), axis=-1)
    products = x * adjugate[..., :, 0]
    determinant = (products[..., 0] + products[..., 1]) + products[..., 2]
    inverse = adjugate * (np.float32(1) / determinant)[..., None, None]
    x, y, z = np.moveaxis(position[..., :, None] * inverse, -2, 0)
    translation = -np.stack(((x + z + y)[..., 0], (y + z + x)[..., 1], (y + x + z)[..., 2]), axis=-1)
    return inverse, translation


def _quaternion(axis, angle):
    half = (angle * np.float32(.5)).astype(float)
    cosine = np.cos(half)
    vector = (np.sin(half)[..., None] * axis).astype(np.float32)
    x, y, z = np.moveaxis(vector * vector, -1, 0)
    # FCOS keeps its extended result on the x87 stack while Make stores the scalar.
    scale = _normal_scale(((x + y) + z) + (cosine * cosine).astype(np.float32))
    return cosine.astype(np.float32) * scale, vector * scale[..., None]


def _multiply_quaternions(left, right):
    lw, lv = left
    rw, rv = right
    x, y, z = np.moveaxis(lv * rv, -1, 0)
    return lw * rw - ((x + y) + z), (lv * rw[..., None] + rv * lw[..., None]) + np.cross(lv, rv)


def _rotation_matrix(quaternion, keeps_small_rotations):
    scalar, vector = quaternion
    x, y, z = np.moveaxis(vector, -1, 0)
    x2, y2, z2 = x + x, y + y, z + z
    xx, xy, xz, yy, yz, zz = x2 * x, y2 * x, z2 * x, y2 * y, z2 * y, z2 * z
    wx, wy, wz = x2 * scalar, y2 * scalar, z2 * scalar
    matrix = np.stack((1 - (zz + yy), xy - wz, wy + xz,
                       wz + xy, 1 - (zz + xx), yz - wx,
                       xz - wy, wx + yz, 1 - (yy + xx)), axis=-1).reshape(*scalar.shape, 3, 3)
    vector_squared = (x * x + y * y) + z * z
    # fps_unlock retains only small rotations with a scalar that rounds to one.
    tiny = (abs(scalar) <= 1 + 2.5e-7) & (vector_squared > 0) & (vector_squared < 1e-6)
    rotates = (abs(scalar) < 1.) | (keeps_small_rotations & tiny)
    return np.where(rotates[..., None, None], matrix, np.eye(3, dtype=np.float32))


def wheel_rolling_directions(axes, basis, normals, steering_angle, steered, outside, low_speed_lock, steering_split,
                             build):
    """Compute the steered frame's forward axis and its contact-plane direction."""
    if (race_rust.KERNELS and all(isinstance(array, np.ndarray) for array in (axes, basis, normals, steered, outside))
            and axes.shape == basis.shape == (3, 3) and axes.dtype == basis.dtype == np.float32
            and np.ndim(steering_angle) == 0 and normals.ndim == 2 and normals.shape[1] == 3
            and steered.shape == outside.shape == (len(normals),)):
        return race_rust.wheel_rolling(axes, basis, normals, steering_angle, steered, outside,
                                       low_speed_lock, steering_split * low_speed_lock, build)
    angle = np.asarray(steering_angle, dtype=np.float32)[..., None]
    lock = np.float32(low_speed_lock)
    split = np.float32(steering_split * low_speed_lock)
    reduction = np.copysign((abs(angle) / lock) * split, angle)
    wheel_angles = -(angle - np.where(outside, reduction, np.float32(0)))
    vertical = np.array([0., 1., 0.], dtype=np.float32)
    scalar, vector = _quaternion(vertical, wheel_angles)
    x, y, z = np.moveaxis(vector * vector, -1, 0)
    scale = np.float32(1) / np.sqrt(((x + y) + z) + scalar * scalar)
    # The wheel frame applies its own threshold even with fps_unlock enabled.
    rotation = _rotation_matrix((scalar * scale, vector * scale[..., None]), False)
    wheel_forward = world_point(rotation[..., 2, :], basis, np.zeros(3, dtype=np.float32))
    x, y, z = np.moveaxis(wheel_forward * wheel_forward, -1, 0)
    wheel_forward *= _normal_scale((x + y) + z)[..., None]
    right, up, _ = axes
    lateral_axis = np.where(steered[:, None], np.cross(up, wheel_forward), right)
    rolling = np.cross(lateral_axis, normals.astype(np.float32))
    x, y, z = np.moveaxis(rolling * rolling, -1, 0)
    squared = (z + y) + x if build == '1.0' else ((x + y) + z)
    return rolling * _normal_scale(squared)[..., None]


def advance_body_pose(position, centre, axes, velocity, angular_velocity, dt, offset, *, keeps_small_rotations):
    """Rotate around the stored world centre, then apply the linear displacement."""
    position, centre, axes, velocity, angular_velocity, dt, offset = (
        np.asarray(value, dtype=np.float32) for value in (position, centre, axes, velocity, angular_velocity, dt, offset))
    if (race_rust.KERNELS and axes.shape == (3, 3) and dt.ndim == 0 and np.ndim(keeps_small_rotations) == 0
            and all(value.shape == (3,) for value in (position, centre, velocity, angular_velocity, offset))):
        return race_rust.advance_pose(position, centre, axes, velocity, angular_velocity, dt, offset,
                                      keeps_small_rotations)
    zero = np.zeros_like(position)
    inverse, _ = inverse_frame(frame_axes(axes), zero)
    angles = world_point(angular_velocity * dt[..., None], inverse, zero)
    right, up, forward = (_quaternion(axes[..., i, :], angles[..., i]) for i in range(3))
    rotation = _rotation_matrix(_multiply_quaternions(_multiply_quaternions(right, up), forward), keeps_small_rotations)

    # Move composes T(-centre), rotation and T(centre) as two matrix products.
    pivot_translation = world_point(-centre, rotation, zero) + centre
    position = transform_in_place(position, rotation, pivot_translation) + velocity * dt[..., None]
    forward = transform_in_place(axes[..., 2, :], rotation, zero)
    up = transform_in_place(axes[..., 1, :], rotation, zero)
    right = np.cross(up, forward)
    axes = np.stack((right, np.cross(forward, right), forward), axis=-2)
    x, y, z = np.moveaxis(axes * axes, -1, 0)
    axes *= _normal_scale((x + y) + z)[..., None]
    centre = world_point(offset, frame_axes(axes), position)
    return position, centre, axes
