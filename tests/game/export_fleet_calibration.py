"""Export a Rust/CUDA scene with native contact materials from the 1.2 lab."""

import argparse
import json
import math
from pathlib import Path
import pickle
from types import SimpleNamespace

import numpy as np

from bolt_fleet import BUILD, TRIAL_SEED, Fleet, Game, read_brake_model, read_shift_model
from bolt_pair import floats
from contact_rollout import read_asphalt_tyres, read_tyre_coefficients, snapshot
from export_rust_rollout import export
from improve_bolt import Schedule
from race_steering import read_vehicle_geometry
from race_vehicle_dynamics import read_dynamics
from replay_asphalt import replay
from search_bolt_braking import state_from_trace
from survey_bolt_route import LongRoute, read_network, route_mesh


def read_surface_profiles(game, wheel_addresses, materials):
    if game.build != '1.2':
        raise ValueError('the surface exporter currently targets the 1.2 racing fixture')

    def read(address, size, kind):
        return game.tool('mem_read', addr=hex(address), size=size, **{'as': kind})['value']

    roughness_table, = read(0x63d9b4, 4, 'u32')
    roughness_indices = read(0x63d8b0, 256, 'u8')
    wheel_coefficients = read_tyre_coefficients(game, wheel_addresses, materials, spin_loss=True)
    profiles = [None] * (max(materials) + 1)
    fields = ('rolling', 'longitudinal', 'lateral', 'force_cap', 'full_grip', 'locked')
    for material, rows in wheel_coefficients.items():
        tyres = [dict(zip(fields, row[:6], strict=True), spin_loss=row[6:]) for row in rows]
        rough = read(roughness_table + 48 * roughness_indices[material] + 4, 20, 'f32')
        if not np.isfinite(rough).all() or min(rough) < 0 or rough[0] > rough[1] or rough[2] > rough[3]:
            raise ValueError(f'invalid roughness for material {material}')
        profiles[material] = dict(tyres=tyres, roughness=rough)
    return profiles


def calibrate(game, survey, source, request, car_name, seed, smoke=False):
    route = LongRoute(survey, sport=True)
    if read_network(game)[2] != route.hash:
        raise ValueError('survey belongs to a different road network')
    if request.get('additional_releases'):
        raise ValueError('a cold calibration cannot reuse another vehicle’s release states')
    fleet = Fleet(game, [], 1, 0, 0., False, True, settle_seed=seed, car_name=car_name)
    actor, = fleet.spawn_cars(1)
    try:
        inputs = [dict(actor=int(actor, 16), seed=TRIAL_SEED, wheel_release=fleet.release)]
        fleet.prepare_release(inputs)
        game.call('bolt_pair.arm', cars=inputs, common=[{'gas': 0, 'gear': 1}], secondary_controls=True)
        initial, = game.call('bolt_pair.trace')['samples']
        car = game.call('car', car=actor)
        dynamics = read_dynamics(game, car)
        brakes = read_brake_model(game, actor)
        mesh, planes, materials = route_mesh(game, route.line, contact_materials=True)
        road = SimpleNamespace(triangles=mesh[:, :, [0, 2]], heights=mesh[:, :, 1],
                               planes=planes)
        wheel_addresses = [int(wheel['wheel'], 16) for wheel in car['wheels']]
        # The pace proposal uses a scalar reference. Material contact forces use each wheel's row.
        reference = np.mean(read_asphalt_tyres(game, wheel_addresses), axis=0)[:5]
        model = snapshot(game, car, road, dynamics, asphalt_reference=reference)
        scene = export(pickle.dumps(model), source, Schedule((0.,), ()), TRIAL_SEED)
        scene.update(initial=state_from_trace(initial, brakes, 0.), secondary_controls=True, brakes=brakes)
        packed_planes, packed_triangles = model.surface.rust_mesh
        valid = np.isfinite(packed_planes).all(axis=1) & np.isfinite(packed_triangles).all(axis=1)
        scene['triangle_materials'] = materials[valid].tolist()
        scene['surfaces'] = read_surface_profiles(game, wheel_addresses,
            set(scene['triangle_materials']) | set(scene['initial']['contacts']['material']))
        spin = [game.tool('mem_read', addr=hex(wheel + 0xc4), size=12, **{'as': 'f32'})['value']
                for wheel in wheel_addresses]
        scene['wheel_spin'] = [[window, rate] for window, _, rate in spin]
        scene['initial']['wheel_spin_ramp'] = [ramp for _, ramp, _ in spin]
        scene['material_side_reference'] = scene['side_grip']
        scene['steering'].update(direct=True, linearity=brakes['steer_linearity'])
        request['geometry']['wheels'] = read_vehicle_geometry(game, car).wheel_offsets
        request.update(shift_model=read_shift_model(game, car), max_ticks=route.ticks, gates=route.gates)
        request['wheel_streams'] = [[(TRIAL_SEED + i * 0x9e3779b9) & 0xffffffff for i in range(4)]]
        if route.split_limit is None:
            request.pop('split_limit', None)
        else:
            request['split_limit'] = route.split_limit
        result = dict(car=car_name, model=fleet.car_model, settle_seed=seed, trial_seed=TRIAL_SEED,
                      release=initial, scene=scene, request=request)
        if smoke:
            ticks = 96
            game.call('bolt_pair.arm', cars=inputs, common=[{'gas': 1, 'gear': 1, 'ticks': ticks}],
                      secondary_controls=True)
            replay(game, [{'ticks': ticks, 'ms': 16}])
            trace = game.call('bolt_pair.trace')
            distance = math.dist(floats(trace['samples'][0][:3]), floats(trace['samples'][-1][:3]))
            if trace['wrong_step'] or trace['mission_ticks'] != list(range(1, ticks + 1)) or not .25 < distance < 40:
                raise RuntimeError(f'{car_name} failed the powered native drive check ({distance:.3f} m)')
            result['smoke'] = dict(ticks=ticks, distance_m=distance)
        return result
    finally:
        game.call('bolt_pair.disarm')
        fleet.remove_cars([actor])


def main(args):
    survey = json.loads(args.survey.read_bytes())
    request = json.loads(args.route_request.read_bytes())
    if args.output.exists():
        raise FileExistsError(args.output)
    game = Game(BUILD, args.profile)
    pid = None
    try:
        if game.tool('game_status')['running']:
            raise RuntimeError(f'the {BUILD} lab is already running')
        pid = game.tool('game_launch', profile=args.profile, go='freeride', kind='countryside',
                        background=True, fullscreen=False, resolution=[800, 450],
                        traffic=0, pedestrians=0, police=0)['started']
        game.call('state.time', scale=0)
        game.call('input.release')
        game.call('mod.load', id='bolt_pair')
        result = calibrate(game, survey, args.survey, request, args.car, args.seed, args.smoke)
        scene = result.pop('scene')
        request = result.pop('request')
        args.output.mkdir()
        for name, payload in (('scene', scene), ('request', request), ('release', result)):
            with (args.output / f'{name}.json').open('x', encoding='utf-8') as output:
                json.dump(payload, output, allow_nan=False, separators=(',', ':'))
    finally:
        try:
            if pid and any(lab['game'] == BUILD and lab['pid'] == pid for lab in game.tool('game_status')['labs']):
                game.tool('game_close')
        finally:
            game.close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('survey', type=Path)
    parser.add_argument('route_request', type=Path)
    parser.add_argument('output', type=Path, help='new directory for scene, request and release JSON')
    parser.add_argument('--car', required=True)
    parser.add_argument('--seed', type=int, required=True)
    parser.add_argument('--profile', type=int, default=4)
    parser.add_argument('--smoke', action='store_true', help='require a short powered native drive before exporting')
    main(parser.parse_args())
