"""Time the installed Hf1 launcher through a selected profile's main menu.

Run with the registered x64 lab closed. This opens a foreground window.
The launcher exits before the game, so validate the child through the bridge.
"""
import argparse
import json
from pathlib import Path
import subprocess
import time

import engine_ports as ep


BUILD = "mafia-re-x64"
REPO = Path(__file__).resolve().parents[2]


def lab(g):
    status = g.tool("game_status")
    entry = next(r for r in status["labs"] if r["game"] == g.target)
    ep.require(Path(status["game_dir"]).resolve() == Path(entry["dir"]).resolve(), entry)
    return entry


def run(g, launcher_name, profile, use_config=False):
    entry = lab(g)
    root = Path(entry["dir"]).resolve(strict=True)
    ep.require(not entry["running"] and not entry["pid"] and (root / "mml/engine.json").is_file(), entry)
    ep.require(launcher_name == Path(launcher_name).name and launcher_name.lower().endswith(".exe"), "launcher name")
    built = (REPO / "build/ports-x64/out/Release/Hf1Launcher.exe").read_bytes()
    candidates = [root / launcher_name]
    if root.name.lower() == "mafia-re-x64":
        candidates.append(root.parent / launcher_name)
    launcher = next((p for p in candidates if p.is_file() and p.resolve() == p and p.read_bytes() == built), None)
    ep.require(launcher, "launcher differs from the local build")
    options = ["--profile", str(profile)]
    if use_config:
        config = json.loads((root / "mml/launcher.json").read_bytes())
        ep.require(config["profile"] == profile, "wrong local launcher profile")
        options = []
    log = root / "mml/logs/mml.log"
    bridge = root / "mml/bridge.json"
    ep.require(not bridge.exists(), "unexpected existing bridge")
    previous = log.stat().st_mtime_ns if log.exists() else None
    pid = None
    try:
        start = time.perf_counter()
        subprocess.run([launcher, *options], cwd=REPO, check=True, timeout=10)

        def elapsed():
            return round(1000 * (time.perf_counter() - start))

        timings = dict(launcher_ms=elapsed())
        while True:
            # LogInit rotates the prior file before opening this run's log.
            try:
                data = log.read_bytes() if log.stat().st_mtime_ns != previous else b""
            except FileNotFoundError:
                data = b""
            if b"MML engine ABI" in data:
                timings.setdefault("engine_ms", elapsed())
            if bridge.exists() and b"start: in the main menu" in data:
                timings["menu_ms"] = elapsed()
                break
            ep.require(time.perf_counter() - start < 20, "timeout waiting for the main menu")
            time.sleep(.005)
        ping = g.call("ping")
        ep.require(ping["build"] == BUILD and Path(ping["game_dir"]).resolve() == root, ping)
        pid = ping["pid"]
        state = g.call("engine.state")
        ep.require(state["adapter"] == "hf1" and state["mission"] == "00menu", state)
        ep.require(g.call("save.state")["profile"] == profile, "wrong startup profile")
        ep.require(g.call("menu.state")["menus"][0]["name"] == "mainmenu", "wrong menu")
        ep.require(not g.call("events.since", seq=0, types="MOD_FAULTED")["events"], "mod fault")
        ep.require(timings.get("engine_ms", float("inf")) <= timings["menu_ms"], timings)
        info = state.get("discovery")
        if info is not None:
            ep.require(info["compatible"] and not info["rejected"], info)
            timings["discovery"] = info
        return dict(pid=pid, **timings)
    finally:
        if pid:
            ep.close_checked(g, root, pid)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runs", type=int, default=1)
    parser.add_argument("--profile", type=int, default=4)
    parser.add_argument("--launcher", default="Game.exe")
    parser.add_argument("--lab", default=BUILD, help="registered x64 lab id")
    parser.add_argument("--use-config", action="store_true", help="test the configured double-click profile")
    args = parser.parse_args()
    ep.require(args.runs > 0, "positive run count required")
    ep.require(0 <= args.profile <= 999, "invalid profile number")
    game = ep.Game(BUILD, args.profile, target=args.lab)
    try:
        for _ in range(args.runs):
            print(json.dumps(run(game, args.launcher, args.profile, args.use_config)), flush=True)
    finally:
        game.close()
