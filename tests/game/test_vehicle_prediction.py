"""Record repeatable native vehicle manoeuvres for the offline prediction comparison."""

import json
import math
from pathlib import Path
import tempfile

from mml_game import ROOT


def action(name, duration, start=0):
    return {'action': name, 'ms': duration, 'after_ms': start}


def capture(g, name, controls, duration):
    g.call('input.seq', steps=controls)
    g.sleep(duration)
    reply = g.call('vehicle.trace', save=True)
    path = Path(reply['file'])
    data = path.read_bytes()
    trace = json.loads(data)
    assert trace['trigger'] == 'manual' and str(trace['build']) == g.build, trace['trigger']
    samples = trace['samples']
    g.check('capture has native heading and steering throughout',
            samples[0]['ms_ago'] >= 1900 and all(
                0.95 < math.hypot(*s['forward_after_native']) < 1.05 and math.isfinite(s['steering_angle_rad'])
                for s in samples), {'samples': len(samples), 'span_ms': samples[0]['ms_ago']})
    out = Path(tempfile.mkdtemp(prefix=f'{g.build}-{name}-', dir=Path(ROOT) / 'build')) / 'vehicle-trace.json'
    with out.open('xb') as capture_file:
        capture_file.write(data)
    g.log(f'  capture {out}')
    return samples, trace['marks']


def speed(sample):
    x, _, z = sample['after_native']['velocity']
    return math.hypot(x, z)


def test_acceleration(g):
    samples, _ = capture(g, 'acceleration', [action('Accelerate', 2150, 200)], 3100)
    peak = max(map(speed, samples))
    g.check('car accelerates from rest and then coasts',
            peak > 3 and min(map(speed, samples)) < 1 and samples[-1]['accelerator'] == 0 and
            speed(samples[-1]) > 2, {'peak_m_s': peak, 'final_m_s': speed(samples[-1])})


def test_braking(g):
    samples, _ = capture(g, 'braking', [action('Accelerate', 1550), action('Brake', 650, 1550)], 2850)
    peak = max(map(speed, samples))
    g.check('brake is held and speed falls',
            any(s['brake'] > 0.5 for s in samples) and peak > 2.5 and speed(samples[-1]) < peak * 0.75,
            {'peak_m_s': peak, 'final_m_s': speed(samples[-1])})


def test_turn(g):
    samples, _ = capture(g, 'turn', [action('Accelerate', 1750), action('Steer Left', 650, 1150)], 2500)
    start = samples[0]['forward_after_native']
    peak = max(map(speed, samples))
    steer = max(abs(s['steering_angle_rad']) for s in samples)
    heading_dot = min(sum(a * b for a, b in zip(start, s['forward_after_native'])) for s in samples)
    g.check('steered wheels change the car heading',
            steer > 0.05 and peak > 3 and heading_dot < 0.97,
            {'peak_m_s': peak, 'steer_rad': steer, 'heading_dot': heading_dot})


def test_contact(g):
    car = g.tool('spawn', car='Bolt-Thrower', at='car', ahead=9)['actor']
    g.made.append(car)
    samples, marks = capture(g, 'contact', [action('Accelerate', 2250)], 3100)
    first = next((mark['tick'] for mark in marks if mark['kind'] == 'contact' and
                  mark['actor'].lower() == car.lower()), None)
    g.check('capture includes both sides of the target collision', first is not None and
            sum(s['mission_step_ms'] for s in samples if s['tick'] > first) >= 500,
            {'target': car, 'contact_marks': [mark for mark in marks if mark['kind'] == 'contact'][:5]})
