"""A real Win32 DLL in the x64 stand-in, beside native mods and the sidecar."""
from pathlib import Path
import shutil
import tempfile
import time
import unittest

import test_engine_port as native
from test_engine_port import BUILD, Port, binaries, rust_mod


class Mixed(Port):
    def install(self):
        legacy = binaries("Win32")
        shutil.copytree(legacy / "mml/compat32", self.mml / "compat32")
        for mod, source in (("legacy_c", legacy / "mml/mods/hello_c/hello_c.dll"),
                            ("legacy_rs", rust_mod("Win32"))):
            self.add(mod, source, depends=["core"], builds=["1.2", "1.0"])
        self.add("plain", legacy / "CompatProbe.dll", builds=None)
        self.add("legacy_pair", legacy / "CompatProbe.dll", builds=["1.0"], entry64="x64/EngineSideProbe.dll",
                 requires_sdk=["channel_open", "channel_read", "channel_wait", "channel_write"])
        half = self.mods / "legacy_pair/x64"
        half.mkdir()
        shutil.copyfile(binaries("x64") / "EngineSideProbe.dll", half / "EngineSideProbe.dll")
        self.add("refused", legacy / "CompatProbe.dll", enabled=False)
        self.add("missing", legacy / "CompatProbe.dll", requires_sdk=["hook", "render_device"])
        self.add("dependency", legacy / "CompatProbe.dll", depends=["unknown"])
        self.add("unrelated", legacy / "CompatProbe.dll", builds=["unknown"])
        self.add("x86_tally", legacy / "mml/mods/tally/tally.dll", builds=["mafia-re-x86"])
        self.add("unavailable_event", legacy / "CompatProbe.dll", requires_events=["NO_SUCH_EVENT"])
        # tests/game/hf1_compat32.py also uses the original manifests on Hf1.


class Compatibility(unittest.TestCase):
    def test_worker(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
            port = Mixed(Path(tmp) / "Игра x64", "x64")
            port.world = True
            with port.running(False):
                native.EngineTest().check_engine(port, False)
                port.install()
                call = port.call
                call("mods.rescan")
                sdk = call("sdk.capabilities")
                self.assertIn("hook", sdk["functions"])
                support = sdk["compat32"]
                self.assertTrue(support["installed"])
                self.assertEqual(support["pointer_bytes"], 4)
                self.assertIn("actor_state", support["functions"])
                self.assertNotIn("hook", support["functions"])
                mods = {m["id"]: m for m in call("mods.list")}
                for name in ("legacy_c", "legacy_rs", "plain", "x86_tally", "legacy_pair"):
                    self.assertTrue(mods[name]["loaded"], mods[name])
                    self.assertEqual(mods[name]["runtime"], "compat32")
                    self.assertNotEqual(mods[name]["worker_pid"], port.pid)
                    self.assertEqual((port.mods / name / "mod.json").read_bytes(), port.original[name])
                self.assertNotIn("runtime", mods["hello_c"])
                self.assertTrue(mods["hello_c"]["loaded"])
                for name, why in (("missing", "hook, render_device"), ("dependency", "depends on unknown"),
                                  ("unrelated", "unknown"), ("unavailable_event", "NO_SUCH_EVENT")):
                    self.assertFalse(mods[name]["loaded"])
                    self.assertIn(why, mods[name]["error"])
                reason = "returned 7 (unsupported game mafia-re-x64)"
                self.assertIn(reason, call("mod.load", id="refused", fail=True))
                rejected = next(r for r in call("mods.list") if r["id"] == "refused")
                self.assertIn(reason, rejected["error"])
                self.assertIn("unknown method", call("refused.check", fail=True))
                for mod in ("legacy_c", "legacy_rs"):
                    state = call(mod + ".status")
                    self.assertEqual(state["game"], "mafia-re-x64")
                    self.assertGreater(state["frames"], 0)
                    self.assertEqual(state["loads"], 1)
                    self.assertEqual(call(mod + ".say", text="Тест"), mod == "legacy_c" or "hud_console" in sdk["functions"])
                    after = call("mod.reload", id=mod)
                    self.assertNotEqual(after["worker_pid"], mods[mod]["worker_pid"])
                    self.assertEqual(call(mod + ".status")["loads"], 2)
                    self.assertGreaterEqual(call(mod + ".status")["frames"], state["frames"])
                    self.assertFalse(Path(mods[mod]["live_dir"]).exists())
                self.assertEqual(call("plain.check"), [1, 1, 12.5, 12.5, mods["plain"]["worker_pid"], 4])
                for step in range(3):
                    if step == 1:
                        call("mod.reload", id="legacy_pair")
                    if step == 2:
                        call("sidecar.restart")
                    deadline = time.monotonic() + 6
                    while time.monotonic() < deadline:
                        if "legacy_pair.exchange" in {r["name"] for r in call("sidecar.state")["commands"]}:
                            break
                    self.assertTrue(call("legacy_pair.exchange"))
                    self.assertTrue(call("legacy_pair.answer"))
                call("plain.exit", fail=True)
                deadline = time.monotonic() + 2
                while time.monotonic() < deadline:
                    current = next(m for m in call("mods.list") if m["id"] == "plain")
                    if not current["loaded"]:
                        break
                self.assertFalse(current["loaded"])
                self.assertIn("worker exited", current["error"])
                fault = call("events.since", types="MOD_FAULTED")["events"][-1]["data"]
                self.assertEqual((fault["name"], fault["where"]), ("plain", "compat32"))
                self.assertEqual(fault["worker_pid"], mods["plain"]["worker_pid"])
                self.assertFalse(Path(mods["plain"]["live_dir"]).exists())
                self.assertIn("unknown method", call("plain.check", fail=True))
                self.assertTrue(call("x86_tally.status")["shots"] >= 0)
                self.assertGreater(call("hello_c.status")["frames"], 0)
                self.assertEqual(call("mod.load", id="plain")["runtime"], "compat32")
                self.assertFalse(call("mod.unload", id="plain")["loaded"])
                self.assertFalse(call("mod.unload", id="legacy_c")["loaded"])
                self.assertFalse(call("mod.unload", id="legacy_rs")["loaded"])

    def test_no_reverse_adapter(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
            port = Port(Path(tmp) / "Win32", "Win32")
            with port.running(False):
                self.assertNotIn("compat32", port.call("sdk.capabilities"))
                self.assertIn("LoadLibrary", port.call("mod.load", id="wrongarch", fail=True))


if __name__ == "__main__":
    unittest.main(verbosity=2)
