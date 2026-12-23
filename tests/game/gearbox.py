"""Transmission handoff on a real driver. Each case owns a fresh lab process.

    python -B tests/game/gearbox.py --retail --profile 4 --profile10 Run
    python -B tests/game/gearbox.py --profile 4 --win32
    python -B tests/game/gearbox.py --build mafia-re-x86 --profile 4
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json

import engine_ports as ep
from engine_ports import require, wait_until
from mml_game import ToolError

PROBE = "sdk_interop_probe"
FUNCTIONS = ("car_gearbox_state", "car_gearbox_set", "car_gearbox_provider")
GEAR, MANUAL, AUTO, CLUTCH = 1, 2, 4, 8


def exercise(g, root, profile):
    c = g.call
    if g.build in ep.BUILDS:
        ep.free_ride(g, profile)
    else:
        wait_until(lambda: g.player(), lambda r: r.get("vehicle"))
    sdk = c("sdk.capabilities")
    require(set(FUNCTIONS).issubset(sdk["functions"]), sdk.get("missing", []))
    row = c("mod.load", id=PROBE)
    runtime = row.get("runtime", "native")

    def state():
        return c("gearbox.state")

    def probe(**args):
        return c(PROBE + ".gearbox", **args)

    def rejected(method, **params):
        try:
            c(method, **params)
        except ToolError as e:
            require("gearbox." in str(e) and "unknown method" not in str(e), e)
        else:
            raise RuntimeError(f"accepted invalid {params}")

    def shift(target, owner="bridge"):
        last = wait_until(state, lambda s: s["selector_owner"] == owner and
                          s["target"] == s["gear"] == s["effective_gear"] == target and
                          not s["automatic"] and s["result"] == "accepted")
        require(last["gear_max"] >= target, last)
        return last

    try:
        # The taxi also checks the actual upper bound on low-gear-count cars.
        first = state()
        start = probe()
        require(start["driven"] and start["max"] == first["gear_max"] and not first["flags"], (start, first))
        require(not probe(op="hold", flags=GEAR, gear=start["max"] + 1)["ok"], start)
        for bad in (dict(gear=-2), dict(gear=first["gear_max"] + 1), dict(gear=2**32),
                    dict(gear=1.5), dict(gear=1, automatic=False), dict(pedal=-.1),
                    dict(pedal=1.01), dict(car="player", gear=1)):
            rejected("gearbox.set", **bad)
        require(not probe(op="hold", flags=GEAR | MANUAL, gear=1)["ok"], "conflicting flags")
        require(c("gearbox.set", gear=0, pedal=1, car=first["car"])["queued"], first)
        neutral = shift(0)
        require(neutral["clutch_limit"] == 0 and neutral["clutch_owner"] == "bridge", neutral)
        # Observe every native input while the bridge holds neutral. An
        # edge slipping through for one frame must be visible to the probe.
        require(probe(op="provide", **{"pass": True})["ok"], "observer")
        g.tool("input", steps=[{"action": name, "ms": 85} for name in
                              ("Gear Up", "Gear Down", "Manual/Auto Gearing", "Clutch")])
        observed = probe()
        require(observed["calls"] > 1 and not observed["failures"] and not observed["auto"] and
                observed["selected"] == observed["engaged"] == 2, observed)
        require(probe(op="hold", flags=CLUTCH, pedal=.5, priority=7)["ok"], "pedal")
        half = wait_until(state, lambda s: s["clutch_owner"] == PROBE and 0 < s["clutch_limit"] < 1)
        require(half["selector_owner"] == "bridge" and half["pedal"] == .5, half)
        require(probe(op="provide", flags=GEAR, gear=1, priority=7)["ok"], "provider")
        shift(1, PROBE)
        callback = wait_until(probe, lambda p: p["calls"] > 2 and p["effective"] == 1)
        require(callback["driven"] and not callback["failures"] and callback["gear"] == 1 and
                callback["result"] == 1 and callback["flags"] == GEAR | CLUTCH and callback["limit"] == 0, callback)
        require(state()["clutch_owner"] == "bridge", "pedal priority not released")
        c("mod.reload", id=PROBE)
        shift(0)
        require(not probe()["calls"], "provider survived reload")
        c("gearbox.release")
        restored = state()
        require(not restored["flags"] and first["automatic"] == restored["automatic"], restored)
        require(probe(op="hold", flags=MANUAL)["ok"], "manual")
        wait_until(state, lambda s: s["flags"] == MANUAL and not s["automatic"])
        g.tool("input", steps=[{"action": "Gear Up", "ms": 80}])
        wait_until(state, lambda s: s["gear"] == 1 and not s["automatic"])
        require(probe(op="hold", flags=AUTO)["ok"], "automatic")
        wait_until(state, lambda s: s["flags"] == AUTO and s["automatic"])
        require(probe(op="release")["ok"], "release")
        require(not state()["flags"] and state()["automatic"] == first["automatic"], state())

        # Find a car that supports fourth. Do not invent a fourth ratio on the taxi.
        model = c("car")["model"]
        if first["gear_max"] < 4:
            for candidate in ("Caesar 8C 2300 Racing", "Brubaker 4WD", "Thor 812 Cabriolet FWD", "Crazy Horse"):
                car = g.tool("spawn", car=candidate, at="car", ahead=9)["actor"]
                if c("car", car=car)["gear_max"] >= 4:
                    model = candidate
                    break
                c("world.remove", actor=car)
            else:
                raise RuntimeError("no four-speed test car")
            c("gearbox.set", gear=0)
            shift(0)
            require(g.on_foot(), "exit taxi")
            require(not probe()["driven"], "last HUD car still controlled")
            rejected("gearbox.set", gear=1)
            c("world.seat", actor="player", car=car, seat=0)
            wait_until(probe, lambda d: d["driven"])
        current = state()
        require(current["gear_max"] >= 4 and not current["flags"], current)
        path, seen = [], []
        for gear in (3, 0, 4, 2, 0, -1, 0):
            require(probe(op="provide", flags=GEAR, gear=gear, priority=5)["ok"], gear)
            engaged = shift(gear, PROBE)
            captured = wait_until(probe, lambda s: s["calls"] > 1 and s["engaged"] & (1 << (gear + 1)))
            require(not captured["failures"] and captured["target"] == gear, captured)
            if path:
                legal = 2 | (1 << (path[-1] + 1)) | (1 << (gear + 1))
                require(not ((captured["selected"] | captured["engaged"]) & ~legal), captured)
            path.append(engaged["effective_gear"])
            seen.append([captured["selected"], captured["engaged"]])
        c("mod.unload", id=PROBE)
        after = state()
        require(not after["flags"] and after["automatic"] == current["automatic"], after)
        c("gearbox.set", gear=0)
        shift(0)
        require(g.on_foot(), "exit held manual mode")
        rejected("gearbox.state")
        rejected("gearbox.set", car=current["car"], gear=1)
        require(c("gearbox.release")["released"], "release after exit")
        return dict(runtime=runtime, taxi_max=first["gear_max"], model=model, gears=current["gear_max"],
                    sequence=path, observed=seen, buttons=True, exit=True, clutch=half["clutch_limit"], restored=True)
    finally:
        c("gearbox.release")
        if any(m["id"] == PROBE and m["loaded"] for m in c("mods.list")):
            c("mod.unload", id=PROBE)


def run(opt):
    params = dict(go="freeride", kind="city", place="Hoboken", traffic=0, pedestrians=0, police=0)

    def verify(build, profile, target=None, worker=False):
        result = ep.one(build, exercise, profile, params, target=target)
        require(result["runtime"] == ("compat32" if worker else "native"), result)
        print(json.dumps(result), flush=True)

    if opt.retail:
        with ThreadPoolExecutor(2) as pool:
            jobs = [pool.submit(verify, build, profile) for build, profile in
                    (("1.2", opt.profile), ("1.0", opt.profile10))]
            for job in jobs:
                job.result()
        return
    target = opt.lab or opt.build
    verify(opt.build, opt.profile, target)
    if opt.win32:
        import hf1_compat32
        with hf1_compat32.retail_mods(target=target):
            verify(opt.build, opt.profile, target, True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--retail", action="store_true", help="run both registered retail games together")
    parser.add_argument("--build", choices=ep.BUILDS, default="mafia-re-x64")
    parser.add_argument("--lab")
    parser.add_argument("--profile", type=int, required=True)
    parser.add_argument("--profile10", help="profile name for 1.0")
    parser.add_argument("--win32", action="store_true", help="also load the retail probe in the x64 worker")
    options = parser.parse_args()
    if options.retail and (not options.profile10 or options.lab or options.win32):
        parser.error("--retail requires --profile10 and uses the two retail labs")
    if options.win32 and options.build != "mafia-re-x64":
        parser.error("--win32 requires the x64 host")
    run(options)
