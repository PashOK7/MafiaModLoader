"""Find a usable fleet size on the original Bolt sector with real vehicles."""

import argparse
from contextlib import closing
from hashlib import sha256
import json
import math
from pathlib import Path, PureWindowsPath
import statistics
import tempfile
from time import perf_counter

from asphalt_sector import APPROACH, FINISH, LINE, ROOT, START, SectorRejected, heading
from bolt_pair import BUILD, FORWARD, SPAWN, WORD_NAMES
from contact_rollout import read_asphalt_tyres
from race_vehicle_dynamics import read_small_rotation_mode
from record_asphalt_sector import ensure_capture_size, fingerprint, publish
from replay_asphalt import Footage, Game, replay

DEFAULT_FLEET_SIZE = 16
DEFAULT_CAR = 'Bolt-Thrower'
TRIAL_SEED = 583863


def load_commands(source):
    receipt = json.loads(source.read_bytes())
    rows, tick, shift = [], 0, None
    for segment in receipt.get('comparison_segments', receipt['segments']):
        assert segment['ms'] == 16
        held = segment['held']
        steer = held.get('Steer Right', 0.) - held.get('Steer Left', 0.)
        row = {'ticks': segment['ticks'], 'gas': held['Accelerate'], 'steer': steer}
        if not tick:
            row['gear'] = 1
        if segment.get('pressed', {}).get('Gear Up'):
            if shift is not None or not tick:
                raise ValueError('expected a single 1 to 2 shift')
            shift = tick
            row['gear'] = 2
        rows.append(row)
        tick += row['ticks']
    if shift is None:
        raise ValueError('the reference is missing its 1 to 2 shift')
    return rows, tick, shift


def variant(index, shift, bend_trim=0.):
    # The first lanes are kept unchanged when the group grows.
    shift_delta = (index % 13 + 1) // 2 * (-1 if index % 2 else 1)
    sway = ((index * 37) % 521 - 260) * .0000028
    return dict(second_gear_tick=shift + shift_delta,
                steering_edits=[[85, 137, sway], [137, 189, -sway],
                                [651, 733, bend_trim]])


def finish(rows):
    start, goal = LINE.point(START), LINE.point(FINISH)
    start_axis, finish_axis = heading(START), heading(FINISH)
    began = False
    for tick, (old, row) in enumerate(zip(rows, rows[1:])):
        if row[6]:
            raise SectorRejected(f'grass at tick {tick + 1}')
        for point, axis, is_finish in ((start, start_axis, False), (goal, finish_axis, True)):
            if is_finish != began:
                continue
            def distance(p):
                return (p[0] - point[0]) * axis[0] + (p[2] - point[1]) * axis[1]
            a, b = distance(old), distance(row)
            if a < 0 <= b:
                fraction = -a / (b - a)
                x = old[0] + (row[0] - old[0]) * fraction - point[0]
                z = old[2] + (row[2] - old[2]) * fraction - point[1]
                if abs(x * axis[1] - z * axis[0]) < 5:
                    if is_finish:
                        return (tick + fraction) * .016
                    began = True
    raise SectorRejected('finish not reached')


def percentile95(values):
    return sorted(values)[math.ceil(len(values) * .95) - 1]


def frame_intervals(game, first, last):
    frames = game.call('prof.frames', since=first, limit=last - first)['frames']
    return [ms for seq, ms, flags in zip(frames['seq'], frames['wall_ms'], frames['flags'], strict=True)
            if first + 2 <= seq <= last - 2 and not flags & 2]


def frame_pacing(intervals):
    intervals = sorted(intervals)
    if not intervals:
        raise RuntimeError('no live Present intervals during the drive')
    return {'frames': len(intervals), 'fps': 1000 / statistics.mean(intervals),
            'p95_ms': percentile95(intervals), 'p99_ms': intervals[math.ceil(len(intervals) * .99) - 1],
            'max_ms': intervals[-1], 'over_20_ms': sum(ms > 20 for ms in intervals),
            'over_24_ms': sum(ms > 24 for ms in intervals)}


def route_rows(readout):
    return [dict(position_after_native=row[:3], after_native={'velocity': (row[3], 0, 0)},
                 gear=row[5], gear_selected=row[13], accelerator=row[8], brake=row[9], steering_angle_rad=row[4],
                 clutch_command=row[10], clutch_engaged=row[16], handbrake=row[11], handbrake_applied=row[12])
            for row in readout[1:]]


def raw_trace(game, index, ticks):
    return [row for start in range(0, ticks + 1, 96)
            for row in game.call('bolt_pair.trace', lane=index, start=start,
                                 limit=min(96, ticks + 1-start))['samples']]


def read_rollout_body(game, actor):
    vehicle = int(actor, 16) + 0x70

    def read(offset, count):
        return game.tool('mem_read', addr=hex(vehicle + offset), size=4 * count, **{'as': 'f32'})['value']

    return dict(rotation_centre=read(0x3f8, 3), inverse_inertia=read(0x438, 3), mass=read(0x5f4, 1)[0])


def read_shift_model(game, car):
    from race_vehicle_dynamics import read_dynamics

    drive = read_dynamics(game, car).drivetrain
    engine, chassis = drive.engine, drive.chassis
    if not engine or not chassis or not drive.launch_rpm or not 2 <= car['gear_max'] < 8:
        raise ValueError(f'missing native powertrain calibration for {car["model"]}')
    start, end = (rpm / 60 for rpm in drive.launch_rpm)
    curve = [[rpm / 60, torque] for rpm, torque in zip(engine.curve_rpm, engine.curve_torque, strict=True)]
    ratios = [[ratio, 60 * ratio / scale if scale else 0.]
              for ratio, scale in zip(engine.raw_ratios, drive.rpm_per_speed, strict=True)]
    return dict(power=[engine.minimum_throttle, engine.drag_at_redline, engine.health, engine.clutch_torque,
                       engine.inertia, curve[-1][0], start, end, end, drive.clutch_target, *ratios[1],
                       drive.clutch_release, drive.clutch_recovery],
                curve=curve, ratios=ratios + [[0., 0.]] * (8 - len(ratios)), gear_count=car['gear_max'],
                mass_radius=chassis.mass * chassis.wheel_radius, rolling=chassis.rolling_acceleration,
                aero=chassis.aero_drag)


def read_brake_model(game, actor):
    vehicle = int(actor, 16) + 0x70

    def read(address, count=1, kind='f32'):
        return game.tool('mem_read', addr=hex(address), size=count * 4, **{'as': kind})['value']

    table, = read(vehicle + 0xc38, kind='u32')
    wheels = read(table, 4, 'u32')
    steer_linearity, clutch_linearity = read(vehicle + 0x198, 2)
    cap_gear, = read(vehicle + 0x224, kind='u32')
    if cap_gear >= 0x80000000:
        cap_gear -= 0x100000000
    locked_grip = [coefficients[5] for coefficients in read_asphalt_tyres(game, wheels)]
    return dict(max_force=[read(wheel + 0x118)[0] for wheel in wheels],
                parking_wheels=[bool(read(wheel + 0x120, kind='u32')[0] & 4) for wheel in wheels],
                parking_force=read(vehicle + 0x3b0)[0], parking_ramp=read(vehicle + 0x3b4)[0],
                service_ramp=read(vehicle + 0x3c8)[0], steer_linearity=steer_linearity,
                clutch_linearity=clutch_linearity, launch_rearm_rps=read(vehicle + 0x5c0)[0],
                drive_cap_gear=cap_gear, locked_grip=locked_grip)

def best_screened_result(groups):
    clean = [group for group in groups if group['winner'] is not None
             and not group['pair_contacts'] and group['native_p95_ms'] <= 16
             and len(group['results']) == group['size']
             and all('time_s' in item for item in group['results'])]
    return min(clean, key=lambda group: min(item['time_s'] for item in group['results']), default=None)


class Fleet:
    def __init__(self, game, common, ticks, shift, trim, follow, fast_spawn, main_audio=True, skip_settle=False,
                 long_route=None, raw_controls=False, expanded_search=False, predict_shifts=False,
                 saved_plan=None, action_plans=None, trace_lanes=(), secondary=False, settle_seed=None,
                 car_name=DEFAULT_CAR, expected_release=None, target_times=None, target_time=None):
        self.game, self.common, self.ticks, self.shift, self.trim = game, common, ticks, shift, trim
        self.fast_spawn = fast_spawn or settle_seed is not None
        self.main_audio = main_audio
        self.skip_settle = skip_settle or settle_seed is not None
        self.long_route = long_route
        self.raw_controls = raw_controls
        self.preview_tracking = bool(saved_plan and saved_plan.get('preview_tracking', False))
        self.action_plans = action_plans
        self.trace_lanes = trace_lanes
        self.brakes = None
        self.native_traces = {}
        self.secondary = secondary
        self.car_name = car_name
        self.expected_release = expected_release
        self.target_times = target_times or {}
        self.target_time = target_time
        self.settle_seed = settle_seed
        self.shift_model = None
        self.powertrain = None
        self.wheel_footprint = []
        self.road = []
        if long_route:
            self.road = long_route.road
            self.ticks = long_route.ticks
            self.common = [{'gas': 1, 'gear': 1, 'ticks': self.ticks}]
        elif follow:
            for station, (x, z) in zip(APPROACH.distance, APPROACH.points, strict=True):
                fx, fz = heading(station, APPROACH)
                cap = 27.5 - 7 * max(0., min(1., (station - 105) / 65))
                self.road.append([x, z, fz, -fx, cap])
            self.common = [*common, {'gas': 1., 'steer': 0., 'ticks': 1110 - ticks}]
            self.ticks = 1110
        # The host's on-ground spawn calls CalmVehicle with a real-time
        # timeout. Air spawn bypasses it and lets the fixture own every tick.
        point = SPAWN if settle_seed is None else [SPAWN[0], SPAWN[1] + 6., SPAWN[2]]
        fixture = self.spawn(point, ground=settle_seed is None)
        self.car_model = PureWindowsPath(game.call('model.file', actor=fixture)['file']).name
        settle_ticks = 75
        if settle_seed is not None:
            ground = game.call('world.ground', at=SPAWN)
            if not ground['hit'] or ground['surface'] != 1:
                raise RuntimeError('fixed release requires the surveyed asphalt')
            staging = [SPAWN[0], ground['height'] + .5, SPAWN[2]]
            placed = game.call('world.teleport', actor=fixture, to=staging, dir=FORWARD, repair=False)
            if placed.get('actor') != fixture:
                raise RuntimeError(f'could not place the fixed release fixture: {placed}')
            game.call('bolt_pair.arm', cars=[dict(actor=int(fixture, 16), seed=settle_seed,
                                                commands=[{'gas': 0, 'ticks': settle_ticks}])])
        replay(game, [{'ticks': settle_ticks, 'ms': 16}])
        if settle_seed is not None:
            settled = game.call('bolt_pair.trace')
            if settled['wrong_step'] or not any(settled['draws']):
                raise RuntimeError('fixture settling did not use the native seeded wheel stream')
            game.call('bolt_pair.disarm')
        if trace_lanes:
            self.brakes = read_brake_model(game, fixture)
        if long_route and long_route.sport:
            from race_steering import read_vehicle_geometry
            car = game.call('car', car=fixture)
            self.wheel_footprint = read_vehicle_geometry(game, car).wheel_offsets
            self.powertrain = read_shift_model(game, car) if predict_shifts or long_route.optimize_speed else None
            if saved_plan is None:
                long_route.racing_profile(self.wheel_footprint, expanded_search, self.powertrain)
            else:
                if saved_plan['route_sha256'] != long_route.hash:
                    raise ValueError('saved plan belongs to a different road network')
                wheels = saved_plan.get('wheels', self.wheel_footprint) if saved_plan['profile'].get('cold_search') else saved_plan['wheels']
                for name, rows, width, count in (
                    ('road', saved_plan['road'], 5, len(long_route.reference_road)),
                    ('edges', saved_plan['edges'], 2, len(long_route.reference_road)),
                    ('wheels', wheels, 2, 4),
                ):
                    if len(rows) != count or any(len(row) != width or not all(map(math.isfinite, row)) for row in rows):
                        raise ValueError(f'invalid saved plan {name}')
                if any(math.dist(measured, saved) > .01 for measured, saved in
                       zip(self.wheel_footprint, wheels, strict=True)):
                    raise ValueError('saved plan wheel geometry differs from the live car')
                long_route.road, long_route.edges = saved_plan['road'], saved_plan['edges']
                long_route.planner = saved_plan['profile']
                self.wheel_footprint = wheels
            if predict_shifts:
                self.shift_model = self.powertrain
                if saved_plan and 'gear_unlock_ticks' in saved_plan:
                    self.shift_model['gear_unlock_ticks'] = saved_plan['gear_unlock_ticks']
                if saved_plan and 'longitudinal' in saved_plan:
                    self.shift_model['longitudinal'] = saved_plan['longitudinal']
            self.road = long_route.road
        game.call('car.save', car=fixture)
        if self.fast_spawn:
            game.call('bolt_pair.save_release', actor=int(fixture, 16))
        assert game.call('bolt_pair.arm', cars=[dict(actor=int(fixture, 16), seed=TRIAL_SEED, commands=[{'gas': 0}])])
        sample = dict(zip(WORD_NAMES, game.call('bolt_pair.trace')['samples'][0], strict=True))
        keys = ['travel[x]', 'travel[y]', 'travel[z]', *(f'roughness[{i}]' for i in range(5)),
                *(f'visual_quat[{i}]' for i in range(4))]
        self.release = [[sample[f'wheel[{wheel}].{name}'] for name in keys] for wheel in range(4)]
        game.call('bolt_pair.disarm')
        game.call('world.remove', actor=fixture)
        replay(game, [{'ticks': 1, 'ms': 16}])

    def spawn(self, point, *, ground=True):
        return self.game.call('world.spawn', car=self.car_name, at=point, dir=FORWARD, ground=ground)['actor']

    def spawn_cars(self, count):
        game = self.game
        staging = [a + 10 * b for a, b in zip(SPAWN, FORWARD, strict=True)]
        if self.fast_spawn:
            if self.skip_settle:
                staging[1] += 10
            return [hex(actor) for start in range(0, count, 32)
                    for actor in game.call('bolt_pair.spawn_group', count=min(32, count - start),
                                           staging=staging, direction=FORWARD, model=self.car_model)]
        cars = []
        for _ in range(count):
            actor = self.spawn(staging)
            cars.append(actor)
            game.call('car.restore', car=actor)
        return cars

    def remove_cars(self, cars):
        if self.fast_spawn:
            self.game.call('bolt_pair.remove_group')
        else:
            for actor in cars:
                self.game.call('world.remove', actor=actor)

    def prepare_release(self, inputs, audio_lane=0):
        assert self.game.call('bolt_pair.arm', cars=inputs, filter=len(inputs) > 1,
                              main_audio=self.main_audio, audio_lane=audio_lane, common=[{'gas': 0, 'ticks': 3}])
        replay(self.game, [{'ticks': 3, 'ms': 16}])

    def drive(self, progress=None):
        wall, intervals = 0., []
        for start in range(0, self.ticks, 3000):
            count = min(3000, self.ticks - start)
            first_frame = self.game.call('prof.state')['seq']
            started = perf_counter()
            callback = (lambda tick: progress(start + tick)) if progress else None
            replay(self.game, [{'ticks': count, 'ms': 16}], callback, timeout_s=180 if progress else None)
            wall += perf_counter() - started
            intervals.extend(frame_intervals(self.game, first_frame, self.game.call('prof.state')['seq']))
        return wall, frame_pacing(intervals)

    def read_route(self, index, wheel_materials=False, wheel_material_mask=False):
        if not self.long_route:
            return self.game.call('bolt_pair.trace', lane=index, route=True)
        rows, ticks = [], []
        for start in range(0, self.ticks + 1, 500):
            receipt = self.game.call('bolt_pair.trace', lane=index, route=True, start=start, limit=500,
                                     wheel_materials=wheel_materials, wheel_material_mask=wheel_material_mask)
            rows.extend(receipt['route'])
            ticks.extend(receipt['mission_ticks'])
        return dict(receipt, route=rows, mission_ticks=ticks)

    def attempt(self, indices, witnesses, video_dir=None, chase=False, camera_lane=None, audio=False, ghosts=(),
                future_path=None, planned_path=None, capture_every=1):
        game = self.game
        count = len(indices)
        focus = indices.index(camera_lane) if camera_lane is not None else 0
        started = perf_counter()
        cars = self.spawn_cars(count)
        spawn_s = perf_counter() - started
        print(f'{count} cars spawned and restored in {spawn_s:.3f}s', flush=True)
        plans = self.action_plans['plans'] if self.action_plans else None
        preview = self.action_plans.get('live_preview') if self.action_plans else None
        preview_modes = self.action_plans.get('preview_modes', []) if preview else []
        preview_policies = self.action_plans.get('preview_policies', []) if preview else []
        seed_group = len(plans) if plans else 1
        inputs = [dict(actor=int(actor, 16), seed=TRIAL_SEED + ((index // seed_group) % 3), wheel_release=self.release)
                  for actor, index in zip(cars, indices, strict=True)]
        self.prepare_release(inputs, focus)
        rollout_body = read_rollout_body(game, cars[0]) if self.long_route and self.long_route.sport and self.secondary else None
        if preview:
            scene = preview['scene']
            forecast_body = dict(rotation_centre=scene['rotation_centre'],
                                 inverse_inertia=scene['chassis']['inverse_inertia'], mass=scene['chassis']['mass'])
            if forecast_body != rollout_body:
                raise ValueError('preview body differs from the restored Bolt. Export it from a calibrated fleet witness')
        game.call('camera.game', follow=cars[focus])
        camera = game.call('camera.game', mode=9)
        if camera['mode'] != 9 or camera['car'] is None or int(camera['car'], 16) != int(cars[focus], 16):
            raise RuntimeError(f'native chase camera did not select the requested car: {camera}')
        if self.long_route:
            inputs = [dict(row, **self.long_route.variant(self.action_plans['reference_lane'] if self.action_plans else index))
                      for row, index in zip(inputs, indices, strict=True)]
            if plans:
                key = 'spatial_pedal_edits' if self.action_plans.get('spatial') else 'pedal_edits'
                launches = self.action_plans.get('launches', [None] * len(plans))
                tick_brakes = self.action_plans.get('tick_brakes', [None] * len(plans))
                transitions = self.action_plans.get('steering_transitions', [0.] * len(plans))
                for row, index in zip(inputs, indices, strict=True):
                    choice = index % len(plans)
                    row[key] = plans[choice]
                    row['steering_transition'] = transitions[choice]
                    if 'profiles' in self.action_plans:
                        row['sport_profile'] = dict(self.action_plans['profiles'][choice],
                                                    temperature=self.action_plans['temperatures'][choice])
                    if preview:
                        row['preview_mode'] = preview_modes[choice]
                        row['preview_policy'] = preview_policies[choice]
                    if launches[choice] is not None:
                        row['timed_launch'] = launches[choice]
                    if tick_brakes[choice] is not None:
                        row['tick_brake'] = tick_brakes[choice]
        else:
            inputs = [dict(row, **variant(index, self.shift, self.trim),
                           offset=(((index * 37 + 260) % 521) - 260) * .0025)
                      for row, index in zip(inputs, indices, strict=True)]
        preview_options = (dict(preview_model=preview, preview_range=preview['preview_range'],
                                preview_every=preview['preview_every']) if preview else {})
        timing_path = planned_path or future_path
        target_s = self.target_time
        if target_s is None:
            target_s = timing_path['time_s'] if timing_path else self.target_times.get(indices[focus])
        gates = self.long_route.gates if self.long_route else [
            dict(centre_xz=LINE.point(station), forward_xz=heading(station), bounds_m=[-5., 5.])
            for station in (START, FINISH)
        ]
        timing = dict(gates=gates)
        if target_s is not None:
            timing['target_s'] = target_s
        assert game.call('bolt_pair.arm', cars=inputs, filter=count > 1, common=self.common,
                         road=self.road, primary_controls=not self.secondary, secondary_controls=self.secondary,
                         chase=camera_lane is None and chase and video_dir is None,
                         main_audio=self.main_audio, audio_lane=focus,
                         race_hud=True, race_timing=timing,
                         edges=self.long_route.edges if self.long_route else [], wheel_footprint=self.wheel_footprint,
                         capture_audio=audio, raw_controls=self.raw_controls, preview_tracking=self.preview_tracking,
                         shift_model=self.shift_model, **preview_options)
        if self.expected_release is not None:
            initial, = game.call('bolt_pair.trace')['samples']
            if initial != self.expected_release:
                changed = [name for name, expected, actual in zip(WORD_NAMES, self.expected_release, initial, strict=True)
                           if expected != actual]
                raise RuntimeError(f'native start differs from calibration in {", ".join(changed)}')
        if self.long_route and self.long_route.sport:
            driver = game.call('bolt_pair.fleet')
            if driver.get('feedback_backend') != 'rust' or driver.get('preview_tracking', False) != self.preview_tracking:
                raise RuntimeError('sport mode did not arm the requested Rust feedback controller')
            expects_physical = bool((self.shift_model or {}).get('longitudinal', {}).get('service_ramp', 0.))
            if bool(driver.get('physical_pedals', False)) != expects_physical:
                raise RuntimeError('sport mode did not arm the requested longitudinal controller')
        if ghosts:
            from race_ghost import start_fleet_ghosts, verify_fleet_ghosts
            start_fleet_ghosts(game, ghosts, cars[focus], cars[:focus] + cars[focus + 1:])
        if future_path:
            game.call('race_ghost.paths', paths=future_path['paths'], anchor_actor=int(cars[focus], 16),
                      road_xz=future_path['road_xz'])
        if planned_path:
            game.call('race_ghost.paths', paths=planned_path['paths'], anchor_actor=int(cars[focus], 16),
                      road_xz=[row[:2] for row in self.road])
        if video_dir is not None:
            with Footage(game, video_dir, '', simulation=True, capture_every=capture_every) as film:
                wall, pacing = self.drive(film.progress)
            after = game.call('camera.game')
            if (after['mode'], after['car']) != (camera['mode'], camera['car']):
                raise RuntimeError(f'native chase camera changed during capture: {after}')
        else:
            wall, pacing = self.drive()
        planned_segments = game.call('race_ghost.status')['peak_future_segments'] if planned_path else 0
        if planned_path and not planned_segments:
            raise RuntimeError('no desired wheel segments were submitted to the native renderer')
        ghost_measurement = verify_fleet_ghosts(game, ghosts, self.ticks) if ghosts else None
        if planned_path and not ghosts:
            game.call('race_ghost.stop')
        if future_path and not ghost_measurement['peak_future_segments']:
            raise RuntimeError('no future-path segments were drawn during the drive')
        present = game.call('prof.state').get('frame', {})
        status = game.call('bolt_pair.fleet')
        if not status['hud_frames']:
            raise RuntimeError('the game did not render the selected car’s telemetry')
        if planned_path:
            planned_path['observed'] = dict(peak_future_segments=planned_segments, hud_frames=status['hud_frames'])
        if self.long_route and self.long_route.sport and status.get('feedback_ticks') != [self.ticks] * count:
            raise RuntimeError('a native step did not run the Rust feedback controller')
        previews = dict(zip(indices, status['previews'], strict=True)) if preview else {}
        if preview and any(row['errors'] or row['mode'] != preview_modes[i % len(plans)]
                           or row['policy'] != preview_policies[i % len(plans)]
                           or row['mode'] and not row['observations'] for i, row in previews.items()):
            raise RuntimeError('a configured lane did not produce valid native previews')
        soundtrack = None
        sound = game.call('bolt_pair.audio') if audio else None
        if audio and video_dir is not None:
            if not sound or sound['ticks'] != self.ticks or not sound['bytes'] or not sound['peak'] > 0:
                raise RuntimeError(f'native leader audio is unavailable: {sound}')
            soundtrack = video_dir / 'leader.wav'
            with soundtrack.open('xb') as output:
                for offset in range(0, sound['bytes'], 65536):
                    output.write(bytes.fromhex(game.call('bolt_pair.audio', offset=offset)['hex']))
            if soundtrack.stat().st_size != sound['bytes']:
                raise RuntimeError('incomplete native leader audio export')
        if status['wrong_step'] or status['ticks'] != [self.ticks] * count:
            raise RuntimeError(f'missing native steps: {status["ticks"]}')
        if self.main_audio and any(enabled for i, enabled in enumerate(status['audio_enabled']) if i != focus):
            raise RuntimeError('a secondary fleet car still has native audio enabled')
        results, paths = [], []
        for index, lane in enumerate(indices):
            schedule = inputs[index].get('tick_brake')
            check_surface = bool(self.preview_tracking and self.action_plans and 'road_materials' in self.action_plans)
            receipt = self.read_route(index, wheel_materials=schedule is not None or check_surface,
                                      wheel_material_mask=check_surface)
            if receipt['mission_ticks'] != list(range(1, self.ticks + 1)):
                raise RuntimeError(f'lane {lane} missed a mission tick')
            path = receipt['route']
            paths.append(path)
            measured = {'lane': lane, 'body_queries': receipt['body_exclusions'], 'wheel_queries': receipt['wheel_exclusions']}
            if self.long_route:
                measured.update(self.long_route.result(path))
                measured['gear_refused'] = receipt.get('gear_refused', 0)
                unlock = self.shift_model.get('gear_unlock_ticks', ()) if self.shift_model else ()
                if unlock:
                    for gear, tick in enumerate(unlock):
                        if tick and any(row[5] == gear or row[13] == gear for row in path[:tick + 1]):
                            raise RuntimeError(f'lane {lane} used locked gear {gear} before tick {tick}')
                if self.shift_model and measured['gear_refused']:
                    measured.pop('time_s', None)
                    measured['rejected'] = 'native SetGear refused a predicted shift'
            else:
                try:
                    measured['time_s'] = finish(path)
                except SectorRejected as error:
                    measured['rejected'] = str(error)
            if 'rejected' in measured:
                measured['last_xz'] = [path[-1][0], path[-1][2]]
                measured['sampled_path'] = path[::50]
            if (schedule is not None or check_surface) and 'finish_s' in measured:
                finish_sample = math.ceil(measured['finish_s'] / .016)
                allowed_materials = self.action_plans.get('road_materials', [1])
                allowed_mask = sum(1 << material for material in allowed_materials)
                if schedule is not None:
                    first_sample = schedule['first_tick'] + 1
                    expected = schedule['pressures'][:max(0, finish_sample + 1 - first_sample)]
                    applied = path[first_sample:first_sample + len(expected)]
                    if not expected or any(abs(sample[9] - pressure) > 1e-5
                                           for sample, pressure in zip(applied, expected, strict=True)):
                        raise RuntimeError('native fleet did not apply the saved tick-brake commands')
                    measured['brake_ticks_verified'] = len(expected)
                for tick, sample in enumerate(path[1:finish_sample + 1], 1):
                    if len(sample) < 18 or len(sample[17]) != 4:
                        raise RuntimeError('native fleet did not report four wheel materials')
                    materials = sample[17]
                    if check_surface and len(sample) < 19:
                        raise RuntimeError('native fleet did not report loaded wheel materials')
                    if (check_surface and sample[18] & ~allowed_mask
                            or any(material is not None and material not in allowed_materials for material in materials)):
                        measured['first_non_asphalt'] = dict(tick=tick, materials=materials)
                        measured['rejected'] = 'native wheel contacted non-asphalt'
                        measured.pop('time_s', None)
                        break
            results.append(measured)
        if planned_path and 'line_audit' in planned_path:
            from race_ghost import audit_planned_line

            measured = results[focus]
            if 'first_non_asphalt' in measured:
                last = measured['first_non_asphalt']['tick']
            elif measured.get('finish_s') is not None:
                last = math.ceil(measured['finish_s'] / .016)
            else:
                last = len(paths[focus]) - 1
            measured['line_tracking'] = audit_planned_line(planned_path['line_audit'], paths[focus][:last + 1])
        race_timing = status.get('race_timing')
        hud_target = race_timing.get('target_s') if race_timing else None
        if not race_timing or (hud_target is None) != (target_s is None) or (
                target_s is not None and not math.isclose(target_s, hud_target, rel_tol=0., abs_tol=1e-7)):
            raise RuntimeError('the HUD did not receive the camera car’s target time')
        finish_s = results[focus].get('finish_s' if self.long_route else 'time_s')
        if self.long_route or finish_s is not None:
            hud_finish = race_timing['finish_s']
            if (finish_s is None) != (hud_finish is None) or (
                    finish_s is not None and not math.isclose(finish_s, hud_finish, rel_tol=0., abs_tol=1e-7)):
                raise RuntimeError(f'HUD finish {hud_finish} differs from the camera car’s native finish {finish_s}')
        release_fingerprints = {}
        if self.settle_seed is not None:
            for i, lane in enumerate(indices):
                sample = game.call('bolt_pair.trace', lane=i, limit=1)['samples'][0]
                release_fingerprints[lane] = sha256(json.dumps(sample).encode('ascii')).hexdigest()
        reference = {lane: raw_trace(game, i, self.ticks) for i, lane in enumerate(indices) if lane in witnesses}
        self.native_traces = {
            lane: dict(raw=raw_trace(game, i, self.ticks), path=paths[i],
                       brakes=self.brakes, native_shift_model=self.shift_model)
            for i, lane in enumerate(indices) if lane in self.trace_lanes
        }
        clip = None
        if video_dir is not None:
            commands = [row[7] for row in paths[focus][1:]]
            segments = [{'held': {'Steer Right': max(0., angle), 'Steer Left': max(0., -angle)}, 'ticks': 1} for angle in commands]
            fastest = min((row['time_s'] for row in results if 'time_s' in row), default=self.ticks * .016)
            label = 'Лидер' if camera_lane is not None else f'{count} машин'
            if self.action_plans:
                label += ' · поиск Rust' if self.action_plans.get('spatial') else ' · торможение'
            elif self.long_route and self.long_route.optimize_speed:
                label += ' · расчёт скорости'
            elif self.long_route and self.long_route.speed_limits:
                label += ' · новый темп'
            elif self.shift_model:
                label += ' · прогноз КПП'
            elif self.long_route and self.long_route.sport:
                label += ' · ступени' if self.raw_controls else ' · плавно'
            clip = film.clip(route_rows(paths[focus]), segments,
                             {'time_s': self.ticks * .016, 'trial_name': label,
                              'fastest_s': fastest}, game.call('car', car=cars[focus])['steer_max'],
                             native_tick_telemetry=True)
            clip['soundtrack'] = soundtrack
            clip['native_hud'] = True
            if future_path:
                clip['measurement']['future_path'] = True
                errors = [math.hypot(a[0] - b[0], a[2] - b[2]) for a, b in
                          zip(paths[focus][:future_path['length']], future_path['reference_xyz'], strict=True)]
                ghost_measurement['future_path'] = dict(reference_s=future_path['time_s'],
                                                       position_p95_m=percentile95(errors), position_max_m=max(errors))
            finish_key = 'finish_s' if self.long_route else 'time_s'
            finish_rows = [results[focus]] if camera_lane is not None else results
            if all(finish_key in row for row in finish_rows):
                seconds = max(row[finish_key] for row in finish_rows)
                clip['measurement']['time_s'] = seconds
                last = math.ceil(seconds / .016) + 125
                clip['end'] = next((instant for instant, tick in film.timeline if tick >= last), clip['end'])
        game.call('camera.game', follow='player')
        game.call('bolt_pair.disarm')
        self.remove_cars(cars)
        replay(game, [{'ticks': 1, 'ms': 16}])
        return dict(size=count, ticks=self.ticks, results=results, wall_s=wall, spawn_s=spawn_s, present=present,
                    frame_pacing=pacing,
                    keep_small_rotations=read_small_rotation_mode(game),
                    audio_enabled=sum(status['audio_enabled']), main_audio=status['audio_enabled'][focus],
                    camera_lane=indices[focus], camera_mode=camera['mode_name'],
                    **({'release_fingerprints': release_fingerprints} if release_fingerprints else {}),
                    feedback_backend=status.get('feedback_backend'), feedback_ticks=status.get('feedback_ticks'), leader_audio=sound,
                    preview_tracking=self.preview_tracking,
                    race_timing=race_timing, hud_frames=status['hud_frames'],
                    **({'ghosts': ghost_measurement} if ghost_measurement is not None else {}),
                    **({'previews': previews} if preview else {}),
                    **({'rollout_body': rollout_body} if rollout_body is not None else {}),
                    car_shadows_enabled=sum(status['shadows_enabled']),
                    native_p95_ms=percentile95(status['native_ms']),
                    native_max_ms=max(status['native_ms']), pair_contacts=status['pair_contacts'],
                    distinct_paths=len({tuple(tuple(p[:3]) for p in route) for route in paths})), reference, clip


def cold_planned_path(args, long_route, road, edges):
    from race_ghost import planned_fleet_paths

    track = dict(road=road, edges=edges, offset=0., finish_index=long_route.finish_index)
    lane = args.camera_lane
    policy = dict(plan=args.brake_plan['plans'][lane], launch=args.brake_plan['launches'][lane])
    if 'longitudinal' in args.saved_plan:
        policy['longitudinal'] = args.saved_plan['longitudinal']
    racer = args.racer or Path(ROOT) / 'build/race-rust/release/race-rollout.exe'
    path = planned_fleet_paths(args.overlay_scene, args.planned_request, policy, track, racer)
    print(f"Rust planned wheel paths ready at {path['time_s']:.3f}s modeled finish", flush=True)
    return path


def main(args):
    calibration = json.loads(args.calibration_release.read_bytes()) if args.calibration_release else None
    if calibration is not None and (
            (args.car or DEFAULT_CAR) != calibration['car'] or args.settle_seed != calibration['settle_seed']
            or calibration['trial_seed'] != TRIAL_SEED or len(calibration['release']) != len(WORD_NAMES)):
        raise ValueError('calibration requires matching car, settling seed and trial seed')
    long_route = None
    if args.long_route:
        from survey_bolt_route import LongRoute, read_network
        long_route = LongRoute(json.loads(args.long_route.read_bytes()), sport=args.sport,
                               speed_limits=args.speed_limits, speed_zone=args.speed_zone,
                               optimize_speed=args.optimize_speed, candidate_rank=args.candidate_rank)
        if args.deadline is not None:
            long_route.ticks = min(long_route.ticks, math.ceil(args.deadline / .016))
    common, ticks, shift = ([], 0, 0) if long_route else load_commands(args.source)
    target = args.video_output or Path(ROOT) / 'build/sector-measurement.mp4'
    previous = fingerprint(target)
    archive = args.output
    if archive.exists():
        raise FileExistsError(archive)
    ghosts = ()
    if args.ghost:
        from race_ghost import fleet_future_path, fleet_ghost
        ghosts = tuple(fleet_ghost(path, long_route.hash, long_route.ticks) for path in args.ghost)
    future_path = None
    if args.future_path:
        plans = args.brake_plan['plans']
        scene = json.loads(args.overlay_scene.read_bytes()) if args.overlay_scene else args.brake_plan['live_preview']['scene']
        future_path = fleet_future_path(args.future_path, long_route.hash, long_route.ticks,
                                        scene, plans[args.camera_lane % len(plans)])
    planned_path = None
    if args.planned_request and (not args.cold_entrants or not args.video):
        planned_path = cold_planned_path(args, long_route, args.saved_plan['road'], args.saved_plan['edges'])
    resolution = args.resolution or ([1920, 1080] if args.video else [1280, 720])
    with closing(Game(BUILD, 4, target=args.game)) as game, tempfile.TemporaryDirectory(prefix='.bolt-fleet-', dir=target.parent) as work:
        assert not game.tool('game_status')['running'], 'lab is in use'
        pid = game.tool('game_launch', profile=4, go='freeride', kind='countryside',
                        background=True, fullscreen=False, resolution=resolution, traffic=0, pedestrians=0,
                        police=0)['started']
        graphics_changed = False
        try:
            if args.video:
                ensure_capture_size(game, pid, resolution)
            game.call('hud.game', show=False)
            game.call('input.release')
            game.call('state.time', scale=0)
            game.call('mod.load', id='bolt_pair')
            if ghosts or args.planned_request:
                game.call('mod.load', id='race_ghost')
            if long_route and read_network(game)[2] != long_route.hash:
                raise ValueError('the surveyed road network differs from this lab')
            trace_lanes = set(args.diagnostic_lanes or ())
            if args.brake_reference:
                trace_lanes.add(args.camera_lane)
            fleet = Fleet(game, common, ticks, shift, args.trim, args.follow, args.fast_spawn or args.lite,
                          main_audio=not args.all_car_audio, skip_settle=args.skip_settle, long_route=long_route,
                          raw_controls=args.raw_controls, expanded_search=args.expanded_search,
                          predict_shifts=args.predict_shifts, saved_plan=args.saved_plan, action_plans=args.brake_plan,
                          trace_lanes=trace_lanes, secondary=args.secondary, settle_seed=args.settle_seed,
                          car_name=args.car or DEFAULT_CAR, expected_release=calibration['release'] if calibration else None,
                          target_times=args.target_times, target_time=args.target_time)
            if calibration is not None and fleet.car_model != calibration['model']:
                raise ValueError('the live model file differs from the calibrated car')
            previous_setup = None
            if args.compare_setup:
                fleet.fast_spawn = False
                fleet.main_audio = False
                full = game.call('bolt_pair.graphics', lite=False)
                record, raw, _ = fleet.attempt(list(range(args.sizes[0])), (0, 1), chase=args.chase)
                previous_setup = record, raw, full
                fleet.fast_spawn = True
                fleet.main_audio = not args.all_car_audio
            graphics = game.call('bolt_pair.graphics', lite=args.lite)
            graphics_changed = args.lite
            if args.lite:
                assert graphics == {'shadows': 0, 'particles': 0}, graphics
            baselines, groups = {}, []
            if args.witnesses:
                for lane in (0, 1):
                    record, raw, _ = fleet.attempt([lane], (lane,))
                    baselines.update(raw)
                    print('solo', lane, record['results'], flush=True)
            for group, size in enumerate(args.sizes):
                if args.screen_finalists and group:
                    long_route.candidate_rank = args.candidate_rank + group
                    long_route.racing_profile(fleet.wheel_footprint, args.expanded_search, fleet.powertrain)
                    fleet.road = long_route.road
                last_group = group == len(args.sizes) - 1
                folder = Path(work) / f'fleet-{size}' if args.video and last_group else None
                witnesses = tuple(set(baselines) | (set(previous_setup[1]) if previous_setup else set()))
                indices = args.verified_lanes if args.from_result else list(range(size))
                qualification = None
                if folder is not None and args.cold_entrants:
                    qualified, reference, _ = fleet.attempt(indices, (0,), camera_lane=args.camera_lane)
                    clean = [result for result in qualified['results'] if 'time_s' in result]
                    if not clean or qualified['pair_contacts']:
                        raise RuntimeError('the cold field has no clean native qualification')
                    winner = min(clean, key=lambda result: result['time_s'])
                    print(f"Qualified lane {winner['lane']} at {winner['time_s']:.3f}s on the saved film release", flush=True)
                    args.camera_lane = winner['lane']
                    profile = args.brake_plan['profiles'][args.camera_lane]
                    fleet.road = long_route.road = profile['road']
                    long_route.edges = profile['edges']
                    if args.planned_request:
                        planned_path = cold_planned_path(args, long_route, fleet.road, long_route.edges)
                    qualification = dict(winner=args.camera_lane, times_s={r['lane']: r['time_s'] for r in clean},
                                         release_fingerprints=qualified.get('release_fingerprints'))
                    witnesses = (0,)
                record, raw, clip = fleet.attempt(indices, witnesses, folder, chase=args.chase,
                                                  camera_lane=args.camera_lane, audio=args.audio,
                                                  ghosts=ghosts if last_group else (),
                                                  future_path=future_path if last_group else None,
                                                  planned_path=planned_path if last_group else None,
                                                  capture_every=args.capture_every)
                record['resolution'] = resolution
                record['car_name'] = fleet.car_name
                record['car_model'] = fleet.car_model
                if calibration is not None:
                    record['calibration_release_matched'] = True
                if args.settle_seed is not None:
                    record['settle_seed'] = args.settle_seed
                if qualification is not None:
                    qualification['release_matches'] = reference[0][0] == raw[0][0]
                    if qualification['release_fingerprints'] is not None:
                        qualification['release_matches'] = qualification['release_fingerprints'] == record['release_fingerprints']
                        if not qualification['release_matches']:
                            raise RuntimeError('a fixed fleet release changed after qualification')
                    record['qualification'] = qualification
                if clip:
                    clip['size'] = tuple(resolution)
                    record['capture_every'] = args.capture_every
                    record['video_encoder'] = args.video_encoder
                if planned_path and last_group:
                    record['planned_path'] = dict(time_s=planned_path['time_s'], path_count=len(planned_path['paths']),
                                                  source='rust_contact_rollout', **planned_path['observed'])
                if args.lite and record['car_shadows_enabled']:
                    raise RuntimeError('native car shadows remained enabled')
                record['graphics'] = graphics
                if args.brake_plan:
                    record['action_plan_index'] = {lane: lane % len(args.brake_plan['plans']) for lane in indices}
                    record['action_seeds'] = {lane: TRIAL_SEED + ((lane // len(args.brake_plan['plans'])) % 3) for lane in indices}
                    if any(args.brake_plan.get('launches', ())):
                        record['launches'] = args.brake_plan['launches']
                if args.cold_entrants:
                    record['cold_entrants'] = [{key: entry[key] for key in ('temperature', 'seed', 'times_s', 'distinct')}
                                               for entry in args.cold_entrants]
                    for result in record['results']:
                        result['temperature'] = args.cold_entrants[result['lane']]['temperature']
                if long_route:
                    record['route_m'] = long_route.finish_m
                    record['gate_count'] = len(long_route.gates)
                if args.sport:
                    record['sport'] = True
                    record['secondary_controls'] = args.secondary
                    record['control_policy'] = 'raw' if args.raw_controls else 'continuous'
                    record['expanded_search'] = args.expanded_search
                    record['predict_shifts'] = args.predict_shifts
                    if fleet.shift_model:
                        redline = fleet.shift_model['curve'][-1][0] * 60
                        ratios = fleet.shift_model['ratios']
                        record['downshift_limit_rpm'] = {f'{g}->{g - 1}': redline * ratios[g][0] / ratios[g - 1][0]
                                                         for g in range(2, fleet.shift_model['gear_count'] + 1)}
                    record['rust_profile'] = long_route.planner
                    record['road_plan'] = dict(route_sha256=long_route.hash, road=fleet.road,
                                               finish_index=long_route.finish_index,
                                               preview_tracking=fleet.preview_tracking,
                                               edges=long_route.edges,
                                               wheels=[list(wheel) for wheel in fleet.wheel_footprint])
                    if fleet.shift_model and 'gear_unlock_ticks' in fleet.shift_model:
                        record['road_plan']['gear_unlock_ticks'] = fleet.shift_model['gear_unlock_ticks']
                    if fleet.shift_model and 'longitudinal' in fleet.shift_model:
                        record['road_plan']['longitudinal'] = fleet.shift_model['longitudinal']
                    record['used_saved_plan'] = args.saved_plan is not None
                    record['screen_finalists'] = args.screen_finalists
                    completed = [lane for lane in record['results'] if 'time_s' in lane]
                    record['winner'] = min(completed, key=lambda lane: lane['time_s'])['lane'] if completed else None
                record['bit_exact'] = {str(i): raw[i] == baselines[i] for i in baselines if i < size}
                launches = args.brake_plan.get('launches') if args.brake_plan else None
                transitions = args.brake_plan.get('steering_transitions') if args.brake_plan else None
                if transitions is not None:
                    record['steering_transitions'] = transitions
                traces = {lane: dict(raw, receipt=record, reference_lane=lane,
                                     variant_lane=args.brake_plan['reference_lane'] if args.brake_plan else lane,
                                     timed_launch=launches[lane % len(launches)] if launches else None,
                                     steering_transition=transitions[lane % len(transitions)] if transitions else 0.,
                                     spatial_plan=args.brake_plan['plans'][lane % len(args.brake_plan['plans'])]
                                     if args.brake_plan and args.brake_plan.get('spatial') else [])
                          for lane, raw in fleet.native_traces.items()}
                if args.cold_entrants:
                    for lane, trace in traces.items():
                        trace['receipt'] = dict(record, road_plan=dict(record['road_plan'],
                                                                     **args.brake_plan['profiles'][lane]))
                if args.diagnostic_traces:
                    with args.diagnostic_traces.open('x', encoding='utf-8') as file:
                        json.dump({lane: traces[lane] for lane in args.diagnostic_lanes}, file, allow_nan=False)
                if previous_setup:
                    old, old_raw, old_graphics = previous_setup
                    comparison = {key: old[key] for key in ('spawn_s', 'wall_s', 'present', 'native_p95_ms',
                                                           'audio_enabled', 'car_shadows_enabled')}
                    comparison['graphics'] = old_graphics
                    comparison['bit_exact'] = {str(i): raw[i] == old_raw[i] for i in old_raw}
                    record['previous_setup'] = comparison
                    previous_setup = None
                summary = {key: value for key, value in record.items() if key not in ('results', 'road_plan')}
                rejections = [{k: v for k, v in result.items() if k != 'sampled_path'}
                              for result in record['results'] if 'rejected' in result]
                times = [r['time_s'] for r in record['results'] if 'time_s' in r]
                print(summary, 'clean', len(times), 'fastest', min(times, default=None),
                      'failures', rejections[:4], flush=True)
                groups.append(record)
                with archive.open('x' if len(groups) == 1 else 'r+', encoding='utf-8') as file:
                    if len(groups) > 1 and json.load(file) != groups[:-1]:
                        raise RuntimeError('receipt changed independently')
                    file.seek(0)
                    json.dump(groups, file, ensure_ascii=False, allow_nan=False, default=str)
                    file.truncate()
                if args.record_attempt and clip and rejections:
                    clip['measurement']['trial_name'] = 'Черновой заезд · Rust'
                    clip['measurement']['rejected'] = rejections[0]['rejected']
                require_clean_fleet = args.brake_reference or args.sport and clip and not (
                    args.diagnostic_video or args.record_attempt or args.cold_entrants)
                if ((require_clean_fleet and len(times) != size)
                        or (args.brake_reference or args.sport and clip and not args.record_attempt)
                        and record['winner'] != args.camera_lane):
                    raise RuntimeError(f'fleet recording failed acceptance: {len(times)}/{size} clean, '
                                       f'camera {args.camera_lane}, winner {record["winner"]}')
                if args.brake_reference:
                    with args.brake_reference.open('x', encoding='utf-8') as trace:
                        json.dump(traces[args.camera_lane], trace, allow_nan=False)
                if args.sport and record['native_p95_ms'] > 16:
                    raise RuntimeError(f'Rust fleet exceeded the 16 ms native tick budget: {record["native_p95_ms"]:.3f} ms p95')
                if clip and (long_route or len(times) == size) and not record['pair_contacts'] and all(record['bit_exact'].values()):
                    publish([clip], Path(work), target, previous, include_approach=True, soundtrack=clip['soundtrack'],
                            keep_if_locked=True, video_encoder=args.video_encoder)
                    previous = fingerprint(target)
                if not args.screen_finalists and (rejections or record['pair_contacts'] or
                                                   not all(record['bit_exact'].values())):
                    break
            if args.screen_finalists:
                best = best_screened_result(groups)
                if best is None:
                    raise RuntimeError('no shortlisted line passed the native fleet check')
                print('native-selected candidate', best['rust_profile']['candidate_rank'],
                      'time', min(item['time_s'] for item in best['results']), flush=True)
        finally:
            if any(lab['game'] == game.target and lab['pid'] == pid for lab in game.tool('game_status')['labs']):
                try:
                    if graphics_changed:
                        game.call('bolt_pair.graphics', lite=False)
                finally:
                    game.tool('game_close')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--game', default=BUILD, help='registered Mafia 1.2 lab alias')
    parser.add_argument('sizes', type=int, nargs='*', help=f'group sizes (default: {DEFAULT_FLEET_SIZE} in the live preset)')
    parser.add_argument('--source', type=Path, default=Path(ROOT) / 'build/bolt-controlled-live-va0eixd1/1.2-Bolt-Thrower.json')
    parser.add_argument('--long-route', type=Path, help='use an extended countryside survey and draft controls')
    parser.add_argument('--sport', action='store_true', help='use per-tick feedback against surveyed asphalt edges')
    parser.add_argument('--car', help='native car name for a surveyed sports run (default Bolt-Thrower)')
    parser.add_argument('--speed-limits', type=float, nargs=2, metavar=('LATERAL', 'BRAKING'),
                        help='speed-envelope acceleration budgets in m/s^2')
    parser.add_argument('--speed-zone', type=float, nargs=4, metavar=('START', 'END', 'LATERAL', 'BRAKING'),
                        help='override the budgets in a section of the racing line, with distances in metres')
    parser.add_argument('--optimize-speed', action='store_true',
                        help='solve the speed schedule for each candidate using the stock powertrain')
    parser.add_argument('--candidate-rank', type=int, default=0, choices=range(4),
                        help='rank of the line to validate in the game, from the best model score')
    parser.add_argument('--screen-finalists', action='store_true',
                        help='drive all remaining ranked plans, then select the fastest clean fleet')
    parser.add_argument('--raw-controls', action='store_true', help='compare the older waypoint and pedal commands')
    parser.add_argument('--expanded-search', action=argparse.BooleanOptionalAction,
                        help='compare additional Rust line refinements (default for continuous sport)')
    parser.add_argument('--predict-shifts', action=argparse.BooleanOptionalAction,
                        help='compare keeping or changing gear (default for continuous sport)')
    parser.add_argument('--camera-lane', type=int, help='use the native chase camera and telemetry from this lane')
    parser.add_argument('--target-time', type=float, help='override the camera car’s live HUD target in seconds')
    parser.add_argument('--from-result', type=Path, help='repeat only verified clean sport lanes and follow their winner')
    parser.add_argument('--cold-result', type=Path, help='drive the plan exported by Rust route-cold')
    parser.add_argument('--calibration-release', type=Path, help='require an exact start match for a single cold entrant')
    parser.add_argument('--updated-road', type=Path, help='validate a new road and edge profile for the same surveyed route')
    parser.add_argument('--deadline', type=float, help='finish a paired replay at this many simulation seconds')
    parser.add_argument('--action-plans', type=Path, help='screen offline Rust pedal plans on the measured full route')
    parser.add_argument('--preview-model', type=Path, help='run native shadow or active previews using this exported model')
    parser.add_argument('--preview-every', type=int, default=8, help='native preview interval in mission ticks')
    parser.add_argument('--brake-reference', type=Path, help='save the verified winner’s raw trace and brake calibration')
    parser.add_argument('--diagnostic-traces', type=Path, help='archive raw traces from the selected native lanes')
    parser.add_argument('--diagnostic-lanes', type=int, nargs='+', help='lanes to archive for model calibration')
    parser.add_argument('--secondary', action=argparse.BooleanOptionalAction, help='use the native direct steering and pedal slots')
    parser.add_argument('--audio', action=argparse.BooleanOptionalAction,
                        help='render native leader-only audio (default for a video with a selected camera lane)')
    parser.add_argument('--trim', type=float, default=0.)
    parser.add_argument('--video', action='store_true', help='record the last group')
    parser.add_argument('--ghost', type=Path, action='append', help='show a clean native full-route witness as a visual ghost')
    parser.add_argument('--future-path', type=Path, help='draw the camera policy’s measured line ahead on the asphalt')
    parser.add_argument('--planned-request', type=Path, help='original route-cold request for first-drive desired wheel paths')
    parser.add_argument('--racer', type=Path, help='standalone Rust executable for planned wheel paths')
    parser.add_argument('--overlay-scene', type=Path, help='calibrated contact scene for the wheel paths')
    parser.add_argument('--resolution', type=int, nargs=2, metavar=('WIDTH', 'HEIGHT'),
                        help='native capture size (video defaults to 1920x1080)')
    parser.add_argument('--capture-every', type=int, choices=(1, 2), default=1,
                        help='capture every first or second native tick when recording')
    parser.add_argument('--video-output', type=Path, help='record a comparison clip to a separate MP4')
    parser.add_argument('--video-encoder', choices=('libx264', 'h264_nvenc'), default='libx264',
                        help='use NVIDIA hardware encoding with h264_nvenc')
    parser.add_argument('--diagnostic-video', action='store_true',
                        help='keep a separate sport clip when a comparison lane is rejected and the followed lane wins')
    parser.add_argument('--record-attempt', action='store_true',
                        help='record a single cold-search trial to a separate MP4 even if it misses the finish')
    parser.add_argument('--witnesses', action='store_true')
    parser.add_argument('--follow', action='store_true')
    parser.add_argument('--chase', action='store_true', help='use the legacy fleet overview for a live benchmark')
    parser.add_argument('--fast-spawn', action='store_true')
    parser.add_argument('--settle-seed', type=int, help='seed the fixture wheels before the first settling tick')
    parser.add_argument('--lite', action='store_true', help='disable native shadows and particles in the lab')
    parser.add_argument('--skip-settle', action='store_true', help='benchmark a different release without native spawn settling')
    parser.add_argument('--all-car-audio', action='store_true', help='retain native sound on all cars for comparison')
    parser.add_argument('--compare-setup', action='store_true', help='repeat the first group with full graphics and individual spawn')
    args = parser.parse_args()
    if args.car and not (args.sport and args.long_route):
        parser.error('--car requires a surveyed sports route')
    if args.ghost and (not args.sport or not args.long_route or len(args.ghost) > 23):
        parser.error('--ghost requires a long-route sports drive and accepts up to 23 witnesses')
    args.saved_plan = None
    args.brake_plan = None
    args.cold_entrants = None
    args.target_times = {}
    if args.target_time is not None and (not math.isfinite(args.target_time) or args.target_time <= 0):
        parser.error('--target-time requires a positive finite time')
    if args.deadline is not None and (not (args.from_result or args.cold_result) or not args.long_route or not args.sport or
                                      not math.isfinite(args.deadline) or args.deadline <= 0):
        parser.error('--deadline requires a verified long-route sport replay and a positive finite time')
    if not args.sizes:
        args.sizes = [DEFAULT_FLEET_SIZE]
        args.follow = args.lite = True
    if args.calibration_release and (not args.cold_result or args.sizes != [1]):
        parser.error('--calibration-release requires a single cold entrant')
    if args.cold_result:
        if (not args.sport or not args.long_route or len(args.sizes) != 1 or args.from_result
                or args.updated_road or args.action_plans or args.preview_model or args.witnesses
                or args.compare_setup or args.screen_finalists or args.secondary is False
                or args.predict_shifts is False or args.raw_controls):
            parser.error('--cold-result needs one long-route sports fleet using secondary controls and predictive shifts')
        cold = json.loads(args.cold_result.read_bytes())
        if cold.get('core', {}).get('draft_gates') is not None and not cold.get('times_s') and not args.record_attempt:
            parser.error('this cold search stopped at a draft and has no complete route to race')
        route_hash = json.loads(args.long_route.read_bytes())['road_sha256']
        size = args.sizes[0]
        if args.camera_lane is None:
            args.camera_lane = 0
        args.cold_entrants = cold.get('entrants')
        if args.cold_entrants is not None and (len(args.cold_entrants) != size
                                              or not 0 <= args.camera_lane < size):
            parser.error('cold-field fleet size must match its entrants and contain the selected camera lane')
        baseline = cold['baseline'] if args.cold_entrants is not None else cold
        entrants = args.cold_entrants if args.cold_entrants is not None else [cold] * size
        focus = entrants[args.camera_lane] if args.cold_entrants is not None else cold
        args.target_times = {lane: float(times[0]) for lane, entry in enumerate(entrants)
                             if (times := entry.get('times_s')) and times[0] is not None}
        args.saved_plan = dict(route_sha256=route_hash, road=focus['road'], edges=focus['edges'],
                               preview_tracking=baseline.get('preview_tracking', False),
                               profile=dict(cold_search=True, profiles_tested=baseline['profiles_tested']))
        if 'gear_unlock_ticks' in baseline:
            args.saved_plan['gear_unlock_ticks'] = baseline['gear_unlock_ticks']
        if 'longitudinal' in baseline:
            args.saved_plan['longitudinal'] = baseline['longitudinal']
        if 'wheels' in baseline:
            args.saved_plan['wheels'] = baseline['wheels']
        args.brake_plan = dict(reference_lane=None, road_sha256=route_hash, spatial=True, secondary_controls=True,
                               plans=[entry['plan'] for entry in entrants], launches=[entry['launch'] for entry in entrants],
                               tick_brakes=[entry.get('tick_brake') for entry in entrants],
                               road_materials=cold.get('road_materials', [1]),
                               steering_transitions=[0.75] * size)
        if args.cold_entrants is not None:
            args.brake_plan['profiles'] = [{key: entry[key] for key in ('road', 'edges')} for entry in entrants]
            args.brake_plan['temperatures'] = [entry['temperature'] for entry in entrants]
        args.verified_lanes = list(range(size))
    if args.from_result:
        if not args.sport or args.compare_setup or args.witnesses:
            parser.error('--from-result requires sport mode without comparison or solo witnesses')
        groups = json.loads(args.from_result.read_bytes())
        source = best_screened_result(groups) if groups[-1].get('screen_finalists') else groups[-1]
        if source is None:
            parser.error('--from-result found no clean shortlisted fleet')
        recorded_car = source.get('car_name', DEFAULT_CAR)
        if args.car and args.car != recorded_car:
            parser.error('--car differs from the car used in the saved result')
        args.car = recorded_car
        if source.get('feedback_backend') != 'rust' or source.get('pair_contacts') or source.get('winner') is None:
            parser.error('--from-result requires a successful Rust fleet receipt')
        if args.settle_seed is None:
            args.settle_seed = source.get('settle_seed')
        args.verified_lanes = [item['lane'] for item in source['results'] if 'time_s' in item]
        args.target_times = {item['lane']: item['time_s'] for item in source['results'] if 'time_s' in item}
        if len(args.verified_lanes) != source['size']:
            parser.error('--from-result requires the complete fleet to finish cleanly')
        if args.deadline is not None and args.deadline <= max(item['time_s'] for item in source['results']):
            parser.error('--deadline must exceed all finish times in the reference fleet')
        if args.camera_lane is None or not args.action_plans:
            args.camera_lane = source['winner']
        args.sizes = [len(args.verified_lanes)]
        args.raw_controls = source.get('control_policy', 'raw') == 'raw'
        args.expanded_search = source.get('expanded_search', False)
        args.predict_shifts = source.get('predict_shifts', False)
        limits = source.get('rust_profile', {}).get('limits')
        args.speed_limits = [limits['lateral'], limits['braking']] if limits else [6.35, 5.8]
        zone = source.get('rust_profile', {}).get('speed_zone')
        args.speed_zone = [zone['start_m'], zone['end_m'], zone['limits']['lateral'],
                           zone['limits']['braking']] if zone else None
        args.optimize_speed = source.get('rust_profile', {}).get('optimized_speed', False)
        args.candidate_rank = source.get('rust_profile', {}).get('candidate_rank', 0)
        if 'road_plan' in source:
            args.saved_plan = dict(source['road_plan'], profile=source['rust_profile'])
        if args.secondary is None:
            args.secondary = source.get('secondary_controls', False)
    if args.updated_road:
        updated = json.loads(args.updated_road.read_bytes())
        if (not args.saved_plan or updated.get('route_sha256') != args.saved_plan['route_sha256']
                or any(key not in updated for key in ('road', 'edges', 'profile'))):
            parser.error('--updated-road requires a new profile for the route in --from-result')
        args.saved_plan.update({key: updated[key] for key in ('road', 'edges', 'profile')})
    if args.secondary is None:
        args.secondary = args.sport
    if args.expanded_search is None:
        args.expanded_search = args.sport and not args.raw_controls
    if args.predict_shifts is None:
        args.predict_shifts = args.sport and not args.raw_controls
    if args.sport and not args.long_route:
        parser.error('--sport requires --long-route')
    if args.action_plans:
        args.brake_plan = json.loads(args.action_plans.read_bytes())
        if (not args.from_result or not args.saved_plan or not args.brake_plan['plans'] or
                args.brake_plan['road_sha256'] != args.saved_plan['route_sha256']):
            parser.error('--action-plans needs a saved plan from the same verified route')
        if args.brake_plan.get('secondary_controls', args.secondary) != args.secondary:
            parser.error('the saved action plan uses another native input mode')
        launches = args.brake_plan.get('launches')
        if launches is not None and (len(launches) != len(args.brake_plan['plans']) or
                                     (any(launches) and not args.brake_plan.get('spatial'))):
            parser.error('timed launches need one entry per spatial policy')
        transitions = args.brake_plan.get('steering_transitions')
        if transitions is not None and (len(transitions) != len(args.brake_plan['plans']) or
                                        not args.brake_plan.get('spatial') or
                                        not all(isinstance(x, (float, int)) and 0 <= x <= 1 for x in transitions)):
            parser.error('steering transitions need one strength from zero to one per spatial policy')
    if args.preview_model:
        if not args.action_plans or not args.secondary or args.raw_controls or not 1 <= args.preview_every <= 64:
            parser.error('native preview needs spatial secondary controls and a cadence from 1 to 64 ticks')
        preview = json.loads(args.preview_model.read_bytes())
        if args.updated_road and any(preview['scene']['track'][key] != args.saved_plan[key] for key in ('road', 'edges')):
            parser.error('the native preview must use the updated road and edges')
        plan = args.brake_plan
        modes = plan.get('preview_modes')
        if (not modes or not any(modes) or len(modes) != len(plan['plans']) or not all(x in (0, 1, 2) for x in modes)
                or preview['road_sha256'] != plan['road_sha256'] or preview['reference_lane'] != plan['reference_lane']
                or not plan.get('spatial')):
            parser.error('preview configuration and modes must match the spatial action manifest')
        transitions = plan.get('steering_transitions', [0.] * len(modes))
        preview_plans = preview['plans']
        preview_transitions = preview.get('steering_transitions', [preview.get('steering_transition', 0.)] * len(preview_plans))
        if not 1 <= len(preview_plans) <= 16 or len(preview_transitions) != len(preview_plans):
            parser.error('the exported model must provide one to sixteen policies with matching steering transitions')
        policies = list(zip(preview_plans, preview_transitions, strict=True))
        try:
            plan['preview_policies'] = [
                policies.index((plan['plans'][i], transitions[i])) if mode else 0 for i, mode in enumerate(modes)
            ]
        except ValueError:
            parser.error('each preview lane must use a policy and steering transition from the exported model')
        preview['preview_every'] = args.preview_every
        plan['live_preview'] = preview
    if args.brake_reference and (not args.from_result or not args.saved_plan or
                                 args.brake_reference.exists() or args.brake_reference.resolve() == args.output.resolve()):
        parser.error('--brake-reference needs one saved reference fleet and a new trace path')
    if args.diagnostic_traces or args.diagnostic_lanes:
        trace_outputs = (args.output, args.brake_reference, args.video_output, args.diagnostic_traces)
        paths = [path.resolve() for path in trace_outputs if path is not None]
        if (not args.diagnostic_traces or not args.diagnostic_lanes or not (args.from_result or args.cold_result)
                or not args.saved_plan
                or args.diagnostic_traces.exists() or len(set(paths)) != len(paths)
                or len(set(args.diagnostic_lanes)) != len(args.diagnostic_lanes)
                or not set(args.diagnostic_lanes).issubset(args.verified_lanes)):
            parser.error('diagnostic traces require a new path and distinct lanes in the verified reference fleet')
    if args.speed_limits is not None and (not args.sport or not all(
            math.isfinite(limit) and limit > 0 for limit in args.speed_limits)):
        parser.error('--speed-limits requires --sport and two positive finite values')
    if args.speed_zone is not None:
        start, end, lateral, braking = args.speed_zone
        if (not args.sport or not all(map(math.isfinite, args.speed_zone))
                or not (0 <= start < end and lateral > 0 and braking > 0)):
            parser.error('--speed-zone requires --sport, an increasing distance range and positive budgets')
    if args.raw_controls and not args.sport:
        parser.error('--raw-controls requires --sport')
    if args.optimize_speed and (not args.sport or args.raw_controls):
        parser.error('--optimize-speed requires continuous sport controls')
    if args.candidate_rank and not args.expanded_search:
        parser.error('--candidate-rank requires expanded search')
    if args.screen_finalists:
        if (not args.optimize_speed or not args.expanded_search or len(args.sizes) != 1 or
                args.video or args.from_result or args.witnesses or args.compare_setup):
            parser.error('--screen-finalists requires one fleet size and expanded speed optimization')
        args.sizes *= 4 - args.candidate_rank
    if (args.expanded_search or args.predict_shifts) and (not args.sport or args.raw_controls):
        parser.error('expanded line search and predictive shifts require continuous sport controls')
    if args.video_output and (not args.video or args.video_output.suffix.lower() != '.mp4'):
        parser.error('--video-output requires --video and an MP4 path')
    if args.diagnostic_video and (not args.sport or not args.video_output or args.brake_reference
                                  or args.video_output.resolve() == (Path(ROOT) / 'build/sector-measurement.mp4').resolve()):
        parser.error('--diagnostic-video needs a separate sport video output and no brake reference')
    if args.record_attempt and (not args.cold_result or args.sizes != [1] or not args.video
                                or not args.video_output or args.brake_reference or args.diagnostic_video
                                or args.video_output.resolve() == (Path(ROOT) / 'build/sector-measurement.mp4').resolve()):
        parser.error('--record-attempt needs a single cold-search car and a separate video output')
    if not args.from_result and args.camera_lane is not None and (not 0 <= args.camera_lane < min(args.sizes) or args.witnesses):
        parser.error('--camera-lane requires a lane present in each group, without isolated witnesses')
    if args.sport and args.video and args.camera_lane is None:
        parser.error('--sport video requires --from-result or the winning --camera-lane from a measured run')
    if args.overlay_scene and (not (args.future_path or args.planned_request) or args.preview_model):
        parser.error('--overlay-scene needs wheel paths and supplies the scene in place of --preview-model')
    if args.planned_request and (not args.cold_result or not args.overlay_scene or args.future_path):
        parser.error('--planned-request needs a cold result and its calibrated scene, without --future-path')
    if args.future_path and (not args.ghost or not (args.preview_model or args.overlay_scene)
                             or args.camera_lane is None or not args.brake_plan):
        parser.error('--future-path requires a ghost video, the camera lane, its plan and a calibrated scene')
    if args.resolution and (not args.video or any(value < 2 or value % 2 for value in args.resolution)
                            or args.resolution[0] * 9 != args.resolution[1] * 16):
        parser.error('--resolution requires a video and even 16:9 dimensions')
    if args.capture_every != 1 and not args.video:
        parser.error('--capture-every requires a video')
    if args.video_encoder != 'libx264' and not args.video:
        parser.error('--video-encoder requires a video')
    if args.audio is None:
        args.audio = args.video and args.camera_lane is not None and not args.all_car_audio
    if args.audio and (args.camera_lane is None or args.all_car_audio):
        parser.error('--audio requires a single native camera/audio lane')
    if args.compare_setup and not args.lite:
        parser.error('--compare-setup requires --lite')
    if args.skip_settle and not (args.fast_spawn or args.lite):
        parser.error('--skip-settle requires batched spawning')
    if args.settle_seed is not None and not 0 <= args.settle_seed <= 0xffffffff:
        parser.error('--settle-seed must be a 32-bit unsigned integer')
    if any(not 1 <= size <= 512 for size in args.sizes):
        parser.error('group sizes must be between 1 and 512')
    main(args)
