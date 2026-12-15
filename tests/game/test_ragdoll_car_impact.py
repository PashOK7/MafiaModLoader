"""A native car hit supplies no canned velocity and uses its real collider."""
import math
import re
import time


def test_car_hit_uses_collision_only(g):
    loaded = {m['id'] for m in g.call('mods.list') if m['loaded']}
    for mod in ('ragdoll', 'kit'):
        if mod not in loaded:
            g.call('mod.load', id=mod)
            g.later('mod.unload', id=mod)
    player = g.pos('player')
    actor = g.spawn_human('civil15', [player[0]+7, player[1]+.1, player[2]+5])
    g.call('human.anim', actor=actor, play='stand')
    g.sleep(250)
    detached = g.call('kit.detached_player_car', target=actor)
    g.check('occupied vehicle remains discoverable outside the general lists', detached['listed'] == 1, detached)
    g.check('native contact accepts the occupied vehicle outside the lists', detached['contact'], detached)
    bodies = g.call('ragdoll.state')['ragdolls']
    body = next((b for b in bodies if b['actor'] == actor), {})
    g.check('native vehicle hit creates a physical vehicle-impact body', body.get('vehicle_impact'), body)
    g.check('remote car contact never supplies the old launch velocity', body.get('fastest_part', 100) < 5, body)
    car = g.call('ragdoll.vehicle')
    g.check('striking vehicle has its actual physical shape', 'has no body' not in str(car) and 'car' in str(car), car)


def test_hidden_truck_physically_hits_body(g):
    mods = g.call('mods.list')
    if any(m['id'] == 'ragdoll' and m['loaded'] for m in mods):
        g.call('mod.unload', id='ragdoll')
    previous_car = g.player()['vehicle']['actor']
    # Finish the native exit before assigning a different driver's seat.
    assert g.on_foot(), 'Tommy did not leave the starting car'
    ground = g.call('world.ground', at=[-1981, 0, 75])['height']
    car = g.call('world.spawn', car=61, at=[-1981, ground+.1, 75], dir=[0,0,1])['actor']
    g.made.append(car)
    g.call('world.seat', actor='player', car=car, seat=0)
    g.later('world.seat', actor='player', car=previous_car, seat=0)
    g.call('camera.game', mode=12)
    g.later('camera.game', mode=7)
    g.sleep(150)
    hidden = g.call('actor.meshes', actor=car)
    physical = g.call('actor.meshes', actor=car, hidden_root=True)
    g.check('bumper camera hides the root but keeps actual truck geometry',
            hidden['pieces'] == 0 and physical['triangles'] > 1000, physical['triangles'])
    g.call('mod.load', id='ragdoll')
    g.later('mod.unload', id='ragdoll')
    actor = g.spawn_human('civil15', [-1981, ground+.02, 82])
    g.call('ragdoll.start', actor=actor)
    g.call('human.hit', actor=actor, type=0, dir=[0,0,0], damage=1000)
    g.sleep(2500)
    for _ in range(13):
        body = next(b for b in g.call('ragdoll.state')['ragdolls'] if b['actor'] == actor)
        if body['fastest_part'] < 1 and 'static world' in g.call('ragdoll.inspect', actor=actor):
            break
        g.sleep(250)
    else:
        raise AssertionError(f'the start body did not settle: {body}')
    g.log(f"truck target settled at {body['age']:.3f}s")
    assert (g.player().get('vehicle') or {}).get('actor') == car, 'Tommy left the truck before the approach'
    x, _, z = body['chest']
    approach = [x, 0, z - 5]
    approach[1] = g.call('world.ground', at=approach)['height'] + .1
    g.tool('teleport', actor=car, to=approach, dir=[0, 0, 1])
    g.sleep(150)
    assert (g.player().get('vehicle') or {}).get('actor') == car, 'Tommy left the truck during positioning'
    seq = g.latest()
    contacts = set()
    distance = fastest = travel = 0
    # The overlap diagnostic samples the current pose. Slow the simulation so a short impact
    # cannot fit between the diagnostic calls, and use travel to bound the observation window.
    g.call('state.time', scale=.5)
    try:
        start = g.call('vehicle.body', car=car)['pos']
        g.call('vehicle.move', car=car, velocity=[0, 0, 9], ms=5000)
        deadline = time.monotonic() + 4.5
        while time.monotonic() < deadline and travel < 8:
            report = g.call('ragdoll.inspect', actor=actor)
            contacts.update(int(part) for ptr, part in
                            re.findall(r'\bcar (?:0x)?([0-9a-f]+) part (-?[0-9]+)\b', str(report), re.I)
                            if int(ptr, 16) == int(car, 16))
            current = next(b for b in g.call('ragdoll.state')['ragdolls'] if b['actor'] == actor)
            distance = max(distance, *(math.dist(current[part], body[part]) for part in ('pelvis', 'chest', 'head')))
            fastest = max(fastest, current['fastest_part'])
            travel = math.dist(g.call('vehicle.body', car=car)['pos'], start)
            if contacts and distance > .25 and fastest > 2:
                break
    finally:
        g.call('vehicle.move', car=car, ms=0)
        g.call('state.time', scale=1)
    hits = g.call('events.since', seq=seq, types='HUMAN_HIT')['events']
    native_hit = any(hit.get('actor') == actor and hit['data'].get('hit_type') == 8 for hit in hits)
    result = {'distance': distance, 'speed': fastest, 'travel': travel,
              'contact_parts': sorted(contacts), 'native_hit': native_hit}
    g.check('true truck/body contacts supply the physical impact', bool(contacts), result)
    g.check('the mesh collision moves the body without a native living-hit event',
            distance > .25 and fastest > 2 and not native_hit, result)
