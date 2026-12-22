"""Vary individual Hf1 frame intervals within one simulation, including sub-ms frames.

Each input spans complete periods. Its exact elapsed time therefore does not
depend on the bridge request reaching the first, second or any later update.
This is a clock test, not a graphics throughput benchmark.
"""
import argparse
import json
import math
import os

import hf1_motion as mot
from hf1_motion import PACE, TRACE, CITY, require, s

PATTERNS = {
    "short": (100, 125, 275, 500, 1500, 125, 375, 1000),  # 2,000 updates / second
    "mixed": (250, 500, 1250, 3250, 10000, 750),
    "hitch": (400, 900, 2000, 600, 50000, 150, 10000, 12000, 350, 3600),
}


def span(cycle, ms):
    n, remainder = divmod(ms * 1000, sum(cycle))
    require(remainder == 0 and n, (cycle, ms))
    return n * len(cycle)


def check_trace(g, cycle, ms):
    a = g.call(TRACE, stop=True, fire=True)
    require(a["max_error_ms"] < 1.01, a)
    require(abs(a["held_s"] - ms * .001) < .000001, a)
    require(abs(a["min_dt"] - min(cycle) * 1e-6) < 1e-8 and
            abs(a["max_dt"] - max(cycle) * 1e-6) < 1e-8, a)
    require(a["zeros"] > 0 and a["edges"] == 1 and not a["repeated_edges"] and not a["repeats"], a)
    require(abs(a["updates"] - a["frames"]) <= 1 and abs(a["worlds"] - a["frames"]) <= 1, a)
    require(a["actor"]["pairs"] >= a["updates"] - 1 and not a["actor"]["misses"], a["actor"])
    return a, {k: a[k] for k in ("updates", "zeros", "max_error_ms", "held_s")}


def foot(g, cycle):
    c = g.call
    mot.wait_elapsed(g, 440)
    g.tool("teleport", actor="player", to=[-1973, -4.86, 23], dir=[1, 0, 0])
    mot.wait_elapsed(g, 180)
    before = g.player()
    start = before["pos"]
    require(before["facing"][0] > .99 and math.dist(start, [-1973, -4.86, 23]) < .14, before)
    c(TRACE, start=True)
    c("input.seq", steps=[dict(action="Forwards", frames=span(cycle, 1840), after_frames=span(cycle, 160))])
    mot.wait_elapsed(g, 2540)
    _, run = check_trace(g, cycle, 1840)
    run["dx"] = g.player()["pos"][0] - start[0]
    require(9.14 < run["dx"] < 9.21, run)
    c("input.release")
    # Outside commandblock the VM yields after each instruction.
    script = ["commandblock 1", "getgametime 0", "getticktime 1", "getticktime 2", "commandblock 0",
              "wait 100", "commandblock 1", "getgametime 3", "getticktime 4", "getticktime 5",
              "commandblock 0", "end"]
    done = g.tool("script", code="\n".join(script), flt={"6": 1.})
    v = done["flt"]
    require(done["state"] == "done" and v[3] - v[0] >= 100, done)
    require(v[1] == v[2] and v[4] == v[5] and
            all(min(abs(v[k] - us / 1000) for us in cycle) < .00001 for k in (1, 4)), v)
    c("human.ammo", slot=0, loaded=50, reserve=100)
    c(TRACE, start=True, fire=True)
    since = g.latest()
    c("input.seq", steps=[dict(action="Fire", frames=span(cycle, 1920), after_frames=span(cycle, 160))])
    mot.wait_elapsed(g, 2580)
    a, burst = check_trace(g, cycle, 1920)
    times = a["shots"]
    item = next(i for i in c("human.items")["items"] if i["slot"] == 0)
    events = c("events.since", seq=since, types="SHOT")["events"]
    require(len(times) == len(events) == 17 and item["loaded"] == 33, (times, item))
    burst["shot_span"] = times[-1] - times[0]
    require(abs(burst["shot_span"] - 1.6) <= max(cycle)*1e-6 + .001, times)
    return dict(run=run, burst=burst, script_ms=v[:6])


def taxi(g, cycle):
    c = g.call
    mot.wait_elapsed(g, 320)
    idle = c("car")
    require(idle["speed"] < .01 and abs(idle["rpm"] - 800) < 4 and
            math.dist(idle["pos"], [-1984.88, -4.9, 23.14]) < .02, idle)
    c(TRACE, start=True, car=True)
    gas = span(cycle, 3040)
    start = c(PACE)
    c("input.seq", steps=[dict(action="Accelerate", frames=gas),
                          dict(action="Brake", frames=span(cycle, 1680), after_frames=gas),
                          dict(action="Steer Left", frames=gas, value=.15)])
    mot.wait_elapsed(g, 2680, start["elapsed_ms"])
    moving = c("car")
    mot.wait_elapsed(g, 7200, start["elapsed_ms"])
    end = c("car")
    a, drive = check_trace(g, cycle, 3040)
    ride = a["ride"]
    require(ride["moves"] > 0 and not ride["invalid"], ride)
    drive.update(peak=a["peak_speed"], steer=moving["steer_angle"], yaw=moving["body"]["angular_velocity"][1],
                 speed=end["speed"], pos=end["pos"], solves=ride["moves"], lost=ride["lost"],
                 load=ride["peak_n"], vertical=ride["peak_y"])
    require(7.7 < drive["peak"] < 8.7 and .1 < abs(drive["yaw"]) < .26 and .07 < abs(drive["steer"]) < .15, drive)
    require(end["speed"] == 0 and not any(end["body"]["angular_velocity"]) and not any(end["velocity"]), drive)
    require(all(math.isfinite(x) for x in end["pos"]), end)
    return drive


def run(g, root, profile, name, cycle):
    # The helper's exit action uses a wall clock. Let the door animation
    # finish before starting a controlled simulation-time experiment.
    for cap in mot.clocks(g, [None, 0]):
        if cap is None and name == "foot":
            require(g.on_foot(), "starting taxi")
            mot.wait_elapsed(g, 1400)
        elif cap is None:
            s.ep.wait_until(lambda: g.call("car"), lambda a: a["speed"] < .01 and abs(a["rpm"] - 800) < 3, 90)
        else:
            result = (foot if name == "foot" else taxi)(g, cycle)
    return dict(case=name, cycle=cycle, results=result)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--case", nargs="+", choices=("foot", "taxi"), default=["foot", "taxi"])
    parser.add_argument("--pattern", nargs="+", choices=list(PATTERNS), default=list(PATTERNS))
    args = parser.parse_args()
    s.configure("fast")
    for pattern in args.pattern:
        cycle = PATTERNS[pattern]
        os.environ["MML_HF1_STEP_US"] = ",".join(map(str, cycle))
        for name in args.case:
            result = s.ep.one(s.BUILD, lambda *a: run(*a, name, cycle), 4, CITY)
            print(json.dumps(result), flush=True)


if __name__ == "__main__":
    main()
