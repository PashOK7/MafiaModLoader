"""Play a recorded native car trace as an in-game prop on the mission clock."""
import json
import math

import numpy as np

from race_native_pose import frame_axes
from replay_asphalt import STEP_MS


def ghost_poses(receipt):
    rows = receipt['traces'][1]
    initial = receipt['initial'][1]
    if any(row['mission_step_ms'] != STEP_MS for row in rows):
        raise ValueError('ghost trace must use the native trial step')
    axes = np.asarray([initial['axes']] + [
        [[0, 0, 0], row['up_after_native'], row['forward_after_native']] for row in rows
    ], dtype=np.float32)
    positions = [initial['pos']] + [row['position_after_native'] for row in rows]
    return [[round(float(value), 7) for value in (*pos, *basis.ravel())]
            for pos, basis in zip(positions, frame_axes(axes), strict=True)]


def ghost_motion(receipt, wheel_radius=.40):
    """Make a visual wheel phase from the recorded forward speed of the Bolt."""
    phase = 0.
    initial = receipt['initial'][1]
    motion = [[initial['steer_angle'], phase, False]]
    for row in receipt['traces'][1]:
        speed = sum(a * b for a, b in zip(row['after_native']['velocity'], row['forward_after_native'], strict=True))
        phase = math.remainder(phase + speed * STEP_MS / (1000 * wheel_radius), math.tau)
        motion.append([round(row['steering_angle_rad'], 6), round(phase, 6), row['brake'] > .05])
    return motion


def start_ghost(game, historical, actor):
    receipt = json.loads(historical.read_text(encoding='utf-8'))
    assert receipt['build'] == game.build and 'rejected' not in receipt['replay']
    assert game.call('state.time')['scale'] == 0
    if not any(mod['id'] == 'race_ghost' and mod['loaded'] for mod in game.call('mods.list')):
        game.call('mod.load', id='race_ghost')
    from pathlib import PureWindowsPath

    model = PureWindowsPath(game.call('model.file', actor=actor)['file']).name
    poses = ghost_poses(receipt)
    state = game.call('race_ghost.start', model=model, step_ms=STEP_MS, poses=poses,
                      motion=ghost_motion(receipt), marker=False, follow_actor=int(actor, 16),
                      geometry_actor=int(actor, 16), pose_source='native_body')
    assert state['active'] and state['tick'] == 0 and state['samples'] == len(poses), state
    prop, = (row for row in game.call('props.list')['props'] if row['by'] == 'race_ghost')
    assert not prop.get('physics'), prop
    assert np.allclose(state['position'], poses[0][:3], atol=.0002, rtol=0), state
    assert np.allclose(state['forward'], poses[0][-3:], atol=.0002, rtol=0), state
    return poses, receipt['replay']['total_s']


def fleet_ghost(path, route_hash, ticks):
    """Read a clean full-route fleet witness on the native mission clock."""
    return fleet_trace_ghost(json.loads(path.read_bytes()), route_hash, ticks)


def fleet_trace_ghost(witness, route_hash, ticks):
    """Convert one native fleet witness into visual samples."""
    from bolt_pair import WORD_NAMES, floats

    record = witness['receipt']
    result = next(row for row in record['results'] if row['lane'] == witness['reference_lane'])
    if (record['road_plan']['route_sha256'] != route_hash or record['feedback_backend'] != 'rust'
            or record['pair_contacts'] or 'time_s' not in result or result['time_s'] >= ticks * STEP_MS / 1000):
        raise ValueError('ghost must be a clean native witness of this surveyed full route')
    finish = math.ceil(result['time_s'] * 1000 / STEP_MS)
    raw, route = witness['raw'], witness['path']
    if len(raw) != len(route) or len(raw) != record['ticks'] + 1 or finish >= len(raw):
        raise ValueError('incomplete native ghost trace')
    axes_index = WORD_NAMES.index('axes[0]')
    step_index = WORD_NAMES.index('step')
    samples = [floats(row[:step_index + 1]) for row in raw[:ticks + 1]]
    if any(round(row[step_index] * 1000) != STEP_MS for row in samples[1:]):
        raise ValueError(f'ghost did not advance in {STEP_MS} ms ticks')
    axes = np.asarray([row[axes_index:axes_index + 9] for row in samples], dtype=np.float32)
    axes = axes.reshape((-1, 3, 3))[:, [1, 2, 0]]
    poses = [[round(float(value), 7) for value in (*row[:3], *basis.ravel())]
             for row, basis in zip(samples, frame_axes(axes), strict=True)]
    phase = 0.
    motion = []
    steer = WORD_NAMES.index('steer')
    for index, (row, path_row) in enumerate(zip(samples, route[:len(samples)], strict=True)):
        if index:
            phase = math.remainder(phase + row[WORD_NAMES.index('speed')] * STEP_MS / 400, math.tau)
        motion.append([round(row[steer], 6), round(phase, 6), path_row[9] > .05])
    missing = ticks + 1 - len(poses)
    return dict(poses=poses + [poses[-1]] * missing, motion=motion + [motion[-1]] * missing,
                model=record.get('car_model', 'thunderbird00.i3d'),
                time_s=result['time_s'])


def start_fleet_ghosts(game, ghosts, actor, other_cars):
    from pathlib import PureWindowsPath

    if game.call('state.time')['scale'] != 0:
        raise RuntimeError('ghosts require a frozen release')
    model = PureWindowsPath(game.call('model.file', actor=actor)['file']).name
    for i, trace in enumerate(ghosts):
        options = dict(model=trace.get('model', model), poses=trace['poses'], motion=trace['motion'], opacity=.38,
                       geometry_actor=int(actor, 16), pose_source='native_body',
                       label=f"GHOST {trace['time_s']:.3f}", color=(0xFF91D8FF, 0xFFFFDC8A)[i % 2])
        if i == 0:
            state = game.call('race_ghost.start', step_ms=STEP_MS,
                              hide_actors=[int(car, 16) for car in other_cars], **options)
        else:
            state = game.call('race_ghost.add', **options)
        if not state['active'] or state['tick'] != 0 or state['ghosts'] != i + 1:
            raise RuntimeError(f'ghost did not initialize on the release tick: {state}')
    props = [row for row in game.call('props.list')['props'] if row['by'] == 'race_ghost']
    if len(props) != len(ghosts) or any(prop.get('physics') for prop in props):
        raise RuntimeError('expected visual-only comparison ghosts')


def fleet_future_path(source, route_hash, ticks, scene, expected_plan):
    """Project the winning policy's measured wheel paths and road edges onto asphalt with Rust."""
    from search_bolt_braking import route_index, wheel_witnesses

    witness = json.loads(source.read_bytes())
    if witness['spatial_plan'] != expected_plan:
        raise ValueError('the future path must replay the camera car’s spatial policy')
    reference = fleet_ghost(source, route_hash, ticks)
    stop = math.ceil(reference['time_s'] * 1000 / STEP_MS) + 1
    poses = np.asarray(reference['poses'][:stop], dtype=np.float32)
    position = poses[:, :3]
    track = witness['receipt']['road_plan']
    phases = np.maximum.accumulate(route_index(witness['path'][:stop], track['road']))
    priority = (('handbrake', 11), ('brake', 9), ('clutch', 10), ('gas', 8))
    actions = [next((name for name, field in priority if row[field] > 0), 'coast') for row in witness['path'][:stop]]
    wheels = [row['wheels'] for row in wheel_witnesses(witness['raw'][:stop], phases)]
    paths = route_world_paths(track, scene, phases, position[:, 1], wheels, actions)
    return dict(paths=paths, length=stop, time_s=reference['time_s'],
                reference_xyz=position.tolist(), road_xz=[row[:2] for row in track['road']])


def planned_fleet_paths(scene_file, request_file, plan, track, racer):
    """Roll out the selected controller before capturing the native drive."""
    import subprocess
    import tempfile

    scene = json.loads(scene_file.read_bytes())
    request = json.loads(request_file.read_bytes())
    if len(request['geometry']['road']) != len(track['road']):
        raise ValueError('planned path request and surveyed road have different station counts')
    scene['track'] = dict(track, wheels=request['geometry']['wheels'])
    scene['roughness_rng'] = request['wheel_streams'][0]
    inputs = {key: request[key] for key in ('gates', 'max_ticks', 'shift_model')}
    if 'longitudinal' in plan:
        inputs['shift_model'] = dict(inputs['shift_model'], longitudinal=plan['longitudinal'])
    inputs.update(plans=[plan['plan']], launches=[plan['launch']], steering_transition=.75, trace_policy=0)
    with tempfile.TemporaryDirectory(dir=racer.parent) as directory:
        from pathlib import Path
        snapshot = Path(directory) / 'planned-scene.json'
        with snapshot.open('x', encoding='utf-8') as out:
            json.dump(scene, out, allow_nan=False)
        result = subprocess.run([str(racer), 'route-rollouts', str(snapshot)], input=json.dumps(inputs),
                                text=True, capture_output=True, check=False)
    if result.returncode:
        raise RuntimeError(result.stderr.strip())
    rollout = json.loads(result.stdout)[0]
    if rollout['time_s'] is None:
        raise ValueError('the desired wheel path did not finish in the contact model')
    trace = rollout['trace']
    priority = (('handbrake', 'handbrake'), ('brake', 'brake_command'),
                ('clutch', 'clutch_command'), ('gas', 'gas_command'))
    actions = [next((name for name, field in priority if row[field] > 0), 'coast') for row in trace]
    phases = np.maximum.accumulate([row['phase'] for row in trace])
    paths = route_world_paths(track, scene, phases, [row['elevation'] for row in trace],
                             [row['wheel_positions'] for row in trace], actions)
    result = dict(paths=paths, time_s=rollout['time_s'])
    if plan.get('longitudinal', {}).get('service_ramp', 0.) > 0.:
        result['line_audit'] = dict(racer=racer, guide=[row[:2] for row in track['road']],
                                    forecast=[{key: sample[key] for key in ('position', 'wheel_clearance_m')}
                                              for sample in trace])
    return result


def audit_planned_line(audit, path):
    import subprocess

    request = dict(guide=audit['guide'], forecast=audit['forecast'], actual=[[row[0], row[2]] for row in path])
    result = subprocess.run([str(audit['racer']), 'route-line-tracking'], input=json.dumps(request),
                            text=True, capture_output=True, check=True)
    return json.loads(result.stdout)


def route_world_paths(track, scene, phases, heights, wheels, actions):
    import race_rust
    from record_asphalt_sector import WHEEL_CONTROL_COLORS

    road = np.asarray(track['road'], dtype=np.float32)
    edges = np.asarray(track['edges'], dtype=np.float32)
    elevation = np.interp(np.arange(len(road)), phases, heights).astype(np.float32)
    planes = np.asarray(scene['planes'], dtype=np.float32)
    triangles = np.ascontiguousarray(scene['triangles'], dtype=np.float64)
    if race_rust.KERNELS is None:
        raise RuntimeError('the future path requires the Rust road-ray kernel')

    def project(points, lift):
        mounts = points.copy()
        mounts[:, 1] += 1.8
        hits, _ = race_rust.road_hits(mounts, [0., 1., 0.], np.full(len(points), 4.0), planes, triangles)
        hits[:, 1] += lift
        return [[round(float(value), 4) for value in row] if np.isfinite(row).all() else None for row in hits]

    paths = []
    stations = np.arange(0., int(track['finish_index']) + .01, .25)
    if len(stations) > 4096:
        stations = np.linspace(0., int(track['finish_index']), 4096)
    road_index = np.arange(len(road))
    for side, inward in ((0, 1.), (1, -1.)):
        def edge_points(inset, sample_stations):
            xz = road[:, :2] + (edges[:, side] + inward * inset)[:, None] * road[:, 2:4]
            points = np.column_stack((xz[:, 0], elevation, xz[:, 1]))
            return np.column_stack([np.interp(sample_stations, road_index, points[:, axis]) for axis in range(3)])

        for inset, color in ((.13, 0xEEC148FF), (.22, 0xFFFF6CF0), (.31, 0xEEC148FF)):
            samples = edge_points(inset, stations)
            paths.append(dict(points=project(samples, .072), stations=stations.tolist(),
                              color=color, range_m=100., fade_m=36.))

    colors = [WHEEL_CONTROL_COLORS[action][0] for action in actions]
    wheels = np.asarray(wheels, dtype=np.float32)
    if len(wheels) > 4096:
        keep = np.linspace(0, len(wheels) - 1, 4096, dtype=int)
        phases = phases[keep]
        wheels = wheels[keep]
        colors = [colors[i] for i in keep]
    for wheel in range(4):
        points = project(wheels[:, wheel], .065)
        if sum(point is not None for point in points) < .98 * len(points):
            raise ValueError(f'the Rust road mesh misses the path of wheel {wheel + 1}')
        paths.append(dict(points=points, stations=phases.tolist(), color=colors[0], colors=colors,
                          phase='future', range_m=110., fade_m=38.))
    return paths


def verify_fleet_ghosts(game, ghosts, ticks):
    state = game.call('race_ghost.status')
    if (not state['active'] or not state['finished'] or state['tick'] != ticks
            or state['elapsed_ms'] != ticks * STEP_MS or state['ghosts'] != len(ghosts)
            or not np.allclose(state['position'], ghosts[0]['poses'][-1][:3], atol=.0002, rtol=0)):
        raise RuntimeError(f'ghost clocks or final pose did not match the mission: {state}')
    game.call('race_ghost.stop')
    return dict(times_s=[ghost['time_s'] for ghost in ghosts], tick=ticks, pose_step_ms=STEP_MS,
                elapsed_ms=state['elapsed_ms'],
                peak_future_segments=state['peak_future_segments'])
