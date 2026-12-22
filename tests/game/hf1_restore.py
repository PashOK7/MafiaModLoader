"""Verify early AI ticks after loading a save in the registered x64 lab.

Run one process at a time. A dead process is a failure even if selection,
loading and the first tick all succeeded. Keep the report small.
"""
import argparse
import json
import math
import os
import re
import time

import engine_ports as ep
import mission_load as ml


BUILD = "mafia-re-x64"
DIRECT = "Hf1 load: direct waypoint used for avoidance"


def garage_obstacle(g, root):
    """Recreate the direct segment in the PID 3180 report with a pedestrian in its path."""
    origin = [-5.41268, .00475, -125.13468]
    target = [-2.9974, .15679, -127.38829]
    people = g.call("world.near", at=origin, type=27, radius=.25)["actors"]
    paulie, = [a["actor"] for a in people if a["name"] == "Paulie"]
    blocker = g.spawn_human("Sam", [(v + w) / 2 for v, w in zip(origin, target)])
    try:
        log = root / "mml/logs/mml.log"
        ep.require(DIRECT not in log.read_text(encoding="utf-8", errors="replace"), "already used direct point")
        seq = g.latest()
        order = g.call("human.go", actor=paulie, to=target, run=False, radius=.25)
        done = g.order_end(order, seq, timeout=14)
        ep.require(done and done.get("arrived"), ("Paulie did not arrive", done))
        ep.require(DIRECT in log.read_text(encoding="utf-8", errors="replace"), "avoidance not exercised")
        distance = math.dist(g.pos(paulie), target)
        ep.require(distance < .5, ("wrong final position", distance))
        return round(distance, 3)
    finally:
        g.call("world.remove", actor=blocker)


def run(slot, mode, seconds, profile=4, obstacle=False):
    os.environ["MML_HF1_STATE"] = "1"
    os.environ["MML_LOAD_INDEX"] = mode
    os.environ.pop("MML_HF1_LOAD", None)

    def check(game, root, profile):
        state = ml.inspect(game, root, profile)
        ep.require(state["slot"] == slot and state["alive"] and state["people"], "restore failed")
        started = game.call("engine.state")
        ep.require(started["adapter"] == "hf1", "expected Hf1")
        distance = None
        if obstacle and slot == 290:
            ep.require(profile == 4 and started["mission"] == "mise12-garage", "wrong obstacle scene")
            distance = garage_obstacle(game, root)
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            time.sleep(min(.25, max(0, deadline - time.monotonic())))
            now = game.call("engine.state")
            ep.require(now["mission"] == state["mission"], "mission closed")
        end = game.call("engine.state")
        ticks = end["mission_ticks"] - started["mission_ticks"]
        ep.require(seconds == 0 or ticks > 0, "AI did not advance")
        log = (root / "mml/logs/mml.log").read_text(encoding="utf-8", errors="replace")
        restored = re.findall(r"Hf1 load: player references (\d+) unresolved aims (\d+)", log)
        ep.require(restored, "missing player reference receipt")
        aliases, missing = map(int, restored[-1])
        if profile == 4 and slot == 385:
            ep.require(aliases > 0 and not missing, ("unresolved port targets", aliases, missing))
        return dict(state, ticks=ticks, aliases=aliases, unresolved=missing,
                    direct=DIRECT in log, obstacle_distance=distance)

    row = ep.one(BUILD, check, profile, dict(go="load", save=slot))
    print(json.dumps({key: row[key] for key in ("pid", "slot", "mission", "people", "ticks", "arrival",
                                               "aliases", "unresolved", "direct", "obstacle_distance", "transition")}
                     | {"mode": mode}), flush=True)
    return row


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--save", type=int, action="append", required=True)
    parser.add_argument("--mode", choices=("fast", "off", "verify"), action="append")
    parser.add_argument("--seconds", type=float, default=4)
    parser.add_argument("--obstacle", action="store_true", help="replay the obstructed walk in slot 290")
    args = parser.parse_args()
    if args.obstacle and 290 not in args.save:
        parser.error("--obstacle needs --save 290")
    for slot in args.save:
        ref = None
        for mode in args.mode or ["off", "fast"]:
            row = run(slot, mode, args.seconds, obstacle=args.obstacle)
            if ref:
                ml.same(ref, row)
            else:
                ref = row
