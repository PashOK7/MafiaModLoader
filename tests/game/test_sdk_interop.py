"""Synthetic tracking input and the real native wheel and ragdoll providers."""
import math

from mml_game import ToolError, dist

PROBE = 'sdk_interop_probe'


def test_native_clients(g):
    exercise_clients(g, stereo=True)


def exercise_clients(g, *, stereo):
    def command(name, **args):
        return g.call(f'{PROBE}.{name}', **args)

    def finish_camera_samples():
        # A fixed duration can span fewer than 12 callbacks when both labs render.
        state = command('camera')
        for _ in range(24):
            if not state['remaining']:
                return state
            g.sleep(100)
            state = command('camera')
        raise ToolError(f'camera samples did not finish: {state}')

    def stationary_facing():
        # The vehicle pointer clears before the exit animation finishes. Measure
        # both translation and rotation without sending any camera action.
        previous = g.player()
        stable = 0
        for _ in range(50):
            g.sleep(100)
            current = g.player()
            if (not current.get('vehicle') and dist(previous['pos'], current['pos']) < .005
                    and dist(previous['facing'], current['facing']) < .005):
                stable += 1
                if stable == 3:
                    return current['facing']
            else:
                stable = 0
            previous = current
        raise ToolError(f'player still moving before camera measurement: {previous}')

    for mod in (PROBE, 'ragdoll'):
        info = next(m for m in g.call('mods.list') if m['id'] == mod)
        if not info['loaded']:
            g.call('mod.load', id=mod)
            g.later('mod.unload', id=mod)

    vehicle = g.player().get('vehicle')
    if vehicle:
        car = vehicle['actor']
    else:
        car = g.tool('spawn', car='Bolt-Thrower', at='player', ahead=6)['actor']
        g.made.append(car)
    g.sleep(150)
    samples = command('wheels', car=car)
    grounded = [w for w in samples['wheels'] if w['flags'] & 1]
    g.check('native wheels report grounded support, material, and load', len(grounded) >= 3 and all(
        0 <= w['material'] < 256 and w['load'] > 0 and math.isclose(math.hypot(*w['normal']), 1, abs_tol=.05)
        for w in grounded), samples)
    contacts = []
    command('wheels', car=car, impulse=[2, 0, 0])
    for _ in range(6):
        contacts.extend(command('wheels', car=car)['wheels'])
    g.check('a lateral velocity produces native slip and tyre force', any(
        w['flags'] & 1 and w['slip'] > .1 and math.hypot(*w['force']) > 50 for w in contacts), contacts[:4])

    g.check('player can leave the car', g.on_foot())
    stationary_facing()
    command('camera', held=.04, frames=12)
    g.check('a non-camera client cannot send action samples', finish_camera_samples()['accepted'] == 0)
    command('camera', on=True)
    g.sleep(100)
    before = g.player()['facing']
    command('camera', held=.04, frames=12)
    state = finish_camera_samples()
    g.check('camera input turns the native player and keeps raw SDK readings separate', state['accepted'] >= 6 and
            dist(before, g.player()['facing']) > .15 and state['raw_peak'] <= .01, state)
    command('camera', capture=True)
    before = stationary_facing()
    command('camera', held=.07, frames=12)
    blocked = finish_camera_samples()
    turn = dist(before, g.player()['facing'])
    g.check('general action capture takes priority', blocked['accepted'] == 0 and turn < .07,
            {'input': blocked, 'turn': turn})
    command('camera', capture=False, on=False)

    player = g.player()['pos']
    actor = g.spawn_human('Paulie', [player[0] + 1.8, player[1], player[2] + 2.5])
    g.call('ragdoll.start', actor=actor)
    g.sleep(750)

    def find_body():
        return next(body for body in g.call('ragdoll.state')['ragdolls'] if body['actor'] == actor)

    def trace_at_body(op):
        x, y, z = find_body()['chest']
        return command('grip', op=op, actor=actor, **{'from': [x,y+.6,z], 'to': [x,y-.3,z]})

    if stereo:
        command('stereo', start=True)
        g.sleep(200)
        views = command('stereo')
        left, right = views['views']
        g.check('both stereo textures arrive together with distinct eyes and frusta', views['frames'] >= 2 and
                left['texture'] and right['texture'] and .060 < dist(left['eye'],right['eye']) < .069 and
                left['projection_x'] * right['projection_x'] < 0, views)
    hit = trace_at_body(1)
    for _ in range(12):
        if hit['ok']:
            break
        g.sleep(500)
        hit = trace_at_body(1)
    if not g.check('the actual Jolt surface can be picked', hit['ok'] and
                   .98 < math.hypot(*hit['normal']) < 1.02, {'hit': hit, 'body': find_body()}):
        return
    held = trace_at_body(2)
    if not g.check('a grab owns a real physics constraint', held['ok'] and held['handle'], held):
        return
    handle = held['handle']
    x, y, z = held['point']
    command('grip', op=3, handle=handle, target=[x,y+.8,z], frames=90)
    g.sleep(420)
    moved = command('grip', op=5, handle=handle)
    g.check('the constraint lifts the body', moved['ok'] and moved['point'][1] > y + .30 and
            (not stereo or command('stereo')['frames'] > views['frames']), moved)
    released = command('grip', op=4, handle=handle, velocity=[.4,1.8,0])
    g.check('release invalidates the handle', released['ok'] and not command('grip', op=5, handle=handle)['ok'])
    g.sleep(580)
    again = trace_at_body(2)
    if not g.check('the body can be reacquired after release', again['ok'], again):
        return
    command('grip', op=3, handle=again['handle'], target=again['point'], frames=60)
    g.call('mod.reload', id=PROBE)
    g.check('consumer reload releases its old constraint', not command('grip', op=5, handle=again['handle'])['ok'])
    new = trace_at_body(2)
    g.check('the reloaded client can claim the body again', new['ok'] and new['handle'] != again['handle'], new)
    if new['ok']:
        g.sleep(400)
        g.check('lost tracking expires a grip', not command('grip', op=5, handle=new['handle'])['ok'])
        faulted = trace_at_body(2)
        if not g.check('a new constraint is live before the client fault', faulted['ok'], faulted):
            return
        seq = g.latest()
        try:
            command('fault')
        except ToolError:
            pass
        fault = g.wait('MOD_FAULTED', {'name': PROBE}, since=seq, timeout=5)
        g.sleep(120)
        g.call('mod.load', id=PROBE)
        rebound = trace_at_body(2)
        g.check('fault cleanup lets a new client grip the same body', fault and rebound['ok'] and
                not command('grip', op=5, handle=faulted['handle'])['ok'], rebound)
