"""Build the optional Hf1-family ASI or a tested incremental portable update.

The ASI addon can accompany a separately staged SDK. The portable delta
targets a specific distribution inventory. No local game is copied, scanned
or modified. Pass the original zip explicitly to build portable packages.
"""
import argparse
import hashlib
import io
import json
from pathlib import Path
import struct
import zipfile

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "build/ports-x64/out/Release"
UAL = ROOT / "third_party/_deps/ual64"
BASE_SHA = "12b58bdd44d9c95f3cbd280feca18e69e329a5ff8d2a15060302134eded31c69"
UAL_SHA = "badc560e509eb3dc416b9c0aa9d17541ab297fb38d2fdfae52d9699d8c8aed1b"
LICENSE_SHA = "ceca73c504e39084b0b80d2a437aea9988313d1915418d3c629c3e4a8313f5a1"
PREFIX = "MML64/"
MARKER = "mml/engine.json"
RUNTIME = "mml/runtime/mafia-re-x64/"
ENGINE = RUNTIME + "MmlEngine.dll"
UPSCALE = "mml/mods/antialiasing/"
CLIENT, WORKER = (UPSCALE + x + "antialiasing.dll" for x in ("", "x64/"))
OWNED = {ENGINE, CLIENT, WORKER}
PLUGIN = "mml/MafiaModLoader64.asi"
GUIDE = "README-MML-x64-ASI.txt"
BASENAME = "MafiaModLoader-x64-"


def check(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def encode(record):
    return (json.dumps(record, sort_keys=True, indent=2) + "\n").encode()


def binary(data, name):
    offset = int.from_bytes(data[60:64], "little")
    check(data[:2] == b"MZ" and offset >= 64 and offset + 26 <= len(data) and
          data[offset:offset+4] == b"PE\0\0" and struct.unpack_from("<H", data, offset+4)[0] == 0x8664 and
          struct.unpack_from("<H", data, offset+22)[0] & 0x2000, f"expected an x64 DLL for {name}")
    return data


def addon(portable=False):
    """The ASI host is optional. Refuse an unpinned DLL or wrong machine."""
    prefix = PREFIX if portable else ""
    host, license_text = (UAL / "dinput8.dll").read_bytes(), (UAL / "license").read_bytes()
    check(sha(host) == UAL_SHA and sha(license_text) == LICENSE_SHA, "run tools/deps.py ual64")
    plugin = binary((OUT / Path(PLUGIN).name).read_bytes(), PLUGIN)
    check(b"InitializeASI\0" in plugin, "missing InitializeASI")
    settings = "[GlobalSets]\r\nLoadExtraPlugins=" + (prefix + PLUGIN).replace("/", "\\") + "\r\n"
    files = {"winmm.dll": host, "winmm.ini": settings.encode("ascii"), prefix + PLUGIN: plugin,
             prefix + "mml/licenses/Ultimate-ASI-Loader.txt": license_text,
             prefix + "mml/licenses/MML-ASI-LICENSE.txt": (ROOT / "LICENSE").read_bytes(),
             prefix + GUIDE: (ROOT / "tools/pack" / GUIDE).read_bytes()}
    if portable:
        files[prefix + "mml/asi.json"] = encode({"compatible_siblings": True})
    return files


def check_inventory(files, partial=False):
    doc = json.loads(files[MARKER])
    check(doc["schema"] == 1 and doc["build"] == "mafia-re-x64" and
          doc["discovery"]["modules"]["game"] == "Mafia64ModsGame.exe", "wrong game")
    payload = doc["payload"]
    check(OWNED <= payload.keys(), "missing required payload")
    if not partial:
        check(payload.keys() <= files.keys(), "incomplete payload")
    for key in payload.keys() & files.keys():
        check(sha(files[key]) == payload[key], f"payload mismatch at {key}")
    for name in ("MmlD3D8.dll", "MmlD3D9.dll", "MmlEngine.dll"):
        check(doc["files"][name] == payload[RUNTIME + name], f"runtime mismatch at {name}")
    return doc


def incremental(files, replacement):
    """Keep local settings, per-mod manifests, enabled flags and third-party mods."""
    check(set(replacement) == OWNED, "unexpected update content")
    doc = check_inventory(files)
    for name, data in replacement.items():
        doc["payload"][name] = sha(binary(data, name))
    doc["files"]["MmlEngine.dll"] = doc["payload"][ENGINE]
    result = {**replacement, MARKER: encode(doc)}
    check_inventory(result, partial=True)
    return result


def portable(base, *, full=False, with_asi=True):
    blob = base.read_bytes()
    check(sha(blob) == BASE_SHA, "expected the unmodified portable 20261225 archive")
    with zipfile.ZipFile(io.BytesIO(blob)) as archive:
        files = {name[len(PREFIX):]: archive.read(name) for name in archive.namelist()
                 if name.startswith(PREFIX + "mml/")}
    delta = incremental(files, {name: (OUT / ("MmlEngine.dll" if name == ENGINE else name)).read_bytes()
                                for name in OWNED})
    if full:
        check(with_asi, "use the existing portable launch script for core-only updates")
        delta = files | delta
        # The incremental update never replaces this user-editable manifest.
        key = UPSCALE + "mod.json"
        template = json.loads((ROOT / "mods/examples/antialiasing/mod.json").read_bytes())
        delta[key] = encode(json.loads(delta[key]) | {"version": template["version"], "settings": template["settings"]})
        config = UPSCALE + "config.json"
        delta[config] = encode({"fsr_version": 0} | json.loads(delta[config]))
        doc = json.loads(delta[MARKER])
        for item in (key, config):
            doc["payload"][item] = sha(delta[item])
        delta[MARKER] = encode(doc)
        check_inventory(delta)
    result = {PREFIX + name: data for name, data in delta.items()}
    if with_asi:
        extras = addon(portable=True)
        check(not result.keys() & extras.keys(), "ASI would replace a payload file")
        result.update(extras)
    else:
        result[PREFIX + "README-MML-x64-UPDATE.txt"] = (ROOT / "tools/pack" / GUIDE).read_bytes()
    return result


def pack(files):
    check(len({key.casefold() for key in files}) == len(files), "duplicate archive name")
    stream = io.BytesIO()
    with zipfile.ZipFile(stream, "w") as archive:
        for key, data in sorted(files.items()):
            check(key.isascii() and all(x not in {"", ".", ".."} for x in key.split("/")) and
                  not any(x in key for x in "\\:\0"), f"unexpected archive path {key}")
            archive.writestr(zipfile.ZipInfo(key), data, zipfile.ZIP_DEFLATED, compresslevel=6)
    with zipfile.ZipFile(stream) as archive:
        check(len(archive.namelist()) == len(files) and all(archive.read(k) == v for k, v in files.items()),
              "archive verification failed")
    return stream.getvalue()


def write(path, files):
    data = pack(files)
    if path.exists():
        check(sha(path.read_bytes()) == sha(data), f"refusing to overwrite {path}")
    else:
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("xb") as target:
            target.write(data)
    check(sha(path.read_bytes()) == sha(data), f"verification failed for {path}")
    print(path, len(files), len(data), sha(data), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", type=Path, help="known portable 20261225 zip for mixed-folder packages")
    parser.add_argument("--output", type=Path, default=ROOT / "build/dist")
    parser.add_argument("--tag", required=True, help="unique local package version")
    opt = parser.parse_args()
    check(opt.tag.isascii() and opt.tag.replace("-", "").isalnum(), "use an alphanumeric tag")
    def emit(kind, files):
        write(opt.output / (BASENAME + kind + "-" + opt.tag + ".zip"), files)
    if not opt.base:
        emit("ASI-Standalone-Addon", addon())
        return
    emit("Update-ASI", portable(opt.base))
    emit("Update-Core", portable(opt.base, with_asi=False))
    emit("Full-ASI", portable(opt.base, full=True))


if __name__ == "__main__":
    main()
