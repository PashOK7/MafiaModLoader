"""Track a recorded native racing line with steering and a curvature speed envelope."""

from bisect import bisect_right
from dataclasses import dataclass
import math


def planar(vector):
    return vector[0], vector[2]


def clamp(value, low, high):
    return max(low, min(high, value))


def steering_input(angle_fraction, linearity=1.0):
    """Invert the game's normalized stick-to-wheel curve without cancellation near centre."""
    fraction = clamp(angle_fraction, -1., 1.)
    if not fraction or linearity == 1.:
        return fraction
    magnitude = abs(fraction)
    return math.copysign(2 * magnitude / (linearity + math.sqrt(linearity ** 2 + 4 * (1 - linearity) * magnitude)),
                         fraction)


def lerp(a, b, fraction):
    return tuple(x + (y - x) * fraction for x, y in zip(a, b))


class Line:
    """An open or closed XZ path parametrised in metres from its first point."""

    def __init__(self, points, *, closed=False):
        self.closed = closed
        raw = [points[0]]
        distance = [0.0]
        for p in [*points[1:], *([points[0]] if closed else [])]:
            step = math.dist(raw[-1], p)
            if step < .05:
                continue
            distance.append(distance[-1] + step)
            raw.append(p)
        if len(raw) < 4 or distance[-1] < 15:
            raise ValueError('reference line is too short')
        uniform = []
        count = max(5, math.ceil(distance[-1] / 2))
        for i in range(count + (not closed)):
            s = distance[-1] * i / count
            j = min(bisect_right(distance, s) - 1, len(raw) - 2)
            uniform.append(lerp(raw[j], raw[j + 1], (s - distance[j]) / (distance[j + 1] - distance[j])))
        n = len(uniform)
        self.points = [lerp(p, lerp(uniform[(i - 1) % n], uniform[(i + 1) % n], .5), .5)
                       if closed or 0 < i < n - 1 else p for i, p in enumerate(uniform)]
        if closed:
            self.points.append(self.points[0])
        self.distance = [0.0]
        for a, b in zip(self.points, self.points[1:]):
            self.distance.append(self.distance[-1] + math.dist(a, b))

    @property
    def length(self):
        return self.distance[-1]

    def point(self, s):
        s = s % self.length if self.closed else clamp(s, 0, self.length)
        j = min(bisect_right(self.distance, s) - 1, len(self.points) - 2)
        return lerp(self.points[j], self.points[j + 1],
                    (s - self.distance[j]) / (self.distance[j + 1] - self.distance[j]))

    def project(self, position, previous=None):
        """Restrict later projections to the nearby arc to keep adjacent straights distinct."""
        best = (math.inf, 0.0)
        for i, (a, b) in enumerate(zip(self.points, self.points[1:])):
            start = self.distance[i]
            if previous is not None and self.closed:
                start += round((previous - start) / self.length) * self.length
            if previous is not None and not previous - 12 <= start <= previous + 40:
                continue
            vx, vz = b[0] - a[0], b[1] - a[1]
            f = clamp(((position[0] - a[0]) * vx + (position[1] - a[1]) * vz) / (vx * vx + vz * vz), 0, 1)
            best = min(best, (math.dist(position, lerp(a, b, f)), start + f * math.hypot(vx, vz)))
        return best[1], best[0]

    def curvature(self, s):
        a, b, c = self.point(s - 6), self.point(s), self.point(s + 6)
        u, v = (b[0] - a[0], b[1] - a[1]), (c[0] - b[0], c[1] - b[1])
        product = math.hypot(*u) * math.hypot(*v) * math.dist(a, c)
        return 2 * (u[0] * v[1] - u[1] * v[0]) / product if product > .01 else 0.0


def native_line(reference):
    if not reference['complete']:
        raise ValueError('a complete native reference lap is required')
    rows = reference['samples']
    start = next(i for i in range(1, len(rows)) if rows[i]['gate'] == 1 and rows[i - 1]['gate'] == 0)
    # The capture starts at an arbitrary gate. Rotate a complete cycle at its first transition.
    transitions = [i for i in range(1, len(rows)) if rows[i]['gate'] != rows[i - 1]['gate']]
    a, b = transitions[0], transitions[len(reference['gates'])]
    cycle = rows[a:b]
    if math.dist(planar(rows[a]['pos']), planar(rows[b]['pos'])) > 12:
        raise ValueError('the pacer used substantially different lines at the lap join')
    line = Line([planar(row['pos']) for row in cycle], closed=True)
    finish, error = line.project(planar(rows[start]['pos']))
    if error > 8:
        raise ValueError('the reference finish crossing is off the recorded line')
    return line, finish


@dataclass(frozen=True)
class Command:
    progress: float
    error: float
    steer: float
    throttle: float
    brake: float
    target_speed: float


@dataclass(frozen=True)
class VehicleGeometry:
    wheelbase_m: float
    track_m: float
    wheel_offsets: tuple = ()

    def preview(self, speed):
        return clamp(4.3 * self.wheelbase_m + .45 * speed, 10, 23)


def read_vehicle_geometry(game, car):
    """Measure axle spacing from the current car's own wheel frames and native body axes."""
    centres = [game.call('frame', addr=wheel['frame_address'])['pos'] for wheel in car['wheels']]
    if len(centres) < 4:
        raise ValueError('too few native wheel frames')

    def coordinates(axis):
        normal = car['body'][axis]
        return [sum((p - origin) * direction for p, origin, direction in zip(point, car['pos'], normal))
                for point in centres]

    fore, side = coordinates('forward'), coordinates('right')
    geometry = VehicleGeometry(max(fore) - min(fore), max(side) - min(side), tuple(zip(fore, side)))
    if not (1 < geometry.wheelbase_m < 12 and .6 < geometry.track_m < 4):
        raise ValueError(f'invalid native wheel geometry {geometry}')
    return geometry


def command(line, car, geometry, previous=None, *, speed_limit=18.0, corner_accel=4.0, preview_scale=1.0):
    pos = planar(car['pos'])
    progress, error = line.project(pos, previous)
    speed = max(0.0, car['speed'])
    target = line.point(progress + geometry.preview(speed) * preview_scale)
    dx, dz = target[0] - pos[0], target[1] - pos[1]
    rx, rz = planar(car['body']['right'])
    curvature = 2 * (dx * rx + dz * rz) / max(1, dx * dx + dz * dz)
    steer = clamp(math.atan(geometry.wheelbase_m * curvature) / max(.1, car['steer_max']), -1, 1)
    # Back-propagate braking from tight bends rather than waiting until the car enters them.
    envelope = []
    for ahead in range(0, 65, 4):
        bend = abs(line.curvature(progress + ahead))
        bend_speed_sq = min(speed_limit ** 2, corner_accel / max(bend, .001))
        envelope.append(bend_speed_sq + 2 * 3.0 * max(0, ahead - speed * .18))
    target_speed = math.sqrt(min(envelope))
    delta = target_speed - speed
    return Command(progress, error, steer, clamp(delta * .35, 0, 1), clamp(-delta * .48, 0, 1), target_speed)
