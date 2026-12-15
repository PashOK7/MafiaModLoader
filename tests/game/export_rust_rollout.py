"""Convert a trusted local rollout snapshot to the standalone Rust input format."""
import argparse
import json
import math
from pathlib import Path
import pickle
from statistics import median
from time import perf_counter

import numpy as np

from asphalt_sector import FINISH, LINE
from improve_bolt import Schedule
from shift_sweep import SweepState


def wheel_data(contact):
    return {name: getattr(contact, name).tolist()
            for name in ('ground', 'hubs', 'normals', 'rolling', 'velocity', 'length', 'load')} | {
                'travel': contact.travel_since_ray.tolist(), 'offset': contact.active_offset.tolist()}


def export(snapshot, source, schedule, seed):
    m = pickle.loads(snapshot)
    setup, chassis, drive, steering = m.setup, m.chassis, m.power, m.dynamics.steering
    if (chassis.build not in ('1.0', '1.2') or len(setup.mounts) != 4 or setup.rust_wheels is None
            or not drive.native_force or not drive.native.launch_rpm or drive._rust_power is None):
        raise ValueError('the standalone runner requires a four-wheel native powered snapshot')
    if m.surface.rust_mesh is None:
        raise ValueError('missing native road planes')
    phase = m.roughness
    config, curve, ratios, divisors = drive._rust_power
    wheels, _ = setup.rust_wheels
    packed = [{'mount': row[:3].tolist(), **dict(zip(('radius', 'free', 'stiffness', 'compression', 'rebound'),
                                                   row[3:].tolist(), strict=True))} for row in wheels]
    plane, triangles = m.surface.rust_mesh
    valid = np.all(np.isfinite(triangles), axis=1) & np.all(np.isfinite(plane), axis=1)
    segments = []
    for i, (a, b) in enumerate(zip(LINE.points, LINE.points[1:])):
        dx, dz = b[0] - a[0], b[1] - a[1]
        segments.append([*a, dx, dz, dx * dx + dz * dz, math.hypot(dx, dz), LINE.distance[i]])
    return {
        'version': 1, 'build_10': chassis.build == '1.0', 'keep_small': m.dynamics.keeps_small_rotations,
        'rotation_centre': list(m.dynamics.rotation_centre),
        'chassis': {'mass': chassis.mass, 'drag_per_density': chassis.drag / .65,
                    'gravity': chassis.constant_force.tolist(), 'inverse_inertia': chassis.inverse_inertia.tolist(),
                    'downforce_per_density': (chassis.downforce / .65).tolist(), 'aero_points': chassis.downforce_points.tolist()},
        'engine': dict(zip(('minimum_throttle', 'drag', 'health', 'clutch_torque', 'inertia', 'redline',
                            'launch_start', 'launch_end', 'crank_end', 'clutch_target', 'first_ratio',
                            'first_divisor', 'clutch_release', 'clutch_recovery'), config.tolist(), strict=True)),
        'curve': curve.tolist(), 'ratios': np.column_stack((ratios, divisors)).tolist(),
        'wheels': packed, 'mount64': setup.mounts.tolist(),
        'radius64': setup.radius.tolist(), 'free64': setup.free_length.tolist(),
        'driven': setup.driven.tolist(), 'steered': setup.steered.astype(int).tolist(),
        'rolling_ratio': float(setup.rolling_distance), 'long_grip': float(setup.longitudinal_grip),
        'side_grip': float(setup.lateral_grip), 'force_limit': float(setup.force_limit),
        'full_grip_sine': float(setup.full_grip_sine),
        'steering': dict(top=steering.top_speed, low=steering.low_speed_lock, high=steering.high_speed_lock,
                         turn_low=steering.turn_in_low, turn_high=steering.turn_in_high,
                         return_low=steering.return_low, return_high=steering.return_high,
                         direct=steering.direct, linearity=steering.linearity, split=float(setup.steering_split * steering.low_speed_lock)),
        'planes': plane[valid].tolist(), 'triangles': triangles[valid].tolist(),
        'initial': {'position': m.position.tolist(), 'centre': m.centre.tolist(), 'axes': m.axes.tolist(),
                    'velocity': m.velocity.tolist(), 'angular': m.angular_velocity.tolist(), 'steer': float(m.steer_angle),
                    **{key: getattr(drive, key)[0].item() for key in
                       ('speed', 'rpm', 'gear', 'selected', 'clutch', 'launching', 'wait', 'lug', 'brake')},
                    'latch': float(drive.launch_clutch[0]), 'contacts': wheel_data(m.contacts),
                    'roughness': {'flat': phase.flat_m.tolist(), 'bump': phase.bump_m.tolist(),
                                  'pending': phase.pending_m.tolist(), 'travel': phase.travel_m.tolist()}},
        'segments': segments, 'finish': FINISH, 'finish_point': LINE.point(FINISH),
        'controls': schedule.steering, 'shifts': schedule.shifts, 'seed': seed, 'reference': str(source.resolve()),
    }


def save_tick(output, m):
    power, c, phase = m.power, m.contacts, m.roughness.phase
    for values in (m.position, m.centre, m.axes, m.velocity, m.angular_velocity,
                   (m.steer_angle, power.speed[0], power.clutch[0], power.launch_clutch[0])):
        output.write(np.asarray(values, dtype='<f4').tobytes())
    output.write(np.asarray((power.rpm[0], power.wait[0], power.lug[0], power.brake[0]), dtype='<f8').tobytes())
    output.write(bytes((power.gear[0], power.selected[0], int(power.launching[0]))))
    for values in (c.ground, c.hubs, c.normals, c.rolling, c.velocity, c.travel_since_ray,
                   c.length, c.load, c.active_offset, phase.flat_m, phase.bump_m, phase.pending_m, phase.travel_m):
        output.write(np.asarray(values, dtype='<f4').tobytes())
    output.write(np.asarray(m.roughness.states, dtype='<u4').tobytes())


def drive(snapshot, schedule, seed, output=None):
    state = SweepState(snapshot, seed)
    start = perf_counter()
    for tick, command in enumerate(schedule.steering):
        old_tick = state.tick
        state.step(command, tick in schedule.shifts)
        if output and state.tick != old_tick:
            save_tick(output, state.model)
        if state.rejected:
            break
    return perf_counter() - start, state.report()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--snapshot', type=Path, required=True)
    parser.add_argument('--schedule', type=Path, required=True)
    parser.add_argument('--seed', type=int, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--trace', type=Path)
    parser.add_argument('--benchmark', type=int, default=0)
    args = parser.parse_args()
    snapshot = args.snapshot.read_bytes()
    schedule = Schedule.from_segments(json.loads(args.schedule.read_bytes())['segments'])
    scene = export(snapshot, args.schedule, schedule, args.seed)
    with args.output.open('x', encoding='utf-8') as file:
        json.dump(scene, file, allow_nan=False)
    if args.trace:
        with args.trace.open('xb') as handle:
            _, report = drive(snapshot, schedule, args.seed, handle)
        print(json.dumps(report))
    if args.benchmark:
        print(json.dumps({'median_s': median(drive(snapshot, schedule, args.seed)[0]
                                             for _ in range(args.benchmark))}))
