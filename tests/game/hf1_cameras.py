"""Compare native Hf1 camera samples over the same elapsed input.

Use an observing provider. No camera override or replayed poses. The
Rust trace records the world anchor, native eye and direction together.
"""
import argparse
import json
import math
import os
import time

from hf1_motion import PACE, TRACE, CITY, clocks, require, s, wait_elapsed
from hf1_irregular import span
from hf1_chassis import STEPS


def aim(g, root, profile, cycle):
    c = g.call
    s.prepared_ready(root)
    s.pick(g, root, profile, 290, "fast", 1.2, 990104)
    g.tool("input", steps=[dict(key="Enter", ms=60)])
    s.ep.wait_until(lambda: c("camera.state")["frame_camera"]["eye"],
                    lambda eye: math.dist(eye, g.player()["pos"]) < 4, 25)
    time.sleep(1.7)
    for cap in clocks(g, [0]):
        g.tool("teleport", actor="player", to=[-10.1, -.029, -146.5], dir=[0, 0, -1])
        wait_elapsed(g, 1340)
        require(c("camera.game")["mode"] == 1, "on-foot view")
        c(TRACE, start=True, native_camera=True)
        actions = [dict(action="Forwards", frames=span(cycle, 1520), after_frames=span(cycle, 160))]
        for axis, ms, at, amount in (("X", 800, 160, .24), ("Y", 320, 400, .046), ("Y", 320, 800, -.046)):
            n = span(cycle, ms)
            actions.append(dict(action="Aim " + axis, frames=n, after_frames=span(cycle, at), value=amount / n))
        c("input.seq", steps=actions)
        wait_elapsed(g, 2180)
        t = c(TRACE, stop=True, camera_path=True)
        require(abs(t["held_s"] - 1.52) < 1e-5, t["held_s"])
    return summarize(t)


def drive(g, root, profile, cycle, mode, phase):
    c = g.call
    for cap in clocks(g, [None, 0]):
        if cap is None:
            s.ep.wait_until(lambda: c("car"), lambda a: a["speed"] < .01 and abs(a["rpm"] - 800) < 3, 90)
            continue
        wait_elapsed(g, 320)
        if mode != 7:
            c("camera.game", mode=mode)
        require(c("camera.game")["mode"] == mode, c("camera.game"))
        c(TRACE, start=True, native_camera=True, car=True, sync_key="F11")
        delay = 2 + 2 * len(cycle) + phase
        gas = span(cycle, 3040)
        steps = [dict(key="F11", frames=1),
                 dict(action="Accelerate", frames=gas, after_frames=delay),
                 dict(action="Steer Left", frames=gas, value=.15, after_frames=delay),
                 dict(action="Handbrake", frames=span(cycle, 320), after_frames=delay + gas),
                 dict(action="Brake", frames=span(cycle, 1680), after_frames=delay + span(cycle, 3360))]
        origin = c(PACE)["elapsed_ms"]
        c("input.seq", steps=steps)
        wait_elapsed(g, 3950, origin)
        t = c(TRACE, stop=True, camera_path=True)
        require(t["aligned"] and t["first_gas_ns"] == cycle[phase] * 1000, (phase, t["first_gas_ns"]))
        require(abs(t["held_s"] - 3.04) < 1e-5, t["held_s"])
    return summarize(t)


def summarize(t):
    require(abs(t["updates"] - t["frames"]) <= 1 and abs(t["worlds"] - t["frames"]) <= 1,
            (t["updates"], t["worlds"], t["frames"]))
    p = t["camera_path"]
    require(30 < len(p) < 512 and t["native_forward"]["exact"] > 30, len(p))
    start = next(r[0] for r in p if r[1]) - t["first_gas_ns"] / 1e6
    rows = []
    for r in p:
        if not any(r[8:11]):
            continue
        require(abs(math.hypot(*r[8:11]) - 1) < .001, r)
        rows.append([r[0] - start, *r[2:5], *(a - b for a, b in zip(r[5:8], r[2:5])), *r[8:11]])
    return dict(updates=t["updates"], zeros=t["zeros"], start_ns=t["first_gas_ns"], path=rows)


def sample(rows, ms):
    for a, b in zip(rows, rows[1:]):
        if a[0] <= ms < b[0]:
            f = (ms - a[0]) / (b[0] - a[0])
            return [x + f*(y - x) for x, y in zip(a[1:], b[1:])]
    raise AssertionError((rows[0], rows[-1], ms))


def compare(base, current, on_foot):
    # Report world drift separately from the camera's relative position.
    # Directions use chord length, approximately radians for small angles.
    peak = [0., 0., 0.]
    for ms in range(32 if on_foot else 320, 1697 if on_foot else 3210, 16):
        a, b = sample(base, ms), sample(current, ms)
        for k in range(3):
            i = 3*k
            peak[k] = max(peak[k], 1000 * math.dist(a[i:i+3], b[i:i+3]))
    return dict(zip(("actor_mm", "relative_mm", "direction_mrad"), [round(v, 4) for v in peak]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", nargs="+", type=int, choices=[1, 7, 8, 9, 13], default=[1, 7, 8, 9, 13])
    parser.add_argument("--pattern", nargs="+", choices=list(STEPS), default=["4", "0.5"])
    args = parser.parse_args()
    s.configure("fast")
    os.environ["MML_HF1_ROUGHNESS_SEED"] = "2026"
    for mode in args.mode:
        base = None
        for pattern in dict.fromkeys(["16"] + args.pattern):
            cycle = STEPS[pattern]
            os.environ["MML_HF1_STEP_US"] = ",".join(map(str, cycle))
            phase = 4 if pattern == "hitch" else 0
            if mode == 1:
                result = s.ep.one(s.BUILD, lambda *a: aim(*a, cycle), 4, dict(go="menu"))
            else:
                result = s.ep.one(s.BUILD, lambda *a: drive(*a, cycle, mode, phase), 4, CITY)
            path = result.pop("path")
            if base is None:
                base = path
            peaks = compare(base, path, mode == 1)
            print(json.dumps(dict(**result, mode=mode, pattern=pattern, **peaks)), flush=True)
            if pattern in ("4", "0.5"):
                limits = (35, 40, 2) if mode == 1 else (18, 12, 4)
                require(all(x < y for x, y in zip(peaks.values(), limits)), peaks)


if __name__ == "__main__":
    main()
