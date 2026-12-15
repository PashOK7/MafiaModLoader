"""Measure isolated secondary-control commands at 16 ms in the Mafia 1.2 route labs."""

import argparse
from contextlib import closing, ExitStack
import json
import math
from pathlib import Path
import re

from bolt_pair import FORWARD, SPAWN, floats
from mml_game import Game
from replay_asphalt import replay


ROOT = Path(__file__).resolve().parents[2]
STAGE = ROOT / 're/race-baselines/autopilot-stage0-asphalt-v1'
FAIR_PLAY = ROOT / 'build/joint-cold-20261130/prepared-brubaker.json'
GHOST = ROOT / 're/race-baselines/fair-play-2026-11-29/manual-80.090697-ghost.json'
STEP = .016
SEED = 583863
SETTLE_TICKS = 75
# C_car + 0x70 is C_Vehicle in 1.2. The trace already records its brake.
FORWARD_POWER = 0x70 + 0x3A4


def read(path):
    return json.loads(path.read_bytes())


def segment(ticks, gas=.7, **kw):
    return dict(ticks=ticks, gas=gas, **kw)


def schedules():
    cases = {
        'pace': [segment(20)],
        'brake': [segment(20, gas=0, brake=.23), segment(1, gas=0)],
        'overlap': [segment(20, brake=.23), segment(1)],
        'reverse_overlap': [segment(30, gear=-1, gas=0.), segment(20, gear=-1, brake=.23)],
        'clutch': [segment(35, clutch=1), segment(1), segment(11)],
        'handbrake': [segment(8, handbrake=True), segment(1), segment(9)],
        'gear': [segment(60, gear=2), segment(48, gear=1)],
        'gear_after_lift': [segment(88, gear=2), segment(28, gas=0, brake=.22),
                            segment(55, gas=0, gear=1)],
    }
    for sign, side in ((1, 'right'), (-1, 'left')):
        for ticks in (1, 2):
            cases[f'reverse_{side}_{ticks}'] = [
                segment(6, steer=sign), segment(ticks, steer=-sign), segment(8),
            ]
    return cases


def configuration(route):
    if route == 'fair-play':
        plan = read(FAIR_PLAY)['plan']
        gate = plan['gates'][plan['lap_start']]
        ghost = read(GHOST)
        if abs(ghost['lap_s'] - 80.090697) > .001:
            raise RuntimeError('the manual ghost must match the verified reference')
        # Isolate a short native approach on the timing straight.
        fx, fz = gate['forward_xz']
        _, _, z = ghost['poses'][0][:3]
        x = gate['centre_xz'][0]
        return 'Brubaker 4WD', [x - 4 * fx, .1, z - 4 * fz], [fx, 0, fz], gate, ghost
    if route == 'forest':
        gate = read(STAGE / route / 'survey.json')['gates'][14]
        x, z = gate['centre_xz']
        fx, fz = gate['forward_xz']
        return 'Bolt-Thrower', [x, 0., z], [fx, 0., fz], None, None
    return 'Bolt-Thrower', SPAWN, FORWARD, None, None


def step(game, ticks):
    replay(game, [dict(ticks=ticks, ms=16)])


def body_spheres(game, vehicle):
    def words(address, count):
        return game.tool('mem_read', addr=hex(address), size=count * 4, **{'as': 'u32'})['value']

    def records(container, width):
        start, end = words(container + 4, 2)
        if not start and end == start:
            return range(0)
        if not start or not 0 <= end - start <= 256 * width or (end - start) % width:
            raise RuntimeError(f'invalid native body vector at {container:#x}')
        return range(start, end, width)

    spheres = {}
    for parent in records(vehicle + 0x4ac, 0x74):
        for child in records(parent, 0x3c):
            centre = floats(words(child + 4, 3))
            radius, = floats(words(child + 0x34, 1))
            if not all(map(math.isfinite, centre)) or not 0 < radius < math.inf:
                raise RuntimeError(f'invalid native body sphere at {child:#x}')
            spheres[child + 0x28] = dict(local=centre, radius=radius)
    if not spheres:
        raise RuntimeError('the native body has no secondary sphere records')
    return spheres


def body_steps(game, actor, first_tick, ticks):
    vehicle = int(actor, 16) + 0x70
    hull = body_spheres(game, vehicle)
    indices = {pointer: index for index, pointer in enumerate(hull)}
    pattern = re.compile(r'ecx=([0-9A-F]+) \| c\+1F90: (.+?) -> eax=([0-9A-F]+)')
    sweep_pattern = re.compile(r'a1=([0-9A-F]+).*? a3=([0-9A-F]+).*? a6=([0-9A-F]+) a7=([0-9A-F]+)'
                               r' \| a1\+0: (.*?) \| a2\+0: (.*?) \| r\+0: (.*?) -> eax=([0-9A-F]+)')
    records, sweeps = [], []

    def decoded(block):
        return floats([int(word, 16) for word in re.sub(r'\([^)]*\)', '', block).split()])

    with ExitStack() as taps:
        def watch(command):
            tap = game.tool('tap', cmd=command)
            installed = re.search(r'tap (\d+) on', tap)
            if not installed:
                raise RuntimeError(tap)
            taps.callback(game.tool, 'tap', cmd=f'off {installed[1]}')
            return installed[1]

        body_id = watch('4E8AF0 n=0 ret from=4E5534 ptr=c+1f90:12')
        sphere_id = watch('5D5940 n=7 ret from=4E9391 ptr=1:12,2:12,r:4')
        for tick in range(first_tick, first_tick + ticks):
            for tap_id in (body_id, sphere_id):
                game.tool('tap', cmd=f'clear {tap_id}')
            step(game, 1)
            trace = game.tool('tap', cmd=f'show {body_id} 8')
            for pointer, block, result in pattern.findall(trace):
                if int(pointer, 16) == vehicle:
                    velocity = decoded(block)
                    if len(velocity) != 3:
                        raise RuntimeError(f'incomplete native velocity on tick {tick}: {trace}')
                    records.append(dict(tick=tick, body_result=int(result, 16) & 0xff,
                                        entry_velocity=velocity, trace=trace))
            trace = game.tool('tap', cmd=f'show {sphere_id} 256')
            for ptr, radius, moving, static, start, delta, flags, result in sweep_pattern.findall(trace):
                index = indices.get(int(ptr, 16))
                if index is None:
                    continue
                radius, = floats([int(radius, 16)])
                if radius != hull[int(ptr, 16)]['radius']:
                    raise RuntimeError(f'native sphere radius changed on tick {tick}')
                sweeps.append(dict(tick=tick, sphere=index, center=decoded(start), delta=decoded(delta), radius=radius,
                                   moving_mask=int(moving, 16), static_mask=int(static, 16),
                                   native_flags=int(flags.split()[0], 16) if int(result, 16) else None))
    if not sweeps:
        raise RuntimeError('no native body sphere sweeps matched the staged car')
    # Include nearby scenery even when the recorded sweeps stay clear of it.
    lo = [min(min(s['center'][i], s['center'][i] + s['delta'][i]) - s['radius'] for s in sweeps) - 1
          for i in range(3)]
    hi = [max(max(s['center'][i], s['center'][i] + s['delta'][i]) + s['radius'] for s in sweeps) + 1
          for i in range(3)]
    geometry = game.call('world.shapes', lo=lo, hi=hi, what='static', max=5000, native_triangles=True)
    if geometry['count'] != len(geometry['shapes']) or geometry['count'] >= 5000:
        raise RuntimeError('the native collision survey was truncated')
    return records, dict(spheres=list(hull.values()), sweeps=sweeps, geometry=geometry)


def capture(game, actor, entry, test, gate, ghost, stack, trace_body=False):
    lane = dict(actor=int(actor, 16), seed=SEED)
    if not game.call('bolt_pair.arm', cars=[lane], common=[segment(SETTLE_TICKS, gas=0, gear=1)],
                     secondary_controls=True):
        raise RuntimeError('the settle lane did not arm')
    stack.callback(game.call, 'bolt_pair.disarm')
    step(game, SETTLE_TICKS)
    game.call('bolt_pair.disarm')
    if ghost:
        ghost = dict(ghost, geometry_actor=lane['actor'], start_gate_sync=dict(actor=lane['actor'], gates=[gate]))
        armed = game.call('race_ghost.start', **ghost)
        if not (armed['active'] and not armed['visible'] and armed['waiting_for_start_gate']
                and armed['tick'] == 0 and armed['animated_wheels'] == 4):
            raise RuntimeError(f'the manual ghost did not arm hidden: {armed}')
        stack.callback(game.call, 'race_ghost.stop')
    commands = [*entry, *test]
    timing = dict(gates=[gate]) if gate else {}
    if not game.call('bolt_pair.arm', cars=[lane], common=commands, secondary_controls=True,
                     main_audio=True, race_hud=True, race_timing=timing):
        raise RuntimeError('the actuator lane did not arm')
    game.call('camera.game', follow=actor, mode=9)
    native_power = []
    body = []
    body_scene = None
    ticks = 0
    for index, command in enumerate(commands):
        if trace_body and index == len(commands) - 1:
            body, body_scene = body_steps(game, actor, ticks + 1, command['ticks'])
        else:
            step(game, command['ticks'])
        ticks += command['ticks']
        power = game.tool('mem_read', addr=hex(lane['actor'] + FORWARD_POWER), size=4, **{'as': 'f32'})['value'][0]
        native_power.append(dict(tick=ticks, requested=command['gas'], stored=power))
    expected = list(range(1, ticks + 1))
    status = game.call('bolt_pair.fleet')
    path, raw, mission_ticks = [], [], []
    refused = None
    for start in range(0, ticks + 1, 64):
        page = game.call('bolt_pair.trace', route=True, wheel_materials=True, wheel_material_mask=True,
                         start=start, limit=64)
        path.extend(page['route'])
        mission_ticks.extend(page['mission_ticks'])
        raw.extend(game.call('bolt_pair.trace', start=start, limit=64)['samples'])
        refused = page['gear_refused']
    if (status['wrong_step'] or mission_ticks != expected or len(raw) != ticks + 1
            or len(path) != ticks + 1 or not status['hud_frames']):
        raise RuntimeError(f'the lane did not produce contiguous 16 ms steps: {status["ticks"]}, {len(raw)}')
    overlay = game.call('race_ghost.status') if ghost else None
    if overlay:
        crossing = status['race_timing']['finish_s']
        if not (crossing and overlay['visible'] and overlay['animated_wheels'] == 4
                and math.ceil(overlay['start_gate_s'] / STEP) == math.ceil(crossing / STEP)):
            raise RuntimeError(f'manual ghost missed the native timing tick: {crossing}, {overlay}')
    return dict(commands=commands, path=path, raw=raw, mission_ticks=mission_ticks,
                gear_refused=refused, native_power=native_power, ghost=overlay,
                race_timing=status['race_timing'], hud_frames=status['hud_frames'], body_taps=body, body_scene=body_scene)


def execute(game, route, cases, output, rolling, body_offset=None, trace_body=False):
    car, point, direction, gate, ghost = configuration(route)
    if body_offset is not None:
        point = [point[0] + body_offset * direction[2], point[1], point[2] - body_offset * direction[0]]
    scene = game.call('game')
    expected_mission = 'mise06-autodrom' if ghost else 'freekrajina'
    if scene['build'] != '1.2' or scene['mission_name'] != expected_mission:
        raise RuntimeError(f'{game.target} must be in {expected_mission}, saw {scene["mission_name"]}')
    mods = {mod['id'] for mod in game.call('mods.list') if mod['loaded']}
    if 'bolt_pair' not in mods:
        game.call('mod.load', id='bolt_pair')
    if game.call('bolt_pair.fleet')['ticks']:
        raise RuntimeError('the route lab needs an idle bolt_pair fixture')
    if ghost:
        if 'race_ghost' not in mods:
            game.call('mod.load', id='race_ghost')
        if game.call('race_ghost.status')['active']:
            raise RuntimeError('the Fair Play lab already has active ghost playback')
    scale = game.call('state.time')['scale']
    ground = game.call('world.ground', at=[point[0], point[1] + 30, point[2]])
    if ground.get('surface') != 1:
        raise RuntimeError(f'the commissioning point needs asphalt: {ground}')
    staging = [point[0], ground['height'] + .5, point[2]]
    entry = [segment(160, gas=.85)]
    if rolling:
        entry.append(segment(170, gas=.9, gear=2))
    with ExitStack() as cleanup:
        game.call('state.time', scale=0)
        cleanup.callback(game.call, 'state.time', scale=scale)
        for name, commands in cases.items():
            trial_entry = [] if name == 'reverse_overlap' else entry
            entry_tick = sum(command['ticks'] for command in trial_entry)
            with ExitStack() as trial:
                actor = game.call('world.spawn', car=car, at=staging, dir=direction, ground=False)['actor']
                trial.callback(game.call, 'world.remove', actor=actor)
                trial.callback(game.call, 'camera.game', follow='player', mode=9)
                trace = capture(game, actor, trial_entry, commands, gate, ghost, trial, trace_body or body_offset is not None)
                with (output / f'{route}-{name}.json').open('x', encoding='utf-8') as file:
                    json.dump(dict(route=route, car=car, build=scene['build'], staging=staging,
                                   direction=direction, entry_tick=entry_tick, secondary_controls=True,
                                   seed=SEED, **trace), file, allow_nan=False)
                speed = floats(trace['raw'][entry_tick])[21] * 3.6
                print(f'{route} {name} {speed:.3f} km/h at entry', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('route', choices=('countryside', 'forest', 'fair-play'))
    parser.add_argument('output', type=Path)
    parser.add_argument('--cases', nargs='+', choices=schedules())
    parser.add_argument('--rolling', action='store_true', help='accelerate farther and request second gear before each probe')
    parser.add_argument('--body-sweeps', action='store_true', help='capture body geometry and sweeps on the last segment')
    parser.add_argument('--forest-body-offset', type=float, metavar='METRES',
                        help='trace native body collisions after a rolling steering pulse at this lateral offset')
    args = parser.parse_args()
    cases = {name: commands for name, commands in schedules().items() if not args.cases or name in args.cases}
    if args.route == 'fair-play':
        if args.cases and 'reverse_overlap' in args.cases:
            parser.error('the stationary reverse probe uses a countryside or forest lab')
        cases.pop('reverse_overlap', None)
    if args.forest_body_offset is not None:
        if args.route != 'forest' or args.cases or not math.isfinite(args.forest_body_offset):
            parser.error('the body-contact probe uses the Forest right-reversal fixture and a finite offset')
        cases = {'reverse_right_1': [*schedules()['reverse_right_1'][:2], segment(12)]}
        args.rolling = True
    if any((args.output / f'{args.route}-{name}.json').exists() for name in cases):
        parser.error('the requested receipt already exists')
    args.output.mkdir(parents=True, exist_ok=True)
    target = '1.2' if args.route == 'fair-play' else f'race-{args.route}'
    with closing(Game('1.2', 4, target=target)) as game:
        status = game.tool('game_status')
        pid = None
        if not status['running'] and target != '1.2':
            start = game.tool('game_launch', profile=4, go='freeride', kind='countryside',
                              background=True, fullscreen=False, resolution=[1280, 720],
                              police=0, traffic=0, pedestrians=0, wait_s=60)
            pid = start['started']
        try:
            execute(game, args.route, cases, args.output, args.rolling, args.forest_body_offset, args.body_sweeps)
        finally:
            if pid is not None and any(row['game'] == target and row['pid'] == pid
                                       for row in game.tool('game_status')['labs']):
                game.tool('game_close', pid=pid)


if __name__ == '__main__':
    main()
