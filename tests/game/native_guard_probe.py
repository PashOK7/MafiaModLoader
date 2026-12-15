"""Verify next-tick service brake delivery in the registered countryside route labs."""

import argparse
from contextlib import closing, ExitStack
import json
import os
from pathlib import Path
from queue import Queue
import statistics
import struct
import subprocess
from threading import Thread

from bolt_pair import FORWARD, SPAWN
from mml_game import Game
from replay_asphalt import replay


ROOT = Path(__file__).resolve().parents[2]
BASE = ROOT / 're/race-baselines/autopilot-stage0-asphalt-v1'


def read(path):
    return json.loads(path.read_bytes())


def arm_cuda_worker(model, worker, output, stack, gate):
    executable, image = worker
    track = model['scene']['track']
    scene = output.with_suffix('.cuda-scene.json')
    request = output.with_suffix('.cuda-request.json')
    fixture = dict(geometry=dict(road=track['road'], wheels=track['wheels']), finish_index=track['finish_index'],
                   gates=model['gates'], shift_model=model['shift_model'], max_ticks=16, wheel_streams=[[583863]*4])
    for path, data in ((scene, model['scene']), (request, fixture)):
        with path.open('x', encoding='utf-8') as file:
            json.dump(data, file, allow_nan=False)
    revision = os.getpid()
    process = subprocess.Popen([executable, 'cuda-continuation-worker', scene, request, image, str(revision)],
                               env=dict(os.environ, MML_CUDA_WORKER_SOCKET='1'),
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, text=True)
    def close_worker():
        if process.poll() is None:
            process.kill()
        process.wait(timeout=10)
        process.stdout.close()
    stack.callback(close_worker)
    lines = Queue()
    Thread(target=lambda: lines.put(process.stdout.readline()), daemon=True).start()
    ready = json.loads(lines.get(timeout=30))
    if ready['status'] != 'ready' or ready['scene'] != revision or not 1 <= ready['port'] <= 65535:
        raise RuntimeError(f'invalid CUDA startup receipt: {ready}')
    model['cuda_probe'] = dict(port=ready['port'], scene=revision, gate=gate)


def evaluate(game, route, stalled, sustained, worker, output, stack, independent=False):
    fixture = BASE / route
    plan = read(fixture / 'cold-plan.json')
    request = read(fixture / 'cold-request.json')
    scene = read(fixture / 'scene.json') if route == 'forest' else read(ROOT / 'build/joint-cold-20261130/bolt-course-scene.json')
    road, edges = plan['road'], plan['edges']
    wheels = request['geometry']['wheels']
    scene['track'] = dict(road=road, edges=edges, wheels=wheels, finish_index=len(road) - 1, offset=0)
    scene['preview_tracking'] = True
    scene['asphalt_only'] = True
    gates = read(fixture / 'survey.json')['gates']
    start = 58 if route == 'countryside' else 150
    edits = [[start - .5, start + 21, .55, .18, False, 0., .25, 0., None, None]] if independent else []
    shift = request['shift_model']
    if isinstance(shift['power'], dict):
        order = ('minimum_throttle', 'drag', 'health', 'clutch_torque', 'inertia', 'redline',
                 'launch_start', 'launch_end', 'crank_end', 'clutch_target', 'first_ratio',
                 'first_divisor', 'clutch_release', 'clutch_recovery')
        shift['power'] = [shift['power'][key] for key in order]
    model = dict(scene=scene, plans=[edits], gates=gates, max_ticks=32, shift_model=shift,
                 actions=[{}], adaptive_search=True, guarded_recovery=True, probe_stalled_planner=stalled)
    if worker:
        model['max_ticks'] = 16
        model['actions'] = [{}] + [dict(lift=1, brake=brake, hold_ticks=1) for brake in (.18, .28, .40)]
        if independent:
            model['actions'] = [{}, dict(lift=-.20, brake=-.18, clutch=-.25, release_handbrake=True,
                                         gear=2, hold_ticks=1)]
        arm_cuda_worker(model, worker, output, stack, 3 if route == 'countryside' else 7)
    game.call('input.release')
    game.call('state.time', scale=0)
    game.call('mod.load', id='bolt_pair')
    ground = game.call('world.ground', at=SPAWN)
    if ground['surface'] != 1:
        raise RuntimeError('the surveyed release needs asphalt')
    staging = [SPAWN[0], ground['height'] + .5, SPAWN[2]]
    actor = game.call('world.spawn', car='Bolt-Thrower', at=staging, dir=FORWARD, ground=False)['actor']
    lane = dict(actor=int(actor, 16), seed=583863)
    game.call('bolt_pair.arm', cars=[lane], common=[dict(gas=0, gear=1, ticks=75)], secondary_controls=True)
    replay(game, [dict(ticks=75, ms=16)])
    game.call('bolt_pair.disarm')
    ticks = 600 if route == 'countryside' else 1600
    if sustained:
        ticks = 900 if route == 'countryside' else 1500
    lane['draft'] = dict(finish_index=len(road) - 1, handbrake_index=1, handbrake_ticks=0,
                         speed_offset=0, shift_offset=0)
    game.call('bolt_pair.arm', cars=[dict(lane, spatial_pedal_edits=edits, preview_mode=2)],
              common=[dict(gas=1, gear=1, ticks=ticks)], secondary_controls=True,
              preview_tracking=True, road=road, edges=edges, wheel_footprint=wheels,
              shift_model=shift, race_hud=True, race_timing={'gates': gates},
              preview_model=model, preview_every=1,
              preview_range=[start, start + (45 if sustained else 20 if worker else 3)])
    game.call('camera.game', follow=actor, mode=9)
    replay(game, [dict(ticks=ticks, ms=16)])
    status = game.call('bolt_pair.fleet')
    preview = status['previews'][0]
    observations = []
    if events := preview['observations']:
        begin = max(1, events[0]['tick'] - 1)
        end = events[-1]['tick'] + 2
        native_rows, native_ticks, raw = [], [], []
        for start in range(begin, end, 100):
            limit = min(100, end - start)
            telemetry = game.call('bolt_pair.trace', route=True, wheel_materials=True, wheel_material_mask=True,
                                  start=start, limit=limit)
            native_rows.extend(telemetry['route'])
            native_ticks.extend(telemetry['mission_ticks'])
            raw.extend(game.call('bolt_pair.trace', start=start, limit=limit)['samples'])
        allowed = scene.get('road_material_mask', 1 << 1)
        for event in events:
            i = event['tick'] + 1 - begin
            row = native_rows[i]
            brake_state = struct.unpack('<f', struct.pack('<I', raw[i][33]))[0]
            prior_word = struct.pack('<I', raw[i - 2][21]) if i >= 2 else None
            prior_speed = struct.unpack('<f', prior_word)[0] if prior_word is not None else None
            observed_speed = event.get('previous_speed')
            applied = ((event['selected'] >= 18 or event.get('cuda_applied')) and row[8] == 0
                       and row[9] + 1e-5 >= event['action']['brake']
                       and brake_state > 0)
            if independent and event.get('cuda_applied'):
                applied = (abs(row[8] - .75) < 1e-5 and abs(row[9]) < 1e-5 and abs(row[10]) < 1e-5
                           and row[11] is False and abs(brake_state) < 1e-5 and event['action']['gear'] == 2)
            observations.append(dict(event, native_gas=row[8], native_brake=row[9], native_brake_state=brake_state,
                                     native_clutch=row[10], native_handbrake=row[11], native_selected_gear=row[13],
                                     previous_trace_speed=prior_speed,
                                     previous_speed_matches=(observed_speed is not None
                                                             and struct.pack('<f', observed_speed) == prior_word),
                                     speed_kmh=3.6 * row[3], grass=row[6],
                                     wheel_materials_allowed=row[18] & ~allowed == 0,
                                     native_wheel_materials=row[17], mission_tick=native_ticks[i],
                                     applied_next_tick=applied))
    selected = [event for event in observations if event['selected'] >= 18]
    cuda_applied = [event for event in observations if event.get('cuda_applied')]
    cuda_verified = (len(cuda_applied) == 1 and all(e['applied_next_tick'] for e in cuda_applied)
                     and any(e['cuda_reply_rejected'] for e in observations)
                     and any(e['cuda_request_dropped'] for e in observations)
                     and not any(e['cuda_link_failed'] for e in observations))
    compute = [event['compute_us'] for event in observations]
    below_limit = 0
    stop_tick = None
    for event in observations:
        below_limit = below_limit + 1 if event['speed_kmh'] <= .72 else 0
        if below_limit == 12 and stop_tick is None:
            stop_tick = event['tick'] - 11
    return dict(route=route, car='Bolt-Thrower', stalled=stalled, sustained=sustained,
                cuda_probe=bool(worker), cuda_verified=cuda_verified, independent_actuators=independent,
                stop_tick=stop_tick, observations=observations,
                errors=preview['errors'], wrong_step=status['wrong_step'],
                compute_us_median=statistics.median(compute) if compute else None,
                native_tick_ms_max=max(status['native_ms'], default=None),
                verified=(bool(observations) and not preview['errors'] and not status['wrong_step']
                          and all(event['guarded'] and not event['grass'] and event['wheel_materials_allowed']
                                  and event['previous_speed_matches']
                                  for event in observations)
                          and (not stalled or bool(selected)) and all(event['applied_next_tick'] for event in selected)
                          and (not worker or cuda_verified)
                          and (not sustained or stop_tick is not None
                               and all(event['applied_next_tick'] for event in observations))))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('route', choices=('countryside', 'forest'))
    parser.add_argument('output', type=Path)
    parser.add_argument('--stalled', action='store_true')
    parser.add_argument('--sustained', action='store_true')
    parser.add_argument('--cuda-worker', type=Path, nargs=2, metavar=('EXE', 'CUBIN'))
    parser.add_argument('--independent-actuators', action='store_true',
                        help='verify throttle while releasing service brake, clutch and handbrake')
    args = parser.parse_args()
    if args.output.exists():
        parser.error('output already exists')
    if args.cuda_worker and (args.stalled or args.sustained):
        parser.error('CUDA delivery and sustained fallback are separate probes')
    if args.independent_actuators and not args.cuda_worker:
        parser.error('independent actuator delivery requires --cuda-worker')
    target = f'race-{args.route}'
    with closing(Game('1.2', 4, target=target)) as game:
        if game.tool('game_status')['running']:
            raise RuntimeError(f'{target} is already running')
        pid = game.tool('game_launch', profile=4, go='freeride', kind='countryside', background=True,
                        fullscreen=False, resolution=[1280, 720], police=0, traffic=0, pedestrians=0,
                        wait_s=60)['started']
        try:
            with ExitStack() as stack:
                result = evaluate(game, args.route, args.stalled or args.sustained, args.sustained,
                                  args.cuda_worker, args.output, stack, args.independent_actuators)
            with args.output.open('x', encoding='utf-8') as receipt:
                json.dump(result, receipt, allow_nan=False)
            print({key: value for key, value in result.items() if key != 'observations'}, flush=True)
            if not result['verified']:
                raise RuntimeError('native guarded slice did not qualify')
        finally:
            if any(row['game'] == target and row['pid'] == pid for row in game.tool('game_status')['labs']):
                game.tool('game_close', pid=pid)


if __name__ == '__main__':
    main()
