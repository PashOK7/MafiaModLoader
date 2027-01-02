"""Run the two registered Mafia-RE labs against the same profile and saves.

    python -B tests/game/engine_ports.py --profile 4

Requires both labs closed and staged, profile 4 and its 1.2 saves in each.
Options let other installations select matching slots. No real input.
"""
from argparse import ArgumentParser
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import math
from pathlib import Path
import time
import uuid

from mml_game import Game, ToolError

BUILDS = ("mafia-re-x86", "mafia-re-x64")


def require(ok, message):
    if not ok:
        raise RuntimeError(str(message))


def wait_until(read, accept, seconds=5):
    end = time.monotonic() + seconds
    while True:
        result = read()
        if accept(result):
            return result
        require(time.monotonic() < end, f"timed out waiting for {str(result)[:320]}")
        time.sleep(0.05)


def menu(g, root, profile):
    def top():
        return (g.call("menu.state")["menus"] or [{}])[0]

    first = wait_until(top, lambda m: m.get("name") == "mainmenu")
    load = next(item for item in first["controls"] if item["id"] == 990104)
    g.call("menu.click", id=load["id"], menu=first["name"])
    picker = wait_until(top, lambda m: m.get("name") == "loadgame")
    cursor = g.call("input.state")["cursor"]
    x, y, w, h = load["screen"]
    require(cursor["menu_open"] and x <= cursor["x"] < x + w and y <= cursor["y"] < y + h, cursor)
    return dict(cursor=cursor, target=load["screen"], picker=len(picker["controls"]))


def progress(g, root, profile):
    def top():
        return (g.call("menu.state")["menus"] or [{}])[0]

    save_dir = (g.call("engine.state").get("installation") or {}).get("save_dir", "savegame")

    def saves():
        return {p.name: hashlib.sha256(p.read_bytes()).digest()
                for p in (root / save_dir).glob(f"mafia{profile:03d}.*") if p.is_file()}

    def item():
        return next((row for row in top().get("controls", []) if row.get("item_of") == "story_reset"), None)

    c = g.call
    wait_until(top, lambda m: m.get("name") == "mainmenu")
    p = c("profile.progress")
    before = saves()
    slots = sorted(int(k[-3:]) for k in before if len(k) == 12 and k[-3:].isdigit() and int(k[-3:]) < 600)
    require(p["profile"] == profile and p["name"] and p["saves_count"] == len(slots), p)
    require([s["slot"] for s in p["saves"]] == slots and p["chapter"] and p["newest_slot"] in slots, p)
    require(not item(), "unexpected reset mod")
    c("mod.load", id="story_reset")
    try:
        # The SDK inserts a new item on the next creation of the stock
        # menu. Reopen with the same profile then test an in-place reload.
        c("menu.command", command=990112)
        picker = wait_until(lambda: c("menu.state"), lambda m: m.get("profiles"))
        idx = next(i for i, row in enumerate(picker["profiles"]) if row["number"] == profile)
        c("menu.command", command=100 + idx)
        wait_until(item, bool)
        c("mod.reload", id="story_reset")
        entry = wait_until(item, bool)
        c("menu.click", id=entry["id"])
        dialog = wait_until(top, lambda m: m.get("name") == "story_reset_confirm")
        labels = [r["text"] for r in dialog["controls"] if r.get("text")]
        require("Cancel" in labels and any("Keeps profile" in a for a in labels), labels)
        c("input.seq", steps=[dict(key="Esc", ms=90)])
        wait_until(top, lambda m: m.get("name") == "mainmenu")
    finally:
        c("mod.unload", id="story_reset")
    require(before == saves(), "closing a confirmation changed save files")
    return dict((k, v) for k, v in p.items() if k != "saves")


def lap_overlay(g, root, profile, mod="telemetry"):
    free_ride(g, profile)
    c = g.call
    require(not next(x["loaded"] for x in c("mods.list") if x["id"] == mod), mod)
    c("mod.load", id=mod)
    try:
        def read():
            return c(mod + ".status")

        require(wait_until(read, lambda x: x["in_car"])["mission"], "no mission")
        wait_until(lambda: c("car"), lambda car: car["speed"] < .01, 15)
        require(abs(read()["speed_kmh"]) < .1, read())
        require(c(mod + ".lap", do="start")["lap"] == "running", read())
        started = wait_until(read, lambda x: x["time"] > .15)
        c("mod.reload", id=mod)
        resumed = read()
        require(resumed["lap"] == "running" and resumed["time"] >= started["time"], (started, resumed))
        require(c(mod + ".lap", do="reset")["lap"] == "waiting", read())
        # A kinematic move owns the pose and bypasses the driveline.
        # Let the engine update its speedometer through the accelerator.
        g.tool("input", steps=[{"action": "Accelerate", "ms": 1600}])
        moving = wait_until(read, lambda x: x["speed_kmh"] > 5)
        car = c("car")
        require(abs(moving["speed_kmh"] - 3.6 * car["speed"]) < 2, (car, moving))
        return dict(mission=moving["mission"], speed=moving["speed_kmh"], seconds=resumed["time"])
    finally:
        c("mod.unload", id=mod)


def animations(g, root, profile):
    free_ride(g, profile)
    c, mod = g.call, "sdk_interop_probe"
    catalog = c("human.anims")
    names = {a["number"]: a["file"].lower() for a in catalog["anims"]}
    require(names[1] == "breath01a.i3d" and "vstavani" in names[111] and "panika" in names[338], names.get(1))
    by_name = c("human.anims", query="WaLk1.i3d")["anims"]
    require(by_name and all("walk1.i3d" in a["file"].lower() for a in by_name), by_name)
    c("mod.load", id=mod)
    try:
        def anim(**kw):
            return c(mod + ".anim", **kw)

        require(anim(actor="0x1", op="play", name="walk1")["rc"] == -1, "invalid actor accepted")
        sample = anim(op="play", name="walk1")
        ms = sample["rc"]
        require(ms > 0 and sample["valid"], sample)
        track = wait_until(lambda: c("human.anim_state"), lambda s: s["length_ms"] == ms and s["time_ms"] > 0)
        require(track["lying"] == 0 and anim(op="stop")["rc"] == 1, track)
        # Weapon sets use distinct clips, e.g. 4097, not 1, for a Thompson.
        idle = wait_until(anim, lambda a: a["playing"] % 512 in (1, 2, 3, 4))
        stance = idle["playing"] & ~511
        for file in {names[stance + i] for i in range(1, 5)}:
            require(anim(op="replace", own=file, **{"with": "walk1"})["rc"] == 1, file)
        c("human.anim", stop=True)
        changed = wait_until(anim, lambda a: a["length"] == ms and a["playing"] % 512 in (1, 2, 3, 4))
        c("mod.reload", id=mod)
        c("human.anim", stop=True)
        restored = wait_until(anim, lambda a: a["length"] > 0 and a["length"] != ms and a["playing"] % 512 in (1, 2, 3, 4))
        require(restored["valid"] and restored["length"] != changed["length"], restored)
        rows = wait_until(lambda: c("pedestrians.list")["pedestrians"],
                          lambda arr: any(p["alive"] for p in arr), 10)
        origin = g.pos("player")
        w = min((w for w in rows if w["alive"]), key=lambda w: math.dist(w["pos"], origin))["element"]
        walker = c("human.anim_state", pedestrian=w)
        skeleton = c("human.skeleton", pedestrian=w)
        require(sum(1 for b in skeleton["bones"] if b["frame"]) >= 18, skeleton)
        require(anim(actor=w)["valid"] and anim(actor=w, op="play", name="walk1")["rc"] == -1, walker)
        return dict(clips=catalog["count"], play=ms, replacement=changed["length"],
                    restored=restored["length"], walker=walker["playing"])
    finally:
        c("mod.unload", id=mod)


def recovery(g, root, profile):
    free_ride(g, profile)
    c, mod = g.call, "sdk_interop_probe"
    car = c("car")["car"]
    origin = g.pos("player")
    c("mod.load", id=mod)

    def exercise(op="state", **kw):
        return c(mod + ".recovery", op=op, **kw)

    def fitted(**kw):
        row = wait_until(lambda: c("human.anim_state", **kw),
                         lambda s: s["handover"] and s["handover"]["fitted"], 4)
        handover = row["handover"]
        require(handover["fit_error_m"] < .005 and row["playing"] in (111, 338), row)
        return handover

    man = spare = None
    try:
        require(not exercise("rise")["rc"], "accepted seated driver")
        require(not exercise("contact", car=car, pos=origin, velocity=[6, 0, 0])["rc"], "hit seated driver")
        x, y, z = origin
        man = g.spawn_human("Paulie", [x+3.5, y+.1, z+7])
        g.sleep(120)
        require(not exercise("stale", actor=man)["rc"], "accepted stale pelvis")
        require(c("human.vehicle_contact", actor=man, car=car, velocity=[6, 0, 0], pos=g.pos(man))["accepted"], man)
        fall = wait_until(lambda: c("human.anim_state", actor=man), lambda s: "smrt pad" in s["name"].lower())
        g.sleep(650)
        require(exercise("pose", actor=man)["rc"], "physical handover rejected")
        human = fitted(actor=man)
        require(exercise("cancel", actor=man)["rc"] and not c("human.anim_state", actor=man)["blending"], human)
        require(exercise("rise", actor=man)["rc"], "second handover rejected")
        c("mod.reload", id=mod)
        require(not c("human.anim_state", actor=man)["blending"], "survived mod unload")
        c("human.hit", actor=man, type=0, dir=[0, 0, -1], damage=1000)
        require(not exercise("contact", actor=man, car=car, pos=g.pos(man), velocity=[6, 0, 0])["rc"], "hit corpse")
        require(exercise("subscribe")["rc"], "observer unavailable")
        rows = wait_until(lambda: c("pedestrians.list")["pedestrians"],
                          lambda a: any(w["alive"] and w["health"] > 55 for w in a), 10)
        samples, probes = [], []
        for p in sorted(rows, key=lambda a: math.dist(a["pos"], origin))[:8]:
            if not p["alive"] or p["health"] <= 55:
                continue
            w = p["element"]
            probe = exercise("walk_collision", actor=w)
            probes.append(probe)
            if not probe["rc"] or not probe["body"] or not probe["ray"] or not probe["sweep"]:
                continue
            require(probe["excluded"] and probe["restored"], probe)
            if not exercise("contact", actor=w, car=car, velocity=[4, 0, 1], pos=p["pos"])["rc"]:
                continue
            observed = exercise()
            require(observed["before"] == observed["after"] == observed["hits"] > 0 and observed["matched"], observed)
            g.sleep(550)
            if not any(r["element"] == w and r["model"] == p["model"] and r["alive"]
                       for r in c("pedestrians.list")["pedestrians"]):
                continue
            action = c("human.get_up", pedestrian=w, blend_ms=450)
            require(action["animation"] in (111, 338), action)
            walker = fitted(pedestrian=w)
            spare = g.tool("spawn", car="Bolt-Thrower", at="car", ahead=24)["actor"]
            require(exercise("obstacle", actor=w, car=spare)["rc"], "no collision test")
            motion = wait_until(exercise, lambda r: r["phase"] not in (1, 2), 5)
            exercise("release")
            c("world.remove", actor=spare)
            spare = None
            samples.append(motion)
            if motion["phase"] == 3:
                require(0 < motion["advance"] < .12 and motion["step"] < .12 and motion["model_error"] < .005, motion)
                break
        require(probes and any(p.get('ray') and p.get('sweep') for p in probes), probes)
        require(samples and samples[-1]["phase"] == 3, [samples, probes])
        require(exercise("unsubscribe")["rc"], "provider removal rejected")
        return dict(fall=fall["playing"], human=human, pedestrian=walker, sample=samples[-1])
    finally:
        c("mod.unload", id=mod)
        for actor in (man, spare):
            if actor:
                c("world.remove", actor=actor)


def custom_item(g, root, profile):
    free_ride(g, profile)
    c = g.call
    probe = "sdk_interop_probe"
    name = "sdk_test_key"
    key = probe + "/" + name
    initial = c("items.state")
    previous = next((v["id"] for v in initial["items"] if v["key"] == key), None)
    if previous:
        require(initial["installed"], initial)
    stock = {d["id"]: d for d in c("world.items")["items"] if not d.get("mod")}
    c("mod.load", id=probe)
    try:
        sample = c(probe + ".item")
        n = sample["id"]
        require(n > max(stock) and sample["found"] == n and (not previous or previous == n), sample)
        current = c("items.state")
        require(current["installed"] and current["count"] > n, current)
        records = {d["id"]: d for d in c("world.items")["items"]}
        row = records[n]
        require(all(records[i] == v for i, v in stock.items()), "a native item was changed")
        require(row["mod"] == key and row["name"] == "SDK test key" and
                all(row[k] == stock[16][k] for k in ("flags", "model", "magazine", "reserve")), row)
        require(not any(x["id"] == n for x in c("human.items")["items"]), "key already in inventory")
        c("world.give", actor="player", item=n)
        try:
            require(any(x["id"] == n and x["name"] == row["name"] for x in c("human.items")["items"]), row)
            c("mod.reload", id=probe)
            require(c(probe + ".item") == sample, "definition lost on reload")
        finally:
            c("human.take", actor="player", item=n)
        require(not any(x["id"] == n for x in c("human.items")["items"]), "key still held")
        return dict(id=n, restored=bool(previous), count=current["count"], model=row["model"])
    finally:
        c("mod.unload", id=probe)


def statistics(g, root, profile):
    free_ride(g, profile)
    c = g.call
    mod = "sdk_interop_probe"
    require(not c("stats.state")["collecting"], "unexpected statistics consumer")
    money = c("state.money")["money"]
    c("mod.load", id=mod)
    try:
        a = c(mod + ".stats")
        require(a["profile"] == profile and a["saves"] and c("stats.state")["collecting"], a)
        c("state.money", set=money + 13)
        wait_until(lambda: c("stats.state"), lambda x: x["game"]["money_earned"] == a["earned"] + 13)
        c("state.money", set=money)
        b = wait_until(lambda: c(mod + ".stats"),
                       lambda x: x["played"] > a["played"] + .1 and x["spent"] == a["spent"] + 13)
        require(b["total"] == a["total"] + 13 and b["earned"] == a["earned"] + 13, (a, b))
    finally:
        c("state.money", set=money)
        c("mod.unload", id=mod)
    require(not c("stats.state")["collecting"], "orphan statistics consumer")
    return b


def panels(g, root, profile):
    def top():
        return (g.call("menu.state")["menus"] or [{}])[0]

    def expect(name):
        return wait_until(top, lambda m: m.get("name") == name and m.get("controls")
                          and all(row["screen"][3] > 0 for row in m["controls"] if row["kind"] == "item"))

    def click(number):
        g.call("menu.click", id=number)
        g.sleep(260)

    def key(name):
        g.call("input.seq", steps=[dict(key=name, ms=90)])
        g.sleep(190)

    def god():
        mod = next(m for m in g.call("panel.state")["mods"] if m["mod"] == "devtools")
        return next(v["value"] for v in mod["controls"] if v["key"] == "god")

    def focused():
        return next(i["id"] for i in top()["controls"] if i["focused"])

    expect("mainmenu")
    require(g.call("menu.items")["known"], "menu bindings")
    require(any(x["id"] == 101 for x in g.call("menu.def", name="optionsb")["controls"] if "id" in x),
            "settings anchor not found in the game's own definition")
    g.call("mod.load", id="devtools")
    old = god()
    handle = g.call("menu.item", menu="optionsb", after=101, text="Order test")["handle"]
    try:
        click(990110)
        items = expect("optionsb")["controls"]
        mods = next(x for x in items if x.get("item_of") == "mml")
        added = next(x for x in items if x.get("item_of") == "bridge")
        require(mods["text"] == "Mods" and added["screen"][1] > mods["screen"][1], items)
        # Mouse hit testing, then navigate in the same visual order using native focus.
        click(added["id"])
        require(g.call("menu.items")["bridge_clicks"][-1]["id"] == added["id"], "item click")
        key("Up")
        require(focused() == mods["id"], "previous item")
        key("Tab")
        require(focused() == added["id"], "next item")
        key("Left")
        require(focused() == mods["id"], "left item")
        key("Enter")
        listing = expect("mml_mods")
        click(next(x["id"] for x in listing["controls"] if x["text"] == "Developer tools"))
        require(expect("mml_mod")["page_of"] == "mml", "panel owner")
        click(300)
        wait_until(god, lambda v: v != old)
        click(300)
        wait_until(god, lambda v: v == old)
        click(151)
        wait_until(top, lambda m: "The camera" in m.get("controls", [{}])[0].get("text", ""))
        g.call("mod.reload", id="devtools")
        diagnostics = next(i for i in top()["controls"] if i["text"] == "Diagnostics")
        click(diagnostics["id"])
        wait_until(top, lambda m: "Diagnostics" in m.get("controls", [{}])[0].get("text", ""))
        for n, name in [(901, "mml_mods"), (400, "optionsb"), (400, "mainmenu")]:
            click(n)
            expect(name)
        g.call("menu.item.remove", handle=handle)
        click(990110)
        require(not any(i.get("item_of") == "bridge" for i in expect("optionsb")["controls"]), "old row")
        click(400)
        expect("mainmenu")
    finally:
        if god() != old:
            g.call("config.set", mod="devtools", key="god", value=old)
        g.call("mod.unload", id="devtools")

    rows = [("wind", 1, "Engine page"), ("bsel", 31, "First|Second|Third"), ("slid", 32, ""),
            ("chck", 33, ""), ("iten", 34, "Count"), ("stxt", 35, "Initial"), ("item", 36, "Run")]
    controls = [dict(kind=k, id=n, text=t, x=210 if not i else 24, y=130 if not i else 16+i*29,
                     w=376 if not i else 240, h=294 if not i else 25) for i, (k, n, t) in enumerate(rows)]
    g.call("menu.page", name="native", controls=controls)
    require(expect("bridge_native")["page_of"] == "bridge", "page owner")
    for args in [dict(id=31, value=1), dict(id=32, value=.6), dict(id=33, value=1),
                 dict(id=34, value=7, range=[2, 9]), dict(id=35, text="New label")]:
        result = g.call("menu.page.set", **args)
        if "value" in args:
            require(abs(result["now"] - args["value"]) < .001, result)
        if args["id"] in (31, 35):
            require(result["now_text"] == ("Second" if args["id"] == 31 else "New label"), result)
    click(36)
    require(g.call("menu.items")["bridge_clicks"][-1]["id"] == 36, "page click")
    g.call("menu.page.close")
    expect("mainmenu")
    require(not g.call("menu.items")["pages"], "menu leak")
    return dict(order=[mods["id"], added["id"]], selected="Second", reloaded=True, controls=len(rows))


def checkpoint(g, root, profile):
    state = g.call("save.state")
    slot = state["slot"]
    require(state["profile"] == profile, state)
    # A busy city can emit more than one page of unrelated events before
    # the next save. Select the most recent mission, even on a repeated load.
    events = g.call("events.since", seq=0, types="MISSION_OPEN,MISSION_LOADED,GAME_LOADED", limit=900)["events"]
    ready = next(e for e in reversed(events) if e["type"] == "MISSION_LOADED")
    mission = ready["data"]["name"]
    opened = next(e for e in reversed(events) if e["type"] == "MISSION_OPEN" and e["seq"] < ready["seq"])
    require(opened["data"]["name"] == mission, mission)
    loaded = next(e for e in reversed(events) if e["type"] == "GAME_LOADED")
    require(loaded["seq"] > opened["seq"] and loaded["data"]["slot"] == slot, slot)
    # This script moves Tommy twice after MISSION_LOADED, then arms him.
    # Compare the same point in its story on both builds.
    if mission == "mise17-vezeni" and slot == 465:
        equipped = g.wait("ITEM_GAINED", filter={"actor": g.player()["actor"], "item": 14},
                          since=ready["seq"], timeout=30)
        require(equipped, "missing rifle at the end of the arrival scene")
    player = g.player()
    items = g.call("human.items")["items"]
    progress = g.call("profile.progress")
    return dict(garage=progress["garage"], steal_cars=progress["steal_cars"],
                mission=mission, slot=slot, seconds=round(ready["t"] - opened["t"], 3),
                pos=player["pos"], health=player["health"], alive=player["alive"],
                people=len(g.call("humans.list")["humans"]),
                inventory=[(x["slot"], x["id"], x["loaded"], x["reserve"]) for x in items])


def free_ride(g, profile):
    # The free ride script creates its own save and resets the wallet
    # several ticks after the player first exists. Never snapshot halfway.
    require(g.wait("GAME_SAVING", filter={"profile": profile, "slot": 570}, since=0, timeout=15),
            "free ride autosave missing")
    wait_until(lambda: g.call("state.money"), lambda m: m["shown"])


def light_test(g):
    c = g.call
    before = c("lights.list", type="directional", rescan=True)
    sun = before["sun"]
    require(before["lights"] and sun["flares"] and sun["seen"] != sun["to_sun"], sun)
    require(before["lights"][0]["sectors"] > 0, before["lights"])
    require(not next(x["loaded"] for x in c("mods.list") if x["id"] == "dusk"), "dusk already loaded")
    c("mod.load", id="dusk")
    try:
        changed = c("dusk.status")
        require(changed["tinted"] > 0 and changed["sun"] and
                math.dist(changed["sun_color"], sun["color"]) > .01, changed)
        c("mod.reload", id="dusk")
        require(c("dusk.status") == changed, "dusk tint accumulated on reload")
    finally:
        c("mod.unload", id="dusk")
    after = c("lights.list", type="directional")
    require(before["lights"] == after["lights"] and after["sun"] == sun, "lights were not restored")
    return dict(sun=sun, tinted=changed["tinted"])


def audio_test(g, car_frame):
    c = g.call
    state = c("sounds.list")
    require(state["known"] and state["music_known"] and not state["sounds"] and not state["music"], state)
    ui = c("sound.play", file="menuopen.wav", loop=True, volume=0)
    require(not ui["in_world"] and ui["length_ms"] > 0, ui)
    c("sound.stop", sound=ui["sound"])
    voice = c("sound.play", file="th_1.wav", on="car", loop=True, pitch=.7, volume=0)
    require(voice["in_world"] and int(voice["follows"], 16) == int(car_frame, 16), voice)
    sound = voice["sound"]
    active = wait_until(lambda: c("sounds.list")["sounds"][0], lambda s: s["playing"] and s["ms"] > 0)
    moved = c("sound.set", sound=sound, at=[-1982, -4, 20], pitch=.8)
    require("follows" not in moved and abs(moved["pitch"] - .8) < .001 and
            math.dist(moved["pos"], [-1982, -4, 20]) < .02, moved)
    item = c("prop.create", model="2bbat1", parent="player", bone="r_hand")["prop"]
    c("sound.set", sound=sound, frame=item)
    c("prop.remove", prop=item)
    wait_until(lambda: c("sounds.list")["sounds"], lambda sounds: not sounds)
    track = c("music.play", file="13 - Game Over.ogg", loop=True, volume=0)["music"]
    c("music.game", on=False)
    current = wait_until(lambda: c("sounds.list"), lambda s: s["music"] and s["music"][0]["pos"] > 0)
    require(current["city_music_paused"] and current["music"][0]["looped"], current)
    initial = current["music"][0]["pos"]
    current = wait_until(lambda: c("sounds.list"), lambda s: s["music"][0]["pos"] > initial)
    c("music.set", music=track, volume=0)
    c("music.stop", music=track)
    c("music.game", on=True)
    after = c("sounds.list")
    require(not after["music"] and not after["city_music_paused"], after)
    # Require progress beyond the first buffer, then stress early close.
    start = c("sound.compat")["ogg_shutdown"]
    for _ in range(8):
        track = c("music.play", file="13 - Game Over.ogg", volume=0)["music"]
        c("music.stop", music=track, timeout_ms=3000)
    end = c("sound.compat")["ogg_shutdown"]
    installation = c("engine.state").get("installation") or {}
    if installation.get("music") == "native":
        # The engine owns its decoder, event and worker. The resolver
        # requires the cooperative close path before enabling this ABI.
        require(not end["hooked"] and end == start and not end["failures"] and
                not c("sounds.list")["music"], (installation, start, end))
    elif not end.get("source"):
        require(end["hooked"] and end["failures"] == 0 and
                all(end[k] - start[k] >= 8 for k in ("started", "exited", "joined")), end)
    return dict(ui=ui["length_ms"], voice=active["length_ms"], progress=current["music"][0]["pos"])


def prop_test(g):
    c = g.call
    require(not c("props.list")["props"], "unexpected objects before test")
    bat = c("prop.create", model="2bbat1", parent="player", bone="r_hand")
    handle = bat["prop"]
    require(bat["parent_name"].endswith("r_hand"), bat)
    detached = c("prop.attach", prop=handle, parent="world")
    require(detached["parent"] == "world" and math.dist(detached["pos"], bat["pos"]) < .1, detached)
    require(not c("prop.show", prop=handle, on=False)["on"], "cannot hide model")
    c("prop.remove", prop=handle)
    model = c("prop.create", model="Tommy", pos=[-1983, -5, 20.5])
    handle = model["prop"]
    first = c("prop.anim", prop=handle, play="walk1", loop=True, weight=.8)["anim"]
    require(first["playing"] and first["loop"] and abs(first["weight"] - .8) < .001, first)
    current = wait_until(lambda: c("props.list")["props"][0]["anim"], lambda a: a["ms"] != first["ms"])
    c("mod.load", id="props_demo")
    try:
        for i in range(2):
            if i:
                c("mod.reload", id="props_demo")
            status = wait_until(lambda: c("props_demo.status"), lambda p: p["player"])
            require(status["bat"] and status["stones"] == 6, status)
            owned = [p for p in c("props.list")["props"] if p["by"] == "props_demo"]
            require(len(owned) == 7, owned)
            c("props_demo.drop")
            c("props_demo.wear")
    finally:
        c("mod.unload", id="props_demo")
    require([p["prop"] for p in c("props.list")["props"]] == [handle], "unload affected another owner")
    require("anim" not in c("prop.anim", prop=handle, stop=True), "animation still registered")
    c("prop.remove", prop=handle)
    return dict(hand=bat["parent_name"], clip=current["length_ms"], owned=len(owned))


def collision_test(g, player):
    c = g.call
    fixed = c("world.shapes", at=[-1984, -5, 23], radius=160, what="static", native_triangles=True, max=2000)
    require(fixed["count"] == len(fixed["shapes"]) and
            {"box", "sphere", "pole", "triangle"} <= fixed["kinds"].keys(), fixed["kinds"])
    for kind in ("sphere", "pole"):
        samples = [s for s in fixed["shapes"] if s["kind"] == kind]
        require(any(s["radius"] > 0 for s in samples), (kind, samples[:2]))
        if kind == "pole":
            require(all(s["center"][1] == 0 for s in samples), samples[:2])
    ordered = sorted(json.dumps(s, sort_keys=True, allow_nan=False) for s in fixed["shapes"])
    digest = hashlib.sha256("\n".join(ordered).encode()).hexdigest()
    river = c("world.water", at=[-1570, -6, -30])
    require(river["water"] and not river["covered"] and river["deep"] and abs(river["height"] + 9.99) < .05, river)
    ground = c("world.ground")
    materials = {m["id"]: m["name"] for m in c("world.materials")["materials"]}
    require(ground["surface"] in materials and river["surface"] in materials, materials)
    x, y, z = player["pos"]
    segment = {"from": [x, y + 3, z], "to": [x, y - 3, z]}
    car = player["vehicle"]["actor"]
    taxi = [s for s in c("world.shapes", what="moving", radius=4)["shapes"] if s.get("actor") == car]
    require(taxi and all(int(s["classes"], 16) & 0x200 for s in taxi), taxi)
    roof = []
    for op, r in (("world.ray", 0), ("world.sweep", .30)):
        first = c(op, **segment)
        ignored = c(op, ignore="car", **segment)
        again = c(op, **segment)
        require(first.get("actor") == again.get("actor") == car and first["prim"] == again["prim"], again)
        require(ignored["ignored"] == car and ignored["surface"] == ground["surface"] and
                abs(ignored["pos"][1] - ground["height"] - r) < .01, ignored)
        roof.append(first["distance"] + r)
    require(abs(roof[0] - roof[1]) < .01, roof)
    c("mod.load", id="probe")
    try:
        for i in range(2):
            if i:
                c("mod.reload", id="probe")
            readout = wait_until(lambda: c("probe.status"), lambda p: p["shapes"] and p["ground"] and p["look"])
    finally:
        c("mod.unload", id="probe")
    return dict(kinds=fixed["kinds"], digest=digest, river=river["height"], material=materials[ground["surface"]],
                table=len(materials), taxi=len(taxi), roof=roof, probe=readout["shapes"])


def geometry_test(g):
    c = g.call
    poses = c("actor.meshes", actor="car")
    pieces = poses["list"]
    require(poses["pieces"] == len(pieces) > 0 and poses["triangles"] > 0, "missing taxi geometry")
    dims = [max(p["hi"][i] for p in pieces) - min(p["lo"][i] for p in pieces) for i in range(3)]
    require(all(math.isfinite(x) and 1 < x < 8 for x in dims), dims)
    c("scene.focus", at="player", radius=20)
    survey = wait_until(lambda: c("scene.pieces", limit=1), lambda s: s["ready"], 15)
    require(survey["pieces"] and survey["triangles"] and survey["walked_frames"] and not survey["unreadable"],
            survey)
    watch = c("frames.watched", limit=0)
    require(watch["total"] >= survey["pieces"] and not watch["frames"], watch)
    return dict(pieces=len(pieces), vertices=sum(p["vertices"] for p in pieces), triangles=poses["triangles"],
                bounds=dims, scenery=survey["triangles"], frames=survey["walked_frames"],
                walk_ms=survey["walk_ms"], scan_ms=survey["scan_ms"])


def release_test(g, frames):
    c = g.call
    seq = g.latest()
    g.tool("input", steps=[{"key": "Esc", "ms": 90}])

    def top():
        return (c("menu.state")["menus"] or [{}])[0].get("name")

    for name, button in (("gamemenu", 102), ("exityesno", 138)):
        wait_until(top, lambda m: m == name)
        c("menu.click", id=button, menu=name)
    wait_until(top, lambda m: m == "mainmenu", 25)
    released = c("events.since", seq=seq, types="FRAME_RELEASED", limit=1000)["events"]
    require(sorted(e["data"]["frame"] for e in released) == sorted(frames), released)
    cleanup = c("scene.pieces", limit=0)
    require(not any(cleanup[k] for k in ("pieces", "meshes_cached", "walked_frames", "ready")), cleanup)
    c("scene.focus", off=True)
    remaining = c("frames.watched", bridge=True)
    require(not remaining["frames"] and not remaining["faults"], remaining)
    return len(released)


def step_test(c):
    require(c("player.lock", on=True)["locked"] and c("control.state")["locked"], "no player lock")
    require(not c("player.lock", on=False)["locked"] and not c("control.state")["locked"], "player still locked")
    # Tick does not call Engine for a sleeping car. No pedal or move command
    # should be necessary to hand it to a mod.
    wait_until(lambda: c("car"), lambda car: not car["body"]["awake"], 15)
    y = c("vehicle.body")["pos"][1]
    require(c("control.state")["vehicle_hook"] == "none", "vehicle already claimed")
    c("mod.load", id="hover")
    try:
        require(c("hover.toggle")["on"], "cannot hover")
        lifted = wait_until(lambda: c("hover.status"), lambda s: s["steps"] > 25 and s["height"] > y + 1)
        require(c("control.state")["vehicle_hook"] == "hover", "wrong owner")
        require(sum(cap["by"] == "hover" for cap in c("input.state")["captures"]) == 8, "capture")
        def above_ground():
            x, h, z = c("vehicle.body")["pos"]
            hit = c("world.ray", what="static", **{"from": [x, h + 2, z], "to": [x, h - 30, z]})
            return h - hit["pos"][1]
        height = wait_until(above_ground, lambda h: abs(h - 1.5) < .02)
        c("mod.reload", id="hover")
        require(not c("hover.status")["on"] and not c("input.state")["captures"], "reload")
        def landed():
            return wait_until(lambda: c("car"), lambda d: abs(d["pos"][1] - y) < .1 and
                              all(w["on_ground"] for w in d["wheels"]))
        landed()
        c("hover.toggle")
        wait_until(above_ground, lambda h: abs(h - 1.5) < .02)
    finally:
        c("mod.unload", id="hover")
    landed()
    require(not c("input.state")["captures"], "orphan controls")
    require(c("control.state")["vehicle_hook"] == "none", "orphan vehicle hook")
    c("vehicle.move", velocity=[0, 1.5, 0], ms=550)
    wait_until(lambda: c("vehicle.body")["pos"][1], lambda h: h > y + .3)
    wait_until(lambda: c("control.state"), lambda s: not s["moving"] and not s["faults"])
    landed()
    return dict(height=height, steps=lifted["steps"])


def solver_test(g, actor):
    """Observe the original wheel solve, including the first grounded substep."""
    c = g.call
    probe = "sdk_interop_probe"

    def read(**kw):
        return c(probe + ".telemetry", **kw)

    def landing(limit):
        # The threshold must be the only variable. A rolling taxi can hit
        # a curb, roll over and never land on four wheels a second time.
        c("vehicle.body", velocity=[0, 0, 0], turn=[0, 0, 0])
        def parked():
            state = c("vehicle.body")
            wheels = c(probe + ".wheels", car=actor)["wheels"]
            return state["up"][1] > .98 and math.hypot(*state["velocity"]) < .1 and \
                math.hypot(*state["turn"]) < .1 and len(wheels) == 4 and all(w["flags"] & 1 for w in wheels)
        wait_until(parked, bool)
        read(reset=True, threshold=limit)
        start = c(probe + ".wheels", car=actor, impulse=[0, 5, 0])
        history = []
        flight = False
        for _ in range(60):
            g.sleep(90)
            current = c(probe + ".wheels", car=actor)
            wheels = current["wheels"]
            require(len(wheels) == 4, wheels)
            supported = sum(bool(w["flags"] & 1) for w in wheels)
            if not history or history[-1][1] != supported:
                history.append((_, supported, current["velocity"]))
            if not supported:
                flight = True
            elif flight and supported == 4:
                sample = read()
                require(sample["airborne"] and sample["grounded"] and not sample["invalid"], sample)
                return sample
        raise AssertionError((g.build, limit, "wheel support during flight", start["velocity"], history,
                              c("vehicle.body"), read()))

    c("mod.load", id=probe)
    try:
        state = read(start=True, reset=True, threshold=0)
        require(state["subscribed"] and state["rejects"], state)
        g.tool("input", steps=[{"action": "Accelerate", "ms": 550}])
        sample = read()
        require(sample["steps"] > 1 and sample["grounded"] and not sample["invalid"] and
                0 < sample["max_dt"] <= .02801 and sample["peak_force"] > 10, sample)
        wheels = sample["wheels"]
        steered = [w["mount"][0] for w in wheels if w["flags"] & 1]
        require(len(steered) == 2 and min(steered) < 0 < max(steered) and
                any(w["flags"] & 2 for w in wheels) and all(w["radius"] > 0 for w in wheels), sample)
        g.tool("input", steps=[{"action": "Handbrake", "ms": 250}])
        braked = read()
        require(braked["bypassed"] and not braked["invalid"], braked)
        first = landing(0)
        require(first["impact"] > 0 and first["contacts"], first)
        second = landing(10000)
        require(not second["contacts"] and second["legacy"], second)
        c("mod.reload", id=probe)
        empty = read()
        require(not empty["subscribed"] and not empty["steps"], empty)
        return dict(steps=sample["steps"], contacts=first["contacts"], impact=first["impact"],
                    legacy=second["legacy"], bypassed=braked["bypassed"])
    finally:
        c("mod.unload", id=probe)


def drivers(g, root, profile):
    """Shoot a traffic driver, then extract the driver of another car."""
    free_ride(g, profile)
    c = g.call
    probe = "sdk_interop_probe"
    runtime = c("mod.load", id=probe).get("runtime", "native")
    attempts = []
    killed = False
    pitch = 0.0

    def sample(**kw):
        return c(probe + ".riders", **kw)

    try:
        require(sample()["active"] == 1, "transport event hooks")
        require(g.on_foot(), "exit taxi")
        g.tool("input", steps=[dict(action="Forwards", ms=1000), dict(wait_ms=300)])
        c("human.invulnerable", on=True)
        for _ in range(36):
            def moving():
                for row in c("world.near", type=4, radius=180, max=80)["actors"]:
                    car = row["actor"]
                    if row["name"] != "traffic_element" or any(car == a[0] for a in attempts[-14:]):
                        continue
                    body = c("vehicle.body", car=car)
                    if math.hypot(*body["velocity"]) > 2 and body["up"][1] > .99:
                        return car

            car = wait_until(moving, bool, 8)
            attempts.append([car])
            c("vehicle.move", car=car, velocity=[0, 0, 0], turn=[0, 0, 0], ms=15000)
            try:
                body = wait_until(lambda: c("vehicle.body", car=car), lambda b: math.hypot(*b["velocity"]) < .2)
                centre = body["pos"]
                aim = sample(at=centre)
                if not aim.get("driver"):
                    continue
                def project(point, axis):
                    return sum((p-q)*v for p, q, v in zip(point, centre, body[axis]))
                # Aim through the windscreen. The weapon is off the player axis.
                offset = project(aim["neck"], "right") + .07

                def place(distance):
                    pos = [p + distance*r + offset*f for p, r, f in zip(centre, body["forward"], body["right"])]
                    ground = c("world.ground", at=[pos[0], pos[1]+1.5, pos[2]])
                    pos[1] = ground["pos"][1]+.05 if ground.get("pos") else centre[1]+.5
                    c("world.teleport", actor="player", to=pos, dir=[-r for r in body["forward"]])
                    g.sleep(600)
                    return math.dist(g.player()["pos"], pos) < .8

                if not place(4.5):
                    continue
                aim = sample(at=centre)
                if not aim.get("driver"):
                    continue
                if not killed:
                    c("human.ammo", slot=0, loaded=50, reserve=20)
                    g.sleep(750)
                    before = sample()
                    target = (g.player()["pos"][1]+1.47-aim["neck"][1])/10.0
                    start = g.latest()
                    c("input.seq", steps=[dict(action="Aim Y", frames=1, value=target-pitch),
                                          dict(action="Fire", ms=600, after_ms=100)])
                    pitch = target
                    g.sleep(800)
                    hit = sample()
                    shots = c("events.since", seq=start, types="SHOT")["events"]
                    attempts[-1].append((len(shots), hit["hits"], hit["deaths"], hit["flags"]))
                    require(not hit["failures"] and hit["paired"] == hit["deaths"], hit)
                    if hit["deaths"] == before["deaths"] or not (hit["flags"] & 8):
                        continue
                    killed = True
                    # Give traffic its own update. It can legally release this
                    # driver. A second car can then exercise the clone path.
                    continue
                result = sample(at=centre, pull=True)
                attempts[-1].append(result)
                if not result.get("pulled"):
                    continue
                done = sample()
                require(not result["wrong"] and result["clones"] == 1 and not done["failures"] and
                        done["drivers"] == done["deaths"]+1, attempts)
                return dict(runtime=runtime, attempts=len(attempts), **done)
            finally:
                c("vehicle.move", car=car, ms=0)
        raise AssertionError(attempts)
    finally:
        c("human.invulnerable", on=False)
        c("mod.unload", id=probe)


def bullets(g, root, profile):
    """Use the game weapon, native collision grid and independent mod callbacks."""
    free_ride(g, profile)
    c, mod = g.call, "sdk_interop_probe"
    require(g.on_foot(), "exit taxi")
    g.tool("input", steps=[dict(action="Forwards", ms=1000), dict(wait_ms=300)])
    here = [-1973, -4.86, 23]
    c("world.teleport", actor="player", to=here, dir=[1, 0, 0])
    g.sleep(1350)
    man = g.spawn_human("Paulie", [here[0]+3, here[1]+.3, here[2]+7])
    runtime = c("mod.load", id=mod).get("runtime", "native")

    def get(**params):
        return c(mod+".bullets", **params)

    try:
        g.sleep(220)
        killed = c("human.hit", actor=man, type=0, dir=[0, 0, -1], damage=1000)
        require(not killed["alive"], killed)
        g.sleep(1500)
        c("human.ammo", slot=0, loaded=50, reserve=100)
        c("input.seq", steps=[dict(action="Aim Y", frames=1, value=.12)])
        here = g.pos("player")
        centre = [here[0]+3, here[1], here[2]]
        c("hits.shape", actor=man, capsules=[[*here, *centre, .05]])
        require(len(c("hits.state")["shapes"]) == 1, "bridge shape")
        c("hits.shape", actor=man, clear=True)
        results = []
        for mode in (1, 2, 3):
            before = get(mode=mode, at=g.pos(man), centre=centre)
            require(before["rc"] == 1 and not before["errors"], before)
            state = c("hits.state")
            require(state["bullets"]["providers"] == int(mode != 3), state)
            require([v["capsules"] for v in state["shapes"]] == {1: [], 2: [0], 3: [2]}[mode], state)
            start = g.latest()
            c("input.seq", steps=[dict(action="Fire", ms=370, after_ms=150)])
            g.sleep(640)
            after = get()
            events = c("events.since", seq=start, types="SHOT,BULLET_HIT,HUMAN_HIT")["events"]
            shots = sum(e["type"] == "SHOT" for e in events)
            surfaces = sum(e["type"] == "BULLET_HIT" for e in events)
            body = [e["data"] for e in events if e["type"] == "HUMAN_HIT"]
            data = (before, after, events[:4], c("hits.state"))
            require(shots and not after["errors"] and after["impacts"] == after["offered"], data)
            if mode != 3:
                require(after["exclusions"] > before["exclusions"] and after["casts"] > before["casts"], data)
            if mode == 1:
                require(surfaces and after["ignored"] and not after["body"] and not body, data)
            else:
                require(len(body) == shots and not surfaces and after["body"]-before["body"] == shots, data)
                require(all(h["actor"] == man and h["taken"] and h["shape"] == (16 if mode == 2 else 1)
                            for h in body), data)
                if mode == 2:
                    require(after["redirected"] == shots and not after["filters"], data)
                else:
                    require(after["filters"] == shots and after["casts"] == before["casts"], data)
            results.append([shots, surfaces, len(body)])
        require(get(mode=2)["rc"], "restore provider")
        c("mod.reload", id=mod)
        state = c("hits.state")
        require(not state["bullets"]["providers"] and not state["shapes"] and
                not state["bullets"]["faults"] and not state["filters"], state)
        return dict(runtime=runtime, shots_world_body=results, casts=after["casts"], exclusions=after["exclusions"])
    finally:
        c("mod.unload", id=mod)
        c("world.remove", actor=man)


def riders(g, root, profile):
    """Drive the normal firearm path through the native vehicle Hit virtual."""
    free_ride(g, profile)
    c = g.call
    probe = "sdk_interop_probe"
    runtime = c("mod.load", id=probe).get("runtime", "native")
    car = g.player()["vehicle"]["actor"]

    def sample():
        return c(probe + ".riders")

    try:
        initial = sample()
        require(initial["active"] == 1 and initial["taxi"], initial)
        require(c(probe + ".entry", op="install")["rc"], "observe native exit")
        require(g.on_foot(), "exit taxi before the shot")
        wait_until(lambda: c(probe + ".entry"), lambda v: v["calls"][5] and not v["busy"], 10)
        wait_until(lambda: c("human.anim_state"), lambda v: v["state"] == 1, 6)
        body = c("vehicle.body", car=car)
        axis, centre = body["right"], body["pos"]
        point = g.player()["pos"]
        side = math.copysign(1, sum((x-y)*r for x, y, r in zip(point, centre, axis)))
        origin = [v + 4*side*r for v, r in zip(centre, axis)]
        ground = c("world.ground", at=[origin[0], centre[1] + 1.5, origin[2]])
        origin[1] = ground["pos"][1] + .15 if "pos" in ground else point[1] + .4
        g.tool("input", steps=[{"action": "Forwards", "ms": 750}, {"wait_ms": 300}])
        walked = g.player()["pos"]
        placed = c("world.teleport", actor="player", to=origin, dir=[-side*r for r in axis])
        c("human.ammo", slot=0, loaded=12, reserve=20)
        start = g.latest()
        g.sleep(1200)
        trace = [g.player(), c("human.anim_state")]
        c("input.seq", steps=[dict(action="Aim Y", frames=1, value=.045),
                              dict(action="Fire", ms=900, after_ms=150)])
        g.sleep(550)
        trace.extend([g.player(), c("human.anim_state"), c("input.state")])
        g.sleep(680)
        results = sample()
        events = c("events.since", seq=start, types="TRANSPORT_SHOT")["events"]
        shots = c("events.since", seq=start, types="SHOT")["events"]
        rays = c("events.since", seq=start, types="BULLET_HIT")["events"]
        struck = [r for r in rays if r["data"].get("struck") == car]
        require(results["taxi_rays"] and results["taxi_rays"] == len(struck) and results["rays"] == len(rays),
                (results, rays[:3]))
        require(results["cars"] and not results["failures"] and len(events) == results["hits"] and shots,
                (results, len(events), shots[:1], point, walked, origin, ground, placed, trace, g.player(), c("human.anim_state"), c("human.items")))
    finally:
        c("mod.unload", id=probe)
    return dict(runtime=runtime, **results)


def dogs(g, root, profile):
    """Observe the native dog before, during and after a nested SDK hit."""
    c = g.call
    probe = "sdk_interop_probe"
    runtime = c("mod.load", id=probe).get("runtime", "native")

    def get(**params):
        return c(probe + ".dog", **params)

    try:
        initial = wait_until(get, lambda d: d.get("count") and d.get("steps"), 12)
        checked = get(check=True)
        require(checked["placed"] and checked["rejected"] and checked["blood"] and not checked["errors"], checked)
        hp = checked["health"]
        require(hp > 2, checked)
        hurt = get(amount=1)
        require(hurt["hit"] and hurt["hits"] == 1 and hurt["before"] == hp and
                hurt["health"] == hurt["after"] == hp-1 and not hurt["errors"], hurt)
        require(get(resume=True)["resumed"], "dog failed to stand")
        require(get(remove=True)["removed"], "filter removal failed")
        steps = get()["steps"]
        g.sleep(150)
        require(get()["steps"] == steps, "dog filter remained registered")
        c("mod.reload", id=probe)
        fresh = wait_until(get, lambda d: d.get("steps"))
        require(not fresh["hits"] and not fresh["errors"], fresh)
        last = get(amount=fresh["health"] + 1, resume=True)
        require(last["hit"] and last["hits"] == 1 and last["flags"] & 1 and last["health"] == -1 and
                last["before"] == fresh["health"] and not last["resumed"] and not last["errors"], last)
        require(len(c("events.since", seq=0, types="DOG_HIT")["events"]) >= 2, "missing native hit events")
        return dict(runtime=runtime, count=initial["count"], health=[hp, hurt["health"], last["health"]],
                    steps=steps, flags=last["flags"], blood=checked["blood"])
    finally:
        c("mod.unload", id=probe)


def support(g, root, profile):
    """Check stationary wheel and side decisions through the real script command."""
    free_ride(g, profile)
    c = g.call
    probe = "sdk_interop_probe"
    runtime = c("mod.load", id=probe).get("runtime", "native")
    car = g.player()["vehicle"]["actor"]

    def get(**params):
        return c(probe + ".support", **params)

    def usable():
        result = g.tool("script", code="iscarusable 0, 0", act={"0": car}, flt={"0": -1, "1": 47})
        require(result.get("state") == "done" and result["flt"][:2] in ([0, 47], [1, 47]), result)
        return bool(result["flt"][0])

    try:
        wait_until(get, lambda d: d["count"] == 4 and d["ground"] == 15)
        require(usable(), "intact car refused on the road")
        b = c("vehicle.body")
        pos = b["pos"]
        pos[1] += 4
        c("vehicle.body", pos=pos, velocity=[0, 0, 0], turn=[0, 0, 0])
        wait_until(get, lambda d: d["ground"] == 0)
        c("vehicle.move", car=car, ms=20000, velocity=[0, 0, 0], turn=[0, 0, 0])
        wait_until(lambda: c("car"), lambda d: abs(d["speed"]) < .2)
        require(not usable(), "no wheels supported")
        ordinary = get(mask=0)
        require(ordinary["rc"] == 1 and not ordinary["detached"], ordinary)
        observed = wait_until(get, lambda d: d["calls"] > ordinary["calls"])
        decisions = []
        for mask in (0, 5, 3, 7, 15, 0):
            before = get(mask=mask)
            require(before["rc"] == 1 and not before["ground"], before)
            decisions.append(usable())
            after = get()
            require(after["calls"] > before["calls"] and not after["ground"], (before, after))
        require(decisions == [False, False, False, True, True, False], (decisions, after))
        removed = get(remove=True)
        require(removed["rc"] and not usable() and get()["calls"] == removed["calls"], removed)
        require(get(mask=15)["rc"] and usable(), "support registration")
        c("mod.reload", id=probe)
        empty = get()
        require(not empty["all"] and not empty["ground"] and not usable(), empty)
        return dict(runtime=runtime, queries=removed["calls"], idle=observed["calls"],
                    decisions=decisions, grounded=empty["ground"])
    finally:
        c("vehicle.move", car=car, ms=0)
        c("mod.unload", id=probe)


def corpse(g, root, profile):
    """Dead volume removal, idempotent renewals and restoration across generations."""
    free_ride(g, profile)
    c, probe = g.call, "sdk_interop_probe"
    x, y, z = g.pos("player")
    man = g.spawn_human("Paulie", [x+3.5, y+.1, z+7])
    runtime = c("mod.load", id=probe).get("runtime", "native")

    def count():
        rows = c("world.shapes", at=g.pos(man), radius=3, what="moving")["shapes"]
        return sum(row.get("actor") == man for row in rows)

    def set_claim(value):
        row = c(probe+".corpse", at=g.pos(man), suppress=value)
        require(row.get("found") and not row["player"], row)
        return row

    try:
        initial = wait_until(count, lambda n: n == 2)
        rejected = set_claim(True)
        require(rejected["alive"] and not rejected["rc"] and count() == initial, rejected)
        hit = c("human.hit", actor=man, type=0, dir=[0, 0, -1], damage=1000)
        require(hit["was_alive"] and not hit["alive"], hit)
        dead = wait_until(count, lambda n: n == 1)
        history = [initial, dead]
        for suppress, expected in ((True, 0), (True, 0), (False, dead), (True, 0)):
            row = set_claim(suppress)
            history.append(count())
            require(row["rc"] and not row["alive"] and history[-1] == expected, (row, history))
        c("mod.reload", id=probe)
        history.append(count())
        require(history[-1] == dead, history)
        require(set_claim(True)["rc"] and not count(), history)
        c("world.remove", actor=man)
        man = None
        c("mod.reload", id=probe)
        require(not c("events.since", seq=0, types="MOD_FAULTED")["events"], history)
        return dict(runtime=runtime, volumes=history)
    finally:
        c("mod.unload", id=probe)
        if man:
            c("world.remove", actor=man)


def entry(g, root, profile):
    """Exercise native entry callbacks, including nested cancellation and an ordinary retry."""
    free_ride(g, profile)
    c = g.call
    probe = "sdk_interop_probe"
    runtime = c("mod.load", id=probe).get("runtime", "native")
    car = g.player()["vehicle"]["actor"]

    def invoke(op="status", **kw):
        return c(probe + ".entry", op=op, **kw)

    try:
        initial = invoke("install")
        require(initial.get("rc") and initial["seat"] == 0 and initial["busy"], initial)
        require(g.on_foot(), "native exit was blocked")
        exited = wait_until(invoke, lambda v: v["calls"][5] and not v["busy"], 8)
        door = g.player()["pos"]

        def position():
            centre = g.pos(car)
            c("world.teleport", actor="player", to=door, dir=[centre[0]-door[0], 0, centre[2]-door[2]])
            wait_until(invoke, lambda v: v["can"], 6)

        position()
        require(not invoke("cancel")["rc"] and not invoke("pull")["rc"], "no occupant or reservation")
        veto = invoke("resume", mode=1)
        require(veto["rc"] and veto["calls"][2] == 1 and not veto["pending"] and not veto["busy"], veto)
        reserved = invoke("resume", mode=2)
        require(reserved["rc"] and reserved["pending"] and reserved["busy"], reserved)
        require(not invoke("cancel", seat=1)["rc"], "cancelled the wrong seat")
        released = wait_until(invoke, lambda v: v["cancelled"], 8)
        require(not released["busy"] and not released["pending"] and released["seat"] == -1 and
                released["reserved"] == 1 and not g.player().get("vehicle"), released)
        position()
        ordinary = invoke("resume", mode=0)
        require(ordinary["rc"] and ordinary["pending"], ordinary)
        done = wait_until(invoke, lambda v: v["seat"] == 0 and v["same"], 8)
        require(done["calls"][2] == 3 and done["calls"][4] == 2 and done["calls"][5] == exited["calls"][5] and
                done["reserved"] == 2 and not done["pending"] and not done["failures"], done)
        # Turn the taxi around at the same spot. The right door must
        # face the clear side of the road for the native collision test.
        require(g.on_foot(), "leave after successful retry")
        wait_until(invoke, lambda v: v["calls"][5] > exited["calls"][5] and not v["busy"], 8)
        body = c("vehicle.body", car=car)
        centre = body["pos"]
        point = door
        forward = [-v for v in body["forward"]]
        c("world.teleport", actor=car, to=centre, dir=forward)
        wait_until(lambda: c("vehicle.body", car=car), lambda b: math.dist(b["forward"], forward) < .15, 5)
        invoke(mode=3)
        c("world.teleport", actor="player", to=point, dir=[centre[0]-point[0], 0, centre[2]-point[2]])
        wait_until(lambda: invoke(seat=1), lambda v: v["can"], 6)
        require(invoke("resume", seat=1, alt=1, mode=3)["pending"], "seat reservation from passenger door")
        passenger = wait_until(lambda: invoke(seat=1), lambda v: v["calls"][3] > 0, 9)
        require(passenger["seat"] == 1 and not passenger["failures"], passenger)
        require(g.on_foot(), "leave passenger seat")
        wait_until(lambda: invoke(seat=1), lambda v: not v["busy"] and v["seat"] == -1 and v["calls"][5] >= 3, 8)
        invoke(mode=4)
        point = g.player()["pos"]
        body = c("vehicle.body", car=car)
        axis, centre = body["right"], body["pos"]
        offset = sum((x-y)*r for x, y, r in zip(point, centre, axis))
        point = [v + (math.copysign(1.7, offset) - offset)*r for v, r in zip(point, axis)]
        aim = [-math.copysign(1, offset)*r for r in axis]
        c("world.teleport", actor="player", to=point, dir=aim)
        wait_until(lambda: invoke(seat=1), lambda v: v["can"], 6)
        g.tool("input", steps=[{"wait_ms": 700}, {"action": "Action", "ms": 100}])
        done = wait_until(lambda: invoke(seat=1), lambda v: v["seat"] == 1, 8)
        require(done["calls"][1] and done["calls"][2] == 5 and done["calls"][4] == 4 and not done["failures"], done)
        require(invoke("remove")["rc"], "filter removal failed")
    finally:
        c("mod.unload", id=probe)
    return dict(runtime=runtime, **done)


def seats(g, root, profile):
    """Use the game actor APIs exclusively, including across a worker boundary."""
    free_ride(g, profile)
    c = g.call
    probe = "sdk_interop_probe"
    runtime = c("mod.load", id=probe).get("runtime", "native")
    try:
        sample = c(probe + ".road")
        require(all(sample.get(k) for k in ("driver", "bounds", "living", "dead", "invalid",
                                             "attached", "pose", "moved", "detached")), sample)
        require(sample["taxi"] == sample["flags"] == 1, sample)
    finally:
        c("mod.unload", id=probe)
    return dict(runtime=runtime, **sample)


def drops(g, root, profile):
    """Check a real throw, ownership, collection and the native restore reader."""
    free_ride(g, profile)
    c = g.call
    require(g.on_foot(), "leave the taxi")
    probe = "sdk_interop_probe"
    runtime = c("mod.load", id=probe).get("runtime", "native")
    required = {"dropped_items", "dropped_item_state", "dropped_item_control",
                "dropped_item_grab", "dropped_item_pose", "dropped_item_pickup"}
    sdk = c("sdk.capabilities")
    missing = required - set((sdk["compat32"] if runtime == "compat32" else sdk)["functions"])
    require(not missing, missing)

    def registry():
        return c("items.dropped")["items"]

    def drive(handle, op, **args):
        return c(probe + ".dropped_item", id=handle, op=op, **args)

    x, y, z = g.player()["pos"]
    thrower = g.spawn_human("Paulie", [x + 2.6, y, z + 1])
    guns = {i["id"] for i in c("human.items", actor="player")["items"]}
    item = next(i["id"] for i in c("world.items", query="colt")["items"] if i["kind"] == "firearm" and i["id"] not in guns)
    known = {v["id"] for v in registry()}
    c("world.give", actor=thrower, item=item, loaded=3, reserve=7)
    g.tool("script", code=f"human_throwitem 0, {item}", act={"0": thrower})
    first = wait_until(registry, lambda rows: any(v["id"] not in known and v["item"] == item for v in rows))
    original = next(v for v in first if v["id"] not in known and v["item"] == item)
    handle = original["id"]
    require((original["loaded"], original["reserve"]) == (3, 7), original)
    require(drive(handle, "control", on=True)["ok"], original)
    rest = wait_until(lambda: drive(handle, "state"), lambda v: v.get("phase") == 2 and v.get("controlled"))
    require(rest["listed"] and rest["item"] == item and rest["valid_box"], rest)
    require(drive(handle, "grab")["ok"], "grab")
    require(not c("items.pickup", id=handle)["collected"], "other holder")
    position = [x + .4, y + .3, z + .4]
    orientation = [math.cos(.25), 0, math.sin(.25), 0]
    require(drive(handle, "pose", pos=position, rotation=orientation)["ok"], "pose")
    require(drive(handle, "release", velocity=[0, 0, 30])["ok"], "release")
    moved = next(v for v in registry() if v["id"] == handle)
    require(math.dist(moved["pos"], position) < .02 and moved["release_sequence"] == 1 and
            moved["release_velocity"] == [0, 0, 12] and not moved["held"], moved)
    require(drive(handle, "grab")["ok"], "second grab")
    c("mod.unload", id=probe)
    freed = next(v for v in registry() if v["id"] == handle)
    require(not freed["controlled"] and not freed["held"] and freed["release_sequence"] == 2, freed)
    require(c("mod.load", id=probe)["loaded"], "provider reload")
    key = "drop-test-" + uuid.uuid4().hex[:12]
    points = root / "mml" / "restore"
    require(not list(points.glob(key + ".*")), key)
    g.tool("restore", save=key)
    files = {path: path.read_bytes() for path in points.glob(key + ".*")}
    try:
        require(drive(handle, "pickup")["ok"] and not drive(handle, "pickup")["ok"], "native pickup")
        g.tool("restore", load=key)
        restored = wait_until(registry, lambda rows: any(v["phase"] == 3 and v["item"] == item for v in rows))
        after = next(v for v in restored if v["phase"] == 3 and v["item"] == item)
        require(after["id"] != handle and math.dist(after["pos"], moved["pos"]) < .06 and
                abs(sum(a*b for a, b in zip(after["rotation"], moved["rotation"]))) > .99, after)
        require(not drive(handle, "pickup")["ok"] and not drive(handle, "state")["ok"], "stale handle")
        require(drive(after["id"], "pickup")["ok"] and not drive(after["id"], "pickup")["ok"], after)
        inventory = c("human.items", actor="player")["items"]
        require(any(i["id"] == item and (i["loaded"], i["reserve"]) == (3, 7) for i in inventory), inventory)
    finally:
        if files and all(path.read_bytes() == data for path, data in files.items()):
            g.tool("restore", delete=key)
    c("mod.unload", id=probe)
    return dict(item=item, phase=original["phase"], id=handle, restored=after["id"], runtime=runtime,
                loaded=after["loaded"], reserve=after["reserve"], sequence=freed["release_sequence"])


def bodies(g, root, profile):
    """The game's temporary actor owns a separate reference to the prop."""
    free_ride(g, profile)
    c = g.call
    required = {"prop_physics", "prop_push", "prop_body", "prop_disable_shadow_receivers",
                "prop_physics_provider", "prop_physics_pose"}
    missing = required - set(c("sdk.capabilities")["functions"])
    require(not missing, missing)
    x, y, z = g.player()["pos"]
    origin = [x + 5.5, y + 4.7, z + 6]
    prop = c("prop.create", model="2bbat1", at=origin)["prop"]

    def current():
        return next(v for v in c("props.list")["props"] if v["prop"] == prop)

    try:
        physical = c("prop.physics", prop=prop, mass=2)["physics"]
        require(physical.get("actor") and physical["mass"] == 2, physical)
        c("prop.push", prop=prop, impulse=[6, 2, 0])
        moved = wait_until(current, lambda v: v["pos"][0] > origin[0] + .1)
        destination = [x + 6, y + 7, z + 4]
        pending = c("prop.place", prop=prop, pos=destination)["physics"]
        require(pending.get("pending") or pending.get("actor"), pending)
        remade = wait_until(current, lambda v: v.get("physics", {}).get("actor"))
        require(remade["physics"]["mass"] == 2 and abs(remade["pos"][0] - destination[0]) < .1, remade)
        c("prop.push", prop=prop, impulse=[0, 0, 4], at=remade["pos"])
        wait_until(current, lambda v: v["pos"][2] > destination[2] + .04)
        c("prop.physics", prop=prop, on=False)
        require("physics" not in current(), "stale body")
        c("prop.place", prop=prop, pos=origin)
        attached = c("prop.attach", prop=prop, parent="player", bone="r_hand")
        require(attached["parent_name"].endswith("r_hand"), attached)
        c("prop.attach", prop=prop, parent="world")
        c("prop.place", prop=prop, pos=origin)
        c("prop.physics", prop=prop, mass=.5)
        last = wait_until(current, lambda v: v.get("physics", {}).get("actor"))
        require(last["physics"]["mass"] == 1, last)
    finally:
        c("prop.remove", prop=prop)
    require(not c("props.list")["props"], "stale physical prop")
    probe = "sdk_interop_probe"
    runtime = c("mod.load", id=probe).get("runtime", "native")
    try:
        sample = c(probe + ".bodies")
        require(all(sample.get(k) == 1 for k in ("native", "external", "grip", "creates", "removes",
                                                "pushes", "grabs", "releases", "cancels")), sample)
    finally:
        c("mod.unload", id=probe)
    require(not c("props.list")["props"], "SDK left a physical prop")
    return dict(initial=physical, dx=moved["pos"][0]-origin[0], remade=remade["physics"], last=last["physics"],
                provider=sample, runtime=runtime)


def effects(g, root, profile):
    """Observe the parked taxi's native emitters before trying a replacement."""
    free_ride(g, profile)
    c = g.call
    sdk = c("sdk.capabilities")
    required = {"car_exhaust", "exhaust_hook", "weather_get", "weather_set", "weather_reset",
                "particle_def", "particle_def_set", "particle_hook"}
    require(required <= set(sdk["functions"]), sorted(required - set(sdk["functions"])))
    mods = []

    def load(mod):
        row = c("mod.load", id=mod)
        require(row["loaded"], row)
        mods.append(row.get("runtime", "native"))

    car = c("exhaust.state")
    require("car" in car and car["car"]["car"] == c("car")["car"], car)
    pipe = car["car"]
    require(pipe["pipes"] and pipe["type"] > 0 and abs(pipe["death_share"] - .1) < 1e-5, pipe)
    for part in pipe["pipes"]:
        require(abs(math.hypot(*part["dir"]) - 1) < .003, part)
    index = pipe["type"]
    tables = c("particles.defs", index=index)
    rec = tables["records"][0]
    require(tables["count"] > index and rec["model"] and rec["interval_ms"][0] > 0, rec)
    change = rec["scale"] + .125
    try:
        require(abs(c("particles.def.set", index=index, scale=change)["scale"] - change) < 1e-4, rec)
    finally:
        c("particles.def.set", index=index, scale=rec["scale"])
    require(c("particles.defs", index=index) == tables, tables)
    original = c("weather.state")
    load("storm")
    try:
        status = wait_until(lambda: c("storm.status"), lambda t: t["rain"] and t["drops"] > 0)
        require(c("weather.state")["on"] and status["on"], status)
        require(c("weather.set", dir_x=.25)["dir_x"] == .25, "wind direction")
    finally:
        c("mod.unload", id="storm")
    restored = c("weather.state")
    require(restored == original, (original, restored))
    load("wind")
    try:
        wind = wait_until(lambda: c("wind.status"), lambda w: w["pushed"] > 0, 12)
        particles = c("particles.state")
        require(particles["hook"] == "wind" and particles["moved_by_hook"] and not particles["faults"], particles)
    finally:
        c("mod.unload", id="wind")
    require(c("particles.state")["hook"] == "none", "particle unload")
    load("exhaust_fx")
    try:
        exhaust = wait_until(lambda: c("exhaust_fx.status"), lambda w: w["told"] and w["car"] and w["made"], 12)
        observation = c("exhaust.state")
        require(observation["hook"] == "exhaust_fx" and observation["calls"] > 0 and
                observation["skipped"] > 0 and not observation["faults"], observation)
    finally:
        c("mod.unload", id="exhaust_fx")
    require(c("exhaust.state")["hook"] == "none", "exhaust unload")
    defaults = c("weather.reset")
    require(c("weather.state") == defaults, defaults)
    return dict(mods=mods, effects=len(required), records=tables["count"], emitter=rec["model"],
                count=len(pipe["pipes"]), jet=pipe["jet_speed"], rain=status["drops"], moves=wind["pushed"],
                puffs=exhaust["made"], reset=defaults["on"])


def drive(g, root, profile):
    free_ride(g, profile)
    c = g.call
    actor = g.player()["vehicle"]["actor"]
    # The free ride script lets the car roll onto its springs before it rests.
    taxi = wait_until(lambda: c("car"), lambda d: d["speed"] < .01 and abs(d["rpm"] - 800) < 3, 15)
    require(taxi["car"] == actor and taxi["which"] == "driven" and c("car", car=actor)["which"] == "given", actor)
    require(taxi["engine_on"] and taxi["gear"] == taxi["gear_effective"] == 1 and taxi["gear_max"] == 4 and
            taxi["mass"] == 1520 and taxi["fuel_tank"] == 60 and abs(taxi["rpm_max"] - 3300) < .01, taxi)
    require(taxi["engine_health"] == 1 and 58 < taxi["fuel"] <= 60 and abs(taxi["steer_max"] - math.pi / 4) < .001, taxi)
    pose = c("vehicle.body", car=actor)
    require(math.dist(pose["pos"], taxi["pos"]) < .1 and abs(taxi["body"]["substep_max_s"] - .028) < .001, pose)
    for k in ("forward", "right", "up"):
        require(math.dist(taxi["body"][k], pose[k]) < .02 and abs(math.hypot(*pose[k]) - 1) < .001, pose)
    wheels = taxi["wheels"]
    require(len(wheels) == 4 and len({w["frame_address"] for w in wheels}) == 4, wheels)
    require(all(w["material"] > 0 and w["on_ground"] and w["normal"][1] > .99 and w["force_n"] > 0 and
                0 < w["compression_m"] < w["free_length_m"] and w["stiffness"] > 60000 for w in wheels), wheels)
    for w in wheels:
        x, y, z = w["point"]
        hit = c("world.ray", ignore="car", **{"from": [x, y+.2, z], "to": [x, y-.2, z]})
        require(hit["surface"] == w["material"] and math.dist(hit["pos"], w["point"]) < .02, (hit, w))
    require(abs(sum(w["load_n"] for w in wheels) / taxi["mass"] - 10) < .4, wheels)
    require(c("vehicle.body", turn=[0, 0, 0])["turn"] == [0, 0, 0], "body write failed")
    steps = step_test(c)
    mod = "engine_note"
    old = c("config.get", mod=mod)["changes"].get("volume")
    require(not next(x["loaded"] for x in c("mods.list") if x["id"] == mod), "engine_note already loaded")
    c("config.set", mod=mod, key="volume", value=0)
    try:
        c("mod.load", id=mod)
        try:
            def active():
                return wait_until(lambda: c("engine_note.status"), lambda s: s["playing"] and s["voice"])
            idle = active()
            require(abs(idle["pitch"] - (.6 + 1.2 * taxi["rpm"] / taxi["rpm_max"])) < .005, idle)
            g.tool("input", steps=[{"action": "Accelerate", "ms": 1800}])
            moving, raised = c("car"), active()
            require(moving["speed"] > 2 and math.dist(taxi["pos"], moving["pos"]) > 1 and
                    moving["rpm"] > taxi["rpm"] + 200 and raised["pitch"] > idle["pitch"] + .05, moving)
            c("mod.reload", id=mod)
            new = active()
            require(len(c("sounds.list")["sounds"]) == 1 and new["voice"] != idle["voice"], new)
        finally:
            c("mod.unload", id=mod)
        require(not c("sounds.list")["sounds"], "orphan engine sound")
    finally:
        c("config.set", mod=mod, key="volume", value=old)
    solver = solver_test(g, actor)
    return dict(model=taxi["model"], steps=steps, solver=solver, wheels=[w["frame"] for w in wheels], mass=taxi["mass"],
                rpm=moving["rpm"], speed=moving["speed"], pitch=[idle["pitch"], raised["pitch"]])


def programs(g, root, profile):
    free_ride(g, profile)
    c = g.call
    player = g.player()
    api = c("sdk.capabilities")
    require({"script_run", "script_stop", "script_state"} <= set(api["functions"]) and
            "SCRIPT_DEBUG_TEXT" in api["events"], api["missing"])
    for line in ("not_a_command", 'debug_text "bad", broken'):
        try:
            c("script.run", code="// first\r\nwait 5\r\n\r\n" + line + "\r\nend")
        except ToolError as e:
            require("line 4:" in str(e) and line in str(e), e)
        else:
            raise RuntimeError(f"executed incomplete program containing {line}")
    since = g.latest()
    source = ('let flt[12] = flt[1] * 2\nwait 75\ndebug_text "Value = %n%%", 12\n'
              'debug_text "Actor %a", 3\nend')
    done = g.tool("script", code=source, act={"3": "player", "67": "car"}, flt={"1": 21.25}, owner="player")
    require(done["state"] == "done" and done["ticks"] > 1 and done["flt"][12] == 42.5, done)
    entries = {item["i"]: int(item["actor"], 16) for item in done["act"]}
    require(entries[3] == int(player["actor"], 16) and entries[67] == int(player["vehicle"]["actor"], 16), entries)
    messages = c("events.since", seq=since, types="SCRIPT_DEBUG_TEXT")["events"]
    require([m["data"]["name"] for m in messages] == ["Value = 42.5%", "Actor " + player["model"]] and
            all(int(m["data"]["actor"], 16) == entries[3] for m in messages), messages)
    handle = c("script.run", code="wait 15000\nend")["id"]
    require(c("script.stop", id=handle)["stopped"] == 1 and
            c("script.state", id=handle)["state"] == "stopped", "stop")
    probe = "sdk_interop_probe"
    c("mod.load", id=probe)
    try:
        run = lambda **kw: c(probe + ".program", **kw)
        started = run(start=True)
        require(started["id"] and started["state"] == 0, started)
        finished = wait_until(run, lambda r: r["calls"])
        require(finished["same"] and finished["state"] == finished["result"] == finished["calls"] == 1 and
                finished["value"] == 8.5, finished)
        run(start=True, hold=True)
        stopped = run(stop=True)
        require(stopped["same"] and stopped["calls"] == 1 and stopped["state"] == stopped["result"] == 3, stopped)
        pending = run(start=True, hold=True)
        c("mod.reload", id=probe)
        stale = c("script.state", id=pending["id"])
        require(stale["state"] == "stopped" and not run()["calls"], stale)
    finally:
        c("mod.unload", id=probe)
    return dict(result=finished["value"], ticks=done["ticks"], messages=[m["data"]["name"] for m in messages],
                actor_slots=list(entries), stopped=stopped["calls"], unloaded=stale["state"])


def navigation(g, small):
    # The same street has different global indices on the two maps.
    # These are the two retail captures at the same three positions.
    samples = (([-1985, -4.816, 18.1], 199, 13, 2972, "e7971af43f3c75"),
               ([-1985, -4.816, 65.1], 189, 5, 2949, "ba835d9004da22"),
               ([12, 0, 20], 987, 9, 12257, "7db1bcdb05a2d2"))
    if not small:
        samples = (([-1985, -4.816, 18.1], 216, 13, 3284, "dbf1696fefa84c"),
                   ([-1985, -4.816, 65.1], 204, 5, 3259, "158b6095e45848"),
                   ([12, 0, 20], 1143, 9, 14043, "6f4dad29d8d782"))
    found = []
    for pos, index, count, first, digest in samples:
        road = g.call("world.road", at=pos)
        web = g.call("world.web", at=pos, radius=30, max=64)
        require(road["node"] == index and abs(math.dist(pos, road["pos"]) - road["distance"]) < .02, road)
        require(web["count"] == count and web["nodes"][0]["index"] == first, web)
        packed = json.dumps(web["nodes"], sort_keys=True).encode()
        require(hashlib.sha256(packed).hexdigest().startswith(digest), web)
        for limit in (0, 1):
            partial = g.call("world.web", at=pos, radius=30, max=limit)
            require(partial["count"] == count and partial["nodes"] == web["nodes"][:limit], partial)
        found.append([index, count, first])
    return found


def local_roads(g, root, profile):
    free_ride(g, profile)
    return dict(roads=navigation(g, small=True))


def actors(g, root, profile):
    free_ride(g, profile)
    c = g.call
    roads = navigation(g, small=False)
    catalog = c("world.cars")
    require(catalog["count"] > 20 and c("world.spawned")["known"], catalog)
    car = g.tool("spawn", car="Bolt-Thrower", at="car", ahead=12)
    person = g.tool("spawn", human="Paulie", at="player", ahead=5)
    require(car["type"] == 4 and person["type"] == 27 and car["name"] != person["name"], [car, person])
    active = c("world.spawned")["spawned"]
    require(len(active) == 2 and all(r["by"] == "bridge" for r in active), active)
    obj = person["actor"]
    pos = person["pos"][:]
    pos[0] += .4
    moved = g.tool("teleport", actor=obj, to=pos, dir=[1, 0, 0])
    require(math.dist(moved["pos"], pos) < .02 and moved["facing"][0] > .99, moved)
    ref = c("script.run", code="wait 15000\nend", act={"4": obj}, owner=obj)["id"]
    model = c("model.file", actor=obj)["frame"]
    c("frame.watch", frame=model)
    seq = g.latest()
    c("world.remove", actor=obj)
    require(g.wait("ACTOR_DESTROYED", {"actor": obj}, since=seq, timeout=4), obj)
    require(g.wait("FRAME_RELEASED", {"frame": model}, since=seq, timeout=4), model)
    state = c("script.state", id=ref)
    require(not state["act"] and state["state"] == "running", state)
    c("script.stop", id=ref)
    spare = g.tool("spawn", car="Bolt-Thrower", at="car", ahead=24)["actor"]
    f = c("model.file", actor=spare)["frame"]
    c("frame.watch", frame=f)
    seq = g.latest()
    c("world.remove", actor=spare)
    require(g.wait("ACTOR_DESTROYED", {"actor": spare}, since=seq, timeout=4), spare)
    require(g.wait("FRAME_RELEASED", {"frame": f}, since=seq, timeout=4), f)
    require(not c("frames.watched", bridge=True)["frames"], "removed model still watched")
    seat = g.tool("spawn", human="Paulie", at="car", ahead=6, **{"in": car["actor"], "seat": 0})
    for a in (seat["actor"], car["actor"]):
        try:
            c("world.remove", actor=a)
        except ToolError as e:
            require("sits" in str(e), e)
        else:
            raise RuntimeError("removed occupied car or seated character")
    require(len(c("world.spawned")["spawned"]) == 2, "seat ownership")
    return dict(roads=roads, catalog=catalog["count"], car=car["model"], human=person["model"], released=True,
                cleared_register=True, protected_seat=True)


def orders(g, root, profile):
    import test_orders
    free_ride(g, profile)
    for check in (test_orders.test_removed_target, test_orders.test_drive_facing_away, test_orders.test_orders):
        g.case = check.__name__
        try:
            check(g)
            require(not g.fails, g.fails)
        finally:
            g.cleanup()
    return dict(passed=g.passes)


def actions(g, root, profile):
    import test_use_points
    free_ride(g, profile)
    test_use_points.test_native_actions(g)
    require(not g.fails, g.fails)
    return dict(passed=g.passes)


def world_lines(g, expect_d9=True):
    """Measure an actual 3D primitive on the captured game frame, then clear it."""
    from PIL import Image
    c = g.call
    before = wait_until(lambda: c("render.state"), lambda s: s.get("camera") and s["last_scene_world"])
    if g.build in BUILDS:
        require(before["d3d9"] == expect_d9, before)
    import numpy as np
    def pixels():
        s = g.tool("screenshot", max_width=1920)
        with Image.open(next(x["file"] for x in s if "file" in x)) as image:
            w, h = image.size
            roi = image.crop((w//4, h//4, 3*w//4, 3*h//4)).convert("RGB")
            rgb = np.asarray(roi, dtype=np.int16)
            # Temporal reconstruction blends thin lines into the scene. Require
            # their chroma, extent and projection instead of exact RGB values.
            yy, xx = np.where(np.minimum(rgb[:, :, 0], rgb[:, :, 2]) - rgb[:, :, 1] > 47)
            if not len(xx):
                return 0, []
            bounds = [np.quantile(axis, [.01, .99])/size+.25 for axis, size in ((xx, w), (yy, h))]
            return len(xx), [[round(float(v), 4) for v in axis] for axis in bounds]
    base, _ = pixels()
    # The first capture can span the initial switch to the chase camera.
    # Place the marker in the pose that is current after that capture.
    camera = c("render.state")["camera"]
    centre = [p + v * 4 for p, v in zip(camera["eye"], camera["fwd"])]
    first = c("draw.world_state")
    require(not first["bridge"], first)
    try:
        c("draw.world", sphere=dict(centre=centre, radius=.8), color="#FF00FF", on_top=True, ms=10000)
        mark = wait_until(lambda: c("draw.world_state"), lambda s: s["frames_drawn"] >= first["frames_drawn"]+3)
        require(mark["drawn_last_frame"] and mark["bridge"] == 1, mark)
        seen, bounds = wait_until(pixels, lambda data: data[0] > base + 50)
        require(all(abs((a+b)/2-.5) < .04 and b-a > .08 for a, b in bounds), (seen, bounds, camera, mark))
    finally:
        require(c("draw.world", clear=True)["cleared"] == 1, "line owner cleanup")
    clear, _ = wait_until(pixels, lambda data: data[0] < base + 15)
    after = c("render.state")
    require(clear < base + 15 and not c("draw.world_state")["bridge"], (base, seen, clear))
    if g.build in BUILDS:
        require(after["state_capture_failures"] == before["state_capture_failures"], after)
    return dict(pixels=[base, seen, clear], bounds=bounds, d3d9=before["direct3d9"])


def skin_test(g):
    """Observe two independent native single meshes while only one walks."""
    c = g.call
    probe = "sdk_interop_probe"
    x, y, z = g.pos("player")
    c("camera.set", eye=[x, y+1.6, z-2.8], at=[x, y+1, z-8], ms=35000)
    c("mod.load", id=probe)
    actors = []
    try:
        for dx in (-1.5, 1.5):
            actors.append(g.spawn_human("Paulie", [x+dx, y, z-7]))
        a, b = actors
        def mesh(man):
            return c("actor.meshes", actor=man, skinned=True)
        def sample(man):
            s = c(probe + ".mesh_sample", actor=man, skinned=True)
            require(s["ok"] and s["normals"] > 100, s)
            return s
        mesh_a = wait_until(lambda: mesh(a), lambda s: s["triangles"] > 150)
        plain = c("actor.meshes", actor=a)
        require(mesh_a["triangles"] > plain["triangles"], (mesh_a, plain))
        initial, other = sample(a), sample(b)
        require(initial["faces"] == mesh_a["triangles"] == other["faces"], (initial, other, mesh_a))
        c("human.go", actor=a, to=[x-1.5, y, z-18], run=True)
        wait_until(lambda: g.pos(a), lambda position: position[2] < z-7.5)
        moved = wait_until(lambda: sample(a), lambda s: abs(s["moment"]-initial["moment"]) > 50)
        after = mesh(a)
        require(after["triangles"] == mesh_a["triangles"] and any(
                n["version"] != o["version"] for n, o in zip(after["list"], mesh_a["list"])), after)
        still = sample(b)
        require(still["faces"] == moved["faces"] and abs(moved["moment"]-still["moment"]) > 50, (moved, still))
        for man, s in ((a, moved), (b, still)):
            require(math.dist(s["lowest"], g.pos(man)) < 1.75, (man, s))
        return dict(rigid=plain["triangles"], triangles=moved["faces"], normals=moved["normals"],
                    moments=[round(p["moment"], 3) for p in (initial, moved, still)])
    finally:
        for man in actors:
            c("world.remove", actor=man)
        c("camera.release")
        c("mod.unload", id=probe)


def motion_test(g):
    """Fixed camera. Check the actual half-float vectors, including limb deformation."""
    c = g.call
    probe = "sdk_interop_probe"
    def layers(**p):
        return c(probe + ".layers", **p)
    def state():
        return c("gfx.state")["motion"]
    def sample():
        serial = layers(sample=True)["samples"]
        s = wait_until(layers, lambda row: row["samples"] > serial)
        require(not s["invalid"], s)
        return s["moving"]
    x, y, z = g.pos("player")
    c("camera.set", eye=[x, y+1.6, z-2.8], at=[x-1.5, y+1, z-8], ms=35000)
    c("mod.load", id=probe)
    man = None
    try:
        require(layers(motion=True)["observer"] > 0, "motion observer rejected")
        wait_until(layers, lambda s: s["motion"] > 4)
        idle = min(sample() for _ in range(3))
        man = g.spawn_human("Paulie", [x-1.5, y, z-7])
        c("human.go", actor=man, to=[x-1.5, y, z-18], run=True)
        deform = wait_until(state, lambda m: m["skinned_again"] > 0 and m["limbs_most_m"] > .002)
        require(deform["ready"] and deform["skin_hook"] == "on" and not deform["left_out"], deform)
        walking = wait_until(sample, lambda n: n > idle + 80)
        c("world.remove", actor=man)
        man = None
        c("camera.set", eye=[x+5, y+1.6, z-5], at=[x, y, z], ms=15000)
        frame = layers()["frames"]
        wait_until(layers, lambda s: s["frames"] > frame + 5)
        still = min(sample() for _ in range(3))
        c("vehicle.move", velocity=[0, 0, 2.5], ms=1100)
        rigid = wait_until(state, lambda m: m["drawn_again"] > m["skinned_again"] and m["moving"])
        rolling = wait_until(sample, lambda n: n > still + 300)
        require(not rigid["left_out"], rigid)
    finally:
        if man:
            c("world.remove", actor=man)
        c("camera.release")
        c("mod.unload", id=probe)
    require(not state()["asked_by"], state())
    return dict(pixels=[idle, walking, still, rolling], limb_m=deform["limbs_most_m"],
                skinned=deform["skinned_again"], rigid=rigid["moving"])


def ui_test(g):
    """The same SDK draw must be on the frame, hidden, then visible on unload."""
    from PIL import Image
    c = g.call
    probe = "sdk_interop_probe"
    def pixels():
        shot = g.tool("screenshot", max_width=640)
        with Image.open(next(x["file"] for x in shot if "file" in x)) as image:
            w, h = image.size
            roi = image.crop((w*2//5, h*2//5, w*3//5, h*3//5)).convert("RGB")
            return sum(n for n, (r, green, b) in roi.getcolors(roi.width * roi.height)
                       if r > 210 and b > 210 and green < 45)
    def layers(**p):
        return c(probe + ".layers", **p)
    start = pixels()
    c("draw.rect", x=340, y=250, w=120, h=100, color="#FFFF00FF", ms=30000)
    try:
        shown = wait_until(pixels, lambda n: n > start + 3000)
        c("mod.load", id=probe)
        try:
            require(layers(ui=1)["observer"] > 0, "UI observer rejected")
            taken = wait_until(layers, lambda s: s["ui"] >= 3)
            copy = wait_until(pixels, lambda n: n > start + 3000)
            layers(ui=2)
            hidden = wait_until(pixels, lambda n: n <= start + 10)
            latest = wait_until(layers, lambda s: s["last_ui"] > taken["last_ui"] + 2)
        finally:
            c("mod.unload", id=probe)
        restored = wait_until(pixels, lambda n: n > start + 3000)
    finally:
        c("draw.clear")
    cleared = wait_until(pixels, lambda n: n <= start + 10)
    return dict(pixels=[start, shown, copy, hidden, restored, cleared], captured=latest["ui"])


def fog_test(g):
    """Check that the winning request alone drives the draw and releases it."""
    from PIL import Image
    c = g.call
    def purple():
        shot = g.tool("screenshot", max_width=640)
        with Image.open(next(x["file"] for x in shot if "file" in x)) as image:
            w, h = image.size
            roi = image.crop((0, h//3, w, h*9//10)).convert("RGB")
            return sum(n for n, (r, green, b) in roi.getcolors(roi.width * roi.height)
                       if r > 165 and b > 165 and green < 80)
    def state():
        return c("atmosphere.state")
    initial = c("render.state")
    before = purple()
    require(not state()["request_count"], state())
    c("mod.load", id="atmosphere")
    try:
        wait_until(state, lambda s: s["owner"] == "atmosphere" and s["ready"], 10)
        default = c("atmosphere.status")
        require(default["selected"] and default["requested"], default)
        try:
            c("atmosphere.set", on=True, priority=200, color=[1, 0, 1], extinction=0.4,
              clear_distance=0, scale_height=0, sun_scattering=0, max_opacity=1)
            visible = wait_until(purple, lambda n: n > before + 10000)
            c("mod.reload", id="atmosphere")
            winning = wait_until(state, lambda s: s["request_count"] == 2 and s["owner"] == "bridge")
            require(not c("atmosphere.status")["selected"] and winning["ready"], winning)
            still = wait_until(purple, lambda n: n > before + 10000)
            during = c("render.state")
            counter = "ui_passes" if g.build in BUILDS else "stage1"
            require(during[counter] > initial[counter], during)
            if g.build in BUILDS or initial["fog"]["mode"]:
                require(any(during["fog"][k] > initial["fog"][k] for k in ("hardware_calls", "vertex_calls")),
                        during["fog"])
        finally:
            c("atmosphere.set", on=False)
        wait_until(state, lambda s: s["owner"] == "atmosphere" and s["ready"] and s["request_count"] == 1)
        restored = wait_until(purple, lambda n: n <= before + 30)
    finally:
        c("mod.unload", id="atmosphere")
    wait_until(state, lambda s: not s["ready"] and not s["request_count"] and s["owner"] is None)
    off = wait_until(purple, lambda n: n <= before + 30)
    return dict(pixels=[before, visible, still, restored, off], fog=during["fog"],
                **{counter: during[counter] - initial[counter]})


def geometry(g, root, profile):
    """Observe the driven car before, during and after a scoped rule. Verify the actual pixels too."""
    from PIL import Image
    import numpy as np
    c = g.call
    wait_until(lambda: c("render.state"), lambda s: s.get("camera") and s["last_scene_world"])
    car = wait_until(lambda: c("car"), lambda d: not d["body"]["awake"], 15)

    def next_frame(method, **params):
        job = c(method, **params)
        return wait_until(lambda: c(method, id=job["id"], limit=512), lambda r: r["done"])

    # Lab installs can replace the starter taxi. Find its largest exterior
    # material using the survey and world-space bounds of submitted geometry.
    survey = next_frame("geom.survey")
    pattern = None
    for row in sorted(survey["textures"], key=lambda r: -r["faces"]):
        if "OBJ_" not in row["visuals"] or not row["texture"] or row["hidden"]:
            continue
        shape = next_frame("geom.capture", pattern=row["texture"])
        if shape["unreadable"] or not shape["triangles"]:
            continue
        center = [(x + y) / 2 for x, y in zip(*shape["bounds"])]
        span = sorted(abs(x - y) for x, y in zip(*shape["bounds"]))
        if math.dist(center, car["pos"]) < 2 and 3 < span[2] < 6 and 1 < span[1] < 3:
            pattern = row["texture"]
            break
    require(pattern, "no visible car shell")

    def visible(hidden):
        q = next_frame("geom.survey")
        rows = [r for r in q["textures"] if r["texture"].upper() == pattern]
        require(len(rows) == 1 and rows[0]["hidden"] == hidden, rows)
        capture = next_frame("geom.capture", pattern=pattern)
        require(not capture["unreadable"] and capture["groups"] == rows[0]["groups"] and
                capture["triangles"] == rows[0]["faces"] and capture["first"], str(capture)[:300])
        center = [(x + y) / 2 for x, y in zip(*capture["bounds"])]
        require(math.dist(center, car["pos"]) < 2, (center, car["pos"]))
        return capture

    def pixels():
        time.sleep(.2)
        s = g.tool("screenshot", max_width=1920)
        with Image.open(next(x["file"] for x in s if "file" in x)) as image:
            w, h = image.size
            return np.array(image.crop((w // 4, h // 3, 3 * w // 4, 7 * h // 8)).convert("RGB"), dtype=np.float32)

    before = visible(False)
    a = pixels()
    h = c("geom.hide", pattern=pattern, where="all")["handle"]
    try:
        hidden = visible(True)
        b = pixels()
    finally:
        c("geom.show", handle=h)
    after = visible(False)
    d = pixels()
    require(before["triangles"] == hidden["triangles"] == after["triangles"], "geometry changed on restore")
    gone, restored = (float(np.mean(np.abs(a - x))) for x in (b, d))
    require(gone > 1 and restored < .5 * gone, (gone, restored))
    vb = c("vb.check")
    require(vb["buffers"] > 0 and vb["pages"] > 0 and not vb["pages_differ"] and not vb["unread"], vb)
    test = c("vb.selftest")
    require(test["gpu_complete"] and test["offscreen_draws"] == 30 and 0 < test["pixels"] <= 4096, test)
    require(test["game_factory"] and test["ok"] and not test["errors"] and test["renames"] and test["ring_given_back"] and
            {i["pool"] for i in test["native_index_profiles"] if i["observed"]} == {0, 1}, test)
    c("mod.load", id="draw_probe")
    try:
        model = g.player()["frame"]
        result = c("draw_probe.target", model=model)
        require(int(model, 16) == int(result["model"], 16), result)
        state = wait_until(lambda: c("draw_probe.status"),
                           lambda r: any(x["indexed"] and x["vertices"] > 20 for x in r["recent"]))
        require(state["wrapped"] and state["hooked"] and not state["faults"] and not state["last_error"], state)
        sample = next(x for x in state["recent"] if x["indexed"] and x["vertices"] > 20)
        require(math.dist(sample["center"], car["pos"]) < 3, sample)
    finally:
        c("mod.unload", id="draw_probe")
    return dict(pattern=pattern, triangles=after["triangles"], groups=after["groups"], buffers=vb["buffers"], pages=vb["pages"],
                offscreen=test["offscreen_draws"], pixels=test["pixels"],
                model_vertices=sample["vertices"], changed=round(gone, 4), restored=round(restored, 4))


def shaders(g, root, profile):
    """Exercise real material submissions, both caster paths and finite receivers."""
    import numpy as np
    from PIL import Image
    c = g.call
    probe = "sdk_interop_probe"
    car = wait_until(lambda: c("car"), lambda a: not a["body"]["awake"], 15)
    camera = wait_until(lambda: c("render.state"), lambda s: s.get("camera") and s["last_scene_world"])["camera"]
    first = c("shader.state")
    require(not first["shadows"]["wanted"] and not first["rules"], first)

    def shadow():
        return c("shader.state")["shadows"]

    def coverage(by="game"):
        return wait_until(shadow, lambda x: x["drawn"] and x["casters_by"] == by and x["triangles"] > 0)

    def survey(light):
        ticket = c("shader.survey", shadows=light)
        state = wait_until(lambda: c("shader.survey", id=ticket["id"]), lambda s: s["done"])
        require(state["shadows"] == light and state["draws"] > 0 and state["combinations"], state)
        return state

    def pixels():
        s = g.tool("screenshot", max_width=640)
        with Image.open(next(x["file"] for x in s if "file" in x)) as image:
            r, green, b = np.array(image.convert("RGB")).transpose(2, 0, 1)
        return int(((r > 216) & (b > 216) & (green < 38)).sum())

    api = c("sdk.capabilities")
    require({"shader_add", "shader_remove", "shader_constants", "shader_vertex_data", "shader_shadows",
             "shader_shadows_from", "shader_shadows_fit", "shader_shadows_surface"} <= set(api["functions"]), api["missing"])
    main = survey(False)
    before = pixels()
    src = """#include "mml/game.hlsli"
float4 dye : register(c160);
struct Draw { float4 pos : POSITION; float4 hue : TEXCOORD0; };
Draw vs(float3 p : POSITION, float3 n : TEXCOORD5, float4 t : TEXCOORD6, float4 a : TEXCOORD7) {
    Draw o;
    o.pos = mul(mul(mul(float4(p,1),mml_World),mml_View),mml_Proj);
    o.hue = abs(n.zxxy)*0.01+abs(t)*0.01+a;
    return o;
}
float4 ps(Draw i) : COLOR0 {return float4(dye.rgb+i.hue.rgb,1);}"""
    h = c("shader.add", source=src, vs="vs", ps="ps", where=["frame"], kinds=["object"], vertex_data=True)["handle"]
    try:
        require(c("shader.vertex_data", visual="Tommy.base", values=[0, 0, 0, 1])["vertices"] == 1, "attribute")
        require(c("shader.constants", handle=h, reg=160, values=[1, 0, 1, 1])["rules"] == 1, "constant")
        sync = c("shader.mirror", check=100)
        mirror = wait_until(lambda: c("shader.mirror"), lambda s: not s["check_left"])
        require(mirror["checked"] >= 100 and not mirror["mismatch_draws"], (sync, mirror))
        colored = wait_until(pixels, lambda n: n > before + 1000)
        rules = c("shader.state")
        data = rules["vertex_data"]
        require(rules["rules"][0]["draws_last_frame"] and data["draws_last_frame"] and data["levels"] and
                data["attributes"] == 1 and not rules["faults"], rules)
        c("shader.constants", handle=h, reg=160, values=[0, 1, 0, 1])
        wait_until(pixels, lambda n: n <= before + 50)
    finally:
        c("shader.vertex_data", visual="Tommy.base", values=[])
        c("shader.remove", handle=h)
    clean = wait_until(pixels, lambda n: n <= before + 50)
    require(not c("shader.state")["vertex_data"]["attributes"], "leaked vertex data")
    audio = c("view.state")["audio"]
    counts = []
    try:
        for extent in (25, 60, 90):
            c("shader.shadows", on=True, size=1024, extent=extent, source="scene", casters="game")
            sh = coverage()
            require(sh["cut_out"] and sh["size"] == 1024 and not sh.get("game_why"), sh)
            measured = survey(True)
            require(measured["faces"] == shadow()["triangles"] and measured["draws"] == shadow()["casters"], measured)
            counts.append(sh["triangles"])
        require(counts[0] < counts[1] < counts[2], counts)
        c("shader.shadows", on=True, size=1024, extent=60, casters="meshes")
        mesh = coverage("meshes")
        require(mesh["meshes_uploaded"], mesh)
    finally:
        c("shader.shadows", on=True, casters="game", size=1024, extent=60)
        c("shader.shadows", on=False)
    require(c("view.state")["audio"]["aux_skipped"] > audio["aux_skipped"], audio)

    c("mod.load", id=probe)
    try:
        fitted = []
        for mode in ("scene", "band", "surface"):
            require(c(probe + ".shadow", mode=mode, center=car["pos"])["ok"], mode)
            x = coverage()
            fit = x["coverage"]
            require(x["source_owner"] == probe and x["source"] == ("scene" if mode == "scene" else "sun"), x)
            require(fit["fitted"] == (mode != "scene") and fit["receiver_triangles"] == (2 if mode == "surface" else 0), x)
            fitted.append(x["triangles"])
        c("mod.reload", id=probe)
        require(not shadow()["wanted"], "mod shadow request survived reload")
    finally:
        c("mod.unload", id=probe)

    c("mod.load", id="sun_shafts")
    try:
        light = wait_until(lambda: c("sun_shafts.status"), lambda a: a["frames"] >= 5)
        require(light["half"] == [(v + 1) // 2 for v in camera["viewport"]], light)
        require(coverage()["source_owner"] in ("sun_shafts", "default"), shadow())
    finally:
        c("mod.unload", id="sun_shafts")
    end = c("shader.state")
    require(not end["shadows"]["wanted"] and not end["rules"] and end["faults"] == first["faults"], end)
    final = c("render.state")["camera"]
    require(final["viewport"] == camera["viewport"] and math.dist(final["eye"], camera["eye"]) < .1, (camera, final))
    return dict(pixels=[before, colored, clean], draws=main["draws"], normals=data["draws_last_frame"],
                triangles=counts, fitted=fitted, meshes=mesh["triangles"], shafts=light["frames"])


def views(g, root, profile):
    """Submit two eyes, a sky capture and three self-removing views, then compare actual pixels."""
    from PIL import Image
    import numpy as np
    c = g.call

    def pixels():
        s = g.tool("screenshot", max_width=1920)
        with Image.open(next(x["file"] for x in s if "file" in x)) as image:
            return np.array(image.convert("RGB"), dtype=np.float32)

    def removed():
        wait_until(lambda: c("view.state"), lambda s: not s["views"])
        wait_until(lambda: c("gfx.state"), lambda s: not s["views"])

    prior = wait_until(lambda: c("render.state"), lambda s: s.get("camera") and s["last_scene_world"])
    mod = "sdk_interop_probe"
    c("mod.load", id=mod)
    try:
        start = c("view.state")
        require(not start["views"], start)
        c(mod + ".stereo", start=True, exercise=True)
        s = wait_until(lambda: c(mod + ".stereo"), lambda s: min(s["frames"], s["sky_frames"]) >= 5)
        left, right = s["views"]
        distance = math.dist(left["eye"], right["eye"])
        require(abs(distance - .064) < .001 and left["texture"] and right["texture"], s)
        require(.10 < left["projection_x"] < .15 and abs(left["projection_x"] + right["projection_x"]) < .001, s)
        require(not s["errors"] and min(s["visibility"]) >= 3, s)
        for k in ("world", "passes"):
            require(min(s[k][:2]) >= 3 and not s[k][2], s)
        end = c("view.state")
        handles = {left["handle"], right["handle"], s["sky"]}
        require({v["handle"] for v in end["views"]} == handles, end)
        require(all(v["drawn"] >= 5 and not v["faults"] for v in end["views"]), end)
        require({v["handle"] for v in c("gfx.state")["views"]} == handles, end)
        sound = {k: v - start["audio"][k] for k, v in end["audio"].items()}
        require(sound["main_updates"] >= 5 and sound["aux_skipped"] >= s["frames"] * 3, sound)
        c("view.show", handle=s["sky"], rect=[0, 0, 800, 600])
        g.sleep(150)
        sky = pixels()
        c("view.show", handle=s["sky"])
        c("mod.reload", id=mod)
        removed()
    finally:
        c("mod.unload", id=mod)
    c("mod.load", id="rear_mirror")
    try:
        # A lab can have a persisted non-default demo mode. This command is session-only.
        first = c("rear_mirror.mode", mode="mirror")
        mirror = wait_until(lambda: c("rear_mirror.status"), lambda s: s["frames"] >= first["frames"] + 3)
        require(mirror["mode"] == "mirror" and mirror["missing"] == first["missing"], mirror)
        c("rear_mirror.mode", mode="stereo")
        state = wait_until(lambda: c("view.state"), lambda s: len(s["views"]) == 2 and
                           all(v["drawn"] >= 4 for v in s["views"]))
        require(all(v["size"] == [840, 880] and not v["faults"] for v in state["views"]), state)
        both = pixels()
        h, w, _ = both.shape
        # Free Ride can still show its introductory text over the middle of
        # the picture. Sample below it and outside the dashboard.
        y = slice(h*56//100, h*75//100)
        patch = sky[y, w//4:3*w//4]
        require(patch.mean() > 60 and (patch[:, :, 2]-patch[:, :, 0]).mean() > 10, "missing daylight backdrop")
        a, b = [both[y, x-w//6:x+w//6] for x in (w//4, w*3//4)]
        diff = float(np.abs(a-b).mean())
        require(min(a.std(), b.std()) > 10 and diff > 4, (a.std(), b.std(), diff))
        c("rear_mirror.mode", mode="check")
        wait_until(lambda: c("view.state"), lambda s: len(s["views"]) == 1 and s["views"][0]["drawn"] >= 4)
        check = pixels()
        error = float(check[y, w//10:4*w//10].mean())
        require(error < 6 and check[y, w*6//10:w*9//10].mean() > 25, error)
        c("rear_mirror.mode", mode="off")
        removed()
        after = c("render.state")["camera"]
        require(math.dist(after["eye"], prior["camera"]["eye"]) < .3, (after, prior["camera"]))
        return dict(ipd_mm=round(distance * 1000, 2), frames=s["frames"], visibility=s["visibility"],
                    sky_mean=round(float(patch.mean()), 2), audio=sound,
                    difference=round(diff, 2), reprojection_error=round(error, 2))
    finally:
        c("mod.unload", id="rear_mirror")


def graphics(g, root, profile):
    """Require a visible depth-tested wave on two different registrations."""
    from PIL import Image
    c = g.call
    if g.build in BUILDS:
        free_ride(g, profile)
    raster = wait_until(lambda: c("render.state"), lambda s: s.get("camera") and s["last_scene_world"])
    require(raster["direct3d9"], raster)
    if g.build in BUILDS:
        require(c("engine.state")["graphics"], raster)
    def cyan():
        shot = g.tool("screenshot", max_width=640)
        with Image.open(next(x["file"] for x in shot if "file" in x)) as image:
            w, h = image.size
            roi = image.crop((0, h//3, w, h*9//10)).convert("RGB")
            return sum(n for n, (r, green, b) in roi.getcolors(roi.width * roi.height)
                       if b - r > 90 and green - r > 65 and b > 185)
    def passes():
        return [p for p in c("gfx.state")["passes"] if p["mod"] == "depth_pulse"]
    require(not passes(), "depth_pulse already loaded")
    before = cyan()
    initial = c("gfx.state")
    seen, handles = [], []
    c("mod.load", id="depth_pulse")
    try:
        for i in range(2):
            if i:
                c("mod.reload", id="depth_pulse")
            owned = passes()
            require(len(owned) == 1, owned)
            handles.append(owned[0]["handle"])
            state = wait_until(lambda: c("gfx.state"),
                               lambda a: a["frames"] >= initial["frames"] + 3 or a["state"].startswith("off"), 10)
            require(state["state"] == "on" and state["following_state"], state)
            require(state["size"] == raster["camera"]["viewport"], (state["size"], raster["camera"]))
            require(c("depth_pulse.now")["started"], "wave has no player")
            pulse = wait_until(lambda: c("depth_pulse.status"), lambda p: p["radius"] > 4 and p["frames"] > 1)
            require(pulse["generation"] == state["generation"], (pulse, state["generation"]))
            seen.append(wait_until(cyan, lambda n: n > before + 100))
            initial = state
    finally:
        c("mod.unload", id="depth_pulse")
    require(not passes() and handles[0] != handles[1], handles)
    clear = wait_until(cyan, lambda n: n <= before + 30)
    if g.build in BUILDS:
        require(c("render.state")["state_capture_failures"] == raster["state_capture_failures"], raster)
    return dict(pixels=[before, *seen, clear], adapter=state["adapter"], size=state["size"],
                frames=state["frames"], handles=handles, lost_depth=state["not_our_depth"], atmosphere=fog_test(g), ui=ui_test(g),
                skin=skin_test(g), motion=motion_test(g))


def free_upscaler_key(hotkeys):
    """Do not switch unrelated mods or persist a second mod's hotkey."""
    used = {h["combo"].strip().upper() for h in hotkeys}
    for i in range(12, 0, -1):
        if f"F{i}" not in used:
            return f"F{i}"
    raise RuntimeError("no free function key for the Upscaler switch")


def restore_upscaler(c, mod, keys, previous, loaded):
    """An unload timeout must never skip restoring the per-game settings."""
    try:
        if loaded:
            c("mod.unload", id=mod, timeout_ms=45000)
    finally:
        errors = []
        for key in keys:
            try:
                c("config.set", mod=mod, key=key, value=previous.get(key), timeout_ms=45000)
            except ToolError as error:
                errors.append((key, str(error)))
        actual = c("config.get", mod=mod, timeout_ms=45000)["changes"]
        require(not errors and actual == previous, (errors, actual, previous))


def upscaler(g, root, profile):
    """Optional real GPU test. Requires --local-upscaler, DXVK and NVIDIA SR support."""
    if g.build in BUILDS:
        free_ride(g, profile)
    c = g.call
    mod = "antialiasing"
    initial = c("gfx.state")
    require(not initial["upscale"]["mod"] and not initial["jitter"]["mod"], initial["upscale"])
    prev = c("config.get", mod=mod)["changes"]
    key_name = free_upscaler_key(c("input.state")["hotkeys"])
    settings = dict(method=1, quality=2, fsr_version=0, switch_key=key_name, nr=False, frame_gen=0)
    def switch(method):
        keys = c("input.state")["hotkeys"]
        require([h["mod"] for h in keys if h["combo"].strip().upper() == key_name] == [mod], keys)
        g.tool("input", steps=[{"key": key_name, "ms": 95}])
        wait_until(lambda: c(mod + ".state"), lambda s: s["method"] == method)
    def sample(provider, name, minimum=12):
        is_fsr = provider == "fsr"
        def ready(s):
            if is_fsr:
                return s["state"] == "active" and s["frames"] >= minimum and s["preset"] == 2
            return s["sr"]["available"] and s["upscale"] == name and s["drawn"] >= minimum
        # The very first shared texture import on a cold DXVK device can
        # exceed an ordinary bridge call. Keep the 50 second overall bound.
        state = wait_until(lambda: c(mod + "." + provider + "_state", timeout_ms=45000), ready, 50)
        selection = wait_until(lambda: c(mod + ".state"),
                               lambda s: s["ready"] and s["trial"] == "off" and not s["occupied"])
        require(selection["method"] == provider and selection["requested"] == provider, selection)
        rendered = state["render"]
        display = state["display" if is_fsr else "frame"]
        if name == "DLAA":
            require(rendered == display, state)
        else:
            require(all(abs(a-b*2/3) <= 1 for a, b in zip(rendered, display)), state)
        if not is_fsr:
            require(not state["bridge_off"] and not state["fg"]["frame_gen"] and not state["nr_on"], state)
        gfx = wait_until(lambda: c("gfx.state"), lambda s: s["upscale"]["drawn"] == rendered)
        require(gfx["state"] == "on" and gfx["upscale"]["mod"] == gfx["jitter"]["mod"] == mod, gfx)
        observed = world_lines(g)
        frames = "frames" if is_fsr else "drawn"
        tail = wait_until(lambda: c(mod + "." + provider + "_state"), lambda s: s[frames] > state[frames] + 8)
        ack = {}
        if is_fsr:
            ack = {key: tail[key] for key in ("ack_budget_ms", "ack_max_us", "submit_max_us",
                                             "ack_over_5ms", "ack_timeouts")}
            require(5 <= ack["ack_budget_ms"] <= 33 and ack["submit_max_us"] > 0, ack)
        return dict(provider=provider, mode=name, render=rendered, display=display, ack=ack,
                    version=tail.get("provider"), requested_version=tail.get("fsr_version"),
                    frames=tail[frames], missed=tail["missed" if is_fsr else "late"],
                    stretched=c("gfx.state")["upscale"]["frames_stretched"], mark=observed)
    loaded = False
    try:
        for key, value in settings.items():
            c("config.set", mod=mod, key=key, value=value)
        c("mod.load", id=mod)
        loaded = True
        first = sample("fsr", "Quality")
        require(first["stretched"] == initial["upscale"]["frames_stretched"], first)
        switch("dlss")
        quality = sample("dlss", "Quality")
        c("config.set", mod=mod, key="quality", value=1)
        native = sample("dlss", "DLAA", quality["frames"] + 12)
        c("config.set", mod=mod, key="quality", value=2)
        # Enumerations differ between drivers. Ask for the major actually
        # seen on this GPU and check both the selection and rendered output.
        require(first["version"] and first["requested_version"] == 0, first)
        major = int(first["version"].split(".", 1)[0])
        require(major in (3, 4), first)
        c("config.set", mod=mod, key="fsr_version", value=major)
        switch("fsr")
        again = sample("fsr", "Quality", first["frames"] + 12)
        require(again["requested_version"] == major and again["version"].startswith(f"{major}."), again)
        c("config.set", mod=mod, key="fsr_version", value=0)
        c("mod.reload", id=mod)
        reloaded = sample("fsr", "Quality")
        require(reloaded["requested_version"] == 0, reloaded)
        c("config.set", mod=mod, key="method", value=0)
        end = wait_until(lambda: c("gfx.state"), lambda s: not s["upscale"]["mod"] and
                         not s["jitter"]["mod"] and s["jitter"]["now"] == [0, 0] and
                         s["upscale"]["drawn"] == first["display"])
        require(not end["show"]["mod"] and not end["motion"]["asked_by"], end)
        return dict(switches=[first, quality, native, again, reloaded], released=True, key=key_name)
    finally:
        restore_upscaler(c, mod, settings, prev, loaded)


def wire_test(g, probe):
    c = g.call
    before = c("render.state")["wireframe"]
    require(c(probe + ".wire", enabled=True)["ok"], "wireframe")
    def check():
        return c("render.state")["wireframe"]
    active = wait_until(check, lambda f: f["ready"] and f["draws"] > before["draws"])
    require(active["owners"] == before["owners"]+1, active)
    require(c(probe + ".wire", enabled=False)["ok"], "wireframe disabled")
    after = wait_until(check, lambda f: f["owners"] == before["owners"])
    if not before["owners"]:
        g.sleep(150)
        later = check()
        require(not later["ready"] and later["draws"] == after["draws"], later)
    return after["draws"] - before["draws"]


def tools(g, root, profile):
    import test_devtools
    import test_world
    if profile is not None:
        free_ride(g, profile)
    c = g.call
    before = c("camera.game")
    require(before["mode"] in before["modes_now"] and before["mode_name"] and
            int(before["car"], 16) == int(g.player()["vehicle"]["actor"], 16), before)
    modes = []
    try:
        for mode in before["modes_now"]:
            changed = c("camera.game", mode=mode)
            require(changed["mode"] == mode and changed["mode_name"], changed)
            modes.append(changed["mode_name"])
    finally:
        c("camera.game", mode=before["mode"])
    original = c("camera.game")
    try:
        held = c("camera.game", fov=1.12)
        require(abs(held["fov"] - 1.12) < .001 and held["fov_held_by"] == "the bridge", held)
    finally:
        released = c("camera.game", fov=None)
    require(released["fov_held_by"] == "none" and abs(released["fov"] - original["fov"]) < .001,
            (original, released))
    for check in (test_world.test_camera_follows_car, test_world.test_camera_turned, test_devtools.test_diagnostics):
        g.case = check.__name__
        try:
            check(g)
            require(not g.fails, g.fails)
        finally:
            g.cleanup()
    return dict(modes=modes, fov=released["fov"], passed=g.passes)


def transport(g, root, profile):
    if g.build in BUILDS:
        free_ride(g, profile)
    c = g.call
    probe = "sdk_interop_probe"
    c("mod.load", id=probe)
    def sizes():
        c(probe + ".sizes", reset=True)
        return wait_until(lambda: c(probe + ".sizes"), lambda d: d["count"] >= 3)
    try:
        wires = wire_test(g, probe)
        regular = sizes()
        require(abs(regular["drawn"] - regular["restored"]) < .001 and regular["restored"] > .01, regular)
        c("actor.scale", actor="player", scale=[1, 1.5, 1], pivot="bottom")
        try:
            test = sizes()
            require(abs(test["drawn"] / test["restored"] - 1.5) < .001 and
                    abs(test["restored"] - regular["restored"]) < .001, test)
        finally:
            c("actor.scale", actor="player", clear=True)
        restored = sizes()
        require(abs(restored["drawn"] - regular["restored"]) < .001, restored)
        c("mod.load", id="bounce")
        try:
            active = wait_until(lambda: c("actors.scaled"), lambda d: d["count"] and d["drawn_last_frame"])
            require(active["faults"] == 0 and all(r["by"] == "bounce" for r in active["scaled"]), active)
        finally:
            c("mod.unload", id="bounce")
        require(c("actors.scaled")["count"] == 0, "orphan scale")
        def trains():
            return [r for r in c("world.near", type=8, radius=3000)["actors"]
                    if r["name"].lower().startswith("metro")]
        train = wait_until(trains, bool, 12)[0]["actor"]
        def carriage(op="", number=1):
            return c(probe + ".train", railway=train, carriage=number, operation=op)
        require(not carriage(number=777)["valid"], "missing wagon")
        car = carriage()
        require(car["valid"] and car["frame"] and car["nearest"] == 1 and car["floor"] and
                car["normal"][1] > .8 and math.isfinite(car["speed"]) and car["drive"] == car["speed"] and
                math.isfinite(car["target"]) and not car["riding"], car)
        require(g.on_foot(), "leave the starting taxi before boarding")
        passenger = carriage("board")
        try:
            require(passenger["changed"] and passenger["riding"] == int(train,16) and
                    passenger["carriage"] == 1, passenger)
            require(carriage()["riding"] == int(train,16), "passenger not retained")
        finally:
            exit_car = carriage("leave")
        require(exit_car["changed"] and not exit_car["riding"], exit_car)
        return dict(wire=wires, draw=test["drawn"], restored=test["restored"], scaled=active["count"],
                    carriage=passenger["carriage"], floor=car["floor"][1], speed=car["speed"])
    finally:
        c("mod.unload", id=probe)


def walkers(g, root, profile):
    if g.build in BUILDS:
        free_ride(g, profile)
    c = g.call
    listed = c("pedestrians.list", all=True)["pedestrians"]
    ids = {int(p["element"], 16) for p in listed}
    require(len(ids) == len(listed) and 0 not in ids, listed[:2])
    if g.build.endswith("64"):
        require(any(i > 0xffffffff for i in ids), "truncated walker pointers")
    rows = wait_until(lambda: c("pedestrians.list")["pedestrians"],
                      lambda arr: any(p["alive"] for p in arr), 10)
    origin = g.pos("player")
    p = min((w for w in rows if w["alive"]), key=lambda w: math.dist(w["pos"], origin))
    require(p["spawned"] and p["health"] > 0 and int(p["model"], 16), p)
    target = p["element"]
    try:
        c("human.hit", pedestrian="0x1", damage=1)
    except ToolError:
        pass
    else:
        raise AssertionError("accepted stale walker")
    seq = g.latest()
    c("hits.take", pedestrian=target, ms=60000)
    hit = dict(pedestrian=target, type=0, damage=200, dir=[0, 0, 1], part=2)
    try:
        first = c("human.hit", **hit)
        require(first["pedestrian"] and first["alive"], first)
        require(c("hits.state")["bridge_takes"][0]["taken"] == 1, first)
    finally:
        c("hits.take", clear=True)
    last = c("human.hit", **hit)
    require(last["was_alive"] and not last["alive"], last)
    events = [e["data"] for e in c("events.since", seq=seq, types="PEDESTRIAN_HIT")["events"]
              if int(e["data"]["actor"], 16) == int(target, 16)]
    require(len(events) == 2 and events[0]["taken"] and events[1]["killed"], events)
    require(all(int(e["model"], 16) == int(p["model"], 16) and e["part"] == 2 and
                e["dir"] == [0, 0, 1] and e["damage"] == 200 for e in events), events)
    return dict(slots=len(listed), active=len(rows), hits=len(events), hp=p["health"])


def scene(g, root, profile):
    from test_indicators import indicators
    free_ride(g, profile)
    draw = world_lines(g)
    picture = indicators(g)
    c = g.call
    player = g.player()
    models, frames = {}, []
    for actor in ("player", "car"):
        model = c("model.file", actor=actor)
        frames.append(model["frame"])
        require(c("frame.watch", frame=frames[-1])["refs"] > 0, model)
        doc = c("model.info", file=model["file"])
        require(doc["nodes"] and doc["materials"], model)
        models[actor] = [model["4ds"], len(doc["nodes"]), len(doc["materials"]),
                         hashlib.sha256(json.dumps(doc, sort_keys=True).encode()).hexdigest()]
    audio = audio_test(g, frames[1])
    props = prop_test(g)
    collision = collision_test(g, player)
    geometry = geometry_test(g)
    since = g.latest()
    zone = c("zone.add", radius=.7)["id"]
    vehicles = c("zone.add", on="player", who="cars", radius=6)["id"]
    require(g.wait("ZONE_ENTERED", filter={"id": zone, "actor": player["actor"]}, since=since, timeout=3),
            "player did not enter the zone")
    require(g.wait("ZONE_ENTERED", filter={"id": vehicles, "actor": player["vehicle"]["actor"]}, since=since, timeout=3),
            "car did not enter the zone")
    g.tool("input", steps=[{"key": "Esc", "ms": 90}])
    require(g.wait("GAME_PAUSED", since=since, timeout=4), "pause")
    timer = c("timer.add", ms=250, repeat=True)["id"]
    g.sleep(350)
    clock = next(i for i in c("interact.list")["items"] if i["id"] == timer)
    require(clock["left"] == 250 and not clock["fired"], clock)
    g.tool("input", steps=[{"key": "Esc", "ms": 90}])
    require(g.wait("GAME_RESUMED", since=since, timeout=4), "resume")
    require(g.wait("TIMER", filter={"id": timer}, since=since, timeout=4), "timer")
    c("interact.remove", id=timer)
    g.on_foot()
    require(g.wait("ZONE_LEFT", filter={"id": zone, "actor": player["actor"]}, since=since, timeout=5),
            "player did not leave the zone")
    for item in (vehicles, zone):
        c("interact.remove", id=item)
    return dict(draw=draw, picture=picture, models=models, props=props, audio=audio, geometry=geometry, collision=collision, lights=light_test(g), on_foot=True, paused_ms=clock["left"],
                releases=release_test(g, frames))


def restore(g, root, profile):
    free_ride(g, profile)
    state = g.call("save.state")
    slot = state["slot"]
    require(state["profile"] == profile and slot != 599 and state["hooked"], state)
    save = root / "savegame" / f"mafia{profile:03d}.{slot:03d}"
    protected = (save, save.with_suffix(save.suffix + ".mml"),
                 save.with_suffix(".599"), save.with_suffix(".599.mml"))
    require(save.is_file() and all(not p.exists() for p in protected[2:]), protected)

    def contents(paths):
        return {p: p.read_bytes() if p.exists() else None for p in paths}

    original = contents(protected)
    key = "port-test-" + uuid.uuid4().hex[:12]
    points = root / "mml" / "restore"
    require(not list(points.glob(key + ".*")), key)
    money = g.call("state.money")["money"]
    g.call("state.money", set=317)
    g.call("save.put", key=key, value=g.build)
    seq = g.latest()
    saved = g.tool("restore", save=key)
    files = contents(points.glob(key + ".*"))
    require(len(files) == 3 and saved["mods_state"], saved)
    g.call("state.money", set=900)
    g.call("save.put", key=key, value="wrong")
    loaded = g.tool("restore", load=key)
    require(loaded["loaded"]["name"] == key, loaded)
    value = g.call("save.get", key=key)["value"]
    require(value == g.build, value)
    restored = g.call("state.money")
    require(restored["money"] == 317, restored)
    require(g.call("save.state")["slot"] == slot, slot)
    events = g.call("events.since", seq=seq, limit=500)["events"]
    for typ in ("GAME_SAVING", "GAME_LOADED"):
        require(any(e["type"] == typ and e["data"]["slot"] == 599 for e in events), typ)
    require(any(e["type"] == "RESTORE_LOADED" and e["data"]["name"] == key for e in events), key)
    require(contents(protected) == original, "save folder changed")
    require(contents(files) == files, "point files changed")
    g.tool("restore", delete=key)
    require(not list(points.glob(key + ".*")), key)
    g.call("save.put", key=key, value="")
    g.call("state.money", set=money)
    return dict(slot=slot, size=saved["bytes"], name=saved["mission"], saved=True)


def close_checked(g, root, pid):
    """Allow an in-flight preload to unwind. A forced exit invalidates the run."""
    status = g.tool("game_status")
    lab = next(r for r in status["labs"] if r["game"] == g.target)
    require(lab["running"] and lab["pid"] == pid and Path(lab["dir"]).resolve() == root,
            ("expected the test process at shutdown", pid, lab))
    result = g.tool("game_close", wait_s=45)
    require(result == f"pid {pid} closed", ("unclean game exit", result))


def one(build, test, profile, params, *, target=None):
    g = Game(build, profile, target=target)
    pid = None
    try:
        s = g.tool("game_status")
        lab = next(r for r in s["labs"] if r["game"] == g.target)
        root = Path(lab["dir"]).resolve(strict=True)
        require(not s["running"] and not lab["running"] and Path(s["game_dir"]).resolve() == root, lab)
        launched = g.tool("game_launch", profile=profile, background=True, wait_s=65,
                          fullscreen=False if build.endswith("64") else None, **params)
        pid = launched["started"]
        ping = g.call("ping")
        require(ping["pid"] == pid and ping["build"] == build, ping)
        require(Path(ping["game_dir"]).resolve() == root and not launched["in_front"], launched)
        result = test(g, root, profile)
        require(not g.call("events.since", seq=0, types="MOD_FAULTED")["events"], build)
        return dict(build=build, pid=pid, **result)
    finally:
        try:
            if pid:
                close_checked(g, root, pid)
        finally:
            g.close()


def pair(pool, test, profile, **params):
    jobs = [pool.submit(one, b, test, profile, params) for b in BUILDS]
    a, b = [f.result() for f in jobs]
    print(json.dumps({test.__name__: [a, b]}), flush=True)
    if test == geometry:
        require(all(a[k] == b[k] for k in ("triangles", "groups")), "different car draw groups")
    elif test == progress:
        require(all(a[k] == b[k] for k in a if k not in ("build", "pid")), "different profiles")
    elif test == checkpoint:
        require(a["mission"] == b["mission"] and a["slot"] == b["slot"], "different missions")
        require(a["alive"] and b["alive"] and abs(a["health"] - b["health"]) < .01, "health")
        require(a["inventory"] == b["inventory"], "inventory")
        require(a["garage"] == b["garage"] and a["steal_cars"] == b["steal_cars"], "garage")
        require(math.dist(a["pos"], b["pos"]) < .05, "position")
        require(a["people"] and b["people"], "empty actor list")
    elif test == effects:
        require(all(a[k] == b[k] for k in ("records", "count", "emitter")), "different particle definitions")
    elif test == drive:
        require(all(a[k] == b[k] for k in ("model", "wheels", "mass")), "different car data")
    elif test == scene:
        require(all(a["audio"][k] == b["audio"][k] for k in ("ui", "voice")), "different sound durations")
        require(a["props"] == b["props"], "different object bindings")
        require(a["models"] == b["models"], "model metadata differs")
        require(a["lights"] == b["lights"], "sun or ambient light differs")
        x, y = a["collision"], b["collision"]
        require(all(x[k] == y[k] for k in ("kinds", "digest", "material", "river", "table", "taxi")),
                "different collision grids or materials")
        require(math.dist(x["roof"], y["roof"]) < .05, "different roof contacts")
        x, y = a["geometry"], b["geometry"]
        require(all(x[k] == y[k] for k in ("pieces", "vertices", "triangles")), "different car geometry")
        require(math.dist(x["bounds"], y["bounds"]) < .05, "different taxi bounds")
    elif test == menu:
        require(a["picker"] and b["picker"], "empty picker")
    elif test == restore:
        require(a["slot"] == b["slot"] and a["name"] == b["name"], "different restores")


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--profile", default=4, type=int)
    parser.add_argument("--save", action="append", help="repeat for stationary checkpoints")
    parser.add_argument("--case", action="append", choices=("menu", "panels", "progress", "overlay", "items", "animations", "recovery", "load", "restore", "scene", "drive", "effects", "bodies", "drops", "seats", "entry", "corpse", "support", "dogs", "riders", "bullets", "drivers", "scripts", "actors", "orders", "actions", "walkers", "transport", "tools", "geometry", "views", "shaders", "graphics", "upscaler"))
    opt = parser.parse_args()
    tests = opt.case or ["menu", "panels", "progress", "overlay", "items", "animations", "recovery", "load", "restore", "scene", "drive", "effects", "bodies", "drops", "seats", "entry", "corpse", "support", "dogs", "riders", "bullets", "scripts", "actors", "orders", "actions", "walkers", "transport", "tools", "geometry", "views", "shaders", "graphics"]
    with ThreadPoolExecutor(max_workers=2) as pool:
        if "menu" in tests:
            pair(pool, menu, opt.profile, go="menu")
        if "recovery" in tests:
            pair(pool, recovery, opt.profile, go="freeride", kind="city-small", traffic=0, pedestrians=1, police=0)
        if "animations" in tests:
            pair(pool, animations, opt.profile, go="freeride", kind="city-small", traffic=0, pedestrians=1, police=0)
        if "items" in tests:
            pair(pool, custom_item, opt.profile, go="freeride", kind="city-small", police=0)
        if "overlay" in tests:
            pair(pool, lap_overlay, opt.profile, go="freeride", kind="city", place="Hoboken",
                 traffic=0, pedestrians=0, police=0)
        if "progress" in tests:
            pair(pool, progress, opt.profile, go="menu")
            pair(pool, statistics, opt.profile, go="freeride", kind="city-small", police=0)
        if "panels" in tests:
            pair(pool, panels, opt.profile, go="menu")
        if "load" in tests:
            for save in opt.save or ("375", "155", "Old Prison"):
                pair(pool, checkpoint, opt.profile, go="load", save=int(save) if save.isdigit() else save)
        if "scripts" in tests:
            pair(pool, programs, opt.profile, go="freeride", kind="city", place="Hoboken", police=0)
        if "actors" in tests:
            pair(pool, local_roads, opt.profile, go="freeride", kind="city-small", police=0)
            pair(pool, actors, opt.profile, go="freeride", kind="city", place="Hoboken", police=0)
        if "orders" in tests:
            pair(pool, orders, opt.profile, go="freeride", kind="city-small", traffic=0, pedestrians=0, police=0)
        if "actions" in tests:
            pair(pool, actions, opt.profile, go="freeride", kind="city-small", traffic=0, pedestrians=0, police=0)
        if "walkers" in tests:
            pair(pool, walkers, opt.profile, go="freeride", kind="city-small", traffic=0, pedestrians=1, police=0)
        if "upscaler" in tests:
            pair(pool, upscaler, opt.profile, go="freeride", kind="city-small", traffic=0, pedestrians=0, police=0)
        if "geometry" in tests:
            pair(pool, geometry, opt.profile, go="freeride", kind="city-small", traffic=0, pedestrians=0, police=0)
        if "shaders" in tests:
            pair(pool, shaders, opt.profile, go="freeride", kind="city-small", traffic=0, pedestrians=0, police=0)
        if "views" in tests:
            pair(pool, views, opt.profile, go="freeride", kind="city-small", traffic=0, pedestrians=0, police=0)
        if "graphics" in tests:
            pair(pool, graphics, opt.profile, go="freeride", kind="city-small", traffic=0, pedestrians=0, police=0)
        if "tools" in tests:
            pair(pool, tools, opt.profile, go="freeride", kind="city-small", traffic=0, pedestrians=0, police=0)
        if "transport" in tests:
            pair(pool, transport, opt.profile, go="freeride", kind="city", place="Hoboken", traffic=0,
                 pedestrians=1, police=0)
        if "scene" in tests:
            pair(pool, scene, opt.profile, go="freeride", kind="city", place="Hoboken", police=0)
        if "drivers" in tests:
            pair(pool, drivers, opt.profile, go="freeride", kind="city", place="Hoboken",
                 traffic=1, pedestrians=0, police=0)
        if "bullets" in tests:
            pair(pool, bullets, opt.profile, go="freeride", kind="city", place="Hoboken",
                 traffic=0, pedestrians=0, police=0)
        if "riders" in tests:
            pair(pool, riders, opt.profile, go="freeride", kind="city", place="Hoboken",
                 traffic=0, pedestrians=0, police=0)
        if "dogs" in tests:
            pair(pool, dogs, opt.profile, go="load", save=465)
        if "support" in tests:
            pair(pool, support, opt.profile, go="freeride", kind="city", place="Hoboken",
                 traffic=0, pedestrians=0, police=0)
        if "corpse" in tests:
            pair(pool, corpse, opt.profile, go="freeride", kind="city", place="Hoboken",
                 traffic=0, pedestrians=0, police=0)
        if "entry" in tests:
            pair(pool, entry, opt.profile, go="freeride", kind="city", place="Hoboken",
                 traffic=0, pedestrians=0, police=0)
        if "seats" in tests:
            pair(pool, seats, opt.profile, go="freeride", kind="city", place="Hoboken",
                 traffic=0, pedestrians=0, police=0)
        if "drops" in tests:
            pair(pool, drops, opt.profile, go="freeride", kind="city", place="Hoboken",
                 traffic=0, pedestrians=0, police=0)
        if "bodies" in tests:
            pair(pool, bodies, opt.profile, go="freeride", kind="city", place="Hoboken",
                 traffic=0, pedestrians=0, police=0)
        if "effects" in tests:
            pair(pool, effects, opt.profile, go="freeride", kind="city", place="Hoboken",
                 traffic=0, pedestrians=0, police=0)
        if "drive" in tests:
            pair(pool, drive, opt.profile, go="freeride", kind="city", place="Hoboken", traffic=0, pedestrians=0, police=0)
        if "restore" in tests:
            pair(pool, restore, opt.profile, go="freeride", kind="city", place="Hoboken", police=0)


if __name__ == "__main__":
    main()
