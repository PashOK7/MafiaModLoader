"""Survey the unbranched countryside extension without moving the player's car."""

import argparse
from collections import deque
from contextlib import closing
from hashlib import sha256
import json
import math
from pathlib import Path
from struct import unpack_from
import subprocess
import sys

import numpy as np

from mml_game import Game, ROOT

sys.path.insert(0, str(Path(ROOT) / 'tools'))
from asphalt_sector import APPROACH, FINISH, LINE, heading
from race_planner import AsphaltRoad
from race_steering import Line, planar


def read_network(game):
    name = r'missions\freekrajina\road.bin'
    first = game.call('files.read', name=name, size=8192)
    data = bytes.fromhex(first['hex'])
    for offset in range(len(data), first['size'], 8192):
        data += bytes.fromhex(game.call('files.read', name=name, offset=offset, size=8192)['hex'])
    version, crossroads = unpack_from('<II', data)
    count_offset = 8 + crossroads * 236
    count, = unpack_from('<I', data, count_offset)
    start = count_offset + 4
    if version != 2 or start + 24 * count != len(data) or len(data) != first['size']:
        raise ValueError('unexpected countryside road network layout')
    points, neighbours = [], [set() for _ in range(count)]
    for index in range(count):
        x, y, z, _, incoming, outgoing = unpack_from('<4f2H', data, start + 24 * index)
        points.append((x, y, z))
        for link in (incoming, outgoing):
            if link & 0x8000:
                target = link & 0x7fff
                if target >= count:
                    raise ValueError('waypoint link is out of bounds')
                neighbours[index].add(target)
                neighbours[target].add(index)
    return points, neighbours, sha256(data).hexdigest()


def linked_path(neighbours, start, finish):
    previous = {start: None}
    queue = deque([start])
    while queue:
        index = queue.popleft()
        if index == finish:
            path = []
            while index is not None:
                path.append(index)
                index = previous[index]
            return path[::-1]
        for neighbour in sorted(neighbours[index] - previous.keys()):
            previous[neighbour] = index
            queue.append(neighbour)
    raise ValueError('the endpoints are not on the same uninterrupted road')


def box_contact_faces(game, shape, seen):
    """Triangulate the upward faces of a verified native static box."""
    centre = np.asarray(shape['center'])
    axes = np.asarray(shape['axes'])
    half = np.asarray(shape['half'])
    y = centre[1] + sum(abs(axes[i, 1]) * half[i] for i in range(3)) + .1
    hit = game.call('world.ground', at=[float(centre[0]), float(y), float(centre[2])], depth=max(.5, float(y - centre[1]) + .1))
    if not hit['hit'] or hit['kind'] != 'box' or hit['flags'] != shape['flags'] or hit['prim'] in seen:
        return
    pointer = int(hit['prim'], 16)
    kind = int(hit['flags'], 16) & 0xff
    if kind not in (0x80, 0x81, 0x83):
        raise ValueError(f'unexpected native static box kind {kind:#x}')
    count, first = {0x80: (30, 8), 0x81: (8, 2), 0x83: (24, 2)}[kind]
    raw = game.tool('mem_read', addr=hex(pointer), size=count * 4, **{'as': 'f32'})['value']
    lo, hi = np.asarray(raw[first:first + 3]), np.asarray(raw[first + 3:first + 6])
    matrix = np.asarray(raw[first + 6:]).reshape(4, 4) if kind != 0x81 else np.eye(4)
    world_centre = ((lo + hi) * .5) @ matrix[:3, :3] + matrix[3, :3]
    if np.linalg.norm(world_centre - centre) > .01:
        return
    seen.add(hit['prim'])
    for axis in range(3):
        j, k = (axis + 1) % 3, (axis + 2) % 3
        normal = np.cross(matrix[j, :3], matrix[k, :3])
        normal /= np.linalg.norm(normal)
        if abs(normal[1]) <= .5:
            continue
        if normal @ matrix[axis, :3] < 0.:
            normal = -normal
        height = hi[axis] if normal[1] > 0. else lo[axis]
        if normal[1] > 0.:
            normal = -normal
        face = []
        for u, v in ((lo[j], lo[k]), (hi[j], lo[k]), (hi[j], hi[k]), (lo[j], hi[k])):
            point = np.empty(3)
            point[axis], point[j], point[k] = height, u, v
            face.append(tuple(point @ matrix[:3, :3] + matrix[3, :3]))
        plane = (*normal, -float(normal @ face[0]))
        yield (face[0], face[1], face[2]), plane
        yield (face[0], face[2], face[3]), plane


def route_mesh(game, line, *, contact_materials=False):
    mesh = {}
    seen_boxes, asked_boxes = set(), set()
    for station in np.arange(0, line.length, 52.):
        span = np.linspace(station, min(station + 52., line.length), 8)
        points = np.asarray([line.point(s) for s in span])
        x0, z0 = points.min(axis=0) - 15.
        x1, z1 = points.max(axis=0) + 15.
        reply = game.call('world.shapes', lo=[x0, -50., z0], hi=[x1, 50., z1],
                          what='static', max=5000, native_triangles=True)
        if reply['count'] >= 5000:
            raise ValueError(f'collision geometry truncated at {station:.1f} m')
        for shape in reply['shapes']:
            material = shape.get('surface')
            if material is None or (not contact_materials and material != 1):
                continue
            if shape['kind'] == 'triangle' and shape['normal'][1] > .5:
                mesh.setdefault(tuple(map(tuple, shape['corners'])), (shape['plane'], material))
            elif contact_materials and shape['kind'] == 'box':
                key = (shape['flags'], tuple(shape['center']), tuple(shape['half']))
                if key in asked_boxes:
                    continue
                asked_boxes.add(key)
                for triangle, plane in box_contact_faces(game, shape, seen_boxes):
                    mesh.setdefault(triangle, (plane, material))
    if not mesh:
        raise ValueError('the countryside asphalt mesh is missing')
    planes, materials = zip(*mesh.values(), strict=True)
    geometry = (np.asarray(list(mesh)), np.asarray(planes))
    return (*geometry, np.asarray(materials, dtype=np.uint8)) if contact_materials else geometry


def survey(game, finish):
    state = game.call('game')
    if state.get('mission_name', '').lower().split('\\')[-1] != 'freekrajina':
        raise ValueError('day Countryside Freeride must be active')
    points, neighbours, network = read_network(game)

    def closest(xz):
        return min(range(len(points)), key=lambda i: math.dist(planar(points[i]), xz))

    start, old, end = (closest(xz) for xz in (APPROACH.point(0), LINE.point(FINISH), planar(finish)))
    route = linked_path(neighbours, start, old) + linked_path(neighbours, old, end)[1:]
    if len(set(route)) != len(route):
        raise ValueError('the route doubles back at the previous finish')
    line = Line([planar(points[i]) for i in route])
    finish_station, lateral = line.project(planar(finish), line.length)
    if lateral > 4 or finish_station < line.length - 20:
        raise ValueError('the car is too far from the end of the road survey')
    old_station, _ = line.project(LINE.point(FINISH))
    triangles, planes = route_mesh(game, line)
    road = AsphaltRoad(line, triangles[:, :, [0, 2]], triangles[:, :, 1], planes=planes)
    stations = sorted([*np.arange(50., finish_station - 1., 50.), old_station, finish_station])
    gates = []
    for station in stations:
        centre = np.asarray(line.point(station))
        forward = np.asarray(line.point(station + 1)) - line.point(station - 1)
        forward /= np.linalg.norm(forward)
        right = forward[[1, 0]] * [1, -1]
        left, outer = road.slice(road.triangles, centre, forward, right)
        gates.append(dict(station_m=station, centre_xz=centre.tolist(), forward_xz=forward.tolist(),
                          bounds_m=[left, outer]))
    return dict(version=1, build=state['build'], road_sha256=network, requested_finish_xyz=finish,
                previous_finish_m=old_station, finish_m=finish_station, waypoint_ids=route,
                centreline_xyz=[points[i] for i in route], gates=gates,
                asphalt_triangles=triangles.tolist(), native_planes=planes.tolist())


def crossing_fraction(gate, before, after):
    """Fraction of a directed step that crosses the finite asphalt gate."""
    x, z = gate['centre_xz']
    dx, dz = gate['forward_xz']
    first = (before[0] - x) * dx + (before[1] - z) * dz
    last = (after[0] - x) * dx + (after[1] - z) * dz
    if first < 0 <= last:
        fraction = -first / (last - first)
        cross_x = before[0] + (after[0] - before[0]) * fraction
        cross_z = before[1] + (after[1] - before[1]) * fraction
        side = (cross_x - x) * dz - (cross_z - z) * dx
        if gate['bounds_m'][0] <= side <= gate['bounds_m'][1]:
            return fraction
    return None


class LongRoute:
    ticks = 4700

    def __init__(self, survey, sport=False, speed_limits=None, speed_zone=None, optimize_speed=False,
                 candidate_rank=0):
        self.hash = survey['road_sha256']
        self.sport = sport
        self.speed_limits = speed_limits
        self.speed_zone = speed_zone
        self.optimize_speed = optimize_speed
        self.candidate_rank = candidate_rank
        self.gates = survey['gates']
        self.finish_m = survey['finish_m']
        self.line = Line([planar(point) for point in survey['centreline_xyz']])
        line = self.line
        if 'sampled_xz' in survey:
            # A continuation retains the original station indices so its
            # spatial pedal edits still refer to the same road sections.
            line.points = [tuple(row) for row in survey['sampled_xz']]
            line.distance = [0.]
            for a, b in zip(line.points, line.points[1:]):
                ds = math.dist(a, b)
                if not math.isfinite(ds) or ds < .05:
                    raise ValueError('invalid sampled continuation')
                line.distance.append(line.distance[-1] + ds)
        self.ticks = survey.get('ticks', self.ticks)
        self.split_limit = survey.get('split_limit')
        if self.split_limit is not None and (
                not 1 <= self.split_limit['gate'] < len(self.gates)
                or not 0 < self.split_limit['max_s'] < self.ticks * .016):
            raise ValueError('invalid continuation timing gate')
        self.finish_index = min(range(len(line.points)), key=lambda i: abs(line.distance[i] - self.finish_m))
        self.parking_index = min(range(len(line.points)), key=lambda i: abs(line.distance[i] - 1262))
        self.road, self.edges = [], []
        self.asphalt = survey['asphalt_triangles'] if sport else []
        for station, (x, z) in zip(line.distance, line.points, strict=True):
            fx, fz = heading(station, line)
            ux, uz = heading(max(0., station - 5), line)
            vx, vz = heading(min(line.length, station + 5), line)
            curvature = abs(math.atan2(ux * vz - uz * vx, ux * vx + uz * vz)) / 10
            cap = min(30.0, math.sqrt(4.0 / max(.001, curvature)))
            if not sport and 323 <= station <= 367:
                cap = min(cap, 22.0)
            # Start braking before a tighter curve or the short, low-speed handbrake exercise.
            if not sport and 1252 <= station <= 1277:
                cap = min(cap, 20.0)
            # The surface survey leaves only 1 m of asphalt on the left at station 350.
            inside = 0. if sport else max(0., min(1., (station - 308) / 20, (390 - station) / 20))
            self.road.append([x + inside * fz, z - inside * fx, fz, -fx, cap])
        self.road[self.finish_index][:2] = self.gates[-1]['centre_xz']
        for i in range(len(self.road) - 2, -1, -1):
            ds = line.distance[i + 1] - line.distance[i]
            self.road[i][4] = min(self.road[i][4], math.sqrt(self.road[i + 1][4] ** 2 + 6 * ds))
        self.reference_road = self.road

    def racing_profile(self, wheel_footprint, expanded_search=False, powertrain=None):
        racer = Path(ROOT) / 'build/race-rust/release/race-rollout.exe'
        if not racer.is_file():
            raise FileNotFoundError(f'build the required Rust planner: {racer}')
        request = dict(road=self.reference_road, asphalt=self.asphalt, wheels=wheel_footprint, stations=self.line.distance,
                       expanded_search=expanded_search, candidate_rank=self.candidate_rank)
        if self.speed_limits is not None:
            lateral, braking = self.speed_limits
            request['limits'] = dict(lateral=lateral, braking=braking)
        if self.speed_zone is not None:
            start, end, lateral, braking = self.speed_zone
            request['speed_zone'] = dict(start_m=start, end_m=end, limits=dict(lateral=lateral, braking=braking))
        if self.optimize_speed:
            if powertrain is None:
                raise ValueError('the speed optimizer requires native powertrain calibration')
            request['drive'] = {key: powertrain[key] for key in ('curve', 'mass_radius', 'rolling', 'aero')}
            request['drive'].update(ratios=powertrain['ratios'][1:powertrain['gear_count'] + 1],
                                    clutch_torque=powertrain['power'][3], health=powertrain['power'][2])
        run = subprocess.run([str(racer), 'fleet-profile'], input=json.dumps(request, allow_nan=False), text=True,
                             capture_output=True, check=False)
        if run.returncode:
            raise RuntimeError(f'Rust fleet-profile failed: {run.stderr.strip()}')
        result = json.loads(run.stdout)
        self.road, self.edges = result['road'], result['edges']
        self.planner = {k: result[k] for k in ('estimates_s', 'refined_estimate_s', 'offset_range_m',
                                              'search_estimates_s', 'limits', 'speed_zone',
                                              'optimized_speed', 'evaluated_lines', 'candidate_rank')}

    def variant(self, index):
        if index is None:
            if not self.sport:
                raise ValueError('an unbiased lane requires sports feedback')
            return {'offset': 0., 'draft': {'speed_offset': 0., 'shift_offset': 0.,
                                           'finish_index': self.finish_index,
                                           'handbrake_index': min(self.parking_index, self.finish_index - 1),
                                           'handbrake_ticks': 0}}
        return {'offset': ((index * 7) % 16 - 7.5) * .055,
                'draft': {'speed_offset': (index - 7.5) * .045, 'shift_offset': ((index * 5) % 16 - 7.5) * .55,
                          'finish_index': self.finish_index,
                          'handbrake_index': self.parking_index + (index % 4),
                          'handbrake_ticks': 0 if self.sport else 4 + index % 3}}

    def result(self, path):
        gates, grass_tick, stop = [], None, len(path) - 1
        for tick, (before, after) in enumerate(zip(path, path[1:]), 1):
            if after[6] and grass_tick is None:
                grass_tick = tick
            fraction = crossing_fraction(self.gates[len(gates)], planar(before), planar(after))
            if fraction is not None:
                gates.append((tick - 1 + fraction) * .016)
                if len(gates) == len(self.gates):
                    stop = tick
                    break
        rows = path[1:stop + 1]
        gears = list(dict.fromkeys(row[5] for row in rows if row[5] > 0))
        result = {'gates': len(gates), 'gate_times_s': gates, 'first_grass_tick': grass_tick, 'gears': gears,
                  'steer_ticks': sum(abs(row[4]) > .001 for row in rows), 'throttle_ticks': sum(row[8] > 0 for row in rows),
                  'brake_ticks': sum(row[9] > 0 for row in rows), 'clutch_ticks': sum(row[10] > 0 for row in rows),
                  'handbrake_ticks': sum(row[11] and row[12] > 0 for row in rows),
                  'peak_speed_kmh': max(row[3] for row in rows) * 3.6}
        missed_split = False
        if self.split_limit is not None:
            gate, limit = self.split_limit['gate'], self.split_limit['max_s']
            split = gates[gate - 1] if gate <= len(gates) else None
            missed_split = split is None or split >= limit
            result['protected_split'] = dict(gate=gate, time_s=split, max_s=limit, passed=not missed_split,
                                             enforced=self.split_limit.get('enforce', False))
        if len(gates) == len(self.gates):
            result['finish_s'] = gates[-1]
        if self.sport:
            shifts = [path[0][5]] if path[0][5] > 0 else []
            shifts.extend(row[5] for row, old in zip(rows, path) if row[5] > 0 and row[5] != old[5])
            result['shift_sequence'] = shifts
            result['downshifts'] = sum(after < before for before, after in zip(shifts, shifts[1:]))
            result['native_clutch_ticks'] = sum(row[16] < .99 for row in rows)
            result['edge_steer_ticks'] = sum(abs(row[14]) > .001 for row in rows)
            result['edge_speed_ticks'] = sum(row[15] > .001 for row in rows)
            pedal_steps = [abs(b[8] - a[8]) + abs(b[9] - a[9])
                           for a, b in zip(path, rows)]
            result['pedal_travel'] = sum(pedal_steps)
            result['pedal_jumps'] = sum(delta > .10 for delta in pedal_steps)
            result['steer_jumps'] = sum(abs(b[7] - a[7]) > .025 for a, b in zip(path, rows))
        if grass_tick is not None:
            result['rejected'] = f'grass at tick {grass_tick}'
        elif 'finish_s' not in result:
            result['rejected'] = f'reached {len(gates)} of {len(self.gates)} gates'
        elif missed_split and self.split_limit.get('enforce', False):
            result['rejected'] = 'the protected pre-bridge split must be below the time limit'
        elif not self.sport and (len(gears) < 2 or not all(result[key] for key in (
                'steer_ticks', 'throttle_ticks', 'brake_ticks', 'clutch_ticks', 'handbrake_ticks'))):
            result['rejected'] = 'incomplete control exercise'
        else:
            result['time_s'] = result['finish_s']
        return result


def ordered_crossings(gates, release_xyz, rows):
    """Read the ordered forward crossings from contiguous native 16 ms poses."""
    if not gates:
        raise ValueError('no route gates')
    previous = planar(release_xyz)
    next_gate = 0
    times = []
    last_tick = None
    for index, row in enumerate(rows):
        tick = row['tick']
        if row['mission_step_ms'] != 16 or (last_tick is not None and tick != last_tick + 1):
            raise ValueError(f'incomplete native tick sequence at {tick}')
        if row['grass_wheels_mask']:
            raise ValueError(f'wheel touched grass at {tick}')
        current = planar(row['position_after_native'])
        fraction = crossing_fraction(gates[next_gate], previous, current)
        if fraction is not None:
            times.append((index + fraction) * .016)
            next_gate += 1
            if next_gate == len(gates):
                return times
        previous, last_tick = current, tick
    raise ValueError(f'reached {next_gate} of {len(gates)} ordered gates')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--game', required=True, help='configured running game folder or lab build')
    parser.add_argument('--finish', type=float, nargs=3, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    with closing(Game(args.game)) as game:
        result = survey(game, args.finish)
    with args.output.open('x', encoding='utf-8') as output:
        json.dump(result, output, indent=2, allow_nan=False)
    print(f'{result["build"]}: {result["finish_m"]:.2f} m, {len(result["gates"])} gates, '
          f'{len(result["asphalt_triangles"])} native asphalt triangles')
