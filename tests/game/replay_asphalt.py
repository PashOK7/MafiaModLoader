"""Record and replay fixed-step player inputs on the countryside approach and bend."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import nullcontext
import json
import math
from pathlib import Path
import tempfile
import threading
import time

from asphalt_sector import (
    APPROACH, APPROACH_LENGTH, FINISH, LINE, ROOT, Game, SectorRejected, capture, command, driving_line, ground,
    heading, planar, read_vehicle_geometry, split_time,
)


PROFILES = {'1.0': 'Run', '1.2': 4}
CARS = {
    'Falconer Yellowcar': (26.5, 9.5, 0., (1.4, 2.4, 2.1, .52), .66),
    'Bolt-Thrower': (36., 15., -.9, (.6, 1.7, 1.4, .53), .75),
}
STEP_MS = 16
CONTROL_TICKS = 8
AUTOMATIC_GEARING = {'1.0': 0x5B8, '1.2': 0x53C}
PLAYER_MANUAL_GEARING = 0xADB  # C_player::InputDriving in both builds


def native_byte(game, actor, offset):
    return game.tool('mem_read', addr=hex(int(actor, 16) + offset), size=1, **{'as': 'u8'})['value'][0]


def press(game, action):
    replay(game, [{'ticks': 1, 'ms': STEP_MS, 'pressed': {action: 1}}])


def replay(game, segments, on_progress=None, *, timeout_s=None):
    started = game.call('input.replay', segments=segments)
    total = sum(row['ticks'] for row in segments)
    assert started['state'] == 'running' and started['total'] == total, started
    deadline = time.monotonic() + (max(5, total * .08) if timeout_s is None else timeout_s)
    while time.monotonic() < deadline:
        state = game.call('input.replay')
        if on_progress:
            on_progress(state['ticks'])
        if state['state'] == 'completed':
            assert state['ticks'] == total, state
            return
        if state['state'] != 'running':
            raise RuntimeError(state)
        time.sleep(.015)
    raise RuntimeError(f'replay timed out in {game.build}: {state}')


def append_trace(game, trace, baseline):
    for sample in capture(game):
        if sample['tick'] > baseline:
            trace[sample['tick']] = sample


def validate_trace(trace, baseline, segments, *, accelerator=None):
    rows = [trace[key] for key in sorted(trace)]
    expected = [segment for segment in segments for _ in range(segment['ticks'])]
    assert len(rows) == len(expected), (len(rows), len(expected))
    expected_gear = 1
    shifts = {}
    first_tick = 1
    for segment in segments:
        edges = segment.get('pressed', {})
        change = bool(edges.get('Gear Up')) - bool(edges.get('Gear Down'))
        if change:
            shifts[first_tick] = change
        first_tick += segment['ticks']
    for i, (row, segment) in enumerate(zip(rows, expected), 1):
        assert row['tick'] == baseline + i and row['mission_step_ms'] == segment['ms'], (i, row)
        assert math.isclose(row['vehicle_step_s'], segment['ms'] / 1000., abs_tol=1e-7), (i, row['vehicle_step_s'])
        expected_gear += shifts.get(i, 0)
        assert row['gear'] == expected_gear, (i, expected_gear, row['gear'])
        for field, action in (('accelerator', 'Accelerate'), ('brake', 'Brake')):
            requested = segment['held'].get(action, 0)
            if field == 'accelerator' and accelerator is not None:
                requested = accelerator.get(i - 1, requested)
            assert math.isclose(row[field], requested, abs_tol=1e-6), (i, field, row[field], requested)
    return rows


def compare(reference, repeated):
    maximum = {key: 0. for key in ('position_m', 'orientation_axes', 'velocity_m_s',
                                    'angular_velocity_rad_s', 'steering_rad', 'rpm',
                                    'wheel_load_n', 'wheel_compression_m')}
    first_difference = None
    for tick, (a, b) in enumerate(zip(reference, repeated, strict=True), 1):
        errors = {
            'position_m': math.dist(a['position_after_native'], b['position_after_native']),
            'orientation_axes': max(math.dist(a[key], b[key]) for key in ('forward_after_native', 'up_after_native')),
            'velocity_m_s': math.dist(a['after_native']['velocity'], b['after_native']['velocity']),
            'angular_velocity_rad_s': math.dist(a['after_native']['turn'], b['after_native']['turn']),
            'steering_rad': abs(a['steering_angle_rad'] - b['steering_angle_rad']),
            'rpm': abs(a['rpm'] - b['rpm']),
        }
        wheels = list(zip(a['wheels_load_n_compression_m_flags'], b['wheels_load_n_compression_m_flags'], strict=True))
        errors['wheel_load_n'] = max(abs(x[0] - y[0]) for x, y in wheels)
        errors['wheel_compression_m'] = max(abs(x[1] - y[1]) for x, y in wheels)
        exact = ('gear', 'wheel_solves', 'wheel_surfaces', 'grass_wheels_mask', 'wheel_surfaces_unknown_mask')
        mismatch = [key for key in exact if a[key] != b[key]]
        if any(x[2] != y[2] for x, y in wheels):
            mismatch.append('wheel_flags')
        if first_difference is None and (any(errors.values()) or mismatch):
            first_difference = {'tick': tick, 'errors': errors, 'discrete_mismatch': mismatch}
        if mismatch:
            maximum.setdefault('first_discrete_mismatch', {'tick': tick, 'fields': mismatch})
        for key, value in errors.items():
            maximum[key] = max(maximum[key], value)
    return {'maximum': maximum, 'first_difference': first_difference}


def audit_model(road, geometry, dynamics, initial, segments, rows, cap, grip, offset, redline):
    """Roll the model from release with the commands used by the native replay."""
    import numpy as np
    from race_planner import Planner, audit_full_drive

    finish, _ = road.line.project(LINE.point(FINISH))
    planner = Planner(road, geometry, APPROACH_LENGTH, finish, offset, cap, grip,
                      initial['steer_max'], redline, dynamics=dynamics, control_period=STEP_MS / 1000)
    # The recorded commands supersede candidate tracking for the whole rollout.
    planner.selected = 0
    # Named replay actions use the primary steering bindings.
    planner.update(dict(initial, steer_direct=False), simulation_time=0., replan=False)
    phases = []
    for segment in segments:
        held = segment.get('held', {})
        pressed = segment.get('pressed', {})
        shift = bool(pressed.get('Gear Up')) - bool(pressed.get('Gear Down'))
        steer = held.get('Steer Right', 0.) - held.get('Steer Left', 0.)
        pedals = held.get('Accelerate', 0.), held.get('Brake', 0.)
        for tick in range(segment['ticks']):
            phases.append((segment['ms'] / 1000, (steer, *pedals, shift if tick == 0 else 0)))
    steps = []
    planner.simulate_tracking(np.array([planner.selected]), *planner.live_rollout, initial['gear_max'],
                              dynamic=True, check_clearance=False, phases=phases, record_steps=steps,
                              seconds=sum(row['mission_step_ms'] for row in rows) / 1000)
    return audit_full_drive(rows, steps, dynamics.rotation_centre, planner.wheel_paths)


def drive_feedback(game, reference, geometry, cap, grip, preview, baseline, redline, *,
                   finish=FINISH + .2, on_progress=None):
    segments, trace = [], {}
    last_capture = time.monotonic()
    next_shift = 0
    while len(segments) < 256:
        car = game.call('car')
        progress, road_error = LINE.project(planar(car['pos']))
        if progress >= finish:
            break
        if road_error > 5 and APPROACH.project(planar(car['pos']))[1] > 5:
            raise RuntimeError(f'{game.build}: departed from the road at {car["pos"]}')
        output = command(reference, car, geometry, speed_limit=cap, corner_accel=grip, preview_scale=preview)
        held = {'Accelerate': output.throttle, 'Brake': output.brake,
                'Steer Left': max(0., -output.steer), 'Steer Right': max(0., output.steer)}
        segment = {'ticks': CONTROL_TICKS, 'ms': STEP_MS, 'held': held}
        tick = len(segments) * CONTROL_TICKS
        if tick >= next_shift:
            if car['rpm'] >= .91 * redline and car['gear'] < car['gear_max'] and output.throttle > .15:
                segment['pressed'] = {'Gear Up': 1}
            elif car['rpm'] <= .48 * redline and car['gear'] > 1 and output.throttle > .6:
                segment['pressed'] = {'Gear Down': 1}
            if 'pressed' in segment:
                next_shift = tick + math.ceil(850 / STEP_MS)
        segments.append(segment)
        replay(game, [segment], (lambda done: on_progress(tick + done)) if on_progress else None)
        if time.monotonic() - last_capture >= .65:
            append_trace(game, trace, baseline)
            last_capture = time.monotonic()
    else:
        raise RuntimeError(f'{game.build}: recording did not reach the finish')
    append_trace(game, trace, baseline)
    return segments, validate_trace(trace, baseline, segments)


def drive_replay(game, segments, baseline, on_progress=None):
    trace = {}
    last_capture = time.monotonic()

    def progress(ticks):
        nonlocal last_capture
        if on_progress:
            on_progress(ticks)
        if time.monotonic() - last_capture >= .65:
            append_trace(game, trace, baseline)
            last_capture = time.monotonic()

    replay(game, segments, progress)
    append_trace(game, trace, baseline)
    return validate_trace(trace, baseline, segments)


def sample_wheel_path(rows, start=0, dense=0):
    """Keep nearby native ticks and the final contact at full resolution."""
    if start >= len(rows):
        return []
    split = min(start + dense, len(rows) - 1)
    return rows[start:split] + rows[split:-1:5] + rows[-1:]


class Footage:
    def __init__(self, game, folder, label, *, simulation=False, capture_every=1):
        from record_asphalt_sector import camera_frames

        self.folder, self.label = folder, label
        self.simulation = simulation
        self.capture_every = capture_every
        self.frames, self.errors, self.timeline = [], [], []
        self.stop = threading.Event()
        self.thread = threading.Thread(target=camera_frames,
                                       args=(game.build, self.stop, folder, self.frames, self.errors, simulation, capture_every))

    def __enter__(self):
        self.folder.mkdir()
        self.thread.start()
        deadline = time.perf_counter() + 4
        while not self.frames and not self.errors and time.perf_counter() < deadline:
            time.sleep(.02)
        if not self.frames or self.errors:
            self.stop.set()
            self.thread.join()
            raise RuntimeError(f'could not start sector capture: {self.errors}')
        time.sleep(.45)
        self.start = time.perf_counter()
        return self

    def __exit__(self, *_):
        self.end = time.perf_counter()
        time.sleep(.68)
        self.stop.set()
        self.thread.join()

    def progress(self, ticks):
        if ticks > 0 and (not self.timeline or ticks > self.timeline[-1][1]):
            self.timeline.append((time.perf_counter(), ticks))

    def clip(self, rows, segments, metrics, steering_limit, *, contact_forecasts=None, road_edges=(), geometry=None,
             native_tick_telemetry=False):
        if self.errors or not self.timeline:
            raise RuntimeError(f'incomplete sector capture: {self.errors}')
        controls = [segment['held'] for segment in segments for _ in range(segment['ticks'])]
        if native_tick_telemetry:
            first_stamp = self.frames[0][3]
            sampled_ticks = range(0, len(rows) + 1, self.capture_every)
            if (not self.simulation or len(self.frames) != len(sampled_ticks) or
                    any(frame[3] != first_stamp + tick * STEP_MS
                        for tick, frame in zip(sampled_ticks, self.frames, strict=True))):
                raise RuntimeError('capture frames do not match the complete native tick trace')
            self.start = self.frames[0][0]
            self.timeline = [(frame[0], tick) for tick, frame in zip(sampled_ticks[1:], self.frames[1:], strict=True)]
        telemetry = []
        for instant, tick in self.timeline:
            row, held = rows[tick - 1], controls[tick - 1]
            position = row['position_after_native']
            progress, _ = LINE.project(planar(position))
            telemetry.append({'t': instant, 's': progress, 'pos': position,
                              'kmh': math.hypot(*planar(row['after_native']['velocity'])) * 3.6,
                              'gear': row['gear'], 'gear_selected': row.get('gear_selected', row['gear']),
                              'pedals': (row['accelerator'], row['brake']),
                              'steer_angle': row['steering_angle_rad'],
                              'steering': row['steering_angle_rad'] / steering_limit,
                              'steer_command': held.get('Steer Right', 0) - held.get('Steer Left', 0)})
            if 'clutch_command' in row:
                telemetry[-1].update(clutch_command=row['clutch_command'], clutch_engaged=row['clutch_engaged'],
                                     handbrake=row['handbrake'], handbrake_applied=row['handbrake_applied'])
        clip = {'view': 'chase', 'label': self.label, 'folder': self.folder, 'frames': self.frames,
                'rows': telemetry, 'start': self.start, 'end': self.end, 'measurement': metrics,
                'simulation': self.simulation, 'capture_interval_ms': STEP_MS * self.capture_every}
        if contact_forecasts is not None:
            forecast, held, _ = contact_forecasts
            clip['measurement'] = dict(metrics, track_m=geometry.track_m, wheelbase_m=geometry.wheelbase_m)
            clip['road_edges'] = road_edges
            clip['wheel_trace'] = [row['wheel_contacts_x_y_z'] for row in rows]
            clip['full_forecast'] = sample_wheel_path(forecast[1])
            clip['full_baseline'] = sample_wheel_path(held[1])
            for sample, (_, tick) in zip(telemetry, self.timeline, strict=True):
                body = rows[tick - 1]['forward_after_native']
                sample.update(wheel_trace_index=tick - 1, body_forward=body, body_right=(body[2], 0., -body[0]),
                              forecast_wheels=sample_wheel_path(forecast[1], tick - 1, dense=16),
                              held_roughness_wheels=sample_wheel_path(held[1], tick - 1, dense=16))
        return clip


def trial(game, name, directory, video, schedule, feedback, *, compare_model=False, contact_model=False,
          tracking_reference=None, tracking_snapshot=False, roughness_ensemble=False, comparison_schedule=None,
          record_reference=True, simulation_video=False, batch=None, fixed_settle=False):
    if feedback and comparison_schedule is not None:
        raise ValueError('a comparison schedule requires fixed inputs')
    cap, grip, offset, profile, preview = CARS[name]
    reference = driving_line(offset, APPROACH, profile)
    x, z = reference.point(0)
    dx, dz = heading(0, reference)
    surface = ground(game, x, z, depth=20)
    assert surface['surface'] == 1, surface
    previous_car = game.call('car')['car']
    player = game.call('player')['actor']
    manual_offset = PLAYER_MANUAL_GEARING
    original_manual = native_byte(game, player, manual_offset)
    def spawn():
        return game.call('world.spawn', car=name, at=[x, surface['height'] + .15, z], dir=[dx, 0, dz])['actor']

    def retire(actor):
        game.call('world.seat', actor='player', car=previous_car, seat=0)
        game.call('world.remove', actor=actor)

    car = None if fixed_settle else spawn()
    prior_scale = game.call('state.time')['scale']
    try:
        if fixed_settle:
            game.call('input.release')
            game.call('state.time', scale=0)
            car = spawn()
        game.call('world.seat', actor='player', car=car, seat=0)
        if fixed_settle:
            replay(game, [{'ticks': 1200 // STEP_MS, 'ms': STEP_MS}])
        else:
            game.sleep(1200)
        initial = game.call('car')
        assert initial['car'] == car, initial
        game.call('input.release')
        game.call('state.time', scale=0)
        if not native_byte(game, player, manual_offset):
            press(game, 'Manual/Auto Gearing')
        assert native_byte(game, player, manual_offset) == 1
        assert native_byte(game, car, AUTOMATIC_GEARING[game.build]) == 0
        while initial['gear'] != 1:
            press(game, 'Gear Up' if initial['gear'] < 1 else 'Gear Down')
            current = game.call('car')
            assert current['gear'] != initial['gear'], current
            initial = current
        initial = game.call('car')
        assert initial['gear'] == 1 and initial['speed'] < .05, initial
        geometry = read_vehicle_geometry(game, initial)
        fields = game.tool('inspect', at='car.vehicle', fields=['engine_rps_max'])['fields']
        field, = (row for row in fields if row.split()[1] == 'engine_rps_max')
        redline = float(field.rsplit(' = ', 1)[1]) * 60
        assert 1000 < redline < 16000, redline
        if compare_model or contact_model:
            from race_planner import read_asphalt
            from race_vehicle_dynamics import read_dynamics

            road = read_asphalt(game, APPROACH)
            dynamics = read_dynamics(game, initial)
        if contact_model:
            import contact_rollout

            def predict_contacts(car, commands):
                forecast = (contact_rollout.compare_roughness_ensemble if roughness_ensemble else
                            contact_rollout.compare_roughness)
                return forecast(contact_rollout.snapshot(game, car, road, dynamics), commands)
        game.call('car.save')
        damage = initial['damage']
        evidence = directory / f'{game.build}-{name.replace(" ", "-")}.json'

        def start():
            nonlocal car
            baseline = capture(game)[-1]['tick']
            retire(car)
            car = None
            car = spawn()
            game.call('world.seat', actor='player', car=car, seat=0)
            game.call('car.restore')
            restored = game.call('car')
            assert restored['car'] == car and restored['engine_on'] == initial['engine_on'], restored
            assert native_byte(game, car, AUTOMATIC_GEARING[game.build]) == 0
            if contact_model:
                # A restore leaves roughness segments empty and idling keeps them
                # empty. One powered tick lets the stock update sample the first phase.
                replay(game, [{'ticks': 1, 'ms': STEP_MS, 'held': {'Accelerate': 1}}])
                restored = game.call('car')
                assert restored['car'] == car and restored['speed'] < .05 and restored['gear'] == 1, restored
                baseline = capture(game)[-1]['tick']
            if video:
                game.call('camera.game', mode=9 if contact_model else 7)
            return baseline, game.latest(), restored

        def score(rows, baseline, events):
            try:
                crossings = split_time({row['tick']: row for row in rows}, baseline, driven=True)
            except SectorRejected as error:
                return {'rejected': str(error)}
            contacts = game.call('events.since', seq=events, types='CAR_CRASH', filter={'actor': car})['events']
            if contacts or game.call('car')['damage'] != damage:
                return {'rejected': 'vehicle contact or damage', 'contacts': contacts}
            return crossings

        def footage(kind, enabled=True):
            if not video or not enabled:
                return nullcontext()
            return Footage(game, video / f'{evidence.stem}-{kind}', f'{game.build} · {name} · {kind}',
                           simulation=simulation_video)

        if batch is not None:
            return batch(start, score, geometry, road)

        # Let both passes clear the same timing line even when their exit states differ.
        finish = FINISH + 2.5 if feedback else FINISH + .2

        def follow(baseline, recording=None):
            return drive_feedback(game, reference, geometry, cap, grip, preview, baseline, redline,
                                  finish=finish, on_progress=recording.progress if recording else None)

        if schedule:
            source = json.loads((schedule / evidence.name).read_text(encoding='utf-8'))
            assert source.get('transmission') == 'manual', 'this trial requires a manual input recording'
            segments = source['segments']
        else:
            baseline, _, _ = start()
            segments, _ = follow(baseline)
        if tracking_reference is not None:
            baseline, events, tracking_initial = start()
            if tracking_snapshot:
                contact_rollout.snapshot(game, tracking_initial, road, dynamics)
            tracking_rows = drive_replay(game, segments, baseline)
            tracking_metrics = score(tracking_rows, baseline, events)
            if 'rejected' in tracking_metrics:
                raise SectorRejected(tracking_metrics['rejected'])
            tracking_reference(tracking_rows)
        baseline, events, reference_initial = start()
        contact_reference = predict_contacts(reference_initial, segments) if contact_model else None
        with footage('Запись команд' if feedback else 'Первый прогон', record_reference) as recording:
            reference_rows = drive_replay(game, segments, baseline, recording.progress if recording else None)
        reference_metrics = score(reference_rows, baseline, events)
        baseline, events, repeat_initial = start()
        repeated_segments = segments if comparison_schedule is None else comparison_schedule(segments)
        contact_repeat = predict_contacts(repeat_initial, repeated_segments) if contact_model else None
        with footage('С коррекцией' if feedback else 'Повтор') as playback:
            if feedback:
                repeated_segments, repeated = follow(baseline, playback)
            else:
                repeated = drive_replay(game, repeated_segments, baseline, playback.progress if playback else None)
        repeated_metrics = score(repeated, baseline, events)
        shared_ticks = min(len(reference_rows), len(repeated))
        difference = compare(reference_rows[:shared_ticks], repeated[:shared_ticks])
        if feedback:
            for metrics, rows in ((reference_metrics, reference_rows), (repeated_metrics, repeated)):
                metrics['max_reference_error_m'] = max(
                    reference.project(planar(row['position_after_native']))[1] for row in rows)
        report = {'car': name, 'build': game.build, 'transmission': 'manual',
                  'initial': [reference_initial, repeat_initial], 'segments': segments,
                  'reference': reference_metrics, 'replay': repeated_metrics, 'difference': difference,
                  'traces': [reference_rows, repeated]}
        if tracking_reference is not None:
            report['tracking_reference'] = {'initial': tracking_initial, 'metrics': tracking_metrics,
                                            'trace': tracking_rows}
        if feedback:
            report['feedback_segments'] = repeated_segments
        if comparison_schedule is not None:
            report['comparison_segments'] = repeated_segments
        if compare_model:
            report['fixed_command_model'] = audit_model(road, geometry, dynamics, reference_initial, segments,
                                                       reference_rows, cap, grip, offset, redline)
        if contact_model:
            report['contact_model'] = []
            for samples, (forecast, held, roughness) in ((reference_rows, contact_reference), (repeated, contact_repeat)):
                result = contact_rollout.score(samples, forecast, dynamics.rotation_centre)
                baseline_name = 'zero_unknown_roughness' if roughness_ensemble else 'held_roughness'
                result[baseline_name] = contact_rollout.score(samples, held, dynamics.rotation_centre)['forecast']
                result['initial_roughness'] = roughness
                report['contact_model'].append(result)
        with evidence.open('x', encoding='utf-8') as output:
            json.dump(report, output, allow_nan=False)
        print(game.build, name, len(repeated), repeated_metrics, difference, evidence, flush=True)
        clips = []
        if video:
            edges = ()
            if contact_model:
                def edge_point(point):
                    level = road.elevation(point)
                    return (float(point[0]), level + .012, float(point[1])) if level is not None else None

                edges = [[edge_point(point) for point in road.centres + road.right * side[:, None]]
                         for side in (road.left, road.right_edge)]
            clips = [film.clip(samples, commands, metrics, initial['steer_max'],
                               contact_forecasts=prediction, road_edges=edges, geometry=geometry)
                     for film, samples, commands, metrics, prediction in
                     ((recording, reference_rows, segments, reference_metrics, contact_reference),
                      (playback, repeated, repeated_segments, repeated_metrics, contact_repeat)) if film]
            if roughness_ensemble:
                for clip in clips:
                    for row in clip['rows']:
                        row.update(forecast_label='Медиана 16 сценариев', baseline_label='Без новых неровностей')
        return report, clips
    finally:
        game.call('input.replay', cancel=True)
        try:
            if car:
                if native_byte(game, player, manual_offset) != original_manual:
                    game.call('state.time', scale=0)
                    press(game, 'Manual/Auto Gearing')
                    assert native_byte(game, player, manual_offset) == original_manual
                retire(car)
        finally:
            game.call('state.time', scale=prior_scale)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--game', action='append', choices=PROFILES)
    parser.add_argument('--car', action='append', choices=CARS)
    parser.add_argument('--video', action='store_true')
    parser.add_argument('--schedule', type=Path, help='reuse segments from a previous evidence directory')
    parser.add_argument('--feedback', action='store_true', help='compare recorded controls with live fixed-step tracking')
    parser.add_argument('--audit-model', action='store_true', help='compare the predictor on the same recorded commands')
    parser.add_argument('--contact-model', action='store_true', help='test the powered Bolt contact model on a fixed schedule')
    parser.add_argument('--roughness-ensemble', action='store_true',
                        help='compare a median of 16 hypothetical asphalt streams with zero unknown roughness')
    args = parser.parse_args()
    if args.contact_model and (not args.schedule or args.feedback or args.car != ['Bolt-Thrower']):
        parser.error('--contact-model requires --car Bolt-Thrower and --schedule')
    if args.roughness_ensemble and not args.contact_model:
        parser.error('--roughness-ensemble requires --contact-model')
    directory = Path(tempfile.mkdtemp(prefix='asphalt-replay-', dir=Path(ROOT) / 'build'))

    def run(build, video):
        game = Game(build, PROFILES[build])
        launched = None
        try:
            if not game.tool('game_status')['running']:
                launched = game.tool('game_launch', profile=PROFILES[build], go='freeride', kind='countryside',
                                     background=True, fullscreen=False, resolution=[1280, 720],
                                     police=0, pedestrians=0, traffic=0, wait_s=60)['started']
            assert game.call('game')['mission_name'] == 'freekrajina', 'load Countryside Freeride in the lab'
            prior = game.call('vehicle.trace')['wheel_surfaces']
            assert game.call('vehicle.trace', wheel_surfaces=True)['wheel_surfaces']
            try:
                return [trial(game, name, directory, video, args.schedule, args.feedback, compare_model=args.audit_model,
                              contact_model=args.contact_model, roughness_ensemble=args.roughness_ensemble)
                        for name in (args.car or CARS)]
            finally:
                game.call('vehicle.trace', wheel_surfaces=prior)
        finally:
            try:
                if launched:
                    status = game.tool('game_status')
                    if any(lab['game'] == build and lab.get('pid') == launched for lab in status['labs']):
                        game.tool('game_close')
            finally:
                game.close()

    build_dir = Path(ROOT) / 'build'
    with tempfile.TemporaryDirectory(prefix='.replay-footage-', dir=build_dir) as work:
        video = Path(work) if args.video else None
        if video:
            from record_asphalt_sector import fingerprint, publish
            output = build_dir / 'sector-measurement.mp4'
            previous = fingerprint(output)
        with ThreadPoolExecutor(2) as pool:
            results = [result for group in pool.map(lambda build: run(build, video), args.game or PROFILES)
                       for result in group]
        if video:
            publish([clip for _, clips in results for clip in clips], video, output, previous, include_approach=args.contact_model)
        if args.contact_model:
            if any('rejected' in report[run] for report, _ in results for run in ('reference', 'replay')):
                raise SystemExit(f'Unusable native reference. Evidence: {directory}')
            print(f'{len(results)} contact rollout comparisons. Evidence: {directory}')
        elif args.feedback:
            clean = sum('rejected' not in report['replay'] for report, _ in results)
            print(f'{clean}/{len(results)} legal feedback runs. Evidence: {directory}')
            if clean != len(results):
                raise SystemExit(1)
        else:
            if any(report['difference']['first_difference'] or 'rejected' in report['reference'] or
                   'rejected' in report['replay'] for report, _ in results):
                raise SystemExit(f'Replay diverged. Evidence: {directory}')
            print(f'{len(results)} exact native replays. Evidence: {directory}')


if __name__ == '__main__':
    main()
