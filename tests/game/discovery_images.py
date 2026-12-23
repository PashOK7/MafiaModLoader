"""Read-only discovery regression against registered installations.

All changes to PE images stay in memory and go to the inspector through
stdin. Nothing in this test loads, launches or writes a game executable.
"""
import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import sys

import pefile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import engine_lab as lab  # noqa: E402
from discovery_tables import HEADER, layout  # noqa: E402
from gen_retail import Intel32  # noqa: E402


def require(condition, reason):
    if not condition:
        raise AssertionError(reason)


def wire(images):
    records = [struct.pack("<I", len(images))]
    for name, data in images.items():
        name = name.encode("utf-8")
        records.extend((struct.pack("<II", len(name), len(data)), name, data))
    return b"".join(records)


def inspect(source, compatible=True):
    path = isinstance(source, Path)
    run = subprocess.run([lab.RESOLVER, "--detail", source if path else "--stdin"],
                         input=None if path else wire(source), capture_output=True, timeout=30)
    reply = json.loads(run.stdout)
    require(run.returncode == int("error" in reply), (run.returncode, run.stderr[:200]))
    require((reply.get("compatible") is True) == compatible,
            (reply.get("modules"), reply.get("error"), list(reply.get("rejected", {}).items())[:12]))
    if compatible:
        require(lab.binding_digest(reply["locations"]) == reply["bindings_sha256"], "wrong location digest")
        require(len(reply["locations"]) == reply["resolved"] and reply["links"] and
                reply["evidence"] >= reply["resolved"] and not reply["rejected"], "incomplete proof")
    else:
        require(not {"locations", "bindings_sha256"} & reply.keys(), "partial locations after rejection")
        require(reply.get("error") or reply.get("rejected"), "missing rejection diagnostics")
    return reply


def mutate_rva(data, rva):
    result = bytearray(data)
    pe = pefile.PE(data=data, fast_load=True)
    result[pe.get_offset_from_rva(rva)] ^= 1
    return result


def same_locations(report, edited):
    new = inspect(edited)
    require(report["locations"] == new["locations"], "unexpected location change")
    return new


def common(images, report):
    exe, scene = (report["modules"][name] for name in ("game", "scene"))
    # Select by the import groups and exports even if both filenames change.
    new_scene = "z" * (len(scene) - 4) + ".dll"
    new_game = "Other \u0418\u0433\u0440\u0430.exe"
    renamed = {}
    for name, data in images.items():
        alias = new_game if name == exe else new_scene if name == scene else name
        renamed[alias] = re.sub(re.escape(scene.encode()) + b"\x00", new_scene.encode() + b"\x00",
                                data, flags=re.I)
    other = same_locations(report, renamed)
    require(other["modules"]["game"] == new_game and other["modules"]["scene"] == new_scene,
            "a renamed module was ignored")

    missing = images.copy()
    del missing[scene]
    inspect(missing, False)
    inspect(images | {scene: images[exe]}, False)
    inspect(images | {scene: images[scene][:512]}, False)
    inspect(images | {exe: images[exe][:1]}, False)
    inspect(images | {exe.upper(): images[exe]} if exe != exe.upper() else
            images | {exe.lower(): images[exe]}, False)
    inspect({"../Game.exe": images[exe]}, False)

    # All three native path templates must identify the same directory.
    root = report["save_dir"].encode()
    marker = root + b"\\mafia%03d.sav\x00"
    require(marker in images[exe], "no save template")
    mismatch = images[exe].replace(marker, b"z" * len(root) + marker[len(root):])
    inspect(images | {exe: mismatch}, False)


def rebase(data):
    # Rebase HIGHLOW words only. Keep the import names and lookup RVAs intact.
    pe = pefile.PE(data=data, fast_load=True)
    pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_BASERELOC"]])
    moved = bytearray(data)
    delta = 0x810000
    for block in pe.DIRECTORY_ENTRY_BASERELOC:
        for fix in block.entries:
            if not fix.type:
                continue
            require(fix.type == pefile.RELOCATION_TYPE["IMAGE_REL_BASED_HIGHLOW"], "unexpected relocation")
            struct.pack_into("<I", moved, pe.get_offset_from_rva(fix.rva), pe.get_dword_at_rva(fix.rva) + delta)
    opt = pe.OPTIONAL_HEADER
    struct.pack_into("<I", moved, opt.get_field_absolute_offset("ImageBase"), opt.ImageBase + delta)
    return moved


def retail(images, report):
    header = HEADER.read_text(encoding="utf-8")
    expected = {}
    for index, role in enumerate(("game", "scene")):
        data = images[report["modules"][role]]
        abi = int(report["layouts"][role].replace(".", ""))
        base = 0 if index else pefile.PE(data=data, fast_load=True).OPTIONAL_HEADER.ImageBase
        expected.update({role + "." + key: at - base for key, at in layout(header, abi, index).items() if at})
    locations = {key: value["rva"] for key, value in report["locations"].items()}
    require(locations == expected, "reference tables differ from the live resolver")

    scene = report["modules"]["scene"]
    data = images[scene]
    same_locations(report, images | {scene: rebase(data)})

    # Add a second copy of a leaf window to existing raw section padding.
    # Expose it as part of the virtual section only in this test buffer.
    pe = pefile.PE(data=data, fast_load=True)
    site = "scene.frameSlot18"
    old = locations[site]
    start = pe.get_offset_from_rva(old)
    section = pe.get_section_by_rva(old)
    offset = section.PointerToRawData + section.SizeOfRawData - 256
    require(section.SizeOfRawData - section.Misc_VirtualSize >= 256, "no unused section tail")
    twin = bytearray(data)
    struct.pack_into("<I", twin, section.get_field_absolute_offset("Misc_VirtualSize"), section.SizeOfRawData)
    twin[offset:offset+128] = data[start:start+128]
    duplicate = inspect(images | {scene: twin}, False)
    require(duplicate["rejected"].get(site) == "ambiguous instructions", "preferred a familiar address")
    moved = inspect(images | {scene: mutate_rva(twin, old)})
    expected[site] = section.VirtualAddress + offset - section.PointerToRawData
    require(report["bindings_sha256"] != moved["bindings_sha256"], "missed a changed location")
    require({k: v["rva"] for k, v in moved["locations"].items()} == expected,
            "the moved routine did not resolve independently")

    # Two valid in-range data references that disagree cannot establish a global.
    exe = report["modules"]["game"]
    image = Intel32(images[exe], 0)
    at = locations["game.missionPtr"]
    _, first = next(image.references32(at, 0))
    conflict = bytearray(images[exe])
    index = pefile.PE(data=conflict, fast_load=True).get_offset_from_rva(first.pos)
    struct.pack_into("<I", conflict, index, image.base + at + 4)
    bad = inspect(images | {exe: conflict}, False)
    require(bad["rejected"].get("game.missionPtr") == "independent references disagree", "global conflict")


def amd64(images, report):
    game = report["modules"]["game"]
    require(report["continuations"] == 14, "missing native motion continuation")
    key = "mission.functions.Open"
    at = report["locations"][key]["rva"]
    damaged = inspect(images | {game: mutate_rva(images[game], at)}, False)
    require(key in damaged.get("rejected", {}), "accepted changed mission code")
    require(report["traffic_local"] < 0 and report["traffic_local"] % 8 == 0, "missing stack proof")
    if lab.sha(images[game]) == lab.HF1["images"]["Game.exe"]:
        require(report["moved"] == 0, "an SDK binding moved on the reference build")


def run(folder, executable):
    report = inspect(folder / executable)
    images = {name: (folder / name).read_bytes() for name in dict.fromkeys([executable, *report["images"]])}
    require({k: lab.sha(v) for k, v in images.items()} == report["images"], "image changed during test")
    same_locations(report, images)
    common(images, report)
    (amd64 if report["machine"] == "x64" else retail)(images, report)
    print(executable, report.get("layouts", report["machine"]), report["resolved"], "locations,",
          report["links"], "cross-references, all checks passed", flush=True)
    return images, report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", action="append", help="registered lab id, defaults to both retail labs and Hf1")
    args = parser.parse_args()
    labs = lab.config()["labs"]
    runs = {}
    for name in args.game or ["1.2", "1.0", lab.X64]:
        root = Path(labs[name])
        exe = "Game.exe"
        if name.startswith(lab.X64):
            doc = json.loads((root / lab.MARKER).read_bytes())
            exe = doc.get("discovery", {}).get("modules", {}).get("game", exe)
        require(Path(exe).name == exe and exe.lower().endswith(".exe"), "invalid test filename")
        runs[name] = run(root, exe)
    # Select the EXE and LS3D layouts independently. Reject cross-bitness substitutions.
    for left, (images, report) in runs.items():
        for right, (others, other) in runs.items():
            if left == right or report["machine"] == other["machine"] == "x64":
                continue
            mixed = images | {report["modules"]["scene"]: others[other["modules"]["scene"]]}
            if report["machine"] != other["machine"]:
                inspect(mixed, False)
            else:
                choice = inspect(mixed)
                require(choice["layouts"] == {"game": report["layouts"]["game"],
                                              "scene": other["layouts"]["scene"]}, "wrong mixed layout")
    print("ALL PASSED")


if __name__ == "__main__":
    main()
