"""Optional release-built Rust kernels for the native-precision race rollout."""
import ctypes
import os
from pathlib import Path
import sys

import numpy as np


def _load():
    mode = os.environ.get('MML_RACE_BACKEND', 'auto')
    if mode == 'python':
        return None
    if mode not in ('auto', 'rust'):
        raise ValueError('MML_RACE_BACKEND must be auto, rust or python')
    names = {'win32': 'mml_race_kernels.dll', 'darwin': 'libmml_race_kernels.dylib'}
    path = (Path(__file__).resolve().parents[1] / 'build' / 'race-rust' / 'release' /
            names.get(sys.platform, 'libmml_race_kernels.so'))
    if not path.is_file():
        if mode == 'rust':
            raise RuntimeError(f'Rust race kernels are required at {path}')
        return None
    return load_library(path)


def load_library(path):
    lib = ctypes.CDLL(str(Path(path).resolve()))
    lib.mml_race_kernel_version.argtypes = []
    lib.mml_race_kernel_version.restype = ctypes.c_uint32
    version = lib.mml_race_kernel_version()
    if version not in (2, 3, 4, 5, 6):
        raise RuntimeError(f'incompatible Rust race kernels: {path}')
    lib.has_impulses = version >= 3
    lib.has_power = version >= 4
    lib.has_suspension = version >= 5
    lib.has_service_brake = version >= 6
    pointer, scalar, flag = ctypes.c_void_p, ctypes.c_float, ctypes.c_uint8
    signatures = {
        'frame_axes': [pointer] * 2,
        'inverse_frame': [pointer] * 4,
        'advance_pose': [pointer] * 5 + [scalar, pointer, flag] + [pointer] * 3,
        'wheel_rolling': [pointer] * 5 + [ctypes.c_size_t, scalar, scalar, scalar, flag, pointer],
        'tyre_force': [pointer] * 7 + [ctypes.c_size_t, scalar, pointer],
        'road_hits': [pointer] * 3 + [ctypes.c_size_t, pointer, pointer, ctypes.c_size_t, pointer, pointer],
    }
    if lib.has_impulses:
        signatures.update(
            body_impulse=[pointer] * 7 + [scalar, scalar, flag] + [pointer] * 5
                         + [ctypes.c_size_t, pointer, pointer],
            wheel_velocity=[pointer] * 4 + [ctypes.c_size_t, pointer],
        )
    if lib.has_power:
        signatures.update(
            power_prepare=[pointer, pointer, ctypes.c_size_t, ctypes.c_double] + [scalar] * 6 + [flag, pointer],
            power_finish=[pointer, ctypes.c_double] + [scalar] * 7 + [flag, flag, scalar, pointer],
        )
    if lib.has_suspension:
        signatures.update(prepare_contacts=[pointer] * 11 + [ctypes.c_size_t] + [pointer] * 5
                          + [ctypes.c_double] + [scalar] * 4 + [flag, pointer, pointer, ctypes.c_size_t, pointer])
    if lib.has_service_brake:
        signatures['tyre_force_braked'] = [pointer] * 8 + [ctypes.c_size_t, scalar, pointer]
    for name, signature in signatures.items():
        entry = getattr(lib, 'mml_race_' + name)
        entry.argtypes = signature
        entry.restype = ctypes.c_uint8 if name == 'prepare_contacts' else None
    return lib


KERNELS = _load()


def _pointer(data):
    return data.ctypes.data


def frame_axes(axes):
    result = np.empty((3, 3), np.float32)
    axes = np.require(axes, requirements=('C', 'A'))
    KERNELS.mml_race_frame_axes(_pointer(axes), _pointer(result))
    return result


def inverse_frame(axes, position):
    inverse, translation = np.empty((3, 3), np.float32), np.empty(3, np.float32)
    axes, position = (np.require(array, requirements=('C', 'A')) for array in (axes, position))
    KERNELS.mml_race_inverse_frame(_pointer(axes), _pointer(position), _pointer(inverse), _pointer(translation))
    return inverse, translation


def advance_pose(position, centre, axes, velocity, angular, dt, offset, keep_small):
    inputs = tuple(np.require(array, requirements=('C', 'A'))
                   for array in (position, centre, axes, velocity, angular, offset))
    outputs = np.empty(3, np.float32), np.empty(3, np.float32), np.empty((3, 3), np.float32)
    KERNELS.mml_race_advance_pose(*map(_pointer, inputs[:5]), float(dt), _pointer(inputs[5]),
                                bool(keep_small), *map(_pointer, outputs))
    return outputs


def wheel_rolling(axes, basis, normals, angle, steered, outside, lock, split, build):
    inputs = (np.require(array, dtype=dtype, requirements=('C', 'A')) for array, dtype in
              zip((axes, basis, normals, steered, outside), (np.float32,) * 3 + (np.bool_,) * 2, strict=True))
    retained = tuple(inputs)
    result = np.empty(normals.shape, np.float32)
    KERNELS.mml_race_wheel_rolling(*map(_pointer, retained), len(normals), float(angle), lock, split,
                                  build == '1.0', _pointer(result))
    return result


def tyre_force(velocity, rolling, load, thrust, ratio, longitudinal, lateral, grip):
    inputs = tuple(np.require(array, requirements=('C', 'A')) for array in
                   (velocity, rolling, load, thrust, ratio, longitudinal, lateral))
    result = np.empty(rolling.shape, np.float32)
    KERNELS.mml_race_tyre_force(*map(_pointer, inputs), len(rolling), grip, _pointer(result))
    return result


def tyre_force_braked(velocity, rolling, load, thrust, ratio, longitudinal, lateral, service, grip):
    if KERNELS is None or not KERNELS.has_service_brake:
        raise RuntimeError('braked contacts require the Rust service-brake kernel')
    shape = np.shape(rolling)
    if len(shape) < 2 or shape[-1] != 3:
        raise ValueError('wheel rolling directions must contain vectors of three coordinates')
    vectors = tuple(np.ascontiguousarray(np.broadcast_to(a, shape), dtype=np.float32)
                    for a in (velocity, rolling))
    scalars = tuple(np.ascontiguousarray(np.broadcast_to(a, shape[:-1]), dtype=np.float32)
                    for a in (load, thrust, ratio, longitudinal, lateral, service))
    result = np.empty(shape, np.float32)
    KERNELS.mml_race_tyre_force_braked(*map(_pointer, (*vectors, *scalars)), result.size // 3,
                                      grip, _pointer(result))
    return result


def road_hits(mounts, up, reaches, planes, triangles):
    mounts, up, reaches, planes = (np.require(array, dtype=np.float32, requirements=('C', 'A'))
                                  for array in (mounts, up, reaches, planes))
    hits, normals = np.empty(mounts.shape, np.float32), np.empty(mounts.shape, np.float32)
    KERNELS.mml_race_road_hits(_pointer(mounts), _pointer(up), _pointer(reaches), len(mounts),
                               _pointer(planes), _pointer(triangles), len(triangles),
                               _pointer(hits), _pointer(normals))
    return hits, normals


def body_impulse(setup, position, centre, axes, velocity, angular, direction, speed, dt, build,
                 ground, hubs, support, tyre, side):
    body = tuple(np.require(array, requirements=('C', 'A'))
                 for array in (setup, position, centre, axes, velocity, angular, direction))
    wheels = tuple(np.require(array, requirements=('C', 'A')) for array in (ground, hubs, support, tyre, side))
    next_velocity, next_angular = np.empty(3, np.float32), np.empty(3, np.float32)
    KERNELS.mml_race_body_impulse(*map(_pointer, body), float(speed), float(dt), build == '1.0',
                                  *map(_pointer, wheels), len(ground), _pointer(next_velocity), _pointer(next_angular))
    return next_velocity, next_angular


def wheel_velocity(velocity, angular, arms, normals):
    inputs = tuple(np.require(array, requirements=('C', 'A')) for array in (velocity, angular, arms, normals))
    result = np.empty(arms.shape, np.float32)
    KERNELS.mml_race_wheel_velocity(*map(_pointer, inputs), len(arms), _pointer(result))
    return result


def power_prepare(config, curve, rpm, speed, gas, clutch, ratio, divisor, latch, launching):
    result = np.empty(7, np.float32)
    KERNELS.mml_race_power_prepare(_pointer(config), _pointer(curve), len(curve), rpm, speed, gas, clutch,
                                   ratio, divisor, latch, bool(launching), _pointer(result))
    return result


def power_finish(config, rpm, speed, ratio, divisor, motor, clutch, dt, grip, waiting, launch, coupling):
    result = np.empty(3, np.float32)
    KERNELS.mml_race_power_finish(_pointer(config), rpm, speed, ratio, divisor, motor, clutch, dt, grip,
                                  bool(waiting), bool(launch), coupling, _pointer(result))
    return result


def prepare_contacts(wheels, steered, outside, previous, position, centre, axes, velocity, angular,
                     speed, angle, lock, split, dt, build, mesh):
    planes, triangles = mesh
    vectors = tuple(np.require(array, dtype=np.float32, requirements=('C', 'A'))
                    for array in (previous.ground, previous.hubs, previous.normals, previous.velocity,
                                  previous.travel_since_ray, previous.length, previous.active_offset,
                                  position, centre, axes, velocity, angular))
    loaded = previous.load > 0
    output = np.empty(20 * len(wheels), np.float32)
    count = len(wheels)
    valid = KERNELS.mml_race_prepare_contacts(
        _pointer(wheels), *map(_pointer, vectors[:7]), _pointer(loaded), _pointer(steered), _pointer(outside), count,
        *map(_pointer, vectors[7:]), speed, angle, lock, split, dt, build == '1.0', _pointer(planes),
        _pointer(triangles), len(triangles), _pointer(output))
    if not valid:
        return None
    groups = tuple(output[start * count:end * count].reshape(count, 3)
                   for start, end in ((0, 3), (3, 6), (6, 9), (9, 12), (12, 15), (17, 20)))
    ground, hubs, normal, rolling, tangent, travel = groups
    return (ground, hubs, normal, rolling, tangent, output[15 * count:16 * count],
            output[16 * count:17 * count], previous.active_offset, travel)
