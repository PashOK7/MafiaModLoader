"""Survey and repeat the flat countryside bend in the configured Mafia labs."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
from copy import copy, deepcopy
import json
import math
from pathlib import Path
import statistics
import sys
import tempfile
import time

from mml_game import Game, ROOT

sys.path.insert(0, str(Path(ROOT) / 'tools'))
from race_steering import Line, clamp, command, planar, read_vehicle_geometry


NODES = [(-1608.43, 1078.95), (-1611.75, 1084.64), (-1614.14, 1089.59),
         (-1616.46, 1094.56), (-1618.66, 1099.57), (-1620.65, 1104.50),
         (-1622.46, 1109.53), (-1623.99, 1114.64), (-1625.24, 1119.88),
         (-1626.15, 1125.34), (-1626.67, 1130.96), (-1626.83, 1136.85),
         (-1626.62, 1142.96), (-1625.83, 1149.40), (-1624.66, 1156.24),
         (-1622.86, 1163.41)]
LINE = Line(NODES)
APPROACH = Line([(-1500.187, 958.780), (-1546.960, 1007.364), (-1556.111, 1017.135),
                 (-1565.249, 1026.993), (-1574.259, 1036.865), (-1582.791, 1046.458),
                 (-1590.683, 1055.681), (-1597.756, 1064.284), (-1603.751, 1072.097), *NODES])
START = LINE.project(NODES[1])[0]
FINISH = LINE.project(NODES[-2])[0]
APPROACH_LENGTH = APPROACH.project(LINE.point(START))[0]
ENTRY_SPEED = 9.0


class SectorRejected(ValueError):
    """The car did not complete a clean timed pass."""


def heading(s, line=LINE):
    a, b = line.point(s - 1), line.point(s + 1)
    length = math.dist(a, b)
    return (b[0] - a[0]) / length, (b[1] - a[1]) / length


ENTRY_HEADING, EXIT_HEADING = heading(START), heading(FINISH)
INSIDE_SIGN = math.copysign(1, ENTRY_HEADING[1] * EXIT_HEADING[0] - ENTRY_HEADING[0] * EXIT_HEADING[1])


def driving_line(offset, line=LINE, apex_profile=None):
    """Offset the steering reference in road coordinates. Timing uses the original line."""
    if apex_profile is not None and tuple(apex_profile[:3]) == (offset,) * 3:
        apex_profile = None
    if not offset and apex_profile is None:
        return line
    if apex_profile is not None:
        outside, apex, exit_offset, fraction = apex_profile
        entry = APPROACH_LENGTH - 8
        apex_station = APPROACH_LENGTH + fraction * (FINISH - START)
        exit_station = APPROACH_LENGTH + FINISH - START + 7
        knots = [(entry - 40, offset), (entry, outside), (apex_station, apex), (exit_station, exit_offset)]

    def lateral(s):
        if apex_profile is None:
            return offset
        for (a, left), (b, right) in zip(knots, knots[1:]):
            if s <= b:
                t = clamp((s - a) / (b - a), 0, 1)
                weight = t * t * t * (10 + t * (-15 + 6 * t))
                return left + (right - left) * weight
        return exit_offset

    points = []
    for s in line.distance:
        x, z = line.point(s)
        dx, dz = heading(s, line)
        d = lateral(s)
        points.append((x + dz * d, z - dx * d))
    return Line(points)


def ground(game, x, z, *, depth=9):
    return game.call('world.ground', at=[x, 24.0, z], depth=depth)


def grass_wheels(row):
    assert row.get('wheel_solves') and row['wheel_surfaces_unknown_mask'] == 0, 'missing native wheel observations'
    count = len(row['wheel_surfaces'])
    assert 4 <= count <= 6, row['wheel_surfaces']
    return [i for i in range(count) if row['grass_wheels_mask'] & (1 << i)]


def survey(game):
    height, normals, samples = [], [], []
    stations = math.ceil((FINISH - START) / 2)
    for i in range(stations + 1):
        s = START + (FINISH - START) * i / stations
        x, z = LINE.point(s)
        dx, dz = heading(s)
        for half_metres in range(-6, 7):
            offset = half_metres / 2
            hit = ground(game, x + dz * offset, z - dx * offset)
            samples.append({'s': s, 'offset': offset, 'surface': hit.get('surface'), 'height': hit.get('height')})
            if hit.get('surface') == 1:
                height.append(hit['height'])
                normals.append(hit['normal'][1])
    assert len(height) == len(samples), [s for s in samples if s['surface'] != 1]
    assert max(height) - min(height) < .04 and min(normals) > .999, (min(height), max(height), min(normals))
    return {'length_m': FINISH - START, 'width_m': 6, 'height_m': [min(height), max(height)], 'rays': samples}


def survey_approach(game):
    count = math.ceil(APPROACH_LENGTH / 5)
    samples = []
    for i in range(count + 1):
        s = APPROACH_LENGTH * i / count
        x, z = APPROACH.point(s)
        dx, dz = heading(s, APPROACH)
        for offset in (-2, 0, 2):
            hit = ground(game, x + dz * offset, z - dx * offset, depth=20)
            assert hit.get('surface') == 1, (s, offset, hit)
            samples.append({'s': s, 'offset': offset, 'height': hit['height']})
    return {'length_m': APPROACH_LENGTH, 'rise_m': samples[-2]['height'] - samples[1]['height'], 'rays': samples}


def capture(game):
    result = game.call('vehicle.trace', save=True)
    return json.loads(Path(result['file']).read_text(encoding='utf-8'))['samples']


def verify_edge(game):
    car = game.call('car')['car']
    x, z = NODES[11]
    legal = illegal = None
    for offset in range(26, 47):
        centre = x + offset / 10
        game.call('world.teleport', actor=car, to=[centre, 19.71, z], dir=[0, 0, 1])
        before = capture(game)[-1]['tick']
        game.sleep(250)
        row = next(row for row in reversed(capture(game)) if row['tick'] > before and row.get('wheel_solves'))
        surfaces = row['wheel_surfaces']
        touched = grass_wheels(row)
        centre_surface = ground(game, *planar(row['position_after_native']))['surface']
        if centre_surface != 1:
            break
        snapshot = {'offset_m': offset / 10, 'wheel_surfaces': surfaces, 'grass_wheels': touched}
        if not touched and surfaces == [1, 1, 1, 1]:
            meshes = game.call('actor.meshes', actor=car, hidden_root=True)['list']
            padded_edge = max(m['hi'][0] for m in meshes) + .25
            if ground(game, padded_edge, z).get('surface') == 5:
                legal = snapshot
        if touched and 5 in surfaces and 1 in surfaces:
            illegal = snapshot
            if legal:
                break
    assert legal and illegal, (legal, illegal)
    return {'legal_overhang': legal, 'illegal_wheel_contact': illegal}


def split_time(rows, baseline, fixed_gear=0, *, driven=False):
    samples = sorted((row for tick, row in rows.items() if tick > baseline), key=lambda row: row['tick'])
    crossings = []
    previous = None
    elapsed = 0
    peak_speed = 0.0
    min_speed = math.inf
    peak_approach = 0.0
    gears = []
    apex = (-math.inf, 0.0)
    for i, row in enumerate(samples, baseline + 1):
        assert row['tick'] == i, 'gap in native mission-tick history'
        s, _ = LINE.project(planar(row['position_after_native']))
        speed = math.hypot(*planar(row['after_native']['velocity']))
        step = row['mission_step_ms']
        timed = crossings or (previous and previous[0] < START <= s)
        if timed or (driven and speed > .25):
            if fixed_gear and row['gear'] != fixed_gear:
                raise SectorRejected(f'gear changed to {row["gear"]} at {s - START:.2f} m')
            touched = grass_wheels(row)
            if touched:
                location = f'{s - START:.2f} m into sector' if timed else 'on the approach'
                raise SectorRejected(f'wheels {touched} touch grass {location} at {speed * 3.6:.1f} km/h: {row["position_after_native"]}')
        if timed:
            peak_speed = max(peak_speed, speed)
            min_speed = min(min_speed, speed)
            if driven and START <= s <= FINISH:
                x, z = LINE.point(s)
                dx, dz = heading(s)
                px, pz = planar(row['position_after_native'])
                signed_offset = (px - x) * dz - (pz - z) * dx
                apex = max(apex, (INSIDE_SIGN * signed_offset, s - START))
        if driven:
            if not crossings:
                peak_approach = max(peak_approach, speed)
            gear = row['gear']
            if gear > 0 and (not gears or gear != gears[-1]):
                gears.append(gear)
        if previous and len(crossings) < 2:
            target = (START, FINISH)[len(crossings)]
            if previous[0] < target <= s:
                fraction = (target - previous[0]) / (s - previous[0])
                if not crossings:
                    entry_gear = row['gear']
                crossings.append((elapsed + step * fraction, previous[1] + (speed - previous[1]) * fraction))
        elapsed += step
        previous = s, speed
        if len(crossings) == 2:
            result = {'time_s': (crossings[1][0] - crossings[0][0]) / 1000,
                      'entry_m_s': crossings[0][1], 'exit_m_s': crossings[1][1], 'peak_m_s': peak_speed}
            if driven:
                result.update(approach_s=crossings[0][0] / 1000, approach_peak_m_s=peak_approach,
                              total_s=crossings[1][0] / 1000, min_sector_m_s=min_speed,
                              apex_offset_m=INSIDE_SIGN * apex[0], apex_at_m=apex[1],
                              entry_gear=entry_gear, gear_sequence=gears)
            return result
    raise SectorRejected('no pair of sector crossings in the native trace')


def driving_slots(game, analog=False):
    steer = ('Steer Left', 'Steer Right')
    return {a['action']: a['slot'] for a in game.call('input.actions')
            if a['binding'] == ('secondary' if analog and a['action'] in steer else 'primary')}


def hold_analog_steering(game, slots, command):
    values = {'Brake': 1., 'Steer Left': max(0., -command), 'Steer Right': max(0., command)}
    game.call('input.seq', steps=[{'action': slots[key], 'frames': 16, 'value': value} for key, value in values.items()])
    game.sleep(64)
    return game.call('car')


def ensure_analog_steering(game, slots):
    if game.call('car').get('steer_direct', True):
        return
    try:
        for command in (1., -1., 0.):
            if hold_analog_steering(game, slots, command)['steer_direct']:
                return
    finally:
        game.call('input.release')
    raise SectorRejected('native analog steering did not take over from the primary binding')


def drive_realtime(game, planner, route, slots, baseline, on_start, on_plan):
    """Continuously follow the staged line. Send controls before forecasting or collecting evidence."""
    import numpy as np
    from race_planner import audit_full_drive, audit_native_forecasts

    initial = game.call('car')
    if 'steer_direct' in initial and not initial['steer_direct']:
        raise SectorRejected('native analog steering was not engaged at departure')
    planner.update(initial, simulation_time=0.)
    release_plan = copy(planner)
    release_power = deepcopy(planner.power)
    if on_start:
        on_start()
    seq = game.call('prof.state')['seq']
    rows, max_error, gaps, ages, tick_ages = {}, 0., [], [], []
    latest = baseline
    trace_game = Game(game.build)

    def read_trace(since):
        result = {}
        while True:
            batch = trace_game.call('vehicle.trace', since_tick=since, limit=96)
            result.update((row['tick'], row) for row in batch['samples'])
            if not batch['samples']:
                return since, result
            since = batch['samples'][-1]['tick']
            if since >= batch['latest_tick']:
                return since, result

    actor = initial['car']
    exchange = game.call('input.drive_exchange', car=actor)
    origin = exchange['mission_ms']
    next_trace = .7
    previous = (0., 0., 0., 0)
    began = time.perf_counter()
    last_send = None
    pending, trace = None, None
    comparisons = []
    car = initial

    def publish(pending):
        if pending:
            future, anchor, timestamp = pending
            planner.publish_committed(anchor, timestamp, future.result())
            if on_plan:
                on_plan(planner.decisions, planner.switches, planner.apex_station - APPROACH_LENGTH,
                        planner.wheel_forecast.tolist(), planner.drivetrain_forecast[5].tolist())

    with closing(trace_game), ThreadPoolExecutor(max_workers=2) as workers:
        game.call('state.time', scale=1)
        try:
            while time.perf_counter() - began < 37:
                car = exchange['car']
                observed = exchange['mission_ms']
                observed_tick = exchange['mission_tick']
                now = (observed - origin) / 1000
                position = planar(car['pos'])
                _, error = route.project(position)
                max_error = max(max_error, error)
                if LINE.project(position)[0] > FINISH + .3 or error > 5:
                    break
                output = planner.update(car, simulation_time=now, replan=False)
                forecast_state = deepcopy(planner.power) if pending is None and now >= planner.next_plan else None
                shift = planner.power.request(output.throttle, output.brake, car['gear_max'])
                following = (output.steer, output.throttle, output.brake, shift)
                values = {'Accelerate': output.throttle, 'Brake': output.brake,
                          'Steer Left': max(0., -output.steer), 'Steer Right': max(0., output.steer)}
                steps = [{'action': slots[key], 'frames': 12, 'value': value} for key, value in values.items()]
                if shift:
                    steps.append({'action': slots['Gear Up' if shift > 0 else 'Gear Down'], 'frames': 1})
                exchange = game.call('input.drive_exchange', car=actor, observed_ms=observed, steps=steps)
                while not exchange['queued'] and time.perf_counter() - began < 37:
                    time.sleep(.001)
                    exchange = game.call('input.drive_exchange', car=actor, observed_ms=observed, steps=steps)
                if not exchange['queued']:
                    break
                sent = time.perf_counter()
                age = exchange['observation_age_ms']
                ages.append(age)
                tick_ages.append(exchange['mission_tick'] - observed_tick)
                if last_send is not None:
                    gaps.append(sent - last_send)
                last_send = sent
                if pending and pending[0].done():
                    publish(pending)
                    pending = None
                if forecast_state is not None:
                    delay = age / 1000
                    phases = ((delay, previous), (.016, following))
                    snapshot = copy(planner)
                    pending = workers.submit(snapshot.calculate_committed, car['gear_max'], forecast_state, phases), car, now
                    if car['speed'] > 5:
                        comparisons.append((snapshot, car, forecast_state, delay, following))
                    planner.next_plan = now + .25
                # The exchange sampled before queuing this input. Its gear edge is still ahead of that observation.
                previous = following
                if trace and trace.done():
                    latest, batch = trace.result()
                    rows.update(batch)
                    trace = None
                if trace is None and now >= next_trace:
                    trace = workers.submit(read_trace, latest)
                    next_trace = now + .7
        finally:
            elapsed = time.perf_counter() - began
            game.call('state.time', scale=0)
        publish(pending)
        if trace:
            latest, batch = trace.result()
            rows.update(batch)
        _, batch = read_trace(latest)
        rows.update(batch)
    profile = game.call('prof.frames', since=seq, limit=4096)['frames']['wall_ms']
    native_rows = [rows[tick] for tick in sorted(rows)]
    clock = sum(row['mission_step_ms'] for row in native_rows) / 1000
    release_steps = []
    release_plan.simulate_tracking(np.array([release_plan.selected]), *release_plan.live_rollout,
                                   initial['gear_max'], dynamic=True, check_clearance=False,
                                   power_state=release_power, phases=((.016, (0., 0., 0., 0)),),
                                   record_steps=release_steps, seconds=clock)
    full_drive = audit_full_drive(native_rows, release_steps, planner.dynamics.rotation_centre, planner.wheel_paths)

    instant, instant_wheels = [], []
    for snapshot, anchor, power, delay, command in comparisons:
        phases = ((delay, command), (.016, (*command[:3], 0)))
        motion, _, _, pose = snapshot.predict_line(anchor['gear_max'], power, phases)
        instant.append(((tuple(anchor['pos']), tuple(anchor['velocity'])), snapshot.selected, motion[0]))
        instant_wheels.append(snapshot.wheel_paths(motion[0], pose[0, :, 0]))
    no_delay = audit_native_forecasts(instant, native_rows, wheel_paths=instant_wheels)

    def p95(values):
        return sorted(values)[math.ceil(.95 * len(values)) - 1]

    return car, max_error, rows, no_delay, dict(wall_s=elapsed, sim_s=clock, simulation_ratio=clock / elapsed,
        frame_fps=len(profile) * 1000 / sum(profile), frame_p95_ms=p95(profile), frame_max_ms=max(profile),
        frames_over_33ms=sum(ms > 33.33 for ms in profile),
        control_gap_p95_ms=p95(gaps) * 1000, control_gap_max_ms=max(gaps) * 1000,
        observation_age_p95_ms=p95(ages), observation_age_max_ms=max(ages),
        observation_age_ticks_p95=p95(tick_ages), observation_age_ticks_max=max(tick_ages),
        one_tick_command_fraction=tick_ages.count(1) / len(tick_ages), full_drive=full_drive)


def repeat(game, count, *, entry_speed=ENTRY_SPEED, speed_limit=10.0, corner_accel=4.0, line_offset=0.0,
           start_gear=0, on_start=None, on_plan=None, on_trace=None, apex_profile=None, preview_scale=1.0, adaptive=False,
           realtime=False):
    assert game.call('game')['mission_name'] == 'freekrajina', 'load the countryside freeride first'
    car = game.call('car')
    assert car['which'] == 'driven' and car['engine_on'], car
    geometry = read_vehicle_geometry(game, car)
    driven = entry_speed is None
    assert driven or apex_profile is None, 'an apex profile requires the driven approach'
    route = APPROACH if driven else LINE
    if driven:
        x, z = route.point(route.length / 2)
        others = game.call('world.near', at=[x, 16, z], radius=route.length / 2 + 10, type=4)['actors']
        others = [actor for actor in others if route.project(planar(actor['pos']))[1] < 6]
    else:
        others = game.call('world.near', at=[-1620, 20, 1120], radius=100, type=4)['actors']
    assert not any(actor['actor'] != car['car'] for actor in others), others
    reference = driving_line(line_offset, route, apex_profile)
    if driven:
        start_gear = 1
        fields = game.tool('inspect', at='car.vehicle', fields=['engine_rps_max'])['fields']
        field, = (field for field in fields if field.split()[1] == 'engine_rps_max')
        rpm_limit = float(field.rsplit(' = ', 1)[1]) * 60
        assert 1000 < rpm_limit < 16000, rpm_limit
    planner = None
    control_ticks = 4
    if adaptive:
        from race_planner import Planner, audit_native_forecasts, read_asphalt
        from race_vehicle_dynamics import read_dynamics
        from replay_asphalt import AUTOMATIC_GEARING, PLAYER_MANUAL_GEARING, STEP_MS, native_byte, press as replay_press, replay

        assert driven and apex_profile is None
        road = read_asphalt(game, route)
        dynamics = read_dynamics(game, car)
        finish, _ = route.project(LINE.point(FINISH))
        planner = Planner(road, geometry, APPROACH_LENGTH, finish, line_offset, speed_limit,
                          corner_accel, car['steer_max'], rpm_limit, control_period=control_ticks * STEP_MS / 1000,
                          dynamics=dynamics)
    staging = 0 if driven else max(0, START - 2.2)
    x, z = route.point(staging)
    dx, dz = heading(staging, route)
    x, z = x + dz * line_offset, z - dx * line_offset
    surface = ground(game, x, z, depth=20 if driven else 9)
    assert surface['surface'] == 1, surface
    game.call('world.teleport', actor=car['car'], to=[x, surface['height'] + .15, z], dir=[dx, 0, dz])
    if not planner:
        game.sleep(1200)
    slots = driving_slots(game, analog=realtime)
    if realtime:
        ensure_analog_steering(game, slots)

    def press(action):
        game.tool('input', steps=[{'action': slots[action], 'ms': 100}, {'wait_ms': 100}])

    def set_manual(expected):
        # Only send another edge if the previous native tick left the mode unchanged.
        for _ in range(3):
            if native_byte(game, player, PLAYER_MANUAL_GEARING) == expected:
                return
            replay(game, [{'ticks': 4, 'ms': STEP_MS, 'held': {'Brake': 1},
                           'pressed': {'Manual/Auto Gearing': 1}}])
        if native_byte(game, player, PLAYER_MANUAL_GEARING) != expected:
            raise SectorRejected(f'{game.build}: native manual gearing did not switch to {expected}')

    results = []
    saved = False
    changed_mode = False
    try:
        if planner:
            player = game.call('player')['actor']
            game.call('input.release')
            game.call('state.time', scale=0)
            changed_mode = not native_byte(game, player, PLAYER_MANUAL_GEARING)
            set_manual(1)
            assert native_byte(game, car['car'], AUTOMATIC_GEARING[game.build]) == 0
            gear = game.call('car')['gear']
            for _ in range(car['gear_max'] + 2):
                if gear == start_gear:
                    break
                replay_press(game, 'Gear Up' if gear < start_gear else 'Gear Down')
                gear = game.call('car')['gear']
            replay(game, [{'ticks': 75, 'ms': STEP_MS, 'held': {'Brake': 1}}])
        else:
            for _ in range(3):
                gear = game.call('car')['gear']
                if gear > 0:
                    break
                press('Gear Up')
        if start_gear and not planner:
            assert 0 < start_gear <= car['gear_max'], f'{start_gear} is outside the car\'s forward gears'
            gear = game.call('car')['gear']
            assert gear > 0, gear
            # Automatic mode accepts shifts out of reverse and neutral. Probe only in a forward gear.
            press('Gear Up' if gear < car['gear_max'] else 'Gear Down')
            if game.call('car')['gear'] == gear:
                press('Manual/Auto Gearing')
                changed_mode = True
            for _ in range(car['gear_max']):
                gear = game.call('car')['gear']
                if gear == start_gear:
                    break
                press('Gear Down' if gear > start_gear else 'Gear Up')
        game.call('state.time', scale=0)
        initial = game.call('car')
        assert LINE.project(planar(initial['pos']))[0] < START - .7 and initial['gear'] > 0, initial
        assert not start_gear or initial['gear'] == start_gear, initial['gear']
        if planner:
            assert initial['gear_effective'] == start_gear and math.hypot(*planar(initial['velocity'])) < .05, initial
            assert all(wheel['on_ground'] for wheel in initial['wheels']), initial['wheels']
        game.call('car.save')
        saved = True
        for run in range(count):
            if planner:
                planner.reset()
            game.call('car.restore')
            start = game.call('car')
            assert math.dist(start['pos'], initial['pos']) < .05 and start['engine_on'] and start['gear'] == initial['gear'], start
            baseline = capture(game)[-1]['tick']
            sequence = game.latest()
            if driven:
                starting_speed = math.hypot(*planar(start['velocity']))
                assert starting_speed < .25, start['velocity']
            else:
                game.call('vehicle.body', car=car['car'], velocity=[entry_speed * dx, 0, entry_speed * dz], turn=[0, 0, 0])
            if on_start and not realtime:
                on_start()
            if not planner:
                game.call('state.time', scale=1)
            began = time.monotonic()
            save_at = began + 1.7
            rows = {}
            maximum_error = 0.0
            next_shift = began
            applied_ticks = 0
            runtime = None
            if realtime:
                measured, maximum_error, rows, no_delay, runtime = drive_realtime(game, planner, route, slots,
                                                                                   baseline, on_start, on_plan)
            while not realtime and ((applied_ticks * STEP_MS < 37000) if planner else
                   (time.monotonic() - began < (37 if driven else 13))):
                measured = game.call('car')
                position = planar(measured['pos'])
                progress, _ = LINE.project(position)
                _, error = route.project(position)
                maximum_error = max(maximum_error, error)
                if progress > FINISH + .3 or error > 5:
                    break
                if planner:
                    decision = planner.decisions
                    measured['clutch'] = dynamics.clutch(game)
                    measured['steer_direct'] = False   # input.replay names target the primary slots
                    output = planner.update(measured, simulation_time=applied_ticks * STEP_MS / 1000)
                    if on_plan and decision != planner.decisions:
                        on_plan(planner.decisions, planner.switches, planner.apex_station - APPROACH_LENGTH,
                                planner.wheel_forecast.tolist(), planner.drivetrain_forecast[5].tolist())
                else:
                    output = command(reference, measured, geometry, speed_limit=speed_limit, corner_accel=corner_accel,
                                     preview_scale=preview_scale)
                controls = {'Accelerate': output.throttle, 'Brake': output.brake,
                            'Steer Left': max(0, -output.steer), 'Steer Right': max(0, output.steer)}
                if planner:
                    shift = planner.power.request(output.throttle, output.brake, measured['gear_max'])
                    segment = {'ticks': control_ticks, 'ms': STEP_MS, 'held': controls}
                    if shift:
                        segment['pressed'] = {'Gear Up' if shift > 0 else 'Gear Down': 1}
                    replay(game, [segment])
                    applied_ticks += control_ticks
                    if applied_ticks % 64 == 0:
                        rows.update((sample['tick'], sample) for sample in capture(game))
                    continue
                # Input holds overlap. A zero in the latest command supersedes any previous hold on that slot.
                steps = [{'action': slots[key], 'ms': 110, 'value': value}
                         for key, value in controls.items()]
                now = time.monotonic()
                if driven and now >= next_shift:
                    gear, rpm = measured['gear'], measured['rpm']
                    shift = None
                    if rpm >= .91 * rpm_limit and gear < measured['gear_max'] and output.throttle > .15:
                        shift = 'Gear Up'
                    elif rpm <= .48 * rpm_limit and gear > 1 and output.throttle > .6:
                        shift = 'Gear Down'
                    if shift:
                        steps.append({'action': slots[shift], 'frames': 1})
                        next_shift = now + .85
                game.call('input.seq', steps=steps)
                if time.monotonic() >= save_at:
                    rows.update((sample['tick'], sample) for sample in capture(game))
                    save_at = time.monotonic() + 1.7
                time.sleep(.045)
            game.call('state.time', scale=0)
            game.call('input.release')
            if not realtime:
                rows.update((sample['tick'], sample) for sample in capture(game))
            native_rows = [rows[tick] for tick in sorted(rows) if tick > baseline]
            if planner and not realtime and (len(native_rows) != applied_ticks or
                            any(row['mission_step_ms'] != STEP_MS for row in native_rows)):
                raise SectorRejected('adaptive controller did not receive exactly the scheduled native ticks')
            if on_trace:
                on_trace(native_rows)
            metrics = split_time(rows, baseline, 0 if driven else start_gear, driven=driven)
            if driven:
                metrics.update(departure_m_s=starting_speed, engine_rpm_limit=rpm_limit)
            if planner:
                station = START + metrics['apex_at_m']
                x, z = LINE.point(station)
                dx, dz = heading(station)
                side = metrics['apex_offset_m']
                apex = (x + dz * side, z - dx * side)
                measured_apex = min((row for tick, row in rows.items() if tick > baseline),
                                    key=lambda row: math.dist(apex, planar(row['position_after_native'])))
                position = planar(measured_apex['position_after_native'])
                rail = planner.road.wheel_clearances(position, planar(measured_apex['forward_after_native']),
                                                     geometry.wheel_offsets, route.project(position)[0])
                metrics.update(plans=planner.decisions, path_changes=planner.switches,
                               native_ticks=len(native_rows), native_step_ms=None if realtime else STEP_MS,
                               control_ticks=None if realtime else control_ticks,
                               candidate_count=len(planner.points), sampled_wheel_clearance_m=planner.clearance,
                               planner_median_ms=statistics.median(planner.plan_ms),
                               boundary_corrections=planner.boundary_corrections,
                               planned_apexes_m=sorted(round(s - APPROACH_LENGTH, 2) for s in planner.apex_stations_seen),
                               outside_forecasts=planner.outside_forecasts,
                               forecast_samples=len(planner.forecast_errors),
                               median_forecast_error_m=statistics.median(planner.forecast_errors)
                               if planner.forecast_errors else None,
                               median_reference_error_m=statistics.median(planner.reference_errors)
                               if planner.reference_errors else None,
                               native_forecast=audit_native_forecasts(planner.native_forecasts, native_rows,
                                                                    planner.drivetrain_forecasts, planner.wheel_forecasts,
                                                                    planner.pose_forecasts,
                                                                    rotation_centre=planner.dynamics.rotation_centre),
                               constant_speed_forecast=audit_native_forecasts(planner.constant_forecasts, native_rows),
                               estimated_apex_clearance_m=rail[1 if INSIDE_SIGN > 0 else 0])
                if runtime:
                    metrics['realtime'] = runtime
                    metrics['instant_input_forecast'] = no_delay
            collisions = game.call('events.since', seq=sequence, types='CAR_CRASH', filter={'actor': car['car']})['events']
            if collisions or measured['damage'] != start['damage']:
                raise SectorRejected(f'vehicle contact: {collisions}, damage {measured["damage"]}')
            metrics.update({'model': car['model'], 'wheelbase_m': geometry.wheelbase_m, 'track_m': geometry.track_m,
                            'start_gear': initial['gear'],
                            'max_error_m': maximum_error, 'contacts': len(collisions), 'grass_contacts': 0})
            results.append(metrics)
            printable = {key: value for key, value in metrics.items()
                         if key not in ('native_forecast', 'constant_speed_forecast', 'instant_input_forecast')}
            if planner:
                audit = metrics['native_forecast']
                printable['native_forecast'] = {key: audit[key] for key in ('anchors', 'matched', 'unmatched')}
                printable['native_forecast']['half_second'] = audit['horizons_s'].get('0.5')
                printable['constant_speed_half_second'] = metrics['constant_speed_forecast']['horizons_s'].get('0.5')
            print(f'{game.build} run {run + 1} {printable}', flush=True)
    finally:
        game.call('input.release')
        game.call('state.time', scale=0)
        try:
            if saved:
                game.call('car.restore')
        finally:
            try:
                if changed_mode and planner:
                    set_manual(0)
            finally:
                game.call('state.time', scale=1)
            if changed_mode and not planner:
                press('Manual/Auto Gearing')
    assert max(r['time_s'] for r in results) - min(r['time_s'] for r in results) < .08, results
    assert max(r['entry_m_s'] for r in results) - min(r['entry_m_s'] for r in results) < .10, results
    return results


def repeat_model(game, name, count, **setup):
    original = game.call('car')['car']
    x, z = NODES[0]
    spawned = game.call('world.spawn', car=name, at=[x, 19.68, z], dir=[0, 0, 1])['actor']
    try:
        game.call('world.seat', actor='player', car=spawned, seat=0)
        assert game.call('car')['car'] == spawned, f'player is not driving {name}'
        return repeat(game, count, **setup)
    finally:
        game.call('world.seat', actor='player', car=original, seat=0)
        game.call('world.remove', actor=spawned)


def add_trial_arguments(parser):
    clock = parser.add_mutually_exclusive_group()
    clock.add_argument('--realtime', dest='realtime', action='store_true', help='advance game time continuously (adaptive default)')
    clock.add_argument('--stepped', dest='realtime', action='store_false', help='pause between native control batches for offline comparison')
    parser.set_defaults(realtime=None)
    cars = parser.add_mutually_exclusive_group()
    cars.add_argument('--car', action='append', help='native catalogue name, one argument per car')
    cars.add_argument('--trial', action='append', nargs=6, metavar=('CAR', 'ENTRY', 'CAP', 'GRIP', 'OFFSET', 'GEAR'),
                      help='per-car entry and cap in m/s, lateral budget in m/s^2, offset in metres and gear (0 = unchanged)')
    cars.add_argument('--driven-trial', action='append', nargs=4, metavar=('CAR', 'CAP', 'GRIP', 'OFFSET'),
                      help='accelerate from rest on the approach and shift through the game controls')
    cars.add_argument('--racing-trial', action='append', nargs=9,
                      metavar=('CAR', 'CAP', 'GRIP', 'OFFSET', 'ENTRY', 'APEX', 'EXIT', 'AT', 'PREVIEW'),
                      help='driven trial with entry, apex and exit offsets in metres, fractional apex and steering preview')
    cars.add_argument('--adaptive-trial', action='append', metavar='CAR',
                      help='select the driving line and apex at runtime from native asphalt geometry')
    parser.add_argument('--entry-speed', type=float, default=ENTRY_SPEED, help='default staged entry speed in m/s')
    parser.add_argument('--speed-limit', type=float, default=10, help='default target cap in m/s')


def trial_setups(parser, args):
    if args.realtime is not None and not args.adaptive_trial:
        parser.error('--realtime and --stepped require --adaptive-trial')
    def setup(entry, cap, grip, offset, gear):
        if not all(map(math.isfinite, (cap, grip, offset))) or cap <= 0 or grip <= 0:
            parser.error('trial requires finite settings and positive cap and grip')
        if entry is not None and not 0 < entry <= cap:
            parser.error('staged entry speed must be positive and at most the cap')
        if gear < 0:
            parser.error('gear must be zero or a forward gear')
        return {'entry_speed': entry, 'speed_limit': cap, 'corner_accel': grip, 'line_offset': offset, 'start_gear': gear}

    if args.adaptive_trial:
        return [(name, dict(setup(None, 38, 15, 0, 0), adaptive=True, realtime=args.realtime is not False))
                for name in args.adaptive_trial]
    if args.trial or args.driven_trial or args.racing_trial:
        try:
            if args.racing_trial:
                trials = []
                for name, *values in args.racing_trial:
                    cap, grip, offset, outside, apex, exit_offset, fraction, preview = map(float, values)
                    if not all(map(math.isfinite, (outside, apex, exit_offset))) or not (0 < fraction < 1 and preview > 0 and math.isfinite(preview)):
                        parser.error('line offsets must be finite, apex fraction between 0 and 1, and preview positive')
                    trials.append((name, dict(setup(None, cap, grip, offset, 0),
                                              apex_profile=(outside, apex, exit_offset, fraction), preview_scale=preview)))
                return trials
            if args.driven_trial:
                return [(name, setup(None, *map(float, values), 0)) for name, *values in args.driven_trial]
            return [(name, setup(*map(float, values), int(gear))) for name, *values, gear in args.trial]
        except ValueError:
            parser.error('trial settings must be numbers and GEAR an integer')
    defaults = setup(args.entry_speed, args.speed_limit, 4.0, 0.0, 0)
    return [(name, defaults) for name in args.car or [None]]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--survey-only', action='store_true')
    parser.add_argument('--repeats', type=int, choices=range(1, 6), default=3)
    add_trial_arguments(parser)
    args = parser.parse_args()
    trials = trial_setups(parser, args)
    directory = Path(tempfile.mkdtemp(prefix='asphalt-sector-', dir=Path(ROOT) / 'build'))

    def check(build):
        game = Game(build)
        try:
            data = survey(game)
            if args.driven_trial or args.racing_trial or args.adaptive_trial:
                data['approach'] = survey_approach(game)
            if not args.survey_only:
                was_enabled = game.call('vehicle.trace')['wheel_surfaces']
                assert game.call('vehicle.trace', wheel_surfaces=True)['wheel_surfaces']
                try:
                    if args.trial or args.driven_trial or args.racing_trial or args.adaptive_trial:
                        data['trials'] = [{'car': name, 'setup': setup,
                                           'runs': repeat_model(game, name, args.repeats, **setup)}
                                          for name, setup in trials]
                    else:
                        data['setup'] = trials[0][1]
                        if args.car:
                            data['cars'] = {name: repeat_model(game, name, args.repeats, **setup)
                                            for name, setup in trials}
                        else:
                            data['edge'] = verify_edge(game)
                            print(f'{build} edge {data["edge"]}', flush=True)
                            data['runs'] = repeat(game, args.repeats, **trials[0][1])
                finally:
                    game.call('vehicle.trace', wheel_surfaces=was_enabled)
            with (directory / (build + '.json')).open('x', encoding='utf-8') as output:
                json.dump(data, output)
            print(f'{build} {len(data["rays"])} asphalt rays, {directory}', flush=True)
        finally:
            game.close()

    with ThreadPoolExecutor(1 if trials[0][1].get('realtime') else 2) as pool:
        list(pool.map(check, ('1.0', '1.2')))


if __name__ == '__main__':
    main()
