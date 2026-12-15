"""Supervise a serial overnight Rust/CUDA search in the 1.2 racing lab."""

import argparse
import ctypes
import itertools
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import time
import traceback


ROOT = Path(__file__).resolve().parents[2]
FIXTURE = Path(__file__).resolve().parent
BUILD = ROOT / 'build'
REFERENCE = BUILD / 'gear-cap-138'
SURVEY = REFERENCE / 'whole-survey.json'
REQUEST = REFERENCE / 'sub115-cold-request.json'
RACER = BUILD / 'race-gear-tick-137-x64/release/race-rollout.exe'
CUBIN = BUILD / 'resident-gear-cap-138.cubin'
SEED = 583863
GATES = 46
MIN_SEARCH = 20 * 60
FIRST_SEARCH = {'Crazy Horse': 30 * 60}
WINDOW = 10 * 60
MIN_GAIN = .5
MODELS = (
    'Falconer Yellowcar', 'Bolt-Thrower', 'Thor 812 Cabriolet FWD', 'Carrozella C-Otto 4WD',
    'Bolt Truck Flatbed', 'Crazy Horse', 'Caesar 8C 2300 Racing', 'Bolt Ace Tudor', 'HotRod',
    'Lassiter V16 Fordor', 'Bruno Speedster 851', 'Bolt Firetruck', 'Black Dragon 4WD',
    'Bolt Model B Delivery', 'Manta Prototype', 'Schubert Six', 'Mutagen FWD',
    'Trautenberg Racer 4WD', 'Bolt V8 Roadster', 'Bolt Ambulance', 'Celeste Marque 500',
    'Ulver Airstream Fordor', 'Wright Coupe', 'Luciferion FWD',
    'Silver Fletcher', 'Lassiter V16 Charon', 'Speedee 4WD', 'Guardian Terraplane Coupe',
    'Manta Taxi FWD', 'Flame Spear 4WD',
)


class StopRequested(Exception):
    pass


def read(path):
    return json.loads(path.read_bytes())


def save(path, value):
    temporary = path.with_name(path.name + '.tmp')
    with temporary.open('w', encoding='utf-8') as file:
        json.dump(value, file, ensure_ascii=True, allow_nan=False, separators=(',', ':'))
        file.flush()
        os.fsync(file.fileno())
    for attempt in range(5):
        try:
            os.replace(temporary, path)
            return
        except PermissionError:
            if attempt == 4:
                raise
            time.sleep(.05)


def model_time(path):
    result = read(path)
    times = result.get('times_s', [])
    if (times and all(math.isfinite(t) and t > 0 for t in times)
            and all(key in result for key in ('road', 'edges', 'plan', 'launch'))):
        return times[0]
    return None


def plateau(history, elapsed, minimum):
    if elapsed < minimum:
        return False
    if not history:
        return True
    earlier = [value for at, value in history if at <= elapsed - WINDOW]
    return bool(earlier and earlier[-1] - history[-1][1] < MIN_GAIN)


def native_result(receipt):
    record, = read(receipt)
    result, = record['results']
    if (record.get('calibration_release_matched') and record.get('feedback_backend') == 'rust'
            and not record['pair_contacts'] and not result['gear_refused'] and result['gates'] == GATES
            and result['first_grass_tick'] is None and 'time_s' in result):
        return result['time_s']
    return None


def drive_args(car, plan, calibration, receipt, deadline):
    return [sys.executable, '-u', FIXTURE / 'bolt_fleet.py', receipt, '1', '--long-route', SURVEY,
            '--sport', '--car', car, '--cold-result', plan, '--calibration-release', calibration / 'release.json',
            '--settle-seed', SEED, '--secondary', '--deadline', deadline]


class Queue:
    def __init__(self, directory):
        self.directory = directory
        self.status = directory / 'status.json'
        self.state = read(self.status) if self.status.exists() else {'cars': {}}
        self.state.update(pid=os.getpid(), state='running', queue=list(MODELS),
                          first_search_seconds=FIRST_SEARCH, phase='starting')

    def publish(self, **updates):
        self.state.update(updates, updated=time.strftime('%Y-%m-%dT%H:%M:%S%z'))
        save(self.status, self.state)

    def stop_check(self):
        if (self.directory / 'STOP').exists():
            raise StopRequested

    def command(self, args, folder, label, limit, *, source=None, output=None, elapsed=None):
        self.stop_check()
        print(f'{time.strftime("%H:%M:%S")} {folder.name} {label}', flush=True)
        out = output or folder / f'{label}.stdout'
        with out.open('xb') as stdout, (folder / f'{label}.stderr').open('xb') as stderr:
            request = source.open('rb') if source else None
            try:
                child = subprocess.Popen([str(arg) for arg in args], cwd=ROOT,
                                         stdin=request or subprocess.DEVNULL, stdout=stdout, stderr=stderr,
                                         creationflags=subprocess.CREATE_NO_WINDOW)
                started = time.monotonic()
                while child.poll() is None:
                    duration = time.monotonic() - started
                    self.publish(phase=label, child_pid=child.pid, step_wall_s=round(duration, 1),
                                 search_wall_s=round(elapsed + duration, 1) if elapsed is not None
                                 else self.state.get('search_wall_s', 0))
                    if (self.directory / 'STOP').exists():
                        if elapsed is None:
                            # Let native scripts reach their exact-PID finally blocks.
                            self.publish(state='stopping')
                        else:
                            child.terminate()
                            child.wait()
                            raise StopRequested
                    if duration >= limit:
                        subprocess.run(['taskkill.exe', '/PID', str(child.pid), '/T', '/F'],
                                       capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW, timeout=15)
                        child.wait(timeout=15)
                        raise TimeoutError(f'{label} exceeded {limit:.0f} seconds')
                    time.sleep(min(2, max(.05, limit - duration)))
                if child.returncode:
                    detail = (folder / f'{label}.stderr').read_bytes()[-3000:].decode('utf-8', errors='replace')
                    raise RuntimeError(f'{label} exited {child.returncode}: {detail.strip()}')
            finally:
                if request:
                    request.close()
                self.publish(child_pid=None)

    def calibrate(self, car, folder, work):
        calibration = folder / 'calibration'
        if not (calibration / 'release.json').exists():
            self.command([sys.executable, '-u', FIXTURE / 'export_fleet_calibration.py',
                          SURVEY, REQUEST, calibration, '--car', car, '--seed', SEED, '--smoke'],
                         work, 'native-preflight', 240)
        release = read(calibration / 'release.json')
        if release['car'] != car or release['settle_seed'] != SEED or not release.get('smoke'):
            raise ValueError(f'invalid calibration for {car}')
        return calibration, release

    def validate(self, car, calibration, work, plan, elapsed, entry):
        only_plan = read(plan)
        timed = [edit[8]['tick'] for edit in only_plan['plan'] if len(edit) > 8 and isinstance(edit[8], dict)]
        deadline = min(192, max(model_time(plan) + 12, (max(timed, default=0) + 1) * .016))
        folder = work / f'native-{len(entry.get("native_attempts", [])) + 1:03}'
        folder.mkdir()
        receipt, trace = folder / 'receipt.json', folder / 'trace.json'
        args = drive_args(car, plan, calibration, receipt, deadline)
        args += ['--diagnostic-traces', trace, '--diagnostic-lanes', '0']
        self.publish(search_wall_s=round(elapsed, 1))
        self.command(args, folder, 'native-full-route', 360)
        value = native_result(receipt)
        entry.setdefault('native_attempts', []).append(dict(plan=str(plan), time_s=value, receipt=str(receipt)))
        best = entry.get('native')
        if value is not None and (best is None or value < best['time_s']):
            witness = folder / 'ghost.json'
            save(witness, read(trace)['0'])
            entry['native'] = dict(time_s=value, plan=str(plan), receipt=str(receipt), ghost=str(witness),
                                   calibration=str(calibration))
        self.publish()

    def visit(self, index, number):
        self.stop_check()
        car = MODELS[index]
        folder = self.directory / f'{index + 1:02}'
        work = folder / f'visit-{number:03}'
        work.mkdir(parents=True)
        entry = self.state['cars'].setdefault(car, {})
        resuming = entry.get('state') == 'active' and self.state.get('car') == car
        elapsed = self.state.get('search_wall_s', 0.) if resuming else 0.
        minimum = (entry.get('minimum_search_s', FIRST_SEARCH.get(car, MIN_SEARCH)) if resuming
                   else FIRST_SEARCH.get(car, MIN_SEARCH) if number == 1 else MIN_SEARCH)
        entry.update(state='active', visit=number, minimum_search_s=minimum)
        entry.pop('error', None)
        self.publish(car=car, position=index + 1, visit=number, search_wall_s=elapsed, phase='preflight')
        calibration, release = self.calibrate(car, folder, work)
        entry.update(smoke=release['smoke'], model=release['model'])
        self.publish()
        self.stop_check()
        request, scene = calibration / 'request.json', calibration / 'scene.json'
        incumbent = Path(entry['plan']) if entry.get('plan') else None
        if index == 0 and incumbent is None:
            previous = BUILD / 'falconer-material-calibration-131'
            if release['release'] == read(previous / 'release.json')['release']:
                incumbent = REFERENCE / 'sub115-last-selected.json'
                receipt = REFERENCE / 'sub115-native.json'
                witness = folder / 'reference-ghost.json'
                save(witness, read(REFERENCE / 'sub115-trace.json')['0'])
                if value := native_result(receipt):
                    entry['native'] = dict(time_s=value, plan=str(incumbent), receipt=str(receipt),
                                           ghost=str(witness), calibration=str(calibration))
        history = entry.get('history', []) if resuming else []
        if not history and incumbent:
            history = [(elapsed, model_time(incumbent))]
        entry['history'] = history
        consecutive_errors = 0
        draft = None
        last_native = None
        rejections = 0
        if incumbent:
            entry.update(plan=str(incumbent), predicted_s=history[-1][1])
            self.publish()
        for attempt in itertools.count(1):
            self.stop_check()
            if plateau(history, elapsed, minimum):
                if incumbent and incumbent != last_native and (entry.get('native') or rejections < 3):
                    self.validate(car, calibration, work, incumbent, elapsed, entry)
                entry['state'] = ('complete' if entry.get('native') else
                                  'no-native-qualifier' if incumbent else 'no-path')
                entry['search_wall_s'] = round(elapsed, 1)
                self.publish()
                return
            started = time.monotonic()
            candidate = work / f'{attempt:03}.json'
            source = None
            if incumbent:
                group = (24, 32, 40, 48, 56, 64, 72)[(attempt + number - 2) % 7]
                gap = (80, 62, 105, 72, 91, 119, 55, 83, 96, 68, 111)[(attempt * 3 + number - 4) % 11]
                stage = 'refine'
                args = ['route-record-search', scene, request, incumbent, 3, CUBIN, group, gap, .10, '.99,.985']
                limit = 270
            elif attempt % 3 == 1:
                stage = 'cold'
                limit = min(340, minimum - elapsed)
                if limit < 55:
                    args = ['route-robust-line', scene, request, draft or '-', CUBIN, .10, '1,.99,.985', 4]
                else:
                    args = ['route-cold-budget', scene, min(270, int(limit - 25)), CUBIN, 32]
                    source = request
            else:
                stage = 'qualify'
                args = ['route-robust-line', scene, request, (draft if attempt % 3 == 2 else None) or '-',
                        CUBIN, .10, '1,.99,.985', 6 if attempt % 3 == 2 else 9]
                limit = min(330, minimum - elapsed)
            if limit <= 1:
                elapsed = minimum
                continue
            try:
                self.command([RACER, *args], work, f'{stage}-{attempt:03}', limit,
                             source=source, output=candidate, elapsed=elapsed)
                consecutive_errors = 0
            except (RuntimeError, TimeoutError) as error:
                print(f'{car}: {error}', flush=True)
                consecutive_errors += 1
                elapsed += time.monotonic() - started
                no_path = 'did not find a qualifying line' in str(error)
                if no_path or isinstance(error, TimeoutError):
                    consecutive_errors = 0
                elif consecutive_errors >= 3 and elapsed < minimum:
                    raise
                continue
            elapsed += time.monotonic() - started
            if source:
                draft = candidate
                continue
            value = model_time(candidate)
            if value is None or (history and value >= history[-1][1] - 1e-6):
                continue
            incumbent = candidate
            history.append((elapsed, value))
            entry.update(plan=str(candidate), predicted_s=value, search_wall_s=round(elapsed, 1))
            self.publish()
            best = entry.get('native')
            if (best is None and rejections < 3) or (best and value < best['time_s'] - .20
                                                     and elapsed >= 300 + 300 * rejections):
                self.validate(car, calibration, work, candidate, elapsed, entry)
                last_native = candidate
                rejections += 1

    def run(self):
        if not ctypes.windll.kernel32.SetThreadExecutionState(0x80000001):
            print('Could not hold the system awake', flush=True)
        self.publish()
        try:
            self.schedule()
        except (StopRequested, KeyboardInterrupt):
            self.publish(state='stopped', phase='stopped')
        finally:
            ctypes.windll.kernel32.SetThreadExecutionState(0x80000000)

    def schedule(self):
        def process(index):
            car = MODELS[index]
            number = self.state['cars'].get(car, {}).get('visit', 0) + 1
            try:
                self.visit(index, number)
            except (StopRequested, KeyboardInterrupt):
                raise
            except Exception as error:
                traceback.print_exc()
                entry = self.state['cars'].setdefault(car, {})
                entry.update(state='skipped', visit=number, error=str(error))
                self.publish(phase='skipped')

        for index, car in enumerate(MODELS):
            if self.state['cars'].get(car, {}).get('state') in (None, 'active'):
                process(index)
        for index in itertools.cycle((0, 1)):
            started = time.monotonic()
            process(index)
            while time.monotonic() - started < 30:
                self.stop_check()
                time.sleep(2)


def record_view(folder, results, car):
    expected, witness = results[car]
    calibration = Path(witness['calibration'])
    folder.mkdir()
    deadline = min(192, max(value for value, _ in results.values()) + 6)
    receipt = folder / 'receipt.json'
    video = folder / 'fleet.mp4'
    args = drive_args(car, witness['plan'], calibration, receipt, deadline)
    args += ['--video', '--video-output', video, '--video-encoder', 'h264_nvenc',
             '--resolution', '1920', '1080', '--capture-every', '2', '--audio',
             '--planned-request', calibration / 'request.json', '--overlay-scene', calibration / 'scene.json',
             '--racer', RACER]
    ghosts = [item for name, item in results.items() if name != car]
    for _, ghost in ghosts:
        args += ['--ghost', ghost['ghost']]
    print(f'Camera on {car} with {len(ghosts)} synchronized ghosts', flush=True)
    subprocess.run([str(arg) for arg in args], cwd=ROOT, check=True)
    measured = native_result(receipt)
    record, = read(receipt)
    if (not video.is_file() or measured is None or abs(measured - expected) > .016
            or record['ghosts']['times_s'] != [value for value, _ in ghosts]):
        raise RuntimeError(f'{car} did not reproduce its archived race ({measured} vs {expected})')
    return video


def cut_views(folder, videos, finish):
    frame_s = .032
    font = (Path(os.environ['SystemRoot']) / 'Fonts/arial.ttf').as_posix().replace(':', r'\:')
    # Every source starts on the same release tick and advances two ticks per frame.
    switches = [round(finish * i / (len(videos) * frame_s)) for i in range(len(videos))]
    boundaries = switches + [math.ceil(finish / frame_s) + 8]
    args = ['ffmpeg', '-hide_banner', '-loglevel', 'error', '-n']
    filters, streams = [], []
    for index, (car, video) in enumerate(videos):
        args += ['-i', str(video)]
        start, end = boundaries[index:index + 2]
        begin_s, end_s = start * frame_s, end * frame_s
        fade = (f',afade=t=in:d=0.035' if index else '')
        if index < len(videos) - 1:
            fade += f',afade=t=out:st={end_s - begin_s - .035:.6f}:d=0.035'
        filters.extend([
            f'[{index}:v]trim=start_frame={start}:end_frame={end},setpts=PTS-STARTPTS,'
            f"drawtext=fontfile='{font}':text={car}:fontsize=32:fontcolor=white:"
            f'box=1:boxcolor=0x101827@0.78:boxborderw=12:x=28:y=26[v{index}]',
            f'[{index}:a]atrim=start={begin_s:.6f}:end={end_s:.6f},asetpts=PTS-STARTPTS{fade}[a{index}]',
        ])
        streams.append(f'[v{index}][a{index}]')
    filters.append(''.join(streams) + f'concat=n={len(videos)}:v=1:a=1[v][a]')
    candidate = folder / 'fleet-multicam-unverified.mp4'
    output = folder / 'fleet-multicam.mp4'
    subprocess.run(args + ['-filter_complex_threads', '2', '-filter_complex', ';'.join(filters),
                           '-map', '[v]', '-map', '[a]', '-c:v', 'h264_nvenc', '-preset', 'p5',
                           '-tune', 'hq', '-rc', 'vbr', '-cq', '18', '-b:v', '0', '-pix_fmt', 'yuv420p',
                           '-c:a', 'aac', '-b:a', '192k', '-movflags', '+faststart', str(candidate)],
                   cwd=ROOT, check=True)
    subprocess.run(['ffmpeg', '-hide_banner', '-v', 'error', '-xerror', '-threads', '2',
                    '-i', str(candidate), '-f', 'null', '-'], cwd=ROOT, check=True)
    if output.exists():
        raise FileExistsError(output)
    candidate.rename(output)
    save(folder / 'edit.json', [{'camera': car, 'start_s': start * frame_s, 'end_s': end * frame_s}
                                for (car, _), start, end in zip(videos, boundaries[:-1], boundaries[1:], strict=True)])
    print(output, flush=True)


def render(directory, cameras):
    state = read(directory / 'status.json')
    if state['state'] != 'stopped':
        raise RuntimeError('stop the search and let the current native check finish before filming')
    results = {car: (seconds, witness) for seconds, car, witness in
               sorted((row['native']['time_s'], car, row['native']) for car, row in state['cars'].items()
                      if 'native' in row)}
    if not results:
        raise RuntimeError('there are no clean native runs to film')
    folder = directory / f'film-{time.strftime("%Y%m%d-%H%M%S")}'
    if not cameras:
        car = next(iter(results))
        video = record_view(folder, results, car)
        measured = native_result(folder / 'receipt.json')
        if any(measured > value for name, (value, _) in results.items() if name != car):
            raise RuntimeError(f'the camera car did not win the recorded race ({measured})')
        print(video)
        return
    if len(cameras) < 2 or len(set(cameras)) != len(cameras) or any(car not in results for car in cameras):
        raise ValueError('a multi-camera recording needs distinct cars with verified finishes')
    finish = results[cameras[-1]][0]
    for i, car in enumerate(cameras[:-1], 1):
        if results[car][0] <= finish * i / len(cameras) + .032:
            raise ValueError(f'{car} finishes before its scheduled cut')
    folder.mkdir()
    videos = [(car, record_view(folder / f'{index:02}', results, car))
              for index, car in enumerate(cameras, 1)]
    cut_views(folder, videos, finish)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('run', 'stop', 'status', 'render'))
    parser.add_argument('directory', type=Path)
    parser.add_argument('--camera', action='append', default=[], help='verified car to film in montage order')
    args = parser.parse_args()
    directory = args.directory.resolve()
    if args.action == 'status':
        print(json.dumps(read(directory / 'status.json'), indent=2))
    elif args.action == 'stop':
        (directory / 'STOP').touch()
    elif args.action == 'render':
        render(directory, args.camera)
    else:
        directory.mkdir(parents=True, exist_ok=True)
        lock = directory / 'RUNNING'
        with lock.open('x', encoding='ascii') as file:
            file.write(str(os.getpid()))
        try:
            Queue(directory).run()
        finally:
            lock.unlink()


if __name__ == '__main__':
    main()
