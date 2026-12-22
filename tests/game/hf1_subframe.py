"""Hf1 gameplay regressions with supplied intervals, one process per case.

Run e.g. python -B tests/game/hf1_subframe.py --case tank bones burst --us 16000 4000 500.
The diagnostic interval controls simulation time only. The client still
runs the complete game loop on every update. No desktop input or saves.
"""
import argparse
import json
import math
import os
import statistics
import struct
import time

import hf1_motion as mot
from hf1_motion import PACE, TRACE, CITY, CLIENT, PROBE, require, s


def memory(g, addr, length):
    a = hex(addr) if isinstance(addr, int) else addr
    return bytes.fromhex(g.call("mem.read", addr=a, size=length)["hex"])


def pointer(g, addr):
    return int.from_bytes(memory(g, addr, 8), "little")


def frames(ms, us):
    return round(ms * 1000 / us)


def measured(g, us, fn):
    """Two reads must span the same number of owner updates."""
    def sample():
        return g.call(PACE)["steps"], fn(), g.call(PACE)["steps"]

    t, a, end = sample()
    mot.wait_elapsed(g, 800)
    u, b, last = sample()
    require(end - t == last - u and last - u <= 2 and u > t, (t, end, u, last))
    return a, b, (u - t) * us * 1e-6


def tank_state(g, car):
    # The hit test at 263d6 transforms the centre through the vehicle's
    # matrix. Read it again on each launch. The number of hits varies.
    x, y, z, radius, left, count = struct.unpack("<4f2i", memory(g, car + 0x23fc, 24))
    m = struct.unpack("<16f", memory(g, car + 0xfd8, 64))
    p = [sum(v * m[j*4+i] for j, v in enumerate([x, y, z, 1])) for i in range(3)]
    require(radius > 0 and left == count and left > 1, (radius, left, count))
    return p


def tank(g, us, car):
    c = g.call
    p = tank_state(g, car)
    g.tool("teleport", actor="player", to=[p[0] + 6, -4.9, p[2] - .07], dir=[-1, 0, 0])
    mot.wait_elapsed(g, 160)
    c("human.ammo", slot=0, loaded=1, reserve=0)
    seq = g.latest()
    c("input.seq", steps=[dict(action="Aim Y", frames=1, value=.055, after_frames=frames(32, us)),
                          dict(action="Fire", frames=frames(304, us), after_frames=frames(300, us))])
    mot.wait_elapsed(g, 970)
    shots = c("events.since", seq=seq, types="SHOT")["events"]
    left, count = struct.unpack("<2i", memory(g, car + 0x240c, 8))
    require(len(shots) == 1 and count == left + 1, (shots, left, count))
    a, b, elapsed = measured(g, us, lambda: struct.unpack("<f", memory(g, car + 0xefc, 4))[0])
    rate = (a - b) / elapsed
    require(.499 < rate < .502, (rate, a, b, elapsed))
    return dict(hits=count-left, litres_per_second=round(rate, 6))


def bones(g, us, car):
    # Move the target by fractions of the distance a projectile travels
    # in 500 us. Count actual hit events separately from gun reports.
    c = g.call
    here = [-1973, -4.86, 23]
    g.tool("teleport", actor="player", to=here, dir=[1, 0, 0])
    mot.wait_elapsed(g, 156)
    c("human.ammo", slot=0, loaded=50, reserve=100)
    c("input.seq", steps=[dict(action="Aim Y", frames=1, value=.021)])
    results = []
    for distance in (5.51, 5.55, 5.59, 5.63):
        target = g.spawn_human("Paulie", [here[0]+distance, here[1], here[2]-.07])
        try:
            mot.wait_elapsed(g, 184)
            seq = g.latest()
            c("input.seq", steps=[dict(action="Fire", frames=frames(272, us))])
            mot.wait_elapsed(g, 714)
            c("input.release")
            events = c("events.since", seq=seq, types="SHOT,HUMAN_HIT")["events"]
            hits = [e["data"]["part"] for e in events if e["type"] == "HUMAN_HIT"
                    and e["data"]["actor"].lower() == target.lower()]
            shots = sum(e["type"] == "SHOT" for e in events)
            health = c("human.health", actor=target)["health"]
            require(hits and shots >= len(hits) and health < 100, (distance, events, health))
            results.append([distance, shots, hits, health])
        finally:
            c("world.remove", actor=target)
        mot.wait_elapsed(g, 192)
    return dict(hits=results)


def burst(g, us, car, reload=False):
    c = g.call
    hold = 5888 if reload else 1920
    g.tool("teleport", actor="player", to=[-1973, -4.86, 23], dir=[1, 0, 0])
    mot.wait_elapsed(g, 150)
    script = ["getgametime 0", "getticktime 1", "getticktime 2", "wait 100", "getgametime 3",
              "getticktime 4", "getticktime 5", "end"]
    done = g.tool("script", code="\n".join(script), flt={"6": 1.})
    v = done["flt"]
    require(done["state"] == "done" and v[3] - v[0] >= 100, done)
    require(all(abs(v[k] - us / 1000) < .00001 for k in (1, 2, 4, 5)), v)
    c("human.ammo", slot=0, loaded=3 if reload else 50, reserve=100)
    c(TRACE, start=True, fire=True)
    since = g.latest()
    c("input.seq", steps=[dict(action="Fire", frames=frames(hold, us), after_frames=frames(128, us))])
    mot.wait_elapsed(g, hold + 450)
    t = c(TRACE, stop=True, fire=True)
    shots = c("events.since", seq=since, types="SHOT")["events"]
    item = next(i for i in c("human.items")["items"] if i["slot"] == 0)
    times = t["shots"]
    require(t["edges"] == 1 and t["repeated_edges"] == 0 and len(shots) == len(times), t)
    require((len(times), item["loaded"], item["reserve"]) == ((12, 41, 50) if reload else (17, 33, 100)),
            (item, times))
    gap = (times[3] - times[2] if reload else times[-1] - times[0]) * 1000
    require(abs(gap - (4550 if reload else 1600)) <= us * .001 + 1, (gap, times))
    return dict(shots=len(times), loaded=item["loaded"], reserve=item["reserve"],
                span_ms=round(gap, 3), script_ms=v[1], ticks=t["updates"], zero=t["zeros"])


def weather(g, us, car, snow=True):
    c = g.call
    scene = pointer(g, pointer(g, "game+26bf00") + 0x10)
    speed = 2 if snow else 25
    cfg = dict(MODE=int(snow), SPEED=speed, DIR_X=0, DIR_Y=-1, DIR_Z=0,
               SECTORS=0, DUMMIES=0, MAX_CNT=128, ON=1)
    g.tool("script", code="\n".join("weather_setparam %s, %d" % kv for kv in cfg.items()) + "\nend")
    mot.wait_elapsed(g, 196)

    def state():
        block = memory(g, scene + 0x340, 88)
        return struct.unpack_from("<Q", block, 8)[0], struct.unpack_from("<i", block, 20)[0]

    base, used = state()
    require(base and used >= 128, (base, used))

    def sample():
        require(state() == (base, used), "native weather buffer was replaced")
        start = c(PACE)["steps"]
        raw = memory(g, base, 128 * 72)
        end = c(PACE)["steps"]
        return start, end, [struct.unpack_from("<3f8xI", raw, 72*i+48) for i in range(128)]

    t0, e0, a = sample()
    mot.wait_elapsed(g, 288 if snow else 176)
    t1, e1, b = sample()
    require(e1-t1 == e0-t0 and e0-t0 <= 2, (t0, e0, t1, e1))
    elapsed = (t1 - t0) * us * 1e-6
    samples = [(abs(x-u)/elapsed, (y-v)/elapsed, abs(z-w)/elapsed)
               for (x,y,z,phase), (u,v,w,other) in zip(a,b)
               if phase == other and abs(x-u) < .5 and abs(z-w) < .5 and y > v]
    require(len(samples) >= 16, len(samples))
    side = max(max(row[0], row[2]) for row in samples)
    fall = statistics.median(row[1] for row in samples)
    require(abs(fall-speed) < .01 and (0.18 < side < .252 if snow else side == 0), (fall, side))
    return dict(tracked=len(samples), lateral_max=round(side, 5), vertical=round(fall, 5))


def far(g, us, car):
    c = g.call
    g.tool("teleport", actor="player", to=[-1973, -4.86, 23], dir=[1, 0, 0])
    mot.wait_elapsed(g, 180)
    start = g.player()["pos"]
    c(TRACE, start=True)
    c("input.seq", steps=[dict(action="Forwards", frames=frames(1840, us), after_frames=frames(128, us))])
    mot.wait_elapsed(g, 2280)
    row, path = mot.result(g, 0, "far", step_us=us)
    dx = path[-1][1] - start[0]
    require(9.14 < dx < 9.21, (dx, row))
    return dict(dx=round(dx, 6), **{k: row[k] for k in ("ticks", "zero_ms", "moved", "misses")})


def walkers(g, us, car):
    """Track actual moving traffic. Offscreen pedestrians can skip bone sampling."""
    c = g.call

    def alive():
        return {p["element"]: p["pos"] for p in c("pedestrians.list")["pedestrians"]
                if p["alive"] and p["spawned"]}

    mot.wait_elapsed(g, 420)
    a = alive()
    mot.wait_elapsed(g, 142)
    b = alive()
    moving = [e for e in a if e in b and .05 < math.dist(a[e], b[e]) < 1]
    moving.sort(key=lambda e: -abs(b[e][0] - a[e][0]))
    observed = []
    for element in moving[:8]:
        if element not in alive():
            continue
        c(TRACE, start=True, walker=int(element, 16))
        mot.wait_elapsed(g, 270)
        t = c(TRACE, stop=True, path=True)
        path, root, joint = t["path"], t["actor"], t["joint"]
        if len(path) < 10 or root["samples"] < t["worlds"] - 1:
            continue
        speed = math.dist(path[0][2:5], path[-1][2:5]) * 1000 / (path[-1][0] - path[0][0])
        if not 1.15 < speed < 1.62:
            continue  # waiting, turning, running or taken out of the scene
        require(root["pairs"] >= t["updates"] - 2 and not root["misses"], root)
        observed.append([root["samples"]-1, root["changed"], joint["changed"], round(speed, 4)])
        if len(observed) >= 4 and any(j > .85*n for n, _, j, _ in observed):
            break
    require(len(observed) >= 2 and statistics.median(a/n for n,a,_,_ in observed) > .9, observed)
    require(any(j > .85*n for n,_,j,_ in observed), observed)
    return dict(walkers=observed)


CASES = dict(tank=tank, bones=bones, burst=burst, reload=lambda *a: burst(*a, reload=True),
             snow=weather, rain=lambda *a: weather(*a, snow=False), far=far, walkers=walkers)


def run(g, root, profile, name, us):
    c = g.call
    require(c(CLIENT + ".status")["owned"], "initial policy")
    car = int(c("car")["car"], 16)
    c("mod.load", id=PROBE)
    c("mod.unload", id=CLIENT)
    try:
        on_foot = name not in ("snow", "rain", "walkers")
        if on_foot:
            require(g.on_foot(), "starting taxi")
        require(c(PACE, loops=3, cap=0)["ok"], "policy")
        time.sleep(.2)
        if on_foot:
            mot.wait_elapsed(g, 470)
        require(c(PACE)["duration_ns"] == us*1000, "diagnostic clock")
        return dict(case=name, us=us, results=CASES[name](g, us, car))
    finally:
        c("input.release")
        c("mod.unload", id=PROBE)
        c("mod.load", id=CLIENT)
        require(c(CLIENT + ".status")["owned"], "restored policy")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--case", nargs="+", choices=list(CASES), default=list(CASES))
    parser.add_argument("--us", nargs="+", type=int, default=[16000, 4000, 500])
    args = parser.parse_args()
    s.configure("fast")
    for us in args.us:
        require(100 <= us <= 16000, us)
        os.environ["MML_HF1_STEP_US"] = str(us)
        for name in args.case:
            opts = dict(CITY, pedestrians=1) if name == "walkers" else CITY
            result = s.ep.one(s.BUILD, lambda *a: run(*a, name, us), 4, opts)
            print(json.dumps(result), flush=True)


if __name__ == "__main__":
    main()
