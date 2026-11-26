"""Walk the native main menu and its injected items with keys on both lab builds."""

from concurrent.futures import ThreadPoolExecutor
import time

from mml_game import Game


def menu(game, name):
    for _ in range(40):
        state = game.call('menu.state')
        if state['menus'] and state['menus'][0]['name'] == name:
            return state, state['menus'][0]['controls']
        time.sleep(.1)
    raise AssertionError(f'{game.build}: {name} did not open')


def focused(game):
    _, controls = menu(game, 'mainmenu')
    rows = [row for row in controls if row['focused']]
    assert len(rows) == 1, rows
    return rows[0]['id']


def key(game, name):
    game.tool('input', steps=[{'key': name, 'ms': 70}, {'wait_ms': 70}])


def walk(game, ids, button, direction):
    index = ids.index(focused(game))
    seen = []
    for _ in ids:
        index = (index + direction) % len(ids)
        key(game, button)
        actual = focused(game)
        seen.append(actual)
        assert actual == ids[index], (game.build, button, seen, ids[index], ids)


def run(build, profile):
    game = Game(build, profile)
    started = False
    try:
        if game.tool('game_status')['running']:
            raise RuntimeError(f'{build}: stop the lab before running this test')
        started = True
        game.tool('game_launch', profile=profile, go='menu', fullscreen=False)
        progress = game.call('profile.progress')
        _, original = menu(game, 'mainmenu')
        reset, = [row for row in original if row.get('item_of') == 'story_reset']
        for label in ('Order Test A', 'Order Test B'):
            assert game.call('menu.item', menu='mainmenu', after=990104, text=label)['handle']

        game.call('menu.command', command=990112)
        profiles, _ = menu(game, 'profileselect')
        index = next(i for i, item in enumerate(profiles['profiles']) if item['number'] == progress['profile'])
        game.call('menu.command', command=100 + index)
        menu(game, 'mainmenu')
        game.sleep(250)  # 1.2 lays out absolute control bounds during the next draw.
        _, controls = menu(game, 'mainmenu')
        mask = 1 if build == '1.0' else 0x8030
        ordered = sorted((row for row in controls if int(row['flags'], 16) & mask == mask),
                         key=lambda row: row['screen'][1])
        ids = [row['id'] for row in ordered]
        labels = [row['text'] for row in ordered]
        anchor = ids.index(990104)
        assert labels[anchor + 1:anchor + 4] == ['Reset Story Saves', 'Order Test A', 'Order Test B'], labels
        assert ids[anchor + 4] == 990105 and ids[anchor + 1] == reset['id'], ids

        walk(game, ids, 'Down', 1)
        walk(game, ids, 'Up', -1)
        walk(game, ids, 'Tab', 1)
        walk(game, ids, 'Left', -1)
        walk(game, ids, 'Right', 1)
        game.call('mod.reload', id='story_reset')
        for _ in ids:
            if focused(game) == reset['id']:
                break
            key(game, 'Down')
        assert focused(game) == reset['id']
        key(game, 'Enter')
        menu(game, 'story_reset_confirm')
        key(game, 'Esc')
        assert focused(game) == reset['id']
        key(game, 'Down')
        assert focused(game) == ids[anchor + 2]
        print(f'{build}: arrows, Tab, wrap, same-anchor items and Enter after reload passed', flush=True)
    finally:
        if started and game.tool('game_status')['running']:
            game.tool('game_close')
        game.close()


if __name__ == '__main__':
    with ThreadPoolExecutor(max_workers=2) as pool:
        cases = [pool.submit(run, '1.2', 4), pool.submit(run, '1.0', 'Run')]
        for case in cases:
            case.result()
