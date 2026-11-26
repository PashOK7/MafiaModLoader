"""Compare causal vehicle trajectory baselines against saved `vehicle.trace` samples."""

import argparse
from bisect import bisect_left, bisect_right
import json
import math
from pathlib import Path
from statistics import median


HORIZONS_MS = (100, 250, 500)
LOOKBACK_MS = 100


def read_trace(path):
    trace = json.loads(path.read_text(encoding='utf-8'))
    if trace.get('schema') != 1 or not trace.get('samples'):
        raise ValueError(f'{path}: expected a nonempty schema-1 vehicle trace')
    return trace


def trajectory_spans(samples):
    """Break at a missing sample or a step too large for interpolation."""
    span = []
    elapsed = 0
    for sample in samples:
        step = sample['mission_step_ms']
        continuous = 0 < step <= 100 and (not span or sample['tick'] == span[-1][1]['tick'] + 1)
        if not continuous:
            if span:
                yield span
            span = []
            elapsed = 0
            if not 0 < step <= 100:
                continue
        elapsed += step
        span.append((elapsed, sample))
    if span:
        yield span


def planar(vector):
    return vector[0], vector[2]


def predict(position, velocity, old_velocity, lookback, horizon):
    x, z = position
    vx, vz = velocity
    old_x, old_z = old_velocity
    linear = (x + vx * horizon, z + vz * horizon)
    half_squared_time = 0.5 * horizon ** 2
    accelerated = (linear[0] + (vx - old_x) / lookback * half_squared_time,
                   linear[1] + (vz - old_z) / lookback * half_squared_time)
    turning = linear
    if min(math.hypot(vx, vz), math.hypot(old_x, old_z)) >= 1:
        angle = math.atan2(old_x * vz - old_z * vx, old_x * vx + old_z * vz)
        yaw_rate = angle / lookback
        if abs(yaw_rate) > 1e-4:
            sin_term = math.sin(yaw_rate * horizon) / yaw_rate
            cos_term = (1 - math.cos(yaw_rate * horizon)) / yaw_rate
            turning = (x + vx * sin_term - vz * cos_term, z + vz * sin_term + vx * cos_term)
    return {'linear': linear, 'acceleration': accelerated, 'turn_rate': turning}


def score(trace):
    """Measure horizontal error at exact horizons by interpolating measured positions."""
    errors = {horizon: {} for horizon in HORIZONS_MS}
    contact_ticks = sorted({mark['tick'] for mark in trace.get('marks', ()) if mark['kind'] == 'contact'})
    for span in trajectory_spans(trace['samples']):
        times, samples = zip(*span)
        positions = [planar(sample['position_after_native']) for sample in samples]
        velocities = [planar(sample['after_native']['velocity']) for sample in samples]
        for i, now in enumerate(times):
            past = bisect_right(times, now - LOOKBACK_MS, hi=i) - 1
            if past < 0:
                continue
            contact = bisect_right(contact_ticks, samples[i]['tick'])
            for horizon, groups in errors.items():
                target = now + horizon
                end = bisect_left(times, target, lo=i + 1)
                if end == len(times):
                    continue
                fraction = (target - times[end - 1]) / (times[end] - times[end - 1])
                actual = tuple(a + (b - a) * fraction for a, b in zip(positions[end - 1], positions[end]))
                predictions = predict(positions[i], velocities[i], velocities[past],
                                      (now - times[past]) / 1000, horizon / 1000)
                upcoming_contact = contact < len(contact_ticks) and contact_ticks[contact] <= samples[end]['tick']
                if upcoming_contact:
                    label = 'contact'
                elif math.hypot(*velocities[i]) < 1:
                    label = 'low_speed'
                else:
                    label = 'no_recorded_contact'
                group = groups.setdefault(label, {})
                for name, prediction in predictions.items():
                    group.setdefault(name, []).append(math.dist(prediction, actual))
    return errors


def summarize(errors):
    return {horizon: {group: {model: {'n': len(values), 'median_m': round(median(values), 4),
                                    'p95_m': round(sorted(values)[math.ceil(0.95 * len(values)) - 1], 4)}
                             for model, values in scores.items()}
                      for group, scores in groups.items()}
            for horizon, groups in errors.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('traces', nargs='+', type=Path)
    args = parser.parse_args()
    report = {str(path): summarize(score(read_trace(path))) for path in args.traces}
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
