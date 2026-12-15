"""Prepare native checkpoints and run the Rust brake search without a running game."""

import argparse
from bisect import bisect_right
import json
import math
from pathlib import Path
from struct import pack, unpack
import tempfile

import numpy as np

from bolt_native_search import rust
from bolt_pair import WORD_NAMES, floats
from race_contact_dynamics import RoadContactMesh
from race_steering import Line, planar


def captured_actuators(native):
    brakes = dict(native['brakes'])
    if native['receipt'].get('secondary_controls') and 'clutch_linearity' not in brakes:
        coupling = WORD_NAMES.index('clutch')
        limits = []
        # A flat coupling with flag 0x20 is the applied limit, with no automatic launch or release.
        flags = WORD_NAMES.index('gearbox_flags')
        for position, (row, raw) in enumerate(zip(native['path'], native['raw'])):
            pedal = row[10]
            if position and raw[flags] == 0x20 and .1 <= pedal <= .9:
                actual = floats(raw)[coupling]
                previous = native['raw'][position - 1]
                if raw[coupling] == previous[coupling] and pedal == native['path'][position - 1][10]:
                    limit = (actual / (1. - pedal) - (1. - pedal)) / pedal
                    if 0. <= limit <= 1.:
                        limits.append(limit)
        if not limits or max(limits) - min(limits) > .0001:
            raise ValueError('capture the native secondary clutch linearity for this trace')
        brakes['clutch_linearity'] = sum(limits) / len(limits)
    return brakes


def state_from_trace(words, brakes, brake_command):
    sample = dict(zip(WORD_NAMES, floats(words), strict=True))
    integer = dict(zip(WORD_NAMES, words, strict=True))
    def vector(name):
        return [sample[f'{name}[{axis}]'] for axis in 'xyz']

    return dict(position=vector('position'), centre=vector('centre'), velocity=vector('velocity'),
                angular=vector('angular'), steer=sample['steer'], speed=sample['speed'], rpm=sample['rps'] * 60,
                gear=integer['effective_gear'], selected=integer['gear'], clutch=sample['clutch'],
                axes=[[sample[f'axes[{i + j}]'] for j in range(3)] for i in (3, 6, 0)],
                launching=bool(integer['gearbox_flags'] & 4), gearbox_flags=integer['gearbox_flags'],
                latch=max(0., sample['launch_latch']),
                wait=0., lug=0.,
                brake=min(1., max(0., sample['brake'] / brake_command)) * brakes['service_ramp'] if brake_command > 0 else 0.,
                parking_ramp=min(1., max(0., sample['handbrake'] / brakes['parking_force'])) * brakes['parking_ramp'],
                wheel_locked=[bool(integer[f'wheel[{i}].flags'] & 0x120) for i in range(4)],
                wheel_spinning=[bool(integer[f'wheel[{i}].flags'] & 0x80) for i in range(4)],
                wheel_bottomed=[bool(integer[f'wheel[{i}].flags'] & 0x40) for i in range(4)],
                contacts={name: [vector(f'wheel[{i}].{field}') for i in range(4)]
                          for name, field in (('ground', 'ground'), ('hubs', 'hub'), ('normals', 'normal'),
                                              ('rolling', 'rolling'), ('velocity', 'velocity'), ('travel', 'travel'))}
                | {key: [sample[f'wheel[{i}].{field}'] for i in range(4)]
                   for key, field in (('length', 'length'), ('load', 'load'), ('offset', 'roughness[2]'))}
                | {'material': [integer[f'wheel[{i}].material'] for i in range(4)]},
                roughness={key: [sample[f'wheel[{i}].roughness[{field}]'] for i in range(4)]
                           for key, field in (('flat', 0), ('bump', 1), ('pending', 3), ('travel', 4))})


def braking_sections(path, finish):
    start = 1
    while start < finish:
        if path[start][9] < .1:
            start += 1
            continue
        end = start + 1
        while end < finish and path[end][9] >= .1:
            end += 1
        if end - start >= 14 and end + 20 < finish:
            yield start - 36, start, end, min(end + 34, finish - 10)
        start = end


def wheel_witnesses(raw, stations):
    fields = [tuple(WORD_NAMES.index(f'wheel[{i}].{name}') for name in ('flags', 'ground[x]', 'hub[x]'))
              for i in range(4)]
    for words, phase in zip(raw, stations, strict=True):
        wheels = []
        for flags, ground, hub in fields:
            field = ground if words[flags] & 8 else hub
            wheels.append(floats(words[field:field + 3]))
        yield dict(phase=phase, wheels=wheels)


def nominal_plan(path, start, end, block):
    plan = []
    for tick in range(start, end, block):
        steps = path[tick + 1:min(tick + block, end) + 1]
        mean = lambda index: sum(row[index] for row in steps) / len(steps)
        selected = next((row[13] for row in steps if row[13] != path[tick][13]), -2)
        plan.append(dict(ticks=len(steps), gas=mean(8), brake=mean(9), steer=mean(7),
                         clutch=mean(10), handbrake=any(row[11] for row in steps), gear=selected))
    return plan


def body_calibrated_scene(template, receipt):
    body = receipt.get('rollout_body')
    if body is None:
        return template
    return dict(template, rotation_centre=body['rotation_centre'],
                chassis=dict(template['chassis'], mass=body['mass'], inverse_inertia=body['inverse_inertia']))


def contact_scene(template, brakes, state, mesh, planes, corridor, track=None):
    horizontal = mesh[:, :, [0, 2]]
    local = ((horizontal.max(axis=1) >= corridor.min(axis=0) - 12.) &
             (horizontal.min(axis=1) <= corridor.max(axis=0) + 12.)).all(axis=1)
    local_planes, triangles = RoadContactMesh(mesh[local], planes[local]).rust_mesh
    valid = np.isfinite(triangles).all(axis=1)
    return dict(template, brakes=brakes, track=track, initial=state, planes=local_planes[valid].tolist(),
                triangles=triangles[valid].tolist(), controls=[0.], shifts=[])


def edits(plan, baseline, start, stop, stations=None):
    rows = []
    for change, old in zip(plan, baseline, strict=True):
        if start >= stop:
            break
        end = min(stop, start + change['ticks'])
        new_inputs = (change['gas'], change['brake'], change['handbrake'])
        old_inputs = (old['gas'], old['brake'], old['handbrake'])
        if stations is not None:
            new_inputs += (change['steer'], change['clutch'], change.get('line_bias', 0.))
            old_inputs += (old['steer'], old['clutch'], old.get('line_bias', 0.))
        if stations is not None or any(abs(a - b) > 0.00001 for a, b in zip(new_inputs, old_inputs, strict=True)):
            entry = [start, end, *new_inputs] if stations is None else [stations[start], stations[end], *new_inputs]
            if rows and rows[-1][1] == entry[0] and rows[-1][2:] == entry[2:]:
                rows[-1][1] = entry[1]
            else:
                rows.append(entry)
        start = end
    return rows


def route_index(path, road):
    index = 0
    previous = 0.
    values = []
    for row in path:
        x, z = planar(row)
        def distance(i):
            rx, rz = road[i][:2]
            return (rx - x) ** 2 + (rz - z) ** 2
        while index + 1 < len(road) and distance(index + 1) <= distance(index):
            index += 1
        rx, rz, nx, nz, _ = road[index]
        along = (z - rz) * nx - (x - rx) * nz
        first = max(0, index - 1) if along < 0 else index
        ax, az = road[first][:2]
        bx, bz = road[min(first + 1, len(road) - 1)][:2]
        dx, dz = bx - ax, bz - az
        fraction = ((x - ax) * dx + (z - az) * dz) / max(.001, dx * dx + dz * dz)
        previous = max(previous, first + min(1., max(0., fraction)))
        values.append(previous)
    return values


def route_windows(first, finish):
    for width in (88, 224, 520, 960):
        for start in range(first, finish - 24, width // 2):
            end = min(start + width, finish - 2)
            if end - start > 28:
                yield start, start, end, end


def overlay_edits(base, changes):
    if not changes:
        return base

    def native_phase(value):
        return unpack('<f', pack('<f', value))[0]

    plans = [[(native_phase(row[0]), native_phase(row[1]), row[2:]) for row in plan]
             for plan in (base, changes)]
    phases = sorted({phase for plan in plans for row in plan for phase in row[:2]})
    cursors = [0, 0]
    result = []
    for start, end in zip(phases, phases[1:]):
        active = [None, None]
        for i, plan in enumerate(plans):
            cursor = cursors[i]
            while cursor < len(plan) and plan[cursor][1] <= start:
                cursor += 1
            cursors[i] = cursor
            if cursor < len(plan) and plan[cursor][0] <= start:
                active[i] = plan[cursor][2]
        previous, change = active
        controls = change if change is not None and change[0] >= 0 else previous or change
        if controls is None:
            continue
        target = next((row[6] for row in (change, previous) if row and len(row) > 6 and row[6] is not None), None)
        stability = next((row[7] for row in (change, previous) if row and len(row) > 7 and row[7] is not None), None)
        if stability is not None:
            controls = [*controls[:6], target, stability]
        elif target is not None:
            controls = [*controls[:6], target]
        if result and result[-1][1] == start and result[-1][2:] == controls:
            result[-1][1] = end
        else:
            result.append([start, end, *controls])
    return result


def scheduled_shift_windows(manifest):
    windows = manifest['windows']
    for phases in manifest['request_phases']:
        if not phases:
            continue
        rows = []
        for request, window in zip(phases, windows, strict=True):
            rows.append([window['start'], request, -1., 0., False, 0., 0., 0., window['from']])
            rows.append([request, window['end'], -1., 0., False, 0., 0., 0., window['to']])
        yield [row for row in rows if row[0] < row[1]]


def roughness_stream(native, lane, stop, surfaces=None):
    """Verify the fixture's four PRNG states against the observed wheel phases."""
    seed = native['receipt'].get('action_seeds', {}).get(str(lane), 583863 + lane % 3)
    phase_fields = [[WORD_NAMES.index(f'wheel[{i}].roughness[{j}]') for j in (0, 1, 3)] for i in range(4)]
    material_fields = [WORD_NAMES.index(f'wheel[{i}].material') for i in range(4)]
    travel_fields = [WORD_NAMES.index(f'wheel[{i}].roughness[4]') for i in range(4)]
    snapshot = native['raw'][:stop + 1]
    rng = [(seed + i * 0x9e3779b9) & 0xffffffff for i in range(4)]
    history = [rng.copy()]
    for tick, (previous, raw) in enumerate(zip(snapshot, snapshot[1:]), 1):
        for i, words in enumerate(phase_fields):
            phase = tuple(raw[word] for word in words)
            material = raw[material_fields[i]]
            if phase == tuple(previous[word] for word in words) and not (
                    surfaces and (raw[travel_fields[i]] == 0 < previous[travel_fields[i]]
                                  or material != previous[material_fields[i]])):
                continue
            flat_lo, flat_hi, bump_lo, bump_hi, amplitude = 5., 8., .3, 8., .012
            if surfaces:
                if material >= len(surfaces) or surfaces[material] is None:
                    raise ValueError(f'wheel {i} has no calibrated roughness for material {material} at tick {tick}')
                flat_lo, flat_hi, bump_lo, bump_hi, amplitude = surfaces[material]['roughness']
            draws = []
            for modulus in (100, 100, 200):
                rng[i] = (rng[i] * 0x343fd + 0x269ec3) & 0xffffffff
                draws.append(((rng[i] >> 16) & 0x7fff) % modulus)
            bump = amplitude * .01 * (draws[2] - 100)
            forecast = (flat_lo + (flat_hi - flat_lo) * .01 * draws[0],
                        bump_lo + (bump_hi - bump_lo) * .01 * draws[1],
                        math.copysign(max(abs(bump), amplitude * .5), bump or -1.))
            measured = unpack('<3f', pack('<3I', *phase))
            if any(abs(a - b) > 1e-5 for a, b in zip(forecast, measured, strict=True)):
                raise ValueError(f'wheel {i} departed from its verified roughness stream at tick {tick} (material {material})')
        history.append(rng.copy())
    return history


def gate_checkpoint(witness, gate):
    lane = witness['reference_lane']
    row = next(row for row in witness['receipt']['results'] if row['lane'] == lane)
    times = row['gate_times_s']
    if len(times) < gate:
        raise ValueError('witness must reach the checkpoint timing line')
    tick = math.ceil(times[gate - 1] / .016)
    first_grass = row.get('first_grass_tick')
    if (tick >= min(len(witness['raw']), len(witness['path']))
            or len(times) > gate and tick * .016 >= times[gate]
            or first_grass is not None and tick >= first_grass):
        raise ValueError('checkpoint must be on asphalt between the selected timing lines')
    return tick


def search(args):
    native = json.loads(args.reference.read_bytes())
    if args.reference_lane is not None:
        native = native[str(args.reference_lane)]
    survey = json.loads(args.survey.read_bytes())
    template = body_calibrated_scene(json.loads(args.scene.read_bytes()), native['receipt'])
    road_plan = native['receipt'].get('road_plan')
    if road_plan is None:
        road_plan = json.loads(args.recording.read_bytes())[-1]['road_plan']
    if road_plan['route_sha256'] != survey['road_sha256']:
        raise ValueError('the checkpoint and asphalt survey refer to different roads')
    track = {name: road_plan[name] for name in ('road', 'edges', 'wheels')}
    lane = native.get('reference_lane', native['receipt']['results'][0]['lane'])
    variant = native.get('variant_lane', args.variant_lane if args.variant_lane is not None else lane)
    track['offset'] = ((variant * 7) % 16 - 7.5) * .055
    secondary = native['receipt'].get('secondary_controls', False)
    native['brakes'] = captured_actuators(native)
    incumbent = native.get('spatial_plan', []) if args.full_route else []
    timed_launch = native.get('timed_launch') if args.full_route else None
    if args.incumbent_manifest:
        saved = json.loads(args.incumbent_manifest.read_bytes())
        if (not args.full_route or not saved.get('spatial') or saved['road_sha256'] != survey['road_sha256'] or
                saved['reference_lane'] != variant or saved.get('secondary_controls') != secondary):
            raise ValueError('incumbent manifest differs from the captured road or control mode')
        incumbent = saved['plans'][native['receipt']['action_plan_index'][str(lane)]]
        if 'launches' in saved:
            timed_launch = saved['launches'][native['receipt']['action_plan_index'][str(lane)]]
    edit_starts = [edit[0] for edit in incumbent]
    template['secondary_controls'] = secondary
    template['keep_small'] = native['receipt'].get('keep_small_rotations', template['keep_small'])
    template['steering'] = dict(template['steering'], direct=secondary,
                                linearity=native['brakes'].get('steer_linearity', template['steering']['linearity']))
    path = native['path']
    reference = next(row for row in native['receipt']['results'] if row['lane'] == lane)
    reference_time = reference.get('time_s')
    first_grass = reference.get('first_grass_tick')
    if reference_time is None:
        if first_grass is None or not (args.clearance_audit or args.short_preview):
            raise ValueError('a failed witness needs recorded grass contact and a clearance audit or short preview')
        finish = first_grass
    else:
        finish = math.ceil(reference_time / .016)
    mesh = np.asarray(survey['asphalt_triangles'], dtype=np.float64)
    planes = np.asarray(survey['native_planes'], dtype=np.float32)
    candidates = []
    sections = []
    stations = route_index(path, track['road']) if args.full_route else None
    if args.full_route:
        calibrated_launch = args.include_launch and 'launch_rearm_rps' in native['brakes']
        launch_flag = WORD_NAMES.index('gearbox_flags')
        first = next((i for i, row in enumerate(path)
                      if row[5] > 0 and row[13] > 0 and
                      (calibrated_launch or (bool(native['raw'][i][launch_flag] & 4)
                                             if args.include_launch else row[3] > 1.))), None)
        if first is None:
            raise ValueError('no valid rolling or engaged-launch checkpoint')
        launch_end = timed_launch['hold_ticks'] + timed_launch['release_ticks'] if timed_launch else 0
        sections_to_run = route_windows(max(first, launch_end), finish)
    else:
        sections_to_run = braking_sections(path, finish)
    wheel_stream = roughness_stream(native, lane, finish if first_grass is None else min(finish, first_grass - 1))
    recorded_transition = native.get('steering_transition', 0.)
    transition = recorded_transition if args.steering_transition is None else args.steering_transition
    if args.evaluate_manifest:
        manifest = json.loads(args.evaluate_manifest.read_bytes())
        if (not args.full_route or manifest['road_sha256'] != survey['road_sha256'] or
                manifest['secondary_controls'] != secondary or manifest['reference_lane'] != variant):
            raise ValueError('evaluation plan differs from the verified route, variant or input mode')
        checkpoint = args.checkpoint_gate
        if checkpoint is not None and not 0 < checkpoint < len(survey['gates']):
            raise ValueError('checkpoint gate must precede the finish')
        start = first if checkpoint is None else gate_checkpoint(native, checkpoint)
        state = state_from_trace(native['raw'][start], native['brakes'], path[start][9])
        finish_index = road_plan.get('finish_index')
        if finish_index is None:
            line = Line([planar(point) for point in survey['centreline_xyz']])
            if len(line.points) != len(track['road']):
                raise ValueError('cannot recover the finish index on the recorded road grid')
            finish_index = min(range(len(line.points)), key=lambda i: abs(line.distance[i] - survey['finish_m']))
        track.update(speed_offset=(variant - 7.5) * .045, shift_offset=((variant * 5) % 16 - 7.5) * .55,
                     finish_index=finish_index)
        corridor = np.asarray([planar(row) for row in path[start:finish + 1]])
        scene = contact_scene(template, native['brakes'], state, mesh, planes, corridor, track)
        model = native.get('native_shift_model')
        if model:
            model['power'] = dict(zip(template['engine'], model['power'], strict=True))
        else:
            model = dict(power=template['engine'], curve=template['curve'],
                         ratios=(template['ratios'] + [[0., 0.]] * 8)[:8],
                         mass_radius=template['chassis']['mass'] * template['radius64'][0],
                         rolling=9.81 * template['rolling_ratio'] / template['radius64'][0],
                         aero=.65 * template['chassis']['drag_per_density'] / template['chassis']['mass'],
                         gear_count=max(max(row[5], row[13]) for row in path[:finish + 1]))
        plans = manifest['plans']
        if not plans:
            raise ValueError('evaluation requires at least one route policy')
        launches = manifest.get('launches', [None] * len(plans))
        if len(launches) != len(plans):
            raise ValueError('the launch and spatial plans must have the same count')
        transitions = manifest.get('steering_transitions', [recorded_transition] * len(plans))
        if len(transitions) != len(plans) or not all(isinstance(x, (float, int)) and 0 <= x <= 1 for x in transitions):
            raise ValueError('steering transitions need one strength from zero to one per spatial policy')
        if args.steering_transition is not None:
            transitions = [args.steering_transition] * len(plans)
        transition = transitions[0]
        if (args.screen_windows or args.refine_beam is not None) and not isinstance(manifest.get('candidates'), list):
            raise ValueError('window screening and refinement require the original full-route search manifest')
        if args.screen_windows:
            plans = plans + [overlay_edits(plans[0], candidate['edits']) for candidate in manifest['candidates']]
            launches = launches + [launches[0]] * len(manifest['candidates'])
            transitions = transitions + [transition] * len(manifest['candidates'])
        if args.trace_policy is not None and not 0 <= args.trace_policy < len(plans):
            raise ValueError('trace policy index is outside the evaluated plans')
        if args.clearance_audit and (plans[args.trace_policy] != incumbent or launches[args.trace_policy] != timed_launch
                                     or transitions[args.trace_policy] != recorded_transition):
            raise ValueError('a clearance audit needs the policy driven in the native witness')
        captured_rng = wheel_stream[start]
        streams = [captured_rng]
        if args.holdout_streams:
            if captured_rng != wheel_stream[0]:
                raise ValueError('holdout streams require a checkpoint before the first roughness draw')
            streams += [
                [(seed + wheel * 0x9e3779b9) & 0xffffffff for wheel in range(4)]
                for seed in range(583863, 583866) if seed != captured_rng[0]
            ]
        by_stream = {}
        max_ticks = min(6000, math.ceil((finish - start) * 1.3))
        initial_pedal = path[start][8] - path[start][9] if args.include_launch else 0.
        with tempfile.TemporaryDirectory(prefix='.whole-route-', dir=args.output.parent) as folder:
            scene_path = Path(folder) / 'scene.json'
            if args.short_preview:
                begin, end, stride, horizon = args.short_preview
                ticks = list(range(begin, end + 1, stride))
                events = {}
                if args.native_preview_memory:
                    events = {row['tick']: row for row in native['receipt']['previews'][str(lane)]['observations']}
                    ticks = [tick for tick in ticks if tick in events]
                if not start <= begin <= end < finish or not 0 < len(ticks) <= 128:
                    raise ValueError('short preview checkpoints must be within the captured asphalt trace')
                actions = json.loads(args.preview_actions.read_bytes())
                payload = dict(gates=survey['gates'][-1:], shift_model=model, max_ticks=horizon,
                               plans=[plans[0]], actions=actions, steering_transition=transition)
                if args.save_preview_model:
                    with args.save_preview_model.open('x', encoding='utf-8') as f:
                        json.dump(dict(payload, scene=scene, road_sha256=survey['road_sha256'],
                                       reference_lane=variant, preview_range=[stations[begin], stations[end]]),
                                  f, allow_nan=False)
                snapshots = []
                for tick in ticks:
                    event = events.get(tick)
                    driver = event['driver'] if event else None
                    brake = driver['previous_brake'] if driver else path[tick][9]
                    snapshots.append(dict(rng=event['rng'] if event else wheel_stream[tick],
                                          initial_pedal=driver['pedal'] if driver else path[tick][8] - path[tick][9],
                                          state=state_from_trace(native['raw'][tick], native['brakes'], brake),
                                          driver=driver))
                with scene_path.open('x', encoding='utf-8') as f:
                    json.dump(scene, f, allow_nan=False)
                choices = rust('route-preview', str(scene_path), racer=args.racer, **payload,
                               snapshots=snapshots,
                               linear_ray_scan=args.linear_preview_ray_scan,
                               recover_only=args.preview_recover_only)
                with args.output.open('x', encoding='utf-8') as f:
                    json.dump(dict(horizon=horizon, ticks=ticks, actions=actions, choices=choices,
                                   native_previews=[events[t] for t in ticks if t in events],
                                   first_native_grass_tick=first_grass, steering_transition=transition,
                                   linear_ray_scan=args.linear_preview_ray_scan,
                                   recover_only=args.preview_recover_only), f, allow_nan=False)
                print(f'{len(choices)} measured states previewed over {horizon} ticks: {args.output}', flush=True)
                return
            if args.shift_window:
                windows = []
                for first, earliest, latest, end, before, after in args.shift_window:
                    if not start <= first <= earliest < latest < end <= finish:
                        raise ValueError('shift window must be within the captured trace')
                    windows.append(dict(start=stations[first], first_request=stations[earliest],
                                        last_request=stations[latest], end=stations[end],
                                        **{'from': before, 'to': after}))
                with scene_path.open('x', encoding='utf-8') as f:
                    json.dump(dict(scene, roughness_rng=captured_rng), f, allow_nan=False)
                ranked = rust('route-shifts', str(scene_path), racer=args.racer, gates=survey['gates'],
                              shift_model=model, max_ticks=max_ticks, plans=[plans[0]], initial_pedal=initial_pedal,
                              launches=[launches[0]], windows=windows, wheel_streams=streams, samples=args.shift_samples,
                              steering_transition=transition)
                receipt = {key: manifest[key] for key in ('reference_lane', 'road_sha256', 'spatial', 'secondary_controls')}
                receipt.update(plans=[row['plan'] for row in ranked], launches=[launches[0]] * len(ranked),
                               steering_transitions=[transition] * len(ranked),
                               time_s=[row['times_s'] for row in ranked], seeds=[rng[0] for rng in streams],
                               request_phases=[row['request_phases'] for row in ranked], windows=windows)
                with args.output.open('x', encoding='utf-8') as f:
                    json.dump(receipt, f, allow_nan=False)
                print(f'{len(ranked)} shift plans retained: {args.output}', flush=True)
                return
            if args.launch_search:
                if start != 0:
                    raise ValueError('timed launch search requires calibration from the native release tick')
                with scene_path.open('x', encoding='utf-8') as f:
                    json.dump(dict(scene, roughness_rng=captured_rng), f, allow_nan=False)
                result = rust('route-launch', str(scene_path), racer=args.racer, gates=survey['gates'],
                               shift_model=model, max_ticks=max_ticks, plans=[plans[0]], launches=[launches[0]],
                               initial_pedal=initial_pedal, wheel_streams=streams, steering_transition=transition)
                receipt = {key: manifest[key] for key in ('reference_lane', 'road_sha256', 'spatial', 'secondary_controls')}
                receipt.update(results=result['finalists'], tested=result['tested'], seconds=result['seconds'],
                               spatial_plan=plans[0], seeds=[rng[0] for rng in streams])
                with args.output.open('x', encoding='utf-8') as f:
                    json.dump(receipt, f, allow_nan=False)
                print(f"{result['tested']} launch policies screened in {result['seconds']:.3f} s, "
                      f"{len(result['finalists'])} checked over the full route: {args.output}", flush=True)
                return
            if args.refine_beam is not None:
                keys = ('reference_lane', 'road_sha256', 'spatial', 'secondary_controls')
                windows = [candidate['edits'] for candidate in manifest['candidates']]
                shift_sources = []
                for source in args.shift_candidates:
                    shifts = json.loads(source.read_bytes())
                    if (any(shifts[key] != manifest[key] for key in keys)
                            or shifts['launches'][0] != launches[0]):
                        raise ValueError('the shift candidates must share the road, input mode, lane and launch')
                    shift_sources.append(dict(path=str(source), offset=len(windows)))
                    windows.extend(scheduled_shift_windows(shifts))
                stability_candidates = []
                if args.stability_window:
                    first, last = args.stability_window
                    if not start <= first < last <= finish or stations[first] >= stations[last]:
                        raise ValueError('stability window must advance along the captured trace')
                    first, last = stations[first], stations[last]
                    stability_offset = len(windows)
                    for onset in (6., 8., 10., 12.):
                        for width in (4., 8.):
                            for steering in (0., .35, .7, 1.):
                                for throttle_cut in (0., .2, .45, .7):
                                    if steering or throttle_cut:
                                        policy = dict(onset_deg=onset, full_deg=onset + width,
                                                      steering=steering, throttle_cut=throttle_cut)
                                        stability_candidates.append(policy)
                                        windows.append([[first, last, -1., 0., False, 0., 0., 0., None, policy]])
                paired_reference = None
                if args.paired_reference:
                    comparison = json.loads(args.paired_reference.read_bytes())
                    if (any(comparison[key] != manifest[key] for key in keys)
                            or comparison.get('launches', [None])[0] != launches[0]):
                        raise ValueError('the paired reference must share the road, input mode, lane and launch')
                    paired_reference = comparison['plans'][0]
                additional_releases = []
                release_labels = [str(args.reference)] * len(streams)
                used_streams = list(streams)
                prefixes = [start] * len(streams)
                release_states = [(state, tuple(path[start][8:10]), captured_rng if checkpoint else None)]
                phase_floor = stations[start]
                duplicate_releases = []
                for release in args.alternate_release:
                    other = json.loads(release.read_bytes())
                    other_body = other['receipt'].get('rollout_body')
                    if other_body is not None and body_calibrated_scene(template, other['receipt']) != template:
                        raise ValueError('alternate release has different calibrated body parameters')
                    if ((start != 0 and checkpoint is None) or other.get('variant_lane') != variant or
                            other['receipt'].get('secondary_controls') != secondary or
                            other['receipt'].get('keep_small_rotations', template['keep_small']) != template['keep_small'] or
                            other['receipt'].get('road_plan', {}).get('route_sha256') != survey['road_sha256']):
                        raise ValueError('alternate release must share the calibrated road, vehicle policy and start tick')
                    tick = 0 if checkpoint is None else gate_checkpoint(other, checkpoint)
                    row = other['path'][tick]
                    release_state = state_from_trace(other['raw'][tick], native['brakes'], row[9])
                    gas, brake = row[8:10]
                    rng = roughness_stream(other, other['reference_lane'], tick)[tick] if checkpoint else None
                    release_key = (release_state, (gas, brake), rng)
                    if release_key in release_states:
                        duplicate_releases.append(str(release))
                        continue
                    release_states.append(release_key)
                    scenario_streams = streams if rng is None else [rng]
                    additional_releases.extend(dict(rng=stream, state=release_state, initial_pedal=gas - brake)
                                               for stream in scenario_streams)
                    release_labels.extend([str(release)] * len(scenario_streams))
                    used_streams.extend(scenario_streams)
                    prefixes.extend([tick] * len(scenario_streams))
                    if checkpoint:
                        phase_floor = max(phase_floor, route_index(other['path'][:tick + 1], track['road'])[-1])
                if checkpoint:
                    source_windows = [i for i, window in enumerate(windows) if window[0][0] >= phase_floor]
                    windows = [windows[i] for i in source_windows]
                    if not windows or any(i not in source_windows for i, _ in args.blend_window):
                        raise ValueError('checkpoint refinement requires candidate windows after every measured entry')
                    blends = [[source_windows.index(i), divisions] for i, divisions in args.blend_window]
                else:
                    blends = args.blend_window
                with scene_path.open('x', encoding='utf-8') as f:
                    json.dump(dict(scene, roughness_rng=captured_rng), f, allow_nan=False)
                ranked = rust('route-refine', str(scene_path), racer=args.racer, gates=survey['gates'][checkpoint or 0:],
                              shift_model=model, max_ticks=max_ticks, plans=[plans[0]], initial_pedal=initial_pedal,
                              launches=[None if checkpoint else launches[0]],
                              windows=windows,
                              wheel_streams=streams, additional_releases=additional_releases,
                              paired_reference=paired_reference, blend_windows=blends, steering_transition=transition,
                              beam=args.refine_beam, depth=args.refine_depth)
                receipt = {key: manifest[key] for key in ('reference_lane', 'road_sha256', 'spatial', 'secondary_controls')}
                if shift_sources:
                    receipt['shift_sources'] = shift_sources
                if stability_candidates:
                    receipt.update(stability_offset=stability_offset, stability_candidates=stability_candidates)
                if args.paired_reference:
                    receipt.update(paired_reference=str(args.paired_reference),
                                   paired_gains_s=[item['paired_gains_s'] for item in ranked])
                if args.blend_window:
                    receipt.update(blend_window_offset=len(windows), blend_windows=args.blend_window)
                if duplicate_releases:
                    receipt['duplicate_releases'] = duplicate_releases
                if checkpoint:
                    receipt.update(checkpoint_gate=checkpoint, checkpoint_ticks=prefixes, source_windows=source_windows)
                with args.output.open('x', encoding='utf-8') as f:
                    json.dump(dict(receipt, plans=[item['plan'] for item in ranked], launches=[launches[0]] * len(ranked),
                                   steering_transitions=[transition] * len(ranked),
                                   windows=[item['windows'] for item in ranked],
                                   time_s=[[None if time is None else tick * .016 + time
                                            for tick, time in zip(prefixes, item['times_s'], strict=True)] for item in ranked],
                                   progress=[item['progress'] for item in ranked],
                                   seeds=[rng[0] for rng in used_streams],
                                   releases=release_labels), f, allow_nan=False)
                print(f'{len(ranked)} policies ranked across {len(release_labels)} scenarios: {args.output}',
                      flush=True)
                return
            clearance = None
            groups = {}
            for i, strength in enumerate(transitions):
                groups.setdefault(strength, []).append(i)
            for rng in streams:
                with scene_path.open('x', encoding='utf-8') as f:
                    json.dump(dict(scene, roughness_rng=rng), f, allow_nan=False)
                rows = [None] * len(plans)
                trace = args.trace_policy if rng == captured_rng else None
                for strength, indices in groups.items():
                    for offset in range(0, len(indices), 32):
                        batch = indices[offset:offset + 32]
                        forecasts = rust('route-rollouts', str(scene_path), racer=args.racer, gates=survey['gates'],
                                         shift_model=model, max_ticks=max_ticks, initial_pedal=initial_pedal,
                                         plans=[plans[i] for i in batch], launches=[launches[i] for i in batch],
                                         trace_policy=batch.index(trace) if trace in batch else None,
                                         steering_transition=strength)
                        for i, forecast in zip(batch, forecasts, strict=True):
                            rows[i] = forecast
                by_stream[rng[0]] = rows
                if args.clearance_audit and rng == captured_rng:
                    witnesses = list(wheel_witnesses(native['raw'][start:finish + 1], stations[start:finish + 1]))
                    clearance = rust('route-clearance', str(scene_path), racer=args.racer, native=witnesses,
                                     forecast=rows[args.trace_policy]['trace'])
                scene_path.unlink()
        results = by_stream.pop(captured_rng[0])
        info = dict(reference_s=reference_time, prefix_s=start * .016, results=results,
                    steering_transitions=transitions)
        if args.holdout_streams:
            info.update(captured_seed=captured_rng[0], holdouts=by_stream)
        if args.screen_windows:
            info['first_window_plan'] = len(manifest['plans'])
        if clearance is not None:
            info.update(clearance_start_tick=start, first_native_grass_tick=first_grass, wheel_clearance=clearance)
        with args.output.open('x', encoding='utf-8') as f:
            json.dump(info, f, allow_nan=False)
        print(f'{len(plans)} policies evaluated on {len(streams)} wheel streams: {args.output}', flush=True)
        return
    with tempfile.TemporaryDirectory(prefix='.corner-scenes-', dir=args.output.parent) as folder:
        scene_path = Path(folder) / 'scene.json'
        for start, onset, brake_end, exit_tick in sections_to_run:
            if args.window_ticks and (exit_tick <= args.window_ticks[0] or start >= args.window_ticks[1]):
                continue
            state = state_from_trace(native['raw'][start], native['brakes'], path[start][9])
            end = min(exit_tick + 36, finish)
            corridor = np.asarray([planar(row) for row in path[start:end + 1]])
            scene = contact_scene(template, native['brakes'], state, mesh, planes, corridor, track)
            scene['roughness_rng'] = wheel_stream[start]
            with scene_path.open('x', encoding='utf-8') as file:
                json.dump(scene, file, allow_nan=False)
            target = np.asarray(planar(path[exit_tick]))
            forward = target - planar(path[exit_tick - 6])
            forward /= np.linalg.norm(forward)
            travel = target - planar(path[start])
            baseline = nominal_plan(path, start, end, 4)
            spatial = {}
            if stations is not None:
                boundaries = [stations[i] for i in (*range(start, end, 4), end)]
                for command, phase in zip(baseline, boundaries[:-1], strict=True):
                    edit = bisect_right(edit_starts, phase) - 1
                    active = incumbent[edit] if edit >= 0 and phase < incumbent[edit][1] else []
                    command['steer'] = active[5] if active else 0.
                    command['line_bias'] = active[7] if len(active) > 7 else 0.
                if any(a + 1e-5 >= b for a, b in zip(boundaries, boundaries[1:])):
                    continue
                spatial['stations'] = boundaries
                spatial['steering_transition'] = transition
                progress = np.asarray([planar(row) for row in path[start:exit_tick + 1]])
                spatial['route'] = dict(start=stations[start], end=stations[exit_tick],
                                        distance_m=float(np.linalg.norm(np.diff(progress, axis=0), axis=1).sum()))
            section = dict(start=start, onset=onset, brake_end=brake_end, exit=exit_tick, passes=[])
            try:
                for service_only in ((False,) if args.full_route else (True, False)):
                    result = rust('action-search', str(scene_path), racer=args.racer, direction=forward.tolist(),
                                  finish_m=float(travel @ forward), half_width_m=20., asphalt_corridor=True,
                                  exit=dict(lateral_m=float(travel @ np.array([forward[1], -forward[0]])),
                                            tolerance_m=.85, min_speed_m_s=path[exit_tick][3] - 1.5,
                                            min_alignment=math.cos(math.radians(12))),
                                  baseline=baseline, generations=args.generations, population=32, workers=12,
                                  max_gear=3, allow_clutch=True, pedals_only=True, service_only=service_only,
                                  line_search=args.line_search, **spatial)
                    section['passes'].append({k: result[k] for k in ('baseline', 'scores', 'evaluations', 'seconds', 'endpoints')
                                             if k in result})
                    reference_time = result['baseline']['time_s']
                    if reference_time is None:
                        continue
                    shortlisted = []
                    for plan, score in zip(result['finalists'], result['scores'], strict=True):
                        if score['time_s'] is None:
                            continue
                        stop = exit_tick if stations is not None else start + math.ceil(score['time_s'] / .016)
                        rows = edits(plan, baseline, start, stop, stations)
                        uses_handbrake = any(row[4] for row in rows)
                        improvement = reference_time - score['time_s']
                        if rows and rows not in shortlisted and improvement > 0 and (args.full_route or service_only or uses_handbrake):
                            candidates.append(dict(onset=onset, edits=rows, gain_s=improvement,
                                                   handbrake=uses_handbrake, score=score))
                            shortlisted.append(rows)
                            if len(shortlisted) == args.finalists_per_window:
                                break
            finally:
                scene_path.unlink()
            sections.append(section)
            if not args.full_route:
                print(onset, [item['baseline'] for item in section['passes']], flush=True)
    candidates.sort(key=lambda row: -row['gain_s'])
    plans = [[]]
    for candidate in candidates[:8]:
        if candidate['edits'] not in plans:
            plans.append(candidate['edits'])
    compositions = []
    if args.full_route:
        intervals = [[item['edits'][0][0], item['edits'][-1][1], item['gain_s']] for item in candidates]
        compositions = rust('action-compose', racer=args.racer, intervals=intervals, count=16 - len(plans))
        for composition in compositions:
            combined = [row for index in composition['windows'] for row in candidates[index]['edits']]
            if combined not in plans:
                plans.append(combined)
    else:
        combined = []
        for candidate in candidates:
            rows = candidate['edits']
            if any(row[0] < rows[-1][1] and row[1] > rows[0][0] for row in combined):
                continue
            combined = sorted(combined + rows)
            if len(plans) < 16 and combined not in plans:
                plans.append(combined)
        if combined and combined not in plans:
            plans[-1] = combined
    if incumbent:
        plans = [overlay_edits(incumbent, plan) for plan in plans]
    settings = dict(steering_transitions=[transition] * len(plans[:16])) if args.full_route else {}
    with args.output.open('x', encoding='utf-8') as sink:
        json.dump(dict(reference_lane=variant, road_sha256=survey['road_sha256'], spatial=args.full_route,
                       secondary_controls=secondary, sections=sections,
                       candidates=candidates, compositions=compositions, plans=plans[:16],
                       launches=[timed_launch] * len(plans[:16]), **settings), sink, allow_nan=False)
    print(len(plans) - 1, 'nominated control sequences', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--reference', type=Path, required=True)
    parser.add_argument('--reference-lane', type=int, help='select a lane from a bundled diagnostic trace')
    parser.add_argument('--survey', type=Path, required=True)
    parser.add_argument('--scene', type=Path, required=True)
    parser.add_argument('--recording', type=Path, required=True, help='verified full-route fleet receipt with the road plan')
    parser.add_argument('--generations', type=int, default=10)
    parser.add_argument('--window-ticks', type=int, nargs=2, metavar=('FIRST', 'LAST'),
                        help='search overlapping windows that intersect this observed tick range')
    parser.add_argument('--finalists-per-window', type=int, default=1, choices=range(1, 6),
                        help='retain distinct local finalists for the full-route check')
    parser.add_argument('--full-route', action='store_true')
    parser.add_argument('--line-search', action='store_true', help='vary target position across the measured asphalt width')
    parser.add_argument('--include-launch', action='store_true', help='include the native clutch launch in the search')
    parser.add_argument('--racer', type=Path, help='use a separate race-rollout build')
    parser.add_argument('--evaluate-manifest', type=Path, help='simulate already composed policies from release to finish')
    parser.add_argument('--trace-policy', type=int, help='collect per-tick telemetry for one policy during the whole-route simulation')
    parser.add_argument('--short-preview', type=int, nargs=4, metavar=('FIRST', 'LAST', 'STRIDE', 'HORIZON'),
                        help='evaluate short counterfactual actions from recorded states')
    parser.add_argument('--preview-actions', type=Path, help='JSON list of counterfactual controls, with an empty first action')
    parser.add_argument('--save-preview-model', type=Path, help='export the short preview configuration for the fixture')
    parser.add_argument('--native-preview-memory', action='store_true', help='replay the driver memory and wheel stream logged by the fixture')
    parser.add_argument('--linear-preview-ray-scan', action='store_true', help='benchmark preview without its road index')
    parser.add_argument('--preview-recover-only', action='store_true', help='compare alternatives only if the incumbent predicts asphalt loss')
    parser.add_argument('--steering-transition', type=float, help='blend spatial steering edges over this fraction of each interval')
    parser.add_argument('--clearance-audit', action='store_true', help='compare the traced policy to native wheel positions at equal progress')
    parser.add_argument('--holdout-streams', action='store_true', help='evaluate the three matched fleet wheel streams')
    parser.add_argument('--screen-windows', action='store_true', help='also evaluate each local candidate over the whole route')
    parser.add_argument('--launch-search', action='store_true', help='search timed clutch and throttle policies from rest')
    parser.add_argument('--shift-window', action='append', nargs=6, type=int,
                        metavar=('START', 'EARLIEST', 'LATEST', 'END', 'FROM', 'TO'),
                        help='search a spatial shift using bounds from measured native ticks')
    parser.add_argument('--shift-samples', type=int, default=11, choices=range(2, 18))
    parser.add_argument('--refine-beam', type=int, help='compose the best non-overlapping edits using full-route finish times')
    parser.add_argument('--refine-depth', type=int, default=3, help='maximum number of windows in a composition')
    parser.add_argument('--blend-window', action='append', type=int, nargs=2, metavar=('INDEX', 'DIVISIONS'), default=[],
                        help='compare equally spaced strengths of this edit between the incumbent and full change')
    parser.add_argument('--alternate-release', type=Path, action='append', default=[],
                        help='rank refinements across another recorded native release pose')
    parser.add_argument('--checkpoint-gate', type=int,
                        help='refine the suffix from the first recorded tick after this timing line')
    parser.add_argument('--paired-reference', type=Path,
                        help='rank clean refinements by their smallest matched gain over this manifest’s first plan')
    parser.add_argument('--shift-candidates', type=Path, action='append', default=[],
                        help='combine a retained shift scan with overlapping line and pedal edits')
    parser.add_argument('--stability-window', type=int, nargs=2, metavar=('FIRST', 'LAST'),
                        help='compare steering and throttle correction policies between two reference ticks')
    parser.add_argument('--variant-lane', type=int, help='native variant used by a trace without recorded variant metadata')
    parser.add_argument('--incumbent-manifest', type=Path, help='load spatial controls from an older trace’s action manifest')
    args = parser.parse_args()
    if not args.evaluate_manifest:
        parser.error('fixed-line brake search is disabled; use the Rust coupled route search')
    if args.short_preview:
        begin, end, stride, horizon = args.short_preview
        if (not args.full_route or not args.evaluate_manifest or not args.preview_actions
                or not 0 <= begin <= end or stride <= 0 or not 1 <= horizon <= 64
                or args.clearance_audit or args.trace_policy is not None or args.holdout_streams
                or args.refine_beam is not None or args.shift_window or args.launch_search or args.screen_windows):
            parser.error('short preview needs a full-route manifest, actions and a valid standalone tick range')
    elif (args.preview_actions or args.linear_preview_ray_scan or args.preview_recover_only or args.save_preview_model
          or args.native_preview_memory):
        parser.error('preview action and ray scan settings require --short-preview')
    if args.window_ticks and not 0 <= args.window_ticks[0] < args.window_ticks[1]:
        parser.error('--window-ticks needs an increasing nonnegative range')
    if args.steering_transition is not None and (not args.full_route or not 0 <= args.steering_transition <= 1):
        parser.error('--steering-transition requires --full-route and a strength from zero to one')
    if args.include_launch and not args.full_route:
        parser.error('launch search requires --full-route')
    if (args.holdout_streams or args.screen_windows or args.trace_policy is not None or args.refine_beam is not None) and not args.evaluate_manifest:
        parser.error('route evaluation options require --evaluate-manifest')
    if args.clearance_audit and args.trace_policy is None:
        parser.error('--clearance-audit requires --trace-policy')
    if args.refine_beam is not None and (args.screen_windows or args.trace_policy is not None):
        parser.error('route refinement ranks its own policy set and does not emit a per-tick trace')
    if args.alternate_release and (args.refine_beam is None or not args.include_launch):
        parser.error('alternate releases require a calibrated launch refinement')
    if args.checkpoint_gate is not None and (args.refine_beam is None or not args.include_launch or args.holdout_streams):
        parser.error('gate checkpoints require calibrated refinement with the recorded wheel streams')
    if (args.paired_reference or args.shift_candidates or args.stability_window or args.blend_window) and args.refine_beam is None:
        parser.error('paired references, shift candidates, stability windows and blended edits require --refine-beam')
    if args.launch_search and (not args.evaluate_manifest or not args.include_launch or
                               args.refine_beam is not None or args.screen_windows or args.trace_policy is not None):
        parser.error('timed launch search requires a calibrated launch evaluation with no other search mode')
    if args.shift_window and (not args.evaluate_manifest or not args.include_launch or args.launch_search
                              or args.refine_beam is not None or args.screen_windows or args.trace_policy is not None):
        parser.error('shift windows require a calibrated launch evaluation with no other search mode')
    search(args)
