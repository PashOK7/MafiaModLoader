"""Offline integration of the native callback port with the real stdio MCP.

Build ports/ for Win32 and x64 in build/ports-{Win32,x64}, Release, and mml-mcp.
Every process and manifest below lives in an isolated throwaway directory. No
game or GPU is used. Run python -B tests/test_engine_port.py.
"""
from contextlib import ExitStack, contextmanager
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

import mcp_smoke

ROOT = Path(mcp_smoke.ROOT)
BUILD = ROOT / "build"
sys.path.insert(0, str(ROOT / "tools"))
import gen_methods
ARCHES = {"Win32": ("mafia-re-x86", 4), "x64": ("mafia-re-x64", 8)}


def binaries(arch):
    return BUILD / ("ports-" + arch) / "out" / "Release"


def rust_mod(arch):
    cpu = "x86_64" if arch == "x64" else "i686"
    return BUILD / "engine-rust" / (cpu + "-pc-windows-msvc") / "release" / "hello_rust.dll"


class Port:
    recovery_fixture = False

    def __init__(self, folder, arch):
        self.folder = folder
        self.build, self.width = ARCHES[arch]
        self.mml = folder / "mml"
        self.mods = self.mml / "mods"
        self.out = binaries(arch)
        self.bridge = self.mml / "bridge.json"
        self.arch = arch
        self.executable = "EngineStandIn.exe"
        self.world = False
        self.source_rw = None
        self.environment = {}
        self.original = {}
        self.client = None

    def add(self, name, dll=None, **extra):
        path = self.mods / name
        path.mkdir(parents=True)
        if dll is None:
            dll = self.out / "EngineProbe.dll"
        shutil.copyfile(dll, path / dll.name)
        manifest = {"id": name, "entry": dll.name, "builds": [self.build], **extra}
        if manifest["builds"] is None:
            del manifest["builds"]
        data = json.dumps(manifest).encode()
        with (path / "mod.json").open("xb") as f:
            f.write(data)
        self.original[name] = data

    def prepare(self):
        self.folder.mkdir()
        (self.folder / "savegame").mkdir()
        for name in (self.executable, "MmlEngine.dll"):
            shutil.copyfile(self.out / name, self.folder / name)
        if self.executable == "EngineStandIn.exe":
            for name in ("rw_data.dll", "LS3DF.dll"):
                source = self.source_rw if name == "rw_data.dll" and self.source_rw else self.out / "fixture" / name
                shutil.copyfile(source, self.folder / name)
        shutil.copytree(self.out / "mml/mods/hello_c", self.mods / "hello_c")
        self.add("hello_rust", dll=rust_mod(self.arch))
        self.add("provider", load_order=5, requires_sdk=["post", "service_find"], requires_events=["FRAME"])
        with (self.mods / "provider" / "config.json").open("xb") as f:
            f.write(b'{"sample":{"level":2.5}}')
        self.add("consumer", load_order=10)
        self.add("old", builds=["1.0", "1.2"])
        self.add("implicit", builds=None)
        self.add("graphics", gfx=True)
        self.add("sidecar", entry64="wrong.dll")
        if self.world:
            for name in ("world_marker", "puppet", "orbit_cam", "bounty", "tally", "dusk"):
                sample = json.loads((ROOT / f"mods/examples/{name}/mod.json").read_text())
                self.add(name, dll=self.out / f"mml/mods/{name}/{name}.dll",
                         requires_sdk=sample["requires_sdk"], requires_events=sample["requires_events"])
            with (self.mods / "bounty/config.json").open("xb") as file:
                file.write(b'{"regen":0}')
            side = binaries("x64") / "mml"
            shutil.copytree(side / "sidecar", self.mml / "sidecar")
            shutil.copytree(side / "mods/hello_side", self.mods / "hello_side")
            with (self.mods / "hello_side/mod.json").open("xb") as file:
                file.write(json.dumps(dict(id="hello_side", entry64="x64/hello_side.dll", builds=[self.build])).encode())
            self.add("paired", entry64="x64/EngineSideProbe.dll", requires_sdk=["channel_open", "channel_wait"])
            dest = self.mods / "paired/x64"
            dest.mkdir()
            shutil.copyfile(binaries("x64") / "EngineSideProbe.dll", dest / "EngineSideProbe.dll")
            self.add("badhalf", entry64="../paired/x64/EngineSideProbe.dll")
        for order, mod, value in ((15, "underlay", b"Under"), (20, "datafiles", b"Mod")):
            path = self.mods / mod
            (path / "files/Maps").mkdir(parents=True)
            content = dict(id=mod, type="files", builds=[self.build], load_order=order)
            with (path / "mod.json").open("xb") as file:
                file.write(json.dumps(content).encode())
            with (path / "files/Maps/sample.bmp").open("xb") as file:
                file.write(value)
        if self.world:
            folder = self.mods / "datafiles/files/Models"
            folder.mkdir()
            dummy = b"4DS\0\x1d\0" + bytes(10) + b"\x01\0\x06" + bytes(43) + b"\x04Axis\0" + bytes(24)
            for name, blob in (("port-test", dummy), ("broken", dummy[:-2])):
                with (folder / (name + ".4ds")).open("xb") as file:
                    file.write(blob)
        (self.folder / "Maps").mkdir()
        with (self.folder / "Maps/sample.bmp").open("xb") as file:
            file.write(b"Game")
        with (self.folder / "Maps/sample_1.565").open("xb") as file:
            file.write(b"Cache")
        self.add("incompatible", requires_sdk=["gfx_pass", "no_such_function"], requires_events=["VIEW_WORLD"])
        self.add("unknown_event", requires_events=["NO_SUCH_EVENT"])
        self.add("traversal", entry="../consumer/EngineProbe.dll")
        other = "x64" if self.arch == "Win32" else "Win32"
        self.add("wrongarch", dll=binaries(other) / "EngineProbe.dll")
        self.add("other", builds=[ARCHES[other][0]])

    def call(self, method, *, fail=False, **params):
        ok, result = self.client.tool("call", {"method": method, "params": params})
        if fail == ok:
            raise AssertionError(f"{self.build} {method} {params}: {ok}, {result[:500]}")
        return result if fail else json.loads(result)

    @contextmanager
    def running(self, present, *, crash=False):
        self.prepare()
        args = [self.folder / self.executable] + (["--present"] if present else ["--world"] if self.world else [])
        with subprocess.Popen(args, cwd=self.folder, env=os.environ | self.environment,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW) as proc:
            self.pid = proc.pid
            self.input = proc.stdin
            try:
                deadline = time.monotonic() + 10
                while time.monotonic() < deadline:
                    if proc.poll() is not None:
                        raise RuntimeError(f"{self.build} startup exit {proc.returncode}")
                    try:
                        self.info = json.loads(self.bridge.read_text(encoding="utf-8"))
                        if self.info["pid"] == self.pid:
                            break
                    except (OSError, json.JSONDecodeError, KeyError):
                        pass
                    time.sleep(.02)
                else:
                    raise AssertionError("no engine bridge")
                self.address, self.target, *extra = [int(x, 16) for x in proc.stdout.readline().split()]
                if self.executable == "EngineStandIn.exe":
                    self.watched, = extra
                elif extra:
                    raise ValueError(f"unexpected pointer fields for {self.executable}")
                with patch.object(mcp_smoke, "HARNESS", str(self.folder)):
                    self.client = mcp_smoke.Client()
                yield self
                if crash:
                    proc.communicate(b"!", timeout=15)
                    if proc.returncode != 0xc0000005:
                        raise AssertionError(f"expected unhandled fixture exception, got {proc.returncode}")
            finally:
                try:
                    # Deliberately keep the authenticated MCP connection open.
                    try:
                        if proc.poll() is None:
                            _, err = proc.communicate(b"q", timeout=6)
                        else:
                            _, err = proc.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.communicate()
                        raise AssertionError("shutdown stalled with a connected client")
                    if proc.returncode and not crash:
                        raise AssertionError(f"{self.arch} exit {proc.returncode}: {err[:300]}")
                finally:
                    if self.client:
                        self.client.close()
                        for pipe in (self.client.p.stdout, self.client.p.stderr):
                            pipe.close()
            if not crash and (self.bridge.exists() or list((self.mml / "live").glob("*"))):
                raise AssertionError(f"{self.arch} left a bridge or a live mod after stop")


class EngineTest(unittest.TestCase):
    def check_engine(self, port, present):
        call = port.call
        ping = call("ping")
        state = call("engine.state")
        ok, message = port.client.tool("game_status")
        self.assertTrue(ok, message)
        status = json.loads(message)
        self.assertEqual(status["engine"]["build"], port.build)
        self.assertEqual(status["ping"]["pid"], port.pid)
        before = {p.name for p in port.mods.iterdir()}
        ok, message = port.client.tool("deploy", {"mods": ["hello_c"]})
        self.assertFalse(ok, message)
        self.assertIn("retail deploy refused", message)
        self.assertEqual(before, {p.name for p in port.mods.iterdir()})
        self.assertFalse((port.folder / "MafiaModLoader.asi").exists())
        for info in (ping, port.info):
            self.assertEqual(info["pid"], port.pid)
            self.assertTrue(info["engine_port"])
            self.assertEqual(info["pointer_bytes"], port.width)
            self.assertEqual(info["build"], port.build)
        self.assertEqual(state["build"], port.build)
        self.assertEqual(state["adapter"], "present" if present else "callbacks")
        self.assertEqual(state["world"], port.world)
        self.assertEqual(state["draw"], port.world)
        self.assertEqual(state["input"], port.world)
        self.assertEqual(state["files"], port.world)
        api = call("sdk.capabilities")
        self.assertEqual(api["host_bytes"], state["host_bytes"])
        self.assertEqual(api["pointer_bytes"], port.width)
        self.assertEqual(api["build"], port.build)
        self.assertIn("post", api["functions"])
        # No stand-in advertises the complete driver binding.
        for member in ("car_gearbox_state", "car_gearbox_set", "car_gearbox_provider"):
            self.assertNotIn(member, api["functions"])
        for member in ("key_code", "key_down", "key_pressed", "action_slot", "action_held", "action_pressed", "hotkey"):
            self.assertEqual(member in api["functions"], port.world, member)
        if port.world:
            actions = call("input.actions")
            self.assertEqual(len(actions), 60)
            self.assertEqual(actions[1], dict(slot=1, action="Forwards", binding="secondary", device="key",
                                              code=17, bound_to="W", held=0.75, pressed=0))
            self.assertEqual(call("input.state")["keys_down"], ["W"])
            self.assertEqual(call("provider.input"), [2, 1, 3, 6, 1, 1, 0])
        else:
            self.assertIn("no input bindings", call("input.actions", fail=True))
        self.assertIn("config_set", api["functions"])
        for name in ("hook", "unhook", "hook_mid", "mem_write", "code_patch"):
            self.assertIn(name, api["functions"])
        device = port.world or port.executable == "EngineDxvkStandIn.exe"
        self.assertEqual(state["device"], device)
        self.assertEqual(state["render"], port.world)
        for event in ("PRESENT", "DEVICE_RESET_BEGIN", "DEVICE_RESET_END"):
            self.assertEqual(event in api["events"], device, event)
        for event in ("RENDER_BEGIN", "RENDER_WORLD", "RENDER_END"):
            self.assertEqual(event in api["events"], port.world, event)
        self.assertEqual("render_device" in api["functions"], device)
        for name in ("gfx_pass", "gfx_state", "camera_project", "camera_provider", "action_capture", "key_capture", "camera_action_send"):
            self.assertEqual(name in api["functions"], port.world, name)
        self.assertNotIn("scene_atmosphere", api["functions"])
        self.assertNotIn("gfx_ui", api["functions"])
        raster = call("render.state")
        self.assertEqual(raster["device"], device)
        self.assertEqual(raster["hooked"], port.world)
        self.assertFalse(raster["lost"] or raster["resetting"])
        if port.world:
            self.assertEqual(call("provider.graphics"), [2, 2, 2, 2, 1, 1, 2, 0])
            self.assertEqual(raster["camera"]["eye"], [10, 20, 30])
            self.assertEqual(raster["camera"]["width"], 1920)
            self.assertEqual(raster["renders"], 2)
            self.assertEqual(raster["stage1"], 2)
            self.assertEqual(raster["state_capture_failures"], 1)
        elif device:
            self.assertTrue(raster["d3d9"] and raster["presents"])
            self.assertEqual(raster["state_capture_failures"], 0)
            counts = call("provider.graphics")
            self.assertEqual(counts[:6], [0, 0, 0, 1, 1, 0])
            self.assertGreater(counts[6], 0)
            self.assertEqual(counts[7], 0)
        self.assertEqual("MISSION_TICK" in api["events"], not present)
        self.assertEqual(state["saves"], port.world)
        for name in ("timer_add", "interact_remove"):
            self.assertEqual(name in api["functions"], not present)
        for name in ("zone_add", "zone_watch", "save_get", "save_dir", "profile_saves", "world_ray", "world_sweep",
                     "world_shapes", "world_water", "material_name"):
            self.assertEqual(name in api["functions"], port.world)
        for event in ("HUMAN_DIED", "VEHICLE_ENTERED", "VEHICLE_LEFT", "HUMAN_FELL", "MONEY_CHANGED",
                      "ITEM_GAINED", "ITEM_LOST", "HUMAN_HIT", "HUMAN_CREATED", "ACTOR_DESTROYED",
                      "SHOT", "EXPLOSION", "CAR_EXPLODED"):
            self.assertEqual(event in api["events"], port.world)
        self.assertEqual("draw_text" in api["functions"], port.world)
        self.assertEqual("file_add" in api["functions"], port.world)
        self.assertEqual("FILE_CHANGED" in api["events"], port.world)
        for name in ("frame_world", "human_items", "item_ammo_capacity", "give_item", "item_id", "item_ammo_set",
                     "human_take_item"):
            self.assertEqual(name in api["functions"], port.world)
        self.assertFalse(set(api["functions"]) & set(api["missing"]))
        self.assertFalse(set(api["events"]) & set(api["missing_events"]))
        self.assertEqual(api["functions"][-1], state["sdk_last"])
        self.assertEqual(call("draw.state")["hooked"], port.world)
        call("draw.picture", file="2sight.bmp", fail=True)
        if port.world:
            call("draw.text", x=100, y=50, size=20, text="\u041c\u0438\u0440", ms=60000)
            for filled in (True, False):
                call("draw.rect", x=100, y=50, w=25, h=15, filled=filled, ms=60000)
            call("draw.line", x0=100, y0=50, x1=125, y1=65, ms=60000)
            draw = call("draw.state")
            self.assertTrue(draw["under_menus"] and draw["passes"] and draw["drawn_last_pass"] >= 5, draw)
            self.assertEqual((draw["off"], draw["last_fault"]), ([], ""))
            self.assertEqual(call("draw.clear"), {"cleared": 4})
        else:
            self.assertIn("no draw bindings", call("draw.text", text="test", fail=True))
        for member in ("ragdoll_grip", "ragdoll_grip_provider", "car_drive_state" if port.world else "channel_wait"):
            self.assertIn(member, api["functions"])
        if port.world:
            people = call("humans.list")
            self.assertEqual(people["count"], 3)
            me, npc, other = people["humans"]
            self.assertEqual([x["player"] for x in (me, npc, other)], [True, False, False])
            self.assertEqual(me["pos"], [12.5, -3, 8])
            self.assertEqual(me["model"], "Tommy")
            self.assertEqual(call("player")["vehicle"], {"actor": me["vehicle"], "type": 4})
            nearby = call("world.near", at=[0, 0, 0], type=4)
            self.assertEqual(nearby["count"], 3)
            self.check_zones(port, me, nearby["actors"])
            self.assertEqual(call("model.file", actor="player")["4ds"], r"Models\port-test.4ds")
            self.assertEqual([x["name"] for x in nearby["actors"]], ["parked", "radar", "taxi"])
            self.assertEqual(nearby["actors"][2]["actor"], me["vehicle"])
            self.assertEqual(call("world.near", at="car", radius=0)["count"], 1)
            closest = call("world.near", max=1)
            self.assertEqual(closest["count"], 6)
            self.assertEqual([x["actor"] for x in closest["actors"]], [me["actor"]])
            self.assertEqual(call("world.near", at=npc["actor"], type=4, radius=4)["count"], 1)
            for bad in ([1, 2], "0x1", "unknown"):
                call("world.near", at=bad, fail=True)
            self.assertEqual(call("world.items", query="coLT")["count"], 2)
            self.assertEqual(call("world.items", query="thompson")["items"][0]["kind"], "firearm")
            for bad in (0, -1, 5, "colt", "missing"):
                call("world.give", item=bad, fail=True)
            for bad in ("0x1", me["vehicle"]):
                call("world.give", actor=bad, item=1, fail=True)
                call("human.items", actor=bad, fail=True)
            self.assertEqual(call("human.items")["items"], [])
            self.assertEqual(call("world.give", item="THOMP")["reserve"], 100)
            self.assertEqual(call("world.give", weapon=1, loaded=2)["loaded"], 2)
            for bad in (-1, 1, 7, 11, 12):
                call("human.ammo", slot=bad, loaded=3, fail=True)
            inv = call("human.ammo", slot=6, reserve=42)["items"]
            self.assertEqual([(i["where"], i["loaded"], i["reserve"]) for i in inv],
                             [("hand", 2, 28), ("coat", 50, 42)])
            call("human.take", item="1911", fail=True)  # all digits refer to a numeric id
            self.assertEqual(call("human.take", item="Colt 1911")["items"], inv[1:])
            self.assertEqual(call("human.take", item=2)["items"], [])
            call("human.take", item=2, fail=True)
            self.assertEqual(call("human.health")["max"], 150)
            for bad in (npc["actor"], me["vehicle"], "0x1", "0x10000000000000000"):
                call("human.health", actor=bad, set=1, fail=True)
            call("human.health", set=0, fail=True)
            self.assertEqual(call("human.health", actor=me["actor"], set=999)["health"], 150)
            self.assertEqual(call("human.health", set=75)["health"], 75)
            self.assertEqual(call("state.money"), dict(money=100, shown=True))
            call("state.money", set=2**32, fail=True)
            self.assertEqual(call("state.money", set=120)["money"], 120)
            self.assertEqual(call("state.money", add=4)["money"], 124)
            self.assertEqual(call("provider.world"), dict(total=3, first=1, x=12.5, health=75,
                                                         max=150, money=124, stale_rejected=1))
            self.check_state_events(port, me)
            self.check_combat(port, me, other["actor"])
        else:
            for name in ("humans.list", "state.money", "human.health", "world.near", "human.items", "world.items"):
                self.assertIn("no scene bindings", call(name, fail=True))
        self.assertTrue(state["frames"] > 0 and state["callbacks"] > 0)
        self.assertEqual(state["sidecar"], port.world)
        self.assertTrue(state["mem_write"] and state["hooks"])
        self.assertFalse(state["graphics"])
        self.assertEqual(state["missions"], not present)
        self.assertEqual(state["pause"], not present)
        self.assertEqual(state["mission"], "" if present else "second")
        self.assertEqual(call("provider.status")["mission"], state["mission_state"])
        self.assertEqual(call("provider.status")["value"], 2.5)
        opt = dict(mod="provider", key="sample.level")
        setting = call("config.set", value=7, **opt)
        self.assertEqual(setting["default"], 2.5)
        self.assertEqual(call("config.get", **opt)["value"], 7)
        self.assertEqual(call("provider.status")["value"], 7)
        self.assertEqual(call("provider.status")["configured"], 1)
        self.assertEqual(call("consumer.status")["configured"], 0)
        self.assertEqual(Path(setting["files"]["changes"]), port.mml / "data/provider/config.json")
        call("config.get", mod="missing", fail=True)
        self.assertEqual(state["mission_ticks"] > 0, not present)
        commands = call("commands.list")
        names = {r["name"] for r in commands}
        documented = gen_methods.rows("engine")
        self.assertEqual([(r["name"], r["thread"], r["params"], r["result"])
                          for r in commands if r["owner"] == "host"], documented)
        self.assertTrue(any(m["name"] == "MmlEngine.dll" for m in call("modules")))
        self.assertEqual(call("addr.describe", addr=hex(port.address))["abs"], port.address)
        self.assertTrue(call("log.tail", lines=8))
        self.assertTrue({"engine.state", "hello_c.status", "mem.read", "mod.reload"} <= names)
        for method in ("hooks.list", "patches.list"):
            self.assertIn(method, names)
            self.assertIsInstance(call(method), list)
        for method in ("mem.write", "native.call", "tap", "mod.deploy"):
            self.assertNotIn(method, names)
            call(method, fail=True)
        # No script VM on this stand-in. The shared protocol still documents it.
        self.assertIn("script.run", names)
        self.assertNotIn("script_run", api["functions"])
        self.assertNotIn("SCRIPT_DEBUG_TEXT", api["events"])
        call("script.run", code="end", fail=True)
        mods = {m["id"]: m for m in call("mods.list")}
        expected_mods = {"hello_c", "hello_rust", "provider", "consumer"}
        file_mods = {"underlay", "datafiles"}
        if port.world:
            expected_mods |= file_mods | {"graphics", "hello_side", "paired", "world_marker", "puppet", "orbit_cam", "bounty", "tally", "dusk"}
            marker = call("world_marker.status")
            self.assertEqual(marker["drawn"], 2)
            self.assertEqual(marker["at"], [4, 5.2, 10])
            self.assertEqual(marker["viewport"], [1920, 1080])
            self.assertEqual(marker["eye"], [10, 20, 30])
            self.check_watch(port)
            self.check_lights(port)
            self.check_cars(port)
            self.check_collision(port)
            self.check_skeleton(port)
            self.check_camera(port)
            self.assertIn("entry64", mods["badhalf"]["error"])
            self.check_sidecar(port)
            self.check_files(port)
        else:
            for mod in file_mods:
                self.assertIn("no file bindings", mods[mod]["error"])
            self.assertIn("world rendering callbacks", mods["graphics"]["error"])
            call("mod.load", fail=True, id="graphics")
            self.assertIn("no file bindings", call("files.list", fail=True))
            self.assertIn("no file bindings", call("files.game", fail=True))
        self.assertEqual({k for k, m in mods.items() if m["loaded"]}, expected_mods, mods)
        self.assertEqual(mods["provider"]["requires_events"], ["FRAME"])
        self.assertEqual(mods["provider"]["requires_sdk"], ["post", "service_find"])
        self.assertIn("no_such_function, MML_EVENT_VIEW_WORLD", mods["incompatible"]["error"])
        self.assertEqual("gfx_pass" in mods["incompatible"]["error"], not port.world)
        self.assertIn("MML_EVENT_NO_SUCH_EVENT", mods["unknown_event"]["error"])
        for name in ("implicit", "sidecar", "traversal", "wrongarch", "other", "old",
                     "incompatible", "unknown_event"):
            self.assertTrue(mods[name]["error"], name)
            call("mod.load", fail=True, id=name)
        event_types = [e["type"] for e in call("events.since")["events"]
                       if e["type"].startswith(("MISSION_", "GAME_"))]
        expected = ["MISSION_OPEN", "MISSION_LOADED", "GAME_PAUSED", "GAME_RESUMED",
                    "MISSION_CLOSE", "MISSION_OPEN", "MISSION_LOADED"]
        self.assertEqual(event_types, [] if present else expected)
        s = call("provider.status")
        self.assertEqual([s["posted"], s["version"], s["self"], s["thread"]], [1, 2, 1, state["game_thread"]])
        self.assertEqual(bool(s["missions"]), not present)
        self.assertEqual(s["ticks"] > 0, not present)
        self.assertEqual(call("consumer.status")["version"], 2)
        if port.width == 8:
            self.assertGreater(port.target, 0xffffffff)
        else:
            call("mem.read", fail=True, addr=hex(port.address + 2**32), size=4)
        p = call("mem.read", addr=hex(port.address), size=port.width * 2, **{"as": "ptr"})
        self.assertEqual(p["abs"], port.address)
        self.assertEqual(p["value"], [f"0x{port.target:0{port.width * 2}X}", "0x" + "0" * (port.width * 2)])
        old = call("hello_c.status")
        self.assertEqual(old["game"], port.build)
        self.assertEqual(old["loads"], 1)
        call("mod.reload", id="hello_c", times=5)
        again = call("hello_c.status")
        self.assertGreater(again["frames"], old["frames"])
        self.assertEqual(again["mission_ticks"] > old["mission_ticks"], not present)
        self.assertEqual(again["loads"], 6)
        rust = call("hello_rust.status")
        self.assertEqual((rust["game"], rust["mission"], rust["loads"]), (port.build, state["mission"], 1))
        self.assertGreater(rust["frames"], 0)
        self.assertEqual(rust["mission_ticks"] > 0, not present)
        self.assertIn("actor spawning", call("hello_rust.spawn", fail=True))
        call("mod.reload", id="hello_rust", times=3)
        last = call("hello_rust.status")
        self.assertEqual(last["loads"], 4)
        self.assertGreater(last["frames"], rust["frames"])
        call("mod.unload", id="provider")
        if port.world:
            self.assertFalse(any(h["mod"] == "provider" for h in call("input.state")["hotkeys"]))
        self.assertEqual(call("consumer.status")["version"], 0)
        call("provider.status", fail=True)
        call("mod.load", id="provider")
        self.assertEqual(call("provider.status")["value"], 7)
        self.assertEqual(call("config.set", value=None, **opt)["value"], 2.5)
        self.assertEqual(call("provider.status")["value"], 2.5)
        self.assertEqual(call("consumer.status")["version"], 2)
        self.assertGreaterEqual(call("consumer.status")["changes"], 2)
        call("mod.reload", id="*")
        self.assertEqual(call("hello_c.status")["loads"], 7)
        self.assertEqual(call("hello_rust.status")["loads"], 5)
        self.assertEqual(call("provider.status")["posted"], 1)
        if port.world:
            self.assertEqual(sum(h["mod"] == "provider" for h in call("input.state")["hotkeys"]), 2)
        call("provider.fault", fail=True)
        if port.world:
            self.assertFalse(any(h["mod"] == "provider" for h in call("input.state")["hotkeys"]))
        self.assertEqual(call("consumer.status")["version"], 0)
        fault = call("events.since", types="MOD_FAULTED")["events"][-1]["data"]
        self.assertEqual((fault["name"], fault["exception"]), ("provider", "E0137010"))
        self.assertTrue(fault["stack"])
        self.assertGreater(call("hello_c.status")["frames"], again["frames"])
        # Scan retains reload state. A broken/removed manifest may never reuse its old opt-in.
        path = port.mods / "consumer" / "mod.json"
        self.assertEqual(path.read_bytes(), port.original["consumer"])
        path.write_bytes(b"{")
        call("mod.reload", fail=True, id="consumer")
        self.assertEqual(path.read_bytes(), b"{")
        path.unlink()
        call("mod.load", fail=True, id="consumer")
        with path.open("xb") as f:
            f.write(port.original["consumer"])
        call("mods.rescan")
        self.assertEqual(call("consumer.status")["posted"], 1)

    def check_sidecar(self, port):
        call = port.call

        def ready():
            until = time.monotonic() + 6
            while time.monotonic() < until:
                state = call("sidecar.state")
                if {"hello_side.status", "hello_side.player", "paired.exchange"} <= {
                        c["name"] for c in state["commands"]}:
                    counts = call("hello_side.status")
                    if counts["frames"] and counts["ticks"]:
                        self.assertEqual(counts["pointer_bits"], 64)
                        return state["pid"]
                time.sleep(.02)
            self.fail(state)

        pid = ready()
        self.assertNotEqual(pid, port.pid)
        live = port.mml / "live64"
        if port.recovery_fixture:
            self.assertFalse(port.old.parent.exists())
            self.assertFalse(port.partial.parent.exists())
            self.assertTrue(port.locked.exists())
            port.hold.close()
            directory, = live.glob(f"paired_{pid}_*")
            self.assertEqual((directory / "assets/file.bin").read_bytes(), b"required")
            self.assertFalse((directory / "test.PDB").exists())
            self.assertFalse((directory / "test.dll.before-update").exists())
            self.assertTrue((port.mods / "paired/x64/test.PDB").exists())
        self.assertEqual(call("hello_side.player"), call("player"))
        self.assertEqual(call("player")["pos"], [12.5, -3, 8])
        for step in range(3):
            if step == 1:
                call("mod.reload", id="paired")
                self.assertEqual(ready(), pid)
            if step == 2:
                active, = live.glob(f"paired_{pid}_*")
                call("sidecar.restart")
                self.assertNotEqual(ready(), pid)
                self.assertFalse(active.exists())
                if port.recovery_fixture:
                    self.assertFalse(port.locked.parent.exists())
            self.assertTrue(call("paired.exchange"))
            self.assertTrue(call("paired.answer"))
        self.assertEqual(call("hello_side.player")["health"], 75)
        call("mod.unload", id="hello_side")
        call("hello_side.status", fail=True)
        call("mod.load", id="hello_side")
        ready()

    def check_files(self, port):
        call = port.call
        path = "maps/Sample.bmp"
        model = call("model.file", actor="car")
        self.assertEqual(model["file"], r"Models\port-test.i3d")
        self.assertEqual(model["4ds"], r"Models\port-test.4ds")
        self.assertEqual(len(model["frame"]), 2 + 2 * port.width)
        self.assertEqual(call("model.file", frame=model["frame"]), model)
        doc = call("model.info", file=model["file"])
        self.assertEqual(doc["nodes"], [dict(index=0, name="Axis", type=6, parent=-1)])
        self.assertFalse(doc["materials"])
        self.assertIn("ends early", call("model.info", file="broken", fail=True))
        call("model.info", file="missing", fail=True)
        names = call("files.game", match="mAps/Sam?le.bmp")
        self.assertEqual(names["count"], 1)
        self.assertEqual(names["files"][0]["from"], "datafiles")
        row = call("files.list", name="sample.bmp")["files"][0]
        self.assertEqual((row["mod"], row["over"]), ("datafiles", ["underlay"]))
        self.assertGreaterEqual(row["opens"], 2)  # executable and second importer
        self.assertEqual(call("files.which", name=path)["game_size"], 4)
        self.assertEqual(call("files.read", name=path)["text"], "Mod")
        self.assertEqual(call("files.read", name=path, game=True)["text"], "Game")
        saved = "maps/sample_1.565"
        self.assertIn("hidden_for", call("files.which", name=saved))
        self.assertEqual(call("files.read", name=saved, game=True)["text"], "Cache")
        call("files.read", name=saved, fail=True)
        self.assertEqual(call("files.read", name=path, offset=1, size=1)["text"], "o")
        self.assertTrue(call("files.read", name="maps/test.bin")["text"].startswith("{"))
        call("files.read", name="../outside.bmp", fail=True)
        call("mod.unload", id="datafiles")
        self.assertEqual(call("files.read", name=path)["text"], "Under")
        call("mod.unload", id="underlay")
        self.assertEqual(call("files.read", name=path)["text"], "Game")
        self.assertEqual(call("files.read", name=saved)["text"], "Cache")
        call("mod.load", id="datafiles")
        call("mod.load", id="underlay")
        self.assertEqual(call("files.read", name=path)["text"], "Mod")
        self.assertTrue(call("events.since", types="FILE_CHANGED")["events"])
        installed = port.mods / "datafiles/files/Maps/sample.bmp"
        self.assertEqual(installed.read_bytes(), b"Mod")
        with installed.with_suffix(".update").open("xb") as f:
            f.write(b"Changed")
        self.assertEqual(installed.read_bytes(), b"Mod")
        installed.with_suffix(".update").replace(installed)
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            if call("files.list", name="sample.bmp")["files"][0]["size"] == 7:
                break
            time.sleep(.04)
        else:
            self.fail("no file change notification")
        self.assertEqual(call("files.read", name=path)["text"], "Changed")

    def check_watch(self, port):
        call = port.call
        frame = f"0x{port.watched:0{port.width * 2}X}"
        self.assertIn("readable", call("frame.watch", frame=hex((1 << (8 * port.width)) - 2), fail=True))
        self.assertEqual(call("frame.watch", frame=frame)["refs"], 1)
        self.assertFalse(call("frame.watch", frame=frame, clear=True)["watched"])
        self.assertEqual(call("frames.watched")["frames"], [])
        for _ in range(2):
            self.assertEqual(call("frame.watch", frame=frame)["frame"], frame)
        self.assertEqual(call("frames.watched")["frames"], [{"frame": frame, "by": ["bridge"]}])
        counts = call("frames.watched", limit=0, bridge=True)
        self.assertEqual((counts["frames"], counts["total"]), ([], 1))
        port.input.write(b"F")
        port.input.flush()
        deadline = time.monotonic() + 2
        while call("frames.watched")["frames"]:
            self.assertLess(time.monotonic(), deadline)
        events = call("events.since", types="FRAME_RELEASED")["events"]
        self.assertEqual([e["data"]["frame"] for e in events], [frame])

    def check_cars(self, port):
        c = port.call
        car = c("player")["vehicle"]["actor"]
        snap = c("car")
        self.assertEqual(snap["car"], car)
        self.assertEqual((snap["which"], snap["rpm"], snap["rpm_max"]), ("driven", 2100, 5760))
        self.assertEqual((snap["gear"], snap["gear_effective"], snap["clutch"]), (3, 2, .25))
        self.assertEqual((snap["steering"], snap["engine_health"], snap["mass"]), (-.5, .5, 1038))
        self.assertEqual([w["material"] for w in snap["wheels"]], [21, 11, -1])
        self.assertEqual([w["on_ground"] for w in snap["wheels"]], [True, True, False])
        self.assertEqual(snap["wheels"][0]["point"], [1, 0, 3])
        self.assertEqual(c("car", car=car)["which"], "given")
        c("car", car="player", fail=True)
        c("vehicle.body", car="0x1", velocity=[1, 2, 3], fail=True)
        c("vehicle.body", pos=[3, 2, 1], turn=[1, 2], fail=True)
        self.assertEqual(c("vehicle.body")["pos"], [1, 2, 3])
        edit = c("vehicle.body", car=car, pos=[5, 6, 8], velocity=[3, 4, 0], turn=[0, .5, 0])
        self.assertEqual(edit["pos"], [5, 6, 8])
        self.assertEqual(c("car")["body"]["angular_velocity"], [0, .5, 0])
        self.assertEqual(c("car")["velocity"], [3, 4, 0])

    def check_collision(self, port):
        call = port.call
        p = {"from": [4, 6, 10], "to": [4, -3, 10]}
        car = call("player")["vehicle"]["actor"]
        shapes = call("world.shapes", radius=18, native_triangles=True)
        self.assertEqual(shapes["count"], 2)  # duplicates in both grids
        ground, body = shapes["shapes"]
        self.assertEqual(ground["plane"], [0, -1, 0, 0])
        self.assertEqual(ground["normal"], [0, 1, 0])
        self.assertEqual(ground["material"], "Street")
        self.assertEqual(body["actor"], car)
        self.assertEqual(body["classes"], "0x00000201")
        self.assertEqual(body["center"], [4, 2, 10])
        self.assertEqual(body["radius"], 1)
        self.assertEqual(call("world.shapes", radius=18, no_cars=True)["count"], 1)
        # Clip just the outer edge. The sphere keeps its elevation, while
        # the pole extends through a query well above the level.
        for kind, center, radius, y in (("sphere", [-23, -4, -22], .75, -4),
                                        ("pole", [-26, 0, -24], .5, 37)):
            with self.subTest(shape=kind):
                edge = [center[0] + radius, y, center[2]]
                found = call("world.shapes", what="static", at=edge, radius=.05)
                self.assertEqual(found["kinds"], {kind: 1})
                shape, = found["shapes"]
                self.assertEqual(shape["center"], center)
                self.assertEqual(shape["radius"], radius)
                edge[0] += .1
                self.assertEqual(call("world.shapes", what="static", at=edge, radius=.05)["count"], 0)
        for op, extra in (("world.ray", 0), ("world.sweep", .25)):
            args = p | {"radius": .25}
            self.assertEqual(call(op, **args)["actor"], car)
            self.assertEqual(call(op, **args, ignore="car")["pos"], [4, extra, 10])
            self.assertFalse(call(op, **args, what="moving", no_cars=True)["hit"])
            self.assertEqual(call(op, **args, what="static")["surface"], 1)
            bad = args | {"from": [99, 6, 10]}
            self.assertIn("faulted", call(op, **bad, ignore=car, fail=True))
            self.assertEqual(call(op, **args)["pos"], [4, 3 + extra, 10])

    def check_lights(self, port):
        call = port.call
        status = call("dusk.status")
        self.assertEqual(status["tinted"], 3)
        self.assertEqual(status["to_sun"], [0, 1, 0])
        self.assertEqual(status["sun_color"], [1.2, .528, .168])
        call("mod.reload", id="dusk")
        self.assertEqual(call("dusk.status"), status)
        call("mod.unload", id="dusk")
        scene = call("lights.list", rescan=True)
        self.assertEqual(scene["kinds"], dict(directional=1, ambient=2))
        self.assertEqual([round(x, 6) for x in scene["sun"]["ambient"]], [.2, .3, .4])
        self.assertEqual([round(x, 6) for x in scene["sun"]["seen"]], [.6, 0, .8])
        self.assertEqual([round(x, 6) for x in scene["sun"]["color"]], [2, 1.6, .8])
        sky = scene["lights"][1]["light"]
        for count in (2, 3):
            port.input.write(b"L")
            port.input.flush()
            deadline = time.monotonic() + 2
            while call("lights.list")["count"] != count:
                self.assertLess(time.monotonic(), deadline)
            if count == 2:
                call("light.set", light=sky, on=False, fail=True)
                self.assertEqual(call("lights.list")["sun"]["flares"], 1)
        sun = scene["lights"][0]["light"]
        call("light.set", light="0x1", on=False, fail=True)
        self.assertFalse(call("light.set", light=sun, on=False, **{"range": [3, 4]})["on"])
        self.assertEqual(len(call("lights.list", type="directional")["lights"]), 0)
        self.assertEqual(call("light.set", light=sun, on=True)["range"], [3, 4])
        call("mod.load", id="dusk")
        self.assertEqual(call("dusk.status"), status)

    def check_skeleton(self, port):
        call = port.call
        me = call("player")["address"]
        bones = {b["name"]: b for b in call("human.skeleton")["bones"]}
        self.assertEqual(len(bones), 20)
        self.assertIsNone(bones["r_thigh"]["frame"])
        self.assertEqual(bones["neck"]["world_pos"], [0, 1.7, 0])
        self.assertEqual(call("puppet.status")["posed"], 2)
        call("puppet.target", actor="0x10000000000000000", fail=True)
        call("puppet.target", actor=me)
        call("puppet.mode", mode="tpose")
        call("human.pose", bones={"neck": {"pos": [1, 2, 3]}, "r_thigh": {"pos": [0, 1, 2]}}, fail=True)
        call("human.pose", bones={"neck": {"rot": [0, 0, 0, 0]}}, fail=True)
        self.assertEqual(call("human.pose")["poses_held"], 0)
        pose = call("human.pose", bones={"neck": {"pos": [1, 2, 3], "rot": [0, 2, 0, 0]}})
        self.assertEqual(pose["poses_held"], 1)
        port.input.write(b"R")
        port.input.flush()
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline and call("puppet.status")["posed"] == 2:
            time.sleep(.02)
        self.assertEqual(call("puppet.status")["posed"], 3)
        posed = {b["name"]: b for b in call("human.skeleton", actor=me)["bones"]}
        self.assertEqual(posed["neck"]["world_pos"], [1, 2, 3])
        self.assertEqual(posed["neck"]["rot"], [0, 1, 0, 0])
        self.assertEqual(posed["r_elbow"]["rot"], [1, 0, 0, 0])
        self.assertEqual(call("human.pose", clear=True)["poses_held"], 0)

    def check_camera(self, port):
        call = port.call

        def draw():
            count = call("render.state")["renders"]
            port.input.write(b"R")
            port.input.flush()
            deadline = time.monotonic() + 2
            while time.monotonic() < deadline and call("render.state")["renders"] == count:
                time.sleep(.02)
            self.assertEqual(call("render.state")["renders"], count + 1)
            return call("camera.state")

        def controls(command):
            port.input.write(command)
            port.input.flush()
            # A render request drains after the input-only step.
            draw()
            self.assertEqual(call("input.actions")[1]["held"], .75)

        call("input.seq", steps=[dict(action="Fire", frames=1), dict(action="invalid")], fail=True)
        self.assertFalse(call("input.state")["holds"])
        seq = call("input.seq", steps=[dict(action="Fire", frames=2, value=.875), dict(key="F2", frames=2)])
        self.assertEqual((seq[0]["slot"], seq[1]["dik"]), (12, 0x3c))
        controls(b"HJN")
        self.assertFalse(call("input.state")["holds"])
        self.assertAlmostEqual(call("input.act", turn=2, frames=1)["value"], .0139626, places=6)
        controls(b"T")
        self.assertEqual(call("input.release")["released"], 1)
        self.assertEqual(call("input.text", text="Ab")["keys"], 3)
        self.assertEqual(call("input.release")["released"], 3)
        call("input.capture", key="W")
        captures = call("input.capture", action="Forwards")["captures"]
        self.assertEqual({c.get("slot") for c in captures}, {None, 0, 1})
        controls(b"K")
        self.assertFalse(call("input.capture", all=True, on=False)["captures"])
        controls(b"N")
        call("camera.set", eye=[0, "x", 1], at=[0, 0, 1], fail=True)
        call("camera.set", follow="0xffff00", fail=True)
        call("orbit_cam.on", on=True)
        previous = call("camera.state")["frames_overridden"]
        state = draw()
        self.assertEqual(state["override"], "orbit_cam")
        self.assertEqual(state["frames_overridden"], previous + 1)
        self.assertEqual(state["last"], "drawn")
        call("provider.camera", mode="enable")
        state = draw()
        self.assertEqual((state["active_provider"], state["providers"]), ("provider", [{"mod": "provider", "priority": 5}]))
        self.assertTrue(all(c["camera_active"] for c in call("input.state")["captures"]))
        self.assertTrue(call("provider.camera", mode="send"))
        port.input.write(b"SA")
        port.input.flush()
        call("input.capture", action="Forwards")
        self.assertFalse(call("provider.camera", mode="send"))
        call("input.capture", all=True, on=False)
        held = call("camera.set", follow="player")
        self.assertEqual(int(held["follow"], 16), int(call("player")["address"], 16))
        self.assertEqual(held["eye"], [12.5, 1., -6.])
        self.assertEqual(draw()["override"], "the bridge (camera.set)")
        self.assertFalse(call("provider.camera", mode="send"))
        port.input.write(b"N")
        port.input.flush()
        call("camera.release")
        call("provider.camera", mode="decline")
        state = draw()
        self.assertEqual(state["active_provider"], "none")
        self.assertEqual(state["frames_overridden"], previous + 4)
        self.assertGreater(state["declined"], 0)
        call("provider.camera", mode="remove")
        self.assertFalse(call("input.state")["captures"])
        call("camera.set", eye=[2, 0, -3], at=[0, 0, 0], near=1.25)
        state = draw()
        self.assertEqual(state["frames_overridden"], previous + 4)
        self.assertIn("fault", state["last"])
        self.assertFalse(state["providers"])
        call("camera.release")
        self.assertEqual(draw()["frames_overridden"], previous + 5)
        call("orbit_cam.on", on=False)
        self.assertEqual(draw()["frames_overridden"], previous + 5)
        self.assertEqual(call("provider.graphics")[-1], 0)

    def check_pair(self, present):
        with tempfile.TemporaryDirectory(prefix="port-check-", dir=BUILD) as tmp, ExitStack() as stack:
            pair = [stack.enter_context(Port(Path(tmp) / arch, arch).running(present)) for arch in ARCHES]
            self.assertNotEqual(pair[0].info["port"], pair[1].info["port"])
            for port in pair:
                with self.subTest(build=port.build):
                    self.check_engine(port, present)

    def test_callbacks(self):
        self.check_pair(False)

    def test_crash(self):
        for arch, (build, size) in ARCHES.items():
            with self.subTest(arch=arch), tempfile.TemporaryDirectory(dir=BUILD) as tmp:
                port = Port(Path(tmp) / arch, arch)
                with port.running(False, crash=True):
                    self.assertTrue(port.call("crash.filter")["installed"])
                    self.assertTrue(port.call("where"))
                with patch.object(mcp_smoke, "HARNESS", str(port.folder)):
                    client = mcp_smoke.Client()
                try:
                    ok, data = client.tool("crash_triage", {"details": True})
                    self.assertTrue(ok, data[:400])
                    crash = json.loads(data)["crash"]
                    self.assertEqual(int(crash["access"]["address"], 16), port.target)
                    ok, data = client.tool("crash_inspect")
                    self.assertTrue(ok, data[:400])
                    dump = json.loads(data)
                    self.assertEqual(dump["pointer_bytes"], size)
                    self.assertEqual(int(dump["access"]["address"], 16), port.target)
                    self.assertIn("rip" if size == 8 else "eip", dump["registers"])
                    self.assertIn("+0x", dump["at"])
                    self.assertTrue(any("EngineStandIn.exe" in frame for frame in dump["stack_scan"]))
                    if size == 8:
                        self.assertGreater(int(dump["registers"]["rip"], 16), 0xffffffff)
                    report, = (port.mml / "crash").glob("*.json")
                    self.assertEqual(json.loads(report.read_bytes())["build"], build)
                finally:
                    client.close()
                    client.p.stdout.close()
                    client.p.stderr.close()

    def test_present_only(self):
        self.check_pair(True)

    def test_discovery(self):
        for arch in ARCHES:
            with self.subTest(arch=arch):
                subprocess.run([binaries(arch) / "MmlDiscoveryTest.exe"], cwd=BUILD, timeout=10,
                               check=True, creationflags=subprocess.CREATE_NO_WINDOW)

    def test_upscaler_selection_and_gpu_lifetime(self):
        for arch in ARCHES:
            with self.subTest(arch=arch):
                subprocess.run([binaries(arch) / "EngineUpscalerTest.exe"], cwd=BUILD, timeout=10,
                               check=True, creationflags=subprocess.CREATE_NO_WINDOW)

    def test_driver_transmission(self):
        for arch in ARCHES:
            with self.subTest(arch=arch):
                subprocess.run([binaries(arch) / "EngineGearboxTest.exe"], cwd=BUILD, timeout=10,
                               check=True, creationflags=subprocess.CREATE_NO_WINDOW)

    def test_feedback_manager(self):
        subprocess.run([binaries("x64") / "EngineFeedbackTest.exe"], cwd=BUILD, timeout=10,
                       check=True, creationflags=subprocess.CREATE_NO_WINDOW)

    def test_skin_pose_failure(self):
        subprocess.run([binaries("x64") / "EngineSkinTest.exe"], cwd=BUILD, timeout=10,
                       check=True, creationflags=subprocess.CREATE_NO_WINDOW)

    def test_hf1_callbacks(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
            port = Port(Path(tmp) / "hf1", "x64")
            port.executable = "EngineHf1StandIn.exe"
            with port.running(False):
                self.check_engine(port, False)

    @unittest.skipUnless((BUILD / "mafia-re-embedded/rw_data/rw_data.dll").is_file(), "local source build required")
    def test_source_file_layer(self):
        # The locally built VC6 reader, synthetic assets and no game executable.
        with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
            port = Port(Path(tmp) / "port-\u2603-\u8a66", "Win32")
            port.world = True
            port.source_rw = BUILD / "mafia-re-embedded/rw_data/rw_data.dll"
            with port.running(False):
                self.check_engine(port, False)

    def check_combat(self, port, me, target):
        call = port.call
        hit = lambda **p: call("human.hit", actor=target, attacker="player", **p)
        self.assertEqual(call("hits.state")["filters"], ["provider"])
        self.assertEqual(call("bounty.status")["kills"], 0)
        self.assertEqual(call("human.invulnerable", actor=target, on=True)["held_by"], ["bridge"])
        self.assertTrue(hit(damage=500)["alive"])
        self.assertFalse(call("events.since", types="HUMAN_HIT")["events"])
        port.input.write(b"X")
        port.input.flush()
        deadline = time.monotonic() + 2
        while not call("events.since", types="HUMAN_CREATED")["events"] and time.monotonic() < deadline:
            time.sleep(.02)
        life = call("events.since", types="ACTOR_DESTROYED,HUMAN_CREATED")["events"]
        self.assertEqual([(e["type"], e["data"]["actor"]) for e in life],
                         [("ACTOR_DESTROYED", target), ("HUMAN_CREATED", target)])
        self.assertFalse(call("human.invulnerable", actor=target)["invulnerable"])
        call("human.hit", actor="car", fail=True)
        call("human.hit", actor="0x1", fail=True)
        call("human.hit", actor=target, attacker="0x1", fail=True)
        hit(type=42, damage=10, part=2, pos=[1, 2, 3], dir=[4, 5, 6])
        hit(type=88, damage=200)
        hit(type=86, damage=2)
        self.assertEqual(call("human.health", actor=target)["health"], 80)
        call("hits.take", actor=target, ms=60000)
        hit(damage=300)
        self.assertEqual(call("hits.state")["bridge_takes"][0]["taken"], 1)
        call("hits.take", clear=True)
        self.assertFalse(hit(damage=110)["alive"])
        events = [e["data"] for e in call("events.since", types="HUMAN_HIT")["events"]]
        self.assertEqual([x["damage"] for x in events], [5, 200, 3, 2, 300, 110])
        self.assertEqual([i for i, v in enumerate(events) if v.get("taken")], [1, 4])
        self.assertEqual(events[0]["pos"], [1, 2, 3])
        self.assertEqual(events[0]["dir"], [4, 5, 6])
        self.assertTrue(events[-1]["killed"])
        # A hit is reported inside the call. Alive transitions are polled
        # at the end of the mission tick, after an IPC reply can arrive.
        deadline = time.monotonic() + 2
        deaths = call("events.since", types="HUMAN_DIED")["events"]
        while len(deaths) < 2 and time.monotonic() < deadline:
            time.sleep(.02)
            deaths = call("events.since", types="HUMAN_DIED")["events"]
        self.assertEqual(len(deaths), 2)
        self.assertEqual(deaths[-1]["data"]["killer"], me["actor"])
        self.assertEqual(call("tally.status"), dict(shots=1, explosions=1, cars=1, deaths=2, kills=1, rides=0))
        status = call("bounty.status")
        self.assertEqual((status["kills"], status["paid"], status["money"]), (1, 50, 174))

    def check_state_events(self, port, me):
        port.input.write(b"V")
        port.input.flush()
        def changes(types):
            return [(e["type"], e["data"]) for e in port.call("events.since", types=types)["events"]]
        deadline = time.monotonic() + 2
        while not changes("HUMAN_DIED") and time.monotonic() < deadline:
            time.sleep(.02)
        self.assertEqual(len(changes("HUMAN_DIED")), 1)
        effects = changes("SHOT,EXPLOSION,CAR_EXPLODED")
        self.assertEqual([x[0] for x in effects], ["SHOT", "EXPLOSION", "CAR_EXPLODED"])
        shot, boom, car = (x[1] for x in effects)
        self.assertEqual([shot[k] for k in ("actor", "pos", "dir", "damage", "shots")],
                         [me["actor"], [4,5,6], [1,2,3], 100, 8])
        self.assertEqual([boom[k] for k in ("actor", "pos", "radius", "damage")],
                         [me["vehicle"], [8,9,10], 9, 250])
        self.assertEqual(car["actor"], me["vehicle"])
        self.assertEqual([(x["speed"], x["height"]) for _, x in changes("HUMAN_FELL")], [(9, 4)])
        self.assertEqual([(t, x["vehicle"]) for t, x in changes("VEHICLE_ENTERED,VEHICLE_LEFT")],
                         [("VEHICLE_ENTERED", me["vehicle"]), ("VEHICLE_LEFT", me["vehicle"])])
        self.assertEqual([(x["money"], x["change"]) for _, x in changes("MONEY_CHANGED")], [(120, 20), (124, 4)])
        self.assertEqual([(x["name"], x["count"], x["rounds"]) for _, x in changes("ITEM_GAINED,ITEM_LOST")],
                         [("Thompson 1928", 1, 150), ("Colt 1911", 1, 30),
                          ("Colt 1911", -1, -30), ("Thompson 1928", -1, -92)])

    def check_zones(self, port, me, cars):
        call = port.call
        call("timer.add", ms=0, fail=True)
        call("use.add", label="No native registry in this fixture", fail=True)
        for params in ({"radius": -2}, {"on": "0x1"}, {"who": "0x1"}, {"on": "player", "bone": "absent"}):
            call("zone.add", fail=True, **params)
        serial = call("events.since")["latest"]
        zone = call("zone.add", on="player", who="people", radius=.05)["id"]
        group = call("zone.add", at=[0, 0, 0], who="cars", radius=500)["id"]
        watched = call("zone.add", who=me["actor"])["id"]
        entries = {item["id"]: item for item in call("interact.list")["items"]}
        self.assertIn(me["actor"], entries[zone]["in"])
        self.assertCountEqual([c["actor"] for c in cars], entries[group]["in"])
        self.assertEqual([me["actor"]], entries[watched]["in"])
        events = call("events.since", seq=serial, types="ZONE_ENTERED")["events"]
        self.assertIn((watched, me["actor"]), [(e["data"]["id"], e["data"]["actor"]) for e in events])
        self.assertEqual(call("interact.remove", all=True)["removed"], 3)
        call("interact.remove", id=zone, fail=True)

    def check_timers(self, port):
        def pause(paused):
            port.input.write(b"P")
            port.input.flush()
            end = time.monotonic() + 2
            while time.monotonic() < end:
                if port.call("engine.state")["mission_state"] == (3 if paused else 2):
                    return
            self.fail("pause did not take effect")

        pause(True)
        call = port.call
        timer = call("timer.add", ms=30, repeat=True)["id"]
        once = call("timer.add", ms=10)["id"]
        for _ in range(5):
            self.assertEqual([x["left"] for x in call("interact.list")["items"]], [30, 10])
        pause(False)
        end = time.monotonic() + 2
        while time.monotonic() < end:
            items = call("interact.list")["items"]
            if len(items) == 1 and items[0]["fired"] >= 2:
                break
        else:
            self.fail("timers failed to resume")
        call("interact.remove", id=timer)
        fired = [r["data"]["id"] for r in call("events.since", types="TIMER")["events"]]
        self.assertGreaterEqual(fired.count(timer), 2)
        self.assertEqual(fired.count(once), 1)

    def check_saves(self, port):
        call = port.call
        state = call("save.state")
        self.assertEqual((state["profile"], state["slot"]), (7, 43))
        save = port.folder / "savegame" / "mafia007.599"
        payload = save.with_suffix(".599.mml")
        for path in (save, payload):
            with path.open("xb") as f:
                f.write(b"reserved")
            self.assertIn("holds a save", call("restore.save", name="point", fail=True))
            self.assertEqual(path.read_bytes(), b"reserved")
            path.unlink()
        call("save.put", key="item", value=port.build)
        call("save.put", key="color", scope="profile", value="blue")
        self.assertTrue(call("restore.save", name="point")["mods_state"])
        self.assertFalse(save.exists() or payload.exists())
        call("save.put", key="item", value="changed")
        call("save.put", key="color", scope="profile", value="green")
        serial = call("events.since")["latest"]
        call("timer.add", ms=60000, repeat=True)
        call("restore.load", name="point")
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            if call("events.since", types="RESTORE_LOADED", seq=serial)["events"]:
                break
        else:
            self.fail("no RESTORE_LOADED")
        self.assertEqual(call("save.get", key="item")["value"], port.build)
        self.assertEqual(call("save.get", key="color", scope="profile")["value"], "green")
        self.assertEqual(call("save.state")["slot"], 43)
        self.assertFalse(save.exists() or payload.exists())
        self.assertFalse(call("interact.list")["items"])
        call("restore.delete", name="point")

    def test_world(self):
        import _winapi

        class Fixture(Port):
            recovery_fixture = True

            def prepare(self):
                super().prepare()
                # Stand in for a previous helper that is no longer alive.
                with subprocess.Popen([sys.executable, "-B", "-c", "pass"]) as gone:
                    gone.wait()
                    old = gone.pid
                live = self.mml / "live64"

                def put(name, rel, content=b"test"):
                    file = live / name / rel
                    file.parent.mkdir(parents=True, exist_ok=True)
                    file.write_bytes(content)
                    return file

                self.old = put(f"dlss_nr_{old}_1", "dlss_nr.dll")
                put(self.old.parent.name, "dlss_nr.pdb")
                self.active = put(f"dlss_nr_{os.getpid()}_1", "dlss_nr.dll")
                self.other = put(f"notes_{old}_2", "notes.dll")
                put(self.other.parent.name, "personal.txt")
                self.unrelated = put(f"other_{old}_3", "wrong.dll")
                self.bad = put("dlss_nr_429496729600_1", "dlss_nr.dll")
                self.partial = put(f"paired_{old}_5", ".mml-live64-v1", b"")
                put(self.partial.parent.name, "nested/partial.tmp")
                self.locked = put(f"locked_{old}_1", "locked.dll")
                self.hold = self.locked.open("rb")
                self.outside = self.folder / "outside"
                self.outside.mkdir()
                (self.outside / "keep.dll").write_bytes(b"untouched")
                link = put(f"link_{old}_1", ".mml-live64-v1", b"")
                _winapi.CreateJunction(str(self.outside), str(link.parent / "junction"))
                _winapi.CreateJunction(str(self.outside), str(live / f"keep_{old}_1"))
                payload = self.mods / "paired/x64"
                (payload / "test.PDB").write_bytes(b"symbols")
                (payload / "test.dll.before-update").write_bytes(b"backup")
                (payload / "assets").mkdir()
                (payload / "assets/file.bin").write_bytes(b"required")
                (payload / "assets/file.bin").chmod(0o444)

        with tempfile.TemporaryDirectory(dir=BUILD) as tmp, ExitStack() as stack:
            pair = [Fixture(Path(tmp) / arch, arch) for arch in ARCHES]
            for port in pair:
                port.world = True
                stack.enter_context(port.running(False))
                stack.callback(port.hold.close)
            for port in pair:
                with self.subTest(build=port.build):
                    self.check_engine(port, False)
                    self.check_timers(port)
                    self.check_saves(port)
            stack.close()
            for port in pair:
                live = port.mml / "live64"
                self.assertFalse(list(live.glob("paired_*")))
                self.assertFalse(list(live.glob("hello_side_*")))
                for path in (port.active, port.other, port.unrelated, port.bad):
                    self.assertEqual(path.read_bytes(), b"test")
                self.assertEqual((port.outside / "keep.dll").read_bytes(), b"untouched")


if __name__ == "__main__":
    unittest.main(verbosity=2)
