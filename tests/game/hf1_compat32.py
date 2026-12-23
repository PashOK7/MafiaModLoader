"""Compare native and unmodified retail mods in the registered Hf1 lab.

Run --native on the reference host and after each change. --win32 temporarily
stages three unmodified modules from the x86 build and restores the verified
native files after shutdown. The normal packaging checks apply in both directions.
"""
import argparse
from contextlib import contextmanager, nullcontext
import hashlib
import json
import math
from pathlib import Path
import statistics
import sys
import time

import hf1_scenes as s

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import engine_lab as lab
import gen_compat32
import gen_sdk_members

require = s.ep.require
MODS = ("hello_c", "hello_rust", "tally")
PROBE = "sdk_interop_probe"
EFFECTS = ("storm", "wind", "exhaust_fx")


@contextmanager
def retail_mods(effects=False, optics=False, target=lab.X64):
    folder = lab.destination(lab.config(), lab.X64, target)
    original = lab.payload(lab.X64)
    current = (folder / lab.MARKER).read_bytes()
    marker = json.loads(current)
    executable = marker.get("discovery", {}).get("modules", {}).get("game")
    # The lab may also carry optional providers. Keep all their hashes.
    before, changes = {}, {}
    for mod in (("sniper_lens",) if optics else EFFECTS if effects else (*MODS, PROBE)):
        for name in ("mod.json", mod + ".dll"):
            key = "mml/mods/" + mod + "/" + name
            if mod == PROBE:
                data = ((ROOT / "build/ports-Win32/out/Release" / key).read_bytes() if name.endswith(".dll")
                        else (ROOT / "tests/mods" / mod / name).read_bytes())
            else:
                data = (ROOT / "build/x86/out" / key).read_bytes()
            if name.endswith(".dll"):
                require(b"mml_mod_load" in lab.pe(data, lab.X86, name), name)
            else:
                require(json.loads(data)["id"] == mod and not json.loads(data)["enabled"], mod)
            before[key] = (folder / key).read_bytes()
            require(before[key] == original[key] and marker["payload"][key] == lab.sha(before[key]), key)
            changes[key] = data
    require(all((folder / k).read_bytes() == v for k, v in original.items() if k != lab.MARKER),
            "stage the checked x64 release first")
    test = original | changes
    test[lab.MARKER] = lab.manifest(json.loads(original[lab.MARKER]) |
                                    {"payload": {k: lab.sha(v) for k, v in test.items() if k != lab.MARKER}})
    lab.stage(folder, test, lab.X64, executable)
    try:
        yield
    finally:
        lab.stage(folder, original, lab.X64, executable)
        require(current == (folder / lab.MARKER).read_bytes() and
                all((folder / k).read_bytes() == data for k, data in before.items()), "restore failed")


def optics(g, root, profile):
    """Use the native Mosin and keep camera mode 5 through owner changes."""
    s.ep.free_ride(g, profile)
    c = g.call
    require(g.on_foot(), "exit taxi")
    g.sleep(1000)
    # Free ride starts with both long weapon slots occupied.
    c("human.take", actor="player", item=10)
    c("world.give", actor="player", item=14, loaded=5, reserve=15)
    require(any(x["id"] == 14 for x in c("human.items")["items"]), c("human.items"))
    g.sleep(400)
    row = c("mod.load", id="sniper_lens")
    require(row["loaded"], row)

    def verify():
        state = s.ep.wait_until(lambda: c("sniper_lens.status"),
                                lambda x: x["draws"] >= 4 and x["reticle_draws"] > 1)
        require(state["enabled"] and state["scoped"] and state["hr"] == "0x00000000" and
                state["stage"] == "drawn" and min(state["size"]) > 0 and state["radius"] > 0, state)
        require(0 <= state["draws"] - state["baked_skipped"] <= 1 and
                state["reticle_draws"] == state["baked_skipped"] and
                all(state[n] for n in ("glass_draws", "reflection_draws", "fringe_draws")), state)
        return state

    try:
        g.tool("input", steps=[dict(action="Sniper Mode", ms=90), dict(wait_ms=300)])
        require(c("camera.game")["mode"] == 5, (c("camera.game"), c("human.items")))
        first = verify()
        c("mod.reload", id="sniper_lens")
        second = verify()
    finally:
        c("mod.unload", id="sniper_lens")
    require(c("camera.game")["mode"] == 5, "unload changed the player's camera")
    return dict(runtime=row.get("runtime", "native"), draws=first["draws"], lens=first["baked_skipped"],
                reticle=first["reticle_draws"], after_reload=second["draws"], size=first["size"])


def feedback(g, root, profile):
    s.ep.free_ride(g, profile)
    c = g.call
    row = c("mod.load", id=PROBE)

    def state(**kw):
        v = c(PROBE + ".telemetry", **kw)
        require(v["ffb"] and v["rejects"] and v["bounds"] and not v["active"] & ~v["created"], v)
        require(v["created"] <= 31 and v["effects"] < 2048 and len(v["bindings"]) == 2, v)
        return v

    try:
        initial = state(device=0)
        require(initial["has_car"] and initial["driver"] and not initial["muted"], initial)
        require(not state(device=2**31 - 1)["device"], "unknown device accepted")
        for _ in range(2):
            held = state(mute=True)
            require(held["owned"] and held["muted"] and not held["active"], held)
        require(not state(mute=False)["muted"], "explicit release")
        require(state(mute=True)["owned"], "could not reacquire after release")
        c("mod.reload", id=PROBE)
        require(not state()["muted"], "mute leaked across reload")
        require(g.on_foot(), "exit taxi")
        on_foot = state()
        require(not on_foot["has_car"] and not on_foot["driver"], on_foot)
    finally:
        c("mod.unload", id=PROBE)
    return dict(runtime=row.get("runtime", "native"), devices=int(initial["device"]),
                bindings=initial["bindings"], enabled=initial["vehicle_enabled"], effects=initial["created"],
                direct=initial["direct"], blocked=held["blocked"], driver=[initial["driver"], on_foot["driver"]])


def city(g, root, profile):
    s.ep.free_ride(g, profile)
    c = g.call
    row = c("mod.load", id=PROBE)

    def state(**kw):
        return c(PROBE + ".city", **kw)

    try:
        g.sleep(500)
        before = state()
        require(not before["owners"] and 0 < before["active"] < before["blocks"], before)
        initial = state(radius=620)
        require(initial["rc"] and initial["requested"], initial)
        camera = s.ep.wait_until(state, lambda v: v["ready"])
        require(camera["required"] > before["active"] and camera["available"] == camera["required"], camera)
        require(not state(radius=10001)["rc"] and not state(radius=.05)["rc"], "radius limits")
        lo = [a + 4 for a in camera["lo"]]
        hi = [b - 8 for b in camera["hi"]]
        require(not state(lo=hi, hi=lo)["rc"], "inverted bounds")
        require(state(lo=lo, hi=hi)["rc"], "owner box")
        box = s.ep.wait_until(state, lambda v: v["ready"])
        require(math.dist(box["lo"], lo) < .02 and math.dist(box["hi"], hi) < .02 and
                0 < box["required"] <= camera["required"], box)
        require(not state(release=True)["requested"], "release")
        s.ep.wait_until(state, lambda v: v["active"] < camera["active"])
        x, y, z = g.pos("player")
        eye = [x+32, y+48, z-27]
        c("camera.set", eye=eye, at=[x, y+.6, z], ms=3500)
        try:
            require(state(radius=40)["rc"], "camera-relative")
            moved = s.ep.wait_until(state, lambda v: v["ready"] and math.dist(
                [(a+b)*.5 for a,b in zip(v["lo"], v["hi"])], eye) < .2)
            require(moved["owners"] == 1 and moved["available"] == moved["required"], moved)
        finally:
            c("camera.release")
        c("mod.reload", id=PROBE)
        require(not state()["owners"], "leaked across reload")
    finally:
        c("mod.unload", id=PROBE)
    return dict(runtime=row.get("runtime", "native"), blocks=before["blocks"],
                active=before["active"], camera=camera["required"], fixed=box["required"], moved=moved["required"])


def textures(g, root, profile):
    s.ep.free_ride(g, profile)
    c = g.call
    row = c("mod.load", id=PROBE)

    def state(**kw):
        return c(PROBE + ".textures", **kw)

    try:
        g.sleep(400)
        before = state()
        require(not before["active"] and before["features"] & 3 == 3, before)
        require(not state(prefetch=0, radius=-1)["rc"] and not state(audit=2)["rc"], "invalid input")
        require(state(prefetch=0, center=g.pos("player"))["rc"], "index")
        require(not state(audit=3)["rc"], "conflicting consumer")
        scan = s.ep.wait_until(state, lambda v: v["scanned"] and 0 < v["native"] < v["textures"], 8)
        require(scan["indexed"] and scan["bytes"] and not scan["submits"], scan)
        budget = 4 << 20
        require(state(prefetch=budget)["rc"], "budget")
        sent = s.ep.wait_until(state, lambda v: v["ahead"] and v["ready"] and not v["pending"], 8)
        require(0 < sent["submitted"] <= sent["submits"] * budget and sent["ahead"] <= sent["native"], sent)
        require(not state(release=True)["active"], "release")
        require(state(audit=3)["rc"] and not state(prefetch=0)["rc"], "audit owns index")
        audit = s.ep.wait_until(state, lambda v: v["scanned"] and v["textures"] > v["native"] > 0, 8)
        events = state(read=True)
        require(events["events"][5] and not events["dropped"] and not audit["submits"], events)
        require(not state(end=True)["active"] and state(audit=0)["rc"], "restart")
        c("mod.reload", id=PROBE)
        require(not state()["active"] and state(prefetch=0)["rc"], "leaked across reload")
    finally:
        c("mod.unload", id=PROBE)
    return dict(runtime=row.get("runtime", "native"), blocks=sent["blocks"], scanned=sent["scanned"],
                textures=sent["textures"], ahead=sent["ahead"], submitted=sent["submitted"],
                ready=sent["ready"], audit=audit["textures"], resets=events["events"][5])


def check_surface(sdk):
    """Match the ABI member by member, including order and process-local exclusions."""
    functions, events = gen_sdk_members.surface(gen_sdk_members.HEADER.read_text(encoding="utf-8"))
    require(sdk["pointer_bytes"] == 8 and sdk["host_bytes"] == 8 + 8 * len(functions), "Hf1 ABI size")
    require(sdk["functions"] == functions and not sdk["missing"], ("native SDK", sdk["missing"]))
    require(sdk["events"] == events and not sdk["missing_events"], ("native events", sdk["missing_events"]))
    worker = sdk["compat32"]
    require(worker["installed"] and worker["pointer_bytes"] == 4, "Win32 worker")
    expected = [n for n in functions if n not in gen_compat32.NATIVE]
    require(worker["functions"] == expected, ("worker SDK", set(expected) ^ set(worker["functions"])))


def collect(g, root, profile):
    s.ep.free_ride(g, profile)
    c = g.call
    row = c("mod.load", id=PROBE)
    center = g.pos("player")
    sdk = c("sdk.capabilities")
    check_surface(sdk)
    native_only = {"scene_draw_observe", "scene_draw_geometry", "scene_draw_billboard",
                   "scene_draw_collect", "scene_draw_collect_ex", "scene_draw_collect_features"}
    require(native_only.issubset(sdk["functions"]) and
            native_only.isdisjoint(sdk["compat32"]["functions"]), "borrowed texture observer group")

    def state(**kw):
        return c(PROBE + ".collect", **kw)

    def query(**kw):
        state(center=center, **kw)
        return s.ep.wait_until(state, lambda v: v["done"], 10)

    def check(v):
        require(v["ok"] and v["frame"] and v["ordinary"] and v["visited"] >= v["selected"] > 0 and
                v["draws"] == v["callbacks"] and v["valid"] and v["triangles"] > v["valid"] and
                not v["bad"] and not v["recursive"], v)

    try:
        g.sleep(350)
        require(state()["caps"] & 3 == 3, "missing source flags")
        require(not query(detached=True)["ok"], "observer required")
        require(not query(flags=4)["ok"] and not query(radius=-3)["ok"], "invalid input")
        box = query(legacy=True, radius=95)
        check(box)
        require(not box["billboards"], box)
        extended = query(flags=1, radius=95)
        check(extended)
        disk = query(flags=3, radius=95)
        check(disk)
        require(disk["selected"] <= extended["selected"], [disk, extended])
        x, y, z = center
        c("camera.set", eye=[x+10, y+7, z], at=[x+15, y+12, z+6], ms=3500)
        try:
            turned = query(flags=3, radius=95)
            check(turned)
            require(turned["frame"] > disk["frame"], turned)
        finally:
            c("camera.release")
        city = query(flags=1, radius=800)
        check(city)
        require(city["missing"][1] and city["billboards"] and city["selected"] > box["selected"] and
                city["valid"] == city["draws"] and city["details"] == city["valid"], city)
        state(release=True)
        require(not query(detached=True)["ok"], "detached observer")
        c("mod.reload", id=PROBE)
        require(not state()["done"] and not query(detached=True)["ok"], "leaked owner")
    finally:
        c("mod.unload", id=PROBE)
    print("box", box, "extended", extended, "disk", disk, "turned", turned, "city", city)
    return dict(runtime=row.get("runtime", "native"), visited=box["visited"], selected=box["selected"],
                draws=box["draws"], valid=box["valid"], triangles=box["triangles"], disk=disk["selected"],
                turned=turned["selected"], billboards=city["billboards"], missing=city["missing"])


def skins(g, root, profile):
    s.ep.free_ride(g, profile)
    c = g.call
    row = c("mod.load", id=PROBE)

    def state():
        return c("skin.state", all=True)

    def change(**kw):
        return c(PROBE + ".skins", **kw)

    def mesh(v):
        return next((m for m in v["meshes"] if m["name"].lower() == "base"
                     and m["model"].lower().endswith("tommy.4ds")), {})

    def running(v):
        gpu = v["gpu"]
        return gpu["on"] and gpu["draws_last_frame"] > 0 and gpu["skinned"] and gpu["lit"]

    try:
        require(g.on_foot(), "exit taxi")
        initial = s.ep.wait_until(state, mesh)
        require(not initial["faults"] and not initial["gpu"]["wanted"], initial)
        target = dict(model="Tommy", mesh=mesh(initial)["name"])
        invalid = change(**target, bad=True)
        require(not invalid["ok"] and "no bone" in invalid["error"] and not state()["skins"], invalid)
        applied = change(**target, eight=True)
        require(applied["ok"] and applied["vertices"] and applied["bones"], applied)
        custom = s.ep.wait_until(state, lambda v: mesh(v).get("skin") == PROBE and mesh(v)["skinned"])
        check = c("skin.check", mesh=mesh(custom)["mesh"])
        require(check["vertices"] == applied["vertices"] and check["most_position_m"] < 1e-5 and
                check["most_normal"] < 1e-5, check)
        require(change(gpu=True)["gpu"], "GPU shader request")
        gpu = s.ep.wait_until(state, running, 8)
        require(gpu["gpu"]["asked_by"] == PROBE and not gpu["faults"], gpu)
        # The allocator may recycle the previous skin's weight array.
        # Alternate replacement definitions without resetting the device.
        for n in range(5):
            prior = gpu["gpu"]["skinned"]
            require(change(**target, eight=bool(n % 2))["ok"], "rebind skin on a live GPU mesh")
            gpu = s.ep.wait_until(state, lambda v: running(v) and v["gpu"]["skinned"] > prior)
            require(0 < gpu["gpu"]["meshes_attrs"] <= gpu["gpu"]["lods"] and not gpu["faults"], gpu["gpu"])
        require(change(**target, release=True)["ok"], "clear custom binding")
        original = s.ep.wait_until(state, lambda v: running(v) and not v["skins"] and
                                   mesh(v).get("skin") == "LS3D's" and v["gpu"]["skinned"] > gpu["gpu"]["skinned"])
        require(not original["faults"] and not original["gpu"]["fallbacks"], original)
        require(change(gpu=False)["gpu"], "clear shader request")
        cpu = s.ep.wait_until(state, lambda v: not v["gpu"]["on"] and not v["gpu"]["draws_last_frame"])
        require(not cpu["gpu"]["lods"] and not cpu["gpu"]["meshes_attrs"] and not cpu["faults"], cpu)
        require(change(**target, gpu=True)["ok"], "reacquire both")
        s.ep.wait_until(state, lambda v: running(v) and mesh(v).get("skin") == PROBE)
        c("mod.reload", id=PROBE)
        restored = s.ep.wait_until(state, lambda v: not v["skins"] and not v["gpu"]["wanted"] and
                                   not v["gpu"]["draws_last_frame"] and mesh(v).get("skin") == "LS3D's")
        require(not restored["faults"] and not restored["gpu"]["lods"] and not restored["gpu"]["meshes_attrs"], restored)
    finally:
        c("mod.unload", id=PROBE)
    return dict(runtime=row.get("runtime", "native"), vertices=check["vertices"], bones=applied["bones"],
                position=check["most_position_m"], normal=check["most_normal"],
                draws=[v["gpu"]["draws_last_frame"] for v in (gpu, original, cpu, restored)],
                lit=original["gpu"]["lit"], faults=restored["faults"])


def dynamics(g, root, profile):
    """The provider takes a real script body, holds it and gives it back."""
    s.ep.free_ride(g, profile)
    c = g.call
    require(g.on_foot(), "exit taxi before native walk")
    row = c("mod.load", id=PROBE)
    sdk = c("sdk.capabilities")
    check_surface(sdk)
    required = {"prop_physics_provider_ex", "prop_physics_motion", "prop_physics_contact", "prop_spawn_casings"}
    require(required.issubset(sdk["functions"]) and required.issubset(sdk["compat32"]["functions"]), required)

    def state(**kw):
        value = c(PROBE + ".dynamics", **kw)
        require(not value["errors"], value)
        return value

    def props():
        return c("props.list")["props"]

    def current():
        return next(v["pos"] for v in props() if v["prop"] == model["prop"])

    def script(command):
        result = g.tool("script", code=f'findframe 0, "{model["name"]}"\n' + command)
        require(result["state"] == "done" and result["frm"][0]["frame"] == model["prop"], result)

    live = False
    model = None
    try:
        g.sleep(250)
        x, y, z = g.pos("player")
        ground = c("world.ground", at=[x, y+.4, z])["pos"]
        batch = [[x+i*.1, ground[1]+.02, z] for i in range(3)]
        require(not state(spawn=batch)["spawned"], "casings without provider")
        start = state(on=True, accept=False)
        require(start["invalid"] and start["ok"] and not props(), start)
        require(not state(spawn=[])["spawned"], "empty batch")
        require(not state(spawn=batch, bad=True)["spawned"], "nonfinite batch")
        rollback = state(spawn=batch, refuse=2)
        require(not rollback["spawned"] and rollback["casings"] == [1, 1, 0] and not props(), rollback)
        ok = state(spawn=batch)
        require(ok["spawned"] == 3 and ok["casings"] == [4, 1, 3] and not ok["shots"], ok)
        pieces = props()
        require(len(pieces) == 3 and all(math.dist(a["pos"], b) < .003 and
                abs(a["physics"]["mass"]-.008) < 1e-5 for a, b in zip(pieces, batch)), pieces)
        brass = state(contact=ground, brass=True)
        require(brass["played"] and props()[0]["debris"]["sounds"] == 1, brass)
        require(not state(contact=ground, wrong=True)["played"], "impact on unrelated actor")
        origin = [x+1.5, y+5, z+1.2]
        model = c("prop.create", model="2bbat1", at=origin)
        create = "create_physicalobject 0, 0, 0, 6"
        destroy = "destroy_physicalobject 0"
        script(create)
        live = True
        s.ep.wait_until(state, lambda v: v["rejected"] > 0)
        state(accept=True)
        s.ep.wait_until(state, lambda v: v["bodies"] == [1, 0])
        target, speed, spin = [x+2.2, y+6, z+2], [1.25, 2.1, 0], [0, 1.5, 0]
        held = state(pos=target, v=speed, spin=spin)
        require(held["shadow"] and held["pose"] and held["motion"] and not held["foreign"] and
                not held["nan"] and math.dist(held["pos"], target) < .002, held)
        require(state(contact=ground)["played"], "missing rigid impact")
        require(not state(contact=[x, y+50, z])["played"], "out-of-range impact")
        state(block=True)
        g.tool("input", steps=[dict(action="Forwards", ms=240)])
        walk = state(block=False)
        require(walk["walk"][0] >= 3 and walk["walk"][1] and math.dist(target, current()) < .003, walk)
        clear = state(on=False)
        require(clear["bodies"] == [1, 1] and clear["casings"] == [4, 4, 0], clear)
        moved = s.ep.wait_until(current, lambda pt: pt[0] > target[0] + .1)
        require(len(props()) == 1 and state(on=True)["ok"], "release and reacquire")
        again = s.ep.wait_until(state, lambda v: v["bodies"] == [2, 1])
        require(again["same"] and abs(again["velocity"][0]-speed[0]) < .001 and
                math.dist(again["spin"], spin) < .001, again)
        script(destroy)
        live = False
        gone = s.ep.wait_until(state, lambda v: v["bodies"] == [2, 2])
        require("pos" not in gone, gone)
        script(create)
        live = True
        s.ep.wait_until(state, lambda v: v["bodies"] == [3, 2])
        require(state(pos=target, v=speed, spin=spin)["motion"], "motion before reload")
        c("mod.reload", id=PROBE)
        s.ep.wait_until(current, lambda pt: pt[0] > target[0] + .1)
        require(not state(spawn=batch)["spawned"], "old provider after reload")
        script(destroy)
        live = False
        g.sleep(100)
    finally:
        if live:
            script("destroy_physicalobject 0")
            g.sleep(100)
        if model:
            c("prop.remove", prop=model["prop"])
        c("mod.unload", id=PROBE)
    require(not props(), "debris or script frame left after release")
    return dict(runtime=row.get("runtime", "native"), native=gone["bodies"], walk=walk["walk"],
                speed=again["velocity"], spin=again["spin"], dx=moved[0]-target[0],
                batch=ok["spawned"], rollback=rollback["casings"], impacts=2)


def casings(g, root, profile):
    s.ep.free_ride(g, profile)
    c = g.call
    require(g.on_foot(), "exit taxi")
    g.tool("input", steps=[dict(action="Forwards", ms=1000), dict(wait_ms=350)])
    c("world.teleport", actor="player", to=[-1973, -4.86, 23], dir=[1, 0, 0])
    g.sleep(1350)
    row = c("mod.load", id=PROBE)

    def state(**kw):
        v = c(PROBE + ".dynamics", **kw)
        require(not v["errors"], v)
        return v

    def hand():
        return next(v for v in c("human.items")["items"] if v["slot"] == 0)

    def fire(ms):
        start = g.latest()
        before = hand()
        c("input.seq", steps=[dict(action="Fire", ms=ms, after_ms=100)])
        # The second trigger must follow the first pump and bolt animation.
        g.sleep(max(1800, ms+750))
        s.ep.wait_until(lambda: c("human.anim_state"), lambda v: v["state"] == 1, 6)
        shots = c("events.since", seq=start, types="SHOT")["events"]
        used = before["loaded"] - hand()["loaded"]
        require(shots and used > 0, [before, hand(), shots])
        return used

    try:
        require(state(on=True)["ok"], "weapon provider")
        c("human.ammo", slot=0, loaded=15, reserve=60)
        brass = fire(880)
        one = state()
        require(one["shots"] == brass and not one["shells"] and one["casings"] == [brass, 0, brass], one)
        g.tool("input", steps=[dict(action="Reload", ms=260)])
        s.ep.wait_until(state, lambda v: v["magazines"] >= 1)
        g.sleep(3400)
        c("human.take", actor="player", item=10)
        c("world.give", actor="player", item=11, loaded=5, reserve=15)
        g.sleep(1600)
        require(hand()["id"] == 11, hand())
        shells = fire(460) + fire(460)
        both = state()
        require(both["shots"] == brass+shells and both["shells"] == shells == 2, both)
        pieces = c("props.list")["props"]
        require(sum(p["model"] == "2nabojnice.i3d" for p in pieces) == brass and
                sum(p["model"] == "2nabojniceb.i3d" for p in pieces) == shells, pieces[:2])

        x, y, z = g.pos("player")
        dropper = g.spawn_human("Paulie", [x+2.6, y, z+1])
        ground = c("world.ground", at=[x, y+.4, z])["pos"]
        c("world.give", actor=dropper, item=9, loaded=4, reserve=10)
        g.tool("script", code="human_throwitem 0, 9", act={"0": dropper})
        items = s.ep.wait_until(lambda: c("items.dropped")["items"], lambda rows: any(v["item"] == 9 for v in rows))
        drop = next(v["id"] for v in items if v["item"] == 9)
        require(not state(contact=ground, drop=drop)["played"], "uncontrolled item impact")
        require(c(PROBE + ".dropped_item", id=drop, op="control", on=True)["ok"], "claim dropped item")
        s.ep.wait_until(lambda: c(PROBE + ".dropped_item", id=drop, op="state"),
                        lambda v: v.get("phase") == 2 and v.get("controlled"))
        require(state(contact=ground, drop=drop)["played"], "controlled pickup impact")
        require(c(PROBE + ".dropped_item", id=drop, op="grab")["ok"], "grab dropped item")
        require(not state(contact=ground, drop=drop)["played"], "held item impact")
        c("mod.reload", id=PROBE)
        s.ep.wait_until(lambda: c("props.list")["props"], lambda v: not v)
        require(not state()["shots"], "new generation")
    finally:
        c("mod.unload", id=PROBE)
    return dict(runtime=row.get("runtime", "native"), brass=brass, shells=shells, magazines=both["magazines"],
                casings=both["casings"], controlled_audio=True)


def exercise(g, folder, profile, args):
    c = g.call
    s.ep.wait_until(lambda: s.top(g), lambda r: r.get("name") == "mainmenu", 15)
    sdk = c("sdk.capabilities")
    native = {m["id"]: m for m in c("mods.list")}
    require(native["fps_unlock"]["loaded"] and "runtime" not in native["fps_unlock"], native["fps_unlock"])
    if args.win32:
        require(sdk["compat32"]["installed"], sdk["compat32"])
        for mod in MODS:
            row = c("mod.load", id=mod)
            require(row["loaded"] and row["runtime"] == "compat32", row)
    else:
        require(all(native[m]["loaded"] and "runtime" not in native[m] for m in MODS[:2]), "native default mods")
        c("mod.load", id="tally")
    s.prepared_ready(folder)
    save = s.pick(g, folder, profile, args.slot, "fast", 1.0, 990104)
    require(save["ticks"] > 0 and not save["no_player"], save["mission"])
    report = {}
    for mod in MODS:
        row = c(mod + ".status")
        if mod != "tally":
            require(row["frames"] and row["mission_ticks"] and row["game"] == lab.X64, row)
        else:
            require("shots" in row, row)
        after = c("mod.reload", id=mod)
        require((after.get("runtime") == "compat32") == args.win32, after)
        new = c(mod + ".status")
        if mod != "tally":
            require(new["loads"] == row["loads"] + 1 and new["frames"] >= row["frames"], new)
        report[mod] = new
    # Match the installed default set before timing. Use the same input-free
    # scene for the reference, updated native host, and compatibility trials.
    c("mod.unload", id="tally")
    def clients():
        return {r["id"]: r for r in c("mods.list") if r["id"] in MODS[:2]}

    samples, ownership = [], []
    original = clients()
    for _ in range(args.samples):
        before = c("fps_unlock.status")
        start = time.perf_counter()
        time.sleep(args.seconds)
        after = c("fps_unlock.status")
        elapsed = time.perf_counter() - start
        frames = after["frames"] - before["frames"]
        steps = after["steps"] - before["steps"]
        require(frames == steps and steps > 0 and after["owned"] and after["active"], (steps, frames))
        require(c("engine.state")["mission"] == save["mission"], "scene changed")
        samples.append(round(1000 * elapsed / frames, 4))
        ownership.append({m: round(v.get("mod_ms", 0), 4) for m, v in clients().items()})
    calls = {}
    for m, value in clients().items():
        calls[m] = dict(ms=statistics.median(v[m] for v in ownership))
        if args.win32:
            frames = c(m + ".status")["frames"] - report[m]["frames"]
            for field in ("worker_entries", "worker_requests"):
                calls[m][field] = round((value[field] - original[m][field]) / frames, 3)
    sample = {}
    if "skin_get" in sdk["functions"]:
        row = c("mod.load", id=PROBE)
        require((row.get("runtime") == "compat32") == args.win32, row)
        if "save_dir" in sdk["functions"]:
            directory = (c("engine.state").get("installation") or {}).get("save_dir", "savegame")
            require(c(PROBE + ".stats")["save_dir"] == str(folder / directory) + "\\", directory)
        sample = c(PROBE + ".port_sample")
        require(sample["job"] and sample["skin"]["valid"] and sample["stopped"] == 2, sample)
        timing = sample["frames"]
        require(timing["valid"] and timing["total"] > 600 and 0 < timing["median"] <= timing["p95"], timing)
        listing = c("files.game", match="models/*.4ds", limit=1)
        require(sample["files"] == listing["count"] > 100 and sample["source"], listing)
        c("mod.unload", id=PROBE)
    return dict(host=hashlib.sha256((folder / lab.ADAPTER / "MmlEngine.dll").read_bytes()).hexdigest()[:12],
                slot=args.slot, scene=save["mission"], mode="win32" if args.win32 else "native",
                mods=report, native_functions=len(sdk["functions"]),
                worker_functions=len(sdk.get("compat32", {}).get("functions", [])),
                samples_ms=samples, median_ms=statistics.median(samples), calls=calls, sample=sample, load=save["transition"])


def foreground(args):
    """The interactive launcher path also works with a previous installed build."""
    game = s.ep.Game(lab.X64, 4)
    pid = None
    try:
        folder = lab.destination(lab.config(), lab.X64)
        require(not game.tool("game_status")["running"], "close only the intended Hf1 lab before this run")
        pid = game.tool("game_launch", go="menu", profile=4, background=False, fullscreen=False, wait_s=65)["started"]
        ping = game.call("ping")
        require(ping["pid"] == pid and Path(ping["game_dir"]).resolve() == folder, ping)
        row = exercise(game, folder, 4, args)
        require(not game.call("events.since", seq=0, types="MOD_FAULTED")["events"], "mod fault")
        return dict(pid=pid, **row)
    finally:
        try:
            if pid:
                s.ep.close_checked(game, folder, pid)
        finally:
            game.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--native", action="store_true")
    mode.add_argument("--win32", action="store_true")
    parser.add_argument("--slot", type=int, default=490)
    parser.add_argument("--samples", type=int, default=5)
    parser.add_argument("--seconds", type=float, default=1.0)
    parser.add_argument("--foreground", action="store_true")
    cases = parser.add_mutually_exclusive_group()
    cases.add_argument("--effects", action="store_true", help="parked taxi and native scene weather")
    cases.add_argument("--optics", action="store_true", help="stock reticle and live scope ownership")
    cases.add_argument("--bodies", action="store_true", help="physical objects and provider callbacks")
    cases.add_argument("--casings", action="store_true", help="Check native ejection, magazine transfer and controlled pickup impacts")
    cases.add_argument("--dynamics", action="store_true", help="Verify script body handoff, walking, spatial contact audio and casing batches")
    cases.add_argument("--skins", action="store_true", help="Check live CPU and GPU skinning on the same actor")
    cases.add_argument("--collect", action="store_true", help="Verify bounded off-camera source preparation on Hf1")
    cases.add_argument("--textures", action="store_true", help="Verify native texture prefetch, fences and audit lifetime")
    cases.add_argument("--city", action="store_true", help="native residency, camera movement and final release")
    cases.add_argument("--feedback", action="store_true", help="vehicle force feedback and ownership")
    cases.add_argument("--drops", action="store_true", help="drop, collect, restore and collect again")
    cases.add_argument("--seats", action="store_true", help="road car seats and physical transfers")
    cases.add_argument("--entry", action="store_true", help="native car entry, cancellation and retry")
    cases.add_argument("--corpse", action="store_true", help="check dead body collision ownership")
    cases.add_argument("--support", action="store_true", help="native stationary car usability and temporary contacts")
    cases.add_argument("--dogs", action="store_true", help="native dog AI, damage response and placement")
    cases.add_argument("--riders", action="store_true", help="native transport hit response")
    cases.add_argument("--bullets", action="store_true", help="verify projectile providers and shape callbacks")
    cases.add_argument("--drivers", action="store_true", help="traffic driver damage and extraction")
    opts = parser.parse_args()
    s.configure("fast")
    with retail_mods(opts.effects, opts.optics) if opts.win32 else nullcontext():
        case = next((name for name in ("bodies", "drops", "seats", "entry", "corpse", "support", "riders", "bullets", "drivers") if getattr(opts, name)), None)
        if case:
            result = s.ep.one(lab.X64, getattr(s.ep, case), 4,
                              dict(go="freeride", kind="city", place="Hoboken",
                                   traffic=int(case == "drivers"), pedestrians=0, police=0))
            require(result["runtime"] == ("compat32" if opts.win32 else "native"), result)
        elif opts.feedback:
            result = s.ep.one(lab.X64, feedback, 4, dict(go="freeride", kind="city", place="Hoboken",
                                                       traffic=0, pedestrians=0, police=0))
            require(result["runtime"] == ("compat32" if opts.win32 else "native"), result)
        elif opts.city:
            result = s.ep.one(lab.X64, city, 4, dict(go="freeride", kind="city", place="Hoboken",
                                                       traffic=0, pedestrians=0, police=0))
            require(result["runtime"] == ("compat32" if opts.win32 else "native"), result)
        elif opts.textures:
            result = s.ep.one(lab.X64, textures, 4, dict(go="freeride", kind="city", place="Hoboken",
                                                       traffic=0, pedestrians=0, police=0))
            require(result["runtime"] == ("compat32" if opts.win32 else "native"), result)
        elif opts.collect:
            result = s.ep.one(lab.X64, collect, 4, dict(go="freeride", kind="city", place="Hoboken",
                                                       traffic=0, pedestrians=0, police=0))
            require(result["runtime"] == ("compat32" if opts.win32 else "native"), result)
        elif opts.skins:
            result = s.ep.one(lab.X64, skins, 4, dict(go="freeride", kind="city", place="Hoboken",
                                                       traffic=0, pedestrians=0, police=0))
            require(result["runtime"] == ("compat32" if opts.win32 else "native"), result)
        elif opts.dynamics:
            result = s.ep.one(lab.X64, dynamics, 4, dict(go="freeride", kind="city", place="Hoboken",
                                                       traffic=0, pedestrians=0, police=0))
            require(result["runtime"] == ("compat32" if opts.win32 else "native"), result)
        elif opts.casings:
            result = s.ep.one(lab.X64, casings, 4, dict(go="freeride", kind="city", place="Hoboken",
                                                       traffic=0, pedestrians=0, police=0))
            require(result["runtime"] == ("compat32" if opts.win32 else "native"), result)
        elif opts.optics:
            result = s.ep.one(lab.X64, optics, 4, dict(go="freeride", kind="city", place="Hoboken",
                                                      traffic=0, pedestrians=0, police=0))
            require(result["runtime"] == ("compat32" if opts.win32 else "native"), result)
        elif opts.dogs:
            result = s.ep.one(lab.X64, s.ep.dogs, 4, dict(go="load", save=465))
            require(result["runtime"] == ("compat32" if opts.win32 else "native"), result)
        elif opts.effects:
            result = s.ep.one(lab.X64, s.ep.effects, 4, dict(go="freeride", kind="city", place="Hoboken",
                                                         traffic=0, pedestrians=0, police=0))
            require(result["mods"] == (["compat32"] if opts.win32 else ["native"]) * len(EFFECTS), result)
        else:
            result = foreground(opts) if opts.foreground else s.checked_game(lambda *a: exercise(*a, opts), 4)
        print(json.dumps(result), flush=True)
