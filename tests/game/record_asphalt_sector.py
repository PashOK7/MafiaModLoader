"""Record countryside sector measurements to one replaceable MP4."""

import argparse
from bisect import bisect_right
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
import math
import json
from pathlib import Path
import shutil
import statistics
import struct
import subprocess
import tempfile
import threading
import time

from PIL import Image, ImageDraw, ImageFont

from asphalt_sector import (
    APPROACH, APPROACH_LENGTH, FINISH, LINE, NODES, ROOT, START, Game,
    add_trial_arguments, driving_slots, ensure_analog_steering, heading, hold_analog_steering, planar, repeat, trial_setups,
)


SIZE = (1280, 720)
FPS = 30
SIMULATION_FRAME_MS = 16  # one captured frame per native physics tick in adaptive trials
SECTOR_LENGTH = FINISH - START
PROFILES = {'1.0': 'Run', '1.2': 4}
FONT = Path('C:/Windows/Fonts')
REGULAR = ImageFont.truetype(str(FONT / 'segoeui.ttf'), 17)
LABEL = ImageFont.truetype(str(FONT / 'segoeuib.ttf'), 17)
LARGE = ImageFont.truetype(str(FONT / 'segoeuib.ttf'), 31)
WHEEL_CONTROL_COLORS = {
    'handbrake': (0xFFFF587D, 'Ручник'),
    'brake': (0xFFFFAE57, 'Тормоз'),
    'clutch': (0xFF65B9FF, 'Сцепление'),
    'gas': (0xFF63F2B5, 'Газ'),
    'coast': (0xFFB8BDC7, 'Накат'),
}


def ensure_capture_size(game, pid, size):
    """Remove this lab window's decorations if Windows clamped its client area."""
    state = game.call('window.state')
    if state['render'] == list(size) and state['ready'] and not state['pending']:
        return

    import ctypes
    from ctypes import wintypes

    user32 = ctypes.WinDLL('user32', use_last_error=True)
    user32.GetWindowThreadProcessId.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.DWORD))
    user32.GetWindowLongW.argtypes = (wintypes.HWND, ctypes.c_int)
    user32.GetWindowLongW.restype = wintypes.LONG
    user32.SetWindowLongW.argtypes = (wintypes.HWND, ctypes.c_int, wintypes.LONG)
    user32.SetWindowLongW.restype = wintypes.LONG
    user32.SetWindowPos.argtypes = (wintypes.HWND, wintypes.HWND, ctypes.c_int, ctypes.c_int,
                                   ctypes.c_int, ctypes.c_int, wintypes.UINT)
    hwnd = state['cursor_window']
    owner = wintypes.DWORD()
    if not user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner)) or owner.value != pid:
        raise RuntimeError('capture window does not belong to the launched lab process')
    # Replace WS_OVERLAPPEDWINDOW with WS_POPUP and clear the extended border styles.
    for key, remove, add in ((-16, 0x00CF0000, 0x80000000), (-20, 0x00000301, 0)):
        flags = (user32.GetWindowLongW(hwnd, key) & ~remove) | add
        ctypes.set_last_error(0)
        if not user32.SetWindowLongW(hwnd, key, wintypes.LONG(flags)) and ctypes.get_last_error():
            raise ctypes.WinError(ctypes.get_last_error())
    # NOMOVE | NOZORDER | NOACTIVATE | FRAMECHANGED
    if not user32.SetWindowPos(hwnd, None, 0, 0, *size, 0x36):
        raise ctypes.WinError(ctypes.get_last_error())
    deadline = time.monotonic() + 5.
    while time.monotonic() < deadline:
        state = game.call('window.state')
        if state['render'] == list(size) and state['ready'] and not state['pending']:
            return
        time.sleep(.075)
    raise RuntimeError(f'native capture needs {size}, got {state["render"]}: {state["last_error"]}')


class Run(Game):
    def __init__(self, version):
        super().__init__(version, PROFILES[version])
        self.arm = False
        self.start = self.end = None
        self.rows = []
        self.prof_seq = None
        self.frame_profile = None
        self.pedals = (0, 0)
        self.steer_command = 0.0
        self.plan = None
        self.native_rows = []
        actions = self.call('input.actions')
        self.slots = {a['action']: a['slot'] for a in actions if a['binding'] == 'primary'}
        self.steering_slots = {name: [a['slot'] for a in actions if a['action'] == name]
                               for name in ('Steer Left', 'Steer Right')}

    def call(self, method, **params):
        finishing = method == 'state.time' and params.get('scale') == 0 and self.start is not None and self.end is None
        if finishing:
            self.end = time.perf_counter()
        if method == 'car.restore' and self.end is not None and self.arm:
            time.sleep(.8)
            self.arm = False
        result = super().call(method, **params)
        now = time.perf_counter()
        if finishing:
            frames = super().call('prof.frames', since=self.prof_seq, limit=4096)['frames']['wall_ms']
            if frames:
                self.frame_profile = cadence(frames)
        replaying = method == 'input.replay' and 'segments' in params
        if self.arm and self.start is None and (method == 'state.time' and params.get('scale') == 1 or replaying):
            self.start = now
        if self.start is not None and self.end is None:
            exchanged = method == 'input.drive_exchange'
            sample = result['car'] if exchanged else result if method == 'car' else None
            if sample is not None:
                progress, _ = LINE.project(planar(sample['pos']))
                self.rows.append({'t': now, 's': progress, 'pos': sample['pos'],
                                  'kmh': sample['speed'] * 3.6, 'gear': sample.get('gear_effective', sample['gear']),
                                  'gear_selected': sample['gear'],
                                  'pedals': self.pedals, 'steer_command': self.steer_command,
                                  'steer_angle': sample['steer_angle'], 'steering': sample['steering'],
                                  'plan': self.plan, 'velocity': sample['velocity'],
                                  'body_forward': sample['body']['forward'], 'body_right': sample['body']['right']})
            if method == 'input.seq' or replaying or exchanged and result['queued']:
                values = ({self.slots[key]: value for key, value in params['segments'][0]['held'].items()} if replaying else
                          {step['action']: step.get('value', 1) for step in params['steps']})
                self.pedals = (values.get(self.slots['Accelerate'], 0), values.get(self.slots['Brake'], 0))
                left, right = (sum(values.get(slot, 0) for slot in self.steering_slots[name])
                               for name in ('Steer Left', 'Steer Right'))
                self.steer_command = right - left
                if self.rows:
                    self.rows[-1]['pedals'] = self.pedals
                    self.rows[-1]['steer_command'] = self.steer_command
        return result

    def arm_recording(self):
        self.prof_seq = self.call('prof.state')['seq']
        self.arm = True

    def observe_plan(self, count, changes, apex, forecast, drivetrain):
        self.plan = count, changes, apex, forecast, drivetrain
        if self.rows:
            self.rows[-1]['plan'] = self.plan

    def observe_trace(self, rows):
        self.native_rows = rows


def align_wheel_trails(rows, native):
    def key(position, velocity):
        return struct.pack('<6f', *position, *velocity)

    anchors = {}
    for i, sample in enumerate(native):
        for phase in ('after_native', 'after_tick'):
            if phase in sample:
                anchors[key(sample['position_after_native'], sample[phase]['velocity'])] = i
    points = [sample.get('wheel_contacts_x_y_z', ()) for sample in native]
    latest = -1
    for row in rows:
        match = anchors.get(key(row['pos'], row['velocity']))
        if match is not None:
            latest = max(latest, match)
        row['wheel_trace_index'] = latest
    return points


def cadence(intervals):
    durations = sorted(intervals)
    return {'count': len(durations), 'median_ms': statistics.median(durations),
            'p95_ms': durations[math.ceil(.95 * len(durations)) - 1], 'max_ms': durations[-1]}


def camera_frames(version, stop, folder, records, errors, simulation=False, capture_every=1):
    game = Game(version)
    try:
        shots = Path(game.tool('game_status')['game_dir']).resolve() / 'mml' / 'shots'
        def collect(batch):
            for state in sorted(batch['frames'], key=lambda frame: frame['wall_s']):
                source = Path(state['path']).resolve()
                assert source.parent == shots and source.name == f'{state["id"]}.bgra', source
                if not state['ok']:
                    source.unlink(missing_ok=True)
                    errors.append(state['error'])
                    continue
                dest = folder / source.name
                shutil.move(source, dest)
                records.append((state['wall_s'], dest.name, state.get('camera'), state['simulation_ms']))
            for issue in (batch['error'], f'{batch["dropped"]} dropped capture frames' if batch['dropped'] else ''):
                if issue and issue not in errors:
                    errors.append(issue)

        collect(game.call('screenshot.stream', action='start', simulation=simulation,
                          interval_ms=SIMULATION_FRAME_MS * capture_every if simulation else 28))
        try:
            while not stop.wait(.09) and not errors:
                collect(game.call('screenshot.stream'))
        finally:
            batch = game.call('screenshot.stream', action='stop')
            deadline = time.perf_counter() + 4
            while True:
                collect(batch)
                if not batch['busy']:
                    break
                if time.perf_counter() >= deadline:
                    raise RuntimeError('capture stream did not drain')
                time.sleep(.04)
                batch = game.call('screenshot.stream')
        records.sort()
    except Exception as error:
        errors.append(repr(error))
    finally:
        game.close()


def probe_steering_linearity(game, actor, linearity):
    from race_steering import steering_input

    setter = {'1.0': '0x5178A0', '1.2': '0x4CB570'}[game.build]
    vehicle = hex(int(actor, 16) + 0x70)
    result = game.call('native.call', at=setter, conv='thiscall', **{'this': vehicle},
                       args=[{'float': linearity}])
    assert result['stack']['ok'] and int(result['eax'], 16) & 255, result
    slots = driving_slots(game, analog=True)
    probes = []
    try:
        ensure_analog_steering(game, slots)
        for fraction in (.2, -.2):
            command = steering_input(fraction, linearity)
            car = hold_analog_steering(game, slots, command)
            actual = car['steer_wanted'] / car['steer_max']
            assert car['steer_direct'] and math.isclose(car['steer_linearity'], linearity, abs_tol=1e-6), car
            assert math.isclose(actual, fraction, abs_tol=.002), (fraction, command, actual)
            probes.append({'wanted_fraction': fraction, 'command': command, 'native_fraction': actual})
    finally:
        game.call('input.release')
    return probes


def film(version, view, name, folder, speeds, include_approach, steering_linearity=None):
    game = Run(version)
    folder.mkdir()
    stop = threading.Event()
    frames, errors = [], []
    adaptive = speeds.get('adaptive', False)
    realtime = speeds.get('realtime', False)
    simulation = adaptive and not realtime
    thread = threading.Thread(target=camera_frames, args=(version, stop, folder, frames, errors, adaptive))
    original = game.call('car')['car']
    wheel_observer = game.call('vehicle.trace')['wheel_surfaces']
    spawned = None
    edges = []
    probes = None
    try:
        if name:
            x, z = NODES[0]
            spawned = game.call('world.spawn', car=name, at=[x, 19.68, z], dir=[0, 0, 1])['actor']
            game.call('world.seat', actor='player', car=spawned, seat=0)
            assert game.call('car')['car'] == spawned
            if steering_linearity is not None:
                probes = probe_steering_linearity(game, spawned, steering_linearity)
        from race_planner import read_asphalt

        road = read_asphalt(game, APPROACH if include_approach and speeds.get('entry_speed') is None else LINE)
        def on_asphalt(point):
            y = road.elevation(point)
            return (float(point[0]), y + .012, float(point[1])) if y is not None else None

        edges = [[on_asphalt(point) for point in road.centres + road.right * side[:, None]]
                 for side in (road.left, road.right_edge)]
        if view == 'chase':
            game.call('camera.release')
            game.call('camera.game', mode=9)
        else:
            game.call('camera.set', eye=[-1620, 109, 1120], at=[-1620, 19.56, 1120],
                      up=[0, 0, 1], fov=62, ms=60000)
        thread.start()
        assert game.call('vehicle.trace', wheel_surfaces=True)['wheel_surfaces']
        measurement = repeat(game, 1, on_start=game.arm_recording, on_plan=game.observe_plan,
                             on_trace=game.observe_trace, **speeds)[0]
    finally:
        stop.set()
        if thread.ident is not None:
            thread.join()
        try:
            game.call('vehicle.trace', wheel_surfaces=wheel_observer)
            if spawned:
                game.call('world.seat', actor='player', car=original, seat=0)
                game.call('world.remove', actor=spawned)
        finally:
            game.close()
    assert not errors and game.start and game.end and frames, (errors, len(frames))
    assert frames[0][0] <= game.start and frames[-1][0] >= game.rows[-1]['t'] - .2, 'incomplete sector recording'
    if not all(frame[2] for frame in frames):
        raise RuntimeError('some native shots do not have the world camera')
    wheel_trace = align_wheel_trails(game.rows, game.native_rows)
    previous_plan = rendered_plan = None
    for row in game.rows:
        plan = row['plan']
        if plan is None:
            continue
        if plan is not previous_plan:
            previous_plan = plan
            count, changes, apex, footprints, drivetrain = plan
            rendered_plan = count, changes, apex, [[on_asphalt(point) for point in step]
                                                     for step in footprints], drivetrain
        row['plan'] = rendered_plan
    if edges and (not any(any(sample) for sample in wheel_trace) or game.rows[-1]['wheel_trace_index'] < 0):
        raise RuntimeError('no native wheel trail aligned with the video')
    moving_frames = [frame for frame in frames if game.start <= frame[0] <= game.end]
    frame_steps = ([b[3] - a[3] for a, b in zip(moving_frames, moving_frames[1:])] if simulation else
                   [(b[0] - a[0]) * 1000 for a, b in zip(moving_frames, moving_frames[1:])])
    if not frame_steps or (simulation and any(step != SIMULATION_FRAME_MS for step in frame_steps)):
        raise RuntimeError(f'incomplete capture cadence: {frame_steps and cadence(frame_steps)}')
    measurement['capture_cadence'] = cadence(frame_steps)
    measurement['present_cadence'] = game.frame_profile
    if probes is not None:
        measurement.update(steering_linearity=steering_linearity, steering_probes=probes)
    print(name or 'starter', view, len(frames), 'frames', measurement['capture_cadence'], flush=True)
    return {'view': view, 'label': f'{version} · {name or "Загородная прогулка"}', 'folder': folder, 'frames': frames,
            'rows': game.rows, 'start': game.start, 'end': game.end, 'measurement': measurement, 'simulation': simulation,
            'realtime': realtime, 'road_edges': edges, 'wheel_trace': wheel_trace}


def draw_steering(draw, row, dark, white, grey, x, y):
    cyan = '#77e9ff'
    angle = math.degrees(row['steer_angle'])
    degrees = f'{abs(angle):.1f}'.replace('.', ',')
    direction = 'вправо' if angle > 0 else 'влево'
    angle_label = 'Колёса прямо' if abs(angle) < .05 else f'Колёса {degrees}° {direction}'
    draw.rounded_rectangle((x, y, x + 474, y + 91), radius=14, fill=dark)
    draw.text((x + 19, y + 9), 'РУЛЕНИЕ', font=LABEL, fill=white)
    draw.text((x + 454, y + 9), angle_label, font=REGULAR, fill=cyan, anchor='ra')

    centre = x + 237
    half_width = 177
    actual = centre + round(half_width * max(-1, min(1, row['steering'])))
    requested = centre + round(half_width * max(-1, min(1, row['steer_command'])))
    draw.rounded_rectangle((centre - half_width, y + 42, centre + half_width, y + 50), radius=4, fill='#52616d')
    draw.line((centre, y + 38, centre, y + 55), fill=grey, width=1)
    if actual != centre:
        draw.line((centre, y + 46, actual, y + 46), fill=cyan, width=6)
    draw.ellipse((actual - 4, y + 42, actual + 4, y + 50), fill=cyan)
    draw.polygon(((requested - 4, y + 33), (requested + 4, y + 33), (requested, y + 39)), fill=white)
    draw.text((x + 19, y + 62), 'Лево', font=REGULAR, fill=grey)
    draw.text((x + 454, y + 62), 'Право', font=REGULAR, fill=grey, anchor='ra')
    legend = 'Команда руля'
    legend_x = centre - (draw.textlength(legend, font=REGULAR) + 14) / 2
    draw.polygon(((legend_x, y + 70), (legend_x + 8, y + 70), (legend_x + 4, y + 76)), fill=white)
    draw.text((legend_x + 14, y + 62), legend, font=REGULAR, fill=white)


def project(point, camera):
    dx, dy, dz = (a - b for a, b in zip(point, camera['eye']))

    def dot(axis):
        x, y, z = camera[axis]
        return dx * x + dy * y + dz * z

    depth = dot('forward')
    if depth <= max(.15, camera['near']):
        return None
    x_scale, y_scale, x_shift, y_shift = camera['projection_xy']
    nx = dot('right') * x_scale / depth + x_shift
    ny = dot('up') * y_scale / depth + y_shift
    return (1 + nx) * SIZE[0] / 2, (1 - ny) * SIZE[1] / 2


def stroke(draw, points, fill, width, *, dashed=False):
    for a, b in zip(points, points[1:]):
        if a is None or b is None:
            continue
        if dashed:
            b = (a[0] * .33 + b[0] * .67, a[1] * .33 + b[1] * .67)
        draw.line((a, b), fill=fill, width=width)


def behind_car(point, eye, row, measurement):
    def local(world):
        dx, dy, dz = (a - b for a, b in zip(world, row['pos']))
        forward, right = row['body_forward'], row['body_right']
        return (dx * right[0] + dz * right[2], dy, dx * forward[0] + dz * forward[2])

    wide = measurement['track_m'] / 2 + .25
    long = measurement['wheelbase_m'] / 2 + .85
    enter, leave = 0., 1.
    for start, end, (low, high) in zip(local(eye), local(point), ((-wide, wide), (-.04, 1.75), (-long, long))):
        delta = end - start
        if abs(delta) < 1e-8:
            if not low <= start <= high:
                return False
            continue
        a, b = sorted(((low - start) / delta, (high - start) / delta))
        enter, leave = max(enter, a), min(leave, b)
        if enter > leave:
            return False
    return True


def clip_forecast_path(points, hidden, project_point):
    """Split the forecast at the car mask so the covered part can be dimmed."""
    previous = None
    previous_hidden = False
    visible, covered = [], []
    for point in points:
        masked = point is not None and hidden(point)
        if point is not None and previous is not None and masked != previous_hidden:
            inside, outside = (point, previous) if masked else (previous, point)
            for _ in range(8):
                middle = tuple((a + b) / 2 for a, b in zip(inside, outside))
                if hidden(middle):
                    inside = middle
                else:
                    outside = middle
            boundary = project_point(outside)
            visible.append(boundary)
            covered.append(boundary)
        projected = project_point(point) if point is not None else None
        visible.append(None if masked else projected)
        covered.append(projected if masked else None)
        previous, previous_hidden = point, masked
    return visible, covered


def draw_control_bar(draw, x, y, width, value, color):
    height = 9
    draw.rounded_rectangle((x, y, x + width, y + height), radius=4, fill='#52616d')
    filled = round(width * max(0., min(1., value)))
    if filled:
        draw.rounded_rectangle((x, y, x + filled, y + height), radius=4, fill=color)


def overlay(frame, view, row, elapsed, measurement, trail, edges=(), camera=None, native_paths=False):
    layer = Image.new('RGBA', SIZE)
    draw = ImageDraw.Draw(layer)
    dark, white, grey, green = '#111a22e8', '#f5f8fa', '#c2ced6', '#a1edc2'
    if row.get('plan'):
        count, changes, apex, _, (speed, rpm, selected, effective) = row['plan']
        caption = f'План {count} · смен линий {changes} · апекс {apex:.1f} м'.replace('.', ',')
        gear = str(int(effective)) if selected == effective else f'{int(effective)} → {int(selected)}'
        future = f'Прогноз +0,5 с · {speed * 3.6:.1f} км/ч · {rpm:.0f} об/мин · передача {gear}'.replace('.', ',')
        width = max(draw.textlength(line, font=REGULAR) for line in (caption, future))
        draw.rounded_rectangle((24, 22, 58 + width, 78), radius=10, fill=dark)
        draw.text((41, 30), caption, font=REGULAR, fill=white)
        draw.text((41, 52), future, font=REGULAR, fill='#ffb36a')
    if measurement.get('future_path'):
        draw.rounded_rectangle((1054, 22, 1256, 181), radius=9, fill=dark)
        draw.text((1067, 30), 'Траектории колёс', font=LABEL, fill=white)
        legend = (*WHEEL_CONTROL_COLORS.values(), (0xFFFF6CF0, 'Кромка асфальта'))
        for i, (color, text) in enumerate(legend):
            y = 63 + 20 * i
            colour = f'#{color & 0xFFFFFF:06x}'
            draw.line((1067, y, 1088, y), fill=colour, width=2)
            draw.text((1097, y - 10), text, font=REGULAR, fill=white)
    elif native_paths:
        draw.rounded_rectangle((1017, 22, 1256, 91), radius=9, fill=dark)
        for y, colour, text in ((37, '#77d6f0', 'Следы колёс'), (56, '#ecaa65', 'Прогноз колёс'),
                                (75, '#ef8fff', 'Кромка асфальта')):
            draw.line((1029, y, 1048, y), fill=colour, width=2)
            draw.text((1056, y - 9), text, font=REGULAR, fill=white)
    elif edges and camera:
        def screen(x, y, z, *, wheel=False):
            if wheel and view == 'chase' and behind_car((x, y, z), camera['eye'], row, measurement):
                return None
            return project((x, y, z), camera)

        for edge in edges:
            line = [screen(*point) if point is not None else None for point in edge]
            stroke(draw, line, '#352340', 5)
            stroke(draw, line, '#f3c7ff', 2)
        wheel_count = max((len(sample) for sample in trail), default=0)
        for wheel in range(wheel_count):
            paths = [[]]
            for sample in trail:
                if wheel < len(sample) and sample[wheel] is not None:
                    paths[-1].append(screen(*sample[wheel], wheel=True))
                elif paths[-1]:
                    paths.append([])
            colour = '#77e9ff' if wheel < 2 else '#42beab'
            for line in paths:
                if len(line) > 1:
                    stroke(draw, line, '#102d40', 5)
                    stroke(draw, line, colour, 2)
        forecast = row['plan'][3] if row.get('plan') else row.get('forecast_wheels')
        held = row.get('held_roughness_wheels', ())
        for path_rows, colour, width in ((held, '#d4df75', 2), (forecast or (), '#ffb36a', 3)):
            for footprint in zip(*path_rows):
                if view == 'chase':
                    path, covered = clip_forecast_path(
                        footprint, lambda point: behind_car(point, camera['eye'], row, measurement),
                        lambda point: project(point, camera))
                    stroke(draw, covered, colour + 'a8', max(2, width - 1), dashed=True)
                else:
                    path = [project(point, camera) if point is not None else None for point in footprint]
                stroke(draw, path, colour, width, dashed=True)
        legend = [('#77e9ff', 'Следы колёс'), ('#f3c7ff', 'Граница асфальта')]
        if forecast:
            caption = 'Прогноз колёс · 1,6 с' if row.get('plan') else row.get('forecast_label', 'С фазой неровности')
            legend.insert(1, ('#ffb36a', caption))
        if held:
            legend.insert(2, ('#d4df75', row.get('baseline_label', 'Постоянное смещение')))
        for i, (colour, text) in enumerate(legend):
            y = 72 + 39 * i
            draw.rounded_rectangle((1006, y, 1256, y + 33), radius=10, fill=dark)
            draw.line((1022, y + 17, 1043, y + 17), fill=colour, width=3)
            draw.text((1053, y + 6), text, font=REGULAR, fill=white)
        if view == 'overhead' and 'apex_at_m' in measurement:
            station = START + measurement['apex_at_m']
            if row['s'] >= station:
                x, z = LINE.point(station)
                dx, dz = heading(station)
                d = measurement['apex_offset_m']
                projected = screen(x + dz * d, 19.56, z - dx * d)
                if projected:
                    px, py = projected
                    draw.ellipse((px - 6, py - 6, px + 6, py + 6), fill='#ffd777', outline=dark, width=2)
                    draw.rounded_rectangle((px + 10, py - 14, px + 162, py + 14), radius=7, fill=dark)
                    draw.text((px + 17, py - 11), 'Внутренняя точка', font=REGULAR, fill=white)

    variants = measurement.get('shift_variants', ())
    if variants:
        left, y = 890, 158
        draw.rounded_rectangle((24, 69, 294, 102), radius=9, fill=dark)
        draw.text((40, 77), measurement['shift_caption'], font=REGULAR, fill=white)
        draw.rounded_rectangle((left, y, 1256, y + 48 + 18 * len(variants)), radius=12, fill=dark)
        draw.text((left + 16, y + 8), 'ОБОРОТЫ ДО СМЕНЫ ПЕРЕДАЧИ', font=LABEL, fill=white)
        for x, label in ((16, '№'), (67, 'Команда'), (169, 'Включение'), (283, 'Финиш')):
            draw.text((left + x, y + 27), label, font=REGULAR, fill=grey)
        for index, variant in enumerate(variants):
            y_row = y + 44 + index * 18
            color = '#' + variant['color']
            draw.text((left + 16, y_row), variant['id'], font=REGULAR, fill=color)
            for x, value in ((67, variant['request']), (169, variant['engage'])):
                draw.text((left + x, y_row), f'{value:.0f}' if value is not None else '—', font=REGULAR, fill=color)
            draw.text((left + 283, y_row), f'{variant["seconds"]:.4f}'.replace('.', ','), font=REGULAR, fill=color)
        draw.rounded_rectangle((470, 605, 946, 696), radius=12, fill=dark)
        draw.text((488, 611), 'РАЗНИЦА ВДОЛЬ ДОРОГИ', font=LABEL, fill=white)
        span = measurement['shift_span']
        draw.line((708, 634, 708, 675), fill='#8a9baa', width=1)
        for index, (variant, offset) in enumerate(zip(variants, row['shift_offsets'], strict=True)):
            px = 708 + 186 * offset / span
            py = 639 + index % 4 * 10
            draw.ellipse((px - 3, py - 3, px + 3, py + 3), fill='#' + variant['color'])
        draw.text((488, 674), f'−{span:g} м'.replace('.', ','), font=REGULAR, fill=grey)
        draw.text((698, 674), '0 м', font=REGULAR, fill=grey)
        draw.text((882, 674), f'+{span:g} м'.replace('.', ','), font=REGULAR, fill=grey)

    draw.rounded_rectangle((24, 605, 455, 696), radius=14, fill=dark)
    draw.text((42, 612), f'{row["kmh"]:.1f}', font=LARGE, fill=white)
    draw.text((129, 627), 'км/ч', font=REGULAR, fill=grey)
    gear = str(row['gear'])
    if row.get('gear_selected', row['gear']) != row['gear']:
        gear += f' → {row["gear_selected"]}'
    draw.text((42, 656), f'Передача {gear}', font=REGULAR, fill=grey)
    for y, name, value, color in ((623, 'Газ', row['pedals'][0], green), (656, 'Тормоз', row['pedals'][1], '#ffae99')):
        draw.text((202, y - 3), name, font=REGULAR, fill=white)
        draw_control_bar(draw, 280, y + 3, 145, value, color)

    if 'clutch_command' in row:
        draw.rounded_rectangle((24, 509, 455, 594), radius=12, fill=dark)
        clutch_color = '#c5b3ff'
        handbrake_color = '#ffce8b'
        for x, y, label, value, color in (
                (42, 518, 'Педаль сцепления', row['clutch_command'], clutch_color),
                (42, 554, 'Зацепление', row['clutch_engaged'], clutch_color),
                (252, 518, 'Ручник · команда', row['handbrake'], handbrake_color),
                (252, 554, 'Ручник · усилие', row['handbrake_applied'], handbrake_color)):
            draw.text((x, y), label, font=REGULAR, fill=white)
            draw_control_bar(draw, x, y + 22, 172, value, color)

    origin = (24, 136) if view == 'chase' and edges and not native_paths else (471, 605)
    draw_steering(draw, row, dark, white, grey, *origin)

    draw.rounded_rectangle((961, 610, 1256, 696), radius=14, fill=dark)
    progress = max(0, min(SECTOR_LENGTH, row['s'] - START))
    if 'trial_name' in measurement:
        draw.text((979, 621), measurement['trial_name'], font=LABEL, fill=white)
        detail = f'{elapsed:.2f} с · шаг 16 мс'.replace('.', ',')
    elif row['s'] >= FINISH and 'ghost_total_s' in measurement:
        gain = (measurement['ghost_total_s'] - measurement['total_s']) * 1000
        delta = f'{-gain:+.1f} мс'.replace('.', ',').replace('-', '−')
        draw.text((979, 621), delta, font=LABEL, fill=green)
        detail = f'Новый {measurement["total_s"]:.3f} с   ·   Старый {measurement["ghost_total_s"]:.3f} с'.replace('.', ',')
    elif native_paths:
        draw.text((979, 621), f'{elapsed:.2f} с'.replace('.', ','), font=LABEL, fill=white)
        detail = f'{progress:.1f} / {SECTOR_LENGTH:.1f} м'.replace('.', ',') if row['s'] >= START else ''
    elif row.get('finished') and 'rejected' in measurement:
        draw.text((979, 621), 'ПРОЕЗД ОТКЛОНЁН', font=LABEL, fill='#ffae99')
        detail = ('Касание травы' if 'grass' in measurement['rejected'] else
                  'Не пройдены ворота' if 'crossings' in measurement['rejected'] else 'Контакт или повреждение')
    elif row['s'] >= FINISH and 'time_s' in measurement:
        draw.text((979, 621), 'СЕКТОР ЗАСЧИТАН', font=LABEL, fill=green)
        detail = f'{measurement["time_s"]:.3f} с  ·  касаний травы 0'
    elif row['s'] < START and 'approach_s' in measurement:
        draw.text((979, 621), f'{elapsed:.2f} с'.replace('.', ','), font=LABEL, fill=white)
        covered = APPROACH.project(planar(row['pos']))[0]
        detail = f'{covered:.1f} / {APPROACH_LENGTH:.1f} м'.replace('.', ',')
    else:
        draw.text((979, 621), 'СЕКТОР' if row['s'] >= START else 'ПОДЪЕЗД', font=LABEL, fill=white)
        detail = f'{progress:.1f} / {SECTOR_LENGTH:.1f} м   ·   {elapsed:.2f} с'.replace('.', ',')
    draw.text((979, 655), detail, font=REGULAR, fill=grey)
    if frame.size != SIZE:
        layer = layer.resize(frame.size, Image.Resampling.LANCZOS)
    return Image.alpha_composite(frame.convert('RGBA'), layer).convert('RGB')


def encode(captures, out, include_approach=False, video_encoder='libx264'):
    size = captures[0].get('size', SIZE)
    if any(clip.get('size', SIZE) != size for clip in captures):
        raise ValueError('all captures must share one native resolution')
    native_cadence = all(clip.get('simulation') for clip in captures)
    interval = captures[0].get('capture_interval_ms', SIMULATION_FRAME_MS)
    if native_cadence and any(clip.get('capture_interval_ms', SIMULATION_FRAME_MS) != interval for clip in captures):
        raise ValueError('all native captures must share one cadence')
    fps = 1000 / interval if native_cadence or all(clip.get('realtime') for clip in captures) else FPS
    native_bgra = video_encoder == 'h264_nvenc' and all(clip.get('native_hud') for clip in captures)
    input_format = 'bgra' if native_bgra else 'rgb24'
    codec_options = (['-preset', 'p5', '-tune', 'hq', '-rc', 'vbr', '-cq', '18', '-b:v', '0', '-profile:v', 'high']
                     if video_encoder == 'h264_nvenc' else ['-preset', 'fast', '-crf', '18', '-pix_fmt', 'yuv420p'])
    args = ['ffmpeg', '-hide_banner', '-loglevel', 'error', '-n', '-f', 'rawvideo', '-pix_fmt', input_format,
            '-s', f'{size[0]}x{size[1]}', '-r', str(fps), '-i', '-', '-an', '-c:v', video_encoder,
            *codec_options, '-movflags', '+faststart', str(out)]
    with subprocess.Popen(args, stdin=subprocess.PIPE) as encoder:
        for meta in captures:
            view = meta['view']
            native_paths = meta.get('native_paths', False)
            native_hud = meta.get('native_hud', False)
            times = [frame[0] for frame in meta['frames']]
            rows = meta['rows']
            row_times = [row['t'] for row in rows]
            entry = next((row['t'] for row in rows if row['s'] >= START), meta['end'])
            finish = min((row['t'] for row in rows if row['s'] >= FINISH), default=meta['end'])
            measurement = meta['measurement']
            start = entry if not include_approach and meta.get('road_edges') and 'approach_s' in measurement else meta['start']
            begin = max(times[0], start - .45)
            end = min(times[-1], meta['end'] + .68)
            clock = times
            if meta.get('simulation'):
                first_stamp = meta['frames'][0][3]
                clock = [(frame[3] - first_stamp) / 1000 for frame in meta['frames']]
                at_start = max(0, bisect_right(times, start) - 1)
                at_end = max(0, bisect_right(times, meta['end']) - 1)
                begin = max(clock[0], clock[at_start] - (0 if native_paths else .45))
                first_frame = max(0, bisect_right(clock, begin) - 1)
                begin = clock[first_frame]
                end = clock[at_end] + (.28 if native_paths else .68)
                clock = clock[:at_end + 1]
            intervals = [b - a for a, b in zip(clock, clock[1:]) if a >= begin and b <= end]
            print(view, 'median capture interval', round(statistics.median(intervals) * 1000), 'ms', flush=True)
            cache = None
            for i in range(round((end - begin) * fps)):
                moment = begin + i / fps
                if native_cadence:
                    index = min(first_frame + i, len(clock) - 1)
                else:
                    index = max(0, bisect_right(clock, moment) - 1)
                instant = times[index] if meta.get('simulation') else moment
                index_row = max(0, bisect_right(row_times, instant) - 1)
                row = rows[index_row]
                if instant < meta['start']:
                    row = dict(row, kmh=0, pedals=(0, 0), steer_command=0)
                if instant >= meta['end'] or moment >= clock[-1] and meta.get('simulation'):
                    row = dict(row, finished=True, s=FINISH, pedals=(0, 0), steer_command=0)
                if cache != index:
                    raw = (meta['folder'] / meta['frames'][index][1]).read_bytes()
                    magic, w, h, _ = struct.unpack_from('<4I', raw)
                    assert magic == 0x534C4D4D and (w, h) == size
                    if native_bgra:
                        if len(raw) != 16 + 4 * w * h:
                            raise RuntimeError('incomplete native BGRA frame')
                        pixels = memoryview(raw)[16:]
                    else:
                        frame = Image.frombytes('RGBA', (w, h), raw[16:], 'raw', 'BGRA').convert('RGB')
                    cache = index
                if native_bgra:
                    encoder.stdin.write(pixels)
                    continue
                native_index = row.get('wheel_trace_index', -1)
                trail = meta.get('wheel_trace', ())[max(0, native_index - 160):native_index + 1]
                if meta.get('simulation'):
                    duration = measurement['total_s'] if native_paths else measurement['time_s']
                    elapsed = max(0, min(duration, moment - clock[at_start]))
                else:
                    elapsed_fraction = max(0, min(1, (moment - entry) / (finish - entry))) if finish > entry else 0
                    elapsed = elapsed_fraction * measurement.get('time_s', 0)
                picture = frame if native_hud else overlay(frame, view, row, elapsed, measurement, trail,
                                                            meta.get('road_edges', ()), meta['frames'][index][2],
                                                            native_paths)
                encoder.stdin.write(picture.tobytes())
        encoder.stdin.close()
        if encoder.wait() != 0:
            raise RuntimeError('ffmpeg failed to encode the sector video')
    return out


def fingerprint(path):
    return sha256(path.read_bytes()).digest() if path.exists() else None


def publish(captures, folder, output, previous, include_approach=False, soundtrack=None, keep_if_locked=False,
            video_encoder='libx264'):
    candidate = encode(captures, folder / 'sector-measurement.mp4', include_approach, video_encoder)
    if soundtrack:
        with_audio = folder / 'sector-measurement-with-audio.mp4'
        subprocess.run(['ffmpeg', '-hide_banner', '-v', 'error', '-n', '-i', str(candidate), '-i', str(soundtrack),
                        '-map', '0:v:0', '-map', '1:a:0', '-c:v', 'copy', '-c:a', 'aac', '-b:a', '160k',
                        '-shortest', '-movflags', '+faststart', str(with_audio)], check=True)
        candidate = with_audio
    decode_threads = ['-threads', '2'] if video_encoder == 'h264_nvenc' else []
    subprocess.run(['ffmpeg', '-hide_banner', '-v', 'error', '-xerror', *decode_threads, '-i', str(candidate),
                    '-f', 'null', '-'], check=True)
    if fingerprint(output) != previous:
        raise RuntimeError(f'output changed during the recording: {output}')
    try:
        candidate.replace(output)
    except PermissionError as error:
        if not keep_if_locked or not output.exists() or getattr(error, 'winerror', None) not in (5, 32):
            raise
        digest = fingerprint(candidate)
        output = output.with_name(f'{output.stem}-verified-{digest.hex()[:16]}{output.suffix}')
        if not output.exists():
            candidate.rename(output)
        if fingerprint(output) != digest:
            raise RuntimeError(f'verified recording does not match {output}') from error
    print(output, flush=True)


def record_build(version, views, trials, folder, include_approach, steering_linearity=None):
    game = Game(version, PROFILES[version])
    markers = []
    launched = None
    hud = None
    try:
        if not game.tool('game_status')['running']:
            launched = game.tool('game_launch', profile=PROFILES[version], go='freeride',
                                 kind='countryside', police=0, pedestrians=0, traffic=0,
                                 fullscreen=False, resolution=list(SIZE), wait_s=45)['started']
        assert game.call('game')['mission_name'] == 'freekrajina', 'load Countryside Freeride in the lab'
        hud = game.call('hud.game')['shown']
        game.call('hud.game', show=False)
        for label, (x, z) in (('START', NODES[1]), ('FINISH', NODES[-2])):
            markers.append(game.call('hud.marker', label=label, at=[x, 19.8, z], edge=False,
                                     distance=False, screen=True)['id'])
        return [film(version, view, name, folder / f'{version}-{i}-{j}', setup, include_approach, steering_linearity)
                for i, (name, setup) in enumerate(trials) for j, view in enumerate(views)]
    finally:
        try:
            for marker in markers:
                game.call('hud.remove', id=marker)
            if hud is not None:
                game.call('hud.game', show=hud)
                game.call('camera.release')
        finally:
            try:
                if launched:
                    status = game.tool('game_status')
                    if any(lab['game'] == version and lab.get('pid') == launched for lab in status['labs']):
                        game.tool('game_close')
            finally:
                game.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--game', choices=PROFILES, action='append')
    parser.add_argument('--view', choices=('chase', 'overhead'), action='append')
    parser.add_argument('--include-approach', action='store_true', help='show the standing start and full approach')
    parser.add_argument('--steering-linearity', type=float, help='probe and drive a spawned car with this steering curve')
    add_trial_arguments(parser)
    args = parser.parse_args()
    trials = trial_setups(parser, args)
    if args.steering_linearity is not None and (not 0 <= args.steering_linearity <= 1 or any(not name for name, _ in trials)):
        parser.error('--steering-linearity requires a named car and a value from 0 to 1')
    if not shutil.which('ffmpeg'):
        parser.error('ffmpeg is required on PATH')

    build = (Path(ROOT) / 'build').resolve()
    build.mkdir(exist_ok=True)
    output = build / 'sector-measurement.mp4'
    previous = fingerprint(output)
    versions = list(dict.fromkeys(args.game or ['1.0']))
    views = args.view or ['chase']
    with tempfile.TemporaryDirectory(prefix='.sector-recording-', dir=build) as temporary:
        folder = Path(temporary)
        with ThreadPoolExecutor(1 if trials[0][1].get('realtime') else len(versions)) as pool:
            captures = [clip for clips in pool.map(lambda v: record_build(v, views, trials, folder,
                                                                          args.include_approach, args.steering_linearity), versions)
                        for clip in clips]
        evidence = Path(tempfile.mkdtemp(prefix='sector-video-evidence-', dir=build)) / 'runs.json'
        with evidence.open('x', encoding='utf-8') as report:
            json.dump([{key: clip[key] for key in ('label', 'view', 'measurement')} for clip in captures],
                      report, allow_nan=False)
        print(evidence, flush=True)
        publish(captures, folder, output, previous, args.include_approach)


if __name__ == '__main__':
    main()
