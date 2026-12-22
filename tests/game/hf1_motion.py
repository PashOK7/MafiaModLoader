"""Stock x64 movement, contacts, display poses and input edges through the SDK.

These checks use the lab's own profile 4 and injected actions only. No race,
save writes or chapter progression. Execute from the repository root.
"""
import argparse
import json
import math
import os
import time

import hf1_scenes as s
from hf1_pacing import CLIENT, PROBE

require = s.ep.require
TRACE = PROBE + ".trace"
PACE = PROBE + ".pacing"
CITY = dict(go="freeride", kind="city-small", traffic=0, pedestrians=0, police=0)


def clocks(g, caps):
    c = g.call
    require(c(CLIENT + ".status")["owned"], "initial client")
    c("mod.load", id=PROBE)
    c("mod.unload", id=CLIENT)
    try:
        for cap in caps:
            state = c(PACE, loops=3 if cap is not None else 0, cap=cap or 0)
            require(state["ok"] and bool(state["owned"]) == (cap is not None), state)
            time.sleep(.25)  # discard the previous policy's partial step
            yield cap
    finally:
        c("input.release")
        c("mod.unload", id=PROBE)
        c("mod.load", id=CLIENT)
        require(c(CLIENT + ".status")["owned"], "final client")


def result(g, cap, case, *, car=False, step_us=0):
    a = g.call(TRACE, stop=True, path=True)
    data = a.pop("path")
    require(data and len(data) <= a["updates"] and len(data) < 512, (len(data), a))
    require(0 < a["min_dt"] <= a["max_dt"] <= .0831, a)
    if step_us and cap is not None:
        dt = step_us / 1e6
        require(max(abs(a[name] - dt) for name in ("min_dt", "max_dt")) < 1e-8, a)
        if dt < .001:
            require(abs(a["whole_ms"] + a["zeros"] - a["updates"]) <= 1, a)
    else:
        require(abs(a["elapsed"] - a["displayed"]) <= .11, a)
    require(abs(a["elapsed"] * 1000 - a["whole_ms"]) <= 1.01, a)
    require(abs(a["worlds"] - a["frames"]) <= 1 and abs(a["updates"] - a["frames"]) <= 1, a)
    require(a["edges"] == 1 and a["repeated_edges"] == a["repeats"] == 0, a)
    for k in ("actor", "eye") if car else ("actor", "foot", "eye"):
        t = a[k]
        require(t["samples"] == a["worlds"] and t["changed"] > 10, (k, a))
        if k != "eye":
            require(t["pairs"] >= a["updates"] - 1 and not t["misses"], (k, a))
    row = dict(case=case, cap=cap, step_us=step_us, fps=round(a["frames"] / a["displayed"], 1), ticks=a["updates"],
               hz=round(a["updates"] / a["elapsed"], 2), frames=a["frames"], zero_ms=a["zeros"],
               moved=[a[k]["changed"] for k in ["actor", "foot", "eye", "joint"]],
               pairs=[a[k]["pairs"] for k in ["actor", "foot"]],
               misses=[a[k]["misses"] for k in ["actor", "foot"]], edges=a["edges"])
    start = next(v[0] for v in data if v[1])
    return row, [(round(t - start), x, y, z, speed, steer) for t, _, x, y, z, speed, steer in data]


def wait_elapsed(g, ms, base=None):
    """Wait for a specified amount of game time even on a slower GPU."""
    if base is None:
        base = g.call(PACE)["elapsed_ms"]
    s.ep.wait_until(lambda: g.call(PACE)["elapsed_ms"] - base, lambda elapsed: elapsed >= ms, 150)


def walk(g, cap, case, start, duration, slow=False, facing=-1, step_us=0):
    # Teleport changes position, preserving any outstanding stop ramp.
    # Let that ramp finish at the old location, also on a slow diagnostic run.
    if step_us:
        wait_elapsed(g, 440)
    else:
        time.sleep(.44)
    g.tool("teleport", actor="player", to=start, dir=[0, 0, facing])
    if step_us:
        wait_elapsed(g, 150)
    else:
        time.sleep(.65)
    player = g.player()
    require(math.dist(player["pos"], start) < .14 and player["facing"][2] * facing > .99, player)
    g.call(TRACE, start=True)
    steps = [dict(action="Forwards", ms=duration, at_ms=128 if case == "jump" else 96)]
    if case == "jump":
        steps.append(dict(action="Jump", ms=128, at_ms=752))
    if slow:
        steps.insert(0, dict(action="Walk/Run", ms=duration + 290, at_ms=0))
    if step_us:
        sequence = [dict(action=q["action"], frames=round(1000 * q["ms"] / step_us),
                         after_frames=round(1000 * q["at_ms"] / step_us)) for q in steps]
        g.call("input.seq", steps=sequence)
        wait_elapsed(g, duration + (400 if case == "jump" else 160))
        g.call("input.release")
    else:
        g.tool("input", steps=steps)
    row, path = result(g, cap, case, step_us=step_us)
    row.update(y1500=round(min(path, key=lambda a: abs(a[0] - 1500))[2], 4),
               top=round(max(v[2] for v in path), 4), end=[round(v, 4) for v in path[-1][1:4]])
    if case == "stairs":
        require(1.58 < row["y1500"] < 1.83 and 2.15 < row["top"] < 2.29, row)
    elif case == "wall":
        require(abs(row["end"][2] + 158.912) < .006 and row["top"] < .17, row)
    elif case == "jump":
        require(.75 < row["top"] < .9 and .11 < row["end"][1] < .14 and row["end"][2] < -156., row)
    elif case == "curb":
        row["up_ms"] = next(v[0] for v in path if v[2] > .02)
        require(1250 <= row["up_ms"] <= 1550 and .11 < row["end"][1] < .14 and row["end"][2] < -156., row)
    else:
        require(row["end"][2] > 26.5 and -4.72 < row["end"][1] < -4.62, row)
    print(json.dumps(row), flush=True)
    return row


def parking(g, root, profile, caps, step_us):
    s.prepared_ready(root)
    s.pick(g, root, profile, 290, "fast", 1.2, 990104)
    # This save opens on a tracked car followed by a fixed dialogue shot.
    # Wait for the player camera before testing motion between updates.
    g.tool("input", steps=[dict(key="Enter", ms=60)])
    s.ep.wait_until(lambda: g.call("camera.state")["frame_camera"]["eye"],
                    lambda eye: math.dist(eye, g.player()["pos"]) < 4, 30)
    require(not s.top(g).get("name"), "unexpected menu")
    # Let the final film pose and initial control dispatch finish.
    time.sleep(1.3)
    rows = []
    for cap in clocks(g, caps):
        rows.append(walk(g, cap, "stairs", [2.25, .01, -118.86], 2200, step_us=step_us))
        rows.append(walk(g, cap, "curb", [-10.1, -.029, -153.19], 2200, True, step_us=step_us))
        rows.append(walk(g, cap, "wall", [-10.1, -.029, -153.19], 1820, step_us=step_us))
        rows.append(walk(g, cap, "jump", [-10.1, -.029, -146.5], 2144, step_us=step_us))
    heights = [r["y1500"] for r in rows if r["case"] == "stairs"]
    require(max(heights) - min(heights) < .08, heights)
    return dict(observations=len(rows))


def city_walk(g, root, profile, caps, step_us):
    require(g.on_foot(), "starting taxi")
    for cap in clocks(g, caps):
        walk(g, cap, "street", [-1973, -4.86, 24.5], 2150, True, 1, step_us)
    return dict(observations=len(caps))


def taxi(g, root, profile, cap, turn, step_us):
    # The same starter taxi, flat road and control input for each process.
    c = g.call
    s.ep.wait_until(lambda: c("car"), lambda a: a["speed"] < .01 and abs(a["rpm"] - 800) < 3, 180)
    for v in clocks(g, [cap]):
        start = c("car")
        require(math.dist(start["pos"], [-1984.88, -4.9, 23.14]) < 1 and len(start["wheels"]) == 4, start["pos"])
        c(TRACE, start=True, car=True)
        ms = 3008 if turn else 2000
        steps = [dict(action="Accelerate", ms=ms), dict(action="Brake", ms=1664 if turn else 1008)]
        if turn:
            steps.append(dict(action="Steer Left", ms=ms, value=.15, at_ms=0))
        base = c(PACE)
        if step_us:
            c("input.seq", steps=[
                dict(action=q["action"], frames=round(q["ms"] * 1000 / step_us), value=q.get("value", 1.),
                     after_frames=round(ms * 1000 / step_us) if q["action"] == "Brake" else 0)
                for q in steps])
            wait_elapsed(g, ms - 144, base["elapsed_ms"])
            moving = c("car")
            require(abs(moving["body"]["step_s"] - step_us * 1e-6) < 1e-8, moving["body"])
            wait_elapsed(g, 7180 if turn else 6590, base["elapsed_ms"])
        else:
            g.tool("input", steps=steps, no_wait=True)
            time.sleep(ms / 1000 - .06)
            moving = c("car")
            time.sleep(4.25 if turn else 4.65)
        end = c("car")
        row, path = result(g, v, "steering" if turn else "stop", car=True, step_us=step_us)
        row["rotations"] = c(PACE)["small_rotations"] - base["small_rotations"]
        row.update(peak=round(max(q[4] for q in path), 3), yaw=round(moving["body"]["angular_velocity"][1], 4),
                   steer=round(moving["steer_angle"], 4), speed=end["speed"], awake=end["body"]["awake"])
        require(row["peak"] > 4 and row["speed"] == 0, row)
        require(not any(end["body"]["angular_velocity"]) and not any(end["velocity"]), row)
        slow = next(i for i, q in enumerate(path) if q[0] > ms and q[4] < .1)
        stopped = max(i for i, q in enumerate(path) if q[4] != 0) + 1
        require(stopped < len(path) - 5, row)
        row["settle_ms"] = path[stopped][0] - path[slow][0]
        row["drift_after_stop"] = max(math.dist(v[1:4], path[-1][1:4]) for v in path[stopped:])
        require(row["drift_after_stop"] < .001, row)
        if turn:
            require(.1 < abs(row["yaw"]) < .25 and .07 < abs(row["steer"]) < .15, row)
        else:
            require(abs(row["yaw"]) < .025 and row["steer"] == 0, row)
        print(json.dumps(row), flush=True)
    return dict(observations=1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--case", choices=["parking", "street", "taxi", "steering"], default="parking")
    parser.add_argument("--caps", type=int, nargs="+", default=[-1, 120, 144, 240, 0],
                        help="-1 native, 0 uncapped, others target FPS")
    parser.add_argument("--step-us", type=int, default=0, help="known gameplay interval in diagnostic child")
    args = parser.parse_args()
    caps = [None if v == -1 else v for v in args.caps]
    s.configure("fast")
    if args.step_us:
        require(100 <= args.step_us <= 83000 and caps == [0], "use --caps 0 with a fixed test interval")
        os.environ["MML_HF1_STEP_US"] = str(args.step_us)
    if args.case == "parking":
        print(s.checked_game(lambda *a: parking(*a, caps, args.step_us), 4))
    elif args.case == "street":
        print(s.ep.one(s.BUILD, lambda *a: city_walk(*a, caps, args.step_us), 4, CITY))
    else:
        for cap in caps:
            print(s.ep.one(s.BUILD, lambda *a: taxi(*a, cap, args.case == "steering", args.step_us), 4, CITY), flush=True)


if __name__ == "__main__":
    main()
