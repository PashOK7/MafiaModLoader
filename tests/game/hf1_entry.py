"""Time one main-menu save per fresh Hf1 process through input and Present.

Example: python -B tests/game/hf1_entry.py --save 460 --save 515 --pairs 5
To repeat the full prepared control sweep, use --all --control-only
--wait-control 10. The default control is no-streaming.
Preparation is outside the measurement. --immediate selects as soon as the
menu opens. There is no injected input, pause menu or save-to-save load.
For a scripted lock, --wait-control 10 observes the same scene for up to
ten extra seconds and stops at the first controlled submission.
"""
import argparse
import datetime
import json
import math
import os
import re
import statistics
import time

import hf1_scenes as s


require = s.ep.require
INPUT = re.compile(r"Hf1 load: input (walk|drive|passenger) ([\d.]+) ms tick (\d+) "
                   r"frame ([\d.]+) ms controlled ([\d.]+) ms submissions (\d+)")
FRAME = re.compile(r"Hf1 load: entry frames (\d+) ticks (\d+) input (\d+) second ([\d.]+) ms "
                   r"worst ([\d.]+) ms blocks (\d+) pending (\d+)")
DRAIN = re.compile(r"Hf1 load: stream blocks (\d+) delayed (\d+) batches (\d+) after ([\d.]+) ms max ([\d.]+) ms")
SKIDS = re.compile(r"Hf1 load: tyre marks (\d+) wheels (\d+) deferred (\d+) checked (\d+) failed")
FIRST_LIGHTS = re.compile(r"Hf1 load: first lighting (\d+) queued (\d+) pending")
STOCK = re.compile(r"Hf1 load: storage (\d+)/(\d+) checked (\d+) invalid (\d+) left (\d+)")
OPCODES = re.compile(r"Hf1 load: opcodes (\d+)/(\d+) checked (\d+) mismatches (\d+)")
SECTORS = re.compile(r"Hf1 load: sector sounds (\d+) lists (\d+) items checked (\d+) mismatches (\d+)")
NAMES = re.compile(r"Hf1 load: scene names (\d+) probes (\d+) distinct (\d+) frames "
                   r"checked (\d+) mismatches (\d+) sealed (\d+)")
TEMPLATES = re.compile(r"Hf1 load: model templates (\d+)/(\d+) checked (\d+) mismatches (\d+)")
CHANGES = re.compile(r"Hf1 load: change models (\d+)/(\d+) consumed of (\d+) offered, (\d+) identified, "
                     r"(\d+) checked, (\d+) mismatches")
LIGHTS = re.compile(r"Hf1 load: lights (\d+) queued (\d+) loaded (\d+) retired (\d+) failed "
                    r"(\d+) copies (\d+) batches max ([\d.]+) ms")
BUFFERS = re.compile(r"Hf1 load: vertex candidates (\d+)/(\d+) rebuilds (\d+) largest (\d+) "
                     r"checked (\d+) mismatches (\d+)")
INDICES = re.compile(BUFFERS.pattern.replace("vertex candidates", "index candidates"))
GRID = re.compile(r"Hf1 load: grid vehicles (\d+) rested (\d+) steps (\d+)")
PLACEHOLDERS = re.compile(r"Hf1 load: vehicle placeholders (\d+) matched (\d+)")
REPEATED = re.compile(r"Hf1 RAM: (\d+) repeated, (\d+) checked, (\d+) mismatches")
SCENE = re.compile(r"Hf1 scene cursor: (\d+) reads, (\d+) seeks, (\d+) bytes, (\d+) checked, (\d+) mismatches, (\d+) fallbacks")
CURSORS = re.compile(r"Hf1 archive cursor: (\d+) checked, (\d+) mismatches")
COPIED = re.compile(r"Hf1 RAM: (\d+) early lights, (\d+) bytes")
WALKS = re.compile(r"Hf1 load: frame walks (\d+) checked (\d+) matches (\d+) mismatches (\d+)")
FACES = re.compile(r"Hf1 load: triangle visits (\d+) unique (\d+) faces (\d+) compared (\d+) mismatches (\d+) ([\d.]+) ms")
POSE = re.compile(r"Hf1 pose: (\d+) (.*?) (\S+ \S+ \S+) velocity (\S+ \S+ \S+)")


def stamp(text, pattern):
    m = re.search(r"^(\d\d):(\d\d):(\d\d)\.(\d\d\d) .*?" + pattern, text, re.M)
    require(m, ("missing timestamp", pattern))
    h, m, sec, ms = map(int, m.groups())
    return ((h * 60 + m) * 60 + sec) * 1000 + ms


def measure(text, row):
    slot = row["slot"]
    present = s.SUBMITTED.findall(text.encode("utf-8"))
    frame = row["transition"]["present_ms"]
    require(len(present) == 1 and present[0][0] == b"restore" and float(present[0][1]) == frame and
            "fade dark" not in text and not row["unresolved"] and not row["in_place"], (slot, present, row))
    # The game-thread menu.command receipt includes menu close and dispatch.
    # Its local clock is millisecond-resolution, unlike the load's steady clock.
    select = stamp(text, r"menu\.command \d+ to the loadgame menu")
    submit = stamp(text, r"Hf1 load: first submission restore")
    elapsed = (submit - select) % 86400000
    require(-2 <= elapsed - frame < 30000, ("menu timing", elapsed, frame))
    state = s.ml.RESTORED.search(text)
    result = dict(slot=slot, mission=row["mission"], frame_ms=frame, menu_frame_ms=elapsed,
                  restored=state.groups() if state else None, no_player=row["no_player"],
                  path=None, input_ms=None, menu_input_ms=None, controlled_ms=None, menu_controlled_ms=None,
                  second_ms=None, worst_ms=None, delayed=None, drain_ms=None, max_batch_ms=None)
    frames = FRAME.findall(text)
    if frames:
        n, tick, updates, _, _, initial, pending = map(float, frames[0])
        require(n == 1 and tick > 0 and updates > 0, (slot, frames))
        result.update(first_tick=int(tick), initial=int(initial))
        groups = re.findall(r"Hf1 load: entry frames (\d+) [^\r\n]* geometry (\d+)", text)
        if groups:
            result.update(first_geometry=int(groups[0][1]), last_geometry=int(groups[-1][1]))
        pacing = re.findall(r"Hf1 load: entry frames (\d+) [^\r\n]* locked (\d+) saved (\d+)", text)
        if pacing:
            stamp_frame, calls, saved = map(int, pacing[-1])
            require(calls < stamp_frame and calls <= 10 and saved <= calls * 16, ("locked timers", slot, pacing))
            result.update(locked_timers=calls, locked_saved_ms=saved)
            combined = re.findall(r"Hf1 load: entry frames (\d+) [^\r\n]* combined (\d+)", text)
            if combined:
                n, count = map(int, combined[-1])
                require(n == stamp_frame and (not count or count <= calls and n + count <= int(frames[-1][1])),
                        ("locked presentation", slot, pacing, combined, frames))
                result.update(locked_combined=count)
        if frames[-1][0] == "12":
            result.update(second_ms=float(frames[-1][3]), worst_ms=float(frames[-1][4]))
        if pending:
            m = DRAIN.search(text)
            require(m, ("stream did not drain", slot, frames))
            started, delayed, batches, after, longest = m.groups()
            require(int(started) == initial and int(batches) > 0, ("stream", slot, m.groups()))
            result.update(delayed=int(delayed), batches=int(batches), drain_ms=float(after), max_batch_ms=float(longest))
    player = INPUT.search(text)
    if grid := GRID.search(text):
        vehicles, rest, steps = map(int, grid.groups())
        require(0 <= rest <= vehicles and steps >= rest, ("grid", slot, grid.groups()))
        result.update(grid_cars=vehicles, grid_rest=rest, grid_steps=steps)
    for claimed, matched in PLACEHOLDERS.findall(text):
        require(int(claimed) == int(matched), ("unmatched saved vehicle", slot, claimed, matched))
        result["placeholders"] = result.get("placeholders", 0) + int(claimed)
    for actor, name, xyz, speed in POSE.findall(text):
        poses = result.setdefault("poses", {})
        key = f"{actor} {name}"
        require(key not in poses, ("duplicate pose", key))
        poses[key] = (list(map(float, xyz.split())), list(map(float, speed.split())))
    for lookup in NAMES.finditer(text):
        probes, keys, frames_seen, checks, wrong, sealed = map(int, lookup.groups())
        require(not wrong and keys <= probes and (sealed or checks in (0, probes)), ("scene keys", slot, lookup.groups()))
        result.update(name_probes=probes, name_keys=keys, name_checked=checks, name_overflow=sealed)
    for calls, checked, matches, wrong in WALKS.findall(text):
        require(not int(wrong) and int(checked) in (0, int(calls)), ("frame walk", slot, calls, wrong))
        result["walks"] = result.get("walks", 0) + int(calls)
        result["walk_checks"] = result.get("walk_checks", 0) + int(checked)
        result["walk_matches"] = result.get("walk_matches", 0) + int(matches)
    for match in FACES.finditer(text):
        refs, unique, total, checks, wrong = map(int, match.groups()[:5])
        require(not wrong and unique <= min(refs, total) and checks in (0, total), ("triangles", slot, match.groups()))
        result.update(face_refs=refs, face_visits=unique, faces=total, faces_checked=checks, face_ms=float(match[6]))
    for copies, size in COPIED.findall(text):
        require(0 < int(size) <= 64 << 20 and int(copies), ("early light data", slot, copies, size))
        result["copied_lights"] = result.get("copied_lights", 0) + int(copies)
    for repeated, measured, errors in REPEATED.findall(text):
        require(not int(errors) and int(measured) in (0, int(repeated)), ("repeated reads", slot, repeated, errors))
        result["repeated"] = result.get("repeated", 0) + int(repeated)
        result["repeated_checked"] = result.get("repeated_checked", 0) + int(measured)
    for checked, wrong in CURSORS.findall(text):
        require(not int(wrong), ("read cursor", slot, checked, wrong))
        result["cursor_checks"] = result.get("cursor_checks", 0) + int(checked)
    require(result.get("cursor_checks", 0) >= result.get("repeated_checked", 0), ("no cursor checks", slot))
    for read in SCENE.finditer(text):
        requests, seeks, size, checks, errors, fallbacks = map(int, read.groups())
        require(requests and size >= requests and not errors and checks in (0, requests + seeks),
                ("scene cursor", slot, read.groups()))
        for field, value in (("scene_reads", requests), ("scene_seeks", seeks), ("scene_checks", checks),
                             ("scene_bytes", size), ("scene_fallbacks", fallbacks)):
            result[field] = result.get(field, 0) + value
    for sample in s.ml.PCM.finditer(text):
        used, requested, ready, size, checked, wrong = map(int, sample.groups())
        require(ready <= used <= requested and not checked and not wrong, ("PCM", slot, sample.groups()))
        result.update(pcm_ready=result.get("pcm_ready", 0) + ready, pcm_requests=result.get("pcm_requests", 0) + requested,
                      pcm_used=result.get("pcm_used", 0) + used)
    for probe in SECTORS.finditer(text):
        scans, items, checks, wrong = map(int, probe.groups())
        require(items >= 16 * scans and checks in (0, scans) and not wrong, ("sector sound", slot, probe.groups()))
        result.update(sector_scans=result.get("sector_scans", 0) + scans,
                      sector_items=result.get("sector_items", 0) + items,
                      sector_checked=result.get("sector_checked", 0) + checks)
    for copies in TEMPLATES.finditer(text):
        used, requested, measured, wrong = map(int, copies.groups())
        require(used + measured <= requested and not wrong, ("model template", slot, copies.groups()))
        if "templates" not in result:
            result.update(templates=used, template_checked=measured, template_offered=requested)
    for models in CHANGES.finditer(text):
        used, requested, offered, known, compared, wrong = map(int, models.groups())
        require(used == offered <= known <= requested and not wrong and compared in (0, known) and
                not (compared and used), ("change model", slot, models.groups()))
        result.update(change_models=used, change_names=known, change_checked=compared)
    for words in OPCODES.finditer(text):
        used, requested, measured, wrong = map(int, words.groups())
        require(used <= requested and measured in (0, used) and not wrong, ("opcode", slot, words.groups()))
        if "instructions" not in result:
            result.update(instructions=requested, hits=used, opcode_checked=measured)
    for stock in STOCK.finditer(text):
        used, requested, measured, invalid, left = map(int, stock.groups())
        require(used <= requested and measured in (0, used) and not invalid, ("storage", slot, stock.groups()))
        if "allocations" not in result:
            result.update(allocations=requested, stock=used, stock_checked=measured, stock_left=left)
    for marks in SKIDS.finditer(text):
        wheels, deferred, checked, failed = map(int, marks.groups())
        require(wheels and deferred and checked in (0, deferred) and not failed, ("skid marks", slot, marks.groups()))
        result.update(wheels=wheels, deferred_pairs=deferred, checked_pairs=checked)
    initial_lighting = FIRST_LIGHTS.search(text)
    if initial_lighting:
        initial, left = map(int, initial_lighting.groups())
        require(left <= initial and LIGHTS.search(text), ("lights did not drain", slot, initial, left))
        result.update(lights_at_entry=initial, lights_pending=left)
    for light in LIGHTS.finditer(text):
        queued, loaded, retired, failed, copies, batches, longest = light.groups()
        require(int(queued) == int(loaded) + int(retired) and not int(failed) and
                int(queued) >= result.get("lights_at_entry", 0), ("lightmap", slot, light.groups()))
        result.update(lights=int(loaded), retired=int(retired), light_batches=int(batches),
                      light_max_ms=float(longest), light_copies=int(copies))
    for kind, pattern in (("vertex", BUFFERS), ("index", INDICES)):
        for candidate in pattern.finditer(text):
            hits, requests, rebuilds, size, checked, wrong = map(int, candidate.groups())
            require(not wrong and hits <= requests and checked in (0, requests), (kind, slot, candidate.groups()))
            for label, amount in (("requests", requests), ("checked", checked), ("rebuilds", rebuilds)):
                key = f"{kind}_{label}"
                result[key] = result.get(key, 0) + amount
            result[f"{kind}_buffers"] = max(size, result.get(f"{kind}_buffers", 0))
    if player:
        path, control, tick, first, controlled, submits = player.groups()
        require(result.get("locked_timers", 0) < int(tick), ("timer after input", slot, player.groups()))
        require(frames and float(first) == frame and int(tick) > 0 and
                0 <= float(control) <= float(controlled) and frame <= float(controlled) and
                (int(submits) > 1 or float(controlled) == frame), (slot, frames, player.groups()))
        result.update(path=path, input_ms=float(control), input_tick=int(tick), controlled_ms=float(controlled),
                      menu_input_ms=round(elapsed - frame + float(control)),
                      menu_controlled_ms=round(elapsed - frame + float(controlled)), submissions=int(submits))
    return result


def observe_control(g, text, read, row, limit):
    """Keep the original measurement clock. A later input needs a new submission."""
    if not limit or row["no_player"] or INPUT.search(text):
        return text, None
    # Game+19f3db tests this flag immediately before the three dispatches.
    # control.state covers only a lock requested through the SDK.
    player = int(g.player()["actor"], 16)
    require(player, ("no actor for lock check", row["slot"]))
    data = g.call("mem.read", addr=hex(player + 0xd52), size=1, **{"as": "u8"})
    require(data["value"] in ([0], [1]), ("player lock", data))
    start = time.monotonic()
    while (left := limit - (time.monotonic() - start)) > 0:
        time.sleep(min(.08, left))
        require(g.call("engine.state")["mission"] == row["mission"], ("scene changed", row["slot"]))
        text = read()
        if INPUT.search(text):
            break
    return text, dict(initial_lock=bool(data["value"][0]), extra_s=round(time.monotonic() - start, 3))


def selection_delay(start, target, now):
    """Align the selection to the logged menu age despite launcher polling."""
    local_ms = (now.hour * 3600 + now.minute * 60 + now.second) * 1000 + now.microsecond // 1000
    age = (local_ms - start) % 86400000
    return max(0, target - age / 1000)


def run(slot, tier, immediate, seconds, profile=4, wait_control=0, menu_wait=0, menu_age=0):
    import _winapi as win
    process = None
    log = None
    s.configure("fast")
    os.environ["MML_HF1_LOAD"] = tier
    os.environ.pop("MML_HF1_TRACE", None)

    def check(g, root, profile):
        nonlocal process, log
        s.ep.wait_until(lambda: s.top(g), lambda m: m.get("name") == "mainmenu", 15)
        prepared = None if immediate else s.prepared_ready(root)
        if menu_wait:
            time.sleep(menu_wait)
        require(s.top(g)["name"] == "mainmenu" and g.call("engine.state")["mission"] == "00menu", slot)
        log = root / "mml/logs/mml.log"
        offset = log.stat().st_size
        def read():
            return log.read_bytes()[offset:].decode("utf-8", "replace")
        def align_selection():
            opened = stamp(log.read_text(encoding="utf-8", errors="replace"), r"start: in the main menu")
            delay = selection_delay(opened, menu_age, datetime.datetime.now())
            if delay:
                time.sleep(delay)
        row = s.pick(g, root, profile, slot, "fast", seconds, 990104,
                     before_select=align_selection if menu_age else None)
        text, observed = observe_control(g, read(), read, row, wait_control)
        result = measure(text, row)
        result["menu_wait"] = menu_wait
        result["menu_age"] = menu_age
        result["hud_map"] = "HUD map prepared" in text
        result["skipped_art"] = text.count("Hf1 load: progress artwork skipped")
        result["early_direct"] = "Hf1 RAM: early direct" in text
        if pages := re.search(r"Hf1 RAM: (\d+) pages resident, (\d+) scheduled", text):
            result.update(resident_pages=int(pages[1]), disk_pages=int(pages[2]))
        entire = log.read_text(encoding="utf-8", errors="replace")
        core = re.search(r"Hf1 inventory: mission resources .*? bytes, ([\d.]+) ms", entire)
        result["core_ms"] = float(core[1]) if core else None
        result["selection_age_ms"] = (stamp(text, r"menu\.command \d+ to the loadgame menu") -
                                      stamp(entire, r"start: in the main menu")) % 86400000
        result["stages"] = [round(float(t), 1) for t in
                            re.findall(r"Hf1 inventory: stage \d+ .*? bytes, ([\d.]+) ms", entire)]
        if pool := re.search(r"Hf1 load: props (\d+)/(\d+) consumed", text):
            result["models_from_stock"] = int(pool[1])
        require(result.get("first_tick") or row["no_player"], ("missing entry receipt", slot))
        # Retain this exact process through WM_CLOSE, including failures
        # after the adapter removes its exception logger.
        process = win.OpenProcess(win.SYNCHRONIZE | 0x1000, False, g.call("ping")["pid"])
        return dict(tier=tier, immediate=immediate, prepared=prepared, ticks=row["ticks"],
                    voices=row["voices"], observe=observed, **result)

    try:
        trial = s.checked_game(check, profile)
        require(win.WaitForSingleObject(process, 5000) == win.WAIT_OBJECT_0, ("exit timeout", trial["pid"]))
        trial["exit_code"] = win.GetExitCodeProcess(process)
        require(not trial["exit_code"], ("exit code", trial["pid"], hex(trial["exit_code"])))
        final = log.read_text(encoding="utf-8", errors="replace")
        require("mission closed before graphics on window exit" in final, ("exit order", trial["pid"]))
    finally:
        if process is not None:
            win.CloseHandle(process)
    print(json.dumps(trial), flush=True)
    return trial


def compare(a, b):
    require(all(a[k] == b[k] for k in ("slot", "mission", "no_player", "immediate")), (a, b))
    if not a["no_player"]:
        pos, health, seated, velocity, origin = a["restored"]
        p, h, seat, v, o = b["restored"]
        require(seated == seat and abs(float(health) - float(h)) < .01 and
                all(math.dist(list(map(float, x.split())), list(map(float, y.split()))) < .05
                    for x, y in ((pos, p), (velocity, v), (origin, o))), ("save state mismatch", a, b))
    if a["path"] and a["input_tick"] == 1:
        require(b["path"] == a["path"] and b["input_tick"] == 1, ("lost control", a, b))
    if "poses" in a or "poses" in b:
        ref, now = a.get("poses", {}), b.get("poses", {})
        require(ref.keys() == now.keys(), ("vehicle identities", ref.keys() ^ now.keys()))
        for key in ref:
            require(math.dist(ref[key][0], now[key][0]) < .05 and math.dist(ref[key][1], now[key][1]) < .05,
                    ("vehicle pose", key, ref[key], now[key]))


def summary(rows):
    observed = [r for r in rows if r["path"]]
    def timing(items, key):
        values = sorted(r[key] for r in items if r.get(key) is not None)
        if not values:
            return None
        return dict(n=len(values), minimum=values[0], median=statistics.median(values),
                    p95=values[math.ceil(.95 * len(values)) - 1], maximum=values[-1],
                    within_5_at_60hz=sum(v <= 5000 / 60 for v in values))
    return dict(count=len(rows), scenes=len({r["mission"] for r in rows}),
                first_tick=sum(r.get("first_tick") == 1 for r in rows),
                control_in_first=sum(r.get("submissions") == 1 for r in rows),
                no_player_at_restore=[r["slot"] for r in rows if r["no_player"]],
                control_unobserved=[r["slot"] for r in rows if not r["path"]],
                frame=timing(rows, "menu_frame_ms"), input=timing(observed, "menu_input_ms"),
                controlled_frame=timing(observed, "menu_controlled_ms"),
                second=timing(rows, "second_ms"), worst=timing(rows, "worst_ms"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    targets = parser.add_mutually_exclusive_group(required=True)
    targets.add_argument("--save", action="append", type=int)
    targets.add_argument("--all", action="store_true")
    parser.add_argument("--immediate", action="store_true")
    timing = parser.add_mutually_exclusive_group()
    timing.add_argument("--menu-wait", type=float, default=0,
                        help="seconds to spend in the menu before --immediate selection, outside the measurement")
    timing.add_argument("--menu-age", type=float, default=0,
                        help="aim for this elapsed time since the main menu appeared, in seconds, with --immediate")
    parser.add_argument("--poses", action="store_true",
                        help="include all available vehicle positions and velocities at the synchronous restore")
    parser.add_argument("--seconds", type=float, default=1.2)
    parser.add_argument("--wait-control", type=float, default=0,
                        help="additional seconds to observe a restored player still awaiting control")
    comparison = parser.add_mutually_exclusive_group()
    comparison.add_argument("--pairs", type=int, default=0)
    comparison.add_argument("--control-only", action="store_true",
                            help="run the selected --baseline once per slot, without the fast comparison")
    parser.add_argument("--baseline", default="no-streaming",
                        choices=["no-streaming", "no-blocks", "no-early", "no-init-draw", "no-lightmaps", "no-vb",
                                 "no-skids", "check-skids", "check-vb", "no-stock", "check-stock",
                                 "no-commands", "check-commands", "no-templates", "check-templates", "no-spatial",
                                 "no-sequence", "check-change-models", "no-change-models",
                                 "check-sectors", "no-sectors", "no-extra-pcm", "check-bin", "no-bin",
                                 "no-shared-ref", "check-ib", "no-ib", "no-grid", "no-placeholders",
                                 "check-repeat", "no-repeat", "no-early-data", "no-walk", "check-walk",
                                 "no-priority", "no-early-ui", "no-scene-cursor", "check-scene-cursor", "no-model-cursor",
                                 "no-loading-art", "no-core", "no-early-direct", "no-page-trim", "no-tick-priority",
                                 "no-world-order", "no-extra-scenery", "check-faces", "no-faces", "no-early-effects",
                                 "no-lock-clock", "no-lock-batch"])
    args = parser.parse_args()
    if not math.isfinite(args.menu_wait) or args.menu_wait < 0 or (args.menu_wait and not args.immediate):
        parser.error("--menu-wait requires --immediate and a finite nonnegative delay")
    if not math.isfinite(args.menu_age) or args.menu_age < 0 or (args.menu_age and not args.immediate):
        parser.error("--menu-age requires --immediate and a finite nonnegative delay")
    if not math.isfinite(args.seconds) or args.seconds <= 0 or args.pairs < 0 or not (
            math.isfinite(args.wait_control) and args.wait_control >= 0):
        parser.error("use positive seconds and a nonnegative pair count and observation time")
    if args.poses:
        os.environ["MML_HF1_POSES"] = "1"
    else:
        os.environ.pop("MML_HF1_POSES", None)
    single = []
    def trial(slot, tier):
        return run(slot, tier, args.immediate, args.seconds, wait_control=args.wait_control,
                   menu_wait=args.menu_wait, menu_age=args.menu_age)

    for slot in args.save or s.visible():
        if not args.pairs:
            single.append(trial(slot, args.baseline if args.control_only else "full"))
            continue
        rows = {args.baseline: [], "full": []}
        for i in range(args.pairs):
            for tier in list(rows)[::(-1 if i % 2 else 1)]:
                rows[tier].append(trial(slot, tier))
            compare(rows[args.baseline][-1], rows["full"][-1])
        def medians(trials):
            return {k: round(statistics.median(t[k] for t in trials), 3) for k in
                    ("frame_ms", "menu_frame_ms", "input_ms", "menu_input_ms", "controlled_ms", "menu_controlled_ms",
                     "second_ms", "worst_ms", "drain_ms") if all(t[k] is not None for t in trials)}
        print(json.dumps(dict(slot=slot, pairs=args.pairs, medians={k: medians(v) for k, v in rows.items()})), flush=True)
    if single:
        print(json.dumps(dict(summary=summary(single))), flush=True)


if __name__ == "__main__":
    main()
