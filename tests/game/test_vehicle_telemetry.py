"""Exercise the occupied car through the native solver in each lab."""
from mml_game import ToolError


def test_restored_surface(g):
    probe = 'sdk_interop_probe'
    if not next(m for m in g.call('mods.list') if m['id'] == probe)['loaded']:
        g.call('mod.load', id=probe)
        g.later('mod.unload', id=probe)

    def surfaces():
        car = g.player()['vehicle']['actor']
        wheels = g.call(probe + '.wheels', car=car)['wheels']
        return [w['material'] if w['flags'] & 1 else None for w in wheels]

    before = surfaces()
    g.tool('restore', save='tests_vehicle_material')
    g.tool('restore', load='tests_vehicle_material')
    after = surfaces()
    g.check('restored grounded wheels retain the selected surface before driving',
            len(before) == 4 and all(v is not None and v > 0 for v in before) and before == after,
            {'before': before, 'after': after})


def test_substeps_and_ffb(g):
    probe = 'sdk_interop_probe'
    if not next(m for m in g.call('mods.list') if m['id'] == probe)['loaded']:
        g.call('mod.load', id=probe)
    g.later('mod.unload', id=probe)
    if not next(m for m in g.call('mods.list') if m['id'] == 'kit_rs')['loaded']:
        g.call('mod.load', id='kit_rs')
        g.later('mod.unload', id='kit_rs')

    def telemetry(**args):
        return g.call(probe + '.telemetry', **args)

    def jump_and_land(car):
        # A fixed input duration can expire before the solver reaches touchdown.
        # Observe wheel support independently of either impact subscription.
        g.call(probe + '.wheels', car=car, impulse=[0, 5, 0])
        airborne = False
        for poll in range(1, 61):
            g.sleep(100)
            wheels = g.call(probe + '.wheels', car=car)['wheels']
            if len(wheels) != 4:
                raise ToolError(f'unexpected wheel count during jump: {len(wheels)}')
            supported = sum(bool(w['flags'] & 1) for w in wheels)
            if not supported:
                airborne = True
            elif airborne and supported == 4:
                g.log('landed after %d support polls' % poll)
                return telemetry()
        raise ToolError(f'no complete jump and landing: airborne={airborne}, supported={supported}')

    state = telemetry(start=True, threshold=0, mute=True)
    g.check('native subscriptions, argument checks and owner mute',
            state['subscribed'] and state['rejects'] and state['owned'] and state['muted'], state)
    status = g.call('joy.state')['ffb']
    g.check('bridge identifies the mute owner and driver',
            status['owner'] == probe and status['driver'] and status['active'] == 0 and
            'muted_by_mod' in status['inactive_reasons'], status)
    other = g.call('kit_rs.drive', start=True, mute=True)
    g.check('second mod cannot take or release the active mute',
            other['muted'] and not other['owned'] and not other['accepted'] and
            g.call('kit_rs.drive', mute=False)['muted'], other)
    g.check('explicit release', not telemetry(mute=False)['muted'])
    car = g.player()['vehicle']['actor']
    g.tool('input', steps=[{'action': 'Accelerate', 'ms': 450}])
    g.call(probe + '.wheels', car=car, impulse=[2, 0, 0])
    g.sleep(150)
    sample = telemetry()
    wheels = sample['wheels']
    g.log('vehicle step sample %s' % sample)
    g.check('coherent native forces and substep timing',
            sample['steps'] > 1 and sample['grounded'] and sample['peak_force'] > 10 and
            not sample['invalid'] and 0 < sample['max_dt'] <= g.call('car')['body']['substep_max_s'] + .00001, sample)
    steered = [w['mount'][0] for w in wheels if w['flags'] & 1]
    g.check('wheel roles and mount geometry', len(steered) == 2 and min(steered) < 0 < max(steered)
            and any(w['flags'] & 2 for w in wheels) and all(w['radius'] > 0 for w in wheels), wheels)
    g.tool('input', steps=[{'action': 'Handbrake', 'ms': 250}])
    braked = telemetry()
    g.check('handbrake marks bypassed slip as unavailable', braked['bypassed'] and not braked['invalid'], braked)
    landing = jump_and_land(car)
    g.log('landing %s' % landing)
    g.check('airborne wheels drop stale forces', landing['airborne'] and not landing['invalid'], landing)
    g.check('landing delivers native contact impulses', landing['contacts'] and landing['impact'] > 0, landing)
    telemetry(reset=True, threshold=10000, mute=True)
    before = g.call('kit_rs.drive')
    filtered = jump_and_land(car)
    g.check('high threshold filters impulses during a second landing',
            filtered['airborne'] and filtered['grounded'] and not filtered['contacts'] and not filtered['invalid'], filtered)
    g.check('legacy crash event keeps its independent threshold', filtered['legacy'] > 0, filtered)
    after = g.call('kit_rs.drive')
    g.check('Rust receives vehicle samples and keeps its low contact threshold',
            after['steps'] > before['steps'] and after['contacts'] > before['contacts'], after)
    g.call('mod.reload', id=probe)
    g.check('reload releases mute and removes subscriptions', not g.call('joy.state')['ffb']['muted'])
    telemetry(start=True, mute=True)
    try:
        g.call(probe + '.fault')
    except ToolError:
        pass
    g.check('fault releases mute', not g.call('joy.state')['ffb']['muted'])
    g.check('Rust can acquire after a C++ fault', g.call('kit_rs.drive', mute=True)['owned'])
    g.call('mod.reload', id='kit_rs')
    g.check('Rust reload releases the new owner', not g.call('joy.state')['ffb']['muted'])
