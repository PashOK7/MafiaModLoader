"""Supervise repeated Rust/CUDA Fair Play refinements and native validation."""

import argparse
from concurrent.futures import ThreadPoolExecutor, wait
import json
import math
import msvcrt
import os
from pathlib import Path
import random
import secrets
import subprocess
import sys
import time
from datetime import datetime


ROOT = Path(__file__).resolve().parents[1]
MISSION = 'mise06-autodrom'
TEMPERATURES = (0.85, 1.25, 0.65, 1.55, 1.0, 0.5, 1.75, 1.1)
RETRYABLE = (OSError, ValueError, KeyError, RuntimeError, subprocess.SubprocessError)


def stamp():
    return datetime.now().astimezone().isoformat(timespec='seconds')


def read(path):
    return json.loads(path.read_bytes())


def save(path, data):
    scratch = path.with_name(f'.{path.name}.{os.getpid()}.tmp')
    with scratch.open('w', encoding='utf-8') as stream:
        json.dump(data, stream, indent=2)
        stream.write('\n')
        stream.flush()
        os.fsync(stream.fileno())
    scratch.replace(path)


def tool(name, timeout=25, **params):
    environment = dict(os.environ)
    environment.pop('MML_GAME_DIR', None)
    result = subprocess.run(
        [sys.executable, '-B', ROOT / 'tools/mcp_call.py', name,
         json.dumps({'game': '1.2', **params})],
        cwd=ROOT, env=environment, capture_output=True, timeout=timeout,
    )
    if result.returncode:
        raise RuntimeError(result.stdout.decode('utf-8', 'replace').strip()
                           or result.stderr.decode('utf-8', 'replace').strip())
    return json.loads(result.stdout)


def lab_status(expected):
    lab = next(lab for lab in tool('game_status')['labs'] if lab['game'] == '1.2')
    if Path(lab['dir']).resolve() != expected:
        raise RuntimeError('The configured 1.2 lab changed')
    return lab


def ensure_lab(args, restart=False):
    lab = lab_status(args.lab)
    if restart and lab['running']:
        active = lab_status(args.lab)
        if active['pid'] != lab['pid']:
            raise RuntimeError('The 1.2 lab PID changed before restart')
        tool('game_close', timeout=75)
        lab = lab_status(args.lab)
    if not lab['running']:
        tool('game_launch', timeout=150, wait_s=90, profile=args.profile,
             go='freeride', kind='countryside', police=0, traffic=0,
             pedestrians=0, background=True, fullscreen=False)
    scene = tool('call', method='game')
    if scene['mission_name'] != MISSION:
        tool('restore', timeout=100, timeout_s=75, load=args.restore)
        scene = tool('call', method='game')
    if scene['mission_name'] != MISSION or not scene.get('player'):
        raise RuntimeError('The solo Fair Play scene did not restore')
    mods = tool('call', method='mods.list')
    for name in ('bolt_pair', 'race_ghost'):
        if not any(mod['id'] == name and mod['loaded'] for mod in mods):
            tool('call', method='mod.load', params={'id': name})


def native_result(plan, receipt):
    lap = receipt.get('lap_s')
    speed = receipt.get('start_speed_kmh')
    overlay = receipt.get('overlay', {})
    if (lap is None or speed is None or not math.isfinite(lap) or not math.isfinite(speed)
            or lap <= 0 or speed <= 0 or len(receipt.get('gates', ())) != 52
            or receipt['first_non_asphalt'] is not None or receipt['first_grass_tick'] is not None
            or overlay.get('animated_wheels') != 4 or overlay.get('finished') is not True
            or abs(overlay['start_gate_s'] - receipt['run_up_s']) > 0.016
            or receipt.get('live_recovery', {}).get('errors') != 0):
        return None
    return {'plan': str(plan), 'lap_s': lap, 'entry_kmh': speed}


class Optimizer:
    def __init__(self, args):
        self.args = args
        self.output = args.output
        self.stop = self.output / 'stop'
        self.checkpoint = self.output / 'leaderboard.json'
        if self.checkpoint.exists():
            self.state = read(self.checkpoint)
        else:
            seeds = []
            for policy, receipt in args.ready:
                result = native_result(policy, read(receipt))
                if result is None:
                    raise ValueError(f'Unqualified starting policy: {policy}')
                seeds.append(result)
            seeds.sort(key=lambda item: item['lap_s'])
            self.state = {'best': seeds[0], 'walker': seeds[0], 'seeds': seeds,
                          'fastest_entry': max(seeds, key=lambda item: item['entry_kmh']),
                          'stagnation': 0, 'failures': 0}
            save(self.checkpoint, self.state)
        self.run_info = {}

    def status(self, phase, message, progress=None, announce=True):
        status = {**self.run_info, 'worker_pid': os.getpid(),
                  'supervisor_pid': int(os.environ.get('MML_OPTIMIZER_SUPERVISOR', os.getpid())),
                  'updated': stamp(), 'phase': phase, 'message': message, 'progress': progress,
                  'best': self.state['best'], 'fastest_entry': self.state['fastest_entry']}
        save(self.output / 'status.json', status)
        if announce:
            best = self.state['best']
            fastest = self.state['fastest_entry']
            print(f"[{status['updated'][11:19]}] {message} | best {best['lap_s']:.3f} s"
                  f" @ {best['entry_kmh']:.2f} km/h | fastest clean entry {fastest['entry_kmh']:.2f} km/h",
                  flush=True)

    def execute(self, phase, command, logfile, timeout, environment, report=True, on_progress=None):
        started = time.monotonic()
        heartbeat = started
        with logfile.open('xb') as log:
            process = subprocess.Popen(command, cwd=ROOT, env=environment, stdin=subprocess.DEVNULL,
                                       stdout=log, stderr=subprocess.STDOUT)
            try:
                while process.poll() is None:
                    if self.stop.exists():
                        raise KeyboardInterrupt
                    elapsed = time.monotonic() - started
                    if elapsed >= timeout:
                        raise TimeoutError(f'{phase} exceeded {timeout} seconds')
                    if report and time.monotonic() >= heartbeat:
                        if on_progress is not None:
                            on_progress()
                        marker = environment.get('MML_CUDA_DRIVE_ACTIVITY')
                        limited = marker is not None and Path(marker).is_file()
                        overlap = ' | native validation, CUDA at 50% duty' if limited else ''
                        self.status(phase, f'{phase} #{self.run_info["attempt"]} '
                                    f'T={self.run_info["temperature"]:.2f} {elapsed:.0f}s{overlap}',
                                    progress={'elapsed_s': round(elapsed), 'log': str(logfile),
                                              'native_validation_active': limited})
                        heartbeat = time.monotonic() + 25
                    time.sleep(1)
                return process.returncode
            finally:
                if process.poll() is None:
                    subprocess.run(['taskkill', '/pid', str(process.pid), '/t', '/f'],
                                   capture_output=True, timeout=12)
                    process.wait(timeout=15)

    def attempt(self, index, directory):
        seed = secrets.randbits(63) or 1
        temperature = min(1.8, TEMPERATURES[index % len(TEMPERATURES)]
                          + min(0.35, self.state['stagnation'] * 0.045))
        parents = self.state['seeds']
        parent = (self.state['best'] if index % 5 == 0 else
                  parents[(index // 5) % len(parents)] if index % 5 == 1 else self.state['walker'])
        budget = self.args.long_budget if index % 4 == 0 else self.args.budget
        pending = self.state.get('pending')
        extra = min(120, math.ceil(self.state.get('last_native_s', 138) / 2)) if pending else 0
        wall_budget = min(900, budget + extra)
        self.run_info = {'attempt': index, 'temperature': temperature, 'seed': seed,
                         'parent': parent, 'budget_s': budget, 'wall_budget_s': wall_budget,
                         'directory': str(directory),
                         'native_attempt': pending['attempt'] if pending else None}
        save(directory / 'attempt.json', self.run_info)
        self.status('preflight', f'Refinement #{index}  T={temperature:.2f}  parent {parent["lap_s"]:.3f} s')
        ensure_lab(self.args, restart=self.state['failures'] >= 2)
        environment = dict(os.environ, MML_FLYING_SEARCH_SEED=str(seed),
                           MML_FLYING_SEARCH_TEMPERATURE=str(temperature),
                           MML_FAIR_PLAY_ADAPTIVE_STEERING='timed',
                           MML_FAIR_PLAY_LIVE_RECOVERY='1')
        for key in ('MML_GAME_DIR', 'MML_BENCH_MATCHED_RELEASES', 'MML_BENCH_SECTOR_RELEASES',
                    'MML_CUDA_DRIVE_ACTIVITY'):
            environment.pop(key, None)
        prepared = directory / 'prepared.json'
        racer = [self.args.racer, 'fair-play']
        prepare = [*racer, 'prepare-refinement', parent['plan'], prepared, self.args.image, str(budget)]
        if self.execute('Calibration', prepare, directory / 'calibration.log', 100, environment):
            raise RuntimeError(f'Calibration failed: {directory / "calibration.log"}')
        plan = directory / 'plan.json'
        command = [*racer, 'refine-prepared', prepared, plan, self.args.image, str(wall_budget)]
        search_started = time.monotonic()
        native_error = None
        if pending:
            marker = directory / 'native-active'
            marker.touch(exist_ok=False)
            native_environment = environment.copy()
            environment['MML_CUDA_DRIVE_ACTIVITY'] = str(marker)
            with ThreadPoolExecutor(max_workers=1) as pool:
                native = pool.submit(self.drive, pending, native_environment, marker)

                def collect_native():
                    nonlocal native_error
                    if not native.done() or 'pending' not in self.state:
                        return
                    try:
                        self.state['last_native_s'] = native.result()
                        self.promote(pending)
                    except RETRYABLE as error:
                        native_error = error
                    self.state.pop('pending', None)
                    save(self.checkpoint, self.state)

                try:
                    code = self.execute('CUDA search', command, directory / 'search.log', wall_budget + 120,
                                        environment, on_progress=collect_native)
                finally:
                    wait([native])
                    collect_native()
        else:
            code = self.execute('CUDA search', command, directory / 'search.log', wall_budget + 120, environment)
        if code:
            raise RuntimeError(f'CUDA search failed: {directory / "search.log"}')
        search = read(plan)['cuda_search']
        if (not search['regenerated_opening'] or search['exploration_seed'] != seed
                or abs(search['exploration_temperature'] - temperature) > 1e-5
                or search['timing']['prefix_captures'] or search['timing']['skipped_ticks']):
            raise RuntimeError('Refinement receipt did not prove a fresh standing rollout')
        self.state['pending'] = dict(self.run_info)
        save(directory / 'pipeline.json', {'search_and_validation_s': time.monotonic() - search_started,
                                            'native_attempt': self.run_info['native_attempt'],
                                            'limited_kernel_s': search['timing']['limited_kernel_s'],
                                            'drive_wait_s': search['timing']['drive_wait_s'],
                                            'limited_launches': search['timing']['limited_launches']})
        save(self.checkpoint, self.state)
        if native_error:
            raise native_error
        self.status('queued', f'CUDA plan #{index} ready for native validation, model {search["lap_s"]:.3f} s')

    def drive(self, pending, environment, marker):
        directory = Path(pending['directory'])
        started = time.monotonic()
        try:
            code = self.execute('Native drive',
                [self.args.racer, 'fair-play', 'drive', directory / 'plan.json', directory / 'native.json'],
                directory / 'native.log', 290, environment, report=False)
            save(directory / 'drive.json', {'exit_code': code, 'wall_s': time.monotonic() - started})
            return time.monotonic() - started
        finally:
            marker.unlink(missing_ok=True)

    def promote(self, pending):
        directory = Path(pending['directory'])
        index = pending['attempt']
        receipt_path = directory / 'native.json'
        execution = directory / 'drive.json'
        if not receipt_path.is_file() or not execution.is_file():
            raise RuntimeError(f'Native driver did not finish verification: {directory / "native.log"}')
        receipt = read(receipt_path)
        if read(execution)['exit_code'] and receipt.get('lap_s') is not None:
            raise RuntimeError(f'Native verification failed: {directory / "native.log"}')
        promoted_plan = receipt.get('repaired_plan') or receipt.get('selected_alternative_plan')
        policy = directory / ('validated-plan.json' if promoted_plan else 'plan.json')
        candidate = native_result(policy, receipt)
        self.state['failures'] = 0
        self.state['stagnation'] += 1
        if candidate is None:
            save(self.checkpoint, self.state)
            self.status('rejected', f'Run #{index} rejected after {len(receipt.get("gates", ()))} gates')
            return
        if promoted_plan:
            save(policy, promoted_plan)
        delta = max(0, candidate['lap_s'] - pending['parent']['lap_s'])
        if random.Random(pending['seed']).random() <= math.exp(-delta / (0.60 * pending['temperature'])):
            self.state['walker'] = candidate
        if candidate['lap_s'] < self.state['best']['lap_s']:
            self.state['best'] = candidate
            self.state['stagnation'] = 0
        if candidate['entry_kmh'] > self.state['fastest_entry']['entry_kmh']:
            self.state['fastest_entry'] = candidate
        save(self.checkpoint, self.state)
        self.status('qualified', f'Run #{index} passed in {candidate["lap_s"]:.3f} s'
                    f' @ {candidate["entry_kmh"]:.2f} km/h')

    def run(self):
        pending = self.state.get('pending')
        if pending and (Path(pending['directory']) / 'native.log').exists():
            try:
                self.promote(pending)
            except RETRYABLE as error:
                self.state['failures'] = max(2, self.state['failures'])
                self.status('recovering', str(error))
            self.state.pop('pending', None)
            save(self.checkpoint, self.state)
        attempts = [int(p.name[4:]) for p in self.output.glob('run-*')
                    if p.is_dir() and p.name[4:].isdigit()]
        index = max(attempts, default=0)
        try:
            while not self.stop.exists():
                index += 1
                directory = self.output / f'run-{index:05d}'
                directory.mkdir()
                try:
                    self.attempt(index, directory)
                except RETRYABLE as error:
                    self.state['failures'] += 1
                    save(self.checkpoint, self.state)
                    delay = min(90, 5 * self.state['failures'])
                    self.status('recovering', f'{error} | retry in {delay}s')
                    for _ in range(delay):
                        if self.stop.exists():
                            break
                        time.sleep(1)
        except KeyboardInterrupt:
            self.stop.touch()
        finally:
            self.status('stopped', 'Optimizer stopped')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    path = lambda value: Path(value).resolve()
    for name in ('racer', 'image', 'output', 'lab'):
        parser.add_argument(f'--{name}', type=path, required=True)
    parser.add_argument('--ready', type=path, nargs=2, action='append', required=True,
                        metavar=('PLAN', 'NATIVE_RECEIPT'))
    parser.add_argument('--restore', required=True)
    parser.add_argument('--profile', type=int, default=4)
    parser.add_argument('--budget', type=int, default=275)
    parser.add_argument('--long-budget', type=int, default=545)
    parser.add_argument('--worker', action='store_true', help=argparse.SUPPRESS)
    parser.add_argument('--check-lab', action='store_true')
    args = parser.parse_args()
    if args.check_lab:
        ensure_lab(args)
        print('Fair Play lab ready', flush=True)
        return 0
    args.output.mkdir(parents=True, exist_ok=True)
    if args.worker:
        Optimizer(args).run()
        return 0
    with (args.output / 'optimizer.lock').open('a+b') as lock:
        lock.seek(0)
        msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        import ctypes
        ctypes.windll.kernel32.SetConsoleTitleW('Fair Play optimizer')
        stop = args.output / 'stop'
        environment = dict(os.environ, MML_OPTIMIZER_SUPERVISOR=str(os.getpid()))
        try:
            while not stop.exists():
                code = subprocess.call([sys.executable, '-B', '-u', __file__, *sys.argv[1:], '--worker'],
                                       cwd=ROOT, env=environment)
                if code == 0 or stop.exists():
                    break
                print(f'Worker exited with {code}. Restarting in 10 seconds.', flush=True)
                time.sleep(10)
        except KeyboardInterrupt:
            stop.touch()
    return 0


if __name__ == '__main__':
    sys.exit(main())
