"""Resume a fixed-step search for faster powered Bolt-Thrower schedules."""
import argparse
from collections import OrderedDict
from concurrent.futures import ProcessPoolExecutor
from contextlib import nullcontext
from dataclasses import dataclass
from hashlib import sha256
import json
import math
import os
from pathlib import Path
import pickle
import random
import subprocess
import tempfile
from time import perf_counter

import numpy as np

from asphalt_sector import FINISH, LINE, ROOT, planar
from contact_rollout import SampledAsphaltRoughness


STEP_MS = 16
SEEDS = (583863, 993749)
NAME = '1.2-Bolt-Thrower.json'
REPLAY_LIMIT = 256
MIN_GAIN = .0005
CHECKPOINT_INTERVAL = 16
SCORE_CACHE_LIMIT = 256


@dataclass(frozen=True)
class Schedule:
    steering: tuple
    shifts: tuple

    @classmethod
    def from_segments(cls, segments):
        steering, shifts = [], []
        for segment in segments:
            held = segment['held']
            pressed = segment.get('pressed', {})
            if segment['ms'] != STEP_MS or held.get('Accelerate') != 1 or (
                    set(held) - {'Accelerate', 'Steer Left', 'Steer Right'}) or (
                    set(pressed) - {'Gear Up'}):
                raise ValueError('expected full throttle, sequential upshifts and 16 ms steps')
            if pressed.get('Gear Up'):
                shifts.append(len(steering))
            direction = held.get('Steer Right', 0.) - held.get('Steer Left', 0.)
            steering.extend([direction] * segment['ticks'])
        if not steering or not shifts:
            raise ValueError('expected a powered manual schedule')
        return cls(tuple(steering), tuple(shifts))

    def segments(self):
        segments = []
        for tick, steering in enumerate(self.steering):
            shift = tick in self.shifts
            if segments and not shift and steering == self.steering[tick - 1]:
                segments[-1]['ticks'] += 1
            else:
                segment = {'ticks': 1, 'ms': STEP_MS, 'held': {'Accelerate': 1.,
                           'Steer Left': max(0., -steering), 'Steer Right': max(0., steering)}}
                if shift:
                    segment['pressed'] = {'Gear Up': 1}
                segments.append(segment)
        return segments


def perturb(schedule, first_shift_delta=0, centre=0, radius=0, amplitude=0., third=None):
    shifts = list(schedule.shifts)
    shifts[0] += first_shift_delta
    if third is not None:
        shifts = [shifts[0], third]
    if (shifts[0] < 8 or shifts[-1] >= len(schedule.steering) or
            any(right - left < 60 for left, right in zip(shifts, shifts[1:]))):
        return None
    steering = schedule.steering
    if amplitude:
        steering = list(steering)
        for tick in range(0, len(steering), 4):
            distance = abs(tick - centre)
            if distance < radius:
                delta = amplitude * (.5 + .5 * math.cos(math.pi * distance / radius))
                for i in range(tick, min(tick + 4, len(steering))):
                    steering[i] = max(-1., min(1., steering[i] + delta))
    result = Schedule(tuple(steering), tuple(shifts))
    return result if len(result.segments()) <= REPLAY_LIMIT else None


def _scan(snapshot, schedule, seed, prefix=None, capture=()):
    if prefix is None:
        model = pickle.loads(snapshot)
        model.roughness = SampledAsphaltRoughness(model.roughness, seed)
        start = loaded_misses = 0
        previous = finish = None
    else:
        model, start, previous, finish, loaded_misses = pickle.loads(prefix)
    checkpoints = {}
    finish_point = LINE.point(FINISH)
    for tick in range(start, len(schedule.steering)):
        if tick in capture:
            checkpoints[tick] = pickle.dumps((model, tick, previous, finish, loaded_misses),
                                              protocol=pickle.HIGHEST_PROTOCOL)
        selected, engaged = int(model.power.selected[0]), int(model.power.gear[0])
        shift = tick in schedule.shifts
        if shift and (selected != engaged or selected >= model.power.max_gear):
            return None, checkpoints
        model.step(schedule.steering[tick], 1., int(shift), STEP_MS / 1000)
        loaded_misses += int(np.count_nonzero(model.contacts.load <= 0))
        if loaded_misses > 8:
            return None, checkpoints
        if finish is not None:
            continue
        position = planar(model.position)
        if previous is None and math.dist(finish_point, position) > 8.:
            continue
        progress = LINE.project(position)[0]
        if previous is not None and previous < FINISH <= progress:
            finish = float((tick + (FINISH - previous) / (progress - previous)) * STEP_MS / 1000)
        previous = progress
    return finish, checkpoints


def evaluate(snapshot, schedule, seed, prefix=None):
    return _scan(snapshot, schedule, seed, prefix)[0]


def shared_ticks(reference, candidate):
    span = min(len(reference.steering), len(candidate.steering))
    steering = next((i for i, (a, b) in enumerate(zip(reference.steering, candidate.steering)) if a != b), span)
    shifting = min(set(reference.shifts) ^ set(candidate.shifts), default=span)
    return min(steering, shifting)


def evaluate_neighborhood(pool, snapshot, schedules, seed, cache):
    incumbent, *challengers = schedules
    if seed not in cache:
        reference, checkpoints = pool.submit(
            _scan, snapshot, incumbent, seed, capture=range(0, len(incumbent.steering), CHECKPOINT_INTERVAL)).result()
        cache[seed] = reference, checkpoints, OrderedDict()
    reference, checkpoints, scores = cache[seed]
    jobs = {}
    results = {}
    for candidate in challengers:
        if candidate in scores:
            results[candidate] = scores[candidate]
            scores.move_to_end(candidate)
            continue
        # Checkpoints describe the state before the indexed tick.
        shared = shared_ticks(incumbent, candidate)
        tick = shared - shared % CHECKPOINT_INTERVAL
        prefix = checkpoints.get(tick)
        jobs[candidate] = pool.submit(evaluate, snapshot if prefix is None else None, candidate, seed, prefix)
    for candidate, job in jobs.items():
        results[candidate] = scores[candidate] = job.result()
        if len(scores) > SCORE_CACHE_LIMIT:
            scores.popitem(last=False)
    return [reference, *(results[candidate] for candidate in challengers)]


def neighborhood(schedule, generation):
    if generation % 6 == 0:
        for delta in (-48, -32, -20, -12, -6, -3, -1, 1, 3, 6, 12, 20, 32, 48):
            yield perturb(schedule, first_shift_delta=delta)
        for third in (520, 595, 670, 715):
            yield perturb(schedule, third=third)
    else:
        for delta in (-4, -2, -1, 1, 2, 4):
            yield perturb(schedule, first_shift_delta=delta)
    if len(schedule.shifts) > 1:
        yield Schedule(schedule.steering, schedule.shifts[:1])
    rng = random.Random(314159 + generation)
    for centre in (588, 634, 679, 724):
        for amplitude in (-.016, .016):
            yield perturb(schedule, centre=centre, radius=44, amplitude=amplitude)
    for centre in (634, 679, 724):
        for amplitude in (-.008, .008):
            yield perturb(schedule, centre=centre, radius=44, amplitude=amplitude)
    for _ in range(12):
        yield perturb(schedule, first_shift_delta=rng.choice((-8, -4, -2, -1, 0, 1, 2, 4, 8)),
                      centre=rng.randrange(490, 754, 4), radius=rng.randrange(24, 112, 4),
                      amplitude=rng.choice((-.024, -.012, -.006, .006, .012, .024)))


def atomic_json(path, record, expected):
    with tempfile.NamedTemporaryFile(mode='w', encoding='utf-8', dir=path.parent, delete=False) as handle:
        temporary = Path(handle.name)
    try:
        temporary.write_text(json.dumps(record, indent=2, allow_nan=False), encoding='utf-8')
        current = path.read_bytes() if path.exists() else None
        if current != expected:
            raise RuntimeError(f'checkpoint changed independently: {path}')
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


def rust_scores(scenes, index, schedules, workers):
    exe = Path(ROOT) / 'build/race-rust/release/race-rollout.exe'
    request = [dict(controls=item.steering, shifts=item.shifts) for item in schedules]
    process = subprocess.run([str(exe), 'batch', str(scenes[index]), str(workers)],
                             input=json.dumps(request, allow_nan=False), text=True, capture_output=True, check=True)
    scores = json.loads(process.stdout)
    if len(scores) != len(schedules) or any(value is not None and not math.isfinite(value) for value in scores):
        raise RuntimeError('incomplete or invalid Rust batch result')
    return scores


def rust_scenes(snapshots, reference, schedule, output):
    from export_rust_rollout import export

    output.mkdir(parents=True, exist_ok=True)
    scenes = []
    for seed, snapshot in zip(SEEDS, snapshots, strict=True):
        path = output / f'{seed}.json'
        data = export(snapshot, reference, schedule, seed)
        if path.exists():
            if json.loads(path.read_bytes()) != json.loads(json.dumps(data)):
                raise RuntimeError(f'Rust scene changed independently: {path}')
        else:
            atomic_json(path, data, None)
        scenes.append(path)
    return scenes


def native_attempt(runner, backup, env, seed):
    started = perf_counter()
    process = subprocess.run(['pwsh', '-NoProfile', '-File', str(runner), '-PreviousEvidence', str(backup)],
                             cwd=ROOT, env=env, text=True, errors='replace',
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(process.stdout, end='', flush=True)
    elapsed = perf_counter() - started
    evidence = next((Path(line.strip()) / NAME for line in process.stdout.splitlines()
                     if Path(line.strip()).name.startswith('bolt-controlled-live-') and
                     (Path(line.strip()) / NAME).is_file()), None)
    if evidence is None:
        if 'ToolError: unable to create the force receipt' in process.stdout:
            return {'seed': seed, 'wall_s': elapsed,
                    'inconclusive': 'the native force probe could not create its receipt'}, process.returncode
        raise RuntimeError(f'native comparison did not produce a receipt ({process.returncode})')
    receipt = json.loads(evidence.read_text(encoding='utf-8'))
    grass_ticks = [[i for i, row in enumerate(trace, 1) if row['grass_wheels_mask']]
                   for trace in receipt['traces']]
    return {'seed': seed, 'wall_s': elapsed, 'receipt': str(evidence), 'reference': receipt['reference'],
            'candidate': receipt['replay'], 'grass_ticks': grass_ticks}, process.returncode


def native_compare(proposal, reference):
    runner = Path(ROOT) / 'build/run-bolt-rotation-ab.ps1'
    video = Path(ROOT) / 'build/sector-measurement.mp4'
    fingerprint = sha256(video.read_bytes()).hexdigest()
    backup = proposal.parents[2] / 'video-history' / fingerprint
    backup.mkdir(parents=True, exist_ok=True)
    attempts = []
    for seed in SEEDS:
        env = {key: value for key, value in os.environ.items()
               if not key.startswith('BOLT_') or key == 'BOLT_FIXED_SETTLE'}
        env.update(BOLT_BUILD='1.2', BOLT_ROTATION_ONLY='1', BOLT_WHEEL_SEED=str(seed),
                   BOLT_SCHEDULE=str(reference.parent), BOLT_COMPARISON_SCHEDULE=str(proposal.parent),
                   BOLT_REQUIRE_GAIN=str(MIN_GAIN), BOLT_VERIFY_ONLY='1')
        # The wrapper archives the current MP4 once and restores temporary lab settings per invocation.
        for retry in range(2):
            print(f'native verification for {proposal.parent.name}, wheel stream {seed}, attempt {retry + 1}', flush=True)
            attempt, exit_code = native_attempt(runner, backup, env, seed)
            attempts.append(attempt)
            if 'receipt' not in attempt:
                continue
            baseline, candidate, grass_ticks = (attempt[key] for key in ('reference', 'candidate', 'grass_ticks'))
            if 'rejected' not in baseline and not grass_ticks[0]:
                break
            attempt['inconclusive'] = 'reference did not complete a clean run'
        else:
            print(f'no conclusive comparison for wheel stream {seed}; keep the incumbent and continue', flush=True)
            return False, attempts
        if 'rejected' in candidate or grass_ticks[1] or baseline['total_s'] - candidate['total_s'] < MIN_GAIN:
            return False, attempts
        if exit_code:
            raise RuntimeError(f'native measurements passed but the runner failed ({exit_code})')
    return True, attempts


def search(evidence, reference, output, rounds, workers, native=False, model='rust'):
    reference, output = reference.resolve(), output.resolve()
    if reference.name != NAME:
        raise ValueError(f'reference must be named {NAME}')
    reference_bytes = reference.read_bytes()
    original = Schedule.from_segments(json.loads(reference_bytes)['segments'])
    snapshots = [(folder / '1_2-1.pkl').read_bytes() for folder in evidence]
    fingerprint = sha256(b''.join(sha256(data).digest() for data in [reference_bytes, *snapshots])).hexdigest()
    output.mkdir(parents=True, exist_ok=True)
    checkpoint = output / 'checkpoint.json'
    encoded = checkpoint.read_bytes() if checkpoint.exists() else None
    state = json.loads(encoded) if encoded is not None else {
        'input': fingerprint, 'generation': 0, 'transmission': 'manual', 'segments': original.segments(),
        'native': native}
    if state['input'] != fingerprint or state.get('native', False) != native:
        raise ValueError('this checkpoint belongs to other reference/snapshot inputs or verification mode')
    incumbent = Schedule.from_segments(state['segments'])
    rejected = set(state.get('rejected_candidates', ()))
    actual_reference = Path(state['winner_file']) if 'winner_file' in state else reference

    scenes = rust_scenes(snapshots, reference, original, output / 'rust-scenes' / fingerprint) if model == 'rust' else None
    print(f'resuming at checkpoint {state["generation"]} with {model} model', flush=True)
    with (ProcessPoolExecutor(workers) if scenes is None else nullcontext()) as pool:
        model_cache = {}
        def evaluate_many(candidates, index):
            if scenes is not None:
                return rust_scores(scenes, index, candidates, workers)
            return evaluate_neighborhood(pool, snapshots[index], candidates, SEEDS[index], model_cache)

        completed = 0
        while not rounds or completed < rounds:
            if (output / 'stop.request').exists():
                print('stop.request found; saved incumbent and left the lab idle', flush=True)
                return
            generation = state['generation']
            candidates = list(dict.fromkeys(item for item in neighborhood(incumbent, generation)
                                            if item is not None and item != incumbent))
            identities = {item: sha256(json.dumps(item.segments()).encode()).hexdigest() for item in candidates}
            candidates = [item for item in candidates if identities[item] not in rejected]
            candidates.insert(0, incumbent)
            first = evaluate_many(candidates, 0)
            viable = sorted((i for i in range(1, len(first)) if first[i] is not None), key=first.__getitem__)[:8]
            second = dict(zip([0, *viable], evaluate_many([candidates[i] for i in [0, *viable]], 1), strict=True))
            base = [first[0], second[0]]
            if None in base:
                raise RuntimeError('the incumbent is infeasible in one modeled stream')
            ranked = sorted((max(first[i], second[i]), i) for i in viable if second[i] is not None)
            accepted = [(worst, i) for worst, i in ranked
                        if all(a - b >= MIN_GAIN for a, b in zip(base, (first[i], second[i]), strict=True))]
            index = 0
            validation = []
            for rank, (_, option) in enumerate(accepted[:4], 1):
                proposal = output / f'round-{generation + 1:04d}' / str(rank)
                proposal.mkdir(parents=True, exist_ok=True)
                candidate_file = proposal / NAME
                proposal_data = {'transmission': 'manual', 'segments': candidates[option].segments(),
                                 'simulated_s': [first[option], second[option]], 'previous_s': base,
                                 'shift_ticks': list(candidates[option].shifts)}
                if candidate_file.exists():
                    if json.loads(candidate_file.read_bytes()) != proposal_data:
                        raise RuntimeError(f'proposal changed independently: {candidate_file}')
                else:
                    atomic_json(candidate_file, proposal_data, None)
                if native:
                    faster, attempts = native_compare(candidate_file, actual_reference)
                    validation.append({'file': str(candidate_file), 'promoted': faster, 'runs': attempts})
                    if not faster:
                        rejected.add(identities[candidates[option]])
                        continue
                    rejected.clear()
                    state['winner_receipt'] = attempts[-1]['receipt']
                if index == 0:
                    index = option
                    actual_reference = candidate_file
                    state['winner_file'] = str(candidate_file)
                if native:
                    break
            incumbent = candidates[index]
            if index:
                model_cache.clear()
            state.update(generation=generation + 1, segments=incumbent.segments(),
                         simulated_s=[first[index], second[index]], previous_s=base,
                         shift_ticks=incumbent.shifts, tested=len(candidates), native_validation=validation, model=model,
                         rejected_candidates=sorted(rejected))
            atomic_json(checkpoint, state, encoded)
            encoded = checkpoint.read_bytes()
            print(generation + 1, 'checked', len(candidates), 'reference', base, 'proposed',
                  state['simulated_s'], 'shifts', incumbent.shifts, flush=True)
            completed += 1


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--evidence', type=Path, nargs=2, required=True, metavar=('STREAM_A', 'STREAM_B'))
    parser.add_argument('--reference', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--rounds', type=int, default=1, help='rounds this invocation, or 0 until stopped')
    parser.add_argument('--jobs', type=int, default=8)
    parser.add_argument('--model', choices=('rust', 'python'), default='rust')
    parser.add_argument('--native', action='store_true', help='require two clean native wins and save both receipts')
    parser.add_argument('--native-ghost', type=Path, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.rounds < 0 or args.jobs < 1:
        parser.error('rounds must be nonnegative and jobs must be positive')
    search(args.evidence, args.reference, args.output, args.rounds, args.jobs,
           args.native or args.native_ghost is not None, args.model)
