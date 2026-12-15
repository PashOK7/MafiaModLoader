"""Mafia's reload and ejection callbacks feed the shared model physics provider."""

from math import hypot, sqrt
from struct import pack
from time import monotonic

from mml_game import dist
from test_dropped_items import fire_at


def test_reload_and_contact(g, *, verify_retention=False):
    for mod in ('ragdoll', 'sdk_interop_probe'):
        if not next(m for m in g.call('mods.list') if m['id'] == mod)['loaded']:
            g.call('mod.load', id=mod)
            g.later('mod.unload', id=mod)
    if not g.check('the player can leave the car', g.on_foot()):
        return

    def bodies():
        return [p for p in g.call('ragdoll.model_physics')['props'] if p['debris'] and p['ready']]

    def casings():
        return [p for p in g.call('props.list')['props'] if p.get('debris', {}).get('kind') == 'cartridge']

    def read(address, count=1, kind='u32'):
        return g.call('mem.read', addr=hex(address), size=count * 4, **{'as': kind})['value']

    # C_game::NewCartidge has separate rings for brass and shotgun casings on both builds.
    engine, = read(int(g.call('game')['mission'], 16) + 0x24)
    brass = engine + 0x3A8, 100
    shotgun = engine + 0x53C, 30

    def cursor(pool):
        base, length = pool
        return read(base + 4 * length)[0]

    def native_frame(pool, slot):
        actor, = read(pool[0] + 4 * slot)
        return read(actor + 0x68)[0]

    def visible(frame):
        return bool(read(frame + 0xAC)[0] & 1)

    def check_handoff(label, model, pool, start):
        stop = cursor(pool)
        count = (stop - start) % pool[1]
        flags = [visible(native_frame(pool, (start + n) % pool[1])) for n in range(count)]
        physical = sum(p['model'] == model and p['on'] for p in casings())
        g.check(f'{label} leaves one visible casing per ejection', count == physical and count > 0 and not any(flags),
                {'native_visible': flags, 'physical': physical})
        return stop

    def wait_for(read, tries=45, interval=180):
        for _ in range(tries):
            result = read()
            if result:
                return result
            g.sleep(interval)
        return None

    def clips(faces):
        return [p for p in bodies() if p['faces'] == faces and p['native_actor'] != '0x00000000']

    g.sleep(650)  # let the native exit animation finish after the seat pointer clears
    g.call('human.ammo', actor='player', slot=0, loaded=25, reserve=100)
    g.tool('input', steps=[{'action': 'Reload', 'ms': 100}])
    drums = wait_for(lambda: clips(48))
    g.check('the Thompson animation drops one native 48-face drum', drums and len(drums) == 1,
            (drums, g.call('human.items', actor='player')['items'][0]))

    player = g.player()
    x, y, z = player['pos']
    shooter = g.spawn_human('pol12', [x + 5, y, z])
    g.call('human.invulnerable', actor='player', on=True)
    g.later('human.invulnerable', actor='player', on=False)
    g.call('world.give', actor=shooter, item=9, loaded=2, reserve=14)
    brass_start = cursor(brass)
    g.call('human.attack', actor=shooter, target='player')

    def sounded_case():
        return next((p for p in casings() if p['debris']['sounds'] > 0), None)

    sounded = wait_for(lambda: sounded_case() if clips(12) else None)
    g.call('human.stop', actor=shooter)
    g.check('the Colt reload drops its native 12-face magazine', clips(12), bodies())
    if not g.check('a casing contact plays the native material sound', sounded, casings()):
        return
    brass_stop = check_handoff('Colt', '2nabojnice.i3d', brass, brass_start)

    handle = sounded['prop']

    def casing_pose(prop):
        return next((p for p in casings() if p['prop'] == prop), None)

    def at_rest(prop):
        settled = next((p for p in bodies() if p['prop'] == prop and p['speed'] < .05), None)
        return casing_pose(prop) if settled else None

    def check_bullet(label, prop):
        parked = wait_for(lambda: at_rest(prop))
        check = f'a native bullet moves the stationary {label} casing'
        if not parked:
            g.check(check, False, 'the casing did not settle before the shot')
            return
        sample = g.call('sdk_interop_probe.mesh_sample', frame=prop)
        if not sample['ok']:
            g.check(check, False, sample)
            return
        rays = g.call('ragdoll.model_physics')['rays']
        fire_at(g, sample['point'])

        def reaction():
            pose = casing_pose(prop)
            return pose and (dist(parked['pos'], pose['pos']) > .02 or any(
                dist(before, after) > .05 for before, after in zip(parked['axes'], pose['axes'])))

        moved = wait_for(reaction, tries=12, interval=35)
        physics = g.call('ragdoll.model_physics')
        g.log(f'{label} bullet trace: rays {rays}->{physics["rays"]}, found {physics["found"]}, '
              f'from {physics["from"]}, limit {physics["limit"]}, aim {sample["point"]}')
        g.check(check, moved, {'before': parked['pos'], 'after': casing_pose(prop)['pos']})

    parked = wait_for(lambda: at_rest(handle))
    if not g.check('the casing comes to rest with its original eight-face mesh', parked and any(
            p['prop'] == handle and p['faces'] == 8 for p in bodies()), bodies()):
        return
    x, y, z = parked['pos']
    floor = g.call('world.ground', at=[x, y + .3, z])
    g.check('the casing stays above the road surface', floor['hit'] and y >= floor['height'] - .025, (parked, floor))
    g.call('prop.push', prop=handle, impulse=[.007, .01, 0])
    g.sleep(140)
    moving = casing_pose(handle)
    g.check('an impulse moves the casing again', moving and dist(parked['pos'], moving['pos']) > .02, moving)
    check_bullet('Colt', handle)

    def eject_reusing(pool, slot, item):
        # Select the same pool slot as a natural wrap. The game still performs
        # the ejection and updates its own cartridge generation.
        px, py, pz = player['pos']
        witness = g.spawn_human('pol12', [px + 4, py, pz + 2])
        g.call('world.give', actor=witness, item=item, loaded=2, reserve=6)
        g.call('mem.write', addr=hex(pool[0] + 4 * pool[1]), values=[slot], **{'as': 'u32'})
        g.call('human.attack', actor=witness, target='player')
        try:
            return wait_for(lambda: cursor(pool) != slot, tries=160, interval=30)
        finally:
            g.call('human.stop', actor=witness)
            g.call('world.remove', actor=witness)

    def check_reuse(label, model, pool, slot, item):
        existing = {p['prop'] for p in casings() if p['model'] == model}
        frame = native_frame(pool, slot)
        ejected = eject_reusing(pool, slot, item)
        new = wait_for(lambda: [p for p in casings() if p['model'] == model and p['prop'] not in existing
                                and p['debris']['sounds'] > 0]) if ejected else []
        current = {p['prop'] for p in casings() if p['on']}
        g.check(f'{label} reuses a transferred slot and lands a new physical casing',
                ejected and bool(new) and len(new) == 1 and existing <= current and not visible(frame),
                {'ejected': ejected, 'new': new, 'old_models_remain': existing <= current,
                 'native_visible': visible(frame)})

    check_reuse('Colt', '2nabojnice.i3d', brass, (brass_stop - 1) % brass[1], 9)

    before_clips = {p['native_actor'] for p in bodies() if p['native_actor'] != '0x00000000'}
    g.call('human.take', actor=shooter, item=9)
    g.call('world.give', actor=shooter, item=11, loaded=2, reserve=6)
    shotgun_start = cursor(shotgun)
    g.call('human.attack', actor=shooter, target='player')
    shell = wait_for(lambda: next((p for p in casings() if p['model'] == '2nabojniceb.i3d' and
                                   p['debris']['sounds'] > 0), None))
    g.call('human.stop', actor=shooter)
    g.check('the pump shotgun uses the large casing and its native sound', shell, casings())
    g.check('the pump shotgun does not eject a detachable magazine',
            all(p['native_actor'] == '0x00000000' or p['native_actor'] in before_clips for p in bodies()), bodies())
    shotgun_stop = check_handoff('Shotgun', '2nabojniceb.i3d', shotgun, shotgun_start)
    if not shell:
        return
    check_bullet('Shotgun', shell['prop'])

    reused_slot = (shotgun_stop - 1) % shotgun[1]
    check_reuse('Shotgun', '2nabojniceb.i3d', shotgun, reused_slot, 11)

    if verify_retention:
        deadline = monotonic() + 46
        while monotonic() < deadline:
            g.sleep(1500)
        handles = (handle, shell['prop'])
        g.check('both original casing frames and their bodies survive past 45 seconds',
                all(any(p['prop'] == prop for p in bodies()) and (pose := casing_pose(prop)) and pose['on']
                    for prop in handles), casings())
        before = casing_pose(shell['prop'])
        if before:
            g.call('prop.push', prop=shell['prop'], impulse=[.015, .02, 0])
            g.sleep(140)
            after = casing_pose(shell['prop'])
            g.check('the aged casing still moves under an impulse',
                    after and dist(before['pos'], after['pos']) > .02, after)

    g.call('mod.unload', id='ragdoll')
    existing = {p['prop'] for p in casings()}
    reused_frame = native_frame(shotgun, reused_slot)
    ejected = eject_reusing(shotgun, reused_slot, 11)
    first_pose = read(reused_frame + 0x40, 3, 'f32')
    g.sleep(1200)
    settled_pose = read(reused_frame + 0x40, 3, 'f32')
    new = {p['prop'] for p in casings()} - existing
    g.check('the original native tick moves a recycled casing without a provider',
            ejected and visible(reused_frame) and dist(first_pose, settled_pose) > .02 and not new,
            {'ejected': ejected, 'native_visible': visible(reused_frame), 'first': first_pose,
             'settled': settled_pose, 'new_physical': sorted(new)})


def test_casing_cylinder(g):
    if not next(m for m in g.call('mods.list') if m['id'] == 'ragdoll')['loaded']:
        g.call('mod.load', id='ragdoll')
        g.later('mod.unload', id='ragdoll')
    if not g.check('Tommy can leave the car', g.on_foot()):
        return
    g.call('human.invulnerable', actor='player', on=True)
    g.later('human.invulnerable', actor='player', on=False)
    x, y, z = g.player()['pos']

    def scene():
        visuals = {p['prop']: p['model'] for p in g.call('props.list')['props']
                   if p.get('debris', {}).get('kind') == 'cartridge'}
        return {p['prop']: {**p['casing'], 'speed': p['speed'], 'model': visuals[p['prop']]}
                for p in g.call('ragdoll.model_physics')['props']
                if p['prop'] in visuals and 'casing' in p}

    def eject(item, rounds, ms):
        shooter = g.spawn_human('pol12', [x + 4, y, z - 1])
        g.call('world.give', actor=shooter, item=item, loaded=rounds, reserve=0)
        g.call('human.attack', actor=shooter, target='player')
        g.sleep(ms)
        g.call('human.stop', actor=shooter)
        g.call('world.remove', actor=shooter)

    eject(9, 4, 4200)
    eject(11, 8, 6500)
    g.sleep(2300)
    cases = scene()
    for name, length, radius in (('2nabojnice.i3d', .0307, .00942), ('2nabojniceb.i3d', .0614, .01884)):
        shapes = [case for case in cases.values() if case['model'] == name]
        g.check(f'{name} uses the radius and length of its original mesh',
                shapes and all(abs(case['length'] - length) < .001 and abs(case['radius'] - radius) < .001
                               for case in shapes), shapes)
    resting = {key: case for key, case in cases.items()
               if case['model'] == '2nabojniceb.i3d' and case['asleep'] and abs(case['axis'][1]) < .2}
    if not g.check('an ejected cylinder naturally comes to rest on its side', bool(resting), cases):
        return
    # Use a case with clearance on both sides, away from the others in the pile.
    prop = max(resting, key=lambda a: min((dist(resting[a]['centre'], case['centre'])
                                         for b, case in cases.items() if a != b), default=0))
    before = resting[prop]
    cx, cy, cz = before['centre']
    floor = g.call('world.ground', at=[cx, cy + .2, cz])
    ux, uy, uz = before['axis']
    bottom = cy - .5 * before['length'] * abs(uy) - before['radius'] * sqrt(max(0, 1 - uy * uy))
    g.check('a sleeping casing is supported at the visible floor',
            floor['hit'] and abs(bottom - floor['height']) < .008, (before, bottom, floor))

    horizontal = hypot(ux, uz)
    side = [uz / horizontal, 0, -ux / horizontal]
    point = [cx, cy + .45 * before['radius'], cz]
    direction = [.98 * side[0], -.199, .98 * side[2]]
    seq = g.latest()
    fire_at(g, point, damage=25, direction=direction)
    g.sleep(160)
    moved = scene().get(prop)
    shots = g.call('events.since', seq=seq, types='SHOT', limit=10)['events']
    g.check('one native pellet increments the selected casing hit count once and moves it',
            shots and moved and moved['shots'] == before['shots'] + 1
            and dist(moved['centre'], before['centre']) > .01, (moved, before, shots))
    if not moved:
        return
    seen_rolling = moved['rolling_steps'] > before['rolling_steps'] and abs(moved['axial_spin']) > 1
    end = moved
    for _ in range(32):
        if end['asleep']:
            break
        g.sleep(250)
        end = scene()[prop]
        seen_rolling |= end['rolling_steps'] > before['rolling_steps'] and abs(end['axial_spin']) > 1
    g.check('the casing spins while rolling on the floor and then comes to rest',
            seen_rolling and end['asleep'] and end['speed'] < .03, (moved, end))
    g.log(f'cylinder evidence {before} -> {moved} -> {end}')

    # Call the same ejection routine with a frame just above the resting case.
    # The supplied downward direction dominates the native ejection spread.
    all_before = scene()
    x, y, z = end['centre']
    launcher = g.call('prop.create', model='2nabojniceb', at=[x, y + .055, z])['prop']
    mission = int(g.call('game')['mission'], 16)
    engine, = g.call('mem.read', addr=hex(mission + 0x24), size=4, **{'as': 'u32'})['value']
    try:
        ejection = g.call('native.call', at={'1.0': '0x5E7A40', '1.2': '0x5ABFB0'}[g.build],
                          conv='thiscall', ret='void', **{'this': engine}, args=[
                              {'buf': 4, 'hex': pack('<I', int(launcher, 16)).hex()},
                              {'buf': 12, 'hex': pack('<3f', 0, -1, 0).hex()}, 1, 1])
        assert ejection['stack']['ok'], ejection
    finally:
        g.call('prop.remove', prop=launcher)
    g.sleep(250)
    impacted = scene()
    arrived = [case for key, case in impacted.items() if key not in all_before]
    target = impacted[prop]
    g.check('the falling cylinder collides with the resting cylinder',
            len(arrived) == 1 and arrived[0]['case_contacts'] > 0 and
            target['case_contacts'] > end['case_contacts'], (target, arrived))

    witness = next((key for key, case in resting.items() if key != prop and
                    dist(case['centre'], target['centre']) > .2), prop)
    if witness == prop:
        g.sleep(3200)
    original = scene()[witness]
    cx, cy, cz = original['centre']
    ux, _, uz = original['axis']
    horizontal = hypot(ux, uz)
    direction = (.995 * uz / horizontal, -.1, -.995 * ux / horizontal) if horizontal > .2 else (.995, -.1, 0)
    seq = g.latest()
    fire_at(g, [cx, cy + .4 * original['radius'], cz], damage=250, direction=direction, pellets=10, reach=40)
    g.sleep(150)
    hit = scene()[witness]
    shots = g.call('events.since', seq=seq, types='SHOT', limit=10)['events']
    g.check('the native sawed-off spread records its individual casing hits',
            len(shots) == 1 and shots[0]['data']['shots'] == 10 and 1 <= hit['shots'] - original['shots'] <= 10,
            (original, hit, shots))


def test_casing_cube(g):
    if not next(m for m in g.call('mods.list') if m['id'] == 'ragdoll')['loaded']:
        g.call('mod.load', id='ragdoll')
        g.later('mod.unload', id='ragdoll')
    if not g.check('Tommy can leave the car', g.on_foot()):
        return
    g.sleep(500)
    x, y, z = g.player()['pos']

    def frames():
        return {p['prop']: p['pos'] for p in g.call('props.list')['props']
                if p.get('debris', {}).get('kind') == 'cartridge'}

    def key():
        g.tool('input', steps=[{'key': key, 'ms': 125, 'at_ms': 0} for key in ('Ctrl', 'Shift', 'F9')])

    eye = [x, y + 2.5, z]
    g.call('camera.set', eye=eye, at=[x + 2, y + 2.5, z], ms=15000)
    g.later('camera.release')
    g.sleep(300)
    g.call('state.time', scale=0)
    g.later('state.time', scale=1)
    stock = frames()
    key()
    whole = frames()
    batch = {key: pos for key, pos in whole.items() if key not in stock}
    centre = [eye[0] + 3, eye[1], eye[2]]
    if not g.check('the hotkey creates 50 case frames three metres ahead of the camera',
                   len(batch) == 50 and dist(centre, [sum(p[i] for p in batch.values()) / 50
                                                      for i in range(3)]) < .005, (centre, len(batch), whole)):
        return
    spans = [max(p[i] for p in batch.values()) - min(p[i] for p in batch.values()) for i in range(3)]
    g.check('the 50 non-overlapping positions fill the 20 cm volume on all three axes',
            len({tuple(p) for p in batch.values()}) == 50 and all(.16 < width < .17 for width in spans), spans)
    g.call('state.time', scale=1)
    g.sleep(520)
    falling = frames()
    bodies = {p['prop']: p for p in g.call('ragdoll.model_physics')['props'] if p.get('casing')}
    g.check('the spawned cases become physical cylinders and fall in midair',
            all(f in bodies and f in falling and falling[f][1] < p[1] - .25 for f, p in batch.items()),
            (len(bodies), len(falling)))

    second_eye = [x + 2.0, y + 2.5, z]
    g.call('camera.set', eye=second_eye, at=[x + 2.0, y + 3.25, z + 2], ms=15000)
    g.sleep(250)
    g.call('state.time', scale=0)
    key()
    second = frames()
    latest = {f: pos for f, pos in second.items() if f not in falling}
    length = hypot(.75, 2)
    expected = [second_eye[0], second_eye[1] + 3 * .75 / length, second_eye[2] + 3 * 2 / length]
    g.check('the upward spawn adds 50 three metres from the camera and keeps the first 50',
            len(second) == len(stock) + 100 and falling.keys() <= second.keys() and len(latest) == 50 and
            dist(expected, [sum(p[i] for p in latest.values()) / 50 for i in range(3)]) < .005,
            (expected, len(latest), len(second)))

    third_eye = [x, y + 3.5, z]
    g.call('camera.set', eye=third_eye, at=[x + 2, y + 3.5, z], ms=15000)
    g.sleep(250)
    key()
    final = frames()
    g.call('state.time', scale=1)
    g.sleep(300)
    bodies = {p['prop'] for p in g.call('ragdoll.model_physics')['props'] if p.get('casing')}
    g.check('three presses retain all 150 case frames and physics bodies',
            len(final) == len(stock) + 150 and second.keys() <= final.keys() and
            final.keys() <= frames().keys() and final.keys() - stock.keys() <= bodies,
            (len(final), len(bodies)))
