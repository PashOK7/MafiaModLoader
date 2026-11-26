"""Exercise Story Reset on disposable copies of the two stopped labs' savegame folders."""

from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json
import re
import shutil
import tempfile
import time

from mml_game import Game, ROOT


def controls(game, name, ready=lambda controls: True):
    for _ in range(30):
        menus = game.call('menu.state')['menus']
        for menu in menus[:1]:
            if menu['name'] == name and ready(menu['controls']):
                return menu['controls']
        time.sleep(.1)
    raise AssertionError(f'{game.build}: {name} did not open')


def snapshot(folder):
    return {path.name: path.read_bytes() for path in folder.iterdir() if path.is_file()}


def check_reset(game, folder):
    game.tool('game_launch', profile=game.profile, go='menu', fullscreen=False)
    progress = game.call('profile.progress')
    prefix = f"mafia{progress['profile']:03d}."
    initial = snapshot(folder)
    story = {
        name: data for name, data in initial.items()
        if (match := re.fullmatch(re.escape(prefix) + r'(\d{3})(?:\.mml)?', name, re.I))
        and int(match[1]) < 570
    }
    assert len(story) >= 2 and progress['chapter'] > 1
    assert prefix + 'sav' in initial and len(initial) > len(story)
    assert game.call('profile.progress')['profile'] == progress['profile']

    def open_reset():
        main = controls(game, 'mainmenu')
        button, = [c for c in main if c.get('text') == 'Reset Story Saves']
        game.call('menu.click', id=button['id'])
        return {c['id']: c.get('text', '') for c in controls(game, 'story_reset_confirm')}

    def confirm():
        game.call('menu.click', id=101)
        result = controls(game, 'story_reset_confirm',
                          lambda row: any(c['id'] == 100 and c.get('text') == 'Back' for c in row))
        return {c['id']: c.get('text', '') for c in result}

    page = open_reset()
    assert progress['name'] in page[10] and page[100] == 'Cancel'
    game.call('menu.click', id=100)
    assert snapshot(folder) == initial

    # An open file without delete sharing makes the second move fail after the first move.
    open_reset()
    with (folder / sorted(story)[1]).open('rb'):
        page = confirm()
        assert page[12] == 'Could not move a save. Saves are unchanged.', page
    assert snapshot(folder) == initial
    game.call('menu.click', id=100)

    # A slot companion that only appears after opening the confirmation requires a new preview.
    open_reset()
    orphan = next(prefix + f'{slot:03d}.mml' for slot in range(569, -1, -1)
                  if prefix + f'{slot:03d}' not in initial and prefix + f'{slot:03d}.mml' not in initial)
    with (folder / orphan).open('xb') as file:
        file.write(b'orphan test companion')
    page = confirm()
    assert 'changed' in page[12], page
    assert all((folder / name).read_bytes() == data for name, data in initial.items())
    game.call('menu.click', id=100)
    story[orphan] = (folder / orphan).read_bytes()

    open_reset()
    page = confirm()
    assert page[12] == 'Story saves cleared. Choose New Game.', page
    assert snapshot(folder / page[13]) == story
    assert snapshot(folder) == {name: data for name, data in initial.items() if name not in story}
    after = game.call('profile.progress')
    assert after['chapter'] == 0 and after['newest_slot'] == -1, after
    keys = ('profile', 'name', 'freeride_level', 'race_cars', 'steal_cars', 'freeride_cars', 'garage')
    assert all(after[key] == progress[key] for key in keys), (progress, after)
    game.call('menu.click', id=100)
    assert 'no story saves' in open_reset()[12]
    game.call('menu.click', id=100)

    game.tool('game_close')
    first = game.tool('game_launch', profile=game.profile, go='new', fullscreen=False)
    assert first['start']['state'] == 'done', first
    for _ in range(40):
        mission = game.call('game')
        if mission.get('mission_name') in ('intro', 'mise01') and mission.get('mission_state') == 'running':
            break
        time.sleep(.25)
    assert mission.get('mission_name') in ('intro', 'mise01'), mission
    new = game.call('profile.progress')
    assert new['chapter'] in (0, 1) and all(slot['slot'] < 5 for slot in new['saves'] if slot['slot'] < 570), new
    assert all(new[key] == progress[key] for key in keys), (progress, new)
    print(f'{game.build}: cancel, rollback, stale preview, exact backup, profile preservation and new game passed',
          flush=True)


def run(build, profile):
    game = Game(build, profile)
    try:
        state = game.tool('game_status')
        if state['running']:
            raise RuntimeError(f'{build}: close the test lab before running this case')
        root = Path(state['game_dir']).resolve()
        folder = root / 'savegame'
        if folder.resolve() != folder or not folder.is_dir():
            raise RuntimeError(f'{build}: expected a local savegame directory')
        work = Path(tempfile.mkdtemp(prefix='story-reset-test-', dir=root / 'mml_lab'))
        working = work / 'working'
        original = work / 'original'
        shutil.copytree(folder, working)
        folder.rename(original)
        try:
            working.rename(folder)
            check_reset(game, folder)
        finally:
            if game.tool('game_status')['running']:
                game.tool('game_close')
            if folder.exists():
                folder.rename(working)
            original.rename(folder)
    finally:
        game.close()


if __name__ == '__main__':
    config = json.loads((Path(ROOT) / 'mml.config.json').read_text(encoding='utf-8'))
    profiles = {'1.2': 4, '1.0': 'Run'} | config.get('test_profiles', {})
    with ThreadPoolExecutor(max_workers=2) as pool:
        tests = [pool.submit(run, build, profile) for build, profile in profiles.items()]
        for test in tests:
            test.result()
