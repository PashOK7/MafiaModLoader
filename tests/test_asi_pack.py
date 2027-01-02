"""Check the mixed-folder update policy using only inert PE fixtures."""
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import pack_asi as pa


def fixture(machine=0x8664):
    image = bytearray(256)
    image[:2] = b"MZ"
    struct.pack_into("<I", image, 60, 128)
    struct.pack_into("<4sH", image, 128, b"PE\0\0", machine)
    struct.pack_into("<H", image, 150, 0x2000)
    return bytes(image) + b"InitializeASI\0"


class Packages(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.out = self.root / "build"
        self.out.mkdir()
        (self.out / "dinput8.dll").write_bytes(fixture())
        (self.out / "license").write_bytes(b"license")
        (self.out / "MafiaModLoader64.asi").write_bytes(fixture())
        self.user = {pa.UPSCALE + "config.json": b'{"method": 2}', pa.UPSCALE + "mod.json": b'{"enabled":true}',
                     "mml/mods/other/settings.json": b"private", "mml/launcher.json": b'{"profile":5}'}
        self.files = {key: fixture() for key in pa.OWNED} | self.user
        self.files.update({pa.RUNTIME + f"MmlD3D{n}.dll": fixture() for n in (8, 9)})
        marker = {"schema": 1, "build": "mafia-re-x64", "discovery": {"modules": {"game": "Mafia64ModsGame.exe"}},
                  "files": {Path(k).name: pa.sha(v) for k, v in self.files.items() if k.startswith(pa.RUNTIME)},
                  "payload": {k: pa.sha(v) for k, v in self.files.items()}}
        self.files[pa.MARKER] = pa.encode(marker)
        self.new = {key: fixture() + b"new" for key in pa.OWNED}
        for key, data in self.new.items():
            dest = self.out / (Path(key).name if key == pa.ENGINE else key)
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)
        self.archive = self.root / "base.zip"
        blob = pa.pack({pa.PREFIX + k: v for k, v in self.files.items()})
        self.archive.write_bytes(blob)
        overrides = patch.multiple(pa, UAL=self.out, OUT=self.out, BASE_SHA=pa.sha(blob),
                                   UAL_SHA=pa.sha(fixture()), LICENSE_SHA=pa.sha(b"license"))
        overrides.start()
        self.addCleanup(overrides.stop)

    def test_update_is_disjoint_from_other_mods_and_overrides(self):
        core = pa.portable(self.archive, with_asi=False)
        self.assertEqual({pa.PREFIX + k for k in pa.OWNED | {pa.MARKER}},
                         {k for k in core if not k.endswith(".txt")})
        update = pa.portable(self.archive)
        self.assertFalse(any(k.startswith("mml/") or k.endswith((".exe", ".cmd", "/mod.json", "/config.json"))
                             for k in update))
        self.assertEqual(update["winmm.ini"], b"[GlobalSets]\r\nLoadExtraPlugins=MML64\\mml\\MafiaModLoader64.asi\r\n")
        self.assertNotIn(pa.PREFIX + "mml/launcher.json", update)
        installed = self.files | {k[len(pa.PREFIX):]: v for k, v in update.items() if k.startswith(pa.PREFIX)}
        pa.check_inventory(installed)
        for k, v in self.user.items():
            self.assertEqual(installed[k], v)
        for k, v in self.new.items():
            self.assertEqual(installed[k], v)
        full = pa.portable(self.archive, full=True)
        manifest = json.loads(full[pa.PREFIX + pa.UPSCALE + "mod.json"])
        self.assertTrue(manifest["enabled"])
        controls = manifest["settings"]["sections"][0]["controls"]
        self.assertIn("fsr_version", {control["key"] for control in controls})
        self.assertEqual(json.loads(full[pa.PREFIX + pa.UPSCALE + "config.json"]), {"method": 2, "fsr_version": 0})
        pa.check_inventory({k[len(pa.PREFIX):]: v for k, v in full.items() if k.startswith(pa.PREFIX)})
        with zipfile.ZipFile(io.BytesIO(pa.pack(update))) as z:
            self.assertEqual(set(z.namelist()), set(update))
        self.assertIn(b"LoadExtraPlugins=mml\\", pa.addon()["winmm.ini"])

    def test_rejects_mismatches_and_wrong_architecture(self):
        other = self.root / "other.zip"
        other.write_bytes(b"unknown base")
        with self.assertRaises(ValueError):
            pa.portable(other)
        with self.assertRaises(ValueError):
            pa.incremental(self.files, self.new | {pa.CLIENT: fixture(0x14c)})
        with self.assertRaises(ValueError):
            pa.incremental(self.files, self.new | self.user)
        with self.assertRaises(ValueError):
            pa.incremental(self.files | {pa.ENGINE: fixture() + b"changed"}, self.new)
        with patch.object(pa, "UAL_SHA", "incorrect"):
            with self.assertRaises(ValueError):
                pa.addon()
        for files in ({"../game.exe": b""}, {"Game.exe": b"", "game.exe": b""}, {"a\\b": b""}):
            with self.assertRaises(ValueError):
                pa.pack(files)
        with self.assertRaises(ValueError):
            pa.write(self.archive, self.user)


if __name__ == "__main__":
    unittest.main()
