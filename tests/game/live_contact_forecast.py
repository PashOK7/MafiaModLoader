"""Forecast the next native Bolt tick from the current game-thread contact snapshot."""

from concurrent.futures import ThreadPoolExecutor
from copy import deepcopy
from dataclasses import replace
from pathlib import Path
import json
import tempfile
import time
from threading import local

import numpy as np

import replay_asphalt as fixture
import contact_rollout as contact
from record_asphalt_sector import fingerprint, publish


ROOT = Path(fixture.ROOT)
SCHEDULE = ROOT / 'build/bolt-smooth-inputs-lnn02nvk'
current = local()
read_initial = contact.snapshot
drive_continuous = fixture.drive_replay
compare_initial = contact.compare_roughness
replay_initial = fixture.replay


def select_wheels(game, car):
    wheels = [int(wheel['wheel'], 16) for wheel in car['wheels']]
    assert game.call('bolt_roughness_control.select', wheels=wheels, seed=583863)


def replay(game, segments, on_progress=None):
    if segments == [{'ticks': 1, 'ms': fixture.STEP_MS, 'held': {'Accelerate': 1}}]:
        if current.pass_index == 0:
            for key, value in {'enabled': True, 'max_fps': 62.5, 'show': False, 'zero_ms': False}.items():
                game.call('config.set', mod='fps_unlock', key=key, value=value)
            if not any(mod['id'] == 'fps_unlock' and mod['loaded'] for mod in game.call('mods.list')):
                game.call('mod.load', id='fps_unlock')
        game.call('config.set', mod='fps_unlock', key='fix_rotation', value=True)
        status = game.call('fps_unlock.status')
        assert status['rotation'] == 'fixed: small rotations kept', status
        select_wheels(game, game.call('car'))
    return replay_initial(game, segments, on_progress)


def snapshot(game, car, road, dynamics):
    select_wheels(game, car)
    model = read_initial(game, car, road, replace(dynamics, keeps_small_rotations=True))
    current.model = model
    return model


def forecasts(model, segments):
    baseline = contact.predict(deepcopy(model), segments)
    if current.pass_index == 0:
        return baseline, baseline, []
    current.forecast = ([(0., model.position[[0, 2]], model.heading)], [], [None] * len(model.contacts.load))
    return current.forecast, baseline, []


def drive(game, segments, baseline, on_progress=None):
    current.pass_index += 1
    if current.pass_index == 1:
        return drive_continuous(game, segments, baseline, on_progress)
    model = current.model
    traces, acquisition, computation, cycle = {}, [], [], []
    tick = 0
    for segment in segments:
        held = segment.get('held', {})
        command = held.get('Steer Right', 0.) - held.get('Steer Left', 0.)
        shift = bool(segment.get('pressed', {}).get('Gear Up')) - bool(segment.get('pressed', {}).get('Gear Down'))
        for index in range(segment['ticks']):
            begin = time.perf_counter()
            state = game.call('car.contact_state')
            observed = time.perf_counter()
            model.reanchor(state)
            model.step(command, held.get('Accelerate', 0.), shift if index == 0 else 0, .016)
            computed = time.perf_counter()
            next_tick = {'ticks': 1, 'ms': fixture.STEP_MS, 'held': held}
            if index == 0 and 'pressed' in segment:
                next_tick['pressed'] = segment['pressed']
            replay_initial(game, [next_tick])
            cycle.append(1000 * (time.perf_counter() - begin))
            acquisition.append(1000 * (observed - begin))
            computation.append(1000 * (computed - observed))
            tick += 1
            points, wheels, first_unknown = current.forecast
            points.append((tick * .016, model.position[[0, 2]], model.heading))
            wheels.append(model.contacts.ground.tolist())
            for index in np.flatnonzero(~np.isfinite(model.roughness.flat_m)):
                if first_unknown[index] is None:
                    first_unknown[index] = tick
            if on_progress:
                on_progress(tick)
            if tick % 64 == 0:
                fixture.append_trace(game, traces, baseline)
    fixture.append_trace(game, traces, baseline)
    current.timing = {key: np.percentile(values, [50, 95, 99, 100]).tolist()
                      for key, values in (('acquisition_ms', acquisition), ('forecast_ms', computation), ('cycle_ms', cycle))}
    return fixture.validate_trace(traces, baseline, segments)


def lab(build, destination, video):
    game = fixture.Game(build, fixture.PROFILES[build])
    pid = None
    try:
        assert not game.tool('game_status')['running']
        pid = game.tool('game_launch', profile=fixture.PROFILES[build], go='freeride', kind='countryside',
                        background=True, fullscreen=False, resolution=[1280, 720], police=0, pedestrians=0, traffic=0,
                        wait_s=60)['started']
        game.tool('deploy', mods=['core'])
        assert game.call('vehicle.trace', wheel_surfaces=True)['wheel_surfaces']
        current.pass_index = 0
        report, clips = fixture.trial(game, 'Bolt-Thrower', destination, video, SCHEDULE, False, contact_model=True)
        print(build, current.timing, {key: report['contact_model'][1]['forecast'][key]
                                     for key in ('planar_finish_m', 'planar_max_m', 'wheel_lateral_p95_m')}, flush=True)
        with (destination / f'{build}-timing.json').open('x', encoding='utf-8') as output:
            json.dump(current.timing, output)
        assert not any('rejected' in report[field] for field in ('reference', 'replay')), report['replay']
        result = report['contact_model'][1]
        assert result['forecast']['planar_max_m'] == 0., result['forecast']
        measured = np.asarray([row['wheel_contacts_x_y_z'] for row in report['traces'][1]], dtype=np.float32)
        predicted = np.asarray(result['wheel_contacts'], dtype=np.float32)
        np.testing.assert_array_equal(predicted, measured)
        for index, clip in enumerate(clips):
            clip['label'] = f'{build} · Bolt-Thrower · ' + ('Снимок каждый тик' if index else 'Прогноз со старта')
            for row in clip['rows']:
                row.update(forecast_label='По живому снимку' if index else 'Прогноз со старта',
                           baseline_label='Прогноз со старта')
        return clips
    finally:
        try:
            if pid and any(lab['game'] == build and lab.get('pid') == pid for lab in game.tool('game_status')['labs']):
                game.tool('game_close')
        finally:
            game.close()


def main():
    contact.snapshot = snapshot
    contact.compare_roughness = forecasts
    fixture.drive_replay = drive
    fixture.replay = replay
    destination = Path(tempfile.mkdtemp(prefix='bolt-live-contact-', dir=ROOT / 'build'))
    print(destination, flush=True)
    output = ROOT / 'build/sector-measurement.mp4'
    previous = fingerprint(output)
    try:
        with tempfile.TemporaryDirectory(prefix='.bolt-live-contact-', dir=ROOT / 'build') as video:
            with ThreadPoolExecutor(2) as pool:
                clips = [clip for group in pool.map(lambda build: lab(build, destination, Path(video)), fixture.PROFILES)
                         for clip in group]
            publish(clips, Path(video), output, previous, include_approach=True)
    finally:
        contact.snapshot = read_initial
        contact.compare_roughness = compare_initial
        fixture.drive_replay = drive_continuous
        fixture.replay = replay_initial


if __name__ == '__main__':
    main()
