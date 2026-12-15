"""Validate a shortlist of shift timings and film all accepted ghosts together."""
import json
import os
from pathlib import Path
import tempfile

import numpy as np

from asphalt_sector import ROOT
from improve_bolt import Schedule, SEEDS, STEP_MS
from race_ghost import ghost_motion, ghost_poses
from record_asphalt_sector import fingerprint, publish
import replay_asphalt as fixture


COLORS = ('8bcaff', 'ffab70', 'f0dd77', '99e699', 'f6a2cc', 'c9a5ff', '7edfcf')
NAME = '1.2-Bolt-Thrower.json'


def read(path):
    return json.loads(path.read_bytes())


def schedule_file(path):
    return Schedule.from_segments(read(path)['segments'])


def native_shifts(initial, rows):
    shifts = []
    selected = effective = 1
    for tick, row in enumerate(rows):
        if row['gear'] != selected:
            before_rpm = rows[tick - 1]['rpm'] if tick else initial['rpm']
            selected = row['gear']
            shifts.append({'gear': selected, 'request_tick': tick, 'request_rpm': before_rpm})
        if row['gear_effective'] != effective:
            effective = row['gear_effective']
            shift = next(shift for shift in reversed(shifts) if shift['gear'] == effective)
            shift.update(engage_tick=tick, engage_rpm=rows[tick - 1]['rpm'] if tick else initial['rpm'],
                         post_engage_rpm=row['rpm'])
    return shifts


def write(path, data):
    with path.open('x', encoding='utf-8') as handle:
        json.dump(data, handle, allow_nan=False)


def main(sweep):
    model = read(sweep / 'model.json')
    baseline = schedule_file(Path(model['reference']))
    expected_release = read(Path(os.environ['BOLT_SHIFT_REFERENCE_RECEIPT']))['initial'][1]
    work = Path(tempfile.mkdtemp(prefix='bolt-shift-native-', dir=Path(ROOT) / 'build'))
    print(work, flush=True)
    game = fixture.Game('1.2', fixture.PROFILES['1.2'])
    pid = None
    native_replay = fixture.replay
    seed = SEEDS[0]
    installed_budget = None
    lab_budget = int(os.environ.get('BOLT_SHIFT_NATIVE_FPS', '0'))
    video_only = os.environ.get('BOLT_SHIFT_RECEIPTS')

    def seed_release(for_seed):
        car = game.call('car')
        wheels = [int(wheel['wheel'], 16) for wheel in car['wheels']]
        game.call('bolt_roughness_control.select', wheels=wheels, seed=for_seed)
        return wheels

    def replay(game, segments, on_progress=None):
        if segments == [{'ticks': 1, 'ms': STEP_MS, 'held': {'Accelerate': 1}}]:
            if installed_budget is None:
                for key, value in {'enabled': True, 'show': False, 'zero_ms': False, 'fix_rotation': True}.items():
                    game.call('config.set', mod='fps_unlock', key=key, value=value)
                fps(lab_budget)
                if not any(mod['id'] == 'fps_unlock' and mod['loaded'] for mod in game.call('mods.list')):
                    game.call('mod.load', id='fps_unlock')
            seed_release(seed)
        return native_replay(game, segments, on_progress)

    def fps(limit):
        nonlocal installed_budget
        if installed_budget != limit:
            game.call('config.set', mod='fps_unlock', key='max_fps', value=limit)
            installed_budget = limit

    def batch(start, score, geometry, road):
        nonlocal seed
        caches = {}

        def prepare(which_seed):
            nonlocal seed
            seed = which_seed
            tick, events, initial = start()
            if (np.linalg.norm(np.subtract(initial['pos'], expected_release['pos'])) > .03 or
                    np.linalg.norm(np.subtract(initial['axes'][2], expected_release['axes'][2])) > .005):
                raise RuntimeError(f'release pose differs from the established fixture: {initial["pos"]} {initial["axes"][2]}')
            wheels = seed_release(seed)
            addresses = [hex(wheel + 0x70) for wheel in wheels]
            current = [game.tool('mem_read', addr=addr, size=12, **{'as': 'u32'})['value'] for addr in addresses]
            cache = caches.setdefault(seed, current)
            for addr, have, want in zip(addresses, current, cache, strict=True):
                if have != want:
                    game.tool('mem_write', addr=addr, values=want, **{'as': 'u32'})
                    assert game.tool('mem_read', addr=addr, size=12, **{'as': 'u32'})['value'] == want
            return tick, events, initial

        def drive(label, schedule, which_seed, recording=None, initial=None):
            tick, events, car = initial or prepare(which_seed)
            rows = fixture.drive_replay(game, schedule.segments(), tick, recording.progress if recording else None)
            metrics = score(rows, tick, events)
            shifts = native_shifts(car, rows)
            grass = next((i for i, row in enumerate(rows) if row['grass_wheels_mask']), None)
            if grass is not None:
                metrics.setdefault('rejected', f'grass at tick {grass}')
            if ('rejected' not in metrics and (len(shifts) != len(schedule.shifts) or
                any('engage_tick' not in shift or shift['engage_tick'] * STEP_MS / 1000 >= metrics['total_s']
                    for shift in shifts))):
                metrics['rejected'] = 'shift did not engage before the timing line'
            receipt = {'build': '1.2', 'case': label, 'seed': which_seed, 'metrics': metrics,
                       'shifts': shifts, 'segments': schedule.segments(), 'initial': [car, car],
                       'traces': [[], rows], 'replay': metrics}
            write(work / f'{label}-{which_seed}.json', receipt)
            print(label, which_seed, metrics.get('total_s'), metrics.get('rejected', ''), shifts, flush=True)
            return receipt

        options = {group: {path.parent.name: schedule_file(path) for path in sorted((sweep / group).glob(f'*/{NAME}'))}
                   for group in ('1-2', '2-3')}
        options['2-3']['hold'] = baseline
        groups = {}
        if video_only:
            previous = Path(video_only)
            for group, schedules in options.items():
                groups[group] = {tick: [read(previous / f'{group}-{tick}-{s}.json') for s in SEEDS]
                                 for tick in schedules}
        else:
            for group, schedules in options.items():
                groups[group] = {}
                for tick, schedule in sorted(schedules.items(), key=lambda kv: kv[1] != baseline):
                    groups[group][tick] = [drive(f'{group}-{tick}', schedule, s) for s in SEEDS]
        groups['1-2'][str(baseline.shifts[0])] = groups['2-3']['hold']

        fields = ('position_after_native', 'forward_after_native', 'up_after_native',
                  'gear', 'gear_effective', 'rpm', 'after_native')
        for group, trials in groups.items():
            for lane in range(len(SEEDS)):
                reference = groups['2-3']['hold'][lane]['traces'][1]
                for tick, pair in trials.items():
                    if tick == 'hold':
                        continue
                    until = min(baseline.shifts[0], int(tick)) if group == '1-2' else int(tick)
                    samples = pair[lane]['traces'][1][:until]
                    if any(a[field] != b[field] for a, b in zip(reference[:until], samples, strict=True) for field in fields):
                        raise RuntimeError(f'{group} {tick} differs before the first varied shift on stream {SEEDS[lane]}')

        edges = [[(float(p[0]), road.elevation(p) + .012, float(p[1])) if road.elevation(p) is not None else None
                  for p in road.centres + road.right * bound[:, None]] for bound in (road.left, road.right_edge)]

        def order(trials):
            if any('rejected' in row['metrics'] for row in trials):
                return float('inf')
            return max(row['metrics']['total_s'] for row in trials)

        overview = {}
        plans = []
        for group, trials in groups.items():
            allowed = [(tick, rows) for tick, rows in sorted(trials.items(), key=lambda item: order(item[1]))
                       if np.isfinite(order(rows))]
            if not allowed:
                raise RuntimeError(f'{group}: no safe variant')
            winner, _ = allowed[0]
            overview[group] = {'winner': winner, 'allowed': [tick for tick, _ in allowed], 'results': {
                tick: [{'metrics': row['metrics'], 'shifts': row['shifts']} for row in rows]
                for tick, rows in trials.items()}}
            plans.append((group, winner, allowed))
        write(work / 'native-summary.json', overview)
        if os.environ.get('BOLT_SHIFT_MEASURE_ONLY') == '1':
            return []

        if video_only:
            for s in SEEDS:
                drive('prime', baseline, s)
        fps(62.5)
        if not any(mod['id'] == 'race_ghost' and mod['loaded'] for mod in game.call('mods.list')):
            game.call('mod.load', id='race_ghost')
        clips = []
        for group, winner, allowed in plans:
            initial = prepare(SEEDS[-1])
            actor = initial[-1]['car']
            model_name = game.call('model.file', actor=actor)['file'].replace('\\', '/').rsplit('/', 1)[-1]
            followers = sorted(allowed[1:], key=lambda row: -order(row[1]))
            shown = []
            shift_index = 0 if group == '1-2' else 1
            for index, (label, pair) in enumerate([allowed[0], *followers]):
                trace = pair[-1]
                shift = trace['shifts'][shift_index] if label != 'hold' else {}
                color = COLORS[(index - 1) % len(COLORS)] if index else 'ffffff'
                tag = str(index)
                shown.append({'id': tag, 'color': color, 'request': shift.get('request_rpm'),
                              'engage': shift.get('engage_rpm'), 'seconds': trace['metrics']['total_s']})
                args = {'model': model_name, 'poses': ghost_poses(trace), 'label': tag,
                        'motion': ghost_motion(trace), 'pose_source': 'native_body',
                        'geometry_actor': int(actor, 16), 'color': int('ff' + color, 16)}
                if index == 0:
                    state = game.call('race_ghost.start', **args, step_ms=STEP_MS, follow_actor=int(actor, 16),
                                      hide_follow=True)
                else:
                    state = game.call('race_ghost.add', **args)
                assert state['ghosts'] == index + 1, state
            props = [row for row in game.call('props.list')['props'] if row['by'] == 'race_ghost']
            assert len(props) == len(allowed) and not any(row.get('physics') for row in props)
            scheme = options[group][winner]
            with fixture.Footage(game, footage / group, f'1.2 · Bolt-Thrower · {group.replace("-", "→")}',
                                 simulation=True) as film:
                measured = drive(f'{group}-film', scheme, SEEDS[-1], film, initial)
            state = game.call('race_ghost.status')
            assert state['ghosts'] == len(allowed) and state['elapsed_ms'] == len(scheme.steering) * STEP_MS, state
            game.call('race_ghost.stop')
            if 'rejected' in measured['metrics']:
                raise RuntimeError(measured['metrics'])
            recorded = allowed[0][1][-1]
            rows = recorded['traces'][1]
            clip = film.clip(rows, scheme.segments(), dict(recorded['metrics']), recorded['initial'][1]['steer_max'])
            clip['road_edges'] = edges
            clip['measurement']['shift_variants'] = shown
            clip['measurement']['shift_caption'] = '0 · вторая до финиша' if winner == 'hold' else '0 · быстрейшая команда 1→2'
            positions = np.array([[row['position_after_native'] for row in pair[-1]['traces'][1]]
                                  for _, pair in [allowed[0], *followers]])
            forward = np.array([row['forward_after_native'] for row in rows])
            offsets = np.einsum('ctd,td->ct', positions - positions[0], forward)
            clip['measurement']['shift_span'] = max(.1, np.ceil(np.max(np.abs(offsets)) * 10) / 10)
            clip['measurement'].update(track_m=geometry.track_m, wheelbase_m=geometry.wheelbase_m)
            clip['wheel_trace'] = [row['wheel_contacts_x_y_z'] for row in rows]
            for sample, (_, tick) in zip(clip['rows'], film.timeline, strict=True):
                body = rows[tick - 1]['forward_after_native']
                sample.update(wheel_trace_index=tick - 1, body_forward=body, body_right=(body[2], 0., -body[0]),
                              shift_offsets=offsets[:, tick - 1])
            clips.append(clip)
        return clips

    output = Path(ROOT) / 'build/sector-measurement.mp4'
    previous = fingerprint(output)
    try:
        assert not game.tool('game_status')['running']
        pid = game.tool('game_launch', profile=fixture.PROFILES['1.2'], go='freeride', kind='countryside',
                        background=True, fullscreen=False, resolution=[1280, 720], police=0,
                        pedestrians=0, traffic=0, wait_s=60)['started']
        assert game.call('vehicle.trace', wheel_surfaces=True)['wheel_surfaces']
        fixture.replay = replay
        with tempfile.TemporaryDirectory(prefix='.bolt-shift-capture-', dir=work) as directory:
            footage = Path(directory)
            clips = fixture.trial(game, 'Bolt-Thrower', work, footage, None, False, contact_model=True, batch=batch)
            if clips:
                publish(clips, footage, output, previous, include_approach=True)
    finally:
        fixture.replay = native_replay
        if pid and any(row.get('pid') == pid for row in game.tool('game_status')['labs']):
            game.tool('game_close')
        game.close()


if __name__ == '__main__':
    main(Path(os.environ['BOLT_SHIFT_SWEEP']))
