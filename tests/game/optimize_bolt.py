"""Propose faster Bolt schedules with spatial steering and sequential manual shifts."""
import argparse
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from dataclasses import dataclass, replace
import json
from pathlib import Path
import pickle
import tempfile

import numpy as np

from asphalt_sector import APPROACH, FINISH, LINE, ROOT, START, planar
from contact_rollout import SampledAsphaltRoughness


STEP = .016
BLOCK = 4
MAX_TICKS = 928
ENTRY = APPROACH.project(LINE.point(START))[0]
EXIT = APPROACH.project(LINE.point(FINISH))[0]
SEEDS = (583863, 993749)


@dataclass(frozen=True)
class Strategy:
    first_rpm: int = 4500
    third_rpm: int = 4600
    third_station: float = EXIT - 20
    entry_offset: float = 0.
    apex_offset: float = 0.
    exit_offset: float = 0.
    anticipation: float = 0.


def guide(receipt):
    """Reuse a measured road line as a geometry seed, leaving gears to the search."""
    rows = receipt['traces'][1]
    positions = np.asarray([planar(row['position_after_native']) for row in rows])
    along = np.maximum.accumulate([APPROACH.project(pos)[0] for pos in positions])
    heading = np.asarray([planar(row['forward_after_native']) for row in rows])
    schedule = receipt.get('comparison_segments', receipt['segments'])
    controls = np.array([segment['held'].get('Steer Right', 0.) - segment['held'].get('Steer Left', 0.)
                         for segment in schedule for _ in range(segment['ticks'])])
    unique, index = np.unique(along, return_index=True)
    return unique, np.column_stack((positions, heading, controls))[index]


def run(snapshot, road_guide, settings, seed, fixed=None):
    model = pickle.loads(snapshot)
    model.roughness = SampledAsphaltRoughness(model.roughness, seed)
    stations, targets = road_guide
    road_knots = [0., ENTRY - 35., ENTRY, (ENTRY + EXIT) / 2, EXIT, EXIT + 7.]
    offsets = [0., 0., settings.entry_offset, settings.apex_offset, settings.exit_offset, 0.]
    segments, shifts = [], []
    station = None
    last_shift_block = -100
    previous = None
    finish = None
    missing = 0
    total_ticks = MAX_TICKS if fixed is None else len(fixed) * BLOCK
    for tick in range(total_ticks):
        if tick % BLOCK == 0:
            pos = model.position[[0, 2]]
            station, _ = APPROACH.project(pos, station)
            if fixed is None:
                tx, tz, fx, fz = [np.interp(station, stations, col) for col in targets.T[:4]]
                direction = model.axes[2, [0, 2]]
                right = np.array([fz, -fx])
                lateral = (pos - np.array([tx, tz])) @ right
                target_offset = np.interp(station, road_knots, offsets)
                heading_error = direction @ right
                desired = np.interp(station + settings.anticipation, stations, targets[:, -1])
                steering = float(np.clip(desired - .08 * (lateral - target_offset) - 1.1 * heading_error, -1., 1.))
                selected, engaged = int(model.power.selected[0]), int(model.power.gear[0])
                rpm = model.power.rpm[0]
                eligible = ((selected == 1 and rpm >= settings.first_rpm) or
                            (selected == 2 and station >= settings.third_station and rpm >= settings.third_rpm))
                shift = int(selected == engaged and tick - last_shift_block >= 60 and eligible)
                segment = {'ticks': BLOCK, 'ms': 16, 'held': {
                    'Accelerate': 1., 'Steer Left': max(0., -steering), 'Steer Right': max(0., steering)}}
                if shift:
                    segment['pressed'] = {'Gear Up': 1}
                    last_shift_block = tick
            else:
                segment = fixed[tick // BLOCK]
                held = segment['held']
                steering = held['Steer Right'] - held['Steer Left']
                shift = int(bool(segment.get('pressed')))
            segments.append(segment)
            if shift:
                shifts.append(tick)
        model.step(steering, 1., shift if tick % BLOCK == 0 else 0, STEP)
        if finish is None:
            missing += int(np.count_nonzero(model.contacts.load <= 0.))
            if missing > 8:
                return None
            if station >= EXIT - 4.:
                progress = LINE.project(planar(model.position))[0]
                if previous is not None and previous < FINISH <= progress:
                    finish = float((tick + (FINISH - previous) / (progress - previous)) * STEP)
                previous = progress
    if finish is None:
        return None
    return {'strategy': vars(settings), 'finish_s': finish, 'segments': segments,
            'shift_ticks': shifts, 'missing_contacts': missing}


def search(build, evidence, output, pool):
    name = f'{build}-Bolt-Thrower.json'
    receipt = json.loads((evidence / name).read_text(encoding='utf-8'))
    snapshot = (evidence / f'{build.replace(".", "_")}-1.pkl').read_bytes()
    road_guide = guide(receipt)
    evaluated = {}

    def evaluate(options):
        pending = list(dict.fromkeys(settings for settings in options if settings not in evaluated))
        jobs = [pool.submit(run, snapshot, road_guide, settings, SEEDS[0]) for settings in pending]
        for settings, job in zip(pending, jobs, strict=True):
            evaluated[settings] = job.result()
        return sorted((x for x in evaluated if evaluated[x] is not None), key=lambda x: evaluated[x]['finish_s'])

    baseline = Strategy(third_station=EXIT + 10.)
    seeds = [baseline, Strategy(), Strategy(first_rpm=4250, third_rpm=4250),
             Strategy(first_rpm=4750, third_rpm=4250), Strategy(third_rpm=4300, third_station=ENTRY + 30),
             Strategy(third_rpm=4300, third_station=ENTRY + 12)]
    leaders = evaluate(seeds)
    if not leaders:
        raise RuntimeError(f'{build}: no generated reference finished within the modeled road')
    original = baseline if evaluated[baseline] is not None else leaders[0]
    for fields in (
            {'first_rpm': (-200, 200), 'third_rpm': (-250, 250), 'third_station': (-12, 12)},
            {'entry_offset': (-.30, .30), 'apex_offset': (-.38, .38), 'exit_offset': (-.30, .30),
             'anticipation': (-.60, .60)},
            {'first_rpm': (-80, 80), 'third_station': (-4, 4),
             'apex_offset': (-.16, .16), 'anticipation': (-.20, .20)}):
        leaders = evaluate(replace(leader, **{key: getattr(leader, key) + delta})
                           for leader in leaders[:2] for key, values in fields.items() for delta in values)
        print(build, len(evaluated), 'checked, best simulated', round(evaluated[leaders[0]]['finish_s'], 6), flush=True)

    validated = []
    alternates = {option: pool.submit(run, snapshot, road_guide, option, SEEDS[1], evaluated[option]['segments'])
                  for option in dict.fromkeys([*leaders[:5], original])}
    for option, job in alternates.items():
        first, alternate = evaluated[option], job.result()
        if alternate is not None:
            validated.append((max(first['finish_s'], alternate['finish_s']), option, [first, alternate]))
    ranked = sorted(validated, key=lambda row: row[0])
    if not ranked or original not in [row[1] for row in ranked]:
        raise RuntimeError(f'{build}: no supported two-seed reference')
    winner = ranked[0][2]
    reference = next(row[2] for row in ranked if row[1] == original)
    blocks = int(max(row['finish_s'] for row in reference + winner) / (STEP * BLOCK)) + 3
    for label, trials in (('reference', reference), ('winner', winner)):
        record = trials[0]
        result = {'transmission': 'manual', 'segments': record['segments'][:blocks],
                  'strategy': record['strategy'], 'shift_ticks': [tick for tick in record['shift_ticks'] if tick < blocks * BLOCK],
                  'simulated_s': [trial['finish_s'] for trial in trials], 'tested': len(evaluated)}
        with (output / label / name).open('x', encoding='utf-8') as handle:
            json.dump(result, handle, indent=2)
    print(build, 'reference', [x['finish_s'] for x in reference], 'winner', [x['finish_s'] for x in winner],
          winner[0]['shift_ticks'], winner[0]['strategy'], flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--evidence', required=True, type=Path)
    parser.add_argument('--jobs', type=int, default=6)
    args = parser.parse_args()
    destination = Path(tempfile.mkdtemp(prefix='bolt-search-', dir=Path(ROOT) / 'build'))
    for label in ('reference', 'winner'):
        (destination / label).mkdir()
    print(destination, flush=True)
    with ProcessPoolExecutor(args.jobs) as pool, ThreadPoolExecutor(2) as coordinators:
        jobs = [coordinators.submit(search, version, args.evidence, destination, pool) for version in ('1.0', '1.2')]
        for job in jobs:
            job.result()
