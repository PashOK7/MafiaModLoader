"""Record a native Fair Play pacer or drive a lab car with the steering prototype."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import sys
import tempfile
import time

from mml_game import Game, ROOT

sys.path.insert(0, str(Path(ROOT) / 'tools'))
from race_steering import Line, command, native_line, planar, read_vehicle_geometry


def race_state(game):
    state = game.call('debug_views.race.state')
    return json.loads(state) if isinstance(state, str) else state


def record(game):
    state = race_state(game)
    assert state['race'] and state['gates'] == 27, state
    pacer = min((r for r in state['racers'] if not r['player']), key=lambda r: r['place'])
    rows, gates = [], []
    start = time.monotonic()
    while time.monotonic() - start < 210:
        state = race_state(game)
        racer = next(r for r in state['racers'] if r['car'] == pacer['car'])
        gate = racer['gate']
        if gate >= 0 and (not gates or gates[-1] != gate):
            if gates and gate != (gates[-1] + 1) % state['gates']:
                rows, gates = [], []
            gates.append(gate)
            print(f'{game.build} {pacer["name"]} gate {gate} ({len(gates)})', flush=True)
        if gates:
            rows.append({'t': time.monotonic() - start, 'gate': gate, 'pos': racer['pos']})
        if len(gates) >= state['gates'] + 2:
            break
        time.sleep(.06)
    return {'complete': len(gates) >= state['gates'] + 2, 'gates': state['gate_list'],
            'driver': pacer['name'], 'sequence': gates, 'samples': rows}


def drive(game, reference, distance, speed_limit):
    state = race_state(game)
    assert state['race'] and state['gate_list'] == reference['gates'], 'reference does not match the current track'
    assert not game.call('menu.state')['menus'], 'the race is paused or has not started'
    player = next(race for race in state['racers'] if race['player'])
    car = game.call('car')
    assert car['car'] == player['car'] and car['engine_on'], car
    geometry = read_vehicle_geometry(game, car)
    reference_line, finish = native_line(reference)
    position = planar(car['pos'])
    start, error = reference_line.project(position)
    assert player['gate'] == 0 and error < 15 and car['speed'] < 1, (player, error, car['speed'])
    finish += round((start - finish) / reference_line.length) * reference_line.length
    assert 35 < finish - start < 100, (start, finish)
    # Both starting lanes are valid. Blend onto the recorded lane along the grid straight.
    origin = reference_line.point(start)
    points = []
    total = finish - start + distance
    for step in range(0, int(total) + 24, 2):
        fraction = min(1, step / max(95, finish - start))
        weight = 1 - fraction * fraction * (3 - 2 * fraction)
        x, z = reference_line.point(start + step)
        points.append((x + (position[0] - origin[0]) * weight, z + (position[1] - origin[1]) * weight))
    line = Line(points)
    goal, _ = line.project(reference_line.point(finish + distance))
    progress = 0
    actions = game.call('input.actions')
    slots = {item['action']: item['slot'] for item in actions if item['binding'] == 'secondary'}
    rows = []
    gates = [player['gate']]
    sequence = game.latest()
    began = time.monotonic()
    reason = 'time limit'
    try:
        for _ in range(3):
            if game.call('car')['gear'] > 0:
                break
            game.tool('input', steps=[{'action': 'Gear Up', 'ms': 80}, {'wait_ms': 80}])
        while time.monotonic() - began < 180:
            car = game.call('car')
            if not isinstance(car, dict) or car.get('car') != player['car'] or not car.get('engine_on'):
                reason = 'car unavailable'
                break
            output = command(line, car, geometry, progress, speed_limit=speed_limit)
            progress = output.progress
            rows.append({'t': time.monotonic() - began, 'pos': car['pos'], 'speed': car['speed'],
                         'rpm': car['rpm'], 'gear': car['gear'], 'damage': car['damage'], **vars(output)})
            if rows[-1]['t'] > 5 and progress < 2:
                reason = 'car did not leave the grid'
                break
            if output.error > 7 or car['damage'] > rows[0]['damage'] + .01:
                reason = 'tracking limit or damage'
                break
            if len(rows) % 8 == 0 or progress >= goal:
                current = next(r for r in race_state(game)['racers'] if r['player'])
                gate = current['gate']
                if gate != gates[-1]:
                    if gate != (gates[-1] + 1) % state['gates']:
                        reason = 'unexpected native gate'
                        break
                    gates.append(gate)
            if progress >= goal:
                reason = 'sector finish'
                break
            controls = {'Accelerate': output.throttle, 'Brake': output.brake,
                        'Steer Left': max(0, -output.steer), 'Steer Right': max(0, output.steer)}
            steps = [{'action': slots[key], 'ms': 110, 'value': value}
                     for key, value in controls.items() if value > .001]
            if steps:
                game.call('input.seq', steps=steps)
            time.sleep(.045)
    finally:
        game.call('input.release')
    end = next(r for r in race_state(game)['racers'] if r['player'])
    contacts = game.call('events.since', seq=sequence, types='CAR_CRASH', filter={'actor': player['car']})['events']
    return {'complete': reason == 'sector finish', 'reason': reason, 'start': player,
            'end': end, 'gates': gates, 'contacts': contacts, 'goal': goal, 'rows': rows}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--game', action='append', choices=('1.0', '1.2'), required=True)
    parser.add_argument('--reference', type=Path, help='drive using a reference directory instead of recording')
    parser.add_argument('--distance', type=float, default=465, help='sector finish in metres past the start line')
    parser.add_argument('--speed-limit', type=float, default=18, help='trial speed cap in metres per second')
    args = parser.parse_args()
    if len(args.game) != len(set(args.game)):
        parser.error('select each lab at most once')
    if not 10 <= args.distance <= 3000 or not 3 <= args.speed_limit <= 40:
        parser.error('distance must be 10–3000 m and speed limit 3–40 m/s')
    folder = Path(tempfile.mkdtemp(prefix='race-drive-' if args.reference else 'race-reference-', dir=Path(ROOT) / 'build'))

    def run(build):
        game = Game(build)
        try:
            if args.reference:
                reference = json.loads((args.reference / f'{build}.json').read_text(encoding='utf-8'))
                result = drive(game, reference, args.distance, args.speed_limit)
                print(f'{build} {result["reason"]}, {len(result["rows"])} samples, '
                      f'native gate {result["start"]["gate"]} -> {result["end"]["gate"]}', flush=True)
            else:
                result = record(game)
            with (folder / f'{build}.json').open('x', encoding='utf-8') as output:
                json.dump(result, output)
            print(f'{build} {folder / (build + ".json")}', flush=True)
            return result['complete']
        finally:
            game.close()

    with ThreadPoolExecutor(max_workers=len(args.game)) as pool:
        results = list(pool.map(run, args.game))
    return 0 if all(results) else 1


if __name__ == '__main__':
    sys.exit(main())
