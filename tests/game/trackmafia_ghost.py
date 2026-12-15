"""Convert a recorded Mafia 1.0 TrackMafia v3 lap into a gate-synced race ghost."""

import argparse
import hashlib
import json
from pathlib import Path
import struct

import numpy as np


def convert(recording, line, model, wheel_radius, step_ms):
    data = recording.read_bytes()
    magic, version, count, stride, fps, finish_ms, build, _ = struct.unpack_from('<4s7I', data)
    if (magic, version, stride, fps, build) != (b'MGCR', 3, 8744, 10, 10) \
            or count < 2 or len(data) != 32 + count * stride:
        raise ValueError('Expected a complete TrackMafia v3 10 Hz recording from Mafia 1.0')
    records = np.frombuffer(data, dtype='<u4', offset=32).reshape(count, stride // 4)
    times = records[:, 0].astype(float)
    if not np.all(records[:, 2] == 0x63BC08) or not np.all(np.diff(times) == 100):
        raise ValueError('The recording has an unknown actor layout or a missing 100 ms sample')

    fields = records.view('<f4')
    car = fields[:, 2:]
    speed = fields[:, 1].astype(float) / 3.6
    position = car[:, 0x24//4:0x30//4].astype(float)
    facing = car[:, 0x30//4:0x3c//4]
    axes = np.stack([car[:, offset//4:offset//4+3]
                     for offset in (0xdd4, 0xde4, 0xdf4)], axis=1).astype(float)
    steer = car[:, 0x714//4].astype(float)
    if not np.allclose(car[:, 0x40c//4:0x418//4], position, atol=.001) \
            or not np.allclose(axes[:, 2], facing, atol=.001) \
            or not np.allclose(axes @ np.swapaxes(axes, 1, 2), np.eye(3), atol=.003) \
            or not np.allclose(np.linalg.det(axes), 1., atol=.003):
        raise ValueError('The recorded vehicle frame does not agree with the actor position and facing')
    if not np.isfinite(steer).all() or np.max(np.abs(steer)) > np.pi / 2 \
            or not np.isfinite(speed).all() or np.any(speed < 0):
        raise ValueError('Invalid recorded wheel angles or speed')

    centre, forward, bounds = [np.asarray(line[key]) for key in ('centre_xz', 'forward_xz', 'bounds_m')]
    relative = position[:, [0, 2]] - centre
    distances = relative @ forward
    lateral = relative @ [forward[1], -forward[0]]
    for i in np.flatnonzero((distances[:-1] <= 0.) & (distances[1:] > 0.)):
        fraction = -distances[i] / (distances[i+1] - distances[i])
        if bounds[0] <= (1. - fraction) * lateral[i] + fraction * lateral[i+1] <= bounds[1]:
            start_ms = times[i] + fraction * (times[i+1] - times[i])
            break
    else:
        raise ValueError('No forward crossing of the native timing line')
    if start_ms > times[0] + 100 or not 0 <= start_ms + finish_ms - times[-1] < 100:
        raise ValueError('The native start and archive end do not align with the sampled lap')

    timeline = start_ms + np.minimum(np.arange(0, finish_ms + step_ms, step_ms), finish_ms)
    xyz = np.stack([np.interp(timeline, times, column) for column in position.T], axis=1)
    tail_s = np.maximum(0., timeline - times[-1]) / 1000.
    xyz += tail_s[:, None] * (position[-1] - position[-2]) / ((times[-1] - times[-2]) / 1000.)
    interpolated = np.stack([np.interp(timeline, times, column) for column in axes.reshape(count, 9).T],
                            axis=1).reshape(-1, 3, 3)
    direction = interpolated[:, 2]
    direction /= np.linalg.norm(direction, axis=1, keepdims=True)
    right = np.cross(interpolated[:, 1], direction)
    right /= np.linalg.norm(right, axis=1, keepdims=True)
    up = np.cross(direction, right)
    poses = np.column_stack((xyz, right, up, direction))
    steering = np.interp(timeline, times, steer)
    velocity = np.interp(timeline, times, speed)
    roll = np.r_[0., np.cumsum((velocity[:-1] + velocity[1:]) * .5 * np.diff(timeline) / (1000 * wheel_radius))]
    seconds, millis = divmod(finish_ms, 1000)
    minutes, seconds = divmod(seconds, 60)
    return dict(model=model, step_ms=step_ms, poses=poses.tolist(), pose_source='native_body',
                motion=[[float(angle), float(phase), False] for angle, phase in zip(steering, roll, strict=True)],
                marker=True, color=0xffffba67, opacity=.55, label=f'TRACKMAFIA {minutes}:{seconds:02}.{millis:03}',
                lap_s=finish_ms / 1000., source=dict(format='TrackMafia MGCR v3', build='1.0',
                    sha256=hashlib.sha256(data).hexdigest(), fps=fps, samples=count,
                    start_ms=float(start_ms), tail_extrapolation_ms=float(tail_s[-1] * 1000.),
                    wheel_radius_m=wheel_radius, wheel_roll='integrated recorded speed',
                    service_brake_lamps='unavailable'))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('recording', type=Path)
    parser.add_argument('plan', type=Path, help='Native plan containing gates and lap_start')
    parser.add_argument('reference', type=Path, help='Verified manual ghost for model and sample interval')
    parser.add_argument('scene', type=Path, help='Vehicle calibration containing radius64')
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    plan = json.loads(args.plan.read_bytes())
    plan = plan.get('plan', plan)
    reference = json.loads(args.reference.read_bytes())
    radii = [float(radius) for radius in json.loads(args.scene.read_bytes())['radius64']]
    if len(radii) != 4 or not all(np.isfinite(radius) and radius > 0 for radius in radii):
        raise ValueError('Expected four positive calibrated wheel radii')
    ghost = convert(args.recording, plan['gates'][plan['lap_start']], reference['model'], min(radii), reference['step_ms'])
    with args.output.open('x', encoding='utf-8') as output:
        json.dump(ghost, output, separators=(',', ':'), allow_nan=False)
    print(json.dumps({key: ghost[key] for key in ('label', 'lap_s', 'step_ms', 'source')}, indent=2))


if __name__ == '__main__':
    main()
