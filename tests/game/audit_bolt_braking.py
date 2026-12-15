"""Compare state and forces one native tick at a time from a saved Bolt trace."""

import argparse
import json
from pathlib import Path
import tempfile

import numpy as np

from bolt_native_search import rust
from bolt_pair import WORD_NAMES
from search_bolt_braking import (
    body_calibrated_scene, braking_sections, captured_actuators, contact_scene, nominal_plan, roughness_stream,
    state_from_trace,
)
from race_steering import planar


def native_spin_ramps(raw, scene):
    """Recover the ramp from the calibrated start and recorded loaded spin flags."""
    words = np.asarray(raw, dtype=np.uint32)
    values = words.view(np.float32)
    flags = words[:, [WORD_NAMES.index(f'wheel[{i}].flags') for i in range(4)]]
    gear = words[:, WORD_NAMES.index('effective_gear')]
    ratio, divisor = np.asarray(scene['ratios'], dtype=np.float32)[gear].T
    shaft_delta = (values[:, WORD_NAMES.index('rps')] / ratio) * divisor - values[:, WORD_NAMES.index('speed')]
    window, rate = np.asarray(scene['wheel_spin'], dtype=np.float32).T
    targets = np.clip(shaft_delta[:, None] / window, 0., 1.)
    increment = np.float32(.016) * rate
    ramp = np.asarray(scene['initial'].get('wheel_spin_ramp', [0.] * 4), dtype=np.float32)
    history = [ramp.tolist()]
    for needed, target in zip((flags[:-1] & 0x88) == 0x88, targets[:-1], strict=True):
        updated = np.minimum(np.where(ramp < target, ramp + increment, ramp), target)
        ramp = np.where(needed, updated, ramp)
        history.append(ramp.tolist())
    return history


def audit(args):
    native = json.loads(args.reference.read_bytes())
    if args.lane is not None:
        native = native[str(args.lane)]
    scene_template = body_calibrated_scene(json.loads(args.scene.read_bytes()), native['receipt'])
    lane = native.get('reference_lane', native['receipt']['results'][0]['lane'])
    receipt = next(row for row in native['receipt']['results'] if row['lane'] == lane)
    if args.ticks:
        first_tick, finish = args.ticks
        if not 0 <= first_tick < finish < min(len(native['path']), len(native['raw'])):
            raise ValueError('audit ticks must select a non-empty range within the trace')
    else:
        first_tick = 0 if args.include_launch else 72
        finish = round(receipt['time_s'] / .016) if 'time_s' in receipt else receipt['first_grass_tick']
    path = native['path'][:finish + 1]
    raw = native['raw'][:finish + 1]
    brakes = captured_actuators(native)
    secondary = native['receipt'].get('secondary_controls', False)
    start = next(i for i, row in enumerate(path) if i >= first_tick and row[5] > 0 and row[13] > 0)
    states = [state_from_trace(row, brakes, sample[9]) for row, sample in zip(raw[start:], path[start:], strict=True)]
    if scene_template.get('wheel_spin'):
        ramps = native_spin_ramps(raw, scene_template)
        for state, ramp in zip(states, ramps[start:], strict=True):
            state['wheel_spin_ramp'] = ramp
    if args.without_compression_stops:
        for state in states:
            state.pop('wheel_bottomed', None)
    if scene_template.get('triangle_materials'):
        scene = dict(scene_template, brakes=brakes, initial=states[0], controls=[0.], shifts=[])
    else:
        survey = json.loads(args.survey.read_bytes())
        mesh = np.asarray(survey['asphalt_triangles'], dtype=np.float64)
        planes = np.asarray(survey['native_planes'], dtype=np.float32)
        corridor = np.asarray([planar(row) for row in path[start:]])
        scene = contact_scene(scene_template, brakes, states[0], mesh, planes, corridor)
    scene['secondary_controls'] = secondary
    scene['keep_small'] = native['receipt'].get('keep_small_rotations', scene['keep_small'])
    scene['steering'] = dict(scene['steering'], direct=secondary,
                             linearity=brakes.get('steer_linearity', scene['steering']['linearity']))
    stream = (roughness_stream(native, lane, finish - 1, scene.get('surfaces'))[start:]
              if args.captured_wheel_stream else None)
    with tempfile.TemporaryDirectory(prefix='.brake-audit-', dir=args.output.parent) as directory:
        scenario = Path(directory) / 'scene.json'
        with scenario.open('x', encoding='utf-8') as f:
            json.dump(scene, f, allow_nan=False)
        model = rust('action-audit', str(scenario), racer=args.racer,
                     states=states, commands=nominal_plan(path, start, finish, 1),
                     wheel_streams=stream, reanchor_ticks=args.reanchor_ticks, anchor=args.anchor)
    after = states[1:]
    dv = np.asarray([a['velocity'] for a in model]) - np.asarray([a['velocity'] for a in after])
    if args.reanchor_ticks > 1:
        dp = np.asarray([a['position'] for a in model]) - np.asarray([a['position'] for a in after])
        heading = np.asarray([planar(row['axes'][2]) for row in after])
        heading /= np.linalg.norm(heading, axis=1)[:, None]
        across = heading[:, [1, 0]] * [1, -1]
        errors = dict(position_m=np.linalg.norm(dp, axis=1).tolist(),
                      lateral_position_m=np.sum(dp[:, [0, 2]] * across, axis=1).tolist(),
                      forward_position_m=np.sum(dp[:, [0, 2]] * heading, axis=1).tolist(),
                      velocity_m_s=np.linalg.norm(dv, axis=1).tolist(),
                      yaw_rate_rad_s=[a['angular'][1] - b['angular'][1] for a, b in zip(model, after, strict=True)])
        with args.output.open('x', encoding='utf-8') as f:
            json.dump(dict(start=start, finish=finish, reanchor_ticks=args.reanchor_ticks,
                           anchor=args.anchor, captured_wheel_stream=args.captured_wheel_stream, errors=errors), f, allow_nan=False)
        print(f'{finish - start} native transitions, peak pose error {max(errors["position_m"]):.3f} m', flush=True)
        return
    forward = np.asarray([planar(row['axes'][2]) for row in states[:-1]])
    forward /= np.linalg.norm(forward, axis=1)[:, None]
    right = forward[:, [1, 0]] * [1, -1]
    loads = np.asarray([a['load'] for a in model]) - np.asarray([a['contacts']['load'] for a in after])
    longitudinal = np.sum(dv[:, [0, 2]] * forward, axis=1) / .016
    lateral = np.sum(dv[:, [0, 2]] * right, axis=1) / .016
    angular = (np.asarray([a['angular'] for a in model]) - np.asarray([a['angular'] for a in after])) / .016
    steer = np.degrees(np.asarray([a['steer'] for a in model]) - np.asarray([a['steer'] for a in after]))
    wheel = np.asarray([a['wheel_velocity'] for a in model]) - np.asarray([a['contacts']['velocity'] for a in after])
    ground = np.asarray([a['ground'] for a in model]) - np.asarray([a['contacts']['ground'] for a in after])
    load = abs(loads).max(axis=1)
    phase = np.asarray([a['roughness_travel'] for a in model]) - np.asarray([a['roughness']['travel'] for a in after])
    values = dict(longitudinal_m_s2=longitudinal, lateral_m_s2=lateral, vertical_m_s2=dv[:, 1] / .016,
                  acceleration_m_s2=np.linalg.norm(dv, axis=1) / .016, yaw_rad_s2=angular[:, 1],
                  angular_acceleration_rad_s2=np.linalg.norm(angular, axis=1),
                  steer_deg=steer, rpm=np.asarray([a['rpm'] - b['rpm'] for a, b in zip(model, after, strict=True)]),
                  peak_wheel_load_n=load, peak_wheel_velocity_m_s=np.linalg.norm(wheel, axis=2).max(axis=1),
                  peak_ground_height_m=abs(ground[:, :, 1]).max(axis=1),
                  peak_roughness_travel_m=abs(phase).max(axis=1))

    def stats(first, last):
        select = slice(first - start, last - start)
        return {k: dict(mean=float(v[select].mean()), p95=float(np.quantile(abs(v[select]), .95)))
                for k, v in values.items()}

    sections = [dict(start=first, onset=onset, end=end, errors=stats(first, end))
                for first, onset, _, end in braking_sections(path, finish) if first >= start]
    commands = np.asarray(path[start + 1:finish + 1], dtype=np.float64)[:, 9]
    grouped = {}
    for tag, mask in [('released', commands == 0), ('light', (commands > 0) & (commands < .2)),
                      ('medium', (commands >= .2) & (commands < .45)), ('hard', commands >= .45)]:
        if mask.any():
            grouped[tag] = dict(count=int(mask.sum()), longitudinal_mean=float(longitudinal[mask].mean()),
                                longitudinal_p95=float(np.quantile(abs(longitudinal[mask]), .95)))
    for s in sections:
        print(s['onset'], {k: (round(v['mean'], 4), round(v['p95'], 4)) for k, v in s['errors'].items()})
    print(grouped)
    with args.output.open('x', encoding='utf-8') as f:
        json.dump(dict(start=start, finish=finish, sections=sections, brake_groups=grouped,
                       captured_wheel_stream=args.captured_wheel_stream,
                       native_audio=receipt.get('leader_audio'), errors={k: v.tolist() for k, v in values.items()}),
                  f, allow_nan=False)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--reference', type=Path, required=True)
    parser.add_argument('--lane', type=int, help='select a lane from a bundled diagnostic trace')
    parser.add_argument('--ticks', type=int, nargs=2, metavar=('START', 'END'),
                        help='audit the transitions between these trace samples')
    parser.add_argument('--survey', type=Path, required=True)
    parser.add_argument('--scene', type=Path, required=True)
    parser.add_argument('--include-launch', action='store_true', help='audit first-gear release and clutch rearming')
    parser.add_argument('--racer', type=Path, help='use a separate race-rollout build')
    parser.add_argument('--without-compression-stops', action='store_true', help='audit the rollout without stop impulses')
    parser.add_argument('--captured-wheel-stream', action='store_true', help='use each recorded input tick’s wheel PRNG state')
    parser.add_argument('--reanchor-ticks', type=int, default=1, help='replay this many ticks before restoring recorded state')
    parser.add_argument('--anchor', choices=('none', 'wheel_roughness', 'wheel_contacts', 'body_pose'), default='none',
                        help='restore one recorded subsystem between full state resets to isolate its error')
    args = parser.parse_args()
    if args.reanchor_ticks < 1:
        parser.error('--reanchor-ticks must be positive')
    if args.anchor != 'none' and args.reanchor_ticks == 1:
        parser.error('--anchor requires more than one tick between complete resets')
    if args.anchor.startswith('wheel_') and not args.captured_wheel_stream:
        parser.error('a wheel anchor requires --captured-wheel-stream')
    audit(args)
