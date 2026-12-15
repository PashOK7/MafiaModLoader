"""Search Bolt controls offline in Rust and optionally validate finalists in Mafia 1.2."""

import argparse
from contextlib import closing
import json
import math
from pathlib import Path
import subprocess
import tempfile

from bolt_fleet import Fleet, route_rows
from bolt_pair import BUILD, FORWARD, ROOT, WORD_NAMES
from record_asphalt_sector import fingerprint, publish
from replay_asphalt import Footage, Game, replay


TICKS = 256
FINISH_M = 24.0


def rust(command, *arguments, racer=None, **payload):
    racer = racer or Path(ROOT) / 'build/race-rust/release/race-rollout.exe'
    run = subprocess.run([str(racer), command, *arguments], input=json.dumps(payload, allow_nan=False),
                         text=True, capture_output=True, check=False)
    if run.returncode:
        raise RuntimeError(run.stderr.strip())
    return json.loads(run.stdout)


def score(traces):
    return rust('native-score', direction=(FORWARD[0], FORWARD[2]), finish_m=FINISH_M,
                half_width_m=3.0, traces=[
                    {'positions': [(row[0], row[2], row[6]) for row in trace['route']],
                     'gear_refused': trace['gear_refused']} for trace in traces
                ])


def attempt(fleet, plans, seed, folder=None, title=''):
    game = fleet.game
    cars = fleet.spawn_cars(len(plans))
    requests = [dict(actor=int(actor, 16), seed=seed, wheel_release=fleet.release) for actor in cars]
    assert game.call('bolt_pair.arm', cars=requests, filter=len(cars) > 1,
                     common=[dict(gas=0, ticks=3)])
    replay(game, [dict(ticks=3, ms=16)])
    game.call('camera.game', follow=cars[0])
    camera = game.call('camera.game', mode=9)
    if (camera['mode'] != 9 or int(camera['car'], 16) != int(cars[0], 16)):
        raise RuntimeError(f'native camera did not follow the test car: {camera}')
    assert game.call('bolt_pair.arm', cars=[dict(row, commands=plan)
                                           for row, plan in zip(requests, plans, strict=True)],
                     filter=len(cars) > 1, primary_controls=True, main_audio=True, audio_lane=0)
    if folder is None:
        _, pacing = fleet.drive()
    else:
        with Footage(game, folder, title, simulation=True) as film:
            _, pacing = fleet.drive(film.progress)
        after = game.call('camera.game')
        if (after['mode'], after['car']) != (camera['mode'], camera['car']):
            raise RuntimeError('native camera changed during capture')
    status = game.call('bolt_pair.fleet')
    if status['wrong_step'] or status['pair_contacts'] or status['ticks'] != [TICKS] * len(cars):
        raise RuntimeError(f'native action test did not complete: {status}')
    traces = [fleet.read_route(index) for index in range(len(cars))]
    if any(trace['mission_ticks'] != list(range(1, TICKS + 1)) for trace in traces):
        raise RuntimeError('missing native action test tick')
    scores = score(traces)
    clip = None
    raw = None
    if folder is not None:
        if len(cars) != 1 or scores[0]['time_s'] is None:
            raise RuntimeError(f'recording rejected: {scores}')
        path = traces[0]['route']
        segments = [{'held': {'Steer Right': max(0., row[7]), 'Steer Left': max(0., -row[7])}, 'ticks': 1}
                    for row in path[1:]]
        driving_rows = route_rows(path)
        seconds = scores[0]['time_s']
        clip = film.clip(driving_rows, segments, {'time_s': seconds, 'trial_name': title},
                         game.call('car', car=cars[0])['steer_max'], native_tick_telemetry=True)
        finish_tick = math.ceil(seconds / .016)
        clip['end'] = next(instant for instant, tick in film.timeline if tick == finish_tick)
        raw = [sample for start in range(0, finish_tick + 1, 96)
               for sample in game.call('bolt_pair.trace', lane=0, start=start,
                                       limit=min(96, finish_tick + 1 - start))['samples']]
    game.call('camera.game', follow='player')
    game.call('bolt_pair.disarm')
    fleet.remove_cars(cars)
    replay(game, [dict(ticks=1, ms=16)])
    return scores, clip, raw, dict(frame_pacing=pacing, native_ms=status['native_ms'])


def dynamics(samples):
    field = WORD_NAMES.index
    # Raw C_Vehicle stores forward, right, up in that order.
    return rust('native-dynamics', samples=samples, forward=[field('axes[0]'), field('axes[2]')],
                velocity=[field(f'velocity[{axis}]') for axis in 'xz'],
                wheel_hubs=[[field(f'wheel[{i}].hub[{axis}]') for axis in 'xz'] for i in range(4)],
                wheel_loads=[field(f'wheel[{i}].load') for i in range(4)],
                revolutions_per_second=field('rps'), clutch=field('clutch'))


def main(args):
    output = args.output
    target = Path(ROOT) / 'build/bolt-start-diagnostic.mp4'
    previous = fingerprint(target)
    if output.exists():
        raise FileExistsError(output)
    baseline = [dict(ticks=16, gear=1 if not start else -2, gas=1., brake=0., steer=0.,
                     clutch=0., handbrake=False) for start in range(0, TICKS, 16)]
    comparison = []
    if args.calibration:
        saved = json.loads(args.calibration.read_bytes())
        reference = saved['shortlist'][saved['winner']]
        comparison = [reference, [dict(block, clutch=0.) for block in reference]]
    offline = rust('action-search', str(args.scene), direction=(FORWARD[0], FORWARD[2]), finish_m=FINISH_M,
                   half_width_m=3., baseline=baseline, comparison=comparison, generations=args.generations,
                   population=args.population, workers=args.workers, max_gear=3, allow_clutch=True)
    shortlist = [baseline, *comparison]
    for plan in offline['finalists']:
        if plan not in shortlist:
            shortlist.append(plan)
    receipt = dict(finish_m=FINISH_M, ticks=TICKS, raw_word_names=WORD_NAMES, offline=offline, shortlist=shortlist)
    print('offline search', offline['evaluations'], 'evaluations in', offline['seconds'], 's', flush=True)
    if not args.validate:
        with output.open('x', encoding='utf-8') as sink:
            json.dump(receipt, sink, allow_nan=False)
        return
    with closing(Game(BUILD, 4)) as game, tempfile.TemporaryDirectory(prefix='.native-search-', dir=target.parent) as directory:
        assert not game.tool('game_status')['running'], 'the 1.2 lab is in use'
        pid = game.tool('game_launch', profile=4, go='freeride', kind='countryside', background=True, fullscreen=False,
                        resolution=[1280, 720], traffic=0, pedestrians=0, police=0)['started']
        try:
            game.call('hud.game', show=False)
            game.call('input.release')
            assert game.call('state.time', scale=0)['scale'] == 0
            game.call('mod.load', id='bolt_pair')
            game.call('bolt_pair.graphics', lite=True)
            fleet = Fleet(game, [], TICKS, 1, 0., False, True)
            holdouts = [attempt(fleet, shortlist, seed)[0] for seed in (993749, 44417)]
            robust = [dict(time_s=max(entry['time_s'] for entry in entries)
                           if all(entry['time_s'] is not None for entry in entries) else None,
                           progress_m=min(entry['progress_m'] for entry in entries),
                           rejected=any(entry['time_s'] is None for entry in entries))
                      for entries in zip(*holdouts, strict=True)]
            final_order = rust('native-select', candidates=shortlist, scores=robust)
            winner = final_order[0]
            print('holdout baseline', robust[0], 'winner', winner, robust[winner], flush=True)
            work = Path(directory)
            capture = [(0, 'reference', 'Полный газ')]
            if comparison and winner == 1:
                capture.append((2, 'clutch-off', 'Без педали сцепления'))
            if winner:
                capture.append((winner, 'selected', 'Поиск Rust'))
            recordings = [attempt(fleet, [shortlist[index]], 993749, work / label, title)
                          for index, label, title in capture]
            recorded = [dict(score=scored[0], dynamics=dynamics(raw), samples=raw, timing=timing)
                        for scored, _, raw, timing in recordings]
            with output.open('x', encoding='utf-8') as sink:
                json.dump(dict(receipt, holdouts=holdouts, robust=robust, winner=winner,
                               recorded_indices=[index for index, _, _ in capture], recordings=recorded),
                          sink, allow_nan=False)
        finally:
            if any(lab['game'] == BUILD and lab['pid'] == pid for lab in game.tool('game_status')['labs']):
                game.tool('game_close')
        if winner and all(row['score']['time_s'] > recorded[-1]['score']['time_s'] for row in recorded[:-1]):
            publish([record[1] for record in recordings], work, target, previous, include_approach=True,
                    keep_if_locked=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--scene', type=Path, required=True)
    parser.add_argument('--calibration', type=Path, help='discovered plan and its matched clutch ablation')
    parser.add_argument('--generations', type=int, default=12)
    parser.add_argument('--population', type=int, default=32)
    parser.add_argument('--workers', type=int, default=12)
    parser.add_argument('--validate', action='store_true', help='only run native holdouts and record the winner')
    args = parser.parse_args()
    main(args)
