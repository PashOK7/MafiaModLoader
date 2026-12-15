"""Film a verified Fair Play policy with native chase, wheel projections and car audio."""

import argparse
from contextlib import closing, contextmanager
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import time

from mml_game import Game, ROOT
from record_asphalt_sector import ensure_capture_size
from replay_asphalt import Footage


SIZE = (1920, 1080)
INTERVAL_MS = 32
MANUAL_REFERENCE = Path(ROOT) / 're/race-baselines/fair-play-2026-11-29/manual-80.090697-ghost.json'


@contextmanager
def native_size(game, pid):
    state = game.call('window.state')
    hwnd = state['cursor_window']
    user32 = ctypes.WinDLL('user32', use_last_error=True)
    user32.GetWindowLongW.argtypes = (wintypes.HWND, ctypes.c_int)
    user32.SetWindowLongW.argtypes = (wintypes.HWND, ctypes.c_int, wintypes.LONG)
    user32.SetWindowPos.argtypes = (wintypes.HWND, wintypes.HWND, ctypes.c_int,
                                   ctypes.c_int, ctypes.c_int, ctypes.c_int, wintypes.UINT)
    styles = {index: user32.GetWindowLongW(hwnd, index) for index in (-16, -20)}
    try:
        game.call('window.resize', width=SIZE[0], height=SIZE[1])
        ensure_capture_size(game, pid, SIZE)
        yield
    finally:
        if game.call('window.state')['cursor_window'] == hwnd:
            for index, style in styles.items():
                if user32.GetWindowLongW(hwnd, index) != style:
                    user32.SetWindowLongW(hwnd, index, style)
            user32.SetWindowPos(hwnd, None, 0, 0, 0, 0, 0x37)
            game.call('window.resize', width=state['render'][0], height=state['render'][1])


def ghost(receipt):
    native = receipt.get('native_ghost')
    if (not native or native.get('pose_source') != 'native_body'
            or not native.get('motion') or len(native['motion']) != len(native.get('poses', ()))):
        raise ValueError('the comparison needs a Fair Play receipt with recorded body orientation and wheel motion')
    return dict(native, opacity=.38,
                marker=True, label=f'GHOST {receipt["lap_s"]:.3f}', color=0xFF91D8FF)


@contextmanager
def rolling_handoff(game, prefix_path):
    if prefix_path is None:
        yield
        return
    if game.call('bolt_pair.rolling')['staged']:
        raise RuntimeError('the Fair Play lab already has a staged rolling policy')
    prefix = json.loads(prefix_path.read_bytes())
    if not game.call('bolt_pair.rolling', prefix=prefix)['staged']:
        raise RuntimeError('the native fixture did not stage the rolling policy')
    try:
        yield
    finally:
        game.call('bolt_pair.rolling', clear=True)


def wait_for(path, driver, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if path.exists():
            try:
                return json.loads(path.read_bytes())
            except json.JSONDecodeError:
                pass
        if driver.poll() is not None:
            raise RuntimeError(f'Fair Play driver exited with {driver.returncode} before {path.name}')
        time.sleep(.08)
    raise RuntimeError(f'Fair Play driver did not produce {path.name}')


def audio(game, target, finished):
    sound = game.call('bolt_pair.audio')
    if sound['ticks'] < finished['ticks'] or not sound['bytes'] or sound['peak'] <= 0:
        raise RuntimeError(f'native chase-car audio is unavailable: {sound}')
    with target.open('xb') as out:
        for offset in range(0, sound['bytes'], 65536):
            out.write(bytes.fromhex(game.call('bolt_pair.audio', offset=offset)['hex']))
    if target.stat().st_size != sound['bytes']:
        raise RuntimeError('incomplete chase-car audio')


def encode(film, soundtrack, target, manual_wheel_paths=False):
    frames = film.frames
    start = frames[0][3]
    if len(frames) < 2 or any(frame[3] != start + i * INTERVAL_MS for i, frame in enumerate(frames)):
        raise RuntimeError('capture cadence differs from the native clock')
    args = ['ffmpeg', '-hide_banner', '-loglevel', 'error', '-n', '-f', 'rawvideo', '-pix_fmt', 'bgra',
            '-s', '1920x1080', '-r', '125/4', '-i', '-', '-i', str(soundtrack),
            '-map', '0:v:0', '-map', '1:a:0', '-c:v', 'h264_nvenc', '-preset', 'p5',
            '-tune', 'hq', '-rc', 'vbr', '-cq', '18', '-b:v', '0', '-profile:v', 'high',
            '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-b:a', '160k', '-shortest',
            '-movflags', '+faststart', str(target)]
    if manual_wheel_paths:
        font = (Path(os.environ['WINDIR']) / 'Fonts' / 'arial.ttf').as_posix().replace(':', r'\:')
        legend = ','.join([
            'drawbox=x=iw-367:y=171:w=328:h=66:color=0x18222D@0.9:t=fill',
            'drawbox=x=iw-351:y=189:w=40:h=4:color=0xFFE976:t=fill',
            'drawbox=x=iw-351:y=215:w=40:h=4:color=0xFF3333:t=fill',
            f"drawtext=fontfile='{font}':text='Your wheel paths':x=w-299:y=180:fontsize=22:fontcolor=white",
            f"drawtext=fontfile='{font}':text='Your service brake':x=w-299:y=206:fontsize=22:fontcolor=white",
        ])
        args[-1:-1] = ['-vf', legend]
    with subprocess.Popen(args, stdin=subprocess.PIPE) as encoder:
        for _, name, _, _ in frames:
            frame = (film.folder / name).read_bytes()
            magic, width, height, _ = struct.unpack_from('<4I', frame)
            if magic != 0x534C4D4D or (width, height) != SIZE or len(frame) != 16 + 4 * width * height:
                raise RuntimeError('incomplete or resized native frame')
            encoder.stdin.write(memoryview(frame)[16:])
        encoder.stdin.close()
        if encoder.wait():
            raise RuntimeError('NVENC could not encode the Fair Play recording')
    subprocess.run(['ffmpeg', '-hide_banner', '-v', 'error', '-xerror', '-threads', '2',
                    '-i', str(target), '-f', 'null', '-'], check=True)


def record(racer, plan, comparison, output, receipt, manual_reference=False, manual_wheel_paths=False, rolling_prefix=None):
    if output.exists() or receipt.exists():
        raise FileExistsError('recording and receipt need fresh output paths')
    if manual_wheel_paths and not manual_reference:
        raise ValueError('manual wheel paths need the verified manual ghost')
    if rolling_prefix is not None and (not manual_reference or manual_wheel_paths):
        raise ValueError('rolling sector recording requires the manual reference and forecast wheel paths')
    expected_gates = len(json.loads(plan.read_bytes())['gates']) if rolling_prefix else 52
    if manual_reference:
        if not comparison.samefile(MANUAL_REFERENCE):
            raise ValueError('manual recording requires the verified Fair Play reference')
    else:
        comparison = json.loads(comparison.read_bytes())
    with tempfile.TemporaryDirectory(prefix='.fair-play-frames-', dir=output.parent) as temporary:
        work = Path(temporary)
        if rolling_prefix:
            (work / 'rolling-sector').touch(exist_ok=False)
        if manual_reference:
            (work / 'manual-reference').touch(exist_ok=False)
            if manual_wheel_paths:
                (work / 'manual-wheel-paths').touch(exist_ok=False)
        else:
            with (work / 'ghost.json').open('x', encoding='utf-8') as file:
                json.dump(ghost(comparison), file, separators=(',', ':'))
        with closing(Game('1.2')) as game:
            state = game.tool('game_status')
            pid = next(lab['pid'] for lab in state['labs'] if lab['game'] == '1.2')
            if not pid or game.call('game')['mission_name'] != 'mise06-autodrom':
                raise RuntimeError('the solo Fair Play mission must be running in the configured 1.2 lab')
            with native_size(game, pid), rolling_handoff(game, rolling_prefix), subprocess.Popen(
                [racer, 'fair-play', 'film', plan, work / 'native.json'], cwd=ROOT
            ) as driver:
                try:
                    chase = wait_for(work / 'ready.json', driver, 60)
                    if chase['mode'] != 9 or not chase['car']:
                        raise RuntimeError('the stock chase camera did not select the driven car')
                    with Footage(game, work / 'frames', '', simulation=True, capture_every=2) as film:
                        (work / 'go').touch(exist_ok=False)
                        finish = wait_for(work / 'finish.json', driver, 210)
                    if film.errors:
                        raise RuntimeError(film.errors)
                    after = game.call('camera.game')
                    if (after['mode'], after['car']) != (chase['mode'], chase['car']):
                        raise RuntimeError('the chase camera changed during the drive')
                    result = json.loads((work / 'native.json').read_bytes())
                    if (result['lap_s'] is None or result['lap_s'] != finish['lap_s']
                            or (not manual_reference and result['lap_s'] >= comparison['lap_s'])
                            or result['first_grass_tick'] is not None or result['first_non_asphalt'] is not None
                            or len(result['gates']) != expected_gates or result['overlay']['ghosts'] != 1):
                        raise RuntimeError('the filmed lap did not qualify against the comparison')
                    if rolling_prefix:
                        entry = game.call('bolt_pair.rolling')['entry']
                        threshold = json.loads(rolling_prefix.read_bytes())['speed_m_s']
                        trace = result['path']
                        if not entry or not trace[entry['tick'] - 1][3] < threshold <= trace[entry['tick']][3]:
                            raise RuntimeError('the filmed car missed the measured rolling handoff')
                        if result['overlay']['path_count'] != 7:
                            raise RuntimeError('the film is missing the planned line, wheel paths or asphalt edges')
                    if manual_reference:
                        overlay = result['overlay']
                        if (overlay['animated_wheels'] != 4 or overlay['start_gate_s'] is None
                                or abs(overlay['start_gate_s'] - result['run_up_s']) > .016):
                            raise RuntimeError('the filmed manual ghost did not start on the timing line')
                        if manual_wheel_paths and (result.get('manual_wheel_paths') != 4 or overlay['path_count'] != 10):
                            raise RuntimeError('the film is missing the recorded manual wheel or brake paths')
                    soundtrack = work / 'car.wav'
                    audio(game, soundtrack, finish)
                    (work / 'collected').touch(exist_ok=False)
                except Exception:
                    if (work / 'native.json').is_file() and not receipt.exists():
                        (work / 'native.json').rename(receipt)
                    raise
                finally:
                    if not (work / 'collected').exists():
                        (work / 'abort').touch(exist_ok=False)
                if driver.wait(timeout=15):
                    raise RuntimeError('Fair Play driver failed to close the native recording')
        candidate = work / 'verified.mp4'
        encode(film, soundtrack, candidate, manual_wheel_paths)
        if output.exists() or receipt.exists():
            raise FileExistsError('an output was created during the recording')
        candidate.rename(output)
        (work / 'native.json').rename(receipt)
        print(f'{result["lap_s"]:.6f} s, {len(film.frames)} native frames, {output}', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('racer', 'plan', 'comparison', 'output', 'receipt'):
        parser.add_argument(name, type=lambda value: Path(value).resolve())
    parser.add_argument('--manual-reference', action='store_true',
                        help='synchronize the verified manual ghost at the timing line')
    parser.add_argument('--manual-wheel-paths', action='store_true',
                        help='draw the native contact paths and service braking of the manual reference')
    parser.add_argument('--rolling-prefix', type=Path,
                        help='stage the verified run-up and record its rolling sector against the manual lap')
    record(**vars(parser.parse_args()))
