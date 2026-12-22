"""Run the x64 frame source through the real DXVK D3D8 entry point.

Only the path check loads the production pair. For device calls a test
D3D9 is mandatory and is used only inside a disposable build directory.
"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

import test_engine_port as standin


class Delivery(standin.Port):
    def __init__(self, folder, pair):
        super().__init__(folder, "x64")
        self.pair = pair
        self.executable = "EngineDxvkStandIn.exe"

    def prepare(self):
        super().prepare()
        runtime = self.mml / "runtime" / self.build
        runtime.mkdir(parents=True)
        (self.folder / "MmlEngine.dll").rename(runtime / "MmlEngine.dll")
        self.assert_runtime(runtime)
        shutil.copyfile(self.pair / "MmlD3D8.dll", runtime / "MmlD3D8.dll")
        shutil.copyfile(self.out / "EngineProbeD3D9.dll", runtime / "MmlD3D9.dll")
        self.environment["MAFIA_RE_D3D8_X64"] = str(runtime / "MmlD3D8.dll")

    def assert_runtime(self, runtime):
        if (runtime / "MmlEngine.dll").read_bytes() != (self.pair / "MmlEngine.dll").read_bytes():
            raise AssertionError("rebuild the x64 frame adapter with this host")


class DxvkTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        output = subprocess.check_output([sys.executable, "-B", "tools/build_engine_dxvk.py", "--verify"],
                                         cwd=standin.ROOT)
        cls.pair = standin.ROOT / json.loads(output)["path"]

    def test_companion_paths(self):
        with tempfile.TemporaryDirectory(prefix="dxvk-path-", dir=standin.BUILD) as tmp:
            command = [standin.binaries("x64") / "EngineDxvkStandIn.exe", "--paths"]
            subprocess.run(command, cwd=tmp, timeout=10, check=True, creationflags=subprocess.CREATE_NO_WINDOW,
                           env=os.environ | {"MAFIA_RE_D3D8_X64": str(self.pair / "MmlD3D8.dll")})
            self.assertFalse((Path(tmp) / "mml/bridge.json").exists())

    def test_device(self):
        with tempfile.TemporaryDirectory(prefix="dxvk-frame-", dir=standin.BUILD) as tmp:
            with Delivery(Path(tmp) / "Mafia-RE-x64", self.pair).running(True) as port:
                standin.EngineTest().check_engine(port, True)


if __name__ == "__main__":
    unittest.main(verbosity=2)
