"""Independent providers share a projectile without applying the same impact twice."""
from mml_game import Skip


def test_nearest_owner(g):
    mods = {m['id']: m for m in g.call('mods.list')}
    if 'kit' not in mods or 'kit_rs' not in mods:
        raise Skip('requires both SDK kits')
    for name in ('kit', 'kit_rs'):
        if not mods[name]['loaded']:
            g.call('mod.load', id=name)
            g.later('mod.unload', id=name)
    state = g.call('game')
    mission = int(state['mission'], 16)
    data = g.call('mem.read', addr=hex(mission + 0x24), size=4)['hex']
    engine = int.from_bytes(bytes.fromhex(data), 'little')
    shooter = int(state['player'], 16)
    position = g.player()['pos']
    site = '0x5A84A0' if g.build == '1.2' else '0x5E3DF0'

    def fire():
        result = g.call('native.call', at=site, conv='thiscall', this=engine, ret='uint',
                        args=[shooter, *({'float': v} for v in (position[0], position[1] + 45, position[2])),
                              {'float': 0}, {'float': 160}, {'float': 0}, {'float': 7.25}, 0, 0, 1])
        assert result['stack']['ok'], result
        g.sleep(250)

    g.call('kit.projectile', mode='arm')
    g.call('kit_rs.projectile', mode='arm')
    fire()
    g.check('only the nearer mod receives the projectile', g.call('kit_rs.projectile', mode='state') == 1 and
            g.call('kit.projectile', mode='state') == 0)
    g.call('kit_rs.projectile', mode='fault')
    fire()
    g.check('a faulted query leaves the other mod active', g.call('kit.projectile', mode='state') == 1 and
            not next(m for m in g.call('mods.list') if m['id'] == 'kit_rs')['loaded'])
    fire()
    g.check('the surviving provider continues on subsequent shots', g.call('kit.projectile', mode='state') == 2)
