"""Exercise the public SDK from a reloadable client, one menu selection per process."""
import json
import os

import hf1_entry as m

s = m.s
require = s.ep.require
MOD = "sdk_interop_probe"
FUNCTIONS = {"loading_state", "loading_policy", "loading_model", "loading_read", "loading_prioritize"}


def check(g, root, profile, disable):
    call = g.call
    s.ep.wait_until(lambda: s.top(g), lambda menu: menu.get("name") == "mainmenu", 15)
    api = call("sdk.capabilities")
    require(FUNCTIONS <= set(api["functions"]), api["missing"])
    call("mod.load", id=MOD)

    def state(**kw):
        return call(MOD + ".loading", **kw)

    try:
        # Freeze speculative refills only. Archive work continues on its own.
        before = state(mask=5, disabled=4, budget=600, radius=36)
        require(before["ok"] and before["budget"] == 600 and before["owned"] == 5, before)
        invalid = state(mask=1, budget=99999)
        require(not invalid["ok"] and invalid["owned"] == 5 and invalid["radius"] == 36, invalid)
        call("mod.reload", id=MOD)
        fresh = state()
        require(fresh["claimed"] == fresh["disabled"] == 0 and fresh["budget"] == 2200 and
                fresh["radius"] == 24, fresh)
        queued = s.ep.wait_until(lambda: state(find="pending"), lambda r: r["pending"] > 0, 40)
        require(queued["priority"] and queued["model"], queued)
        prepared = s.prepared_ready(root)
        row = state(find="ready")
        require(row["priority"] and row["ram"] == prepared["size"] and row["files"] == prepared["ready"]
                and row["models"] == prepared["models"], (row, prepared))
        file = row["model"][:-4] + ".4ds"
        info = state(read=file, count=0)
        data = state(read=file)
        require(info["read"] and data["read"] and info["length"] == data["length"] > 8 and
                data["bytes"][:4] == [52, 68, 83, 0], (file, info, data))
        require(not state(read=file, offset=info["length"] - 1)["read"], "past end")
        require(not state(read=file, offset=0xffffffff)["read"], "offset overflow")
        require(not state(read="../Game.exe")["read"], "invalid resource path")
        require(state(mask=1, budget=400)["ok"], "claim")
        call("mod.unload", id=MOD)
        call("mod.load", id=MOD)
        clean = state()
        require(not clean["claimed"] and clean["budget"] == 2200, clean)
        if disable:
            require(state(mask=disable, disabled=disable)["ok"], "override")
        log = root / "mml/logs/mml.log"
        offset = log.stat().st_size
        save = s.pick(g, root, profile, 460, "fast", 1.2, 990104)
        text = log.read_bytes()[offset:].decode("utf-8", "replace")
        entry = m.measure(text, save)
        actual = state()
        require(actual["active"] == disable and actual["hits"] and not actual["failed"], actual)
        require(abs(actual["first"] - entry["frame_ms"]) < .001 and actual["tick"] == entry["first_tick"]
                and abs(actual["control"] - entry["input_ms"]) < .001
                and abs(actual["controlled"] - entry["controlled_ms"]) < .001, (actual, entry))
        if disable:
            require(actual["tick"] > 1 and not actual["lights"] and not actual["batches"], actual)
            if disable & 0x40:
                require(not actual["placements"] and not actual["commands"], actual)
            released = state(mask=0)
            require(released["active"] == (disable & ~12) and not released["claimed"], released)
        else:
            require(actual["tick"] == 1 and actual["lights"] and actual["blocks"] and
                    actual["commands"] and actual["placements"] and actual["stock"], actual)
        return dict(model=row["model"], resource_size=info["length"], state=actual)
    finally:
        call("mod.unload", id=MOD)


def delayed(g, root, profile):
    """A normal launch without timing diagnostics, script owns the first updates."""
    s.ep.wait_until(lambda: s.top(g), lambda menu: menu.get("name") == "mainmenu", 15)
    call = g.call
    call("mod.load", id=MOD)
    try:
        s.prepared_ready(root)
        name, = [v["name"] for v in call("profile.progress")["saves"] if v["slot"] == 10]
        call("menu.command", command=990104)
        menu = s.ep.wait_until(lambda: s.top(g), lambda v: v.get("name") == "loadgame")
        command, = [v["id"] for v in menu["controls"] if v.get("text") == name and 100 <= v["id"] < 1000]
        seq = g.latest()
        call("menu.command", command=command)
        require(g.wait("GAME_LOADED", {"slot": 10}, since=seq), name)
        state = s.ep.wait_until(lambda: call(MOD + ".loading"), lambda r: r["controlled"] > 0, 15)
        require(state["tick"] == 1 and 0 < state["first"] < state["control"] <= state["controlled"], state)
        require("Hf1 load: entry frames" not in (root / "mml/logs/mml.log").read_text(
            encoding="utf-8", errors="replace"), "trace enabled")
        return dict(first=state["first"], dispatch=state["control"], submission=state["controlled"])
    finally:
        call("mod.unload", id=MOD)


if __name__ == "__main__":
    s.configure("fast")
    os.environ["MML_HF1_LOAD"] = "full"
    # Keep progress hidden for these timing comparisons. hf1_examples.py
    # exercises the independent 0x1000 group and counts actual draws.
    for disabled in (0, 0x13, 0xfff):
        print(json.dumps(s.checked_game(lambda *args: check(*args, disabled), 4)), flush=True)
    os.environ.pop("MML_HF1_STATE", None)
    os.environ.pop("MML_HF1_TRACE", None)
    print(json.dumps(s.checked_game(delayed, 4)), flush=True)
