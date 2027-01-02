"""Offline checks for a source checkout, including the native examples if built."""
import contextlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import hf1

OUT = ROOT / "build/ports-x64/out/Release"
LAUNCHER = OUT / "Hf1Launcher.exe"


class SourceTests(unittest.TestCase):
    def setUp(self):
        (ROOT / "build").mkdir(exist_ok=True)
        tmp = tempfile.TemporaryDirectory(dir=ROOT / "build", prefix="Hf1 test ")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_provider_switch_does_not_toggle_other_mods(self):
        with patch.object(sys, "path", [str(ROOT / "tests/game"), *sys.path]):
            import engine_ports as ep
        self.assertEqual(ep.free_upscaler_key([]), "F12")
        used = [{"combo": " f12 ", "mod": "legacy"}, {"combo": "F11", "mod": "other"}]
        self.assertEqual(ep.free_upscaler_key(used), "F10")
        with self.assertRaises(RuntimeError):
            ep.free_upscaler_key([{"combo": f"F{i}"} for i in range(1, 13)])

    def test_upscaler_restores_settings_even_if_unload_times_out(self):
        with patch.object(sys, "path", [str(ROOT / "tests/game"), *sys.path]):
            import engine_ports as ep
        previous = {"method": 2, "sr_preset": 4}
        current = {"method": 1, "sr_preset": 4, "switch_key": "F11"}

        def call(name, timeout_ms, **kw):
            self.assertEqual(kw["id" if name == "mod.unload" else "mod"], "antialiasing")
            self.assertGreater(timeout_ms, 5000)
            if name == "mod.unload":
                raise ep.ToolError("unload timed out")
            if name == "config.set":
                if kw["value"] is None:
                    current.pop(kw["key"])
                else:
                    current[kw["key"]] = kw["value"]
            elif name == "config.get":
                return {"changes": dict(current)}

        with self.assertRaisesRegex(ep.ToolError, "unload timed out"):
            ep.restore_upscaler(call, "antialiasing", ["method", "switch_key"], previous, True)
        self.assertEqual(current, previous)

    def test_checkpoint_after_a_busy_mission_and_repeated_load(self):
        with patch.object(sys, "path", [str(ROOT / "tests/game"), *sys.path]):
            import engine_ports

        events = [
            {"type": "MISSION_OPEN", "data": {"name": "city"}, "seq": 1, "t": 1},
            {"type": "GAME_LOADED", "data": {"slot": 7}, "seq": 2},
            {"type": "MISSION_LOADED", "data": {"name": "city"}, "seq": 3, "t": 3},
            *[{"type": "ITEM_GAINED", "seq": i} for i in range(4, 1198)],
            {"type": "MISSION_OPEN", "data": {"name": "city"}, "seq": 1198, "t": 50},
            {"type": "GAME_LOADED", "data": {"slot": 7}, "seq": 1199},
            {"type": "MISSION_LOADED", "data": {"name": "city"}, "seq": 1200, "t": 55},
        ]

        class Game:
            def call(self, method, **params):
                if method == "events.since":
                    types = params.get("types", "").split(",")
                    return {"events": [e for e in events if types == [""] or e["type"] in types][:params["limit"]]}
                return {"save.state": {"slot": 7, "profile": 0}, "human.items": {"items": []},
                        "profile.progress": {"garage": [], "steal_cars": ""}, "humans.list": {"humans": []}}[method]

            def player(self):
                return {"pos": [0, 0, 0], "health": 100, "alive": True}

        self.assertEqual(engine_ports.checkpoint(Game(), self.root, 0)["seconds"], 5)
        del events[-2]
        with self.assertRaises(RuntimeError):
            engine_ports.checkpoint(Game(), self.root, 0)

    def test_verify_requires_every_image_without_writing(self):
        files = {"Game.exe": b"sample", "Game.dll": b"another"}
        hashes = {key: hf1.lab.sha(data) for key, data in files.items()}
        with patch.dict(hf1.lab.HF1, {"images": hashes}):
            for key, data in files.items():
                with (self.root / key).open("xb") as file:
                    file.write(data)
            self.assertEqual(hf1.verify(self.root), files)
            dll = self.root / "Game.dll"
            with self.assertRaisesRegex(ValueError, "unexpected Game.dll"):
                with patch.dict(hashes, {"Game.dll": "0" * 64}):
                    hf1.verify(self.root)
            self.assertEqual(dll.read_bytes(), files["Game.dll"])
            with patch.dict(hashes, {"Missing.dll": "0" * 64}):
                with self.assertRaisesRegex(ValueError, "missing .*Missing.dll"):
                    hf1.verify(self.root)
            self.assertEqual({f.name: f.read_bytes() for f in self.root.iterdir()}, files)

    def test_require_the_same_process_and_a_clean_exit(self):
        from unittest.mock import Mock, call
        with patch.object(sys, "path", [str(ROOT / "tests/game"), *sys.path]):
            import engine_ports as ep
        g = Mock(target="mafia-re-x64-isolated")
        lab = dict(game=g.target, dir=str(self.root), running=True, pid=123)
        for wrong in (dict(pid=124), dict(running=False), dict(dir=str(self.root.parent))):
            g.tool.reset_mock()
            g.tool.side_effect = [dict(labs=[lab | wrong])]
            with self.assertRaisesRegex(RuntimeError, "test process"):
                ep.close_checked(g, self.root, 123)
            g.tool.assert_called_once_with("game_status")
        for reply in ("pid 123 ended", "pid 123 exited with code 0x1", "pid 124 closed"):
            g.tool.side_effect = [dict(labs=[lab]), reply]
            with self.assertRaisesRegex(RuntimeError, "unclean"):
                ep.close_checked(g, self.root, 123)
        g.tool.reset_mock()
        g.tool.side_effect = [dict(labs=[lab]), "pid 123 closed"]
        ep.close_checked(g, self.root, 123)
        self.assertEqual(g.tool.call_args_list, [call("game_status"), call("game_close", wait_s=45)])

    def test_terminal_preload_result_is_reported_immediately(self):
        with patch.object(sys, "path", [str(ROOT / "tests/game"), *sys.path]):
            import hf1_scenes as scenes
        for reason in ("stopped at memory limit", "stopped at library limit", "preload unavailable"):
            with patch.object(Path, "read_text", return_value="Hf1 RAM: " + reason) as read, \
                    patch.object(scenes.ep.time, "sleep", side_effect=AssertionError("waited after failure")):
                with self.assertRaisesRegex(RuntimeError, reason):
                    scenes.preload_ready(self.root)
                read.assert_called_once()
        ok = "Hf1 RAM: released temporary archive views\nHf1 RAM: ready 5/7 entries, 1200 bytes, 2.0 ms"
        with patch.object(Path, "read_text", return_value=ok):
            self.assertEqual(scenes.preload_ready(self.root), dict(ready=5, names=7, size=1200, ms=2.0))

    def test_bad_arguments(self):
        for args in (["verify", "--patch", "a"], ["verify", "--game", "b", "--retail", "c"],
                     ["verify", "--patch", "a", "--game", "b"], ["build", "-j", "0"]):
            with self.subTest(args=args), patch.object(sys, "argv", ["hf1.py", *args]), \
                    contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as exc:
                hf1.main()
            self.assertEqual(exc.exception.code, 2)

    def test_download_is_checked_and_existing_files_are_preserved(self):
        target = self.root / "include" / "test.h"
        data = b"example header"

        def download(url, dest):
            with dest.open("xb") as output:
                output.write(data)

        with patch.object(hf1.fetch, "download", side_effect=download) as fetch:
            with self.assertRaisesRegex(ValueError, "unexpected download"):
                hf1.pinned("test", target, "f" * 64)
            self.assertFalse(target.exists())
            hf1.pinned("test", target, hf1.lab.sha(data))
            hf1.pinned("test", target, hf1.lab.sha(data))
            with self.assertRaisesRegex(ValueError, "unexpected local file"):
                hf1.pinned("test", target, "f" * 64)
            self.assertEqual(fetch.call_count, 2)
        self.assertEqual(target.read_bytes(), data)

    @unittest.skipUnless(LAUNCHER.is_file(), "build the x64 launcher first")
    def test_launcher_rejects_bad_options_and_checks_without_starting(self):
        for args, code in ((["--profile", "-1"], 2), (["--profile", "4xyz"], 2),
                           (["--profile", "1000"], 2), (["--check"], 1)):
            with self.subTest(args=args):
                result = subprocess.run([LAUNCHER, *args], cwd=self.root, timeout=10)
                self.assertEqual(result.returncode, code)
        self.assertFalse(list(self.root.iterdir()))

    @unittest.skipUnless(LAUNCHER.is_file(), "build the x64 examples first")
    def test_x64_examples(self):
        for name, service, enabled in (("load_remover", "loading", False), ("fps_unlock", "pacing", True)):
            with self.subTest(name=name):
                root = OUT / "mml/mods" / name
                manifest = json.loads((root / "mod.json").read_bytes())
                self.assertEqual(manifest["id"], name)
                self.assertEqual(manifest["builds"], [hf1.lab.X64])
                self.assertIs(manifest["enabled"], enabled)
                self.assertIn(service + "_policy", manifest["requires_sdk"])
                self.assertIn(service + "_state", manifest["requires_sdk"])
                defaults = json.loads((root / "config.json").read_bytes())
                self.assertTrue(all(c["key"] in defaults for c in manifest["settings"]["controls"]))
                exports = hf1.lab.pe((root / manifest["entry"]).read_bytes(), hf1.lab.X64, name)
                self.assertTrue({b"mml_mod_api", b"mml_mod_load", b"mml_mod_unload"} <= exports)


if __name__ == "__main__":
    unittest.main()
