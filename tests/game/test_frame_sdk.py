"""A shared frame has independent visibility in two views and the native draw."""
import time

from mml_game import Skip


def test_visibility(g):
    mod = next((m for m in g.call('mods.list') if m['id'] == 'kit_rs'), None)
    if mod is None:
        raise Skip('requires the Rust SDK kit')
    if not mod['loaded']:
        g.call('mod.load', id='kit_rs')

    def wait_for(expected):
        end = time.monotonic() + 12
        while time.monotonic() < end:
            state = g.call('kit_rs.frame_visibility', mode='state')
            if state == expected:
                return state
            g.sleep(100)
        return state

    try:
        model = g.call('human.skeleton', actor='player')
        neck = next(b for b in model['bones'] if b['name'].lower() == 'neck')
        g.call('kit_rs.frame_visibility', mode='start', frame=int(neck['frame'], 16))
        expected = [False, True, False, True]
        state = wait_for(expected)
        g.check('two scene views and main draw get independent overrides, then restore', state == expected, state)
        g.call('kit_rs.frame_visibility', mode='release')
        expected = [None, True, True, True]
        state = wait_for(expected)
        g.check('removing a view and releasing the main override restores native visibility', state == expected, state)
    finally:
        g.call('mod.unload', id='kit_rs')
        if mod['loaded']:
            g.call('mod.load', id='kit_rs')
