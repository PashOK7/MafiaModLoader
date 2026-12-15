"""Capture the registered race corridor from the game's static collision grid."""

import argparse
from contextlib import closing
import json
import math
from pathlib import Path

from mml_game import Game


def survey(game, path, padding):
    shapes = {}
    tiles = []

    def collect(lo, hi):
        reply = game.call('world.shapes', lo=lo, hi=hi, what='static', max=5000, native_triangles=True)
        count = reply['count']
        if count >= 5000:
            axis = max(range(3), key=lambda i: hi[i] - lo[i])
            if hi[axis] - lo[axis] <= 1:
                raise RuntimeError(f'collision survey still truncated at {lo}, {hi}')
            middle = (lo[axis] + hi[axis]) * .5
            left, right = hi.copy(), lo.copy()
            left[axis] = right[axis] = middle
            collect(lo, left)
            collect(right, hi)
            return
        if count != len(reply['shapes']):
            raise RuntimeError('collision survey returned an incomplete tile')
        tiles.append(dict(lo=lo, hi=hi, count=count))
        for shape in reply['shapes']:
            key = json.dumps(shape, sort_keys=True)
            shapes.setdefault(key, shape)

    start = 0
    while start < len(path) - 1:
        stop, distance = start, 0.
        while stop + 1 < len(path) and distance < 48.:
            distance += math.dist(path[stop], path[stop + 1])
            stop += 1
        span = path[start:stop + 1]
        lo = [min(p[i] for p in span) - padding[i] for i in range(3)]
        hi = [max(p[i] for p in span) + padding[i] for i in range(3)]
        collect(lo, hi)
        start = stop
    return dict(count=len(shapes), shapes=list(shapes.values()), tiles=tiles)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('route', choices=['forest', 'countryside', 'fair-play'])
    parser.add_argument('reference', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--padding', nargs=3, type=float, default=[12., 8., 12.], metavar=('X', 'Y', 'Z'))
    args = parser.parse_args()
    if args.output.exists() or any(not math.isfinite(n) or n <= 0. for n in args.padding):
        parser.error('use a new output and positive finite padding')
    data = json.loads(args.reference.read_bytes())
    path = [p[:3] for p in data.get('centreline_xyz', data.get('path', []))]
    if len(path) < 2 or any(len(p) != 3 or not all(map(math.isfinite, p)) for p in path):
        parser.error('the reference must contain a complete sequence of finite 3D positions')
    fair_play = args.route == 'fair-play'
    lab = '1.2' if fair_play else f'race-{args.route}'
    mission = 'mise06-autodrom' if fair_play else 'freekrajina'
    with closing(Game('1.2', 4, target=lab)) as game:
        launched = None
        try:
            status = game.tool('game_status')
            if not status['running'] and not fair_play:
                launched = game.tool('game_launch', profile=4, go='freeride', kind='countryside', background=True,
                                     fullscreen=False, resolution=[1280, 720], police=0, traffic=0,
                                     pedestrians=0, wait_s=60)['started']
            current = game.call('game')
            if current['build'] != '1.2' or current['mission_name'] != mission:
                raise RuntimeError(f'{lab} needs {mission} in build 1.2')
            geometry = survey(game, path, args.padding)
            with args.output.open('x', encoding='utf-8') as file:
                json.dump(dict(route=args.route, build='1.2', mission=mission, path=path,
                               padding=args.padding, geometry=geometry), file, allow_nan=False)
            print(f'{args.route}: {geometry["count"]} static shapes in {len(geometry["tiles"])} tiles', flush=True)
        finally:
            if launched is not None and any(row['game'] == lab and row['pid'] == launched
                                            for row in game.tool('game_status')['labs']):
                game.tool('game_close', pid=launched)


if __name__ == '__main__':
    main()
