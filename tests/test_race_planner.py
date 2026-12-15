"""Offline checks for the closed-loop steering and finish-bound forecast."""

from dataclasses import replace
from pathlib import Path
import math
import sys
import unittest

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from race_planner import (AsphaltRoad, EDGE_M, Planner, advance_pose, audit_full_drive, audit_native_forecasts,
                          planar_rotation_centre, sample_rollout, tracking_angle)
from race_powertrain import Powertrain, RolloutPower
from race_contact_dynamics import (ContactChassis, RoadContactMesh, cached_road_hit, native_powered_tyre_force, native_speed,
                                   native_travel, powered_tyre_force, suspension_load, suspension_support,
                                   wheel_contact_velocity)
from race_contact_rollout import ContactRollout, WheelContacts, WheelRoughness, WheelSetup
from race_native_pose import advance_body_pose, wheel_rolling_directions
from race_steering import Line, VehicleGeometry, steering_input
from race_vehicle_dynamics import (ChassisDrive, Drivetrain, Engine, PoseResponse, Steering, VehicleDynamics,
                                   body_rotation, cornering_drag, lateral_rates, tyre_slip_response)

sys.path.append(str(Path(__file__).resolve().parent / 'game'))
from contact_rollout import read_asphalt_tyres, TYRE_SURFACE_ROW
from search_bolt_braking import overlay_edits
from survey_bolt_route import LongRoute


class SportQualificationTests(unittest.TestCase):
    def test_legacy_split_target_reports_a_miss_without_rejecting_the_finish(self):
        route = LongRoute.__new__(LongRoute)
        route.gates = [dict(centre_xz=[0., z], forward_xz=[0., 1.], bounds_m=[-1., 1.])
                       for z in (0., 2.)]
        route.sport = True
        route.split_limit = dict(gate=1, max_s=.005)
        path = [[0., 0., z, 8., 0., 1, 0, 0., 0., 0., 0., False, 0., 1, 0., 0., 1.]
                for z in (-1., 1., 3.)]
        result = route.result(path)
        self.assertEqual(result['time_s'], .024)
        self.assertFalse(result['protected_split']['passed'])
        self.assertFalse(result['protected_split']['enforced'])
        route.split_limit['enforce'] = True
        self.assertIn('rejected', route.result(path))
        path[-1][6] = 4
        route.split_limit['enforce'] = False
        self.assertIn('grass', route.result(path)['rejected'])

    def test_coasting_can_qualify_but_native_grass_contact_cannot(self):
        route = LongRoute.__new__(LongRoute)
        route.gates = [dict(centre_xz=[0., 0.], forward_xz=[0., 1.], bounds_m=[-1., 1.])]
        route.split_limit = None
        route.sport = True
        # A single-gear coast across one gate, with the native route trace layout.
        before = [0., 0., -1., 8., 0., 1, 0, 0., 0., 0., 0., False, 0., 1, 0., 0., 1.]
        after = before.copy()
        after[2] = 1.
        self.assertEqual(route.result([before, after])['time_s'], .008)
        after[6] = 4
        self.assertEqual(route.result([before, after])['rejected'], 'grass at tick 1')
        after[6] = 0
        route.sport = False
        self.assertEqual(route.result([before, after])['rejected'], 'incomplete control exercise')


class NativeTyreCalibrationTests(unittest.TestCase):
    def test_selects_the_wheel_type_before_reading_the_asphalt_collider_row(self):
        def surface(material, force, smoothness, locked, longitudinal, lateral, rolling):
            values = [0.] * 22
            for field, value in zip((0, 1, 2, 5, 8, 10),
                                    (force, smoothness, locked, longitudinal, lateral, rolling), strict=True):
                values[field] = value
            return TYRE_SURFACE_ROW.pack(material, *values)

        dry_front = surface(1, 10000., .14, .7, 1.2, .9, .01)
        dry_rear = surface(1, 12000., .15, .8, 2., 1.6, .02)
        wet = surface(2, 8000., .2, .6, .9, .65, .02)
        tables = {0x5000: dry_front + wet, 0x6000: wet + dry_rear}
        columns = {
            0x63d9c8: [0x2000],
            0x2000 + 40 * 2 + 0x24: [0x3000],
            0x2000 + 40 * 3 + 0x24: [0x4000],
            0x3004: [0x5000, 0x5000 + len(tables[0x5000])],
            0x4004: [0x6000, 0x6000 + len(tables[0x6000])],
            0x10ac: [2],
            0x11ac: [3],
            0x1120: [8],
            0x1220: [8],
        }
        class Game:
            build = '1.2'

            def tool(self, method, addr, size, **params):
                address = int(addr, 16)
                if params['as'] == 'u8':
                    return {'value': list(tables[address][:size])}
                return {'value': columns[address]}

        np.testing.assert_allclose(read_asphalt_tyres(Game(), [0x1000, 0x1100]),
                                   [(.01, 1.2, .9, 10000., .14, .7), (.02, 2., 1.6, 12000., .15, .8)])


class SpatialPolicyTests(unittest.TestCase):
    def test_overlay_merges_boundaries_that_are_equal_in_the_native_fixture(self):
        base = [[510., 520.846, .8, 0., False, 0., 0., 0.],
                [520.846, 525., .6, 0., False, 0., 0., 0.]]
        shift = [[520.8460062915761, 526., -1., 0., False, 0., 0., 0., 2]]
        result = overlay_edits(base, shift)
        self.assertEqual(len(result), 3)
        self.assertEqual(result[0][1], result[1][0])
        self.assertEqual(result[1][2:], [.6, 0., False, 0., 0., 0., 2])
        self.assertTrue(all(np.float32(row[0]) < np.float32(row[1]) for row in result))


class TrackingTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        line = Line([(0, 0), (0, 35), (0, 70), (0, 100)])
        pavement = np.array([[[-4, -1], [4, -1], [-4, 102]],
                             [[4, 102], [-4, 102], [4, -1]]], dtype=float)
        wheels = ((1.6, -.8), (1.6, .8), (-1.6, -.8), (-1.6, .8))
        cls.planner = Planner(AsphaltRoad(line, pavement), VehicleGeometry(3.2, 1.6, wheels),
                              60, 88, 0, 36, 15, .55)

    def test_native_speed_and_travel_round_in_their_own_order(self):
        velocity = np.array([-13.28473854, -20.28590202, -1.18834639], dtype=np.float32)
        self.assertEqual(native_speed(velocity).view(np.uint32).item(), 1103247628)
        self.assertEqual(native_travel(velocity, .016).view(np.uint32).item(), 1053221466)
        self.assertEqual(native_speed([.00005, 0., 0.]).item(), 0.)

    def test_native_road_ray_normalizes_the_plane_in_xyz_order(self):
        plane = np.array([.03158438205718994, .9987943172454834, -.03758066147565842, 0.], dtype=np.float32)
        triangle = np.array([[-2., 0., -2.], [2., 0., -2.], [0., 0., 2.]])
        triangle[:, 1] = -(triangle[:, 0] * plane[0] + triangle[:, 2] * plane[2]) / plane[1]
        road = RoadContactMesh(triangle[None], -plane[None])
        point, normal = road.intersect_native([[0., 1., 0.]], [0., 1., 0.], [2.])
        np.testing.assert_array_equal(point[0], [0., 0., 0.])
        np.testing.assert_array_equal(normal[0].view(np.uint32), [1023499937, 1065332990, 3172593199])

    def test_native_dry_tyre_reproduces_a_measured_front_wheel_force(self):
        rolling = [-.5784119963645935, .04308178275823593, .8146063089370728]
        velocity = [-15.672046661376953, 1.1125603914260864, 20.451156616210938]
        resistance = np.float32(.02) / np.float32(.39897727966308594)
        force = native_powered_tyre_force(velocity, rolling, 2508.78759765625, 0., resistance,
                                         5017.5751953125, 4139.49951171875, .13962623)
        np.testing.assert_array_equal(force.view(np.uint32), [1147170564, 3237646052, 1139915721])

    def test_native_wheel_angles_batch_matches_independent_contact_directions(self):
        axes = np.eye(3, dtype=np.float32)
        normals = np.array([[0., 1., 0.], [.06, .998, 0.], [0., 1., 0.], [0., 1., 0.]], dtype=np.float32)
        steered = np.array([True, True, False, False])
        sides = np.array([-1., 1., -1., 1.])
        angles = np.array([-.09, -.0001, 0., .021, .13], dtype=np.float32)
        for build in ('1.0', '1.2'):
            def rolling(values):
                outside = values[..., None] * sides < 0.
                return wheel_rolling_directions(axes, axes, normals, values, steered, outside, .69, .25, build)

            batch = rolling(angles)
            np.testing.assert_array_equal(batch, np.array([rolling(angle) for angle in angles]))
            np.testing.assert_array_equal(batch[:, 2:], np.broadcast_to(batch[0, 2:], (len(angles), 2, 3)))
            self.assertFalse(np.array_equal(batch[0, :2], batch[-1, :2]))

    def test_native_motor_rotation_uses_current_wheel_grip(self):
        engine = Engine((800., 2600., 3800., 4600., 4800.), (239., 400., 400., 278.67334, 150.),
                        .8999999761581421, 400., 500., 7581.06689453125, .2181025, 1., (12., 12.))
        rpm, speed, gear, ratio = 60 * 1.6905794143676758, .10169060528278351, 1, 287.21325432738826
        motor = engine.native_crank_moment(rpm, 1.)
        args = rpm, speed, gear, ratio, motor, .23899999260902405, .016
        advanced = engine.native_advance(*args, np.float32(7693.9326171875), launch=True)
        self.assertEqual(np.float32(advanced / 60).view(np.uint32), 1073862181)
        self.assertGreater(engine.native_advance(*args, np.float32(0), launch=True), advanced)

    def test_native_clutch_changes_branch_at_two_metres_per_second(self):
        engine = Engine((800., 2600., 3800., 4600., 4800.), (239., 400., 400., 278.67334, 150.),
                        .9, 400., 500., 7555.9697, .2181025, 1., (12., 12., 6., 3.8))
        rpm, ratio = 3473.314, 143.60662716369413
        boundary = rpm / ratio - 2
        speeds = boundary + np.array([.0002, -.0002])
        slip = engine.native_slip_speed(rpm, speeds, 2, ratio)
        np.testing.assert_array_equal(slip > 2., [False, True])
        np.testing.assert_array_equal(engine.native_wheel_torque(rpm, speeds, 2, ratio, 1., 1.), [2400., 3000.])

    def test_native_launch_rounds_half_moment_in_shaft_units(self):
        engine = Engine((800.0000381469728, 2600.000152587891, 3800.000152587891, 4600.000305175781, 4800.000457763672),
                        (239., 400., 400., 278.67334, 150.), .9, 400., 500., 7581., .2181025, 1., (12., 12.))
        drive = Drivetrain((287.21325432738826,) * 2, 4., 1.43, 1., engine,
                           launch_rpm=(800.0000381469728, 2500.0000762939453), launch_crank_rpm=2600.000152587891)
        rpm = 13.524630546569824 * 60
        active, latch, coupling = drive.native_launch_coupling(rpm, .969592809677124,
                                                             engine.native_crank_moment(rpm, 1.), 0., True)
        self.assertTrue(active)
        self.assertEqual(latch, 0.)
        self.assertEqual(coupling.view(np.uint32), 1047906700)

    def test_chassis_uses_the_hub_for_the_tyre_moment(self):
        chassis = ContactChassis(10., np.full(3, .1), np.array([0., -100., 0.]),
                                 0., np.zeros(2), np.zeros((2, 3)))
        velocity, angular = chassis.step(np.zeros(3), np.zeros(3), np.eye(3), np.zeros(3), np.zeros(3),
                                         0., np.zeros(3), np.array([[0., -1., 0.]]),
                                         np.array([[0., -.5, 0.]]), np.array([[0., 100., 0.]]),
                                         np.array([[0., 0., 10.]]), np.array([100.]), .02)
        np.testing.assert_allclose(velocity, [0., 0., .02])
        np.testing.assert_allclose(angular, [.01, 0., 0.])

    def test_native_pose_rounds_the_world_pivot_before_adding_displacement(self):
        origin = np.array([1500., 11.75, -987.6])
        offset = np.array([.03, .46, -.02])
        position, centre, _ = advance_body_pose(origin, origin + offset, np.eye(3),
                                               np.array([.04, .02, .035]), np.array([.015, .081, -.043]),
                                               .016, offset, keeps_small_rotations=True)
        np.testing.assert_array_equal(position.view(np.uint32), [0x44bb8007, 0x413c013f, 0xc476e65c])
        np.testing.assert_array_equal(centre, np.array([1500.030517578125, 12.210320472717285,
                                                        -987.6194458007812], dtype=np.float32))

    def test_wheel_force_uses_hub_velocity_and_contact_plane(self):
        up = np.array([0., 1., 0.])
        normal = np.array([[0., .8, .6]])
        velocity = wheel_contact_velocity(np.array([0., 1., 3.]), np.array([0., -.25, 0.]),
                                          np.array([[1., -.5, 2.]]), normal)
        np.testing.assert_allclose(velocity, [[.5, -.96, 1.28]], atol=1e-10)
        support = suspension_support(np.array([80.]), normal, up)
        np.testing.assert_allclose(support, [[0., 80., 60.]])

        force = powered_tyre_force(np.array([[1., 0., 3.]]), np.array([[0., 0., 1.]]),
                                   np.array([100.]), np.array([200.]), .02, np.array([100.]),
                                   np.array([50.]), .14)
        np.testing.assert_allclose(force, [[-49.990003, 0., -1.999600]], atol=1e-6)

    def test_suspension_uses_the_slope_under_each_wheel(self):
        surface = RoadContactMesh(np.array([[[0., 0., 0.], [0., 0., 2.], [2., 0., 0.]],
                                            [[2., 0., 0.], [2., 0., 2.], [4., .4, 0.]]]))
        mounts = np.array([[.8, 1., .2], [2.8, 1., .2], [5., 1., .2], [.8, 3., .2]])
        points, normals = surface.intersect(mounts, np.array([0., 1., 0.]), 1.5)
        np.testing.assert_allclose(points[:2], [[.8, 0., .2], [2.8, .16, .2]])
        np.testing.assert_allclose(normals[:2], [[0., 1., 0.], [-.2 / math.hypot(1, .2), 1 / math.hypot(1, .2), 0.]])
        self.assertTrue(np.isnan(points[2:]).all())

    def test_suspension_respects_the_stored_collision_plane(self):
        triangles = np.array([[[0., 0., 0.], [0., 0., 2.], [2., 0., 0.]]])
        surface = RoadContactMesh(triangles, np.array([[0., -2., 0., .0008]]))
        points, normals = surface.intersect(np.array([[.5, 1., .5]]), np.array([0., 1., 0.]), 1.5)
        np.testing.assert_allclose(points, [[.5, .0004, .5]])
        np.testing.assert_allclose(normals, [[0., 1., 0.]])

    def test_cached_contact_accepts_previous_plane_within_reach_on_either_side(self):
        mounts = np.array([[128., 8.5, -1024.], [128., 7.75, -1024.], [128., 9.25, -1024.]], dtype=np.float32)
        previous = np.array([128., 8., -1024.], dtype=np.float32)
        normal = np.array([0., 1., 0.], dtype=np.float32)
        ray = np.array([0., -1., 0.], dtype=np.float32)
        hits, accepted = cached_road_hit(mounts, previous, normal, ray)
        np.testing.assert_array_equal(hits, np.broadcast_to(previous, mounts.shape))
        np.testing.assert_array_equal(accepted, [True, True, False])

    def test_suspension_uses_the_previous_collision_sample_for_damping(self):
        length = np.array([.15, .17, .15])
        force = suspension_load(length, .16, .33, 21000., 1200., 2400., .016,
                                resolved_normal_impact=np.array([False, False, True]))
        np.testing.assert_allclose(force, [4530., 1860., 3780.])

    def test_roughness_advances_known_phase_and_expires_after_cycle_end(self):
        roughness = WheelRoughness(np.array([2., 2., 2., 2.]), np.ones(4),
                                   np.array([.01, -.01, .02, -.02]), np.array([1., 1.75, 2.75, 2.875]))
        advanced, offset = roughness.advance(np.array([0., 0., .02, -.02]), .25)
        np.testing.assert_allclose(offset, [0., -.01, .02, 0.])
        np.testing.assert_allclose(advanced.travel_m, [1.25, 2., 3., 0.])
        np.testing.assert_array_equal(np.isfinite(advanced.flat_m), [True, True, True, False])
        advanced, offset = advanced.advance(offset, .25)
        np.testing.assert_allclose(offset, [0., -.01, 0., 0.])

    def test_contact_rollout_advances_the_wheel_cache_from_predicted_pose(self):
        road = RoadContactMesh(np.array([[[-5., 0., -10.], [5., 0., -10.], [-5., 0., 50.]],
                                         [[5., 0., -10.], [5., 0., 50.], [-5., 0., 50.]]]))
        engine = Engine((800., 2600., 4800.), (239., 400., 150.), .9, 400., 500., 7500., .2, 1., (0., 12.))
        drivetrain = Drivetrain((0., 287.), 4., 1.43, 1., engine, ChassisDrive(400., .25, 0., 0.))
        steering = Steering(40., .8, .4, .002, .004, .001, .003, False)
        dynamics = VehicleDynamics(steering, drivetrain, None, 0)
        power = Powertrain(4800., drivetrain)
        power.observe(0., 5., 1, 1435., 0., clutch=1.)
        chassis = ContactChassis(400., np.full(3, .001), np.array([0., -4000., 0.]), 0., np.zeros(2), np.zeros((2, 3)))
        mounts = np.array([[-.8, 0., 1.], [.8, 0., 1.], [-.8, 0., -1.], [.8, 0., -1.]])
        setup = WheelSetup(mounts, np.full(4, .25), np.full(4, .35), np.full(4, 10000.),
                           np.full(4, 1200.), np.full(4, 2400.), np.array([False, False, True, True]),
                           np.array([True, True, False, False]), .25, .02, 2., 1.65, 10000., .14)
        contacts = WheelContacts(mounts, mounts + [0., .25, 0.], np.tile([0., 1., 0.], (4, 1)),
                                 np.tile([0., 0., 1.], (4, 1)), np.tile([0., 0., 5.], (4, 1)),
                                 np.full(4, .25), np.full(4, 1000.), np.zeros(4), np.zeros((4, 3)))
        position = np.array([0., .5, 0.])
        model = ContactRollout(road, chassis, setup, contacts, dynamics, power, 1, position, position,
                               np.eye(3), np.array([0., 0., 5.]), np.zeros(3), 5., 0.)
        for _ in range(10):
            model.step(0., 1., 0, .016)
        self.assertGreater(model.position[2], .8)
        self.assertGreater(model.power.speed[0], 5.)
        np.testing.assert_allclose(model.contacts.ground[:, 1], 0., atol=1e-9)
        self.assertTrue(np.all(model.contacts.ground[:, 2] - mounts[:, 2] > .8))

        cached = replace(contacts, ground=mounts + [0., .003, 0.], hubs=mounts + [0., .253, 0.],
                         velocity=np.zeros((4, 3)))
        power.observe(0., 0., 1, 0., 0., clutch=0.)
        parked = ContactRollout(road, chassis, setup, cached, dynamics, power, 1, position, position,
                                np.eye(3), np.zeros(3), np.zeros(3), 0., 0.)
        parked.step(0., 1., 0, .016)
        np.testing.assert_allclose(parked.contacts.ground[:, 1], .003, atol=1e-9)
        displacement = parked.contacts.travel_since_ray.copy()
        displacement[0] = [0., 0., .051]
        parked.contacts = replace(parked.contacts, travel_since_ray=displacement)
        parked.roughness = WheelRoughness(np.zeros(4), np.ones(4), np.full(4, .01), np.zeros(4))
        parked.step(0., 1., 0, .016)
        np.testing.assert_allclose(parked.contacts.ground[:, 1], 0., atol=1e-9)
        np.testing.assert_array_equal(parked.contacts.travel_since_ray, 0.)
        np.testing.assert_allclose(parked.contacts.active_offset, .01)
        np.testing.assert_allclose(np.linalg.norm(parked.contacts.hubs - parked.contacts.ground, axis=1), .25)
        parked.step(0., 1., 0, .016)
        np.testing.assert_allclose(np.linalg.norm(parked.contacts.hubs - parked.contacts.ground, axis=1), .26)

        parked.dynamics = replace(parked.dynamics, keeps_small_rotations=True)
        parked.steer_angle = .0002
        parked.step(0., 1., 0, .016)
        np.testing.assert_allclose(parked.contacts.rolling[:2], parked.contacts.rolling[2:])
        parked.steer_angle = .000903
        parked.step(0., 1., 0, .016)
        np.testing.assert_allclose(parked.contacts.rolling[1], parked.contacts.rolling[3])
        parked.steer_angle = .000677
        parked.step(0., 1., 0, .016)
        self.assertGreater(np.linalg.norm(parked.contacts.rolling[1] - parked.contacts.rolling[3]), .0006)
        parked.steer_angle = .002
        parked.step(0., 1., 0, .016)
        self.assertGreater(np.linalg.norm(parked.contacts.rolling[0] - parked.contacts.rolling[2]), .001)

    def test_asphalt_elevation_interpolates_the_uphill_mesh(self):
        base = self.planner.road
        triangles = base.triangles
        road = AsphaltRoad(base.line, triangles, 10. + .05 * triangles[..., 1] + .02 * triangles[..., 0])
        self.assertAlmostEqual(road.elevation([-4., 30.]), 11.42)
        self.assertAlmostEqual(road.elevation([2., 60.]), 13.04)
        self.assertIsNone(road.elevation([5., 30.]))
        np.testing.assert_allclose(road.grade, .05)

    def test_analog_steering_inverts_the_native_curve(self):
        for linearity in (0., .5, 1.):
            steering = Steering(40., .8, .4, .002, .004, .001, .003, True, linearity)
            for desired in (-1., -.2, -1e-10, 0., .2, 1.):
                command = steering_input(desired, linearity)
                lock = steering.lock(20.)
                target = steering.target(command, lock)
                self.assertAlmostEqual(target, desired * lock)
                self.assertEqual(steering.advance(0., target, 20., .016), target)
                native_target = steering.native_target(command, 20.)
                self.assertAlmostEqual(float(native_target), desired * lock)
                self.assertEqual(steering.native_advance(0., native_target, 20., .016), native_target)

    def test_native_primary_steering_uses_the_lock_and_rate_at_different_speeds(self):
        steering = Steering(52.7757568359375, .6981316804885864, .3490658402442932,
                            .6981316804885864, 1.3962633609771729, .1745329201221466, 1.3962633609771729, False)
        speed_before, speed_after = .025441421195864677, .050305385142564774
        target = steering.native_target(.1369468867778778, speed_before)
        angle = steering.native_advance(0., target, speed_after, .016)
        self.assertEqual(angle.view(np.uint32).item(), 1010229591)
        self.assertNotEqual(steering.native_advance(0., target, speed_before, .016), angle)

    def test_steering_is_identical_in_scalar_and_batch_calls(self):
        origin = np.zeros(2)
        targets = np.array([[-2., 15.], [0., 15.], [2., 15.]])
        angles = tracking_angle(origin, targets, 0., 0., 3.2, .8, .55)
        self.assertLess(angles[0], 0)
        self.assertAlmostEqual(angles[1], 0)
        self.assertGreater(angles[2], 0)
        for target, angle in zip(targets, angles):
            self.assertEqual(tracking_angle(origin, target, 0., 0., 3.2, .8, .55), angle)

    def test_previous_controls_hold_until_the_next_tick(self):
        model = Powertrain(4000.)
        model.observe(0., 15., 2, 3100., 0.)
        model.throttle, model.brake = 1, 0
        rollout = RolloutPower(model, 15., 4, 1)
        target, grade = np.array([25.]), np.zeros(1)
        rollout.step(target, grade, .016, held=(1., 0., 0))
        self.assertEqual(rollout.selected[0], 2)
        self.assertEqual(rollout.brake[0], 0.)
        rollout.step(target, grade, .016, held=(0., 1., 1))
        self.assertEqual(rollout.selected[0], 3)
        self.assertEqual(rollout.gear[0], 2)
        self.assertGreater(rollout.brake[0], 0.)

    def test_steering_command_reaches_the_force_loop_through_the_wheel_cache(self):
        steering = Steering(40., .8, .4, .002, .004, .001, .003, True)
        response = PoseResponse(29., 30., 20., 24.)
        dynamics = VehicleDynamics(steering, Drivetrain((0., 120.), 4., 1., 1.), None, 0, response)
        base = self.planner
        planner = Planner(base.road, base.geometry, 60, 88, 0, 36, 15, .55, dynamics=dynamics)
        phases = ((.016, (.5, 0., 0., 0)),) * 3
        steps = []
        planner.simulate_tracking(np.array([0]), np.zeros(2), 0., 20., 0., 0., 0., 0., .55,
                                  phases=phases, record_steps=steps, seconds=.048, check_clearance=False)
        headings = [step[2] for step in steps]
        np.testing.assert_array_equal(headings[:3], [0., 0., 0.])
        self.assertGreater(headings[3], 0.)

    def test_rollout_checks_the_observed_pose_until_the_timing_finish(self):
        planner = self.planner
        position = np.array([2.9, 79.])
        trial = (np.array([0]), position, 79., 20., .38, 0., .18, .36, .55)
        forecast, clearance, _, _ = planner.simulate_tracking(*trial)
        np.testing.assert_array_equal(forecast[0, 0], position)
        self.assertLess(clearance[0], EDGE_M)
        before = planner.finish
        try:
            planner.finish = 80
            _, clearance, _, _ = planner.simulate_tracking(*trial)
            self.assertGreaterEqual(clearance[0], EDGE_M)
        finally:
            planner.finish = before

    def test_native_audit_uses_the_exact_anchor_and_signed_error(self):
        def sample(tick, step, position):
            return {'tick': tick, 'mission_step_ms': step, 'position_after_native': position,
                    'forward_after_native': [0, 0, 1], 'after_native': {'velocity': [0, 0, 10]}}

        root = ([0, 0, 0], [0, 0, 10])
        rows = [sample(17, 16, root[0]), sample(18, 40, [.04, 0, .4]), sample(19, 60, [.1, 0, 1])]
        forecast = np.array([[0, 0], [0, 1]])
        anchor = tuple(root[0]), tuple(root[1])
        missing = (0, 0, .0001), anchor[1]
        audit = audit_native_forecasts([(anchor, 0, forecast), (missing, 0, forecast)], rows)
        self.assertEqual((audit['matched'], audit['unmatched'], audit['samples']), (1, 1, 2))
        self.assertEqual(audit['worst_lateral']['observed_tick'], 19)
        self.assertAlmostEqual(audit['worst_lateral']['lateral_m'], -.1)
        self.assertAlmostEqual(audit['horizons_s']['0.1']['longitudinal_max_m'], 0)
        rows[2]['wheel_contacts_x_y_z'] = [[-.7, 0, 2.5], None]
        footprints = np.array([[[-.8, 1.5], [.8, 1.5]], [[-.8, 2.5], [.8, 2.5]]])
        wheels = audit_native_forecasts([(anchor, 0, forecast)], rows, wheel_paths=[footprints])['horizons_s']['0.1']
        self.assertEqual(wheels['wheel_samples'], 1)
        self.assertAlmostEqual(wheels['wheel_lateral_p95_m'], .1)
        self.assertAlmostEqual(wheels['wheel_longitudinal_p95_m'], 0)
        for row, selected, effective in zip(rows, (1, 2, 2), (1, 1, 2)):
            row.update(gear=selected, gear_effective=effective)
        engagements = audit_native_forecasts([(anchor, 0, forecast)], rows)['gear_engagements']
        self.assertEqual(engagements, [{'gear': 2, 'selected_tick': 18, 'effective_tick': 19, 'delay_ms': 60}])
        later = tuple(rows[1]['position_after_native']), anchor[1]
        changed = audit_native_forecasts([(anchor, 0, forecast), (later, 1, forecast)], rows)
        self.assertEqual(changed['horizons_s']['0.1']['changed_line_samples'], 1)

    def test_yaw_impulse_does_not_rotate_the_linear_velocity(self):
        heading, slip, rotation = advance_pose(.2, .1, .5, -.5, 4., .05)
        self.assertAlmostEqual(rotation, .7)
        self.assertAlmostEqual(heading, .235)
        self.assertAlmostEqual(heading + slip, .3)

    def test_native_small_rotation_uses_the_composed_float_quaternion(self):
        dt = .016
        heading, lean, pitch = body_rotation(0., 0., 0., 0., .02, dt)
        np.testing.assert_array_equal((heading, lean, pitch), (0., 0., 0.))
        heading, lean, pitch = body_rotation(0., 0., 0., 0., .02, dt, keeps_small_rotations=True)
        np.testing.assert_allclose((heading, lean, pitch), (.02 * dt, 0., 0.), atol=1e-9)

        # Two separately rounded unit scalars can discard a combined turn over 0.00049 rad.
        heading, lean, pitch = body_rotation(0., 0., np.array([.024, .04]), 0., .024, dt)
        np.testing.assert_allclose(heading, [0., .024 * dt], atol=1e-9)
        np.testing.assert_allclose(lean, [0., .04 * dt], atol=1e-9)
        np.testing.assert_allclose(pitch, [0., -.04 * .024 * dt ** 2], atol=1e-9)

    def test_native_audit_moves_with_post_impulse_velocity_and_uses_explicit_slip(self):
        velocities = ([0, 0, 6], [1, 0, 5], [2, 0, 10])
        positions = ([0, 0, 0], [.04, 0, .2], [.16, 0, .8])
        rows = [
            {'tick': tick, 'mission_step_ms': 50, 'vehicle_step_s': step,
             'position_after_native': position, 'forward_after_native': [0, 0, 1],
             'after_native': {'velocity': velocity}, 'gear': 1, 'rpm': 900}
            for tick, (step, position, velocity) in enumerate(zip((.05, .04, .06), positions, velocities))
        ]
        anchor = tuple(positions[0]), tuple(velocities[0])
        forecast = np.array([[0., 0.], [0., .8]])
        power = np.array([[6., 900., 1.], [10., 900., 1.]])
        pose = np.array([[0., math.atan2(1, 5)], [0., math.atan2(1, 5)]])
        result = audit_native_forecasts([(anchor, 0, forecast)], rows, [power], poses=[pose])['horizons_s']['0.1']
        self.assertAlmostEqual(result['measured_speed_and_yaw_lateral_p95_m'], 0.)
        self.assertAlmostEqual(result['measured_velocity_lateral_p95_m'], 0.)
        self.assertAlmostEqual(result['measured_speed_lateral_p95_m'], .16)

    def test_native_audit_applies_rotation_about_the_mass_centre(self):
        centre = (0., .45, 0.)
        lean = .06
        shift = .45 * math.sin(lean)
        rows = [
            {'tick': tick, 'mission_step_ms': 100, 'vehicle_step_s': .1,
             'position_after_native': position, 'forward_after_native': [0, 0, 1], 'up_after_native': up,
             'after_native': {'velocity': [0, 0, 10]}, 'gear': 1, 'rpm': 900}
            for tick, (position, up) in enumerate([([0., 0., 0.], [0., 1., 0.]),
                                                   ([-shift, 0., 1.], [math.sin(lean), math.cos(lean), 0.])])
        ]
        forecast = np.array([[0., 0.], [-shift, 1.]])
        pose = np.zeros_like(forecast)
        power = np.array([[10., 900., 1.], [10., 900., 1.]])
        result = audit_native_forecasts([(((0, 0, 0), (0, 0, 10)), 0, forecast)], rows, [power],
                                        poses=[pose], rotation_centre=centre)['horizons_s']['0.1']
        self.assertAlmostEqual(result['measured_velocity_lateral_p95_m'], shift)
        self.assertAlmostEqual(result['measured_velocity_and_attitude_lateral_p95_m'], 0.)
        self.assertAlmostEqual(result['measured_speed_and_yaw_lateral_p95_m'], 0.)
        np.testing.assert_allclose(planar_rotation_centre(.0, lean, .0, centre), [shift, 0.], atol=1e-15)

    def test_full_drive_accumulates_error_without_reanchoring(self):
        rows = [
            {'mission_step_ms': 100, 'vehicle_step_s': .1,
             'position_after_native': [0., 0., distance], 'forward_after_native': [0., 0., 1.],
             'up_after_native': [0., 1., 0.], 'after_native': {'velocity': [0., 0., 10.]}}
            for distance in (1., 2., 3.)
        ]
        steps = [(dt, (0., 9. * dt), 0.) for dt in (0., .1, .2, .3)]
        result = audit_full_drive(rows, steps, (0., .45, 0.), self.planner.wheel_paths)
        self.assertAlmostEqual(result['forecast']['planar_finish_m'], .3)
        self.assertAlmostEqual(result['forecast']['longitudinal_finish_signed_m'], -.3)
        self.assertAlmostEqual(result['measured_state_reference']['planar_finish_m'], 0.)

    def test_rollout_responds_to_throttle_brake_grade_and_the_native_shift_policy(self):
        model = Powertrain(4000.)
        model.observe(0., 15., 2, 2600., 0.)
        model.acceleration = 1.
        model.throttle = 1.
        rollout = RolloutPower(model, 15., 4, 3)
        for _ in range(4):
            rollout.step(np.array([25., 25., 5.]), np.array([0., .07, 0.]), .1)
        self.assertGreater(rollout.speed[0], rollout.speed[1])
        self.assertGreater(rollout.speed[1], 15.)
        self.assertLess(rollout.speed[2], 15.)

        model.observe(.05, 15.1, 2, 3750., 0.)
        forecast = RolloutPower(model, 15.1, 4, 1)
        forecast.step(np.array([25.]), np.zeros(1), .1)
        self.assertEqual(model.request(1., 0., 4), 1)
        self.assertEqual(forecast.selected[0], 3)
        self.assertEqual(forecast.gear[0], 2)
        forecast.step(np.array([25.]), np.zeros(1), .1)
        self.assertEqual(forecast.gear[0], 2)
        forecast.step(np.array([25.]), np.zeros(1), .1)
        self.assertEqual(forecast.gear[0], 3)

        model.observe(.10, 15.2, 3, 3750., 0., effective=2)
        pending = RolloutPower(model, 15.2, 4, 1)
        self.assertEqual((pending.selected[0], pending.gear[0]), (3, 2))
        pending.step(np.array([25.]), np.zeros(1), .15)
        self.assertEqual(pending.gear[0], 2)
        pending.step(np.array([25.]), np.zeros(1), .05)
        self.assertEqual(pending.gear[0], 3)

    def test_native_actuators_start_from_the_observed_state(self):
        steering = Steering(40., .8, .4, 2., 4., 1., 3., False)
        self.assertAlmostEqual(steering.lock(20), .6)
        self.assertAlmostEqual(steering.advance(.1, .4, 20., .016), .124)
        self.assertAlmostEqual(steering.advance(.1, 0., 20., .016), .044)
        bolt = Steering(52.7757568359375, .69813168, .34906584, .69813168, 1.39626336, .17453292, 1.39626336, False)
        self.assertAlmostEqual(bolt.advance(.0472133346, .066806, 30.765522, .016), .0534997471, places=7)
        model = Powertrain(4000., Drivetrain((0., 250., 175., 120.), 4., 2., 1.))
        model.observe(0., 17., 3, 3100., 0., effective=2, clutch=.4)
        rollout = RolloutPower(model, 17., 3, 1)
        self.assertEqual(tuple(rollout.ratios), (0., 250., 175., 120.))
        rollout.step(np.array([25.]), np.zeros(1), .05)
        self.assertEqual(rollout.gear[0], 2)
        rollout.step(np.array([25.]), np.zeros(1), .05)
        self.assertEqual(rollout.gear[0], 3)
        self.assertEqual(rollout.clutch[0], 0.)
        rollout.step(np.array([25.]), np.zeros(1), .05)
        self.assertAlmostEqual(rollout.clutch[0], .1)

        response = PoseResponse(26., 38., 4.2, 4., high_speed=(32., 42., 4.7, 5.))
        slip, yaw = lateral_rates(.07, .03, -.01, 20., 3.3, response)
        mirror = lateral_rates(-.07, -.03, .01, 20., 3.3, response)
        np.testing.assert_allclose(mirror, (-slip, -yaw))

    def test_lateral_gain_interpolates_and_holds_the_calibrated_endpoints(self):
        response = PoseResponse(3., 10., 34., 38., high_speed=(24., 104., 42., 46.))
        np.testing.assert_allclose(response.gains(np.array([6., 10., 20., 30., 40.])),
                                   [[3., 3., 13.5, 24., 24.], [10., 10., 57., 104., 104.],
                                    [34., 34., 38., 42., 42.], [38., 38., 42., 46., 46.]])

    def test_tyre_force_preserves_small_transverse_speed_and_saturates_separately(self):
        slip = np.arcsin([-.04, .04, .20])
        np.testing.assert_allclose(tyre_slip_response(slip, 12.5, .14), [-.02, .02, .14])
        np.testing.assert_allclose(tyre_slip_response(slip, 37.5, .14), [-.04, .04, .14])

    def test_display_interpolates_motion_without_inventing_fractional_gears(self):
        clock = np.arange(26) * .064
        source = np.stack((clock * 20, clock * 3000, 1 + (clock >= .32), 1 + (clock >= .52)), axis=-1)[None]
        sample = sample_rollout(source, .064, linear_columns=2)
        np.testing.assert_allclose(sample[0, 5, :2], [10., 1500.])
        np.testing.assert_array_equal(sample[0, 5, 2:], [2., 1.])
        np.testing.assert_allclose(sample[0, -1], source[0, -1])

    def test_native_launch_transfers_half_moment_while_engine_spools(self):
        engine = Engine((800., 2500., 4800.), (239., 400., 150.), .9, 400., 500., 7500., .2, 1., (0., 12.))
        chassis = ChassisDrive(1575., .4, 0., .49)
        spec = Drivetrain((0., 287.), 4., 1.43, 1., engine, chassis, launch_rpm=(800., 2500.))
        model = Powertrain(4800., spec)
        model.observe(0., .01, 1, 500., 0., clutch=1.)
        rollout = RolloutPower(model, .01, 1, 1)
        rollout.step(np.array([30.]), 0., .016, held=(1., 0., 0))
        self.assertAlmostEqual(rollout.clutch[0], .239)
        self.assertAlmostEqual(rollout.rpm[0], 500. + .016 * 119.5 * 60 / (2 * math.pi * .9))
        self.assertAlmostEqual(rollout.speed[0], .01 + .016 * chassis.acceleration(119.5 * 12, .01))

        model = Powertrain(4800., spec)
        model.observe(0., 0., 1, 0., 0., clutch=0.)
        rollout = RolloutPower(model, 0., 1, 1)
        rollout.step(np.array([30.]), 0., .016, held=(1., 0., 0))
        # The first tyre impulse makes synchronous RPM positive before MotorRot.
        self.assertAlmostEqual(rollout.rpm[0], .016 * (239. + 119.5) * 60 / (2 * math.pi * .9))

    def test_launch_can_latch_on_a_higher_crank_threshold_than_its_synchronous_cutoff(self):
        engine = Engine((800., 2600., 4800.), (239., 400., 150.), .9, 400., 500., 7500., .2, 1., (0., 12.))
        chassis = ChassisDrive(1575., .4, 0., .49)
        spec = Drivetrain((0., 287.), 4., 1.43, 1., engine, chassis, launch_rpm=(800., 2500.), launch_crank_rpm=2600.)
        model = Powertrain(4800., spec)
        model.observe(0., 3.2, 1, 2515., 0., clutch=.389)
        rollout = RolloutPower(model, 3.2, 1, 1)
        rollout.step(np.array([30.]), 0., .016, held=(1., 0., 0))
        self.assertAlmostEqual(rollout.clutch[0], engine.torque(2515., 1.) / 1000.)
        self.assertGreater(rollout.rpm[0], 2515.)
        rollout.rpm[0] = 2616.
        rollout.step(np.array([30.]), 0., .016, held=(1., 0., 0))
        self.assertAlmostEqual(rollout.clutch[0], engine.torque(2616., 1.) / 500.)
        self.assertAlmostEqual(rollout.rpm[0], 2616.)

    def test_weak_clutch_preserves_engine_inertia_after_an_upshift(self):
        engine = Engine((800., 4000.), (200., 100.), .8, 300., 400., 8000., .1, 1., (0., 12., 6.))
        rpm = np.array([3800., 3800.])
        motor = engine.torque(rpm, np.ones(2))
        next_rpm = engine.advance(rpm, np.full(2, 20.), np.full(2, 2), np.full(2, 140.), motor,
                                  np.array([.05, .9]), .016)
        self.assertGreater(next_rpm[0], next_rpm[1])
        self.assertGreater(next_rpm[1], 2800.)

    def test_wheel_torque_during_partial_engagement(self):
        engine = Engine((800., 4000.), (200., 100.), .8, 300., 400., 8000., .1, 1., (0., 12., 6.))
        speed = np.array([5., 5., 5., 5.])
        rpm = (speed + np.array([0., 3., -3., 3.])) * 500
        torque = engine.wheel_torque(rpm, speed, np.ones(4, dtype=int), np.full(4, 500.), np.ones(4),
                                    np.array([.8, .8, .8, 0.]))
        self.assertGreater(torque[0], 0.)
        np.testing.assert_array_equal(torque[1:], [3840., -3840., 0.])
        chassis = ChassisDrive(1500., .4, .0003, .25)
        self.assertGreater(chassis.acceleration(torque[1], 5.), chassis.acceleration(torque[0], 5.))
        self.assertLess(chassis.acceleration(0., 20.), chassis.acceleration(0., 5.))

    def test_shift_torque_cut_does_not_create_a_positive_acceleration_residual(self):
        engine = Engine((800., 4800.), (400., 400.), .9, 400., 500., 6000., .2, 1., (0., 12., 6., 3.8))
        chassis = ChassisDrive(1500., .4, 0., .5)
        model = Powertrain(4800., Drivetrain((0., 287., 144., 91.), 4., 1.43, 1., engine, chassis))
        model.throttle = 1.
        speed, clutch = 17., 1.
        model.observe(0., speed, 3, 4000., 0., clutch=clutch)
        for tick in range(1, 33):
            previous = clutch
            clutch = 1. if tick < 24 else max(0., clutch - .125)
            speed += .016 * chassis.acceleration(.5 * (previous + clutch) * 500. * 3.8, speed)
            model.observe(tick * .016, speed, 3, 4000., 0., clutch=clutch)
        self.assertGreater(model.acceleration, 0.)
        np.testing.assert_allclose(RolloutPower(model, speed, 3, 1).residual, [0.], atol=1e-10)

    def test_native_shift_can_start_inside_a_pedal_hold(self):
        engine = Engine((800., 4000.), (200., 200.), .9, 300., 400., 8000., .1, 1., (0., 12., 6.))
        chassis = ChassisDrive(1500., .4, 0., .25)
        model = Powertrain(4000., Drivetrain((0., 240., 120.), 4., 2., 1., engine, chassis))
        model.observe(0., 16., 1, 3700., 0., clutch=1.)
        model.wait = .032
        rollout = RolloutPower(model, 16., 2, 1)
        rollout.step(np.array([30.]), 0., .064)
        self.assertEqual(rollout.selected[0], 2)
        self.assertEqual(rollout.gear[0], 1)
        self.assertAlmostEqual(rollout.clutch[0], 1. - 3 * .016 * 4)
        self.assertEqual(rollout.throttle[0], 1.)

    def test_cornering_loss_is_dissipative_in_both_directions(self):
        response = (22., 105., 14., 15.)
        self.assertEqual(cornering_drag(0., 0., 0., 30., 3.2, response), 0.)
        loss = cornering_drag(.06, .45, -.085, 30., 3.2, response)
        self.assertGreater(loss, .5)
        self.assertAlmostEqual(loss, cornering_drag(-.06, -.45, .085, 30., 3.2, response))


if __name__ == '__main__':
    unittest.main()
