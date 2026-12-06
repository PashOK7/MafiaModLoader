"""Developer Tools exercises the host's world draw, camera and mission script services."""


def test_diagnostics(g):
    mod = 'devtools'
    was_loaded = next(m for m in g.call('mods.list') if m['id'] == mod)['loaded']
    old = g.call('config.get', mod=mod)['changes']
    for key in ('wireframe', 'script_debug', 'freecam', 'fly', 'fly_speed', 'infinite_ammo'):
        g.undo.append(('config.set', dict(mod=mod, key=key, value=old.get(key))))
    if not was_loaded:
        g.call('mod.load', id=mod)
        g.undo.insert(0, ('mod.unload', dict(id=mod)))
    else:
        g.undo.append(('mod.load', dict(id=mod)))

    def set_option(key, value):
        g.call('config.set', mod=mod, key=key, value=value)

    set_option('wireframe', False)
    set_option('fly', False)
    set_option('infinite_ammo', False)
    before = g.call('render.state')['wireframe']
    set_option('wireframe', True)
    set_option('freecam', True)
    set_option('script_debug', True)
    seq = g.latest()
    source = '\n'.join((
        'debug_text "SDK diagnostics"',
        'debug_text "Value = %n%%", 12',
        'debug_text "Actor %a", 3',
        'debug_text "After the preceding instructions"',
        'end',
    ))
    g.call('script.run', code=source, act={'3': 'player'}, flt={'12': 42.5}, owner='player')
    last = g.wait('SCRIPT_DEBUG_TEXT', {'name': 'After the preceding instructions'}, since=seq, timeout=10)
    messages = g.call('events.since', seq=seq, types='SCRIPT_DEBUG_TEXT')['events']
    expected = ['SDK diagnostics', 'Value = 42.5%', 'Actor ' + g.player()['model'], 'After the preceding instructions']
    g.check('script messages expand registers and continue to the next opcode',
            last and [e['data']['name'] for e in messages] == expected, messages)
    actor = g.player()['actor']
    g.check('messages retain their live script owner', messages and all(e['data'].get('actor') == actor for e in messages), messages)
    rendering = g.call('render.state')['wireframe']
    g.check('wireframe reaches world triangle draws', rendering['ready'] and rendering['owners'] == before['owners'] + 1 and
            rendering['draws'] > before['draws'], rendering)
    camera = g.call('camera.state')
    g.check('free camera owns the main view', camera['active_provider'] == mod, camera)

    set_option('freecam', False)
    set_option('fly_speed', 10)
    set_option('fly', True)
    g.sleep(150)
    g.check('flight refuses the player while seated', not g.call('devtools.state')['flying'])
    g.check('player can leave the car', g.on_foot())
    g.sleep(150)
    on_ground = g.player()['pos'][1]
    g.tool('input', steps=[{'action': 'Jump', 'ms': 450}])
    in_air = g.player()['pos'][1]
    g.check('kinematic flight lifts the on-foot player', g.call('devtools.state')['flying'] and in_air > on_ground + 1.5,
            [on_ground, in_air])

    g.tool('give', actor='player', item='Colt 1911')
    g.call('human.ammo', actor='player', slot=0, loaded=1, reserve=1)
    set_option('infinite_ammo', True)
    g.sleep(150)
    hand = next(item for item in g.call('human.items', actor='player')['items'] if item['slot'] == 0)
    g.check('SDK ammo capacity refills the hand slot', hand['loaded'] > 1 and hand['reserve'] > 1, hand)

    g.call('mod.unload', id=mod)
    after = g.call('render.state')['wireframe']
    g.sleep(150)
    later = g.call('render.state')['wireframe']
    g.check('unloading releases the final wireframe hook and restores draw state',
            after['owners'] == before['owners'] and (before['owners'] or (not after['ready'] and later['draws'] == after['draws'])), later)
    camera = g.call('camera.state')
    g.check('unloading releases the camera provider', all(p['mod'] != mod for p in camera['providers']), camera)
    g.sleep(450)
    after_flight = g.player()['pos'][1]
    g.check('unloading gives gravity back to the player', after_flight < in_air - .15, [in_air, after_flight])
    if not was_loaded:
        g.undo.remove(('mod.unload', dict(id=mod)))
