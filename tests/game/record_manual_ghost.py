"""Drain the native vehicle trace while a player races a staged ghost."""
import argparse
from contextlib import closing
import json
from pathlib import Path
import time

from bolt_pair import BUILD
from mml_game import Game


def record(game, target, duration):
    ghost = game.call('race_ghost.status')
    if not ghost['manual']:
        raise RuntimeError('the manual ghost challenge is not staged')
    if not game.call('vehicle.trace', wheel_surfaces=True)['wheel_surfaces']:
        raise RuntimeError('native wheel surface observation is unavailable')
    oldest = game.call('vehicle.trace', since_tick=0, limit=1)
    cursor = max(0, oldest['latest_tick'] - 384)
    stop = time.monotonic() + duration
    with target.open('x', encoding='utf-8') as output:
        print(json.dumps(dict(kind='start', car=game.call('car')['car'], ghost=ghost)), file=output, flush=True)
        print(f'Recording {target}', flush=True)
        while time.monotonic() < stop:
            batch = game.call('vehicle.trace', since_tick=cursor, limit=128)
            samples = batch['samples']
            if samples:
                gap = samples[0]['tick'] - cursor - 1
                cursor = samples[-1]['tick']
                state = game.call('race_ghost.status')
                print(json.dumps(dict(kind='batch', gap=max(0, gap), ghost=state, **batch),
                                 separators=(',', ':')), file=output, flush=True)
                if not state['manual']:
                    break
            if cursor >= batch['latest_tick']:
                time.sleep(.30)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--minutes', type=float, default=20.)
    args = parser.parse_args()
    with closing(Game(BUILD)) as game:
        record(game, args.output, args.minutes * 60)
