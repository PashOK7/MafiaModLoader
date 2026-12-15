"""Compare one and two stock Bolt vehicle ticks in Mafia 1.2."""

import argparse
from contextlib import closing
import json
import math
from pathlib import Path
import struct
import tempfile
from time import perf_counter

from asphalt_sector import ROOT
from replay_asphalt import Footage, Game, replay
from record_asphalt_sector import fingerprint, publish


BUILD = '1.2'
SPAWN = [-1500.835365, 11.081, 958.155803]
FORWARD = [-0.69355249, 0, 0.72040609]
TICKS = 220
WORD_NAMES = [
    *(f'{name}[{axis}]' for name in ('position', 'velocity', 'angular', 'centre') for axis in 'xyz'),
    *(f'axes[{axis}]' for axis in range(9)),
    'speed', 'rps', 'steer', 'steer_wanted', 'step', 'gear', 'effective_gear', 'clutch', 'launch_latch',
    'gearbox_flags', 'fuel', 'engine_health', 'brake', 'handbrake',
    *(f'wheel[{i}].{name}' for i in range(4) for name in [
        *(f'{field}[{axis}]' for field in ('hub', 'ground', 'support', 'normal', 'velocity', 'rolling') for axis in 'xyz'),
        'travel[x]', 'travel[y]', 'travel[z]', 'load', 'length', 'material', 'flags',
        *(f'roughness[{axis}]' for axis in range(5)), *(f'visual_quat[{axis}]' for axis in range(4)),
    ]),
]


def commands(index):
    result = []
    for tick in range(TICKS):
        steer = 0 if index == 0 else (.065 if 85 <= tick < 120 else -.017 if tick >= 120 else 0)
        gas = 1. if index == 0 or tick < 36 else .76
        brake = .15 if index == 0 and 145 <= tick < 160 else 0.
        result.append(dict(gas=gas, brake=brake, steer=steer))
    result[0]['gear'] = 1
    return result


def floats(words):
    return struct.unpack(f'<{len(words)}f', struct.pack(f'<{len(words)}I', *words))


def compare(solo, pair):
    for left, right in zip(solo['samples'], pair['samples'], strict=True):
        assert len(left) == len(right) == len(WORD_NAMES)
    differences = []
    for tick, (left, right) in enumerate(zip(solo['samples'], pair['samples'], strict=True)):
        change = [i for i, (a, b) in enumerate(zip(left, right, strict=True)) if a != b]
        if change:
            differences.append(dict(tick=tick, words=[WORD_NAMES[i] for i in change]))
    maxima = {name: max(math.dist(floats(a[offset:offset+3]), floats(b[offset:offset+3]))
                        for a, b in zip(solo['samples'], pair['samples'], strict=True))
              for name, offset in (('position_m', 0), ('velocity_m_s', 3), ('angular_rad_s', 6))}
    return dict(mismatched_ticks=len(differences), first_difference=differences[0] if differences else None,
                maxima=maxima, same_roughness_draws=solo['draws'] == pair['draws'])


def validate(result):
    indices = list(range(1, result['ticks'] + 1))
    assert all(trace['mission_ticks'] == indices for case in ('solo', 'pair', 'control') for trace in result[case])
    assert all(not diff['mismatched_ticks'] and diff['same_roughness_draws'] for diff in result['compared'])
    assert any(sum(trace['draws']) > 0 for trace in result['pair'])
    assert result['separation_m'][0] == 0 and result['separation_m'][1] > 2
    assert all(diff['first_difference'] and diff['first_difference']['tick'] > 0 for diff in result['solid_control'])


def clip_rows(evidence):
    result = []
    for words, command in zip(evidence['samples'][1:], evidence['commands'], strict=True):
        position = floats(words[:3])
        vx, vy, vz = floats(words[3:6])
        result.append(dict(position_after_native=position, after_native={'velocity': (vx, vy, vz)},
                           gear=words[26], accelerator=command['gas'], brake=command['brake'],
                           steering_angle_rad=floats(words[23:24])[0]))
    return result


def run(game, footage=None):
    def spawn(offset=0):
        where = [a + b * offset for a, b in zip(SPAWN, FORWARD, strict=True)]
        return game.call('world.spawn', car='Bolt-Thrower', at=where, dir=FORWARD)['actor']

    def remove(cars):
        for actor in cars:
            game.call('world.remove', actor=actor)

    neutral = [{'ticks': TICKS, 'ms': 16}]
    fixture = spawn()
    replay(game, [{'ticks': 75, 'ms': 16}])
    game.call('car.save', car=fixture)
    assert game.call('bolt_pair.arm', cars=[dict(actor=int(fixture, 16), seed=583863, commands=[{'gas': 0}])])
    sample = dict(zip(WORD_NAMES, game.call('bolt_pair.trace')['samples'][0], strict=True))
    release = [[sample[f'wheel[{wheel}].{name}'] for name in ('travel[x]', 'travel[y]', 'travel[z]',
                *(f'roughness[{axis}]' for axis in range(5)),
                *(f'visual_quat[{axis}]' for axis in range(4)))] for wheel in range(4)]
    assert game.call('bolt_pair.disarm')
    remove([fixture])
    replay(game, [{'ticks': 1, 'ms': 16}])

    def attempt(lanes, paired, title, record=False):
        cars = [spawn(offset) for offset in range(0, len(lanes)*10, 10)]
        requests = []
        for actor, lane in zip(cars, lanes, strict=True):
            game.call('car.restore', car=actor)
            requests.append(dict(actor=int(actor, 16), seed=583863 + lane, commands=commands(lane),
                                 wheel_release=release))
        # Register the restored actors with the mission scheduler before release.
        warmup = [dict(request, commands=[{'gas': 0}] * 3, wheel_release=release) for request in requests]
        assert game.call('bolt_pair.arm', cars=warmup, filter=len(lanes) == 2)
        replay(game, [{'ticks': 3, 'ms': 16}])
        game.call('camera.game', follow=cars[0], mode=9)
        assert game.call('bolt_pair.arm', cars=requests, filter=paired, chase=record)
        if record:
            for actor, lane in zip(cars, lanes, strict=True):
                game.call('hud.marker', on=actor, label='AB'[lane], color=('#94e3ff', '#ffca89')[lane],
                          pos=[0, 1.55, 0], distance=False, edge=False)
        start = perf_counter()
        if record:
            with Footage(game, footage / title, title, simulation=True) as film:
                replay(game, neutral, film.progress)
        else:
            replay(game, neutral)
        elapsed = perf_counter() - start
        results = [game.call('bolt_pair.trace', lane=i) for i in range(len(lanes))]
        for actor, result, request in zip(cars, results, requests, strict=True):
            assert not result['wrong_step'] and len(result['samples']) == TICKS + 1, (
                title, result['wrong_step'], len(result['samples']), game.call('car', car=actor).get('body'))
            result['commands'] = request['commands']
            result['wall_s'] = elapsed
            first = result['mission_ticks'][0]
            if result['mission_ticks'] != list(range(1, TICKS + 1)):
                print(title, 'nonconsecutive native ticks', first, result['mission_ticks'][-1],
                      [(a, b) for a, b in zip(result['mission_ticks'], result['mission_ticks'][1:]) if b != a+1],
                      flush=True)
            if paired or len(lanes) == 1:
                assert floats(result['samples'][-1][21:22])[0] > 2, (title, floats(result['samples'][-1][21:22]))
        clip = None
        if record and all(result['mission_ticks'] == list(range(1, TICKS + 1)) for result in results):
            timeline = [{'held': {'Steer Right': max(0., command['steer']),
                                  'Steer Left': max(0., -command['steer'])}, 'ticks': 1}
                        for command in results[0]['commands']]
            clip = film.clip(clip_rows(results[0]), timeline, {'time_s': TICKS * .016, 'trial_name': title},
                             game.call('car', car=cars[0])['steer_max'])
        game.call('camera.game', follow='player')
        assert game.call('bolt_pair.disarm')
        remove(cars)
        replay(game, [{'ticks': 1, 'ms': 16}])
        return results, clip

    solo_a, a = attempt([0], False, 'Одна машина A', footage is not None)
    solo_b, b = attempt([1], False, 'Одна машина B', footage is not None)
    pair, both = attempt([0, 1], True, 'Две машины', footage is not None)
    control, solid = attempt([0, 1], False, 'Коллизии включены', footage is not None)
    # Relative distance is checked on actual vehicle positions, not model frames.
    separations = [math.dist(floats(left[:3]), floats(right[:3]))
                   for left, right in zip(pair[0]['samples'], pair[1]['samples'], strict=True)]
    comparison = [compare(solo_a[0], pair[0]), compare(solo_b[0], pair[1])]
    return dict(ticks=TICKS, same_mission_ticks=pair[0]['mission_ticks'] == pair[1]['mission_ticks'],
                compared=comparison, solid_control=[compare(one, two) for one, two in zip(pair, control, strict=True)],
                separation_m=[min(separations), max(separations)],
                solo=[solo_a[0], solo_b[0]], pair=pair, control=control), [a, b, both, solid]


def main(output, video):
    clip = Path(ROOT) / 'build/sector-measurement.mp4'
    before = fingerprint(clip)
    with closing(Game(BUILD, 4)) as game, tempfile.TemporaryDirectory(prefix='.bolt-pair-', dir=clip.parent) as directory:
        work = Path(directory)
        assert not game.tool('game_status')['running'], 'the 1.2 lab is in use'
        pid = game.tool('game_launch', profile=4, go='freeride', kind='countryside', background=True,
                        fullscreen=False, resolution=[1280, 720], traffic=0, pedestrians=0, police=0)['started']
        try:
            game.call('hud.game', show=False)
            game.call('input.release')
            assert game.call('state.time', scale=0)['scale'] == 0
            game.call('mod.load', id='bolt_pair')
            result, clips = run(game, work if video else None)
            with output.open('x', encoding='utf-8') as receipt:
                json.dump(result, receipt, allow_nan=False)
            print({key: result[key] for key in ('ticks', 'same_mission_ticks', 'compared', 'solid_control', 'separation_m')},
                  flush=True)
            print('exclusions', [[car[key] for key in ('body_exclusions', 'wheel_exclusions')]
                                for car in result['pair']], flush=True)
            validate(result)
            if video:
                publish(clips, work, clip, before, include_approach=True)
        finally:
            if any(lab['game'] == BUILD and lab['pid'] == pid for lab in game.tool('game_status')['labs']):
                game.tool('game_close')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--video', action='store_true')
    args = parser.parse_args()
    main(args.output, args.video)
