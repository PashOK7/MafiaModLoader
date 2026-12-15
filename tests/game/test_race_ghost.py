"""A ghost must retain the live car geometry and the recorded wheel motion."""

import math
from pathlib import PureWindowsPath

from mml_game import ToolError
from replay_asphalt import replay


def rejected(game, method, message, params):
    try:
        game.call(method, **params)
    except ToolError as error:
        game.check(message, message in str(error), str(error))
    else:
        game.check(message, False, 'broken ghost was accepted')


def frame_values(game, frame, offset, count):
    return game.tool('mem_read', addr=hex(int(frame, 16) + offset), size=count * 4, **{'as': 'f32'})['value']


def model_parts(game, root):
    return {row['name'].rsplit('.', 1)[-1]: row['addr']
            for row in game.call('frames.find', name=root + '.', limit=256)['found'] if row['type'] == 1}


def test_rejects_incomplete_recordings(game):
    if not any(mod['id'] == 'race_ghost' and mod['loaded'] for mod in game.call('mods.list')):
        game.call('mod.load', id='race_ghost')
    live = game.call('car')
    model = PureWindowsPath(game.call('model.file', actor=live['car'])['file']).name
    right, up, forward = live['axes']
    start = [x + 2 * axis for x, axis in zip(live['pos'], right, strict=True)]
    end = [x + axis for x, axis in zip(start, forward, strict=True)]
    pitch = .12
    tilted_up = [math.cos(pitch) * y + math.sin(pitch) * z for y, z in zip(up, forward, strict=True)]
    tilted_forward = [math.cos(pitch) * z - math.sin(pitch) * y for y, z in zip(up, forward, strict=True)]
    poses = [start + right + up + forward, end + right + tilted_up + tilted_forward]
    options = dict(model=model, step_ms=16, hold=True, marker=False, poses=poses,
                   pose_source='native_body', geometry_actor=int(live['car'], 16),
                   motion=[[0., 0., False], [.05, .4, False]])
    clock = game.call('state.time')['scale']
    game.call('state.time', scale=0)
    try:
        rejected(game, 'race_ghost.start', 'recorded native body orientation and wheel motion',
                 {key: value for key, value in options.items() if key != 'pose_source'})
        rejected(game, 'race_ghost.start', 'recorded native body orientation and wheel motion',
                 {key: value for key, value in options.items() if key != 'motion'})
        rejected(game, 'race_ghost.start', 'initialized live car', dict(options, geometry_actor=0))
        rejected(game, 'race_ghost.start', 'same car model', dict(options, model='different.i3d'))
        rejected(game, 'race_ghost.start', 'no wheel rotation samples', dict(options, motion=[[0., 0., False]] * 2))
        mirrored = [poses[0], poses[1][:3] + [-value for value in right] + poses[1][6:]]
        rejected(game, 'race_ghost.start', 'orientation handedness', dict(options, poses=mirrored))
        game.check('invalid starts create no ghost prop', not game.call('race_ghost.status')['active'])

        state = game.call('race_ghost.start', **options)
        game.check('matching live car supplies four animated wheels', state['animated_wheels'] == 4, state)
        prop, = [row for row in game.call('props.list')['props'] if row['by'] == 'race_ghost']
        source_root = live['wheels'][0]['frame'].rsplit('.', 1)[0]
        source = model_parts(game, source_root)
        ghost = model_parts(game, prop['name'])
        wheels = ('WHL0', 'WHR0', 'WHL1', 'WHR1')
        saved = [frame_values(game, ghost[name], 0x9c, 4) for name in wheels]
        scaled = {name: frame_values(game, addr, 0x90, 3) for name, addr in source.items() if name in ghost}
        game.check('ghost visual scales match the live car', bool(scaled) and all(
            math.dist(scale, frame_values(game, ghost[name], 0x90, 3)) < 1e-5 for name, scale in scaled.items()))
        state = game.call('race_ghost.add', **options)
        game.check('second verified ghost joins on the same clock', state['ghosts'] == 2 and state['tick'] == 0)
        rejected(game, 'race_ghost.add', 'no wheel rotation samples', dict(options, motion=[[0., 0., False]] * 2))
        game.check('invalid add leaves the verified ghosts active', game.call('race_ghost.status')['ghosts'] == 2)
        game.call('race_ghost.play')
        replay(game, [{'ticks': 2, 'ms': 16}])
        state = game.call('race_ghost.status')
        game.check('recorded body pitch reaches the ghost', math.dist(state['forward'], tilted_forward) < .002, state)
        game.check('all four wheel rotations advance', all(
            math.dist(before, frame_values(game, ghost[name], 0x9c, 4)) > .05
            for name, before in zip(wheels, saved, strict=True)))
    finally:
        game.call('race_ghost.stop')
        game.call('state.time', scale=clock)


def test_waits_for_timing_car_at_ordered_start_gate(game):
    if not any(mod['id'] == 'race_ghost' and mod['loaded'] for mod in game.call('mods.list')):
        game.call('mod.load', id='race_ghost')
    live = game.call('car')
    actor = live['car']
    model = PureWindowsPath(game.call('model.file', actor=actor)['file']).name
    right, up, forward = live['axes']
    length = math.hypot(forward[0], forward[2])
    direction = [forward[0] / length, 0., forward[2] / length]

    def along(distance):
        return [position + distance * axis for position, axis in zip(live['pos'], direction, strict=True)]

    def gate(distance):
        point = along(distance)
        return dict(centre_xz=[point[0], point[2]], forward_xz=[direction[0], direction[2]], bounds_m=[-6., 6.])

    poses = [along(4. + i) + right + up + forward for i in range(4)]
    clock = game.call('state.time')['scale']
    game.call('state.time', scale=0)
    try:
        state = game.call('race_ghost.start', model=model, step_ms=16, marker=False, poses=poses,
                          pose_source='native_body', geometry_actor=int(actor, 16),
                          motion=[[0., angle, False] for angle in [0., .2, .4, .6]],
                          start_gate_sync=dict(actor=int(actor, 16), gates=[gate(1.), gate(4.)]))
        game.check('gate-synced ghost is armed hidden with four wheels',
                   state['waiting_for_start_gate'] and not state['visible'] and state['animated_wheels'] == 4, state)
        comparison = dict(model=model, step_ms=16, marker=False, geometry_actor=int(actor, 16),
                          poses=[along(4. + i) + right + up + forward for i in range(8)],
                          pose_source='native_body', motion=[[0., .2 * i, False] for i in range(8)])
        rejected(game, 'race_ghost.add', 'sample step differs', dict(comparison, step_ms=20))
        state = game.call('race_ghost.add', **comparison)
        extra, = state['comparisons']
        game.check('comparison is armed hidden with four wheels', not extra['visible']
                   and extra['animated_wheels'] == 4 and extra['samples'] == 8, state)
        rejected(game, 'race_ghost.play', 'timing car must cross the start line', {})
        game.call('world.teleport', actor=actor, to=along(2.), dir=direction)
        replay(game, [{'ticks': 1, 'ms': 16}])
        state = game.call('race_ghost.status')
        game.check('an approach gate leaves both ghosts hidden', not state['visible'] and state['tick'] == 0
                   and not state['comparisons'][0]['visible'], state)
        game.call('world.teleport', actor=actor, to=along(5.), dir=direction)
        replay(game, [{'ticks': 1, 'ms': 16}])
        state = game.call('race_ghost.status')
        extra, = state['comparisons']
        game.check('both ghosts appear on the timing line at the start gate',
                   state['visible'] and state['tick'] == 0 and state['start_gate_s'] is not None
                   and extra['visible'] and extra['tick'] == 0 and extra['start_gate_s'] == state['start_gate_s']
                   and math.dist(state['position'], poses[0][:3]) < .001, state)
        replay(game, [{'ticks': 6, 'ms': 16}])
        state = game.call('race_ghost.status')
        game.check('comparison advances after the primary trace ends', state['finished']
                   and state['comparisons'][0]['tick'] >= 6, state)
    finally:
        game.call('race_ghost.stop')
        game.call('world.teleport', actor=actor, to=live['pos'], dir=forward)
        game.call('state.time', scale=clock)
