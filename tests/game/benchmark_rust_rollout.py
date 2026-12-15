"""Measure Rust rollout kernels and check every captured state against NumPy."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import pickle
from statistics import median
from time import perf_counter

import numpy as np

from improve_bolt import Schedule, SEEDS, STEP_MS
from contact_rollout import SampledAsphaltRoughness
import race_rust


def fingerprint(model):
    state = sha256()
    samples = (model.position, model.centre, model.axes, model.velocity, model.angular_velocity, model.steer_angle,
               *(getattr(model.power, name, None) for name in
                 ('speed', 'rpm', 'gear', 'selected', 'clutch', 'launching', 'launch_clutch', 'pending', 'recovery',
                  'wait', 'lug', 'throttle', 'brake', 'residual')),
               *vars(model.contacts).values(), *vars(model.roughness.phase).values(), model.roughness.states)
    for sample in samples:
        if sample is None:
            state.update(b'none')
            continue
        array = np.asarray(sample)
        state.update(array.dtype.str.encode())
        state.update(array.tobytes())
    return state.digest()


def drive(snapshot, schedule, seed):
    model = pickle.loads(snapshot)
    model.roughness = SampledAsphaltRoughness(model.roughness, seed)
    elapsed = 0.
    states = []
    for tick, steering in enumerate(schedule.steering):
        start = perf_counter()
        model.step(steering, 1., int(tick in schedule.shifts), STEP_MS / 1000)
        elapsed += perf_counter() - start
        states.append(fingerprint(model))
    return elapsed, states


def compare(snapshot, schedule, seed, repeats, baselines=(None,)):
    kernels = race_rust.KERNELS
    if kernels is None:
        raise RuntimeError('build the Rust kernels before running this comparison')
    stages = [*baselines, kernels]
    timings = [[] for _ in stages]
    reference = None
    try:
        for repeat in range(repeats):
            for offset in range(len(stages)):
                index = (repeat + offset) % len(stages)
                race_rust.KERNELS = stages[index]
                elapsed, samples = drive(snapshot, schedule, seed)
                timings[index].append(elapsed)
                if reference is None:
                    reference = samples
                for tick, (left, right) in enumerate(zip(reference, samples, strict=True), 1):
                    if left != right:
                        raise AssertionError(f'backend {index} differs at tick {tick} on stream {seed}')
    finally:
        race_rust.KERNELS = kernels
    return [median(samples) for samples in timings]


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--case', action='append', nargs=2, type=Path, required=True, metavar=('SNAPSHOT', 'SCHEDULE'))
    parser.add_argument('--repeats', type=int, default=3)
    parser.add_argument('--baseline-library', action='append', type=Path,
                        help='compare an earlier Rust library instead of NumPy; repeat for multiple stages')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    if args.repeats < 1:
        parser.error('repeats must be positive')
    baselines = [race_rust.load_library(path) for path in args.baseline_library] if args.baseline_library else [None]
    report = []
    for snapshot, source in args.case:
        schedule = Schedule.from_segments(json.loads(source.read_bytes())['segments'])
        snapshot_bytes = snapshot.read_bytes()
        for seed in SEEDS:
            times = compare(snapshot_bytes, schedule, seed, args.repeats, baselines)
            joined = ' -> '.join(f'{elapsed:.4f}' for elapsed in times)
            print(f'{source.name} stream {seed}: {len(schedule.steering)} identical ticks, {joined} s '
                  f'({times[0] / times[-1]:.2f}x)', flush=True)
            report.append({'snapshot': str(snapshot), 'schedule': str(source), 'seed': seed,
                           'identical_ticks': len(schedule.steering), 'median_s': times})
    if args.output:
        with args.output.open('x', encoding='utf-8') as handle:
            json.dump({'baselines': [str(path) for path in args.baseline_library or []],
                       'repeats': args.repeats, 'results': report}, handle, indent=2)
