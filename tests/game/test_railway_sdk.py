"""Exercise the shared railway operations from a Rust mod without physics."""
import math
import struct

from mml_game import Skip

START = 'city'


def test_native_carriage(g):
    kit = next((m for m in g.call('mods.list') if m['id'] == 'kit_rs'), None)
    if not kit:
        raise Skip('requires the Rust kit')
    if not kit['loaded']:
        g.call('mod.load', id='kit_rs')
        g.later('mod.unload', id='kit_rs')
    assert g.on_foot()
    g.sleep(2500)
    player = g.player()

    def u32(at):
        data = g.call('mem.read', addr=hex(at), size=4)['hex']
        return struct.unpack('<I', bytes.fromhex(data))[0]

    g.later('state.time', scale=1)
    g.call('state.time', scale=0)
    rails = g.call('world.near', type=8, radius=3000)['actors']
    train = next(r for r in rails if r['name'].lower().startswith('metro'))
    railway = int(train['actor'], 16)
    carriage = 1
    frame = u32(u32(railway + 0xC4))
    centre = g.call('frame', addr=hex(frame))['pos']
    params = dict(human=int(player['actor'], 16), railway=railway, carriage=carriage, world=centre)
    result = g.call('kit_rs.railway', **params, operation='query')
    g.check('the SDK resolves the trailing carriage and its own local floor',
            result['nearest'] == carriage and result['frame'] == frame and math.isfinite(result['speed']) and
            result['floor'] is not None and result['floor'][1] > .5, result)
    g.call('world.teleport', actor='player', to=[centre[0], centre[1] + result['floor'][0] + .05, centre[2]])
    result = g.call('kit_rs.railway', **params, operation='board')
    try:
        g.check('native boarding attaches Tommy to that exact carriage',
                result['changed'] and result['passenger'] == [railway, carriage] and
                (g.player().get('vehicle') or {}).get('actor') == train['actor'], result)
        g.call('state.time', scale=.35)
        g.sleep(300)
        g.call('state.time', scale=0)
        before = g.player()
    finally:
        result = g.call('kit_rs.railway', **params, operation='leave')
    after = g.player()
    g.check('native exit releases the passenger link and preserves world position',
            result['changed'] and result['passenger'] is None and after.get('vehicle') is None and
            math.dist(before['pos'], after['pos']) < .05, (before, after))
