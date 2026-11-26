"""A blast above a charred skin bakes the street without keeping the body's pose."""

import struct


def read(g, address, fmt):
    data = g.call('mem.read', addr=hex(address), size=struct.calcsize(fmt))['hex']
    return struct.unpack(fmt, bytes.fromhex(data))[0]


def virtual(g, frame, slot, *args):
    entry = read(g, read(g, frame, '<I') + slot, '<I')
    reply = g.call('native.call', at=hex(entry), conv='stdcall', args=[frame, *args], ret='void')
    assert reply['stack']['ok'], reply


def test_raised_blast_scorch(g):
    mission_slot, create = ((0x65115C, 0x5ED920) if g.build == '1.0' else (0x63788C, 0x5B1CA0))
    x, y, z = -1950.254, 0, -11.688
    ground = g.call('world.ground', at=[x, y, z])['height']
    g.call('camera.set', eye=[x + 3, ground + 2.5, z + 4], at=[x, ground + .6, z], ms=20000)
    g.later('camera.release')
    model = g.call('prop.create', model='ohorelec01.i3d', at=[x, ground + .02, z])['prop']
    g.later('prop.remove', prop=model)
    g.sleep(250)

    mission = read(g, mission_slot, '<I')
    game = read(g, mission + 0x24, '<I')
    center = struct.pack('<3f', x, ground + .65, z)
    reply = g.call('native.call', at=hex(create), conv='thiscall',
                   args=[{'buf': len(center), 'hex': center.hex()}], ret='ptr', **{'this': hex(game)})
    assert reply['stack']['ok'], reply
    projector = int(reply['ret'], 16)
    assert projector and read(g, projector + 0x1D4, '<I') == 0x4A4F5250, reply
    g.later('native.call', at=hex(read(g, read(g, projector, '<I') + 0x24, '<I')),
            conv='stdcall', args=[projector, 0], ret='void')

    depth = read(g, projector + 0x98, '<f')
    fixed = read(g, projector + 0x210, '<I')
    g.check('the raised projector volume includes the road', 1.65 < depth < 1.9, depth)
    g.check('the scorch is visible and has locked geometry',
            fixed > 0 and read(g, projector + 0x1F8, '<I') == 3, fixed)

    # Re-bake the same brush through the native API with its stock receiver set.
    # Removing the animated receiver gives the correct reference for the same position and rotation.
    virtual(g, int(model, 16), 0x24, 0)
    try:
        virtual(g, projector, 0x90, 0, 0)
        static_only = read(g, projector + 0x210, '<I')
    finally:
        virtual(g, int(model, 16), 0x24, 1)
    virtual(g, projector, 0x90, 0, 0)
    unfiltered = read(g, projector + 0x210, '<I')
    g.check('the unfiltered projection actually captures character geometry', unfiltered > static_only,
            (unfiltered, static_only))
    g.check('the fixed projection keeps exactly the road geometry', fixed == static_only and static_only > 0,
            (fixed, static_only))
