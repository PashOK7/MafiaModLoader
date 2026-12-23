"""Check real Hf1 load-menu transitions, including scenes without a player.

The launcher's go=load waits for a controllable character. A chapter that
starts with a cinematic can be running long before that happens. Enter the
menu by its normal commands and check the slot, mission and device instead.
"""
import argparse
import json
import math
import os
import re
import statistics
import time

import engine_ports as ep
import mission_load as ml


BUILD = "mafia-re-x64"


def checked_game(check, profile):
    """Include the graph shutdown after the last in-game assertion."""
    root = None
    old = set()

    def wrapper(g, folder, profile):
        nonlocal root, old
        root = folder
        old = set((root / "mml/crash").glob("Game_*"))
        return check(g, folder, profile)

    row = ep.one(BUILD, wrapper, profile, dict(go="menu"))
    new = set((root / "mml/crash").glob(f"Game_{row['pid']}_*")) - old
    log = (root / "mml/logs/mml.log").read_text(encoding="utf-8", errors="replace")
    ep.require(not new and "[crash] exception" not in log, ("Hf1 shutdown", row["pid"], new))
    ep.require(not re.search(r"Hf1 music: .*?, [1-9]\d* mismatches", log), ("Hf1 music", row["pid"]))
    return row


VOICE = re.compile(r"Hf1 load: voice copies (\d+) opened (\d+) plays (\d+) failed (\d+) released (\d+) (\w+)")


def voices(log):
    result = []
    for *values, phase in VOICE.findall(log):
        copies, opened, played, failed, released = map(int, values)
        ep.require(not failed and opened <= copies and released <= copies, ("voice failure", values))
        result.append(dict(phase=phase, copies=copies, opened=opened, played=played, released=released))
    return result


def configure(mode):
    os.environ["MML_HF1_STATE"] = "1"
    os.environ["MML_LOAD_INDEX"] = mode
    os.environ.pop("MML_HF1_LOAD", None)


def top(g):
    return (g.call("menu.state")["menus"] or [{}])[0]


def pick(g, root, profile, slot, mode, seconds, command, before_select=None, *, expect_progress=False):
    def read():
        return (root / "mml/logs/mml.log").read_text(encoding="utf-8", errors="replace")

    saves = g.call("profile.progress")["saves"]
    label = next(s["name"] for s in saves if s["slot"] == slot)
    ep.require(label and sum(s["name"] == label for s in saves) == 1, ("ambiguous slot", slot))
    g.call("menu.command", command=command)
    menu = ep.wait_until(lambda: top(g), lambda m: m.get("name") == "loadgame")
    rows = [c["id"] for c in menu["controls"] if c.get("text") == label and 100 <= c["id"] < 1000]
    ep.require(len(rows) == 1, ("load row", slot, label, rows))
    before = len(read())
    old = g.call("engine.state")
    seq = g.latest()
    if before_select:
        before_select()
    g.call("menu.command", command=rows[0])
    loaded = g.wait("GAME_LOADED", filter={"slot": slot}, since=seq, timeout=30)
    ep.require(loaded, ("missing GAME_LOADED", slot))
    # SaveGameLoad can restore an already open scene without a new
    # mission lifetime. GAME_LOADED still has to identify the exact slot.
    opened = g.call("events.since", seq=seq, types="MISSION_OPEN", limit=10)["events"]
    if opened:
        state = g.wait("MISSION_LOADED", since=opened[-1]["seq"], timeout=30)
        ep.require(state and state["data"]["name"] == opened[-1]["data"]["name"], ("mission", slot, opened))
        mission = state["data"]["name"]
    else:
        mission = old["mission"]
        ep.require(command == 103 and mission and mission != "00menu", ("unexpected in-place load", slot))
    first = g.call("engine.state")
    ep.require(first["adapter"] == "hf1" and first["mission"] == mission, mission)
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        time.sleep(min(.25, max(0, deadline - time.monotonic())))
        now = g.call("engine.state")
        ep.require(now["mission"] == mission, ("scene changed", mission, now["mission"]))
    end = g.call("engine.state")
    ticks = end["mission_ticks"] - first["mission_ticks"]
    ep.require(seconds == 0 or ticks > 0, (mission, ticks))
    log = ep.wait_until(lambda: read()[before:], lambda text: ml.transition(text, fresh=False) is not None)
    change = ml.transition(log, fresh=False)
    records = ml.game_records(log)
    if profile == 4 and slot == 200:
        ep.require(any(r["nodes"] == 28 and r["stride"] == 16 for r in records),
                   ("missing chase path", records))
    ep.require(change and change["entry"] == "restore", change)
    samples = voices(log)
    if mode == "fast":
        ep.require(any(r["phase"] == "presented" for r in samples), ("missing sound check", mission))
        if expect_progress:
            ep.require(0 < change["painted"] <= change["requested"], change)
        else:
            ep.require(not change["painted"] and not change["earlier"], change)
    receipt = re.findall(r"Hf1 load: player references (\d+) unresolved aims (\d+)", log)
    ep.require(receipt, ("missing AI receipt", mission))
    aliases, missing = map(int, receipt[-1])
    matches = re.findall(r"Hf1 load: texture handover (\d+) retained (\d+) valid (\d+)", log)
    held, kept, valid = map(int, matches[-1]) if matches else (0, 0, 0)
    ep.require(0 <= kept <= held <= 4096 and (opened or not held), ("texture references", slot, matches))
    no_player = "Hf1 state: restored 0 no player yet" in log
    if not no_player:
        ep.require(ml.RESTORED.search(log) and g.player()["actor"], ("missing player", mission))
    io = ml.io_stats(log, mode)
    return dict(slot=slot, mission=mission, in_place=not opened, ticks=ticks, transition=change,
                records=records, voices=samples, samples=io.get("samples", []), props=io.get("props", []),
                placements=io.get("placements", []), copies=io.get("copies", []),
                hud_map="Hf1 load: HUD map prepared" in log,
                music=io.get("music", []), music_checked=io.get("music_checked", []),
                scenery=io.get("scenery", []), actors=io.get("actors", []),
                textures=dict(held=held, retained=kept, valid=bool(valid)),
                aliases=aliases, unresolved=missing, no_player=no_player,
                direct="Hf1 load: direct waypoint used for avoidance" in log)


READY = re.compile(r"Hf1 RAM: ready (\d+)/(\d+) entries, (\d+) bytes, ([\d.]+) ms")
PRELOAD_STOP = re.compile(r"Hf1 RAM: (?:stopped at |preload unavailable)[^\r\n]*")
STREAM = re.compile(r"Hf1 startup stream: (\d+)/(\d+) reads, (\d+) bytes, (\d+) checked, "
                    r"(\d+) mismatches, (\d+) failed")
PREPARED = re.compile(r"Hf1 load: props ready (\d+)/(\d+) rejected (\d+) in (\d+) batches "
                      r"([\d.]+) ms max ([\d.]+) images (\d+)/(\d+) existing (\d+) pixels (\d+)")


def preload_ready(root):
    log = root / "mml/logs/mml.log"
    def status():
        text = log.read_text(encoding="utf-8", errors="replace")
        stopped = PRELOAD_STOP.search(text)
        if stopped:
            raise RuntimeError("full preload required by this test, " + stopped[0])
        return READY.search(text)

    match = ep.wait_until(status, bool, 90)
    count, total, size, ms = match.groups()
    ep.require(0 < int(count) <= int(total) and 0 < int(size) <= 6 << 30, match.groups())
    result = dict(ready=int(count), names=int(total), size=int(size), ms=float(ms))
    tracks = re.search(r"Hf1 music: (\d+) prepared streams", match.string)
    if tracks:
        result["music"] = int(tracks[1])
    stream = STREAM.search(match.string)
    if stream:
        served, requests, size, checked, wrong, failed = map(int, stream.groups())
        verify = os.environ.get("MML_LOAD_INDEX") == "verify"
        ep.require(0 < served <= requests and size and not wrong and not failed and
                   checked == (served if verify else 0), ("startup stream", stream.groups()))
        result["stream"] = dict(served=served, requests=requests, size=size, checked=checked)
    return result


def prepared_ready(root):
    log = root / "mml/logs/mml.log"
    started = time.monotonic()
    ram = preload_ready(root)
    m = ep.wait_until(lambda: PREPARED.search(log.read_text(encoding="utf-8", errors="replace")), bool, 45)
    models, total, rejected, batches, work, worst, images, candidates, existing, pixels = m.groups()
    ep.require(int(models) > 0 and int(models) + int(rejected) == int(total) and
               int(images) + int(existing) <= int(candidates), ("prepared inventory", m.groups()))
    return dict(**ram, models=int(models), rejected=int(rejected), images=int(images), pixels=int(pixels),
                batches=int(batches), work_ms=float(work), longest_ms=float(worst),
                wait_ms=round((time.monotonic() - started) * 1000, 3))


def ram_reads(root, mode):
    log = (root / "mml/logs/mml.log").read_text(encoding="utf-8", errors="replace")
    rows = ml.io_stats(log, mode).get("ram", [])
    ep.require(rows and any(r["served"] for r in rows), "no reads from the prepared library")
    return rows


def run(slot, mode, seconds, profile=4, preload=False, prepared=False):
    configure(mode)

    def check(g, root, profile):
        ep.wait_until(lambda: top(g), lambda m: m.get("name") == "mainmenu")
        ready = prepared_ready(root) if prepared else preload_ready(root) if preload else None
        result = pick(g, root, profile, slot, mode, seconds, 990104)
        if ready:
            result.update(preload=ready, ram=ram_reads(root, mode))
        return result

    row = checked_game(check, profile)
    print(json.dumps(row), flush=True)
    return row


SUBMITTED = re.compile(rb"Hf1 load: first submission (\w+) ([\d.]+) ms")


def benchmark(slots, repeats, seconds, profile=4):
    """Alternate two fresh processes per pair. Hold the preceding scene
    and the save order fixed. Preparation waits are outside the timer."""
    def series(tier):
        configure("fast")
        os.environ["MML_HF1_LOAD"] = tier
        os.environ.pop("MML_HF1_TRACE", None)

        def check(g, root, profile):
            def menu(name):
                ep.wait_until(lambda: top(g), lambda m: m.get("name") == name, 12)

            menu("mainmenu")
            warm = prepared_ready(root) if tier == "full" else preload_ready(root)
            rows = []
            log = root / "mml/logs/mml.log"
            for slot in slots:
                if rows:
                    g.tool("input", steps=[{"key": "Esc", "ms": 90}])
                    menu("gamemenu")
                offset = log.stat().st_size
                r = pick(g, root, profile, slot, "fast", seconds, 103 if rows else 990104)
                chunk = log.read_bytes()[offset:]
                present = SUBMITTED.findall(chunk)
                ms = r["transition"]["present_ms"]
                ep.require(len(present) == 1 and present[0][0] == b"restore" and float(present[0][1]) == ms
                           and b"fade dark" not in chunk and not r["unresolved"], (slot, present, r))
                text = chunk.decode("utf-8", errors="replace")
                data = ml.io_stats(text, "fast")
                ram = data.get("ram", [])
                ep.require(r["in_place"] or ram and all(a["served"] for a in ram), (slot, ram))
                state = ml.RESTORED.search(text)
                ep.require(state and not r["no_player"], ("expected playable slot", slot))
                pos, health, seated, velocity, origin = state.groups()
                ep.require(tier == "full" or not any(data.get(k) for k in
                           ("props", "actors", "scenery", "samples", "placements", "sources", "copies", "music")),
                           ("unexpected prepared resources in control", data))
                rows.append(dict(slot=slot, mission=r["mission"], ms=ms, health=float(health), seated=int(seated),
                                 origin=list(map(float, origin.split())), pos=list(map(float, pos.split())),
                                 velocity=list(map(float, velocity.split())),
                                 props=sum(a["served"] for a in r["props"]),
                                 copies=sum(a["copies"] for a in r["copies"]),
                                 music=len(r["music"]),
                                 hud_map=r["hud_map"], first_ms=r["transition"]["first_ms"],
                                 actors=sum(a["served"] for a in r["actors"]),
                                 scenery=sum(a["served"] for a in r["scenery"]),
                                 placements=sum(a["rows"] for a in r["placements"]),
                                 samples=sum(a["ready"] for a in r["samples"]),
                                 reads=sum(a["served"] for a in ram),
                                 materials=sum(map(int, re.findall(r"Hf1 load: material hits (\d+)", text)))))
            return dict(tier=tier, warm=warm, rows=rows)
        return checked_game(check, profile)

    trials = {"no-ready": [], "full": []}
    for i in range(repeats):
        for tier in (("no-ready", "full") if i % 2 == 0 else ("full", "no-ready")):
            trial = series(tier)
            trials[tier].append(trial)
            print(json.dumps(trial), flush=True)
        for a, b in zip(trials["no-ready"][-1]["rows"], trials["full"][-1]["rows"]):
            ep.require(all(a[k] == b[k] for k in ("slot", "mission", "seated")) and
                       abs(a["health"] - b["health"]) < .01 and math.dist(a["origin"], b["origin"]) < .05 and
                       math.dist(a["pos"], b["pos"]) < .05 and math.dist(a["velocity"], b["velocity"]) < .05,
                       ("restored state mismatch", a, b))
    summary = []
    for j, slot in enumerate(slots):
        times = {key: [t["rows"][j]["ms"] for t in values] for key, values in trials.items()}
        old, new = (statistics.median(times[t]) for t in ("no-ready", "full"))
        summary.append(dict(slot=slot, ram=round(old, 3), prepared=round(new, 3), saved=round(old - new, 3),
                            speedup_pct=round(100 * (1 - new / old), 1)))
    print(json.dumps(dict(pairs=repeats, medians=summary)), flush=True)
    return trials


def transitions(profile=4, preload=False, prepared=False):
    """Include the showroom, which submits a menu without a mission tick."""
    configure("fast")

    def check(g, root, profile):
        def menu(name):
            ep.wait_until(lambda: top(g), lambda m: m.get("name") == name, 12)

        log = root / "mml/logs/mml.log"
        menu("mainmenu")
        if prepared:
            prepared_ready(root)
        elif preload:
            preload_ready(root)
        start = log.stat().st_size
        rows = []

        def submission(kind, scene):
            matches = ep.wait_until(lambda: SUBMITTED.findall(log.read_bytes()[start:]), lambda m: len(m) > len(rows))
            entry, elapsed = matches[-1]
            ep.require(len(matches) == len(rows) + 1 and entry.decode() == kind and float(elapsed) > 0, matches)
            ep.require(g.call("engine.state")["mission"] == scene, scene)
            rows.append(dict(scene=scene, ms=float(elapsed)))
            frame = g.call("engine.state")["frames"]
            ep.wait_until(lambda: g.call("engine.state")["frames"], lambda f: f > frame + 10)

        g.call("menu.command", command=990109)
        menu("carcyclopedia")
        submission("open", "autosalon")
        g.tool("input", steps=[{"key": "Esc", "ms": 90}])
        menu("mainmenu")
        submission("open", "00menu")
        hotel = pick(g, root, profile, 155, "fast", .5, 990104)
        submission("restore", hotel["mission"])
        ep.require(rows[-1]["ms"] == hotel["transition"]["present_ms"], hotel["transition"])
        g.tool("input", steps=[{"key": "Esc", "ms": 90}])
        menu("gamemenu")
        g.call("menu.click", id=102, menu="gamemenu")
        menu("exityesno")
        g.call("menu.click", id=138, menu="exityesno")
        menu("mainmenu")
        submission("open", "00menu")
        sample = log.read_bytes()[start:]
        ep.require(b"Hf1 load: fade " not in sample, "unexpected artificial transition")
        waits = re.findall(rb"Hf1 RAM: warming .*? ([\d.]+) ms handoff", sample)
        if prepared or preload:
            ram_reads(root, "fast")
        return dict(submissions=rows, handoff_ms=list(map(float, waits)))

    return checked_game(check, profile)


def music(mode, profile=4):
    """Run two plays past the first buffer, then close ten plays early."""
    configure(mode)

    def check(g, root, profile):
        ep.wait_until(lambda: top(g), lambda m: m.get("name") == "mainmenu")
        warm = preload_ready(root)
        ep.require(warm.get("music", 0) > 0, ("no prepared streams", warm))
        log = root / "mml/logs/mml.log"
        start = log.stat().st_size
        before = g.call("sound.compat")["ogg_shutdown"]

        def play():
            return g.call("music.play", file="13 - Game Over.ogg", loop=True, volume=0)["music"]

        def playing():
            return g.call("sounds.list")["music"]

        a, b = play(), play()
        current = ep.wait_until(playing, lambda v: len(v) == 2 and all(r["pos"] > 0 for r in v), 12)
        pos = max(t["pos"] for t in current)
        later = ep.wait_until(playing, lambda v: len(v) == 2 and all(t["pos"] >= pos + 1200 for t in v), 16)
        for item in (b, a):
            g.call("music.stop", music=item)
        for _ in range(10):
            g.call("music.stop", music=play(), timeout_ms=3000)
        end = g.call("sound.compat")["ogg_shutdown"]
        ep.require(not playing() and not end["failures"] and
                   all(end[k] - before[k] >= 12 for k in ("started", "exited", "joined")), (before, end))
        text = log.read_bytes()[start:].decode("utf-8", errors="replace")
        data = ml.io_stats(text, mode)
        used = data.get("music_checked" if mode == "verify" else "music", [])
        ep.require(len(used) >= 2, ("no stream refill", data))
        checked = [int(n) for n in re.findall(r"Hf1 music: (\d+) bytes compared, 0 mismatches", text)]
        if mode == "verify":
            ep.require(len(checked) == len(used) and max(checked) >= 0x90000, ("Ogg continuation", checked))
        return dict(streams=warm["music"], prepared=len(used), verified=checked, positions=[t["pos"] for t in later],
                    joined=end["joined"] - before["joined"])

    return checked_game(check, profile)


def visible(profile=4):
    def check(g, root, profile):
        ep.wait_until(lambda: top(g), lambda m: m.get("name") == "mainmenu")
        saves = g.call("profile.progress")["saves"]
        labels = {s["name"]: s["slot"] for s in saves if s["name"]}
        g.call("menu.command", command=990104)
        menu = ep.wait_until(lambda: top(g), lambda m: m.get("name") == "loadgame")
        titles = [c.get("text") for c in menu["controls"] if 100 <= c["id"] < 1000]
        ep.require(titles and len(set(titles)) == len(titles) and set(titles) == set(labels),
                   "load rows differ from profile")
        return {"slots": sorted(labels.values())}
    return checked_game(check, profile)["slots"]


def session(slots, seconds, profile=4, check_maps=False, preload=False, prepared=False):
    """Use playable slots. Cinematics can block the pause menu."""
    ep.require(not check_maps or len(slots) >= 6, "need six city loads to check Maps changes")
    configure("fast")

    def check(g, root, profile):
        def menu(name):
            ep.wait_until(lambda: top(g), lambda m: m.get("name") == name, 25)

        menu("mainmenu")
        rows = []
        ready = prepared_ready(root) if prepared else preload_ready(root) if preload else None
        probe = root / "Maps" / f"mml_hf1_probe_{os.getpid()}.tmp"
        fd = None
        try:
            for i, slot in enumerate(slots):
                if check_maps and i == 2:
                    ep.require(probe.parent.resolve() == root.resolve() / "Maps" and not probe.exists(), probe)
                    fd = os.open(probe, os.O_CREAT | os.O_EXCL | os.O_WRONLY | os.O_TEMPORARY)
                    ep.require(probe.exists(), probe)
                if check_maps and i == 4:
                    os.close(fd)
                    fd = None
                    ep.require(not probe.exists(), probe)
                row = pick(g, root, profile, slot, "fast", max(seconds, 4), 103 if rows else 990104)
                if check_maps and i < 6:
                    transfer = row["textures"]
                    expected = transfer["retained"] > 0 if i % 2 else transfer["held"] == 0
                    ep.require(not row["in_place"] and expected, ("Maps invalidation", i, slot, transfer))
                    if prepared:
                        active = sum(r["served"] for r in row["props"] + row["actors"] + row["scenery"])
                        ep.require(bool(active) == (i < 2), ("prepared resources after Maps change", i, slot, active))
                rows.append(row)
                g.tool("input", steps=[{"key": "Esc", "ms": 90}])
                menu("gamemenu")
        finally:
            if fd is not None:
                os.close(fd)
        g.call("menu.click", id=102, menu="gamemenu")
        menu("exityesno")
        g.call("menu.click", id=138, menu="exityesno")
        menu("mainmenu")
        log = (root / "mml/logs/mml.log").read_text(encoding="utf-8", errors="replace")
        samples = voices(log)
        closed = [v for v in samples if v["phase"] == "closed"]
        ep.require(len(closed) >= sum(not r["in_place"] for r in rows), ("missing close", closed))
        leftovers = [v for v in closed if v["copies"] != v["released"]]
        ep.require(not leftovers, ("unreleased scene voices", leftovers))
        ships = [int(n) for n in re.findall(r"Hf1 load: steamship sound releases (\d+)", log)]
        ep.require(all(n == 2 for n in ships), ("steamship sound ownership", ships))
        last = closed[-1]
        ep.require(last["copies"] == last["released"] and last["played"] > 0, last)
        ep.require(any(v["phase"] == "playing" for v in samples), "no gameplay voice sample")
        result = dict(scenes=rows, closed=last, steamship_sounds=sum(ships))
        if ready:
            result.update(preload=ready, ram=ram_reads(root, "fast"))
        return result

    result = checked_game(check, profile)
    print(json.dumps(result), flush=True)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    targets = parser.add_mutually_exclusive_group(required=True)
    targets.add_argument("--save", type=int, action="append")
    targets.add_argument("--all", action="store_true", help="all visible profile entries in fresh processes")
    targets.add_argument("--music", action="store_true", help="check prepared Ogg buffers and worker shutdown")
    targets.add_argument("--transitions", action="store_true", help="showroom, Hotel and both menu returns")
    parser.add_argument("--session", action="store_true", help="repeated fast loads via the pause menu")
    parser.add_argument("--preload", action="store_true", help="wait for the RAM library and check its reads")
    parser.add_argument("--prepared", action="store_true", help="wait for both the RAM library and detached assets")
    parser.add_argument("--compare-ready", type=int, metavar="PAIRS",
                        help="compare RAM only with prepared assets in alternating fresh sessions")
    parser.add_argument("--check-maps", action="store_true",
                        help="check texture invalidation during six city loads, e.g. 515 460 415 497 375 515")
    parser.add_argument("--mode", choices=("fast", "off", "verify"), default="fast")
    parser.add_argument("--seconds", type=float, default=2)
    args = parser.parse_args()
    if args.preload and args.mode == "off":
        parser.error("--preload needs fast or verify mission loads")
    if args.check_maps and (not args.session or len(args.save or []) < 6):
        parser.error("--check-maps needs --session and at least six city saves")
    if args.prepared and args.mode != "fast":
        parser.error("--prepared needs fast mission loads")
    if args.compare_ready is not None:
        if (not args.save or args.compare_ready < 1 or args.preload or args.prepared or args.mode != "fast"
                or args.session or args.seconds <= 0):
            parser.error("--compare-ready takes a positive pair count and playable --save slots")
        benchmark(args.save, args.compare_ready, args.seconds)
    elif args.music:
        if args.session or args.mode == "off":
            parser.error("--music needs fast or verify")
        print(json.dumps(music(args.mode)), flush=True)
    elif args.transitions:
        if args.session or args.mode != "fast":
            parser.error("--transitions uses a single fast session")
        print(json.dumps(transitions(preload=args.preload, prepared=args.prepared)), flush=True)
    elif args.session:
        if not args.save or args.mode != "fast":
            parser.error("--session needs playable --save slots and fast mode")
        session(args.save, args.seconds, check_maps=args.check_maps, preload=args.preload, prepared=args.prepared)
    else:
        for selected in args.save or visible():
            run(selected, args.mode, args.seconds, preload=args.preload, prepared=args.prepared)
