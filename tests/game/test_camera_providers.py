"""Two live SDK owners arbitrate the camera, and only the applied owner captures actions."""

import time
from uuid import uuid4

from mml_game import Skip


def wait_for(read, predicate):
    end = time.monotonic() + 6
    while time.monotonic() < end:
        value = read()
        if predicate(value):
            return value
        time.sleep(.03)
    raise AssertionError(value)


def test_priority_and_scoped_input(g):
    for mod in ('kit', 'kit_rs'):
        if not any(m['id'] == mod and m['loaded'] for m in g.call('mods.list')):
            g.call('mod.load', id=mod)

    def selected(name, y=None):
        return wait_for(lambda: g.call('camera.state'), lambda state:
                        state['active_provider'] == name and
                        (y is None or abs(state.get('frame_camera', {}).get('eye', [0, -1000])[1] - y) < .1))

    def input_is_captured(expected):
        g.call('input.seq', steps=[{'action': 'Aim X', 'ms': 1000, 'value': .08}])
        try:
            sample = wait_for(lambda: g.call('kit.camera_provider'), lambda s: abs(s['sdk']) > .02)
            g.check(f'native Aim X captured={expected} and SDK retains the sample',
                    (abs(sample['native']) < .001) if expected else (abs(sample['native']) > .02), sample)
        finally:
            g.call('input.release')

    def high(mode, priority=20):
        assert g.call('kit_rs.camera_provider', mode=mode, priority=priority)

    try:
        assert g.call('kit.camera_provider', mode='legacy')['ok']
        selected('none', 12)
        g.check('legacy override remains available', g.call('camera.state')['override'] == 'kit')
        input_is_captured(False)
        assert g.call('kit.camera_provider', mode='on')['ok']
        selected('kit', 12)
        input_is_captured(True)
        high('on')
        state = selected('kit_rs', 18)
        g.check('both providers are registered in priority order',
                [p['mod'] for p in state['providers']][:2] == ['kit_rs', 'kit'], state)

        # The raw sample survives even when two independent capture requests overlap.
        g.call('input.capture', action='Aim X', on=True)
        input_is_captured(True)
        g.call('input.capture', action='Aim X', on=False)
        g.call('camera.set', eye=state['frame_camera']['eye'], dir=state['frame_camera']['fwd'], ms=12000)
        selected('none', 18)
        input_is_captured(False)
        g.call('camera.release')
        selected('kit_rs', 18)
        input_is_captured(True)

        high('on', priority=10)
        selected('kit_rs', 18)
        high('on', priority=5)
        selected('kit', 12)
        for mode in ('decline', 'invalid'):
            high(mode)
            selected('kit', 12)
        high('on')
        selected('kit_rs', 18)
        high('off')
        selected('kit', 12)
        g.check('released provider and its captures are removed',
                not any(c['by'] == 'kit_rs' for c in g.call('input.state')['captures']))
        high('on')
        selected('kit_rs', 18)
        g.call('mod.unload', id='kit_rs')
        selected('kit', 12)
        g.check('unloaded provider and its captures are removed',
                not any(c['by'] == 'kit_rs' for c in g.call('input.state')['captures']))

        g.call('mod.load', id='kit_rs')
        high('fault')
        wait_for(lambda: g.call('mods.list'), lambda mods:
                 any(m['id'] == 'kit_rs' and not m['loaded'] for m in mods))
        selected('kit', 12)
        g.check('faulted provider and its captures are removed',
                not any(c['by'] == 'kit_rs' for c in g.call('input.state')['captures']))
        assert g.call('kit.camera_provider', mode='off')['ok']
        selected('none')
        input_is_captured(False)
        g.check('all providers released', not g.call('camera.state')['providers'])
    finally:
        g.call('camera.release')
        g.call('input.capture', action='Aim X', on=False)
        g.call('kit.camera_provider', mode='off')
        if any(m['id'] == 'kit_rs' and m['loaded'] for m in g.call('mods.list')):
            g.call('kit_rs.camera_provider', mode='off')
        else:
            g.call('mod.load', id='kit_rs')


def test_ragdoll_camera_interop(g):
    ragdoll = next((m for m in g.call('mods.list') if m['id'] == 'ragdoll'), None)
    if ragdoll is None:
        raise Skip('ragdoll compatibility fixture is missing')
    if not ragdoll['loaded']:
        g.call('mod.load', id='ragdoll')
        g.later('mod.unload', id='ragdoll')
    assert g.on_foot(), 'Tommy did not exit the starting car'
    name = 'camera_sdk_' + uuid4().hex[:10]
    g.tool('restore', save=name)
    try:
        previous = g.call('ragdoll.camera')['frames']
        g.call('ragdoll.start', actor=g.player()['actor'])
        sample = wait_for(lambda: g.call('ragdoll.camera'),
                          lambda camera: camera['overriding'] and camera['frames'] > previous)
        api = sample.get('api', 'legacy')
        provider = 'ragdoll' if api == 'provider' else 'none'
        frame = wait_for(lambda: g.call('camera.state'), lambda state: state['override'] == 'ragdoll')
        g.check('the installed ragdoll draws through its reported camera API',
                api in ('legacy', 'provider') and frame['active_provider'] == provider, (frame, sample))
        g.tool('restore', load=name)
        g.check('loading a save releases the camera and the physical body',
                not g.call('ragdoll.camera')['overriding'] and not g.call('ragdoll.state')['ragdolls'])
    finally:
        g.tool('restore', delete=name)
