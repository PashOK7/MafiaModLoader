"""Seat the player at a native fleet release and arm its recorded visual ghost."""
import argparse
from contextlib import closing
import json
import math
from pathlib import Path, PureWindowsPath

import numpy as np

from bolt_fleet import Fleet
from bolt_pair import BUILD
from race_ghost import fleet_trace_ghost
from replay_asphalt import Game, STEP_MS
from survey_bolt_route import read_network


def stage(game, archive, lane, use_staged_car=False):
    witness = json.loads(archive.read_bytes())[str(lane)]
    record = witness['receipt']
    if game.call('game')['mission_name'] != 'freekrajina':
        raise RuntimeError('start the 1.2 countryside freeride first')
    ghost = fleet_trace_ghost(witness, read_network(game)[2], record['ticks'])
    last = math.ceil(ghost['time_s'] * 1000 / STEP_MS)
    poses, motion = ghost['poses'][:last + 1], ghost['motion'][:last + 1]
    game.call('input.release')
    game.call('state.time', scale=0)
    try:
        loaded = {mod['id'] for mod in game.call('mods.list') if mod['loaded']}
        for mod in ('race_ghost',) if use_staged_car else ('bolt_pair', 'race_ghost'):
            if mod not in loaded:
                game.call('mod.load', id=mod)
        game.call('race_ghost.stop')
        if use_staged_car:
            car = game.call('car')['car']
        else:
            fleet = Fleet(game, [], record['ticks'], None, 0., False, True,
                          settle_seed=record['settle_seed'], car_name=record['car_name'])
            car, = fleet.spawn_cars(1)
        model = game.call('model.file', actor=car)['file']
        if PureWindowsPath(model).name.lower() != ghost['model'].lower():
            raise RuntimeError('the live car model differs from the recorded ghost')
        game.call('car.restore', car=car)
        game.call('world.seat', actor='player', car=car, seat=0)
        driver = game.call('player')
        if (driver.get('vehicle') or {}).get('actor', '').lower() != car.lower():
            raise RuntimeError('player did not enter the release car as driver')
        live = game.call('car', car=car)
        forward = live['axes'][2]
        if not np.allclose(live['pos'], poses[0][:3], atol=.002, rtol=0):
            raise RuntimeError(f"player car differs from the release position: {live['pos']}")
        if not np.allclose(forward, poses[0][-3:], atol=.003, rtol=0):
            raise RuntimeError(f'player car differs from the release heading: {forward}')
        game.call('camera.game', follow='player', mode=9)
        state = game.call('race_ghost.start', model=ghost['model'], step_ms=STEP_MS,
                          poses=poses, motion=motion, pose_source='native_body', wait_for_accelerate=True,
                          manual_actor=int(car, 16), opacity=.38,
                          label=f"GHOST {ghost['time_s']:.3f}", color=0xFF91D8FF)
        if not state['manual'] or not state['waiting_for_accelerate'] or state['tick'] != 0:
            raise RuntimeError(f'ghost is not armed on the release pose: {state}')
        game.call('hud.help', text=f"Press Accelerate to race the {ghost['time_s']:.3f} s ghost. Ctrl+R to restart.")
        return dict(player=car, position=live['pos'], direction=forward, ghost=state)
    finally:
        game.call('state.time', scale=1)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('archive', type=Path)
    parser.add_argument('--lane', type=int, default=0)
    parser.add_argument('--use-staged-car', action='store_true',
                        help='reuse the seated car and the release already saved by the fixture')
    args = parser.parse_args()
    with closing(Game(BUILD)) as game:
        print(json.dumps(stage(game, args.archive, args.lane, args.use_staged_car), indent=2))
