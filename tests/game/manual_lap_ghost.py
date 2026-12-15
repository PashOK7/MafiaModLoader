"""Stage a native manual recording against the same car's saved release."""
import argparse
from contextlib import closing
import json
import math
from pathlib import Path, PureWindowsPath

import numpy as np

from asphalt_sector import Game
from race_native_pose import frame_axes


def recorded_trace(path, release_tick, finish_tick, wheel_radius, timing_gate=None):
    rows = []
    with path.open(encoding='utf-8') as recording:
        for line in recording:
            for row in json.loads(line).get('samples', []):
                tick = row['tick']
                if tick > finish_tick:
                    break
                if tick >= release_tick:
                    if tick != release_tick + len(rows) or row['mission_step_ms'] <= 0:
                        raise ValueError(f'missing or invalid recording sample at tick {tick}')
                    rows.append(row)
            if len(rows) == finish_tick - release_tick + 1:
                break
    if len(rows) != finish_tick - release_tick + 1 or len(rows) < 2:
        raise ValueError('recording does not contain the whole attempt')
    times = np.cumsum([0] + [row['mission_step_ms'] for row in rows[1:]])
    if timing_gate is None:
        grid = np.arange(0, times[-1] + 8, 16)
        grid[-1] = times[-1]
    else:
        centre = np.array(timing_gate['centre_xz'])
        forward = np.array(timing_gate['forward_xz'])
        side = forward[::-1] * [1, -1]
        lower, upper = timing_gate['bounds_m']

        def crossing(a, b):
            before, after = (np.array(rows[index]['position_after_native'])[[0, 2]] - centre
                             for index in (a, b))
            entry, exit = before @ forward, after @ forward
            if not entry < 0 <= exit:
                raise ValueError('the reference ticks must bracket the timing line')
            fraction = -entry / (exit - entry)
            lateral = (before + fraction * (after - before)) @ side
            if not lower <= lateral <= upper:
                raise ValueError('the reference crossing is outside the timing line')
            return times[a] + fraction * (times[b] - times[a])

        start, finish = crossing(0, 1), crossing(-2, -1)
        grid = np.minimum(start + 16 * np.arange(math.ceil((finish - start) / 16) + 1), finish)
    if len(grid) < 2:
        raise ValueError('recording must cover two playback poses')
    samples = np.array([row['position_after_native'] + row['up_after_native'] + row['forward_after_native']
                        for row in rows])
    samples = np.stack([np.interp(grid, times, column) for column in samples.T], axis=1)
    axes = np.zeros((len(grid), 3, 3), dtype=np.float32)
    axes[:, 1:] = samples[:, 3:].reshape(-1, 2, 3)
    poses = [position.tolist() + basis.ravel().tolist()
             for position, basis in zip(samples[:, :3], frame_axes(axes), strict=True)]
    direction = np.array([row['forward_after_native'] for row in rows])
    velocity = np.array([row['after_native']['velocity'] for row in rows])
    speed = np.sum(direction * velocity, axis=1)
    phase = np.r_[0., np.cumsum((speed[:-1] + speed[1:]) * .5 * np.diff(times) / (1000 * wheel_radius))]
    spin = np.remainder(np.interp(grid, times, phase), math.tau)
    steer = np.interp(grid, times, [row['steering_angle_rad'] for row in rows])
    nearest = np.searchsorted(times, grid, side='right') - 1
    motion = [[float(angle), float(roll), rows[i]['brake'] > .05]
              for angle, roll, i in zip(steer, spin, nearest, strict=True)]
    return poses, motion


def stage(game, setup, recording, release_tick, finish_tick, label):
    live = game.call('car')
    model_file = game.call('model.file', actor=live['car'])['file']
    if (game.call('game')['mission_name'] != setup['mission']
            or PureWindowsPath(model_file).name.lower() != setup['model'].lower()
            or math.dist(live['pos'], setup['position']) > .01
            or live['speed_kmh'] > .1):
        raise RuntimeError('restore the matching stationary release before staging the manual ghost')
    radii = [game.tool('mem_read', addr=hex(int(wheel['wheel'], 16) + 0x10c), size=4,
                       **{'as': 'f32'})['value'][0] for wheel in live['wheels']]
    if len(radii) != 4 or not all(math.isfinite(radius) and radius > 0 for radius in radii):
        raise RuntimeError('the live car did not report four native wheel radii')
    poses, motion = recorded_trace(recording, release_tick, finish_tick, sum(radii) / len(radii))
    if math.dist(live['pos'], poses[0][:3]) > .02:
        raise RuntimeError('the manual recording starts at a different release')
    gates = setup['gates'][setup['lap_start_gate_zero_based']:]
    if gates[-1] == gates[0]:
        gates = gates[:-1]
    game.call('camera.game', follow='player', mode=9)
    status = game.call('race_ghost.start', model=setup['model'], step_ms=16, poses=poses,
                       manual_actor=int(live['car'], 16), wait_for_accelerate=True,
                       pose_source='native_body', motion=motion, opacity=.5, label=label, color=0xFF8FE8CE,
                       lap_gates=gates)
    if not status['waiting_for_accelerate'] or status['samples'] != len(poses):
        raise RuntimeError(f'manual ghost failed to arm: {status}')
    return status


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('recording', type=Path)
    parser.add_argument('setup', type=Path)
    parser.add_argument('release_tick', type=int)
    parser.add_argument('finish_tick', type=int)
    parser.add_argument('--label', default='YOUR GHOST')
    parser.add_argument('--game', default='1.2')
    args = parser.parse_args()
    with closing(Game(args.game)) as game:
        print(json.dumps(stage(game, json.loads(args.setup.read_bytes()), args.recording, args.release_tick,
                               args.finish_tick, args.label), indent=2))
