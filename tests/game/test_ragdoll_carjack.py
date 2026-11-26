"""Use the player's normal Action binding to remove a dead driver and take the seat."""
import math
import time

from mml_game import Skip


def test_dead_driver(g):
    check_carjack(g)


def test_bolt_thrower(g):
    check_carjack(g, 'Bolt-Thrower')


def test_passenger_menu(g):
    mod = next((m for m in g.call('mods.list') if m['id'] == 'ragdoll'), None)
    if not mod:
        raise Skip('ragdoll port is not installed')
    if not mod['loaded']:
        g.call('mod.load', id='ragdoll')
        g.later('mod.unload', id='ragdoll')
    assert g.on_foot()
    car = g.tool('spawn', car='Falconer Gangster', at='player', ahead=12)['actor']
    g.call('world.seat', actor='player', car=car, seat=1)
    g.sleep(1200)
    assert g.on_foot()
    g.sleep(650)
    at, facing = (g.player()[key] for key in ('pos', 'facing'))
    driver = g.spawn_human('civil15', [at[0], at[1], at[2] + 5])
    g.call('world.seat', actor=driver, car=car, seat=0)
    g.sleep(1250)
    assert g.call('human.anim_state', actor=driver)['state'] == 9
    g.call('human.hit', actor=driver, type=0, damage=1000, dir=[0, 0, 0])
    g.call('world.teleport', actor='player', to=at, dir=facing)
    g.sleep(500)
    # Keep the native Action menu open even when only one car seat is available.
    point = g.call('use.add', at=at, radius=2, label='Nearby use-point')
    try:
        g.tool('input', steps=[{'action': 'Action', 'ms': 120}])
        g.sleep(200)
        menu = g.call('menu.state')['menus']
        choices = [c['text'] for m in menu if m['name'] in ('itempickup', 'actionmenu')
                   for c in m['controls'] if c.get('text') and not c.get('hidden', False)]
        passenger = 'Monte devant' if g.build == '1.0' else 'Get in the front'
        driver = 'Mets-toi au volant' if g.build == '1.0' else 'Get in the car as the driver'
        g.check('the passenger door offers the passenger seat and keeps other actions',
                any(passenger in text for text in choices) and any('Nearby use-point' in text for text in choices),
                choices)
        g.check('the passenger door hides the occupied driver seat', all(driver not in text for text in choices), choices)
    finally:
        g.tool('input', steps=[{'key': 'Esc', 'ms': 100}])
        g.call('interact.remove', id=point['id'])
        g.made.insert(0, car)


def check_carjack(g, model=None):
    mod = next((m for m in g.call('mods.list') if m['id'] == 'ragdoll'), None)
    if not mod:
        raise Skip('ragdoll port is not installed')
    if not mod['loaded']:
        g.call('mod.load', id='ragdoll')
        g.later('mod.unload', id='ragdoll')
    g.sleep(1800)
    vehicle = g.player().get('vehicle')
    if model and vehicle:
        assert g.on_foot()
        g.sleep(1500)
    if vehicle and not model:
        car = vehicle['actor']
    else:
        car = g.tool('spawn', car=model or 'Bolt-Thrower', at='player', ahead=12)['actor']
        g.call('world.seat', actor='player', car=car, seat=0)
        g.sleep(1800)
    try:
        pull_and_drive(g, car)
    finally:
        if model or not vehicle:
            # Never delete a native car while the player still owns a seat in it.
            if (g.player().get('vehicle') or {}).get('actor') != car or g.on_foot():
                g.made.insert(0, car)


def pull_and_drive(g, car):
    assert g.on_foot()
    g.sleep(2600)
    door = g.player()['pos']
    driver = g.spawn_human('civil15', [door[0] + 3, door[1] + .1, door[2]])
    g.call('world.seat', actor=driver, car=car, seat=0)
    g.sleep(1250)
    assert g.call('human.anim_state', actor=driver)['state'] == 9

    def corpse():
        return next((b for b in g.call('ragdoll.state')['ragdolls'] if b['actor'] == driver), None)

    g.call('human.hit', actor=driver, type=0, damage=1000, dir=[0, 0, 0])
    g.sleep(800)
    seat = corpse()['pelvis']
    centre = g.pos(car)
    g.call('world.teleport', actor='player', to=door, dir=[centre[0]-door[0], 0, centre[2]-door[2]])
    g.sleep(350)
    g.check('approaching the door leaves the corpse seated', math.dist(corpse()['pelvis'], seat) < .35)
    # Slow the simulation during sampling so both labs can observe the reach over the bridge.
    speed = g.call('state.time')['scale']
    g.call('state.time', scale=.4)
    try:
        observe_driver_pull(g, driver, seat, corpse)
    finally:
        g.call('state.time', scale=speed)
    enter_and_drive(g, car, centre, door, seat, corpse)


def observe_driver_pull(g, driver, seat, corpse):
    g.tool('input', steps=[{'action': 'Action', 'ms': 100}])
    anim = g.call('human.anim_state', actor=driver)
    g.check('Action starts the native dead-occupant track', 312 <= anim['playing'] <= 315, anim)
    # Use the puller's animation clock, not wall time: the dead occupant's track ends first.
    start_age = corpse()['age']
    path = []
    grip = []
    deadline = time.monotonic() + 18
    while time.monotonic() < deadline:
        clip = g.call('human.anim_state', actor='player')
        if clip['playing'] not in (306, 307):
            break
        body = corpse()
        assert body and body['age'] >= start_age, 'driver lost his physical body mid-pull'
        ms = clip['time_ms']
        path.append((ms, math.dist(body['pelvis'], seat)))
        if body['grip_distance'] >= 0:
            grip.append((ms, body['grip_distance']))
        time.sleep(.04)
    first = [d for ms, d in path if ms < 900]
    middle = [d for ms, d in path if 1350 < ms < 2400]
    # Allow the initial take-up of slack between the hands and the slumped driver's coat.
    held = [d for ms, d in grip if ms >= grip[0][0] + 220]
    g.check('hands hold the same torso point through the pull',
            len(held) > 3 and max(held) < .04 and grip[-1][0] - grip[0][0] > 650, grip)
    if held:
        g.log('maximum hand-to-coat distance after take-up: %.3f m' % max(held))
    g.check('body stays seated while Tommy reaches in', first and max(first) < .25, first)
    g.check('pelvis passes through the doorway gradually during the pull',
            any(.25 < d < 1.0 for d in middle) and len(middle) > 2, middle)


def enter_and_drive(g, car, centre, door, seat, corpse):
    g.sleep(1200)
    body = corpse()
    assert body['grip_distance'] < 0, 'grip still active after the carjack'
    street = body['pelvis']
    # A scripted exit position is where Tommy stands, not the outer edge of the car.
    # Cast from above the pelvis to the ground. A body still in the cabin or over the
    # running board has the car under the ray, even when the driver's door is open.
    def at_street(pos):
        x, y, z = pos
        ground = g.call('world.ground', at=pos)['height']
        hit = g.call('world.ray', **{'from': [x, y + 3, z], 'to': [x, ground - .25, z],
                                    'no_people': True, 'ignore': ''})
        return hit.get('hit') and hit.get('actor') != car and -.05 <= y - ground <= .4

    deadline = time.monotonic() + 3
    while not at_street(street) and time.monotonic() < deadline:
        time.sleep(.1)
        street = corpse()['pelvis']
    outward = sum((street[i] - seat[i]) * (door[i] - seat[i]) for i in (0, 2))
    g.check('body lands on the street at the driver door', at_street(street) and outward > 0,
            (street, seat, door))
    # Some vehicles require a second Action to enter after the native pull finishes.
    if not g.player().get('vehicle'):
        g.sleep(1200)
        g.call('world.teleport', actor='player', to=door, dir=[centre[0]-door[0], 0, centre[2]-door[2]])
        g.sleep(350)
        g.tool('input', steps=[{'action': 'Action', 'ms': 100}])
        # The corpse can also be searched. Select the native vehicle action, then the
        # driver's seat if the game offers the front passenger seat as a second choice.
        for _ in range(2):
            g.sleep(300)
            if not any(m['name'] in ('itempickup', 'actionmenu') for m in g.call('menu.state')['menus']):
                break
            g.tool('input', steps=[{'key': '1', 'ms': 140}])
        g.sleep(4000)
    rider = g.player()
    seat_index = g.call('mem.read', addr=hex(int(rider['actor'], 16) + 0xAC), size=4)['hex']
    g.check('Tommy takes the driver seat', (rider.get('vehicle') or {}).get('actor') == car
            and seat_index == '00000000', (rider, seat_index))
    g.call('world.teleport', actor=car, to=[centre[0], centre[1]+.15, centre[2]+8])
    g.sleep(750)
    after = corpse()['pelvis']
    g.check('the former driver stays in the street when the car moves', math.dist(after, street) < .6, after)
