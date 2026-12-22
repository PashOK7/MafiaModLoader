"""Hf1 live pacing checks. Only the lab's internal bridge drives the menus."""
import argparse
import json
import math
import time

import hf1_scenes as s

require = s.ep.require
CLIENT = 'fps_unlock'
PROBE = 'sdk_interop_probe'


def measure(g, method, seconds, cap=None, *, loop=1):
    """Use cumulative counters, including independent Direct3D and mission observations."""
    def sample():
        state = g.call('engine.state')
        render = g.call('render.state')
        marker = g.call(method)
        return time.perf_counter(), marker, state, render

    # Drop a previous clock's partial step and the menu-open transition.
    s.ep.wait_until(lambda: g.call('engine.state'), lambda v: v['frames'] > 12)
    start, a, ga, ra = sample()
    time.sleep(seconds)
    stop, b, gb, rb = sample()
    elapsed = stop - start
    frames = b['frames'] - a['frames']
    steps = b['steps'] - a['steps']
    game_ms = b['elapsed_ms'] - a['elapsed_ms']
    native_frames = gb['frames'] - ga['frames']
    ticks = gb['mission_ticks'] - ga['mission_ticks']
    actual = rb['presents'] - ra['presents']
    draws = rb['world_renders'] - ra['world_renders']
    row = dict(scene=gb['mission'], cap=cap, seconds=round(elapsed, 4), fps=round(frames / elapsed, 2),
               steps_hz=round(steps / elapsed, 2), clock=round(game_ms / (1000 * elapsed), 4),
               frames=frames, engine=native_frames, presents=actual, draws=draws, steps=steps, ticks=ticks)
    row.update(sub_ms=b['sub_ms_frames'] - a['sub_ms_frames'],
               movement=b['actor_steps'] - a['actor_steps'], rotations=b['small_rotations'] - a['small_rotations'])
    maximum = 249 if loop == 2 else 83
    require(b['loop'] == loop and bool(b['active']) == (cap is not None), (row, b))
    require(0 < b['duration_ns'] <= maximum * 1000000 and 0 <= b['carry_ms'] < 1, (row, b))
    require(abs(b['step_ms'] - b['duration_ns'] / 1e6) < 1, (row, b))
    require(a['generation'] == b['generation'] and ga['mission'] == gb['mission'] and steps > 0, row)
    # Each bridge observation lands on a different native loop boundary.
    require(abs(game_ms - 1000 * elapsed) < max(100, 60 * elapsed), row)
    tolerance = max(6, math.ceil(4 * frames / steps))
    require(all(abs(n - frames) <= tolerance for n in (native_frames, actual, draws)), row)
    require(loop == 2 or abs(steps - ticks) <= 3, row)
    require(frames == steps and 0 <= row['sub_ms'] <= frames, row)
    if cap is None:
        require(not any(row[k] for k in ('movement', 'rotations', 'sub_ms')), row)
    require(not cap or row['fps'] <= cap * 1.08 + 2, row)
    print(json.dumps(row), flush=True)
    return row


def verify_service(g):
    c = g.call
    require({'pacing_state', 'pacing_policy'} <= set(c('sdk.capabilities')['functions']), 'missing pacing SDK')
    original = c(CLIENT + '.status')
    require(original['owned'] and original['loops'] == 3 and not original['max_fps'], original)
    c('mod.load', id=PROBE)
    probe = PROBE + '.pacing'
    refused = c(probe, loops=3, cap=144)
    require(not refused['ok'] and not refused['owned'] and refused['supported'] == 3, refused)
    c('mod.unload', id=CLIENT)
    free = c(probe)
    require(not free['owned'] and not free['loops'], free)
    for bad in [dict(loops=4), dict(loops=3, size=1), dict(loops=3, reserved=1),
                dict(loops=3, cap=19), dict(loops=3, cap=10001)]:
        row = c(probe, **bad)
        require(not row['ok'] and row['generation'] == free['generation'], row)
    for cap in (20, 2000, 10000):
        require(c(probe, loops=3, cap=cap)['cap'] == cap, cap)
    claimed = c(probe, loops=3, cap=144)
    require(claimed['ok'] and claimed['owned'] and claimed['cap'] == 144, claimed)
    require(c(probe, loops=3, cap=144)['generation'] == claimed['generation'], 'same request reset clock')
    require(c(probe, loops=3, cap=10001)['cap'] == 144, 'invalid request changed cap')
    c('mod.reload', id=PROBE)
    require(not c(probe)['loops'], 'claim survived reload')
    c(probe, loops=1, cap=240)
    c('mod.load', id=CLIENT)
    require(not c(CLIENT + '.status')['owned'], 'client displaced an owner')
    c(probe, loops=0)
    s.ep.wait_until(lambda: c(CLIENT + '.status'), lambda r: r['owned'])
    c('mod.reload', id=CLIENT)
    require(c(CLIENT + '.status')['owned'], 'reload missed clock')
    c('mod.unload', id=PROBE)


def run(g, root, profile, args):
    s.ep.wait_until(lambda: s.top(g), lambda r: r.get('name') == 'mainmenu', 15)
    c = g.call
    prepared = s.prepared_ready(root)
    require(c('engine.state')['adapter'] == 'hf1', 'wrong adapter')
    verify_service(g)
    print('pacing SDK ownership, invalid ranges, conflict and reload passed', prepared['models'], flush=True)
    if args.slot:
        save = s.pick(g, root, profile, args.slot, 'fast', 1.0, 990104)
        print('slot', args.slot, save['mission'], flush=True)
    loop = 1 if args.slot else 2
    rows = [measure(g, CLIENT + '.status', args.seconds, 0, loop=loop)]
    if not args.quick:
        c('mod.unload', id=CLIENT)
        c('mod.load', id=PROBE)
        try:
            for cap in [None, *args.caps]:
                r = c(PROBE + '.pacing', loops=0 if cap is None else 3, cap=cap or 0)
                require(r['ok'], r)
                rows.append(measure(g, PROBE + '.pacing', args.seconds, cap, loop=loop))
        finally:
            c('mod.unload', id=PROBE)
            c('mod.load', id=CLIENT)
        require(c(CLIENT + '.status')['owned'], 'restore')
    return dict(observations=len(rows))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--seconds', type=float, default=2.0)
    parser.add_argument('--caps', type=int, nargs='*', default=[30, 60, 120, 144, 240, 0])
    parser.add_argument('--slot', type=int, default=0, help='0 for the main menu')
    parser.add_argument('--quick', action='store_true')
    args = parser.parse_args()
    s.configure('fast')
    print(json.dumps(s.checked_game(lambda *a: run(*a, args), 4)), flush=True)


if __name__ == '__main__':
    main()
