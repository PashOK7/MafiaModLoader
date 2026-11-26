"""An SDK filter can block native entry without leaving a reservation or disabling another owner."""

import time

from mml_game import Skip


def test_filter_release(g):
    mods = {m['id']: m for m in g.call('mods.list')}
    if 'kit_rs' not in mods or 'ragdoll' not in mods:
        raise Skip('requires the Rust kit and ragdoll')
    for mod in ('ragdoll', 'kit_rs'):
        if not mods[mod]['loaded']:
            g.call('mod.load', id=mod)
            g.later('mod.unload', id=mod)
    vehicle = g.player().get('vehicle')
    assert vehicle and g.on_foot(), 'expected an exit from the freeride car'
    car = vehicle['actor']
    g.sleep(1500)
    door = g.player()['pos']
    centre = g.pos(car)
    g.call('world.teleport', actor='player', to=door, dir=[centre[0]-door[0], 0, centre[2]-door[2]])
    g.sleep(200)
    g.call('kit_rs.car_interaction', mode='veto')
    g.tool('input', steps=[{'action': 'Action', 'ms': 100}])
    g.sleep(350)
    phases = g.call('kit_rs.car_interaction', mode='state')
    g.check('the second owner receives the resolved car and blocks entry', phases[2] > 0 and not g.player()['vehicle'], phases)
    g.call('mod.unload', id='kit_rs')
    g.tool('input', steps=[{'action': 'Action', 'ms': 100}])
    deadline = time.monotonic() + 9
    vehicle = None
    while time.monotonic() < deadline:
        vehicle = g.player().get('vehicle')
        if vehicle:
            break
        time.sleep(.08)
    g.check('unloading the filter restores native entry', vehicle and vehicle['actor'] == car, vehicle)
    g.check('unloading the filter keeps the other owner alive',
            any(m['id'] == 'ragdoll' and m['loaded'] for m in g.call('mods.list')))
    if mods['kit_rs']['loaded']:
        g.call('mod.load', id='kit_rs')
