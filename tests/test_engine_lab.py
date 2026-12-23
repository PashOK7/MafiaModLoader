"""Isolated packaging, file identity, locking and interrupted update checks."""
import copy
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import engine_lab as lab

HF1_SOURCE = ROOT / "build/toiko-review-20261220/Toiko-Hf1.bin"


def put(file, content):
    file.parent.mkdir(parents=True, exist_ok=True)
    with file.open("xb") as f:
        f.write(content)


class Stage(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir=ROOT / "build")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.x86 = self.root / "source"
        self.x64 = self.root / "port/Mafia-RE-x64"
        self.game = self.root / "retail"
        self.player = self.root / "player"
        self.cfg = dict(game_dir=str(self.game),
                        labs={"1.2": str(self.game), lab.X86: str(self.x86), lab.X64: str(self.x64)},
                        players={"owner": dict(dir=str(self.player))})
        for asset in (self.game, self.player, self.x86, self.x64.parent):
            put(asset / "A1.dta", b"fixture")
        self.hashes = {}
        for folder in (self.x86, self.x64):
            for name in lab.HF1["images"]:
                data = name.encode("ascii")
                put(folder / name, data)
                self.hashes[name] = lab.sha(data)
        for obj in (patch.object(lab, "OUTPUT", self.root / "packages"),
                    patch.dict(lab.HF1, images=self.hashes)):
            obj.start()
            self.addCleanup(obj.stop)

    def bundle(self, build, data=b"one", extra=None):
        target = (lab.ADAPTER if build == lab.X64 else "") + "MmlEngine.dll"
        files = {target: data, "mml/mods/example/mod.json": b"{}" + data}
        files.update(extra or {})
        files[lab.MARKER] = lab.manifest(dict(schema=1, build=build, files=self.hashes,
                                               payload={k: lab.sha(v) for k, v in files.items()}))
        return files

    def test_sidecar_payload(self):
        for folder, build in ((self.x86, lab.X86), (self.x64, lab.X64)):
            key = "mml/sidecar/mml-sidecar64.exe"
            lab.stage(folder, self.bundle(build, extra={key: b"exe"}), build)
            self.assertEqual((folder / key).read_bytes(), b"exe")
            with self.assertRaisesRegex(ValueError, "not an MML payload"):
                lab.stage(folder, self.bundle(build, extra={"mml/sidecar/random.exe": b"exe"}), build)

    def test_win32_worker_payload(self):
        key = lab.COMPAT32
        lab.stage(self.x64, self.bundle(lab.X64, extra={key: b"exe"}), lab.X64)
        self.assertEqual((self.x64 / key).read_bytes(), b"exe")
        for folder, build, path in ((self.x86, lab.X86, key), (self.x64, lab.X64, "mml/compat32/other.exe")):
            with self.assertRaisesRegex(ValueError, "not an MML payload"):
                lab.stage(folder, self.bundle(build, extra={path: b"exe"}), build)

    def test_optional_mod_survives_core_refresh(self):
        for folder, build in ((self.x86, lab.X86), (self.x64, lab.X64)):
            key = "mml/mods/antialiasing/antialiasing.dll"
            lab.stage(folder, self.bundle(build, extra={key: b"first"}), build)
            core = self.bundle(build, b"two")
            marker = core[lab.MARKER]
            lab.stage(folder, core, build)
            self.assertEqual(core[lab.MARKER], marker)
            self.assertEqual((folder / key).read_bytes(), b"first")
            lab.stage(folder, self.bundle(build, b"two", {key: b"second"}), build)
            self.assertEqual((folder / key).read_bytes(), b"second")
            lab.install_one(folder, key, b"second", b"local")
            lab.stage(folder, self.bundle(build, b"three"), build)
            with self.assertRaisesRegex(ValueError, "local changes"):
                lab.stage(folder, self.bundle(build, b"three", {key: b"third"}), build)
            self.assertEqual((folder / key).read_bytes(), b"local")

    def test_isolation(self):
        self.assertEqual(lab.destination(self.cfg, lab.X64), self.x64)
        self.assertEqual(lab.destination(self.cfg, lab.X86), self.x86)
        for path in (self.game, self.player, self.game / "test", self.root):
            cfg = copy.deepcopy(self.cfg)
            cfg["labs"][lab.X86] = str(path)
            with self.assertRaises(ValueError):
                lab.destination(cfg, lab.X86)
        for name in ("other", "1.0", "1.2"):
            with self.assertRaises(ValueError):
                lab.destination(self.cfg, name)
        cfg = copy.deepcopy(self.cfg)
        cfg["players"]["owner"]["dir"] = str(self.x64.parent / "other_game")
        with self.assertRaisesRegex(ValueError, "isolated"):
            lab.destination(cfg, lab.X64)

    def test_registered_folder_with_local_or_parent_resources(self):
        alias = lab.X64 + "-test"
        folder = self.root / "isolated" / "Game files"
        folder.mkdir(parents=True)
        self.cfg["labs"][alias] = str(folder)
        with self.assertRaisesRegex(ValueError, "missing assets"):
            lab.destination(self.cfg, lab.X64, alias)
        put(folder.parent / "A1.dta", b"parent")
        self.assertEqual(lab.destination(self.cfg, lab.X64, alias), folder)
        self.cfg["players"]["owner"]["dir"] = str(folder.parent / "separate")
        with self.assertRaisesRegex(ValueError, "isolated"):
            lab.destination(self.cfg, lab.X64, alias)
        put(folder / "A1.dta", b"local")
        self.assertEqual(lab.destination(self.cfg, lab.X64, alias), folder)
        for build, key in [(lab.X86, alias), (lab.X64, "unknown"), (lab.X64, "1.2")]:
            with self.assertRaisesRegex(ValueError, "registered"):
                lab.destination(self.cfg, build, key)
        self.cfg["players"]["owner"]["dir"] = str(folder / "inside")
        with self.assertRaisesRegex(ValueError, "isolated"):
            lab.destination(self.cfg, lab.X64, alias)

    def test_discovery_chooses_exactly_one_local_game(self):
        folder = self.root / "candidates"
        for leaf in ("Old.exe", "Play.exe", "Utility.exe"):
            put(folder / leaf, b"example")

        def inspect(command, **kwargs):
            self.assertEqual(command[0], str(ROOT / "tools" / "engine_lab.py"))
            self.assertEqual(Path(command[-1]).parent, folder)
            name = Path(command[-1]).name
            ok = name != "Utility.exe"
            obj = dict(compatible=ok, machine="x86" if name == "Old.exe" else "x64",
                       modules=dict(game=name), detail="--detail" in command)
            return lab.subprocess.CompletedProcess(command, 0 if ok else 1, json.dumps(obj).encode())

        with patch.object(lab, "RESOLVER", ROOT / "tools" / "engine_lab.py"), \
                patch.object(lab.subprocess, "run", side_effect=inspect) as process:
            self.assertEqual(lab.discover(folder)["modules"]["game"], "Play.exe")
            with self.assertRaisesRegex(ValueError, "multiple compatible games, select --exe"):
                lab.discover(folder, machine=None)
            self.assertTrue(lab.discover(folder, "Old.exe", True, machine=None)["detail"])
            for name in ("Old.exe", "Utility.exe", "missing.exe"):
                with self.assertRaisesRegex(ValueError, "no compatible"):
                    lab.discover(folder, name)
            process.reset_mock()
            for name in ("", "file.dll", "../Play.exe", "..\\Play.exe", "C:Play.exe", "a:Play.exe"):
                with self.assertRaisesRegex(ValueError, "local executable"):
                    lab.discover(folder, name)
            process.assert_not_called()

    def test_resolved_identity_contains_no_locations_and_rechecks_files(self):
        name = "Another.exe"
        put(self.x64 / name, b"game")
        files = self.bundle(lab.X64)
        original = copy.deepcopy(files)
        report = dict(modules=dict(game=name, scene="Scene.dll"), music="native", save_dir="alternate",
                      images={name: lab.sha(b"game")}, locations={"one": 123}, lookup_us=2134)
        with patch.object(lab, "discover", return_value=report):
            with self.assertRaisesRegex(ValueError, "incomplete resolver identity"):
                lab.stage(self.x64, files, lab.X64, name)
            put(self.x64 / "Scene.dll", b"scene")
            report["images"]["Scene.dll"] = lab.sha(b"different")
            with self.assertRaisesRegex(ValueError, "unexpected Scene.dll"):
                lab.stage(self.x64, files, lab.X64, name)
            self.assertFalse((self.x64 / lab.MARKER).exists())
            report["images"]["Scene.dll"] = lab.sha(b"scene")
            lab.stage(self.x64, files, lab.X64, name)
        installed = json.loads((self.x64 / lab.MARKER).read_bytes())
        self.assertEqual(installed["discovery"], {key: report[key] for key in
                                                  ("modules", "images", "music", "save_dir")})
        self.assertEqual(files, original)
        with patch.object(lab, "discover", side_effect=AssertionError("unexpected discovery")):
            lab.stage(self.x64, original, lab.X64, "Game.exe")
        self.assertEqual((self.x64 / lab.MARKER).read_bytes(), original[lab.MARKER])

    def test_update_and_backup(self):
        for folder, build in ((self.x86, lab.X86), (self.x64, lab.X64)):
            first = self.bundle(build)
            second = self.bundle(build, b"two")
            lab.stage(folder, first, build)
            lab.stage(folder, first, build)
            lab.stage(folder, second, build)
            backup = lab.package(first, build + "-backup", check=True)
            self.assertEqual(backup.read_bytes(), lab.pack(dict(reversed(list(first.items())))))
            with zipfile.ZipFile(io.BytesIO(backup.read_bytes())) as z:
                self.assertEqual({name: z.read(name) for name in z.namelist()}, first)
            self.assertEqual({key: (folder / key).read_bytes() for key in second}, second)
            self.assertFalse(any(folder.rglob("*.mml-update")))
            self.assertEqual((folder / "Game.exe").read_bytes(), b"Game.exe")

    def test_active_session_and_changed_files(self):
        files = self.bundle(lab.X86)
        with lab.locked(self.x86):
            with self.assertRaisesRegex(OSError, "locked"):
                lab.stage(self.x86, files, lab.X86)
        lab.stage(self.x86, files, lab.X86)
        mod = self.x86 / "mml/mods/example/mod.json"
        self.assertEqual(mod.read_bytes(), files["mml/mods/example/mod.json"])
        with mod.open("ab") as f:
            f.write(b"local")
        with self.assertRaisesRegex(ValueError, "local changes"):
            lab.stage(self.x86, self.bundle(lab.X86, b"two"), lab.X86)
        self.assertTrue(mod.read_bytes().endswith(b"local"))
        self.assertEqual((self.x86 / "MmlEngine.dll").read_bytes(), b"one")

    def test_reject_unsafe_paths_and_content(self):
        for key in ("../out", "mml/mods/../../Game.exe", "mml/mods/. /a", "Game.exe",
                    "mml/mods/a:stream", "mml/mods/test\\a", "MMLENGINE.DLL"):
            with self.assertRaises(ValueError, msg=key):
                lab.stage(self.x86, self.bundle(lab.X86, extra={key: b"x"}), lab.X86)
        modified = self.bundle(lab.X86)
        modified["MmlEngine.dll"] = b"changed"
        with self.assertRaisesRegex(ValueError, "content"):
            lab.stage(self.x86, modified, lab.X86)
        self.assertFalse((self.x86 / "MmlEngine.dll").exists())
        self.assertEqual((self.x86 / "Game.exe").read_bytes(), b"Game.exe")

    def test_interrupted_update(self):
        original = lab.install_one
        for folder, build in ((self.x86, lab.X86), (self.x64, lab.X64)):
            first = self.bundle(build)
            second = self.bundle(build, b"two", {"mml/mods/new/item.bin": b"new"})
            lab.stage(folder, first, build)

            def fail_marker(folder, key, old, new):
                if key == lab.MARKER:
                    raise OSError("simulated write failure")
                return original(folder, key, old, new)

            with patch.object(lab, "install_one", side_effect=fail_marker):
                with self.assertRaisesRegex(OSError, "simulated"):
                    lab.stage(folder, second, build)
            self.assertEqual({key: (folder / key).read_bytes() for key in first}, first)
            self.assertFalse((folder / "mml/mods/new/item.bin").exists())
            lab.stage(folder, second, build)

    def test_wrong_lab(self):
        with self.assertRaisesRegex(ValueError, "wrong engine"):
            lab.stage(self.x64, self.bundle(lab.X86), lab.X64)
        put(self.x64 / "scripts/MafiaModLoader.asi", b"keep")
        with self.assertRaisesRegex(ValueError, "retail"):
            lab.stage(self.x64, self.bundle(lab.X64), lab.X64)
        self.assertEqual((self.x64 / "scripts/MafiaModLoader.asi").read_bytes(), b"keep")
        put(self.x86 / "MmlEngine.dll", b"unowned")
        with self.assertRaisesRegex(ValueError, "unowned"):
            lab.stage(self.x86, self.bundle(lab.X86), lab.X86)
        self.assertEqual((self.x86 / "MmlEngine.dll").read_bytes(), b"unowned")


class Entry(unittest.TestCase):
    log = """23:59:59.950 [test] menu.command 104 to the loadgame menu
00:00:00.140 [test] Hf1 load: first submission restore 185.125 ms
00:00:00.141 [test] Hf1 load: entry frames 1 ticks 1 input 1 second 0.000 ms worst 0.000 ms blocks 2 pending 0
00:00:00.320 [test] Hf1 load: entry frames 12 ticks 12 input 12 second 12.500 ms worst 20.250 ms blocks 2 pending 0
"""

    def setUp(self):
        with patch.object(sys, "path", [str(ROOT / "tests/game"), *sys.path]):
            import hf1_entry
        self.entry = hf1_entry
        self.row = dict(slot=460, mission="test", transition=dict(present_ms=185.125),
                        unresolved=0, in_place=False, no_player=False)

    def test_select_at_menu_age(self):
        now = self.entry.datetime.datetime(2026, 12, 22, 0, 0, 0, 200000)
        self.assertAlmostEqual(self.entry.selection_delay(86399900, 2.6, now), 2.3)
        self.assertEqual(self.entry.selection_delay(86399900, .2, now), 0)
        self.assertEqual(self.entry.selection_delay(100, 0, now), 0)

    def test_sweep_mode(self):
        import contextlib
        import io
        for options, tier in (([], "full"), (["--control-only"], "no-streaming"),
                              (["--control-only", "--baseline", "no-blocks"], "no-blocks")):
            with (
                patch.object(sys, "argv", ["hf1_entry", "--all", "--wait-control", "10", *options]),
                patch.dict(self.entry.os.environ),
                patch.object(self.entry.s, "visible", return_value=[45, 80]),
                patch.object(self.entry, "run", return_value={}) as run,
                patch.object(self.entry, "summary", return_value={}),
                contextlib.redirect_stdout(io.StringIO()),
            ):
                self.entry.main()
            self.assertEqual([x.args for x in run.call_args_list], [(45, tier, False, 1.2), (80, tier, False, 1.2)])
            self.assertTrue(all(x.kwargs["wait_control"] == 10 for x in run.call_args_list))

    def test_control(self):
        groups = self.entry.measure(self.log.replace("pending 0", "pending 0 geometry 937"), self.row)
        self.assertEqual((groups["first_geometry"], groups["last_geometry"]), (937, 937))
        r = self.entry.measure(self.log + "Hf1 load: input drive 176.750 ms tick 1 frame 185.125 ms "
                               "controlled 185.125 ms submissions 1", self.row)
        self.assertEqual((r["menu_input_ms"], r["menu_frame_ms"], r["menu_controlled_ms"]), (182, 190, 190))
        self.assertEqual((r["second_ms"], r["worst_ms"]), (12.5, 20.25))
        r = self.entry.measure(self.log + "Hf1 load: input walk 193.100 ms tick 2 frame 185.125 ms "
                               "controlled 197.625 ms submissions 2", self.row)
        self.assertEqual((r["menu_input_ms"], r["menu_frame_ms"], r["menu_controlled_ms"]), (198, 190, 202))

    def test_locked_clock(self):
        data = self.log.replace("blocks 2 pending 0\n", "blocks 2 pending 0 geometry 5 locked 0 saved 0\n")
        base = data.rstrip().rsplit("locked", 1)[0]
        late = "Hf1 load: input walk 290.250 ms tick 8 frame 185.125 ms controlled 298.000 ms submissions 8"
        row = self.entry.measure(base + "locked 6 saved 58\n" + late, self.row)
        self.assertEqual((row["locked_timers"], row["locked_saved_ms"]), (6, 58))
        combined = base.replace("12 ticks 12 input 12", "12 ticks 16 input 16")
        row = self.entry.measure(combined + "locked 6 saved 58 combined 4\n" +
                                 late.replace("submissions 8", "submissions 4"), self.row)
        self.assertEqual(row["locked_combined"], 4)
        with self.assertRaisesRegex(RuntimeError, "locked presentation"):
            self.entry.measure(base + "locked 6 saved 58 combined 4\n" + late, self.row)
        for invalid in ("locked 8 saved 12", "locked 5 saved 81", "locked 11 saved 40"):
            with self.assertRaises(RuntimeError):
                self.entry.measure(base + invalid + "\n" + late, self.row)

    def test_locked(self):
        r = self.entry.measure(self.log, self.row)
        self.assertEqual(r["menu_frame_ms"], 190)
        for key in ("path", "menu_input_ms", "input_ms", "controlled_ms", "menu_controlled_ms"):
            self.assertIsNone(r[key], key)

    def test_resident_reads(self):
        audit = self.log + "Hf1 RAM: 402 repeated, 402 checked, 0 mismatches\n"
        with self.assertRaisesRegex(RuntimeError, "no cursor checks"):
            self.entry.measure(audit, self.row)
        audit += "Hf1 archive cursor: 451 checked, 0 mismatches\nHf1 RAM: 77 early lights, 2601 bytes"
        trial = self.entry.measure(audit, self.row)
        self.assertEqual((trial["repeated_checked"], trial["cursor_checks"], trial["copied_lights"]), (402, 451, 77))
        with self.assertRaisesRegex(RuntimeError, "repeated reads"):
            self.entry.measure(audit.replace("402 checked", "401 checked"), self.row)
        with self.assertRaisesRegex(RuntimeError, "read cursor"):
            self.entry.measure(audit.replace("451 checked, 0", "451 checked, 1"), self.row)
        scene = self.log + "Hf1 scene cursor: 87 reads, 173 seeks, 524 bytes, 260 checked, 0 mismatches, 0 fallbacks"
        self.assertEqual(self.entry.measure(scene, self.row)["scene_checks"], 260)
        with self.assertRaisesRegex(RuntimeError, "scene cursor"):
            self.entry.measure(scene.replace("260 checked", "259 checked"), self.row)
        with self.assertRaisesRegex(RuntimeError, "scene cursor"):
            self.entry.measure(scene.replace("0 mismatches, 0 fallbacks", "1 mismatches, 0 fallbacks"), self.row)
        faces = self.log + "Hf1 load: triangle visits 99 unique 23 faces 24 compared 24 mismatches 0 1.335 ms"
        self.assertEqual(self.entry.measure(faces, self.row)["faces_checked"], 24)
        with self.assertRaisesRegex(RuntimeError, "triangles"):
            self.entry.measure(faces.replace("mismatches 0", "mismatches 1"), self.row)
        walk = self.log + "Hf1 load: frame walks 15 checked 15 matches 61 mismatches 0"
        self.assertEqual(self.entry.measure(walk, self.row)["walk_matches"], 61)
        with self.assertRaisesRegex(RuntimeError, "frame walk"):
            self.entry.measure(walk.replace("checked 15", "checked 14"), self.row)

    def test_vehicle_scope(self):
        state = ("Hf1 pose: 3 first car 1 2 3 velocity 4 5 6\n"
                 "Hf1 state: restored 0 pos 0 1 2 health 100 car 1 velocity 4 5 6 origin 1 2 3\n")
        base = self.entry.measure(self.log + state, self.row)
        fast = self.entry.measure(self.log + state + "Hf1 load: grid vehicles 1 rested 1 steps 22", self.row)
        base["immediate"] = fast["immediate"] = False
        self.assertEqual((fast["grid_cars"], fast["grid_rest"], fast["grid_steps"]), (1, 1, 22))
        cars = self.entry.measure(self.log + "Hf1 load: vehicle placeholders 2 matched 2", self.row)
        self.assertEqual(cars["placeholders"], 2)
        with self.assertRaisesRegex(RuntimeError, "unmatched saved vehicle"):
            self.entry.measure(self.log + "Hf1 load: vehicle placeholders 2 matched 1", self.row)
        self.entry.compare(base, fast)
        fast["poses"]["3 first car"][0][2] += .1
        with self.assertRaisesRegex(RuntimeError, "vehicle pose"):
            self.entry.compare(base, fast)
        with self.assertRaisesRegex(RuntimeError, "vehicle identities"):
            self.entry.compare(base, dict(fast, poses={}))

    def test_wait_for_control(self):
        from unittest.mock import Mock
        g = Mock()
        g.player.return_value = {"actor": "0x100000000"}
        g.call.side_effect = [{"value": [1]}, {"mission": "test"}]
        unlocked = self.log + "Hf1 load: input walk 601.200 ms tick 26 frame 185.125 ms controlled 615.125 ms submissions 26"
        with patch.object(self.entry.time, "sleep"):
            text, observed = self.entry.observe_control(g, self.log, lambda: unlocked, self.row, 10)
        self.assertEqual(g.call.call_args_list[0].kwargs["addr"], "0x100000d52")
        self.assertTrue(observed["initial_lock"])
        self.assertEqual(text, unlocked)
        self.assertEqual(self.entry.observe_control(None, unlocked, None, self.row, 1), (unlocked, None))
        self.assertEqual(self.entry.observe_control(None, self.log, None, dict(self.row, no_player=True), 1),
                         (self.log, None))
        locked = self.entry.measure(self.log, self.row)
        later = self.entry.measure(text, self.row)
        result = self.entry.summary([locked, later])
        self.assertEqual((result["frame"]["n"], result["input"]["n"], result["control_in_first"]), (2, 1, 0))
        self.assertEqual(result["controlled_frame"]["median"], 620)
        self.assertEqual(result["control_unobserved"], [460])

    def test_failure(self):
        for bad in (self.log * 2, self.log.replace("pending 0", "pending 1"),
                    self.log + "Hf1 load: index candidates 12/24 rebuilds 5 largest 22 checked 24 mismatches 1",
                    self.log + "Hf1 load: first lighting 30 queued 30 pending",
                    self.log + "Hf1 load: input drive 199.100 ms tick 1 frame 185.125 ms "
                               "controlled 185.125 ms submissions 1"):
            with self.assertRaises(RuntimeError):
                self.entry.measure(bad, self.row)


class Profiles(unittest.TestCase):
    def test_build_uses_generated_sources(self):
        import build_mafia_re as embedded
        folder = Path("private-overlay")
        lines = []
        for name in embedded.UNITS:
            if name.endswith(".cpp"):
                target = "ls3df" if name in embedded.LS3DF else "game"
                lines.append(f"build out: CXX_COMPILER__{target}_unscanned_RelWithDebInfo {(folder/name).as_posix()} || deps")
        rules = "\n".join(lines)
        embedded.verify_units(rules, folder)
        for name in ("ls3df/I3D/frames/I3d_portal.cpp", "WinMain.cpp"):
            with self.assertRaisesRegex(ValueError, "does not compile generated"):
                embedded.verify_units(rules.replace((folder/name).as_posix(), name), folder)

    @unittest.skipUnless(HF1_SOURCE.is_file(), "local Hf1 archive required")
    def test_hf1(self):
        data = lab.reviewed_images(HF1_SOURCE, Path(lab.config()["labs"]["1.2"]))
        lab.verify_readers(data, lab.X64)
        with lab.pefile.PE(data=data["LS3DF.dll"], fast_load=True) as image:
            ls = image.get_memory_mapped_image()
            ls_base = image.OPTIONAL_HEADER.ImageBase
        # A plausible looking address is insufficient. Verify the caller, the
        # object layout and the two DLL dispatch tables against the actual image.
        for group, field, reason in (
                ("draw", "scopeReticle", "scope site"), ("draw", "scopeVertices", "reticle geometry"),
                ("feedback", "start", "feedback start"), ("feedback", "effects", "feedback effects"),
                ("city", "deactivate", "city deactivate"), ("city", "cache", "city blocks"),
                ("propDynamics", "classes", "prop dispatch"), ("propDynamics", "step", "native prop step"),
                ("propDynamics", "spheres", "walking spheres"), ("propDynamics", "ejections", "debris call"),
                ("propDynamics", "magazine", "debris call"), ("propDynamics", "brassVoices", "impact voices"),
                ("propDynamics", "distance", "slide distance")):
            profile = copy.deepcopy(lab.HF1)
            if isinstance(profile[group][field], list):
                profile[group][field][0] = "0x1234"
            else:
                profile[group][field] = "0x1234"
            with self.subTest(group=group, field=field), self.assertRaisesRegex(ValueError, reason):
                lab.verify_profile(data["Game.exe"], profile)
        for group, field, reason in (("feedback", "device", "IJoy acquisition"),
                                     ("city", "lodQuality", "visual bounds")):
            profile = copy.deepcopy(lab.HF1)
            profile[group][field] = "0x1234"
            with patch.object(lab, "HF1", profile), self.assertRaisesRegex(ValueError, reason):
                lab.verify_readers(data, lab.X64)
        for check, key, positions in (
                (lab.verify_skin, "skin", (0x96808 + 39 * 8, 0x57d0c, 0x57acc, 0x58432, 0x6805a)),
                (lab.verify_collection, "collection", (0x655ee, 0x3a405, 0x3b0c3, 0x95050, 0x641d8))):
            for pos in positions:
                changed = bytearray(ls)
                changed[pos] ^= 1
                with self.subTest(group=key, pos=hex(pos)), self.assertRaisesRegex(ValueError, "Hf1"):
                    check(changed, ls_base, lab.HF1["render"][key])
        props = lab.HF1["loadLookup"]["props"]
        spec = copy.deepcopy(lab.HF1["ogg"])
        spec["initial"][0] = "0x1234"
        with self.assertRaisesRegex(ValueError, "Ogg initial"):
            lab.verify_music_prefix(ls, spec)
        for pos in (0x77a65, 0x77a90, 0x79464, 0x77b38, 0x78ec2, 0x78ee5):
            changed = bytearray(ls)
            changed[pos] ^= 1
            with self.assertRaisesRegex(ValueError, "Ogg stream"):
                lab.verify_music_prefix(changed, lab.HF1["ogg"])
        for field in lab.HF1["loadLookup"]["actorFrames"]:
            profile = copy.deepcopy(lab.HF1)
            profile["loadLookup"]["actorFrames"][field][0] = "0x1234"
            with self.assertRaisesRegex(ValueError, "prepared actor " + field):
                if field == "create":
                    with patch.object(lab, "HF1", profile):
                        lab.verify_readers(data, lab.X64)
                else:
                    lab.verify_profile(data["Game.exe"], profile)
        profile = copy.deepcopy(lab.HF1)
        profile["loadLookup"]["sceneFrame"][0] = "0x1234"
        with self.assertRaisesRegex(ValueError, "prepared scene model"):
            lab.verify_profile(data["Game.exe"], profile)
        for field in lab.HF1["loadLookup"]["placements"]:
            profile = copy.deepcopy(lab.HF1)
            profile["loadLookup"]["placements"][field][0] = "0x1234"
            with self.assertRaisesRegex(ValueError, "prepared placements " + field):
                lab.verify_profile(data["Game.exe"], profile)
        for field in props:
            profile = copy.deepcopy(lab.HF1)
            entries = profile["loadLookup"]["props"]
            if isinstance(entries[field], list):
                entries[field][0] = "0x1234"
            else:
                entries[field] = "0x1234"
            with self.assertRaisesRegex(ValueError, "prepared prop " + field):
                if field in ("create", "caller"):
                    lab.verify_profile(data["Game.exe"], profile)
                else:
                    lab.verify_props(ls, ls_base, entries)
        for pos in (0x927d8, 0x949b0, 0x1931c + 49, 0x35980, 0x2d938, 0x2db1d, 0x2d169,
                    0x75171, 0x75180, 0x75188, 0x97ff8, 0x97fa0, 0x71831, 0x6d124,
                    0x6ce12, 0x6d13a, 0x359cf, 0x35a0e, 0x356c2):
            changed = bytearray(ls)
            changed[pos] ^= 1
            with self.assertRaisesRegex(ValueError, "prepared prop"):
                lab.verify_props(changed, ls_base, props)
        block = lab.HF1["loadLookup"]["blockCopy"]
        for field in block:
            profile = copy.deepcopy(lab.HF1)
            profile["loadLookup"]["blockCopy"][field][0] = "0x1234"
            with self.assertRaisesRegex(ValueError, "block copy " + field):
                if field == "caller":
                    lab.verify_profile(data["Game.exe"], profile)
                else:
                    lab.verify_block_copy(ls, ls_base, profile["loadLookup"]["blockCopy"])
        for pos in (0x949b0 + 0x78, 0x35c32, 0x35c3b, 0x35c63, 0x1af15, 0x1af4c, 0x1af60, 0x1af6d,
                    0x1b016, 0x1b02a, 0x356c6, 0x35702, 0x35727, 0x1c673, 0x1c76b):
            changed = bytearray(ls)
            changed[pos] ^= 1
            with self.assertRaisesRegex(ValueError, "block copy"):
                lab.verify_block_copy(changed, ls_base, block)
        sources = lab.HF1["loadLookup"]["sourceSearch"]
        for field in sources:
            profile = copy.deepcopy(sources)
            profile[field][0] = "0x1234"
            with self.assertRaisesRegex(ValueError, "sound lookup " + field):
                lab.verify_sources(ls, profile)
        unsafe = copy.deepcopy(sources)
        unsafe["miss"] = ["0x59d1b", ls[0x59d1b:0x59d2b].hex()]
        with self.assertRaisesRegex(ValueError, "sound lookup miss"):
            lab.verify_sources(ls, unsafe)
        for pos in (0x59c03, 0x59c96, 0x59ca4, 0x59cb2, 0x59cf2, 0x59d05, 0x59d1b, 0x8347b, 0x834a3):
            changed = bytearray(ls)
            changed[pos] ^= 1
            with self.assertRaisesRegex(ValueError, "sound lookup"):
                lab.verify_sources(changed, sources)
        samples = lab.HF1["loadLookup"]["samples"]
        for field in samples:
            profile = copy.deepcopy(samples)
            profile[field][0] = "0x1234"
            with self.assertRaisesRegex(ValueError, "prepared sample " + field):
                lab.verify_samples(ls, profile)
        for pos in (0x83070, 0x8309b, 0x832cc, 0x8332a, 0x83347, 0x8342d, 0x9b190):
            changed = bytearray(ls)
            changed[pos] ^= 1
            with self.assertRaisesRegex(ValueError, "prepared sample"):
                lab.verify_samples(changed, samples)
        for pos in (0x6b770, 0x6b7a8, 0x6f112, 0x986d8):
            changed = bytearray(ls)
            changed[pos] ^= 1
            with self.assertRaisesRegex(ValueError, "CPU report"):
                lab.verify_cpu_report(changed, lab.HF1["cpuReport"])
        for key in lab.HF1["render"]["views"]:
            layout = copy.deepcopy(lab.HF1["render"]["views"])
            if isinstance(layout[key], list):
                layout[key][0] = "0x1234"
            else:
                layout[key] = "0x1234"
            with self.assertRaisesRegex(ValueError, key):
                lab.verify_views(ls, layout)
        shadow = lab.HF1["render"]["views"]["shadowView"]
        for key in shadow:
            changed = copy.deepcopy(shadow)
            if isinstance(changed[key], list):
                changed[key][-1] = "1234"
            else:
                changed[key] = "0x1234"
            with self.assertRaisesRegex(ValueError, key):
                lab.verify_shadow_view(ls, changed)
        for pos in (0x44d1b, 0x452bc, 0xd256, 0x7183a + 180, 0x3a4c3, 0x923d8 + 24 * 8):
            changed = bytearray(ls)
            changed[pos] ^= 1
            with self.assertRaisesRegex(ValueError, "shadowView"):
                lab.verify_views(changed, lab.HF1["render"]["views"])
        with self.assertRaisesRegex(ValueError, "wrong PE type"):
            lab.verify_readers(data, lab.X86)
        self.assertIn("Tick", lab.verify_profile(data["Game.exe"]))
        for key in ("gameClock", "vehicleUpdate", "movement", "sweep", "contact"):
            profile = copy.deepcopy(lab.HF1)
            row = profile["pacing"][key]
            if key == "contact":
                row = row[-1]
            row[0] = hex(int(row[0], 0) + 1)
            with self.assertRaisesRegex(ValueError, "frame pacing|motion site|contact site"):
                lab.verify_profile(data["Game.exe"], profile)
        profile = copy.deepcopy(lab.HF1)
        profile["mission"]["functions"]["UnInit"] = profile["mission"]["functions"]["Close"]
        with self.assertRaisesRegex(ValueError, "window exit teardown"):
            lab.verify_profile(data["Game.exe"], profile)
        for i in range(2):
            profile = copy.deepcopy(lab.HF1)
            profile["loadLookup"]["settle"]["parking"][i][0] = "0x1234"
            with self.assertRaisesRegex(ValueError, "garage parking"):
                lab.verify_profile(data["Game.exe"], profile)
        profile = copy.deepcopy(lab.HF1)
        profile["loadLookup"]["settle"]["grid"][0] = "0x1234"
        with self.assertRaisesRegex(ValueError, "starting grid"):
            lab.verify_profile(data["Game.exe"], profile)
        profile = copy.deepcopy(lab.HF1)
        profile["loadLookup"]["settle"]["createSaved"][0] = "0x1234"
        with self.assertRaisesRegex(ValueError, "saved vehicle registration"):
            lab.verify_profile(data["Game.exe"], profile)
        for key in ("setGear", "setClutch", "gearUp", "gearDown", "clutchInput", "modeInput"):
            profile = copy.deepcopy(lab.HF1)
            profile["cars"][key][0] = "0x1234"
            with self.assertRaisesRegex(ValueError, "gearbox " + key):
                lab.verify_profile(data["Game.exe"], profile)
        for key in ("vehAutomatic", "vehClutchValue"):
            profile = copy.deepcopy(lab.HF1)
            profile["cars"][key] = "0x1234"
            with self.assertRaisesRegex(ValueError, "bad " + key):
                lab.verify_profile(data["Game.exe"], profile)
        profile = copy.deepcopy(lab.HF1)
        profile["cars"]["gearDown"] = profile["cars"]["gearUp"]
        with self.assertRaisesRegex(ValueError, "gearbox direction gearDown"):
            lab.verify_profile(data["Game.exe"], profile)
        profile = copy.deepcopy(lab.HF1)
        profile["cars"]["setGear"] = profile["cars"]["setClutch"]
        with self.assertRaisesRegex(ValueError, "driver call gearUp"):
            lab.verify_profile(data["Game.exe"], profile)
        for field in ("afterTimer", "afterFind", "afterRender", "hidden", "init", "wait", "garage", "clear",
                      "presentSkip", "controlsCall", "unlocked", "walk", "drive", "passenger",
                      "blockTick", "blockRange", "inner", "initBlocks", "loopBlocks", "scriptBlocks",
                      "initRender", "lightCall", "lightSeek", "skidLoop", "skidGrow", "skidMark", "gameNew",
                      "gameMalloc", "gameFree", "entityDecode", "templateInsert", "templateCreate", "templateCopy",
                      "sequence", "sequenceCall", "changeCreate", "binOpen", "binCall", "binSlot", "binCollect",
                      "binOmni", "binHeader", "progressArt", "grant", "grantCall", "faceVector", "faceStep"):
            profile = copy.deepcopy(lab.HF1)
            profile["loadLookup"]["startup"][field][0] = "0x1234"
            with self.assertRaisesRegex(ValueError, "startup " + field):
                lab.verify_profile(data["Game.exe"], profile)
        profile = copy.deepcopy(lab.HF1)
        for key in ("engineNew", "engineMalloc", "engineFree", "addSound", "removeSound", "popSound",
                    "addMiss", "addFound", "removeMiss", "removeFound", "popMiss", "popLast", "popMiddle",
                    "indexScan", "indexFirst", "indexNew", "indexDestroy",
                    "enumFrames", "enumNode", "enumReset", "enumRemoved", "modelHeader"):
            altered = copy.deepcopy(lab.HF1)
            altered["loadLookup"]["startup"][key][0] = "0x1234"
            with patch.object(lab, "HF1", altered), self.assertRaisesRegex(ValueError, "startup " + key):
                lab.verify_readers(data, lab.X64)
        profile["loadLookup"]["startup"]["skidScene"] = "0x1234"
        with self.assertRaisesRegex(ValueError, "startup skid models"):
            lab.verify_profile(data["Game.exe"], profile)
        profile = copy.deepcopy(lab.HF1)
        profile["loadLookup"]["startup"]["controlsCall"][1] = "e8be8af2ff"
        with self.assertRaisesRegex(ValueError, "startup controlsCall"):
            lab.verify_profile(data["Game.exe"], profile)
        for field in lab.HF1["steamships"]:
            profile = copy.deepcopy(lab.HF1)
            if field in ("init", "done"):
                profile["steamships"][field][0] = "0x1234"
            else:
                profile["steamships"][field] = "0x1234"
            with self.assertRaisesRegex(ValueError, "steamships"):
                lab.verify_profile(data["Game.exe"], profile)
        for field in lab.HF1["aiRestore"]:
            profile = copy.deepcopy(lab.HF1)
            profile["aiRestore"][field][0] = "0x1234"
            with self.assertRaisesRegex(ValueError, "AI " + field):
                lab.verify_profile(data["Game.exe"], profile)
        for field in ("resolve", "state", "stateBytes", "stateCursor", "paths", "weapons"):
            profile = copy.deepcopy(lab.HF1)
            profile["saves"][field][0] = "0x1234"
            with self.assertRaisesRegex(ValueError, "save " + field):
                lab.verify_profile(data["Game.exe"], profile)
        for field in ("read", "actor", "corner"):
            profile = copy.deepcopy(lab.HF1)
            profile["segments"][field][0] = "0x1234"
            with self.assertRaisesRegex(ValueError, "segment " + field):
                lab.verify_profile(data["Game.exe"], profile)
        for group, field in (("draw", "offset"), ("draw", "flags"), ("draw", "destination"),
                             ("mission", "opened"), ("world", "player"), ("input", "bindings"),
                             ("recovery", "step"), ("recovery", "cell"), ("recovery", "wait"),
                             ("anims", "requested"), ("anims", "table"), ("anims", "count"),
                             ("anims", "walkerNext"), ("anims", "walkerState"),
                             ("inventory", "hand"), ("inventory", "count"), ("inventory", "table"),
                             ("saves", "number"), ("saves", "stateSize"), ("saves", "stealCars"),
                             ("saves", "freeCars"), ("saves", "raceCars")):
            profile = copy.deepcopy(lab.HF1)
            profile[group][field] = "0x1234"
            with self.assertRaisesRegex(ValueError, field):
                lab.verify_profile(data["Game.exe"], profile)


if __name__ == "__main__":
    unittest.main(verbosity=2)
