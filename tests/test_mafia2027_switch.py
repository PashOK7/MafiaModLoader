"""Check the portable renderer selector with inert fixtures, without the game."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


SOURCE = Path(__file__).resolve().parents[1] / "tools/pack/mafia2027-mods.cmd"


@unittest.skipUnless(os.name == "nt", "Windows desktop entry point")
class SwitchTest(unittest.TestCase):
    def test_check_only(self):
        for isolated in (False, True):
            with self.subTest(isolated=isolated):
                self.check_layout(isolated)

    def check_layout(self, isolated):
        with tempfile.TemporaryDirectory(prefix="MML & space ") as temp:
            root = Path(temp)
            base = root
            if isolated:
                base = root / "MML64"
                base.mkdir()
                (root / "mml").mkdir()
                (root / "mml/engine.json").write_bytes(b"retail")
            cmd = base / "Play.cmd"
            cmd.write_bytes(SOURCE.read_text("ascii").replace("\n", "\r\n").encode("ascii"))
            game = "Mafia64ModsGame.exe"
            (root / "A1.dta").write_bytes(b"fixture")
            body = b"inert fixture"
            digest = hashlib.sha256(body).hexdigest()
            (root / game).write_bytes(body)

            def check(ok):
                result = subprocess.run([os.environ["COMSPEC"], "/d", "/c", cmd.name, "--check"],
                                        cwd=base, stdin=subprocess.DEVNULL, capture_output=True, timeout=20)
                self.assertEqual(result.returncode == 0, ok, result)
                return result.stdout

            # Missing stock files must fail without creating mml.
            mml = base / "mml"
            check(False)
            self.assertFalse(mml.exists())
            runtime = mml / "runtime/mafia-re-x64"
            runtime.mkdir(parents=True)
            check(False)
            files = {f"Mml{name}.dll": digest for name in ("Engine", "D3D8", "D3D9")}
            manifest = dict(schema=1, build="mafia-re-x64", files=files,
                            discovery=dict(modules=dict(game=game), images={game: digest}))
            (mml / "engine.json").write_text(json.dumps(manifest), "ascii")
            (mml / "launcher.json").write_text(json.dumps(dict(loose_files=True, preload_archives=False)), "ascii")
            for name in files:
                (runtime / name).write_bytes(body)
            self.assertIn(b"MmlD3D8.dll", check(True))
            (runtime / "MmlEngine.dll").rename(runtime / "missing")
            check(False)
            mml.rename(base / "mml.off")
            check(False)
            self.assertFalse(mml.exists())
            if isolated:
                self.assertEqual((root / "mml/engine.json").read_bytes(), b"retail")


if __name__ == "__main__":
    unittest.main()
