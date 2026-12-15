"""Audit whether the already sampled native wheel bump predicts the next step."""

from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import statistics
import tempfile

from replay_asphalt import APPROACH, Game, PROFILES, ROOT, STEP_MS, ground, heading, replay


def wheel_roughness(game, wheel):
    # Verified in C_Vehicle::Update and Engine for both builds.
    return game.tool('mem_read', addr=hex(wheel + 0x1B8), size=20, **{'as': 'f32'})['value']


def audit(samples):
    result = {'pairs': 0, 'predicted': 0, 'resamples': 0, 'unpredicted_resamples': 0,
              'predicted_changes': 0}
    phase_error, hold_error = [], []
    for (speed, before), (_, after) in zip(samples, samples[1:]):
        if speed < 1:
            continue
        for (flat, bump, active, pending, distance), current in zip(before, after, strict=True):
            result['pairs'] += 1
            resampled = [flat, bump, pending] != [current[0], current[1], current[3]]
            result['resamples'] += resampled
            estimated = distance + speed * STEP_MS / 1000.
            if flat + bump <= 0 or estimated > flat + bump:
                continue
            predicted = pending if estimated >= flat else active
            result['predicted'] += 1
            result['unpredicted_resamples'] += resampled
            result['predicted_changes'] += predicted != active
            phase_error.append(abs(predicted - current[2]))
            hold_error.append(abs(active - current[2]))
    assert phase_error, 'no moving wheel observations'
    result.update(phase_mean_abs_m=statistics.mean(phase_error),
                  hold_mean_abs_m=statistics.mean(hold_error),
                  phase_wrong=sum(value > 1e-6 for value in phase_error),
                  hold_wrong=sum(value > 1e-6 for value in hold_error))
    return result


def run(build, directory):
    game = Game(build, PROFILES[build])
    pid = None
    try:
        assert not game.tool('game_status')['running'], f'close the {build} lab before this isolated case'
        pid = game.tool('game_launch', profile=PROFILES[build], go='freeride', kind='countryside',
                        police=0, pedestrians=0, traffic=0, fullscreen=False, wait_s=60)['started']
        x, z = APPROACH.point(0)
        dx, dz = heading(0, APPROACH)
        surface = ground(game, x, z, depth=20)
        assert surface['surface'] == 1, surface
        actor = game.call('world.spawn', car='Falconer Yellowcar', at=[x, surface['height'] + .15, z],
                          dir=[dx, 0, dz])['actor']
        game.call('world.seat', actor='player', car=actor, seat=0)
        game.sleep(1200)
        car = game.call('car')
        assert car['car'] == actor and car['speed'] < .05, car
        wheels = [int(wheel['wheel'], 16) for wheel in car['wheels']]
        game.call('input.release')
        game.call('state.time', scale=0)
        samples = []
        step = [{'ticks': 1, 'ms': STEP_MS, 'held': {'Accelerate': 1}}]
        for _ in range(220):
            speed = game.call('car')['speed']
            samples.append((speed, [wheel_roughness(game, wheel) for wheel in wheels]))
            replay(game, step)
        summary = audit(samples)
        with (directory / f'{build}.json').open('x', encoding='utf-8') as output:
            json.dump({'summary': summary, 'samples': samples}, output, allow_nan=False)
        print(build, summary, flush=True)
    finally:
        try:
            if pid and any(lab['game'] == build and lab.get('pid') == pid
                           for lab in game.tool('game_status')['labs']):
                game.tool('game_close')
        finally:
            game.close()


if __name__ == '__main__':
    folder = Path(tempfile.mkdtemp(prefix='road-roughness-', dir=Path(ROOT) / 'build'))
    print(folder, flush=True)
    with ThreadPoolExecutor(2) as pool:
        list(pool.map(lambda build: run(build, folder), PROFILES))
