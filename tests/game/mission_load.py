"""Check native vs indexed reads on the same saved states in fresh processes.

Run with --ports for both engine labs or --retail for both original builds.
Use --x64 for Hf1 alone, comparing against the first indexed loader.
Use --x64 --ride city to include a direct entry from the Free Ride menu.
Free Ride writes its usual autosave in the lab profile.
The first pass compares native and indexed pointers and warms the OS cache.
Avoid benchmarking during a build. Never flush the user's file cache.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import math
import os
import re
from statistics import median

import engine_ports as ep

INDEX = re.compile(r"load index (\w+): (\d+) calls, (\d+) indexed, (\d+) nodes, (\d+) absent, "
                   r"(\d+) checked, (\d+) mismatches, ([\d.]+) ms lookup")
RAM = re.compile(r"Hf1 RAM: (\d+)/(\d+) reads, (\d+) bytes, (\d+) checked, (\d+) mismatches")
PCM = re.compile(r"Hf1 samples: (\d+)/(\d+) sources, (\d+) ready, (\d+) bytes, (\d+) checked, (\d+) mismatches")
PROPS = re.compile(r"Hf1 load: props (\d+)/(\d+) consumed of (\d+) offered")
ACTORS = re.compile(r"Hf1 load: actor models (\d+)/(\d+) consumed of (\d+) offered, (\d+) checked, (\d+) mismatches")
PLACEMENTS = re.compile(r"Hf1 load: placements (\d+)/(\d+) blocks, (\d+) rows, (\d+) compared, (\d+) mismatches")
SCENERY = re.compile(r"Hf1 load: scenery (\d+)/(\d+) consumed of (\d+) offered, (\d+) identified, "
                     r"(\d+) checked, (\d+) mismatches")
PACK = re.compile(r"Hf1 archive cache: (\d+)/(\d+) reads, (\d+) bytes, (\d+) checked, "
                  r"(\d+) mismatches, (\d+) late, (\d+) available, (\d+) blocks, (\d+) workers, (\d+) failed")
MAPPING = re.compile(r"Hf1 mapped files: (\d+)/(\d+) reads, (\d+) bytes, (\d+) checked, "
                     r"(\d+) mismatches, (\d+) failed")
PLANS = re.compile(r"Hf1 archive cache: .*?ms workers, (\d+) shared, (\d+) captured, (\d+) plan, (\d+) unplanned")
RETAINED = re.compile(r"Hf1 retained entries: (\d+) held, (\d+) reads, (\d+) bytes, (\d+) checked, (\d+) mismatches")
ARRIVAL = re.compile(r"Hf1 arrival: (tick|render) (\d+) open ([\d.]+) ms since tick ([\d.]+) ms")
CHANGES = re.compile(r"Hf1 load: changes (.+?) ([\d.]+) ms")
TRANSITION = re.compile(r"Hf1 load: transition (\w+) ([\d.]+) ms progress (\d+) painted (\d+) "
                        r"earlier presents (\d+) waits (\d+) clears (\d+) timers (\d+) pacing (\d+)"
                        r"(?: reduced (\d+))?(?: first (\d+))?")
RESTORED = re.compile(r"Hf1 state: restored 0 pos (\S+ \S+ \S+) health (\S+) car ([01]) "
                      r"velocity (\S+ \S+ \S+) origin (\S+ \S+ \S+)")
RIDES = {"city": "freeride", "city-night": "freeridenoc", "city-small": "freeitaly",
         "countryside": "freekrajina", "countryside-night": "freekrajinanoc"}


def io_stats(log, mode):
    results = {}
    for size, wrong in re.findall(r"Hf1 music: first (\d+) bytes verified, (\d+) mismatches", log):
        ep.require(mode == "verify" and int(size) == 0x84000 and int(wrong) == 0, ("Ogg data", size, wrong))
        results.setdefault("music_checked", []).append(int(size))
    for size in re.findall(r"Hf1 music: prepared first buffer (\d+) bytes", log):
        ep.require(mode == "fast" and int(size) == 0x84000, ("Ogg prefix", size))
        results.setdefault("music", []).append(int(size))
    ep.require(not re.search(r"Hf1 music: \d+ bytes compared, [1-9]", log), "Ogg continuation differs")
    for fields in re.findall(r"Hf1 load: block copies (\d+) registered (\d+) inherited (\d+) mismatches (\d+)", log):
        copies, named, inherited, wrong = map(int, fields)
        ep.require(copies == named and not wrong and mode == "fast", ("block instance registration", fields))
        results.setdefault("copies", []).append(dict(copies=copies, named=named, inherited=inherited))
    for phase, calls, served, nodes, absent, checked, wrong, ms in INDEX.findall(log):
        if phase != "source":
            continue
        ep.require(int(served) <= int(calls) and not int(wrong) and
                   int(checked) == (int(served) if mode == "verify" else 0), ("sound lookup", served, checked, wrong))
        results.setdefault("sources", []).append(dict(served=int(served), requests=int(calls), checked=int(checked)))
    for fields in PCM.findall(log):
        hits, requests, warm, size, checked, wrong = map(int, fields)
        ep.require(not wrong and warm <= hits + checked <= requests and bool(size) == bool(hits)
                   and not (checked if mode != "verify" else hits), ("mono sources", fields))
        results.setdefault("samples", []).append(dict(served=hits, requests=requests, ready=warm,
                                                     bytes=size, checked=checked))
    for fields in PROPS.findall(log):
        consumed, requested, offered = map(int, fields)
        ep.require(consumed == offered <= requested and mode == "fast", ("prepared model handoff", fields))
        results.setdefault("props", []).append(dict(served=consumed, requests=requested))
    for fields in ACTORS.findall(log):
        used, requested, offered, compared, wrong = map(int, fields)
        ep.require(not wrong and used == offered <= requested and
                   (requested == compared and not used if mode == "verify" else not compared), ("actor models", fields))
        results.setdefault("actors", []).append(dict(served=used, requests=requested, checked=compared))
    for fields in SCENERY.findall(log):
        used, requested, offered, known, compared, wrong = map(int, fields)
        ep.require(not wrong and used == offered <= known <= requested and
                   (known == compared and not used if mode == "verify" else not compared), ("scene models", fields))
        results.setdefault("scenery", []).append(dict(served=used, requests=requested, known=known, checked=compared))
    for fields in PLACEMENTS.findall(log):
        hits, groups, rows, checked, wrong = map(int, fields)
        ep.require(not wrong and hits + checked <= groups and bool(rows) == bool(hits + checked)
                   and not (checked if mode != "verify" else hits), ("placement list", fields))
        results.setdefault("placements", []).append(dict(served=hits, requests=groups, rows=rows, checked=checked))
    for label, match in (("archive", PACK), ("mapped", MAPPING)):
        for values in match.findall(log):
            served, reads, size, checked, wrong, *more, failed = map(int, values)
            ep.require(0 <= served <= reads and not wrong and not failed and
                       checked == (served if mode == "verify" else 0), (label, values))
            entry = dict(served=served, requests=reads, bytes=size, checked=checked)
            if more:
                late, available, blocks, workers = more
                ep.require(late + served <= reads and 0 <= workers <= blocks and
                           (not served or workers > 0), values)
                entry.update(late=late, available=available, blocks=blocks, workers=workers)
            results.setdefault(label, []).append(entry)
    plans = PLANS.findall(log)
    if plans:
        ep.require(len(plans) == len(results["archive"]), "missing archive statistics")
        for entry, values in zip(results["archive"], plans):
            shared, captured, pages, unplanned = map(int, values)
            ep.require(entry["late"] + unplanned + entry["served"] <= entry["requests"] and
                       shared <= entry["bytes"] and captured <= pages * (64 << 10) and
                       (not pages or mode != "verify"), (entry, values))
            entry.update(shared=shared, captured=captured, plan=pages, unplanned=unplanned)
    for fields in RAM.findall(log):
        hits, reads, size, checked, wrong = map(int, fields)
        ep.require(hits <= reads and not wrong and checked == (hits if mode == "verify" else 0), fields)
        results.setdefault("ram", []).append(dict(served=hits, requests=reads, bytes=size, checked=checked))
    for fields in RETAINED.findall(log):
        held, reads, size, checked, wrong = map(int, fields)
        ep.require(not wrong and checked == (reads if mode == "verify" else 0), fields)
        results.setdefault("retained", []).append(dict(held=held, reads=reads, bytes=size, checked=checked))
    return results


def arrival(log, seconds):
    # Menu and gameplay have independent clocks. Do not let a quick
    # MissionLoaded hide synchronous change-file work on the next update.
    start = log.rfind("Hf1 arrival: tick 1 open ")
    if start < 0:
        return None
    rows = ARRIVAL.findall(log[start:])
    ticks = [(int(i), float(t), float(dt)) for kind, i, t, dt in rows if kind == "tick"]
    renders = [float(t) for kind, i, t, dt in rows if kind == "render"]
    if len(ticks) < 4 or not renders:
        return None
    ep.require([i for i, t, dt in ticks[:4]] == [1, 2, 3, 4] and
               abs(seconds * 1000 - ticks[0][1]) < 40 and renders[0] >= ticks[0][1], (seconds, rows))
    return dict(first_render_ms=renders[0], tick4_ms=ticks[3][1], max_gap_ms=max(t[2] for t in ticks[1:4]))


def transition(log, fresh=True):
    pos = log.rfind("Hf1 arrival: tick 1 open ") if fresh else 0
    match = TRANSITION.search(log, pos) if pos >= 0 else None
    if not match:
        return None
    kind, ms, count, drawn, earlier, waits, clears, timers, pacing, reduced, first = match.groups()
    ep.require(0 <= int(first or 0) <= 16, ("invalid initial interval", first))
    return dict(entry=kind, present_ms=float(ms), requested=int(count), painted=int(drawn),
                earlier=int(earlier), waits=int(waits), clears=int(clears), timers=int(timers),
                pacing_ms=int(pacing), reduced=int(reduced or 0), first_ms=int(first or 0))


def game_records(log):
    ep.require("Hf1 load: invalid game record layout" not in log, "invalid restored game record")
    rows = []
    for size, stride, nodes, drops, complete in re.findall(
            r"Hf1 load: game record (\d+) bytes stride (\d+) paths (\d+) weapons (\d+) complete (\d+)", log):
        ep.require(complete == "1", ("incomplete game record", size, stride, nodes, drops))
        rows.append(dict(size=int(size), stride=int(stride), nodes=int(nodes), weapons=int(drops)))
    return rows


def boarded_after_restore(g):
    """A startup script can put an initially unseated player in a moving car."""
    player = g.player()
    vehicle = player.get("vehicle")
    if not vehicle:
        return None
    actor, car = player["actor"], vehicle["actor"]
    events = g.call("events.since", seq=0, limit=900)["events"]
    loaded = max(e["seq"] for e in events if e["type"] == "GAME_LOADED")
    if not any(e["seq"] > loaded and e["type"] == "VEHICLE_ENTERED" and
               e["data"].get("actor") == actor and e["data"].get("vehicle") == car for e in events):
        return None
    # Read both world positions on one game tick. Separate queries would
    # include the distance travelled while the second request was queued.
    near = {a["actor"]: a for a in g.call("world.near", at=car, radius=12)["actors"]}
    ep.require(actor in near and car in near and near[car].get("name"), "missing passenger or vehicle")
    return dict(name=near[car]["name"], type=vehicle["type"], local=player["pos_local"],
                offset=[p - v for p, v in zip(near[actor]["pos"], near[car]["pos"])],
                speed=g.call("car", car=car)["speed"])


def inspect(g, root, profile, ride=None):
    if ride:
        ep.free_ride(g, profile)
        events = g.call("events.since", seq=0, limit=900)["events"]
        def event(kind):
            return next(e for e in events if e["type"] == kind and e["data"]["name"] == RIDES[ride])
        ready, opened = event("MISSION_LOADED"), event("MISSION_OPEN")
        player, progress = g.player(), g.call("profile.progress")
        result = dict(garage=progress["garage"], steal_cars=progress["steal_cars"],
                      mission=ready["data"]["name"], slot=ride, seconds=round(ready["t"] - opened["t"], 3),
                      pos=player["pos"], health=player["health"], alive=player["alive"],
                      people=len(g.call("humans.list")["humans"]),
                      inventory=[(x["slot"], x["id"], x["loaded"], x["reserve"])
                                 for x in g.call("human.items")["items"]])
    else:
        result = ep.checkpoint(g, root, profile)
    def read_log():
        return (root / "mml/logs/mml.log").read_text(encoding="utf-8", errors="replace")
    if g.build == "mafia-re-x64" and os.getenv("MML_HF1_STATE"):
        log = ep.wait_until(read_log, lambda s: arrival(s, result["seconds"]) and transition(s), seconds=10)
        result["arrival"] = arrival(log, result["seconds"])
        result["records"] = game_records(log)
        change = result["transition"] = transition(log)
        ep.require(change["present_ms"] + 1 >= result["arrival"]["first_render_ms"], change)
        if os.environ["MML_LOAD_INDEX"] == "fast" and os.getenv("MML_HF1_LOAD") not in ("previous", "progress"):
            ep.require(change["painted"] == 0, change)
            if os.getenv("MML_HF1_LOAD") != "blink":
                ep.require(change["earlier"] == 0, change)
        result["changes"] = [(name, float(ms)) for name, ms in CHANGES.findall(log)]
    else:
        log = read_log()
    stats = {}
    mode = os.environ["MML_LOAD_INDEX"]
    for phase, calls, indexed, nodes, absent, checked, wrong, ms in INDEX.findall(log):
        ep.require(int(wrong) == 0, (g.build, phase, wrong))
        if mode == "verify":
            ep.require(checked == indexed, phase)
        else:
            ep.require(int(checked) == 0 and (mode != "off" or int(indexed) == 0), phase)
        row = stats.setdefault(phase, [0, 0, 0, 0.0])
        for i, n in enumerate((calls, indexed, absent, ms)):
            row[i] += float(n) if i == 3 else int(n)
    for row in stats.values():
        row[3] = round(row[3], 3)
    result["readers"] = stats
    if g.build == "mafia-re-x64":
        result["io"] = io_stats(log, mode)
        if not ride and os.getenv("MML_HF1_STATE"):
            observed = RESTORED.findall(log)
            ep.require(len(observed) == 1, ("missing synchronous save state", observed))
            pos, hp, seated, vel, origin = observed[0]
            result["restored"] = dict(pos=list(map(float, pos.split())), health=float(hp), car=int(seated),
                                      velocity=list(map(float, vel.split())), origin=list(map(float, origin.split())))
            if not int(seated):
                result["boarded"] = boarded_after_restore(g)
    return result


def same(a, b):
    for key in ("mission", "slot", "inventory", "garage", "steal_cars"):
        ep.require(a[key] == b[key], (key, a[key], b[key]))
    ep.require(a["people"] and b["people"] and a["alive"] and b["alive"], "actors")
    moving = False
    if "restored" in a or "restored" in b:
        # A player already driving can move metres between the load and
        # a bridge query. Compare the seat and the world-space car before
        # simulation in that case, keeping the live check for stationary starts.
        x, y = a["restored"], b["restored"]
        ep.require(x["car"] == y["car"] and abs(x["health"] - y["health"]) < .01 and
                   math.dist(x["pos"], y["pos"]) < .05 and math.dist(x["origin"], y["origin"]) < .05 and
                   math.dist(x["velocity"], y["velocity"]) < .01, ("restored", x, y))
        moving = x["car"] and min(math.hypot(*x["velocity"]), math.hypot(*y["velocity"])) > .05
        # A scripted boarding is later than the synchronous check above.
        # Compare the vehicle, seat and world-space offset, keeping the
        # same tolerance while the truck travels between bridge queries.
        first, second = a.get("boarded"), b.get("boarded")
        if first or second:
            ep.require(first and second and first["name"] == second["name"] and first["type"] == second["type"]
                       and math.dist(first["local"], second["local"]) < .05
                       and math.dist(first["offset"], second["offset"]) < .05, ("boarded", first, second))
            moving = min(first["speed"], second["speed"]) > .05
    ep.require(abs(a["health"] - b["health"]) < .01 and (moving or math.dist(a["pos"], b["pos"]) < .05),
               ("player", a["pos"], b["pos"]))


def measure(pool, builds, profiles, slot, repeats, compare=None):
    reference, results = {}, {}
    hf1 = builds == ("mafia-re-x64",)
    if hf1:
        os.environ["MML_HF1_STATE"] = "1"
    baseline = (compare or "previous") if hf1 else "off"
    sequence = ["verify"]
    for i in range(repeats):
        sequence.extend(("fast", baseline) if i % 2 else (baseline, "fast"))
    for mode in sequence:
        os.environ["MML_LOAD_INDEX"] = mode if mode in ("verify", "off") else "fast"
        os.environ["MML_HF1_LOAD"] = mode if mode not in ("verify", "fast", "off") else "full"
        if slot in RIDES:
            params = dict(go="freeride", kind=slot, police=0, pedestrians=0, traffic=0)
            if slot == "city":
                params.update(place="Hoboken")
            jobs = [pool.submit(ep.one, b, lambda g, root, p: inspect(g, root, p, slot),
                                profiles[b], params) for b in builds]
        else:
            jobs = [pool.submit(ep.one, b, inspect, profiles[b], dict(go="load", save=slot)) for b in builds]
        pair = [job.result() for job in jobs]
        if builds == ep.BUILDS:
            same(*pair)
        for row in pair:
            b = row["build"]
            ep.require(row["slot"] == slot, row["slot"])
            same(reference.setdefault(b, row), row)
            stats = row["readers"]
            if slot in RIDES and mode in ("fast", "verify"):
                # The menu itself uses resources, so its successful
                # initialization alone must not qualify a direct entry.
                ep.require(sum(len(row["io"].get(k, [])) for k in ("archive", "ram")) >= 2 and
                           stats.get("resource", [0])[0] > 100, ("missing direct load", slot, row))
            print(json.dumps(dict(mode=mode, **{k: row[k] for k in ("io", "restored", "boarded", "arrival", "changes", "transition") if k in row}, **{k: row[k] for k in (
                "build", "pid", "slot", "mission", "people", "seconds", "readers")})), flush=True)
            if slot == 375 and row["mission"] == "mise15-mesto":
                expected = ["cache"]
                if b == "mafia-re-x64":
                    expected.append("collision")
                    if mode not in ("previous", "off"):
                        expected += ["resource", "scene", "model", "children", "texture_find", "texture_stat"]
                    if hf1 and mode in ("verify", "fast"):
                        expected.append("loose_open")
                        ep.require(any(name.lower() == "dif15g.chg" for name, _ in row["changes"]),
                                   ("missing scripted load", row["changes"]))
                if mode == "verify":
                    expected.append("script")
                for phase in expected:
                    ep.require(phase in stats and stats[phase][0] and
                               (mode == "off" or stats[phase][1]), (b, phase, mode))
            results.setdefault(b, {}).setdefault(mode, []).append(row)
    for b, rows in results.items():
        times = {key: [row["seconds"] for row in samples] for key, samples in rows.items()}
        arrival_stats = {}
        if hf1:
            for key in (baseline, "fast"):
                arrival_stats[key + "_arrival"] = {
                    field: round(median(row["arrival"][field] for row in rows[key]), 3)
                    for field in ("first_render_ms", "tick4_ms", "max_gap_ms")}
                arrival_stats[key + "_present_ms"] = round(median(row["transition"]["present_ms"] for row in rows[key]), 3)
        native, fast = (median(times[k]) for k in (baseline, "fast"))
        print(json.dumps(dict(build=b, slot=slot, samples=repeats,
                              **{(baseline + "_s" if hf1 and baseline != "off" else "native_s"): native},
                              fast_s=fast, min_s=min(times["fast"]), max_s=max(times["fast"]),
                              saved_pct=round(100 * (native-fast) / native, 1), **arrival_stats)), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--ports", action="store_true")
    group.add_argument("--x64", action="store_true")
    group.add_argument("--retail", action="store_true")
    parser.add_argument("--save", type=int, action="append")
    parser.add_argument("--ride", choices=tuple(RIDES), action="append")
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--baseline", choices=("previous", "off", "files", "mapped", "pack", "seek", "textures-native",
                                               "native-diff", "native-open", "no-resident", "progress", "blink", "no-clock",
                                               "no-park", "no-voices", "no-warm-names", "full-draw", "per-tick", "no-transfer",
                                               "no-preload", "no-ready", "no-props", "no-samples",
                                               "no-materials", "no-placements", "no-scenery", "native-stream",
                                               "no-actors", "native-sources", "native-copy", "native-first", "no-music"),
                        help="Hf1 only. Use off to compare to native readers and loading screen.")
    parser.add_argument("--profile", type=int, default=4)
    parser.add_argument("--profile10", type=int, default=0)
    args = parser.parse_args()
    if (args.baseline or args.ride) and not args.x64:
        parser.error("--baseline and --ride require --x64")
    ep.require(args.repeats > 0, "positive repeats required")
    builds = ("mafia-re-x64",) if args.x64 else ep.BUILDS if args.ports else ("1.2", "1.0")
    profiles = {b: args.profile10 if b == "1.0" else args.profile for b in builds}
    with ThreadPoolExecutor(2) as pool:
        for slot in (args.save or []) + (args.ride or []) or [375, 155, 465]:
            measure(pool, builds, profiles, slot, args.repeats, args.baseline)


if __name__ == "__main__":
    main()
