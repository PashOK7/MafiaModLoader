"""Receding-horizon trajectory selection on the game's asphalt collision mesh."""

from itertools import product
from dataclasses import replace
from collections import defaultdict
import math
import time

import numpy as np

from race_powertrain import Powertrain, RolloutPower, pedals
from race_steering import Command, clamp, planar, steering_input
from race_vehicle_dynamics import body_rotation, cornering_drag, lateral_rates


EDGE_M = .001
ROLLOUT_DT = .10
ROLLOUT_SAMPLES = 17


def axes(yaw):
    return np.stack((np.sin(yaw), np.cos(yaw)), axis=-1)


def angle_delta(angle, reference):
    return (angle - reference + math.pi) % (2 * math.pi) - math.pi


def sample_rollout(values, dt, linear_columns=None, *, times=None):
    """Expose the same time samples to the audit and video for every controller cadence."""
    if dt == ROLLOUT_DT and times is None:
        return values
    elapsed = np.arange(ROLLOUT_SAMPLES) * ROLLOUT_DT
    phase = elapsed / dt if times is None else np.interp(elapsed, times, np.arange(len(times)))
    before = np.minimum(np.floor(phase + 1e-10).astype(int), values.shape[1] - 1)
    after = np.minimum(before + 1, values.shape[1] - 1)
    weight = np.maximum(0., phase - before)
    if values.ndim == 2:
        return values[:, before] + weight * (values[:, after] - values[:, before])
    sample = values[:, before].copy()
    columns = slice(None, linear_columns)
    sample[..., columns] += weight[:, None] * (values[:, after, columns] - sample[..., columns])
    return sample


def tracking_angle(position, target, yaw, slip, wheelbase, gain, maximum):
    """The same steering law is used by the native driver and by the rollout."""
    offset = target - position
    right = axes(yaw + .40 * slip + math.pi / 2)
    curvature = 2 * np.sum(offset * right, axis=-1) / np.maximum(1, np.sum(offset * offset, axis=-1))
    return np.clip(np.arctan(wheelbase * curvature / gain), -maximum, maximum)


def steering_gain(gain, speed, wheel_angle, rotation, wheelbase, periods=1.):
    measured = (speed > 6) & (np.abs(wheel_angle) > .015) & (rotation * wheel_angle > 0)
    nominal = np.where(measured, speed * np.tan(wheel_angle) / wheelbase, 1.)
    retain = .96 ** periods
    updated = retain * gain + (1 - retain) * np.clip(rotation / nominal, .60, 1.25)
    return np.where(measured, updated, gain)


def advance_pose(heading, slip, rotation, slip_rate, yaw_acceleration, dt):
    """Apply the tyre impulse before advancing orientation and travel direction."""
    course = heading + slip + (slip_rate + rotation) * dt
    rotation = rotation + yaw_acceleration * dt
    heading = heading + rotation * dt
    slip = np.clip(course - heading, -.35, .35)
    return heading, slip, rotation


def planar_rotation_centre(heading, lean, pitch, centre):
    right, up, forward = centre
    side = right * np.cos(lean) + up * np.sin(lean)
    along = forward * np.cos(pitch) - (up * np.cos(lean) - right * np.sin(lean)) * np.sin(pitch)
    forward_axis = axes(heading)
    right_axis = forward_axis[..., [1, 0]] * (1, -1)
    return side[..., None] * right_axis + along[..., None] * forward_axis


def sprung_rate(angle, rate, equilibrium, frequency, damping, dt):
    return rate + dt * (frequency ** 2 * (equilibrium - angle) - 2 * damping * frequency * rate)


def native_rotation_offsets(rows, rotation_centre):
    forward = np.asarray([row['forward_after_native'] for row in rows])
    up = np.asarray([row['up_after_native'] for row in rows])
    cx, cy, cz = rotation_centre
    return (cx * np.cross(up, forward) + cy * up + cz * forward)[:, [0, 2]]


def audit_full_drive(rows, steps, rotation_centre, wheel_paths):
    """Compare one release-time forecast with the whole drive without re-anchoring."""
    times, positions, headings = map(np.asarray, zip(*steps))
    elapsed = np.cumsum([row['mission_step_ms'] for row in rows]) / 1000
    predicted = np.column_stack([np.interp(elapsed, times, positions[:, axis]) for axis in range(2)])
    yaw = np.interp(elapsed, times, headings)
    measured = np.array([planar(row['position_after_native']) for row in rows])
    forward = np.array([planar(row['forward_after_native']) for row in rows])
    forward /= np.linalg.norm(forward, axis=1, keepdims=True)
    right = forward[:, [1, 0]] * (1, -1)
    velocity = np.array([planar(row['after_native']['velocity']) for row in rows])
    dt = np.array([row['vehicle_step_s'] for row in rows])
    offsets = native_rotation_offsets(rows, rotation_centre)
    # The measured reference starts at the first completed trace row.
    reference = measured[0] + offsets[0] - offsets
    reference[1:] += np.cumsum(dt[1:, None] * velocity[1:], axis=0)

    def metrics(errors):
        lateral = np.abs(np.sum(errors * right, axis=1))
        planar_error = np.linalg.norm(errors, axis=1)
        return {'lateral_p95_m': float(np.percentile(lateral, 95)), 'lateral_max_m': float(lateral.max()),
                'planar_max_m': float(planar_error.max()), 'planar_finish_m': float(planar_error[-1]),
                'longitudinal_finish_signed_m': float(errors[-1] @ forward[-1])}

    forecast = metrics(predicted - measured)
    predicted_wheels = wheel_paths(predicted, yaw)
    measured_wheels = np.full_like(predicted_wheels, np.nan)
    for i, row in enumerate(rows):
        for j, point in enumerate(row.get('wheel_contacts_x_y_z', ())[:predicted_wheels.shape[1]]):
            if point is not None:
                measured_wheels[i, j] = planar(point)
    wheel_error = np.abs(np.sum((predicted_wheels - measured_wheels) * right[:, None], axis=-1))
    if np.isfinite(wheel_error).any():
        forecast['wheel_lateral_p95_m'] = float(np.nanpercentile(wheel_error, 95))
    return {'elapsed_s': float(elapsed[-1]), 'ticks': len(rows), 'forecast': forecast,
            'measured_state_reference': metrics(reference - measured)}


def audit_native_forecasts(forecasts, rows, drivetrain=None, wheel_paths=None, poses=None, *, rotation_centre=None):
    """Compare forecasts with the physics trace in mission time, using exact observed anchors."""
    def key_for(position, velocity):
        # Both producers read six native float values, transported through different JSON paths.
        return np.asarray((*position, *velocity), dtype=np.float32).tobytes()

    ticks = defaultdict(set)
    for index, row in enumerate(rows):
        position = row['position_after_native']
        ticks[key_for(position, row['after_native']['velocity'])].add(index)
        if 'after_tick' in row:
            ticks[key_for(position, row['after_tick']['velocity'])].add(index)
    clock = np.cumsum([row['mission_step_ms'] for row in rows])
    horizons = {target: [] for target in (.1, .25, .5, 1.0)}
    power_errors = defaultdict(list)
    wheel_errors = defaultdict(list)
    wheel_worst = {}
    speed_replay_errors = defaultdict(list)
    heading_replay_errors = defaultdict(list)
    centre_replay_errors = defaultdict(list)
    worst_along = {}
    worst_speed = {}
    effective_gear_errors = defaultdict(list)
    samples = 0
    matched = ambiguous = missing = 0
    worst = None
    centre_offsets = None
    if rotation_centre is not None and poses is not None and rows:
        centre_offsets = native_rotation_offsets(rows, rotation_centre)
    resolved = []
    for key, choice, forecast in forecasts:
        matches = ticks.get(key_for(*key), ())
        if len(matches) != 1:
            ambiguous += len(matches) > 1
            missing += not matches
        resolved.append((next(iter(matches)) if len(matches) == 1 else None, choice, forecast))
    for order, (anchor, choice, forecast) in enumerate(resolved):
        if anchor is None:
            continue
        matched += 1
        changed = unknown = len(rows)
        last_confirmed = anchor
        for next_anchor, next_choice, _ in resolved[order + 1:]:
            if next_anchor is None:
                unknown = last_confirmed + 1
                break
            if next_choice != choice:
                changed = next_anchor
                break
            last_confirmed = next_anchor
        time_span = (len(forecast) - 1) * ROLLOUT_DT
        next_horizon = iter(horizons)
        target = next(next_horizon, None)
        prev_predicted = forecast[0]
        speed_correction = np.zeros(2)
        if poses is not None:
            yaw_corrected = forecast[0].copy()
            velocity_reference = forecast[0].copy()
        for index in range(anchor + 1, len(rows)):
            elapsed = float(clock[index] - clock[anchor]) / 1000
            if elapsed > time_span:
                break
            native = rows[index]
            f = elapsed / ROLLOUT_DT
            i = min(math.floor(f), len(forecast) - 2)
            predicted = forecast[i] + (forecast[i + 1] - forecast[i]) * (f - i)
            observed = np.array(planar(native['position_after_native']))
            forward = np.array(planar(native['forward_after_native']), dtype=float)
            forward /= np.linalg.norm(forward)
            right = forward[[1, 0]] * (1, -1)
            error = predicted - observed
            longitudinal, lateral = float(error @ forward), float(error @ right)
            policy = 'unknown' if index >= unknown else 'changed' if index >= changed else 'same_line'
            if drivetrain is not None:
                # Keep the model's travel direction, but replace each interval's travel with the measured speed.
                displacement = predicted - prev_predicted
                length = np.linalg.norm(displacement)
                step = native.get('vehicle_step_s', native['mission_step_ms'] / 1000)
                native_displacement = np.asarray(planar(native['after_native']['velocity'])) * step
                travel = np.linalg.norm(native_displacement)
                if length > 1e-8:
                    speed_correction += (travel / length - 1) * displacement
                if poses is not None:
                    path = poses[order]
                    predicted_heading, sideslip = path[i] + (path[i + 1] - path[i]) * (f - i)
                    observed_heading = math.atan2(*forward)
                    yaw_corrected += travel * axes(observed_heading + sideslip)
                    velocity_reference += native_displacement
                prev_predicted = predicted
            example = {'anchor_tick': rows[anchor]['tick'], 'observed_tick': native['tick'],
                       'elapsed_s': elapsed, 'longitudinal_m': longitudinal, 'lateral_m': lateral,
                       'predicted_xz': predicted.tolist(), 'observed_xz': observed.tolist(), 'policy': policy}
            if worst is None or abs(lateral) > abs(worst['lateral_m']):
                worst = example
            samples += 1
            if target is not None and elapsed >= target:
                horizons[target].append((longitudinal, lateral, policy))
                if wheel_paths is not None and native.get('wheel_contacts_x_y_z'):
                    wheels = wheel_paths[order]
                    footprints = wheels[i] + (wheels[i + 1] - wheels[i]) * (f - i)
                    for wheel, (predicted_wheel, actual) in enumerate(
                            zip(footprints, native['wheel_contacts_x_y_z'], strict=True)):
                        if actual is not None:
                            offset = predicted_wheel - np.array(planar(actual))
                            across = float(offset @ right)
                            local = across - lateral
                            wheel_errors[target].append((abs(float(offset @ forward)), abs(across), abs(local), policy))
                            previous = wheel_worst.get(target)
                            if previous is None or abs(across) > abs(previous['wheel_lateral_m']):
                                wheel_worst[target] = dict(example, wheel=wheel, wheel_lateral_m=across,
                                                           wheel_relative_lateral_m=local, gear=native.get('gear'))
                if drivetrain is not None:
                    motion = drivetrain[order]
                    expected = motion[i, :2] + (motion[i + 1, :2] - motion[i, :2]) * (f - i)
                    native_speed = math.hypot(*native['after_native']['velocity'])
                    speed_error = float(expected[0] - native_speed)
                    gears = motion[min(math.floor(f + 1e-9), len(motion) - 1), 2:]
                    power_errors[target].append((speed_error, abs(expected[1] - native['rpm']),
                                                 gears[0] != native['gear']))
                    if 'gear_effective' in native and len(gears) > 1:
                        effective_gear_errors[target].append(gears[1] != native['gear_effective'])
                    corrected = error + speed_correction
                    speed_replay_errors[target].append((abs(float(corrected @ forward)), abs(float(corrected @ right))))
                    if poses is not None:
                        offset = centre_offsets[anchor] - centre_offsets[index] if centre_offsets is not None else 0.
                        heading_replay_errors[target].append((abs(float((yaw_corrected + offset - observed) @ right)),
                                                              abs(angle_delta(predicted_heading, observed_heading)),
                                                              abs(float((velocity_reference - observed) @ right))))
                        if centre_offsets is not None:
                            centre_replay_errors[target].append(abs(float((velocity_reference + offset - observed) @ right)))
                    most_along = target not in worst_along or abs(longitudinal) > abs(worst_along[target]['longitudinal_m'])
                    fastest_over = target not in worst_speed or speed_error > worst_speed[target]['speed_error_m_s']
                    if most_along or fastest_over:
                        start = rows[anchor]
                        witness = dict(example, predicted_speed_m_s=float(expected[0]), actual_speed_m_s=native_speed,
                                       speed_error_m_s=speed_error, anchor_gear=start.get('gear_effective', start.get('gear')),
                                       actual_gear=native.get('gear_effective', native['gear']),
                                       predicted_gear=int(gears[-1]), actual_throttle=native.get('accelerator'),
                                       actual_brake=native.get('brake'))
                        if most_along:
                            worst_along[target] = witness
                        if fastest_over:
                            worst_speed[target] = witness
                target = next(next_horizon, None)
    summary = {}
    for target, errors in horizons.items():
        if errors:
            absolute = np.abs([(longitudinal, lateral) for longitudinal, lateral, _ in errors])
            policies = np.array([policy for _, _, policy in errors])
            same_line = policies == 'same_line'
            result = {'samples': len(errors), 'same_line_samples': int(same_line.sum()),
                      'changed_line_samples': int((policies == 'changed').sum()),
                      'unknown_line_samples': int((policies == 'unknown').sum())}
            for label, values in zip(('longitudinal', 'lateral'), absolute.T):
                result[label + '_median_m'] = float(np.median(values))
                result[label + '_p95_m'] = float(np.percentile(values, 95))
                result[label + '_max_m'] = float(values.max())
                if same_line.any():
                    result[label + '_same_line_p95_m'] = float(np.percentile(values[same_line], 95))
            if power_errors[target]:
                speed, rpm, gear = np.array(power_errors[target]).T
                result.update(speed_p95_m_s=float(np.percentile(np.abs(speed), 95)),
                              speed_bias_m_s=float(speed.mean()),
                              worst_speed_overprediction=worst_speed[target],
                              rpm_p95=float(np.percentile(rpm, 95)),
                              gear_mismatches=int(gear.sum()))
                if effective_gear_errors[target]:
                    result['effective_gear_mismatches'] = int(sum(effective_gear_errors[target]))
                along, across = np.array(speed_replay_errors[target]).T
                result.update(measured_speed_longitudinal_p95_m=float(np.percentile(along, 95)),
                              measured_speed_lateral_p95_m=float(np.percentile(across, 95)),
                              worst_longitudinal=worst_along[target])
                if heading_replay_errors[target]:
                    slip_only, yaw, native_floor = np.asarray(heading_replay_errors[target]).T
                    result.update(measured_speed_and_yaw_lateral_p95_m=float(np.percentile(slip_only, 95)),
                                  body_yaw_p95_deg=float(np.degrees(np.percentile(yaw, 95))),
                                  measured_velocity_lateral_p95_m=float(np.percentile(native_floor, 95)))
                    if centre_replay_errors[target]:
                        result['measured_velocity_and_attitude_lateral_p95_m'] = float(
                            np.percentile(centre_replay_errors[target], 95))
            if wheel_errors[target]:
                longitudinal, lateral, relative = np.array([row[:3] for row in wheel_errors[target]]).T
                result.update(wheel_samples=len(longitudinal),
                              wheel_longitudinal_p95_m=float(np.percentile(longitudinal, 95)),
                              wheel_lateral_p95_m=float(np.percentile(lateral, 95)),
                              wheel_lateral_max_m=float(lateral.max()),
                              wheel_relative_lateral_p95_m=float(np.percentile(relative, 95)),
                              worst_wheel=wheel_worst[target])
                stable = [across for _, across, _, policy in wheel_errors[target] if policy == 'same_line']
                if stable:
                    result['wheel_lateral_same_line_p95_m'] = float(np.percentile(stable, 95))
            summary[str(target)] = result
    report = {'anchors': len(forecasts), 'matched': matched, 'ambiguous': ambiguous, 'unmatched': missing,
              'samples': samples, 'horizons_s': summary, 'worst_lateral': worst}
    if rows and all('gear_effective' in row for row in rows):
        engagements = []
        requested = None
        previous = rows[0]['gear']
        for index, row in enumerate(rows):
            if row['gear'] != previous:
                requested = (index, row['gear']) if previous > 0 and row['gear'] > 0 else None
                previous = row['gear']
            if requested and requested[1] == row['gear_effective']:
                start, gear = requested
                engagements.append({'gear': gear, 'selected_tick': rows[start]['tick'],
                                    'effective_tick': row['tick'], 'delay_ms': int(clock[index] - clock[start])})
                requested = None
        report['gear_engagements'] = engagements
    return report


def tangent(line, station):
    a, b = np.array(line.point(station - 1)), np.array(line.point(station + 1))
    direction = b - a
    return direction / np.linalg.norm(direction)


class AsphaltRoad:
    def __init__(self, line, triangles, heights=None, *, planes=None):
        self.line = line
        self.triangles = triangles
        self.stations = np.linspace(0, line.length, math.ceil(line.length / .5) + 1)
        self.centres = np.array([line.point(s) for s in self.stations])
        self.forward = np.array([tangent(line, s) for s in self.stations])
        self.right = self.forward[:, [1, 0]] * (1, -1)
        limits = [self.slice(triangles, centre, forward, right)
                  for centre, forward, right in zip(self.centres, self.forward, self.right)]
        self.left, self.right_edge = np.array(limits).T
        self.grade = np.zeros_like(self.stations)
        self.axle_grade = np.zeros_like(self.stations)
        self.crossfall = np.zeros_like(self.stations)
        self.heights = heights
        self.planes = planes
        if heights is not None:
            a, b, c = np.moveaxis(triangles, 1, 0)
            u, v = b - a, c - a
            area = u[:, 0] * v[:, 1] - u[:, 1] * v[:, 0]
            self.elevation_axes = a, u, v, area, np.abs(area) > 1e-8
            elevations = [self.elevation(centre) for centre in self.centres]
            if any(value is None for value in elevations):
                raise ValueError('asphalt elevation unavailable along the surveyed centreline')
            self.grade = np.gradient(elevations, self.stations)
            approach = np.clip(self.stations - 1.5, 0., self.stations[-1])
            departure = np.clip(self.stations + 1.5, 0., self.stations[-1])
            self.axle_grade = (np.interp(departure, self.stations, elevations)
                               - np.interp(approach, self.stations, elevations)) / (departure - approach)
            for index, (centre, cross, low, high) in enumerate(zip(self.centres, self.right, self.left, self.right_edge)):
                half_span = min(1., -.8 * low, .8 * high)
                left_height = self.elevation(centre - half_span * cross)
                right_height = self.elevation(centre + half_span * cross)
                if left_height is not None and right_height is not None:
                    self.crossfall[index] = (right_height - left_height) / (2 * half_span)

    def elevation(self, point):
        """Return the topmost surveyed asphalt height at this planar point."""
        if self.heights is None:
            return None
        a, u, v, area, valid = self.elevation_axes
        x, z = (point - a).T
        p = np.divide(x * v[:, 1] - z * v[:, 0], area, out=np.zeros_like(area), where=valid)
        q = np.divide(u[:, 0] * z - u[:, 1] * x, area, out=np.zeros_like(area), where=valid)
        covers = valid & (p >= -1e-6) & (q >= -1e-6) & (p + q <= 1 + 1e-6)
        if not covers.any():
            return None
        y0, y1, y2 = self.heights[covers].T
        return float(np.max(y0 + p[covers] * (y1 - y0) + q[covers] * (y2 - y0)))

    @staticmethod
    def slice(triangles, centre, forward, right):
        local = triangles - centre
        distances = local @ forward
        through = (distances.min(axis=1) <= 0) & (distances.max(axis=1) >= 0)
        intervals = []
        for d, sides in zip(distances[through], local[through] @ right):
            cuts = [side for distance, side in zip(d, sides) if abs(distance) < 1e-9]
            for i, j in ((0, 1), (1, 2), (2, 0)):
                if d[i] * d[j] < 0:
                    cuts.append(sides[i] - d[i] * (sides[j] - sides[i]) / (d[j] - d[i]))
            if len(cuts) >= 2:
                intervals.append((min(cuts), max(cuts)))
        merged = []
        for low, high in sorted(intervals):
            if merged and low <= merged[-1][1] + .0001:
                merged[-1] = (merged[-1][0], max(merged[-1][1], high))
            else:
                merged.append((low, high))
        for low, high in merged:
            if low < 0 < high:
                return low, high
        raise ValueError(f'no continuous asphalt strip at {centre.tolist()}')

    def bounds(self, stations):
        return (np.interp(stations, self.stations, self.left),
                np.interp(stations, self.stations, self.right_edge))

    def wheel_clearances(self, position, direction, wheel_offsets, station):
        # Use the same contact points for all vehicles, offset by the measured axles and track.
        fx, fz = direction
        length = math.hypot(fx, fz)
        if length < .1:
            return math.inf, math.inf
        fx, fz = fx / length, fz / length
        left = right = math.inf
        for front, side in wheel_offsets:
            wheel = (position[0] + fx * front + fz * side, position[1] + fz * front - fx * side)
            s, _ = self.line.project(wheel, station)
            x, z = self.line.point(s)
            dx, dz = tangent(self.line, s)
            lateral = (wheel[0] - x) * dz - (wheel[1] - z) * dx
            low, high = self.bounds(s)
            if min(lateral - low, high - lateral) < .15:
                centre, axis = np.array((x, z)), np.array((dx, dz))
                low, high = self.slice(self.triangles, centre, axis, np.array((dz, -dx)))
            left, right = min(left, lateral - low), min(right, high - lateral)
        return float(left), float(right)


def read_asphalt(game, line):
    xs, zs = zip(*line.points)
    result = game.call('world.shapes', lo=[min(xs) - 12, 0, min(zs) - 12],
                       hi=[max(xs) + 12, 30, max(zs) + 12], what='static', max=5000, native_triangles=True)
    if result['count'] >= 5000:
        raise ValueError('asphalt query was truncated')
    triangles = [shape for shape in result['shapes']
                 if shape['kind'] == 'triangle' and shape.get('surface') == 1 and shape['normal'][1] > .5]
    if not triangles:
        raise ValueError('asphalt collision triangles unavailable')
    mesh = np.array([triangle['corners'] for triangle in triangles])
    planes = np.array([triangle['plane'] for triangle in triangles]) if all('plane' in t for t in triangles) else None
    return AsphaltRoad(line, mesh[:, :, [0, 2]], mesh[:, :, 1], planes=planes)


class Planner:
    """Predict remaining time from measured speed and reselect a feasible line at runtime."""

    def __init__(self, road, geometry, entry, finish, offset, speed_limit, lateral_limit, steer_max, rpm_limit=None,
                 *, control_period=0., dynamics=None):
        self.road, self.geometry = road, geometry
        self.front_arm = max((fore for fore, _ in geometry.wheel_offsets), default=geometry.wheelbase_m / 2)
        self.finish, self.speed_limit = finish, speed_limit
        self.lateral_limit = lateral_limit
        self.rpm_limit = rpm_limit
        self.control_period = control_period
        self.dynamics = dynamics
        self.steer_curvature = math.tan(steer_max) / geometry.wheelbase_m
        self.apex_first = int(np.searchsorted(road.stations, entry))
        self.make_candidates(entry, offset)
        self.reset()

    def make_candidates(self, entry, offset):
        road = self.road
        stations = road.stations
        wheel = np.array(self.geometry.wheel_offsets)
        self.station = stations
        self.ds = np.diff(stations)
        lo, hi = road.bounds(stations)
        lo, hi = lo - wheel[:, 1].min() + EDGE_M, hi - wheel[:, 1].max() - EDGE_M
        offsets = []
        apex_stations = []
        apexes = np.linspace(.26, .74, 5)
        fractions = np.linspace(0, 1, 5)
        for fraction, lanes in product(apexes, product(fractions, repeat=3)):
            apex = entry + (self.finish - entry) * fraction
            knots = (entry - 60, entry - 7, apex, min(stations[-1], self.finish + 6))
            low, high = np.interp(knots[1:], stations, lo), np.interp(knots[1:], stations, hi)
            values = (offset, *(low + (high - low) * lanes))
            path = np.full_like(stations, offset)
            for a, b, start, end in zip(knots, knots[1:], values, values[1:]):
                t = np.clip((stations - a) / (b - a), 0, 1)
                path += (end - start) * (t ** 3 * (10 + t * (-15 + 6 * t)))
            offsets.append(path)
            apex_stations.append(apex)
        side = np.array(offsets)
        points, direction, clearance = self.wheel_geometry(side, wheel)
        feasible = np.all(clearance >= EDGE_M, axis=1)
        if not feasible.any():
            raise ValueError('no candidate keeps all predicted wheel contacts on asphalt')
        self.points, self.offsets, self.directions = points[feasible], side[feasible], direction[feasible]
        self.candidate_clearance = clearance[feasible]
        self.apex_stations = np.array(apex_stations)[feasible]

        # Fill the gap between the lateral lattice and the limiting wheel contact.
        # Each bracket varies only the apex offset, preserving its station and entry/exit.
        ids = np.arange(len(side)).reshape((len(apexes),) + (len(fractions),) * 3)
        valid, invalid = [], []
        for apex, start, end in product(range(len(apexes)), range(len(fractions)), range(len(fractions))):
            choices = ids[apex, start, :, end]
            for ordered in (choices, choices[::-1]):
                good = np.flatnonzero(feasible[ordered])
                if len(good) and good[0] > 0:
                    valid.append(ordered[good[0]])
                    invalid.append(ordered[good[0] - 1])
        if valid:
            inside, outside = side[valid].copy(), side[invalid].copy()
            for _ in range(12):
                middle = (inside + outside) / 2
                _, _, clear = self.wheel_geometry(middle, wheel)
                fits = np.all(clear >= EDGE_M, axis=1)
                inside[fits], outside[~fits] = middle[fits], middle[~fits]
            points, direction, clearance = self.wheel_geometry(inside, wheel)
            self.points = np.concatenate((self.points, points))
            self.offsets = np.concatenate((self.offsets, inside))
            self.directions = np.concatenate((self.directions, direction))
            self.candidate_clearance = np.concatenate((self.candidate_clearance, clearance))
            self.apex_stations = np.concatenate((self.apex_stations, np.array(apex_stations)[valid]))
        lengths = np.linalg.norm(np.diff(self.points, axis=1), axis=-1)
        self.arc = np.pad(np.cumsum(lengths, axis=1), ((0, 0), (1, 0)))
        # Match the driver's six-metre curvature window rather than tyre-noise on individual triangles.
        step = round(6 / self.ds[0])
        index = np.arange(len(stations))
        a = self.points[:, np.maximum(0, index - step)]
        b = self.points
        c = self.points[:, np.minimum(len(stations) - 1, index + step)]
        u, v = b - a, c - b
        area = np.abs(u[..., 0] * v[..., 1] - u[..., 1] * v[..., 0])
        product_length = np.linalg.norm(u, axis=-1) * np.linalg.norm(v, axis=-1) * np.linalg.norm(c - a, axis=-1)
        self.curvature = 2 * area / np.maximum(.01, product_length)

    def wheel_geometry(self, side, wheel):
        road, stations = self.road, self.station
        points = road.centres + side[..., None] * road.right
        direction = np.gradient(points, axis=1)
        direction /= np.linalg.norm(direction, axis=-1, keepdims=True)
        right = direction[..., [1, 0]] * (1, -1)
        clearance = np.full(side.shape, np.inf)
        for front, lateral in wheel:
            wheel_pos = points + front * direction + lateral * right
            station = np.clip(stations + ((wheel_pos - road.centres) * road.forward).sum(axis=-1),
                              stations[0], stations[-1])
            wheel_centre = np.stack([np.interp(station, stations, road.centres[:, i]) for i in (0, 1)], axis=-1)
            wheel_right = np.stack([np.interp(station, stations, road.right[:, i]) for i in (0, 1)], axis=-1)
            distance = ((wheel_pos - wheel_centre) * wheel_right).sum(axis=-1)
            low, high = road.bounds(station)
            clearance = np.minimum(clearance, np.minimum(distance - low, high - distance))
        return points, direction, clearance

    def reset(self):
        self.selected = None
        self.decisions = self.switches = 0
        self.next_plan = 0
        self.last_sample = None
        self.last_clearances = None
        self.acceleration = 2.2
        self.last_throttle = 0
        self.grip = self.lateral_limit
        self.clearance = math.inf
        self.apex_station = None
        self.apex_offset = None
        self.apex_stations_seen = set()
        self.plan_ms = []
        self.boundary_corrections = 0
        self.yaw_gain = 1.
        self.lateral_sample = None
        self.last_steer_angle = None
        self.contact_steer_angle = None
        self.body_attitude = None
        self.lateral_residual = (0., 0.)
        self.power = Powertrain(self.rpm_limit, self.dynamics.drivetrain if self.dynamics else None)
        self.forecast = None
        self.forecast_due = []
        self.forecast_errors = []
        self.reference_errors = []
        self.native_forecasts = []
        self.wheel_forecasts = []
        self.pose_forecasts = []
        self.constant_forecasts = []
        self.drivetrain_forecasts = []
        self.outside_forecasts = 0

    def lookahead(self, candidates, position, station, speed):
        spacing = self.ds[0]
        rows = np.arange(len(candidates))
        centre = np.rint(station / spacing).astype(int)
        ix = np.clip(centre[:, None] + np.arange(-6, 7), 0, len(self.station) - 1)
        points = self.points[candidates[:, None], ix]
        closest = np.sum((points - position[:, None]) ** 2, axis=-1).argmin(axis=1)
        at = ix[rows, closest]
        tangent = self.directions[candidates, at]
        projection = np.sum((position - self.points[candidates, at]) * tangent, axis=1)
        preview = np.clip(4.3 * self.geometry.wheelbase_m + .45 * speed, 10, 23) * np.clip(.55 + .0067 * speed, .62, .77)
        travelled = self.arc[candidates]
        along = np.clip(travelled[rows, at] + projection + preview, 0, travelled[:, -1])
        j = np.clip((travelled <= along[:, None]).sum(axis=1) - 1, 0, len(self.station) - 2)
        t = (along - travelled[rows, j]) / (travelled[rows, j + 1] - travelled[rows, j])
        a, b = self.points[candidates, j], self.points[candidates, j + 1]
        return a + (b - a) * t[:, None], self.station[at] + projection

    def speed_targets(self, candidates, station, speed):
        distance = np.arange(0, 65, 4)
        near = np.clip(np.rint((station[:, None] + distance) / self.ds[0]).astype(int), 0, len(self.station) - 1)
        curvature = self.curvature[candidates[:, None], near]
        limit = np.minimum(self.speed_limit ** 2, self.grip / np.maximum(curvature, .001))
        braking = 2 * 3 * np.maximum(0, distance - np.asarray(speed)[..., None] * .18)
        return np.sqrt(limit[:, 0]), np.sqrt((limit + braking).min(axis=1))

    def simulate_tracking(self, candidates, position, station, speed, yaw, slip, wheel_angle, yaw_rate, maximum,
                          max_gear=None, dynamic=False, *, check_clearance=True, power_state=None, phases=(),
                          record_steps=None, seconds=None):
        count = len(candidates)
        pos = np.broadcast_to(position, (count, 2)).copy()
        heading = np.full(count, yaw)
        angle = np.full(count, wheel_angle)
        contact_angle = angle if self.contact_steer_angle is None else np.full(count, self.contact_steer_angle)
        rotation = np.full(count, yaw_rate)
        gain = np.full(count, self.yaw_gain)
        at = np.full(count, station)
        clearance = np.full(count, np.inf)
        wheelbase = self.geometry.wheelbase_m
        road = self.road
        spacing = self.ds[0]
        trajectory = [pos.copy()]
        poses = [np.column_stack((heading, np.broadcast_to(slip, heading.shape)))]
        steering = self.dynamics.steering if self.dynamics else None
        tyre_response = self.dynamics.tyre_response if self.dynamics else None
        pose_response = self.dynamics.pose_response if self.dynamics else None
        attitude_response = self.dynamics.attitude_response if pose_response and self.body_attitude else None
        if attitude_response:
            lean, pitch, lean_rate, pitch_rate = self.body_attitude
            rotation_centre = self.dynamics.rotation_centre
            centre_offset = planar_rotation_centre(heading, lean, pitch, rotation_centre)
            (lean_gain, lean_frequency, lean_damping), (pitch_gain, pitch_frequency, pitch_damping) = attitude_response
        drag = cornering_drag(contact_angle, rotation, slip, speed, wheelbase, tyre_response) if tyre_response else 0.
        power = RolloutPower(power_state or self.power, speed, max_gear, count, corner_drag=drag) if dynamic else None
        drivetrain = [np.column_stack((power.speed, power.rpm, power.selected, power.gear))] if power else None
        front_offsets, side_offsets = np.asarray(self.geometry.wheel_offsets).T
        cadence = self.control_period if self.dynamics and self.control_period > 0 else ROLLOUT_DT
        horizon = (ROLLOUT_SAMPLES - 1) * ROLLOUT_DT if seconds is None else seconds
        prefix = [duration for duration, _ in phases]
        durations = prefix + [cadence] * math.ceil((horizon - sum(prefix)) / cadence - 1e-10)
        elapsed = 0.
        if record_steps is not None:
            record_steps.append((elapsed, pos[0].copy(), heading[0]))
        for index, dt in enumerate(durations):
            current_speed = power.speed if power else speed
            target, at = self.lookahead(candidates, pos, at, current_speed)
            lock = steering.lock(current_speed) if steering else maximum
            demanded = tracking_angle(pos, target, heading, slip,
                                       wheelbase, gain, lock)
            held = phases[index][1] if index < len(prefix) else None
            if held is not None:
                demanded = steering.target(held[0], lock) if steering else np.full(count, held[0]) * lock
            travel_speed = current_speed
            grade = np.interp(at, self.station, road.grade)
            horizontal_fraction = 1 / np.hypot(1., grade)
            speed_steps = [] if pose_response and power else None
            if power:
                propulsion, braking = self.speed_targets(candidates, at, current_speed)
                drag = cornering_drag(contact_angle, rotation, slip, current_speed, wheelbase, tyre_response) if tyre_response else 0.
                travel_speed = power.step(propulsion, grade * horizontal_fraction, dt,
                                          brake_target=braking, corner_drag=drag,
                                          held=held[1:] if held is not None else None,
                                          speed_steps=speed_steps)
                drivetrain.append(np.column_stack((power.speed, power.rpm, power.selected, power.gear)))
            if pose_response:
                if attitude_response:
                    road_bank = -np.arctan(np.interp(at, self.station, road.crossfall))
                    road_pitch = np.arctan(np.interp(at, self.station, road.axle_grade))
                steps = len(speed_steps) if speed_steps else (4 if held is None else max(1, round(dt / .016)))
                substep = dt / steps
                force_speed = current_speed
                for index_in_step in range(steps):
                    end_speed = speed_steps[index_in_step] if speed_steps else travel_speed
                    weight = math.exp(-(elapsed + .5 * substep) / pose_response.residual_decay_s)
                    slip_bias, yaw_bias = (weight * residual for residual in self.lateral_residual)
                    slip_rate, yaw_acceleration = lateral_rates(contact_angle, rotation, slip, force_speed, wheelbase,
                                                               pose_response, front_arm=self.front_arm)
                    if attitude_response:
                        side_acceleration = force_speed * (slip_rate + slip_bias + rotation)
                        acceleration = (end_speed - force_speed) / substep
                        lean_rate = sprung_rate(lean, lean_rate, road_bank - lean_gain * side_acceleration,
                                                lean_frequency, lean_damping, substep)
                        pitch_rate = sprung_rate(pitch, pitch_rate, road_pitch + pitch_gain * acceleration,
                                                 pitch_frequency, pitch_damping, substep)
                        course = heading + slip + (slip_rate + slip_bias + rotation) * substep
                        rotation = rotation + (yaw_acceleration + yaw_bias) * substep
                        heading_change, lean, pitch = body_rotation(
                            lean, pitch, lean_rate, pitch_rate, rotation, substep,
                            keeps_small_rotations=self.dynamics.keeps_small_rotations)
                        heading += heading_change
                        slip = np.clip(course - heading, -.35, .35)
                    else:
                        heading, slip, rotation = advance_pose(heading, slip, rotation, slip_rate + slip_bias,
                                                               yaw_acceleration + yaw_bias, substep)
                    distance = substep * end_speed * horizontal_fraction
                    pos += distance[..., None] * axes(heading + slip)
                    if attitude_response:
                        next_offset = planar_rotation_centre(heading, lean, pitch, rotation_centre)
                        pos += centre_offset - next_offset
                        centre_offset = next_offset
                    at += distance
                    # The force loop reads the directions cached by the preceding wheel solve.
                    contact_angle = angle
                    angle = steering.advance(angle, demanded, end_speed, substep)
                    force_speed = end_speed
                    elapsed += substep
                    if record_steps is not None:
                        record_steps.append((elapsed, pos[0].copy(), heading[0]))
            else:
                planar_speed = travel_speed * horizontal_fraction
                angle = steering.advance(angle, demanded, travel_speed, dt) if steering else angle + .63 * (demanded - angle)
                yaw_blend = 1 - .57 ** (dt / ROLLOUT_DT)
                rotation += yaw_blend * (gain * travel_speed * np.tan(angle) / wheelbase - rotation)
                heading += rotation * dt
                pos += dt * planar_speed[..., None] * axes(heading + slip)
                at += planar_speed * dt
                elapsed += dt
                if record_steps is not None:
                    record_steps.append((elapsed, pos[0].copy(), heading[0]))
            trajectory.append(pos.copy())
            poses.append(np.column_stack((heading, np.broadcast_to(slip, heading.shape))))
            end_speed = power.speed if power else speed
            gain = steering_gain(gain, end_speed, angle, rotation, wheelbase, dt / .064)
            if not check_clearance:
                continue
            forward = axes(heading)[:, None]
            right = axes(heading + math.pi / 2)[:, None]
            wheels = pos[:, None] + front_offsets[None, :, None] * forward + side_offsets[None, :, None] * right
            nearest = np.clip(np.rint(at / spacing).astype(int), 0, len(self.station) - 1)
            delta = wheels - road.centres[nearest, None]
            along = self.station[nearest, None] + np.sum(delta * road.forward[nearest, None], axis=-1)
            centre = np.stack([np.interp(along, self.station, road.centres[:, j]) for j in (0, 1)], axis=-1)
            normal = np.stack([np.interp(along, self.station, road.right[:, j]) for j in (0, 1)], axis=-1)
            lateral = np.sum((wheels - centre) * normal, axis=-1)
            low, high = road.bounds(along)
            nearest_edge = np.minimum(lateral - low, high - lateral).min(axis=1)
            clearance = np.where(at <= self.finish + .5, np.minimum(clearance, nearest_edge), clearance)
        times = np.r_[0., np.cumsum(durations)] if prefix else None
        return (sample_rollout(np.stack(trajectory, axis=1), cadence, times=times), clearance,
                sample_rollout(np.stack(drivetrain, axis=1), cadence, linear_columns=2, times=times) if power else None,
                sample_rollout(np.stack(poses, axis=1), cadence, times=times))

    def select(self, position, station, speed, forward, slip, wheel_angle, yaw_rate, maximum, max_gear):
        start = min(np.searchsorted(self.station, station), len(self.station) - 2)
        end = min(np.searchsorted(self.station, self.finish + .5), len(self.station) - 1)
        if end <= start:
            return
        # Check the wheel envelope at half-metre stations and integrate travel time in two-metre groups.
        breaks = np.append(np.arange(0, end - start, 4), end - start)
        kappa = np.maximum.reduceat(self.curvature[:, start:end + 1], breaks, axis=1)
        limit = np.minimum(self.speed_limit ** 2, self.grip / np.maximum(kappa, .001))
        limit[kappa > self.steer_curvature] = 0
        ds = np.diff(self.arc[:, start + breaks], axis=1)
        clearance = np.minimum.reduceat(self.candidate_clearance[:, start:end + 1], breaks, axis=1)
        for i in range(ds.shape[1] - 1, -1, -1):
            limit[:, i] = np.minimum(limit[:, i], limit[:, i + 1] + 6 * ds[:, i])
        velocity = np.full(len(ds), max(.1, speed))
        seconds = np.maximum(0, speed - np.sqrt(limit[:, 0])) * .3
        for i in range(ds.shape[1]):
            lateral = velocity ** 2 * kappa[:, i]
            usage = np.minimum(1, lateral / self.grip)
            traction = .35 + .65 * np.sqrt(1 - usage ** 2)
            reachable = np.sqrt(velocity ** 2 + 2 * self.acceleration * traction * ds[:, i])
            next_speed = np.maximum(np.sqrt(np.maximum(0, velocity ** 2 - 6 * ds[:, i])),
                                    np.minimum(reachable, np.sqrt(limit[:, i + 1])))
            # A sharp correction close to a boundary can cost time even when the nominal contacts fit.
            response_travel = .5 * lateral * .24 ** 2
            edge_risk = np.maximum(0, response_travel - clearance[:, i]) / np.maximum(.02, response_travel)
            seconds += (1 + .24 * edge_risk) * 2 * ds[:, i] / np.maximum(.2, velocity + next_speed)
            velocity = next_speed
        seconds += .10 * np.linalg.norm(self.points[:, start] - position, axis=-1)
        seconds += .22 * np.linalg.norm(self.directions[:, start] - forward, axis=-1)
        if self.selected is not None:
            near = min(end, start + round(9 / self.ds[0]))
            seconds += .12 * np.abs(self.offsets[:, near] - self.offsets[self.selected, near])
        shortlist = np.argsort(seconds)[:28]
        if self.selected is not None and self.selected not in shortlist:
            shortlist = np.append(shortlist, self.selected)
        yaw = math.atan2(*forward)
        predicted, clearance, drivetrain, pose = self.simulate_tracking(
            shortlist, position, station, speed, yaw, slip, wheel_angle, yaw_rate, maximum, max_gear, dynamic=True)
        fit = clearance >= EDGE_M
        if fit.any():
            rank = np.where(fit, seconds[shortlist], np.inf)
        else:
            self.outside_forecasts += 1
            rank = seconds[shortlist] + 3 * np.maximum(0, EDGE_M - clearance)
        picked = int(rank.argmin())
        if self.selected is not None:
            incumbent = int(np.flatnonzero(shortlist == self.selected)[0])
            # A safe line stays committed unless a change buys at least one control interval.
            if fit[incumbent] and rank[incumbent] <= rank[picked] + self.control_period:
                picked = incumbent
        choice = int(shortlist[picked])
        if choice != self.selected:
            self.switches += self.selected is not None
            self.selected = choice
        self.apex_station = float(self.apex_stations[choice])
        self.apex_offset = float(np.interp(self.apex_station, self.station, self.offsets[choice]))
        self.apex_stations_seen.add(self.apex_station)
        self.fixed_forecast, _, _, _ = self.simulate_tracking(np.array([choice]), position, station, speed, yaw,
                                                               slip, wheel_angle, yaw_rate, maximum, check_clearance=False)
        self.store_forecast(predicted[picked], pose[picked], drivetrain[picked])

    def wheel_paths(self, forecast, heading):
        forward = axes(heading)[:, None]
        right = forward[..., [1, 0]] * (1, -1)
        front, side = np.asarray(self.geometry.wheel_offsets).T
        return forecast[:, None] + front[None, :, None] * forward + side[None, :, None] * right

    def store_forecast(self, forecast, pose, drivetrain):
        self.forecast = forecast
        self.pose_forecast = pose
        self.wheel_forecast = self.wheel_paths(forecast, pose[:, 0])
        self.drivetrain_forecast = drivetrain
        self.decisions += 1

    def remember_forecast(self, car, now):
        if car['speed'] <= 5:
            return
        anchor = tuple(car['pos']), tuple(car['velocity'])
        self.native_forecasts.append((anchor, self.selected, self.forecast))
        self.wheel_forecasts.append(self.wheel_forecast)
        self.pose_forecasts.append(self.pose_forecast)
        self.constant_forecasts.append((anchor, self.selected, self.fixed_forecast[0]))
        self.drivetrain_forecasts.append(self.drivetrain_forecast)
        direction = self.forecast[6] - self.forecast[4]
        length = np.linalg.norm(direction)
        if length > .1:
            normal = direction[[1, 0]] * (1, -1) / length
            self.forecast_due.append((now + .5, self.forecast[5], normal, self.fixed_forecast[0, 5]))

    def predict_line(self, max_gear, power_state, phases):
        return self.simulate_tracking(np.array([self.selected]), *self.live_rollout, max_gear, dynamic=True,
                                      check_clearance=False, power_state=power_state, phases=phases)

    def calculate_committed(self, max_gear, power_state, phases):
        """Forecast the chosen line after sending the live command to the game."""
        started = time.perf_counter()
        candidates = np.array([self.selected])
        args = self.live_rollout
        motion, _, power, pose = self.predict_line(max_gear, power_state, phases)
        fixed, _, _, _ = self.simulate_tracking(candidates, *args, check_clearance=False, phases=phases)
        return motion[0], pose[0], power[0], fixed, (time.perf_counter() - started) * 1000

    def publish_committed(self, car, now, result):
        motion, pose, power, self.fixed_forecast, elapsed = result
        self.store_forecast(motion, pose, power)
        self.remember_forecast(car, now)
        self.plan_ms.append(elapsed)

    def observe_lateral(self, now, speed, course, slip, angle, rotation):
        response = self.dynamics.pose_response if self.dynamics else None
        if not response or speed <= 6:
            self.lateral_sample = None
            self.lateral_residual = (0., 0.)
            return
        if self.lateral_sample:
            before, old_speed, old_course, old_slip, old_angle, old_rotation = self.lateral_sample
            dt = now - before
            if .012 <= dt <= .2:
                # One native impulse consumes the state at the start of that tick.
                span = 0. if dt <= .024 else .5
                expected_rotation = old_rotation + span * (rotation - old_rotation)
                expected_slip, expected_yaw = lateral_rates(old_angle, expected_rotation,
                                                            old_slip + span * (slip - old_slip),
                                                            old_speed + span * (speed - old_speed), self.geometry.wheelbase_m,
                                                            response, front_arm=self.front_arm)
                course_error = clamp(angle_delta(course, old_course) / dt - expected_slip - expected_rotation, -.4, .4)
                yaw_error = clamp((rotation - old_rotation) / dt - expected_yaw, -2., 2.)
                self.lateral_residual = tuple(old + (1 - math.exp(-dt / tau)) * (value - old)
                                              for old, value, tau in zip(self.lateral_residual, (course_error, yaw_error),
                                                                         response.residual_smoothing_s))
        self.lateral_sample = now, speed, course, slip, angle, rotation

    def update(self, car, *, simulation_time=None, replan=True):
        now = time.monotonic() if simulation_time is None else simulation_time
        if self.dynamics:
            steering = self.dynamics.steering
            direct = car.get('steer_direct', steering.direct)
            linearity = car.get('steer_linearity', steering.linearity)
            if (direct, linearity) != (steering.direct, steering.linearity):
                self.dynamics = replace(self.dynamics, steering=replace(steering, direct=direct, linearity=linearity))
        else:
            direct, linearity = car.get('steer_direct', False), car.get('steer_linearity', 1.)
        position, forward = np.array(planar(car['pos'])), np.array(planar(car['body']['forward']))
        speed = max(0, car['speed'])
        station, error = self.road.line.project(position)
        periods = 1.
        if self.last_sample is not None:
            before, previous_speed, previous_position = self.last_sample
            periods = max(0., now - before) / .064
            measured = (speed - previous_speed) / max(.015, now - before)
            if self.last_throttle > .85 and speed > 2:
                retain = .94 ** periods
                self.acceleration = retain * self.acceleration + (1 - retain) * clamp(measured, .35, 5)
        velocity = np.array(planar(car['velocity']))
        yaw = math.atan2(*forward)
        if self.dynamics and self.dynamics.attitude_response:
            flat_right = np.array((math.cos(yaw), 0., -math.sin(yaw)))
            body = car['body']
            turn = np.asarray(body['angular_velocity'])
            self.body_attitude = (math.asin(clamp(float(flat_right @ body['up']), -1., 1.)),
                                  math.asin(clamp(body['forward'][1], -1., 1.)),
                                  float(turn @ body['forward']), float(turn @ flat_right))
        course = math.atan2(*velocity)
        slip = clamp(angle_delta(course, yaw), -.22, .22) if speed > 2 else 0.
        retain = .95 ** periods
        self.grip = retain * self.grip + (1 - retain) * self.lateral_limit * (1 - clamp((abs(slip) - .10) * 1.2, 0, .28))
        yaw_rate = -car['body']['angular_velocity'][1]
        wheel_angle, maximum = car['steer_angle'], max(.1, car['steer_max'])
        consecutive = self.last_sample is not None and .012 <= now - self.last_sample[0] <= .024
        self.contact_steer_angle = self.last_steer_angle if consecutive else wheel_angle
        self.last_steer_angle = wheel_angle
        self.observe_lateral(now, speed, course, slip, self.contact_steer_angle, yaw_rate)
        response = self.dynamics.tyre_response if self.dynamics else None
        drag = cornering_drag(self.contact_steer_angle, yaw_rate, slip, speed, self.geometry.wheelbase_m, response) if response else 0.
        grade = float(np.interp(station, self.station, self.road.grade))
        self.power.observe(now, speed, car['gear'], car['rpm'], grade / math.hypot(1., grade),
                           effective=car.get('gear_effective'), clutch=car.get('clutch'), corner_drag=drag)
        self.yaw_gain = float(steering_gain(self.yaw_gain, speed, wheel_angle, yaw_rate, self.geometry.wheelbase_m, periods))
        while self.forecast_due and self.forecast_due[0][0] <= now:
            due, point, direction, reference = self.forecast_due.pop(0)
            if self.last_sample is not None and before <= due and 0 < now - before < .15:
                fraction = (due - before) / (now - before)
                observed = previous_position + (position - previous_position) * fraction
                self.forecast_errors.append(abs(float((observed - point) @ direction)))
                self.reference_errors.append(abs(float((observed - reference) @ direction)))
        self.last_sample = now, speed, position
        clearances = self.road.wheel_clearances(position, forward, self.geometry.wheel_offsets, station)
        self.clearance = min(self.clearance, *clearances)
        closing_prediction = clearances
        if self.last_clearances is not None:
            before, previous = self.last_clearances
            if .015 < now - before < .2:
                closing_prediction = tuple(current - .35 * max(0, (old - current) / (now - before))
                                           for old, current in zip(previous, clearances))
        self.last_clearances = now, clearances
        self.live_rollout = position, station, speed, yaw, slip, wheel_angle, yaw_rate, maximum
        if replan and now >= self.next_plan:
            decisions_before = self.decisions
            started = time.perf_counter()
            self.select(position, station, speed, forward, slip, wheel_angle, yaw_rate, maximum, car['gear_max'])
            self.plan_ms.append((time.perf_counter() - started) * 1000)
            self.next_plan = now + .25
            if self.decisions != decisions_before:
                self.remember_forecast(car, now)
        candidate = np.array([self.selected])
        targets, projected = self.lookahead(candidate, position[None], np.array([station]), speed)
        target = targets[0]
        target_angle = tracking_angle(position, target, yaw, slip, self.geometry.wheelbase_m, self.yaw_gain, maximum)
        propulsion, braking = self.speed_targets(candidate, projected, speed)
        target_speed = float(braking[0])
        throttle, brake = pedals(float(propulsion[0]), speed, brake_target=target_speed)
        result = Command(station, error, float(target_angle / maximum), float(throttle), float(brake), target_speed)
        if speed > 2:

            def rotated(vector, angle):
                x, z = vector
                return np.array((math.cos(angle) * x + math.sin(angle) * z,
                                 math.cos(angle) * z - math.sin(angle) * x))

            swept = [(.24, *closing_prediction)]
            for horizon in (.12, .24, .40, .55):
                turn = yaw_rate * horizon
                projected = position + rotated(velocity, turn / 2) * horizon
                left, right = self.road.wheel_clearances(projected, rotated(forward, turn),
                                                         self.geometry.wheel_offsets, station + speed * horizon)
                swept.append((horizon, left, right))
            correction = intrusion = 0
            for horizon, left, right in swept:
                outside = max(0, EDGE_M - min(left, right))
                intrusion = max(intrusion, outside)
                travel = speed * max(.12, horizon - .10)
                steer = math.atan(4.5 * self.geometry.wheelbase_m * outside / max(1, travel ** 2))
                needed = min(.45, steer / max(.1, car['steer_max'])) * (1 if left < right else -1)
                if abs(needed) > abs(correction):
                    correction = needed
            if correction:
                self.boundary_corrections += 1
                brake = max(result.brake, clamp((intrusion - .10) * .8, 0, .8))
                result = replace(result, steer=clamp(result.steer + correction, -1, 1), brake=brake)
        self.last_throttle = result.throttle
        return replace(result, steer=steering_input(result.steer, linearity if direct else 1.))
