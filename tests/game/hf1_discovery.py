"""Verify a staged x64 lab using its own executable and private runtime.

Examples assume the packaged, default FPS Unlock and LoadRemover settings.
The optional scene exercises native objects, music, graphics and physics.
"""
import argparse
import hashlib
import json

import hf1_examples as examples

lab, s, require = examples.lab, examples.s, examples.require
ep = s.ep


def run(target, profile, slot, scene, win32):
    root = lab.destination(lab.config(), lab.X64, target)
    marker = json.loads((root / lab.MARKER).read_bytes())
    registered = marker.get("discovery")
    exe = registered["modules"]["game"] if registered else "Game.exe"
    disk = lab.discover(root, exe, detail=True)
    identity = {key: disk[key] for key in ("modules", "images", "music", "save_dir")}
    require(not registered or identity == registered, "installation changed after staging")
    require(disk["resolved"] == len(disk["locations"]) and disk["evidence"] >= disk["resolved"] > 0, exe)
    engine = lab.ADAPTER + "MmlEngine.dll"
    expected = marker["payload"][engine]
    require(hashlib.sha256((root / engine).read_bytes()).hexdigest() == expected, "different host installed")
    previous = set((root / "mml/crash").glob("*"))

    def check(g, folder, profile):
        require(root == folder, folder)
        c = g.call
        process = c("engine.state")
        live = process["discovery"]
        require(live["bindings_sha256"] == lab.binding_digest(disk["locations"]), "disk and live RVAs differ")
        require(process["installation"] == identity and process["adapter"] == "hf1", process)
        require(live["compatible"] and not live["rejected"] and
                all(value == disk[key] for key, value in live.items() if key != "lookup_us"), live)
        require(all(process[x] for x in ("files", "world", "draw", "input", "device", "render",
                                         "saves", "missions", "pause", "menus", "hooks")), process)
        api = c("sdk.capabilities")
        require(api["discovery"] == dict(identity, machine="x64", **live), api["discovery"])
        compat = api["compat32"]
        require(not api["missing"] and not api["missing_events"] and compat["installed"] and
                set(compat["functions"]) <= set(api["functions"]), (api["missing"], api["missing_events"]))
        require(any((root / identity["save_dir"]).glob(f"mafia{profile:03d}.*")), "missing profile")
        result = examples.check(g, folder, profile, slot, True, False)
        checkpoint = ep.checkpoint(g, folder, profile)
        require(checkpoint["alive"] and checkpoint["people"] and checkpoint["mission"] == result["mission"]
                and checkpoint["slot"] == slot, checkpoint)
        c("mod.load", id=examples.PROBE)
        try:
            folder = c(examples.PROBE + ".stats")["save_dir"]
            require(folder == str(root / identity["save_dir"]) + "\\", folder)
            load = c(examples.PROBE + ".loading")
            require(load["ready"] and load["hits"] and not load["failed"] and load["models"]
                    and 0 < load["control"] <= load["controlled"] and load["tick"] >= 1, load)
        finally:
            c("mod.unload", id=examples.PROBE)
        return dict(engine=expected, modules=identity["modules"], music=identity["music"],
                    saves=identity["save_dir"], discovery=live, sdk=len(api["functions"]),
                    events=len(api["events"]), win32=len(compat["functions"]), slot=slot,
                    mission=checkpoint["mission"], actors=checkpoint["people"], control=load["control"],
                    controlled=load["controlled"], models=load["models"], used=load["used"])

    s.configure("fast")
    for test in (check, ep.progress):
        row = ep.one(lab.X64, test, profile, dict(go="menu"), target=target)
        print(json.dumps(row if test is check else dict(pid=row["pid"], saves=row["saves_count"])), flush=True)
        require(previous == set((root / "mml/crash").glob("*")), "new crash files during exit")
    if scene:
        row = ep.one(lab.X64, ep.scene, profile, dict(go="freeride", kind="city-small",
                     traffic=0, pedestrians=0, police=0), target=target)
        print(json.dumps(dict(pid=row["pid"], collision=row["collision"]["digest"],
                              triangles=row["geometry"]["triangles"], audio=row["audio"])), flush=True)
        require(previous == set((root / "mml/crash").glob("*")), "new crash files during free ride")
    if win32:
        import hf1_compat32 as worker
        args = argparse.Namespace(slot=slot, samples=2, seconds=1.0, win32=True)
        with worker.retail_mods(target=target):
            trial = ep.one(lab.X64, lambda *a: worker.exercise(*a, args), profile, dict(go="menu"), target=target)
            print(json.dumps({k: trial[k] for k in ("pid", "mode", "worker_functions", "slot", "scene")}), flush=True)
        require(previous == set((root / "mml/crash").glob("*")), "new crash files during worker test")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lab", default=lab.X64)
    parser.add_argument("--profile", default=4, type=int)
    parser.add_argument("--slot", default=490, type=int)
    parser.add_argument("--scene", action="store_true")
    parser.add_argument("--win32", action="store_true", help="test Win32 mods from the retail build too")
    args = parser.parse_args()
    run(args.lab, args.profile, args.slot, args.scene, args.win32)
