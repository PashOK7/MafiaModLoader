"""Film two already measured Bolt traces, with scene-depth wheel paths."""

import argparse
from contextlib import closing
import json
from pathlib import Path
import tempfile
import time

import numpy as np

from asphalt_sector import APPROACH, ROOT
from race_ghost import ghost_motion, ghost_poses
from race_planner import read_asphalt
from record_asphalt_sector import fingerprint, publish
from replay_asphalt import Footage, Game, PROFILES, STEP_MS, replay


def fade_reference(game, name):
    frames = game.call('frames.find', name=name + '.', limit=128)['found']
    visuals = [frame['name'] for frame in frames if frame['type'] == 1 and frame['name'].startswith(name + '.')]
    if not visuals:
        raise RuntimeError('the reference ghost has no named visuals')
    code = '\n'.join(f'findframe 0, "{frame}"\nfrm_setalpha 0, 0' for frame in visuals)
    script = game.call('script.run', code=code, flt={'0': .38})
    game.call('state.time', scale=1)
    try:
        deadline = time.monotonic() + 5
        while True:
            status = game.call('script.state', id=script['id'])
            if status['state'] != 'running' or time.monotonic() >= deadline:
                break
            time.sleep(.05)
    finally:
        game.call('state.time', scale=0)
    if status['state'] != 'done':
        raise RuntimeError(f'the reference transparency script did not finish: {status}')


def paths_for(receipt, native_forecast, road):
    def ground(point, lift=.018):
        if point is None:
            return None
        x, _, z = point
        elevation = road.elevation((x, z))
        return None if elevation is None else [round(float(x), 5), round(elevation + lift, 5), round(float(z), 5)]

    paths = []
    for side, inside in ((road.left, .08), (road.right_edge, -.08)):
        for offset, color in ((side, 0xF6EF8FFF), (side + inside, 0xDEDA5EFB)):
            edge = road.centres + road.right * offset[:, None]
            # Use the adjacent asphalt height at the exact collision edge, where a
            # float-rounded triangle intersection may lie just outside its plane.
            adjacent = road.centres + road.right * (side + inside)[:, None]
            points = []
            for (x, z), (near_x, near_z) in zip(edge, adjacent, strict=True):
                projected = ground((x, 0, z), .043)
                if projected is None:
                    near = ground((near_x, 0, near_z), .043)
                    projected = [round(float(x), 5), near[1], round(float(z), 5)] if near else None
                points.append(projected)
            paths.append({'points': points, 'color': color})
    traces = [row['wheel_contacts_x_y_z'] for row in receipt['traces'][1]]
    for wheel in range(4):
        paths.append({'points': [None, *(ground(row[wheel]) for row in traces)], 'phase': 'past',
                      'color': 0xE877D6F0 if wheel < 2 else 0xB460BDB2})
        paths.append({'points': [ground(row[wheel]) for row in native_forecast], 'phase': 'future',
                      'color': 0xCCECAB65, 'dashed': True})
    return paths


def record(receipt_path, forecast_path, output, verify_only):
    receipt = json.loads(receipt_path.read_bytes())
    build = receipt['build']
    assert not any('rejected' in receipt[key] for key in ('reference', 'replay'))
    reference = dict(receipt, initial=[None, receipt['initial'][0]], traces=[[], receipt['traces'][0]])
    rows = receipt['traces'][1]
    with np.load(forecast_path) as forecast:
        predicted = forecast['state'][:, 25:].reshape(-1, 4, 18)[:, :, :3]
    assert len(predicted) == len(rows)
    previous = fingerprint(output)
    with closing(Game(build, PROFILES[build])) as game:
        assert not game.tool('game_status')['running']
        pid = game.tool('game_launch', profile=PROFILES[build], go='freeride', kind='countryside',
                        background=True, fullscreen=False, resolution=[1280, 720], police=0, pedestrians=0,
                        traffic=0, wait_s=60)['started']
        try:
            game.call('hud.game', show=False)
            game.call('script.run', code='setcitytrafficvisible 0')
            game.call('input.release')
            assert game.call('state.time', scale=0)['scale'] == 0
            game.call('mod.load', id='race_ghost')
            source = game.call('world.spawn', car='Bolt-Thrower', at=receipt['initial'][1]['pos'])['actor']
            geometry = dict(geometry_actor=int(source, 16), pose_source='native_body')
            try:
                state = game.call('race_ghost.start', model='thunderbird00.i3d', step_ms=STEP_MS, marker=False,
                                  poses=ghost_poses(receipt), motion=ghost_motion(receipt), chase=True, hold=True, **geometry)
                assert state['animated_wheels'] == 4 and state['brake_lamps'] == 2 and not state['braking'], state
                lead, = [prop for prop in game.call('props.list')['props'] if prop['by'] == 'race_ghost']
                state = game.call('race_ghost.add', model='thunderbird00.i3d', marker=False, poses=ghost_poses(reference),
                                  motion=ghost_motion(reference), **geometry)
            finally:
                game.call('world.remove', actor=source)
            assert state['ghosts'] == 2, state
            props = [prop for prop in game.call('props.list')['props'] if prop['by'] == 'race_ghost']
            assert len(props) == 2 and not any(prop.get('physics') for prop in props), props
            prior, = [prop for prop in props if prop['prop'] != lead['prop']]
            road = read_asphalt(game, APPROACH)
            fade_reference(game, prior['name'])
            game.call('race_ghost.paths', paths=paths_for(receipt, predicted, road))
            assert game.call('race_ghost.play')['tick'] == 0
            wait = [{'ticks': 8 if verify_only else len(rows), 'ms': STEP_MS}]
            if verify_only:
                replay(game, wait)
                state = game.call('race_ghost.status')
                assert state['tick'] == 8 and state['world_segments'] > 0, state
            else:
                with tempfile.TemporaryDirectory(prefix='.bolt-playback-', dir=output.parent) as temporary:
                    work = Path(temporary)
                    with Footage(game, work / 'frames', '', simulation=True) as film:
                        replay(game, wait, film.progress)
                    state = game.call('race_ghost.status')
                    assert state['finished'] and state['tick'] == len(rows) and state['world_segments'] > 0, state
                    metrics = dict(receipt['replay'], ghost_total_s=receipt['reference']['total_s'])
                    clip = film.clip(rows, receipt.get('comparison_segments', receipt['segments']), metrics,
                                     receipt['initial'][1]['steer_max'])
                    clip['native_paths'] = True
                    publish([clip], work, output, previous, include_approach=True)
            game.call('race_ghost.stop')
            assert game.call('draw.world_state')['shapes'] == 0
            print(build, state, flush=True)
        finally:
            if any(lab['game'] == build and lab['pid'] == pid for lab in game.tool('game_status')['labs']):
                game.tool('game_close')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('receipt', type=Path)
    parser.add_argument('forecast', type=Path, help='matching native fixture NPZ')
    parser.add_argument('--verify-only', action='store_true')
    parser.add_argument('--output', type=Path, default=Path(ROOT) / 'build/sector-measurement.mp4')
    args = parser.parse_args()
    record(args.receipt, args.forecast, args.output, args.verify_only)
