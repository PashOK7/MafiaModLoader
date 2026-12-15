"""Read a paused vehicle snapshot for the powered dry-asphalt contact model."""

from copy import deepcopy
from dataclasses import replace
from struct import Struct

import numpy as np

from race_contact_dynamics import ContactChassis, RoadContactMesh
from race_contact_rollout import ContactRollout, WheelContacts, WheelRoughness, WheelSetup
from race_planner import audit_full_drive
from race_powertrain import Powertrain


DRY_ASPHALT = 1
TYRE_SURFACE_ROW = Struct('<I22f')


def read_tyre_coefficients(game, wheels, materials, *, spin_loss=False):
    """Resolve each inflated wheel's coefficients by the native material ID."""
    def read(address, count=1, kind='u32'):
        size = count if kind == 'u8' else count * 4
        return game.tool('mem_read', addr=hex(address), size=size, **{'as': kind})['value']

    tables, = read({'1.0': 0x656320, '1.2': 0x63d9c8}[game.build])
    cache = {}
    results = {material: [] for material in sorted(set(materials))}
    for index, wheel in enumerate(wheels, 1):
        flags, = read(wheel + 0x120)
        if flags & 0x80000000:
            raise ValueError(f'wheel {index} is deflated; this rollout requires inflated tyres')
        tyre_type, = read(wheel + 0xac, kind='i32')
        if tyre_type <= 0:
            inline = read(wheel + 0xb8, 11, 'f32')
            coefficients = tuple(inline[i] for i in (10, 7, 9, 0, 1, 2))
            if spin_loss:
                coefficients += (inline[6], inline[8])
            rows = dict.fromkeys(results, coefficients)
        elif tyre_type in cache:
            rows = cache[tyre_type]
        else:
            table, = read(tables + 40 * tyre_type + 0x24)
            start, end = read(table + 4, 2)
            length = end - start
            if not 0 <= length <= 256 * TYRE_SURFACE_ROW.size or length % TYRE_SURFACE_ROW.size:
                raise ValueError(f'invalid native surface table for tyre type {tyre_type}')
            raw = bytes(read(start, length, 'u8')) if length else b''
            # The game scans backwards, so the last occurrence wins.
            columns = (11, 6, 9, 1, 2, 3, 7, 10) if spin_loss else (11, 6, 9, 1, 2, 3)
            rows = {row[0]: tuple(row[i] for i in columns)
                    for row in TYRE_SURFACE_ROW.iter_unpack(raw) if row[0] in results}
            cache[tyre_type] = rows
        for material, values in results.items():
            if material not in rows:
                raise ValueError(f'wheel {index}, tyre type {tyre_type} has no contact row for material {material}')
            row = rows[material]
            if not np.isfinite(row).all() or row[0] < 0 or min(row[1:5]) <= 0 or not 0 <= row[5] <= 1:
                raise ValueError(f'invalid native tyre coefficients on wheel {index} for material {material}')
            values.append(row)
    return results


def read_asphalt_tyres(game, wheels):
    """Read inflated coefficients for the game's dry asphalt material."""
    return read_tyre_coefficients(game, wheels, (DRY_ASPHALT,))[DRY_ASPHALT]


def snapshot(game, car, road, dynamics, *, asphalt_reference=None):
    if len(car['wheels']) != 4:
        raise ValueError('the contact rollout requires four wheels')
    vehicle = int(car['car'], 16) + 0x70 + {'1.0': 0x7c, '1.2': 0}[game.build]

    def read(address, count, kind='f32'):
        return game.tool('mem_read', addr=hex(address), size=4 * count, **{'as': kind})['value']

    def read_vehicle(offset, count):
        return np.array(read(vehicle + offset, count))

    body = car['body']
    axes = np.array([body[key] for key in ('right', 'up', 'forward')])
    chassis_drive = dynamics.drivetrain.chassis
    aero = read_vehicle(0x3d0, 10)
    downforce = (.65 * aero[:4].reshape(2, 2).prod(axis=1)
                 if read(vehicle + 0xc68, 1, 'u32')[0] & 8 else np.zeros(2))
    chassis = ContactChassis(chassis_drive.mass, read_vehicle(0x438, 3), read_vehicle(0x410, 3),
                             chassis_drive.aero_drag * chassis_drive.mass, downforce, aero[4:].reshape(2, 3), build=game.build)
    wheel_addresses = [int(wheel['wheel'], 16) for wheel in car['wheels']]
    wheel_data = np.array([read(wheel, 0x1cc // 4, 'u32') for wheel in wheel_addresses], dtype=np.uint32)
    wheel = wheel_data.view(np.float32)
    flags = wheel_data[:, 0x120 // 4]
    mounts = np.column_stack((wheel[:, 3] + wheel[:, 4], wheel[:, 5], wheel[:, 6])).astype(float)
    radius = wheel[:, 0x10c // 4].astype(float)
    stiffness, free_length, load, length, compression, rebound = wheel[:, 0x88 // 4:0xa0 // 4].astype(float).T
    split, = read_vehicle(0x62c, 1)
    if asphalt_reference is None:
        tyres = [coefficients[:5] for coefficients in read_asphalt_tyres(game, wheel_addresses)]
        if any(coefficients != tyres[0] for coefficients in tyres[1:]):
            raise ValueError('the rollout currently requires shared dry-asphalt coefficients across wheels')
        asphalt_reference = tyres[0]
    setup = WheelSetup(mounts, radius, free_length, stiffness, compression, rebound,
                       (flags & 0x202) != 0, (flags & 1) != 0, split / dynamics.steering.low_speed_lock,
                       *asphalt_reference)
    if not setup.driven.any() or not np.all(radius > 0.):
        raise ValueError('invalid native wheel drive configuration')
    ground, hubs = wheel[:, 0x28 // 4:0x34 // 4], wheel[:, 0x1c // 4:0x28 // 4]
    normals, velocity, rolling = (wheel[:, offset // 4:(offset + 12) // 4] for offset in (0x40, 0x4c, 0x58))
    contacts = WheelContacts(ground, hubs, normals, rolling, velocity, length, np.where(flags & 8, load, 0.),
                             wheel[:, 0x1c0 // 4], wheel[:, 0x70 // 4:0x7c // 4])
    flat, bump, _, pending, travel = wheel[:, 0x1b8 // 4:0x1cc // 4].T
    roughness = WheelRoughness(flat, bump, pending, travel)
    surface = RoadContactMesh(np.stack((road.triangles[..., 0], road.heights, road.triangles[..., 1]), axis=-1),
                              road.planes)
    # Named replay commands operate the primary steering binding.
    dynamics = replace(dynamics, steering=replace(dynamics.steering, direct=False))
    powertrain = Powertrain(dynamics.drivetrain.engine.curve_rpm[-1], dynamics.drivetrain)
    powertrain.observe(0., car['speed'], car['gear'], car['rpm'], 0., effective=car['gear_effective'], clutch=car['clutch'])
    return ContactRollout(surface, chassis, setup, contacts, dynamics, powertrain, car['gear_max'],
                          np.array(car['pos']), read_vehicle(0x398, 3), axes, np.array(car['velocity']),
                          np.array(body['angular_velocity']), car['speed'], car['steer_angle'], roughness=roughness)


def predict(model, segments):
    steps = [(0., model.position[[0, 2]], model.heading)]
    feet = []
    known_until = [None] * len(model.contacts.load)
    step_ms = 0
    for segment in segments:
        held, pressed = segment.get('held', {}), segment.get('pressed', {})
        throttle = held.get('Accelerate', 0.)
        if not 0. < throttle <= 1. or held.get('Brake', 0.) or held.get('Handbrake', 0.) or segment['ms'] != 16:
            raise ValueError('the contact audit expects powered 16 ms steps without braking')
        command = held.get('Steer Right', 0.) - held.get('Steer Left', 0.)
        shift = bool(pressed.get('Gear Up')) - bool(pressed.get('Gear Down'))
        for tick in range(segment['ticks']):
            model.step(command, throttle, shift if tick == 0 else 0, .016)
            step_ms += 16
            if model.roughness is not None:
                for wheel in np.flatnonzero(~np.isfinite(model.roughness.flat_m)):
                    if known_until[wheel] is None:
                        known_until[wheel] = step_ms // 16
            steps.append((step_ms / 1000, model.position[[0, 2]], model.heading))
            feet.append([point.tolist() if load > 0 else None
                         for point, load in zip(model.contacts.ground, model.contacts.load, strict=True)])
    return steps, feet, known_until


def compare_roughness(model, segments):
    initial_roughness = np.column_stack((model.roughness.flat_m, model.roughness.bump_m,
                                        model.contacts.active_offset, model.roughness.pending_m,
                                        model.roughness.travel_m)).tolist()
    held = deepcopy(model)
    held.roughness = None
    return predict(model, segments), predict(held, segments), initial_roughness


class SampledAsphaltRoughness:
    """Supply hypothetical native material-1 draws after each observed phase."""

    def __init__(self, phase, seed):
        self.phase = phase
        self.states = [(seed + wheel * 0x9e3779b9) & 0xffffffff for wheel in range(len(phase.flat_m))]

    @property
    def flat_m(self):
        return self.phase.flat_m

    def draw(self, wheel, modulus):
        self.states[wheel] = (self.states[wheel] * 0x343fd + 0x269ec3) & 0xffffffff
        return ((self.states[wheel] >> 16) & 0x7fff) % modulus

    def advance(self, offset, distance):
        phase, next_offset = self.phase.advance(offset, distance)
        for wheel in np.flatnonzero(~np.isfinite(phase.flat_m)):
            phase.flat_m[wheel] = 5 + .03 * self.draw(wheel, 100)
            phase.bump_m[wheel] = .3 + .077 * self.draw(wheel, 100)
            raw = .00012 * (self.draw(wheel, 200) - 100)
            phase.pending_m[wheel] = np.copysign(max(.006, abs(raw)), raw if raw else -1.)
        self.phase = phase
        return self, next_offset


def compare_roughness_ensemble(model, segments):
    """Compare a coordinate-wise median forecast to zero offset after unknown draws."""
    phase = model.roughness
    initial = np.column_stack((phase.flat_m, phase.bump_m, model.contacts.active_offset,
                               phase.pending_m, phase.travel_m)).tolist()
    candidates = []
    contacts = []
    # These fixed synthetic seeds make comparison reproducible. They do
    # not depend on the game's live generator state or observed outcome.
    for seed in range(482951, 483151, 13):
        scenario = deepcopy(model)
        scenario.roughness = SampledAsphaltRoughness(scenario.roughness, seed)
        steps, feet, _ = predict(scenario, segments)
        candidates.append(steps)
        contacts.append([[point if point is not None else [np.nan] * 3 for point in row] for row in feet])
    baseline = predict(model, segments)
    positions = np.median([np.asarray([step[1] for step in plan], dtype=float) for plan in candidates], axis=0)
    headings = np.median(np.unwrap([[step[2] for step in plan] for plan in candidates], axis=1), axis=0)
    steps = [(entry[0], position, angle) for entry, position, angle in
             zip(baseline[0], positions, headings, strict=True)]
    contacts = np.asarray(contacts, dtype=float)
    available = np.isfinite(contacts[..., 0]).any(axis=0)
    median_contacts = np.full(contacts.shape[1:], np.nan)
    median_contacts[available] = np.nanmedian(contacts[:, available], axis=0)
    feet = [[point.tolist() if supported else None for point, supported in zip(row, mask, strict=True)]
            for row, mask in zip(median_contacts, available, strict=True)]
    return (steps, feet, baseline[2]), baseline, initial


def score(rows, prediction, rotation_centre):
    steps, feet, known_until = prediction
    assert len(steps) == len(rows) + 1
    footprints = np.array([[[p[0], p[2]] if p is not None else [np.nan, np.nan] for p in tick] for tick in feet])
    report = audit_full_drive(rows, steps, rotation_centre, lambda *_: footprints)
    report['forecast']['wheel_sample_count'] = sum(p is not None and a is not None
                                                 for tick, row in zip(feet, rows, strict=True)
                                                 for p, a in zip(tick, row['wheel_contacts_x_y_z'], strict=True))
    report['wheel_contacts'] = feet
    report['first_unknown_draw_tick'] = known_until
    return report
