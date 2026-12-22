"""Verify independent Hf1 loading and pacing clients on the same saved game.

Use a staged, closed lab with default FPS Unlock settings. The test restores
the exact LoadRemover user configuration after each run.
"""
import argparse
from contextlib import contextmanager
import json
from pathlib import Path
import sys

import hf1_scenes as s

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import engine_lab as lab

require = s.ep.require
MOD, PROBE = "load_remover", "sdk_interop_probe"
HIDE_PROGRESS, PRESENT = 0x1000, 0x10


@contextmanager
def settings(hide, delay):
    root = lab.destination(lab.config(), lab.X64)
    key = f"mml/data/{MOD}/config.json"
    data = json.dumps(dict(hide_progress=hide, delay_first_frame=delay)).encode()
    with lab.locked(root):
        path = lab.target(root, key)
        old = path.read_bytes() if path.exists() else None
        lab.install_one(root, key, old, data)
    try:
        yield root
    finally:
        with lab.locked(root):
            lab.install_one(root, key, data, old)
            require(path.read_bytes() == old if old is not None else not path.exists(), "restore settings")


def check(g, root, profile, slot, hide, delay):
    c = g.call
    s.ep.wait_until(lambda: s.top(g), lambda m: m.get("name") == "mainmenu", 15)
    require(c("fps_unlock.status")["owned"], "expected default pacing client")
    c("mod.load", id=PROBE)
    c("mod.load", id=MOD)

    def verify():
        row = c(MOD + ".status")
        require(row["owned"] == (HIDE_PROGRESS | (PRESENT if delay else 0)), row)
        require(row["hide_progress"] == hide and row["early_frame"] != delay, row)
        return row

    def request(mask):
        return c(PROBE + ".loading", mask=mask, disabled=0)

    verify()
    require(not request(HIDE_PROGRESS)["ok"], "overlapping claim")
    require(request(PRESENT)["ok"] != delay, "first-frame ownership")
    require(request(0)["ok"], "release")
    c("mod.reload", id=MOD)
    verify()
    ready = s.prepared_ready(root)
    saved = s.pick(g, root, profile, slot, "fast", 1.0, 990104, expect_progress=not hide)
    row = verify()
    expected = (0 if hide else HIDE_PROGRESS) | (PRESENT if delay else 0)
    require(row["active_disabled"] == expected, row)
    require(row["ram_ready"] and row["ram_bytes"] == ready["size"], row)
    require(row["first_ms"] > 0 and saved["transition"]["requested"] > 0, (row, saved["transition"]))
    c("mod.unload", id=MOD)
    require(c("fps_unlock.status")["owned"], "lost pacing claim")
    released = request(HIDE_PROGRESS | PRESENT)
    require(released["ok"] and not released["disabled"], released)
    c("mod.unload", id=PROBE)
    return dict(mission=saved["mission"], slot=slot, transition=saved["transition"], state=row)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", type=int, default=4)
    parser.add_argument("--slot", type=int, default=490)
    args = parser.parse_args()
    s.configure("fast")
    for hide, delay in ((True, False), (False, False), (True, True)):
        with settings(hide, delay) as folder:
            def test(g, root, profile):
                require(folder == root, root)
                return check(g, root, profile, args.slot, hide, delay)
            print(json.dumps(s.checked_game(test, args.profile)), flush=True)


if __name__ == "__main__":
    main()
