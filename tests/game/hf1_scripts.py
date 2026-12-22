"""Timed native mission commands on the variable Hf1 clock.

Use the engine compiler and the SDK scheduler. Each delay uses its own
start phase. An ordinary instruction remains one update outside a block.
"""
import argparse
import json
import os

from hf1_motion import CLIENT, CITY, require, s
from hf1_irregular import PATTERNS

CLOCKS = {"16": (16000,), "4": (4000,), "0.5": (500,), **PATTERNS}
CASES = (
    ("pair", ["wait 103", "getgametime 2", "wait 67"], 170),
    ("zero", ["wait 0", "getgametime 2", "wait 0"], 0),
    ("short", ["wait 1"] * 15, 15),
    ("volume", ["wait flt[6]", "getgametime 2", "soundfade -1, 67, 1, 0", "wait 9"], 179),
    ("loop", ["label 1", "let flt[7] = flt[7] + 1", "wait 17", "if flt[7] < 9, 1, -1"], 153),
)


def verify(cycle, done, case):
    name, _, ms = case
    v, n = done["flt"], done["ticks"]
    require(done["state"] == "done" and n and len(v) >= 7, done)
    require(name != "loop" or v[7] == 9, done)
    # The first and last GETTICKTIME identify possible phases even when
    # durations repeat. Match the first crossing of each native delay.
    for phase, first in enumerate(cycle):
        if abs(first - 1000*v[1]) > .01:
            continue
        dt = [cycle[(phase + i) % len(cycle)] for i in range(n)]
        if abs(dt[-1] - 1000*v[4]) > .01:
            continue
        if ms and not sum(dt[:-1]) < ms*1000 <= sum(dt):
            continue
        if not ms and n != 1:
            continue
        if abs(sum(dt[1:]) / 1000 - (v[3] - v[0])) > 1.001:
            continue
        if name in ("pair", "volume"):
            pos = 0
            for duration in dt:
                pos += duration
                if pos >= 103000:
                    break
            if abs((pos - first) / 1000 - (v[2] - v[0])) > 1.001:
                continue
        return [n, sum(dt), v[1], v[4]]
    raise AssertionError((cycle, name, n, v))


def check(g, root, profile, cycle):
    results = {}
    c = g.call
    # Use the shipped client. Opening ticks can belong to the native
    # startup sequence before the paced loop begins.
    s.ep.wait_until(lambda: c(CLIENT + ".status"),
                    lambda a: a["owned"] and a["active"] == 1 and a["steps"] > 30 and
                    a["duration_ns"] in {us * 1000 for us in cycle}, 45)

    def start(code, **args):
        return g.tool("call", method="script.run", params=dict(code=code, timeout_ms=90000, **args))["id"]

    def read(handle):
        return s.ep.wait_until(lambda: c("script.state", id=handle),
                               lambda x: x["state"] != "running", 95)

    for case in CASES:
        name, code, _ = case
        lines = (["commandblock 1", "getgametime 0", "getticktime 1"] + code +
                 ["getgametime 3", "getticktime 4", "commandblock 0", "end"])
        done = read(start("\n".join(lines), flt={"6": 103.3, "7": 0.}))
        results[name] = verify(cycle, done, case)
    if len(cycle) == 1:
        programs = []
        for ms in (170, 65, 110, 31, 170):
            script = "getgametime 0\nwait %d\ngetgametime 1\nend" % ms
            programs.append((ms, start(script)))
        for ms, handle in programs:
            done = read(handle)
            n = (ms*1000 + cycle[0]-1) // cycle[0]
            require(done["state"] == "done" and done["ticks"] == n + 2, done)
            require(abs(done["flt"][1] - done["flt"][0] - (n+1)*cycle[0]/1000) <= 1, done)
        results["parallel"] = len(programs)
    handle = c("script.run", code="commandblock 1\nwait 30000\ncommandblock 0\nend")["id"]
    require(c("script.state", id=handle)["state"] == "running", handle)
    require(c("script.stop", id=handle)["stopped"] == 1, handle)
    require(c("script.state", id=handle)["state"] == "stopped", handle)
    return dict(cycle=cycle, results=results)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pattern", nargs="+", choices=list(CLOCKS), default=list(CLOCKS))
    args = parser.parse_args()
    s.configure("fast")
    for pattern in args.pattern:
        cycle = CLOCKS[pattern]
        os.environ["MML_HF1_STEP_US"] = ",".join(map(str, cycle))
        result = s.ep.one(s.BUILD, lambda *a: check(*a, cycle), 4, CITY)
        print(json.dumps(result), flush=True)


if __name__ == "__main__":
    main()
