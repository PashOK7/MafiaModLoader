"""Compare captured native actuator probes with one-tick Rust rollouts."""

import argparse
import json
import math
from pathlib import Path

from audit_bolt_braking import native_spin_ramps
from bolt_native_search import rust
from bolt_pair import floats
from native_actuator_probe import FAIR_PLAY, ROOT, STAGE, STEP, read, schedules
from search_bolt_braking import nominal_plan, roughness_stream, state_from_trace


SCENES = {
    'countryside': ROOT / 'build/joint-cold-20261130/bolt-course-scene.json',
    'forest': STAGE / 'forest/scene.json',
    'fair-play': FAIR_PLAY,
}


def write(path, data):
    with path.open('x', encoding='utf-8') as file:
        json.dump(data, file, indent=2, allow_nan=False)


def measured(raw):
    values = floats(raw)
    vx, vz, fx, fz = values[3], values[5], values[12], values[14]
    return dict(pos=values[:3], speed_kmh=values[21] * 3.6, rpm=values[22] * 60.,
                slip_deg=math.degrees(math.atan2(vx * fz - vz * fx, vx * fx + vz * fz)),
                steer_deg=math.degrees(values[23]), requested_steer_deg=math.degrees(values[24]),
                selected=raw[26], gear=raw[27], clutch=values[28], brake=values[33],
                handbrake_n=values[34])


def events(data, name):
    start = data['entry_tick']
    raw = data['raw']

    def at(offset):
        return measured(raw[start + offset])

    def next_gear(gear, offset):
        return next((i + 1 for i, sample in enumerate(raw[start + offset + 1:])
                     if sample[27] == gear), None)

    if name.startswith('reverse_'):
        width = int(name[-1])
        samples = [at(6 + tick) for tick in range(width + 2)]
        return dict(pre_reverse=samples[0], reversal=samples[1:-1], released=samples[-1])
    if name in ('brake', 'overlap'):
        return dict(first=at(1), held=at(20), released=at(21),
                    stored_power=data['native_power'][1]['stored'])
    if name == 'clutch':
        return dict(first=at(1), held=at(35), released=at(36), recovered=at(47))
    if name == 'handbrake':
        return dict(first=at(1), held=at(8), released=at(9))
    if name in ('gear', 'gear_after_lift'):
        shift = 60 if name == 'gear' else 116
        return dict(upshift_selected=at(1)['selected'], upshift_ticks=next_gear(2, 0),
                    before_downshift=at(shift), downshift_selected=at(shift + 1)['selected'],
                    downshift_ticks=next_gear(1, shift),
                    gear_refused=data['gear_refused'])
    return dict(held=at(20))


def actuator_delivered(name, result):
    if name.startswith('reverse_'):
        start = result['pre_reverse']['steer_deg']
        return all(row['steer_deg'] * start < 0 and row['steer_deg'] == row['requested_steer_deg']
                   for row in result['reversal']) and result['released']['steer_deg'] == 0
    if name in ('brake', 'overlap'):
        return (all(math.isclose(result[point]['brake'], .23, abs_tol=1e-6) for point in ('first', 'held'))
                and result['released']['brake'] == 0)
    if name == 'clutch':
        return (result['first']['clutch'] == result['held']['clutch'] == 0
                and result['held']['rpm'] > result['first']['rpm'] and result['released']['clutch'] > 0)
    if name == 'handbrake':
        return 0 < result['first']['handbrake_n'] < result['held']['handbrake_n'] and result['released']['handbrake_n'] == 0
    if name == 'gear_after_lift':
        return result['upshift_ticks'] is not None and result['downshift_ticks'] is not None and not result['gear_refused']
    return True


def compare(data, scene, path, racer, pose_path=None):
    raw, route = data['raw'], data['path']
    start, end = data['entry_tick'], len(raw) - 1
    states = [state_from_trace(words, scene['brakes'], row[9])
              for words, row in zip(raw[start:], route[start:], strict=True)]
    for state, previous in zip(states, raw[start - 1:end], strict=True):
        state['previous_speed'] = floats(previous)[21]
    if scene.get('wheel_spin'):
        ramps = native_spin_ramps(raw, scene)
        for state, ramp in zip(states, ramps[start:], strict=True):
            state['wheel_spin_ramp'] = ramp
    fixture = dict(raw=raw, receipt=dict(action_seeds={'0': data['seed']}))
    streams = roughness_stream(fixture, 0, end, scene.get('surfaces'))[start:end]
    estimates = rust('action-audit', str(path), racer=racer, states=states,
                     commands=nominal_plan(route, start, end, 1), wheel_streams=streams)
    if pose_path is not None:
        write(pose_path, [dict(position=step['position'], axes=step['axes']) for step in estimates])
    errors = [dict(tick=tick, steer_deg=math.degrees(abs(model['steer'] - native['steer'])),
                   rpm=abs(model['rpm'] - native['rpm']), clutch=abs(model['clutch'] - native['clutch']),
                   gear=model['gear'] != native['gear'], position_m=math.dist(model['position'], native['position']),
                   velocity_m_s=math.dist(model['velocity'], native['velocity']))
              for tick, (model, native) in enumerate(zip(estimates, states[1:], strict=True), start + 1)]
    body = []
    for record in data.get('body_taps', []):
        tick = record['tick']
        before = record['entry_velocity']
        actual = floats(raw[tick])[3:6]
        predicted = estimates[tick - start - 1]['velocity']
        body.append(dict(tick=tick, body_result=record['body_result'], allowed_wheel_mask=route[tick][18],
                         entry_to_native_m_s=math.dist(before, actual),
                         model_to_entry_m_s=math.dist(before, predicted),
                         model_to_native_m_s=math.dist(actual, predicted)))
    return dict(maximum={key: max(row[key] for row in errors)
                         for key in ('steer_deg', 'clutch', 'rpm', 'position_m', 'velocity_m_s')},
                gear_mismatch_ticks=[row['tick'] for row in errors if row['gear']], errors=errors,
                gear_requests='measured selected-gear transitions', reanchor_ticks=1, body_taps=body)


def audit(directory, output, racer, names, routes):
    reports = {}
    failures = []
    for route in routes:
        path = SCENES[route]
        scene = read(path)
        if route == 'fair-play':
            scene = scene['scene']
            path = output / 'fair-play-scene.json'
            write(path, scene)
        if not (scene['secondary_controls'] and scene['steering']['direct']):
            raise RuntimeError(f'{route} needs the calibrated secondary-control model')
        cases = {}
        for name in names:
            data = read(directory / f'{route}-{name}.json')
            raw = data['raw']
            entry = measured(raw[data['entry_tick']])
            allowed = scene.get('road_material_mask', 1 << 1)
            invalid = [i for i, row in enumerate(data['path'][1:], 1) if row[6] or row[18] & ~allowed]
            pose_path = output / f'{route}-{name}-poses.json' if data.get('body_scene') else None
            model = compare(data, scene, path, racer, pose_path)
            write(output / f'{route}-{name}-model.json', model)
            ghost = data['ghost']
            cases[name] = dict(entry=entry, events=events(data, name), model_max=model['maximum'],
                               model_gear_mismatch_ticks=model['gear_mismatch_ticks'],
                               native_power_max_error=max(abs(row['requested'] - row['stored'])
                                                          for row in data['native_power']),
                               invalid_contact_ticks=invalid,
                               ghost=dict(tick=math.ceil(ghost['start_gate_s'] / STEP),
                                          animated_wheels=ghost['animated_wheels']) if ghost else None)
            case = cases[name]
            case['native_passed'] = (not invalid and case['native_power_max_error'] <= 1e-6
                                     and actuator_delivered(name, case['events']))
            if not case['native_passed']:
                failures.append(f'{route}/{name}')
        entries = [case['entry'] for case in cases.values()]
        points = [entry['pos'] for entry in entries]
        speeds = [entry['speed_kmh'] for entry in entries]
        reports[route] = dict(
            speed_kmh=[min(speeds), max(speeds)],
            entry_spread_m=max(math.dist(a, b) for a in points for b in points),
            cases=cases,
        )
        if 'overlap' in cases and 'brake' in cases:
            reports[route]['overlap_gain_kmh'] = (cases['overlap']['events']['held']['speed_kmh']
                                                  - cases['brake']['events']['held']['speed_kmh'])
    write(output / 'summary.json', reports)
    if failures:
        raise RuntimeError(f'native control qualification failed: {", ".join(failures)}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('captures', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--racer', required=True, type=Path)
    parser.add_argument('--cases', nargs='+', choices=schedules(), default=list(schedules()))
    parser.add_argument('--routes', nargs='+', choices=SCENES, default=list(SCENES))
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=False)
    audit(args.captures, args.output, args.racer, args.cases, args.routes)
