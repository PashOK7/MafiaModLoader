"""Sweep Bolt's shift ticks with identical steering and throttle."""
import argparse
from concurrent.futures import ProcessPoolExecutor
from dataclasses import replace
import json
from pathlib import Path
import pickle

import numpy as np

from asphalt_sector import FINISH, LINE, planar
from contact_rollout import SampledAsphaltRoughness
from improve_bolt import Schedule, SEEDS, STEP_MS


FINISH_POINT = np.asarray(LINE.point(FINISH))
CHECKPOINT_INTERVAL = 16


class SweepState:
    def __init__(self, snapshot, seed):
        self.model = pickle.loads(snapshot)
        self.model.roughness = SampledAsphaltRoughness(self.model.roughness, seed)
        self.requests, self.engagements = [], []
        self.misses = self.tick = 0
        self.previous = self.finish = self.rejected = None

    def step(self, command, shift):
        model, tick = self.model, self.tick
        before = int(model.power.gear[0])
        if shift:
            if before != int(model.power.selected[0]) or before >= model.power.max_gear:
                self.rejected = 'shift unavailable'
                return
            self.requests.append({'tick': tick, 'rpm': float(model.power.rpm[0])})
        model.step(command, 1., int(shift), STEP_MS / 1000)
        self.tick += 1
        after = int(model.power.gear[0])
        if after != before:
            self.engagements.append({'tick': tick, 'rpm': float(model.power.rpm[0]), 'gear': after})
        self.misses += int(np.count_nonzero(model.contacts.load <= 0))
        if self.misses > 8:
            self.rejected = 'modeled road contact'
            return
        if self.finish is None:
            position = planar(model.position)
            if self.previous is not None or np.linalg.norm(position - FINISH_POINT) <= 8:
                current = LINE.project(position)[0]
                if self.previous is not None and self.previous < FINISH <= current:
                    fraction = (FINISH - self.previous) / (current - self.previous)
                    self.finish = float((tick + fraction) * STEP_MS / 1000)
                self.previous = current

    def report(self):
        score = {'rejected': self.rejected} if self.rejected else {'time_s': self.finish}
        return dict(score, requests=self.requests, engagements=self.engagements)


def checkpoints(snapshot, seed, steering, common_shifts, limit):
    state = SweepState(snapshot, seed)
    records = [pickle.dumps(state, protocol=pickle.HIGHEST_PROTOCOL)]
    for tick in range(limit):
        state.step(steering[tick], tick in common_shifts)
        if state.rejected:
            break
        if state.tick % CHECKPOINT_INTERVAL == 0:
            records.append(pickle.dumps(state, protocol=pickle.HIGHEST_PROTOCOL))
    return records


def measure(prefix, steering, shifts):
    state = pickle.loads(prefix)
    while state.tick < len(steering) and not state.rejected:
        tick = state.tick
        state.step(steering[tick], tick in shifts)
    return state.report()


def run(snapshot_a, snapshot_b, reference, output, jobs):
    schedule = Schedule.from_segments(json.loads(reference.read_bytes())['segments'])
    if len(schedule.shifts) != 1:
        raise ValueError('reference must hold second until the finish')
    snapshots = [snapshot_a.read_bytes(), snapshot_b.read_bytes()]
    first, = schedule.shifts
    output.mkdir(parents=True, exist_ok=False)

    with ProcessPoolExecutor(jobs) as pool:
        pending_prefix = {
            common: [pool.submit(checkpoints, snapshot, seed, schedule.steering, common, limit)
                     for snapshot, seed in zip(snapshots, SEEDS, strict=True)]
            for common, limit in (((), min(first + 31, len(schedule.steering))),
                                  ((first,), len(schedule.steering) - 15))}
        prefixes = {common: [job.result() for job in runs] for common, runs in pending_prefix.items()}

        def sample(shifts):
            pending = {pair: [pool.submit(measure, states[min(len(states) - 1, pair[-1] // CHECKPOINT_INTERVAL)],
                                          schedule.steering, pair) for states in prefixes[pair[:-1]]]
                       for pair in shifts}
            return [{'shifts': pair, 'virtual': [job.result() for job in runs]} for pair, runs in pending.items()]

        def rank(row):
            if any(not run.get('time_s') or len(run['engagements']) != len(row['shifts']) or
                   run['engagements'][-1]['tick'] * STEP_MS / 1000 >= run['time_s'] for run in row['virtual']):
                return float('inf')
            return max(run['time_s'] for run in row['virtual'])

        # Locate the best usable third gear area before applying the narrow window.
        coarse = sample((first, tick) for tick in range(first + 60, len(schedule.steering) - 17, 12))
        third_center = min(coarse, key=rank)['shifts'][1]
        if not any(rank(row) < float('inf') for row in coarse):
            third_center = next(row['shifts'][1] for row in reversed(coarse)
                                if all(len(v['engagements']) == 2 for v in row['virtual']))
        print('third-gear window center', third_center, flush=True)
        first_rows = sample((tick,) for tick in range(first - 31, first + 32))
        third_rows = sample((first, tick) for tick in range(third_center - 31, min(third_center + 32,
                            len(schedule.steering) - 15)))
        groups = {'1-2': first_rows, '2-3': third_rows}
        report = {'reference': str(reference.resolve()), 'seeds': SEEDS, 'center': [first, third_center],
                  'coarse_third': coarse, 'groups': groups}
        for label, rows in groups.items():
            legal = sorted((row for row in rows if rank(row) < float('inf')), key=rank)
            print(label, len(rows), 'candidates', len(legal), 'supported', [(r['shifts'], rank(r)) for r in legal[:10]],
                  flush=True)
            ordered = sorted(legal, key=lambda row: row['shifts'])
            if label == '1-2':
                selected = {tuple(row['shifts']) for row in ordered}
                selected.add((first,))
            else:
                # Keep consecutive ticks near the best usable third gear and sample the slower tail.
                selected = {tuple(row['shifts']) for row in legal[:7]}
                if legal:
                    selected.update(tuple(row['shifts']) for row in ordered
                                    if abs(row['shifts'][-1] - legal[0]['shifts'][-1]) <= 11)
                for index in np.linspace(0, len(ordered) - 1, min(7, len(ordered)), dtype=int):
                    selected.add(tuple(ordered[index]['shifts']))
            for shifts in sorted(selected):
                path = output / label / str(shifts[-1])
                path.mkdir(parents=True)
                with (path / '1.2-Bolt-Thrower.json').open('x', encoding='utf-8') as handle:
                    json.dump({'transmission': 'manual', 'segments': replace(schedule, shifts=shifts).segments(),
                               'shift_ticks': shifts}, handle)
        with (output / 'model.json').open('x', encoding='utf-8') as handle:
            json.dump(report, handle, indent=2)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--snapshots', nargs=2, type=Path, required=True)
    parser.add_argument('--reference', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--jobs', type=int, default=10)
    options = parser.parse_args()
    run(*options.snapshots, options.reference, options.output, options.jobs)
