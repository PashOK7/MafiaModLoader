"""The public road seat transaction preserves pose and rejects occupied destinations."""
from mml_game import Skip


def test_native_seat_transaction(g):
    mods = {m['id']: m for m in g.call('mods.list')}
    if 'kit_rs' not in mods:
        raise Skip('requires the Rust SDK kit')
    if not mods['kit_rs']['loaded']:
        g.call('mod.load', id='kit_rs')
        g.later('mod.unload', id='kit_rs')
    if mods.get('ragdoll', {}).get('loaded'):
        g.call('mod.unload', id='ragdoll')
        g.later('mod.load', id='ragdoll')

    x, y, z = g.pos('player')
    car = g.call('world.spawn', car='Bolt-Thrower', at=[x + 6, y + .3, z + 6])['actor']
    g.made.append(car)
    body = g.spawn_human('civil15', [x + 7, y + .3, z + 6])
    other = g.spawn_human('civil15', [x + 8, y + .3, z + 6])
    car_id, body_id, other_id = (int(addr, 16) for addr in (car, body, other))

    def operation(name, seat=0, human=body_id, **extra):
        return g.call('kit_rs.road_seat', human=human, car=car_id, operation=name, seat=seat, **extra)

    motion = operation('probe_motion')
    g.check('actor pose and native car dynamics are available to Rust',
            motion['alive'] == 1 and motion['kind'] == 27 and motion['world_error'] < .001 and
            motion['listed'] and motion['mass'] > 300 and {0, 1, 2, 3} <= set(motion['wheels']), motion)
    g.check('velocity additions use positive world-space angular velocity',
            abs(motion['linear'] - .125) < 1e-5 and abs(motion['angular'] - .25) < 1e-5, motion)
    before = operation('attach')
    g.check('an ordinary road car reports its seats and rejects physical attachment of a living NPC',
            before['flags'] == 1 and len(before['owners']) >= 2 and not before['changed'], before)
    g.call('human.hit', actor=body, type=0, dir=[0, 0, 0], damage=1000)
    g.call('world.seat', actor=other, car=car, seat=1)
    state = operation('attach')
    g.check('attach keeps the world pose and updates native ownership',
            state['changed'] and state['seated'] == [car_id, 0] and state['owners'][:2] == [body_id, other_id]
            and state['displacement'] < .005, state)
    blocked = operation('move', destination=1)
    g.check('an occupied destination leaves both owners intact',
            not blocked['changed'] and blocked['owners'] == state['owners'] and blocked['seated'] == state['seated'], blocked)
    g.call('human.hit', actor=other, type=0, dir=[0, 0, 0], damage=1000)
    freed = operation('detach', human=other_id)
    g.check('native exit releases the occupied destination',
            freed['changed'] and freed['owners'][:2] == [body_id, 0], freed)
    moved = operation('move', destination=1)
    g.check('move updates both native slots without moving the model',
            moved['changed'] and moved['seated'] == [car_id, 1] and moved['owners'][:2] == [0, body_id]
            and moved['displacement'] < .005, moved)
    detached = operation('detach')
    g.check('native exit clears both the seat and the attachment',
            detached['changed'] and detached['seated'] is None and detached['owners'][:2] == [0, 0], detached)
