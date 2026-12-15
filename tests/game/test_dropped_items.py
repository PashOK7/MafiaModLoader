"""A native drop enters Jolt, meets a body and returns through Mafia's inventory."""

import math
import struct

from mml_game import dist


def fire_at(g, point, damage=42, direction=(0,-1,0), *, pellets=1, reach=160):
    state = g.call('game')
    blob = g.call('mem.read', addr=hex(int(state['mission'], 16) + 0x24), size=4)
    engine = struct.unpack('<I', bytes.fromhex(blob['hex']))[0]
    def bits(value):
        return struct.unpack('<I', struct.pack('<f', value))[0]
    start = [position - .35 * component for position, component in zip(point, direction)]
    g.call('native.call', at='0x5A84A0' if g.build == '1.2' else '0x5E3DF0', conv='thiscall',
           this=engine, ret='uint',
           args=[int(state['player'], 16), *map(bits, start),
                 *map(bits, [reach * component for component in direction]), bits(damage), 0, 0, pellets])


def test_corpse_and_grounded_weapon(g):
    probe = 'sdk_interop_probe'
    for mod in (probe, 'ragdoll'):
        if not next(m for m in g.call('mods.list') if m['id'] == mod)['loaded']:
            g.call('mod.load', id=mod)
            g.later('mod.unload', id=mod)
    if not g.check('the player can cross the test area on foot', g.on_foot()):
        return

    def wait_for(read, tries=30):
        for _ in range(tries):
            result = read()
            if result:
                return result
            g.sleep(120)
        return None

    x,y,z = g.pos('player')
    position = [x+3,y,z+1]
    def floor(p):
        ground = g.call('world.ground', at=[p[0],p[1]+.65,p[2]])
        assert ground['hit'], ground
        return ground['height']
    position[1] = floor(position)+.025
    cop = g.spawn_human('pol12', position)
    g.call('human.hit', actor=cop, type=0, damage=1000, dir=[0,0,0])

    def body():
        return next((r for r in g.call('ragdoll.state')['ragdolls'] if r['actor'] == cop), None)

    def settled_body():
        current=body()
        return current if current and current['age']>1.2 and current['sleeping'] else None

    resting = wait_for(settled_body, 90)
    if not g.check('the simulated officer reached rest', resting, body()):
        return
    centre = resting['pelvis']
    shapes = g.call('world.shapes', at=centre, radius=2, limit=200)['shapes']
    duplicates = [shape for shape in shapes if shape.get('actor','').lower() == cop.lower()]
    g.check('the corpse has no duplicate native moving sphere', not duplicates, duplicates)

    def drawn_pelvis():
        return next(b['world_pos'] for b in g.call('human.skeleton', actor=cop)['bones'] if b['name']=='pelvis')
    drawn = drawn_pelvis()
    # Apply the game's hit to the already sleeping body and observe solver and skin on the same updates.
    g.call('human.hit', actor=cop, type=0, damage=100, dir=[.9,.45,0], pos=resting['chest'])
    moved = False
    for _ in range(12):
        g.sleep(55)
        actual = body()['pelvis']
        visible = drawn_pelvis()
        if dist(actual,centre)>.025 and dist(visible,drawn)>.02:
            moved = True
            break
    g.check('a hit wakes the corpse and its rendered pelvis moves with the solver', moved,
            {'before':[centre,drawn], 'after':[actual,visible]})

    centre = body()['pelvis']
    approach = [centre[0]-1.15,centre[1],centre[2]]
    approach[1] = floor(approach)+.02
    g.tool('teleport', to=approach, dir=[1,0,0])
    g.tool('input', steps=[{'action':'Forwards','ms':1800}])
    end = g.pos('player')
    g.check('walking Tommy crosses the body without being stopped', end[0]>centre[0]+.22,
            {'start':approach, 'body': centre, 'finish':end})

    stock = {d['id'] for d in g.call('items.dropped')['items']}
    item = next(i for i in g.call('world.items', query='thompson')['items'] if i['kind']=='firearm')['id']
    g.call('world.give', actor='player', item=item, loaded=8, reserve=20)
    g.tool('script', code=f'human_throwitem 0, {item}', act={'0':'player'})

    def native_drop():
        return next((d for d in g.call('items.dropped')['items'] if d['id'] not in stock and d['item']==item),None)

    def physical():
        drop = native_drop()
        return next((r for r in g.call('ragdoll.dropped_items') if drop and r['id']==drop['id'] and r['body']),None)

    def sleeping():
        state = physical()
        return state and state['sleeping']

    def check_rest(when):
        if not g.check('the weapon falls asleep '+when, wait_for(sleeping,60), physical()):
            return False
        settled = native_drop()
        stable = True
        for _ in range(12):
            g.sleep(75)
            current = native_drop()
            stable &= current['pos']==settled['pos'] and current['rotation']==settled['rotation']
        g.check('the settled weapon stays still '+when, stable and sleeping(),
                {'initial':settled, 'final':current})
        return True

    if not g.check('a normal throw enters the shared model physics', wait_for(physical,45), native_drop()):
        return
    if not check_rest('after the throw'):
        return
    dropped = native_drop()
    sample = g.call(probe+'.mesh_sample', id=dropped['id'])
    low = sample['lowest']
    ground_y = floor(low)
    contact = physical()
    g.check('the lowest part of the weapon rests above the native floor', low[1]>=ground_y-.005,
            {'lowest':low,'floor_y':ground_y,'physics':contact})
    g.log(f"settled weapon clearance: visual {low[1] - ground_y:.4f} m, "
          f"solver {contact['solver_gap']} m")
    before = contact['shots']
    fire_at(g,sample['point'],direction=(.96,-.28,0))
    g.check('the shot wakes the sleeping weapon', not sleeping(), physical())
    travel = 0
    for _ in range(10):
        g.sleep(35)
        travel = max(travel,native_drop()['pos'][0]-dropped['pos'][0])
    g.check('an oblique shot moves the settled weapon in the direction of the impulse',
            physical()['shots']==before+1 and travel>.02,
            {'shots':physical()['shots']-before,'travel':travel,'point':sample['point']})
    if check_rest('after the shot'):
        after = g.call(probe+'.mesh_sample', id=dropped['id'])['lowest']
        clearance = after[1] - floor(after)
        g.check('the model clears the floor after the second landing', clearance>=-.005, clearance)

    def native_spheres():
        return [s for s in g.call('world.shapes', at=position, radius=4, limit=500)['shapes']
                if s.get('actor', '').lower() == cop.lower() and s['kind'] == 'moving sphere']

    if g.check('the officer returned to rest before unload', wait_for(settled_body, 90), body()):
        g.check('the native sphere stays suppressed until unload', not native_spheres())
        g.call('mod.unload', id='ragdoll')
        try:
            restored = native_spheres()
            g.check('unload restores exactly the dead actor sphere', len(restored) == 1, restored)
        finally:
            g.call('mod.load', id='ragdoll')


def test_native_mission_prop(g):
    mod = 'ragdoll'
    if not next(m for m in g.call('mods.list') if m['id'] == mod)['loaded']:
        g.call('mod.load', id=mod)
        g.later('mod.unload', id=mod)
    if not g.check('the mission prop test starts near a stationary player', g.on_foot()):
        return
    place = g.pos('player')
    place = [place[0]+2, place[1]+1.25, place[2]]
    frame = g.call('prop.create', model='2bbat1', at=place)['prop']
    g.later('prop.remove', prop=frame)
    name = g.call('frame', addr=frame)['name']
    locate = f'findframe 0, "{name}"'
    creation = g.tool('script', code=locate+'\ncreate_physicalobject 0, 1, 0, 6')

    def adopted():
        return next((p for p in g.call('ragdoll.model_physics')['props']
                     if p['prop'].lower() == frame.lower() and int(p['native_actor'], 16)), None)

    entry = None
    for _ in range(60):
        entry = adopted()
        if entry and entry['ready']:
            break
        g.sleep(40)
    if not g.check('a mission script sends its original actor to the rigid model provider',
                   entry and entry['ready'] and entry['faces'] > 0, str(creation)):
        g.tool('script', code=locate+'\ndestroy_physicalobject 0')
        return
    actor = entry['native_actor']
    g.check('the script actor stays registered in the mission',
            any(a['actor'].lower() == actor.lower() for a in g.call('actors')))
    g.sleep(500)
    at = g.call('frame', addr=frame)['pos']
    def vector(v):
        return {'buf': 12, 'hex': struct.pack('<3f', *v).hex()}
    result = g.call('native.call', at='0x460000' if g.build=='1.2' else '0x4C53F0', conv='thiscall',
                    this=actor, args=[vector([2,24,0]), vector(at)])
    # A resting prop can have a wall or a wheel alongside it. Lift away from the floor.
    lift = 0
    for _ in range(10):
        g.sleep(35)
        lift = max(lift, g.call('frame', addr=frame)['pos'][1]-at[1])
        if lift > .08:
            break
    g.check('the engine impulse reaches the provider and moves the original frame',
            result['stack']['ok'] and lift > .08, f'upward displacement {lift:.3f} m')
    g.tool('script', code=locate+'\ndestroy_physicalobject 0')
    for _ in range(20):
        if not adopted():
            break
        g.sleep(40)
    g.check('the mission can destroy its actor and release the provider body', not adopted())


def test_phone_booth_fragments(g):
    mod = 'ragdoll'
    probe = 'sdk_interop_probe'
    for required in (mod, probe):
        if not next(m for m in g.call('mods.list') if m['id'] == required)['loaded']:
            g.call('mod.load', id=required)
            g.later('mod.unload', id=required)
    if not g.check('Tommy can reach the Little Italy booth on foot', g.on_foot()):
        return
    g.sleep(650)  # let the native exit animation finish after the seat pointer clears

    x, y, z = booth = [-1958.33, -4.67, -20.15]
    floor = g.call('world.ground', at=[x + 2.5, y + 3, z])
    approach = [x + 2.5, floor['height'] + .02, z]
    g.tool('teleport', actor='player', to=approach, dir=[-1, 0, 0])
    # After the laboratory teleport the scenery cache is still centred on the start.
    # Let the regular scan settle before timing the native fracture handoff.
    g.sleep(4500)
    if not g.check('Tommy remains near the booth while its collision loads', dist(g.player()['pos'], approach) < 1):
        return
    expected = {'PHbox01', 'Object03', 'Object04', 'Object05', 'Object08'}

    def pieces():
        return {a['actor']: a['name'] for a in g.call('world.near', at=booth, radius=8)['actors']
                if a['type'] == 0x1A and a['name'] in expected}

    for dx, dz in [(-1, 0), (1, 0), (0, 1), (0, -1)]:
        hit = g.call('world.ray', **{'from': [x - 2*dx, y + 1.1, z - 2*dz],
                                    'to': [x + .2*dx, y + 1.1, z + .2*dz],
                                    'no_people': True, 'no_cars': True})
        if hit['hit']:
            fire_at(g, hit['pos'], direction=(dx, 0, dz), damage=350, reach=6)
            g.sleep(300)
        actors = pieces()
        if set(actors.values()) == expected:
            break
    if not g.check('the native fracture created all five fragments', set(actors.values()) == expected, actors):
        return

    def physical():
        return {p['native_actor']: p for p in g.call('ragdoll.model_physics')['props']
                if p['native_actor'] in actors and p['ready'] and p['faces'] > 0}

    under_booth = None
    for _ in range(120):
        bodies = physical()
        if bodies.keys() == actors.keys():
            if under_booth is None:
                under_booth = g.call('ragdoll.static_floor', at=[x, y + 2, z])
            if all(p['speed'] < .02 for p in bodies.values()):
                break
        g.sleep(55)
    if not g.check('Jolt adopted the original fracture actors with model-derived shapes',
                   bodies.keys() == actors.keys(), (bodies, actors)):
        return

    def native_boxes():
        return {shape.get('actor') for shape in g.call('world.shapes', at=booth, radius=8, limit=300)['shapes']}

    def shadow_modes():
        # LS3D SetShadowMode selects these two bits on the native visual in both builds.
        return {a: int.from_bytes(bytes.fromhex(g.call('mem.read',
                    addr=hex(int(p['prop'], 16) + 0x1D8), size=4)['hex']), 'little') & 0x600
                for a, p in bodies.items()}

    g.check('the fragments have no duplicate native collider', not actors.keys() & native_boxes())
    active_modes = shadow_modes()
    g.check('physical fragments do not receive the native projected shadows', not any(active_modes.values()),
            active_modes)

    g.check('the original fixed booth collider is gone when the moving models enter the solver',
            under_booth and under_booth['native'] is not None and under_booth['solver'] is not None and
            abs(under_booth['native'] - under_booth['solver']) < .005, under_booth)

    clearances = {}
    for actor, prop in bodies.items():
        low = g.call(probe+'.mesh_sample', frame=prop['prop'])['lowest']
        ground = g.call('ragdoll.static_floor', at=[low[0], low[1] + .4, low[2]])
        if ground['native'] is not None and ground['solver'] is not None and ground['solver_normal_y'] > .5:
            if abs(ground['native'] - ground['solver']) < .005:
                clearances[actors[actor]] = low[1] - ground['native']
    g.check('resting visual surfaces clear the sampled street within the solver tolerance',
            len(clearances) >= 3 and min(clearances.values()) >= -.003, clearances)

    roof = next(actor for actor, name in actors.items() if name == 'Object08')
    frame = bodies[roof]['prop']
    hit_roof = False
    for direction in [(.8660254, -.5, 0), (-.8660254, -.5, 0), (0, -.5, .8660254)]:
        before = physical()[roof]['shots']
        mesh = g.call(probe+'.mesh_sample', frame=frame)
        fire_at(g, mesh['point'], direction=direction, damage=40, reach=2)
        g.sleep(100)
        impact = physical()[roof]
        if impact['shots'] == before + 1 and abs(impact['shot_impulse'] - 20) < .02:
            hit_roof = True
            break
    g.check('a native bullet hits the rendered roof and applies the native impulse', hit_roof, impact)

    g.call('mod.unload', id=mod)
    try:
        g.check('withdrawing the provider restores the same five native colliders', actors.keys() <= native_boxes())
        modes = shadow_modes()
        g.check('withdrawing the provider restores the original receiving modes', all(m == 0x200 for m in modes.values()),
                modes)
    finally:
        g.call('mod.load', id=mod)


def test_native_drop_lifecycle(g):
    probe = 'sdk_interop_probe'
    for mod in (probe, 'ragdoll'):
        loaded = next(m for m in g.call('mods.list') if m['id'] == mod)['loaded']
        if not loaded:
            g.call('mod.load', id=mod)
            g.later('mod.unload', id=mod)
    if not g.check('player can test pickup on foot', g.on_foot()):
        return

    def drops():
        return g.call('items.dropped')['items']

    def drive(item, op, **args):
        return g.call(probe + '.dropped_item', id=item['id'], op=op, **args)['ok']

    def wait_for(query, attempts=25):
        for _ in range(attempts):
            result = query()
            if result:
                return result
            g.sleep(120)
        return None

    x, y, z = g.player()['pos']
    actor = g.spawn_human('Paulie', [x + 1.8, y, z + 2.5])
    g.call('ragdoll.start', actor=actor)

    def chest():
        return next(body['chest'] for body in g.call('ragdoll.state')['ragdolls'] if body['actor'] == actor)

    def body_ready():
        x, y, z = chest()
        return g.call(probe + '.grip', actor=actor, op=1,
                      **{'from': [x, y + .7, z], 'to': [x, y - .25, z]})['ok']

    if not g.check('Jolt body in the test area is ready', wait_for(body_ready, 45)):
        return
    body = next(body for body in g.call('ragdoll.state')['ragdolls'] if body['actor'] == actor)
    g.check('the skeletal path derives its segments from the character model', body['model_geometry'], body)
    thrower = g.spawn_human('Paulie', [x + 2.6, y, z + 1.0])
    item = next(i for i in g.call('world.items', query='colt')['items'] if i['kind'] == 'firearm')['id']
    stock = {d['id'] for d in drops()}
    g.call('world.give', actor=thrower, item=item, loaded=3, reserve=7)
    g.tool('script', code=f'human_throwitem 0, {item}', act={'0': thrower})

    def current():
        return next((d for d in drops() if d['id'] not in stock and d['item'] == item), None)

    drop = wait_for(current)
    if not g.check('native drop retains the exact inventory ammunition',
                   drop and (drop['loaded'], drop['reserve']) == (3, 7), drop):
        return

    def physical():
        return next((d for d in g.call('ragdoll.dropped_items') if d['id'] == drop['id'] and d['body']), None)

    if not g.check('the same native drop acquired a Jolt body', wait_for(physical), current()):
        return
    shape = g.call(probe + '.mesh_sample', id=drop['id'])
    g.check('the rigid pickup uses the visible geometry', shape['ok'] and physical()['faces'] > 12, shape)
    g.check('native airborne-to-pickup transition kept its identity',
            current()['id'] == drop['id'] and current()['phase'] == 2, current())
    # Aim at a reproducible chest pose. While falling it can move over half
    # a metre between the pose request and the released item's arrival.
    def settled_target():
        return next((r for r in g.call('ragdoll.state')['ragdolls']
                     if r['actor'] == actor and r['sleeping']), None)

    if not g.check('the drop target has settled', wait_for(settled_target, 90)):
        return
    cx, cy, cz = chest()
    above = [cx, cy + .45, cz]
    if not g.check('controller can hold and align the same item', drive(drop, 'grab') and
                   drive(drop, 'pose', pos=above) and current()['held'] and dist(current()['pos'], above) < .02):
        return
    g.sleep(150)
    g.check('the simulation keeps the held item at the controller pose', dist(current()['pos'], above) < .02)
    contacts_before = physical()['ragdoll_contacts']
    g.check('the controller can release the item with velocity', drive(drop, 'release', velocity=[0, -1.2, 0]))

    def contact():
        state = physical()
        return state if state and state['ragdoll_contacts'] > contacts_before else None

    touched = wait_for(contact)
    g.check('the loose item makes a real Jolt contact with the ragdoll', touched, physical())
    position = [x + 5, y + 1.7, z + 6]
    drive(drop, 'grab')
    drive(drop, 'pose', pos=position)
    g.sleep(150)

    shot_at = g.call(probe + '.mesh_sample', id=drop['id'])
    before_shot = current()
    shots = physical()['shots']
    drive(drop, 'release')
    if shot_at['ok']:
        fire_at(g, shot_at['point'])
        g.sleep(360)
    after_shot = current()
    motion = dist(after_shot['pos'], before_shot['pos'])
    rotation = abs(sum(a*b for a,b in zip(after_shot['rotation'], before_shot['rotation'])))
    g.check('a native shot on a visible face reacts once and moves the weapon',
            physical()['shots'] == shots + 1 and (motion > .02 or rotation < .99),
            {'shots': physical()['shots'] - shots, 'motion': motion, 'target': shot_at,
             'native_trace': g.call('ragdoll.model_physics')})

    prop = g.call('prop.create', model='2bbat1', at=[x + 5.5, y + 2.7, z + 6])['prop']
    physical_prop = g.call('prop.physics', prop=prop, mass=2)
    g.check('an arbitrary SDK prop uses the same rigid model provider',
            physical_prop['physics'].get('backend') == 'model', physical_prop)
    def ready_prop():
        return next((p for p in g.call('ragdoll.model_physics')['props'] if p['prop'] == prop and p['ready']), None)
    g.check('the model prop has a collision body before the shove', wait_for(ready_prop, 45),
            g.call('ragdoll.model_physics'))
    prop_before = next(p['pos'] for p in g.call('props.list')['props'] if p['prop'] == prop)
    g.call('prop.push', prop=prop, impulse=[4, 3.5, 0])
    g.sleep(200)
    prop_after = next(p['pos'] for p in g.call('props.list')['props'] if p['prop'] == prop)
    g.check('the generic body receives an SDK shove', prop_after[0] - prop_before[0] > .04,
            (prop_before, prop_after, ready_prop()))
    g.call('prop.remove', prop=prop)
    g.check('client unload clears its hold', drive(drop, 'grab'))
    g.call('mod.reload', id=probe)
    g.check('a new client can grab the same item after reload', not current()['held'] and drive(drop, 'grab'))

    px, py, pz = g.player()['pos']
    g.call('world.teleport', actor='player', to=[px + 5, py, pz + 6], dir=[0, 0, 1])
    g.sleep(180)
    px, py, pz = g.player()['pos']
    facing = g.player()['facing']
    position = [px + facing[0] * .55, py + .45, pz + facing[2] * .55]
    orientation = [math.cos(.25), 0, math.sin(.25), 0]
    g.check('world-space transform applies to the actual pickup',
            drive(drop, 'pose', pos=position, rotation=orientation) and dist(current()['pos'], position) < .02)
    before = current()
    g.tool('restore', save='sdk_dropped_item')
    g.tool('input', steps=[{'action': 'Action', 'ms': 80}, {'wait_ms': 200}])
    native_inventory = g.call('human.items', actor='player')['items']
    g.check('the original Action pickup collects the moved item',
            not current() and any(entry['id'] == item and (entry['loaded'], entry['reserve']) == (3, 7)
                                  for entry in native_inventory), native_inventory)
    g.tool('restore', load='sdk_dropped_item')
    restored = wait_for(lambda: next((d for d in drops() if d['item'] == item and d['phase'] == 3), None))
    if not g.check('native save restores identity, ammo and world pose',
                   restored and restored['id'] != before['id'] and not restored['held'] and
                   (restored['loaded'], restored['reserve']) == (3, 7) and dist(restored['pos'], before['pos']) < .06 and
                   abs(sum(a * b for a, b in zip(restored['rotation'], before['rotation']))) > .99, restored):
        return
    g.check('stale handle after restore cannot collect anything', not drive(before, 'pickup'))
    g.check('controller can collect the restored item exactly once',
            drive(restored, 'pickup') and not drive(restored, 'pickup'))
    inventory = g.call('human.items', actor='player')['items']
    g.check('native player inventory receives the original ammo',
            any(entry['id'] == item and (entry['loaded'], entry['reserve']) == (3, 7)
                for entry in inventory), inventory)
