"""Build, verify and optionally stage the experimental MML files for a registered lab.

No game image is distributed. --review-hf1 validates the original Hotfix 1
archive and its four reconstructed PE images only in memory. --stage accepts
an existing, registered, matching game and will never replace unrelated files.
"""
import argparse
from contextlib import contextmanager
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zipfile

import pefile
import build_mafia_re as x86

ROOT = x86.ROOT
OUTPUT = ROOT / "build/engine-labs"
X86, X64 = "mafia-re-x86", "mafia-re-x64"
HF1 = json.loads((ROOT / "ports/toiko-hf1.json").read_bytes())
ADAPTER = "mml/runtime/" + X64 + "/"
WIN32_ADAPTER = "mml/runtime/" + X86 + "/"
MARKER = "mml/engine.json"
COMPAT32 = "mml/compat32/mml-compat32.exe"
RUNTIME = ["MmlEngine.dll", "MmlD3D8.dll", "MmlD3D9.dll"]


def sha(data):
    return hashlib.sha256(data).hexdigest()


def config():
    return json.loads((ROOT / "mml.config.json").read_text(encoding="utf-8-sig"))


def require(cond, message):
    if not cond:
        raise ValueError(message)


def pe(data, build, label):
    with pefile.PE(data=data, fast_load=True) as image:
        pair = image.FILE_HEADER.Machine, image.OPTIONAL_HEADER.Magic
        require(pair == ((0x8664, 0x20b) if build == X64 else (0x14c, 0x10b)),
                f"wrong PE type for {label}, expected {build}")
        image.parse_data_directories(directories=[0])
        return {s.name for s in getattr(getattr(image, "DIRECTORY_ENTRY_EXPORT", None), "symbols", [])}


def reconstruct(delta, original):
    require(len(delta) > 64 and sha(original) == delta[:32].hex(), "original image mismatch")
    output = bytearray()
    cursor = 64
    while cursor < len(delta):
        require(cursor + 4 <= len(delta), "truncated delta length")
        length, = struct.unpack_from("<i", delta, cursor)
        cursor += 4
        require(len(output) + abs(length) <= 16 * 1024**2, "invalid delta size")
        if length < 0:
            require(cursor + 4 <= len(delta), "truncated reference")
            start, = struct.unpack_from("<i", delta, cursor)
            cursor += 4
            require(0 <= start <= len(original) + length, "reference outside input")
            output.extend(original[start:start - length])
        else:
            require(cursor + length <= len(delta), "truncated literal")
            output.extend(delta[cursor:cursor + length])
            cursor += length
    require(sha(output) == delta[32:64].hex(), "reconstructed image mismatch")
    return bytes(output)


def reviewed_images(path, lab):
    """Use only the named, fingerprinted archive. No installer or supplied script is invoked."""
    blob = path.read_bytes()
    require(sha(blob) == HF1["package"], "different Hotfix 1 package")
    result = {}
    with zipfile.ZipFile(io.BytesIO(blob)) as archive:
        require(archive.testzip() is None, "corrupt package")
        for name, fingerprint in HF1["images"].items():
            if name in HF1["deltas"]:
                delta = archive.read(name + ".delta")
                candidates = [lab / name]
                if name == "Game.exe":
                    candidates.append(lab / "Game.exe.noLAA.bak")
                original = next((data for p in candidates if p.is_file()
                                 and sha(data := p.read_bytes()) == delta[:32].hex()), None)
                require(original is not None, f"no matching original for {name} in the 1.2 lab")
                data = reconstruct(delta, original)
            else:
                data = archive.read(name)
            require(sha(data) == fingerprint, f"{name} differs from reviewed Hf1")
            pe(data, X64, name)
            result[name] = data
    return result


def verify_music_prefix(data, spec):
    addr, prefix = spec["initial"]
    require(int(addr, 0) == 0x77ac7 and len(prefix) == 32 and
            data.startswith(bytes.fromhex(prefix), 0x77ac7), "invalid Ogg initial")
    # dtaOpen handle, callbacks, zero initial byte count, first buffer
    # allocation and 4096-byte signed little-endian 16-bit decoder loop.
    for rva, span in (
            (0x77a60, "e8e17001008987c8000000"),
            (0x77a7d, "488d0ddc190000488987c0000000"),
            (0x77a90, "4533c9488d0de61900004533c0"),
            (0x77ac7, "488d8fc8000000e82e580100"),
            (0x77b30, "c787b800000000400800894d8c48c744246800400800"),
            (0x79464, "440fafc2488bd1418b09e8cd560100"),
            (0x79484, "8b09e8c7560100"), (0x794a0, "8b0933d241b801000000e9a3560100"),
            (0x78eb5, "488b8bc0000000488d453041b800100000"),
            (0x78ece, "c744242801000000498bd2c744242002000000440f42c7"),
            (0x78ee5, "4533c9e820440100")):
        require(data.startswith(bytes.fromhex(span), rva), f"unexpected Ogg stream at {rva:#x}")


def verify_ogg(images, ls, data):
    """The genuine Hf1 archive has both a return-only DLL and a real x64 decoder."""
    names = (b"ov_clear", b"ov_open_callbacks", b"ov_info", b"ov_read", b"ov_time_seek", b"ov_time_tell")
    spec = HF1["ogg"]
    verify_music_prefix(data, spec)
    with pefile.PE(data=images["vorbisfile.dll"]) as stub, pefile.PE(data=images["libvorbisfile64.dll"]) as decoder:
        entries = {item.name: item.address for item in stub.DIRECTORY_ENTRY_EXPORT.symbols}
        require(all(entries.get(n) == 0x1000 for n in names) and stub.get_data(0x1000, 3) == b"\xc2\0\0",
                "unexpected Vorbis placeholder")
        require(set(names + (b"ov_streams",)).issubset({i.name for i in decoder.DIRECTORY_ENTRY_EXPORT.symbols}) and
                decoder.get_data(0x2d37, 6).hex() == "41b820030000" and
                decoder.get_data(0x2d57, 14).hex() == "0f1183280300000f118b38030000" and
                data[0x77a73:0x77a78].hex() == "b9d0020000", "unverified Vorbis state sizes")
    imports = {i.name: i.address - ls.OPTIONAL_HEADER.ImageBase for d in ls.DIRECTORY_ENTRY_IMPORT
               if d.dll.lower() == b"vorbisfile.dll" for i in d.imports}
    for i, name in enumerate(names):
        jump = int(spec["imports"], 0) + 6 * i
        slot = int(spec["slots"][i], 0)
        require(imports.get(name) == slot and data[jump:jump+2] == b"\xff%" and
                jump + 6 + struct.unpack_from("<i", data, jump + 2)[0] == slot, f"invalid import {name!r}")
    for key in ("worker", "close", "destroy", "fill"):
        address, prefix = spec[key]
        require(data.startswith(bytes.fromhex(prefix), int(address, 0)), f"invalid Ogg {key}")
    require(0x77cc5 + struct.unpack_from("<i", data, 0x77cc1)[0] == int(spec["worker"][0], 0) and
            0x77f92 + struct.unpack_from("<i", data, 0x77f8e)[0] == int(spec["destroy"][0], 0) and
            0x77c91 + struct.unpack_from("<i", data, 0x77c8d)[0] == int(spec["fill"][0], 0) and
            struct.unpack_from("<Q", data, 0x992e8 + 4 * 8)[0] - ls.OPTIONAL_HEADER.ImageBase == int(spec["close"][0], 0),
            "invalid IShow worker, release, refill or close")
    for address, prefix in ((0x7752f, "83bbb00000000b"), (0x77538, "f7434800000040"),
                            (0x77541, "488b8ba8000000"), (0x77ce1, "48898790000000"),
                            (0x76b67, "488b8b9000000033d2ff1562a50100"), (0x767e9, "488b8b90000000ff15e2a80100")):
        require(data.startswith(bytes.fromhex(prefix), address), f"unexpected decoder fields at {address:#x}")


def verify_shadow_view(data, spec):
    """Match the orthographic lens and every global restored after a shadow pass."""
    require(isinstance(spec, dict), "shadowView layout")
    for key, address in (("lod", 0x64020), ("dispatch", 0x452b5)):
        offset, code = spec[key]
        require(int(offset, 0) == address and len(code) == 32 and data.startswith(bytes.fromhex(code), address),
                f"shadowView {key}")
    for slot, function in ((22, 0xd290), (24, 0xd200), (25, 0xd280), (26, 0xcfa0),
                           (5, 0x18ed0), (6, 0x18740), (16, 0x71820), (20, 0x6e7d0)):
        table = 0x923d8 if slot >= 22 else 0x92738 if slot <= 6 else 0x97f20
        require(struct.unpack_from("<Q", data, table + slot * 8)[0] == 0x180000000 + function,
                f"shadowView slot {slot}")
    params = int(HF1["camera"]["params"], 0)
    for pos, op, field in ((0xd280, "8891", 0x1c), (0xd256, "f30f11b3", 0x20),
                           (0xcfc5, "f30f1189", 0x18), (0xd2dc, "f30f1189", 4), (0xd2e4, "f30f1191", 8)):
        require(data.startswith(bytes.fromhex(op) + struct.pack("<I", params + field), pos),
                f"shadowView camera field {field}")
    for pos, op, name, extra in ((0x6625e, "488b85", "nearSector", 0), (0x66265, "4883b8", "child", 0),
                                 (0x44e46, "f20f1081", "planes", 0), (0x44e66, "f30f1081", "planes", 60)):
        require(data.startswith(bytes.fromhex(op) + struct.pack("<I", int(spec[name], 0) + extra), pos),
                f"shadowView {name}")
    require(data.startswith(bytes.fromhex("4181f800100000"), 0x44d1b) and
            data.startswith(bytes.fromhex("81fe00400000"), 0x44e1b) and
            data.startswith(bytes.fromhex("f6832802000010"), 0x452b5), "shadowView sector flags")
    for pos, op, name, extra in ((0x44cc8, "448905", "flags", 0), (0x44e4e, "f20f1105", "cullNormals", 0),
                                 (0x4516c, "f30f1105", "cullDistances", 0), (0x452bc, "f30f110d", "cullDistances", 16),
                                 (0x6e7d0, "488d05", "viewport", 0)):
        disp = pos + len(op) // 2
        require(data.startswith(bytes.fromhex(op), pos) and
                disp + 4 + struct.unpack_from("<i", data, disp)[0] == int(spec[name], 0) + extra,
                f"shadowView {name}")
    props = spec["properties"]
    require(len(props) == 19, "shadowView properties count")
    for i, initial in enumerate((3, 3, 0, 0, 0x43960000, 0, 0xffffffff, 1, 0, 0, 4, 4, 1, 1, 0, 1, 1, 1, 0)):
        pos = 0x7183a + 10 * i
        require(data.startswith(b"\xc7\x05", pos) and
                struct.unpack_from("<iI", data, pos + 2) == (int(props[i], 0) - pos - 10, initial),
                f"shadowView properties[{i}]")
    require(data.startswith(bytes.fromhex("f30f1002"), 0x64078) and
            data.startswith(bytes.fromhex("f30f100a"), 0x6408c), "shadowView lod squared distance")
    for call, pos, arg in ((0xa8ae, 0xa8a6, "488d542464"), (0x29c55, 0x29c4e, "488d5577"),
                           (0x37d8d, 0x37d82, "488d9424f8000000"), (0x3a4c3, 0x3a479, "488d542460"),
                           (0x41ce7, 0x41cdc, "488d9424f0000000"), (0x581a9, 0x58159, "488d9424f8000000")):
        require(data.startswith(bytes.fromhex(arg), pos) and data[call] == 0xe8 and
                call + 5 + struct.unpack_from("<i", data, call + 1)[0] == int(spec["lod"][0], 0),
                f"shadowView lod local at {call:#x}")


def verify_collection(data, base, spec):
    def rel(at, op):
        n = len(op) // 2
        require(data.startswith(bytes.fromhex(op), at), f"Hf1 source access {at:#x}")
        return at + n + 4 + struct.unpack_from("<i", data, at + n)[0]

    for call, name in ((0x655ee, "vb"), (0x655fa, "ib")):
        function = rel(call, "e8")
        require(spec[name + "Unlock"] == [hex(function), data[function:function + 16].hex()] and
                int(spec[name + "Manager"], 0) == rel(call - 7, "488d0d"),
                f"Hf1 {name} publish")
    queue = int(spec["helper"], 0)
    require(rel(0x3a3e7, "488b05") == int(spec["scene"], 0) and
            data.startswith(bytes.fromhex("ff90d0000000"), 0x3a405) and
            data.startswith(bytes.fromhex("486bc838"), 0x3b0c3), "Hf1 native source groups")
    for pos, op, offset in ((0x3a3f5, "488915", 0x18), (0x3a429, "488b05", 0x28),
                            (0x3b00e, "8b05", 0x30), (0x3a3ff, "8b1d", 0x34),
                            (0x3b008, "ff05", 0x50), (0x3affe, "ff05", 0x54)):
        require(rel(pos, op) == queue + offset, f"Hf1 source field {offset:#x}")
    for slot, prepare, draw in ((0x95050, 0x3a390, 0x3b170), (0x936f8, 0x29b30, 0x2a8f0),
                                (0x94c40, 0x37c50, 0x3b170), (0x968e0, 0x58070, 0x3b170),
                                (0x96a90, 0x58070, 0x3b170), (0x92130, 0xa750, 0xb3f0)):
        require(struct.unpack_from("<QQ", data, slot - 8) == (base + prepare, base + draw),
                f"Hf1 source dispatch {slot:#x}")
    require(data.startswith(bytes.fromhex("8b8680020000"), 0x640f0) and
            data.startswith(bytes.fromhex("f786bc00000000040000"), 0x640fa) and
            data.startswith(bytes.fromhex("818e1c02000000000002"), 0x641d8), "Hf1 source LOD restoration")


def verify_skin(data, base, spec):
    def rel(at, op, extra=0):
        n = len(op) // 2
        require(data.startswith(bytes.fromhex(op), at), f"Hf1 skin access {at:#x}")
        return at + n + 4 + extra + struct.unpack_from("<i", data, at + n)[0]

    for name in ("pose", "jointMatrix", "lockVertices", "rigid", "lighting"):
        addr, prefix = spec[name]
        require(len(prefix) == 32 and data.startswith(bytes.fromhex(prefix), int(addr, 0)),
                f"Hf1 skin {name}")
    pose = int(spec["pose"][0], 0)
    require(struct.unpack_from("<Q", data, 0x96808 + 39 * 8)[0] == base + pose and
            struct.unpack_from("<Q", data, 0x969b8 + 39 * 8)[0] == base + 0x59360 and
            rel(0x593a4, "e9") == pose, "Hf1 single mesh and morph pose dispatch")
    for name, calls in (("jointMatrix", (0x57c5f, 0x57d0c)), ("lockVertices", (0x57c1e, 0x57c33, 0x57eb4)),
                        ("rigid", (0x58420,)), ("lighting", (0x58519, 0x58569))):
        for addr in calls:
            require(rel(addr, "e8") == int(spec[name][0], 0), f"Hf1 skin {name} call {addr:#x}")
    require(rel(0x58454, "e8") == 0x57f00 and rel(0x58432, "f605", 1) == int(spec["vertexPath"], 0)
            and data.startswith(bytes.fromhex("41c7460844fdffff41c7460ca8fdffff418b85a002000041894668"), 0x57acc),
            "Hf1 pose stamps and copy paths")
    for addr, op, name in ((0x6805a, "4c8d25", "lightSlots"), (0x67ff0, "448b3d", "lightCount"),
                           (0x68002, "f3440f101d", "lightAmbient")):
        require(rel(addr, op) == int(spec[name], 0), f"Hf1 skin {name}")


def verify_views(data, views):
    """Match both branches, their continuations and the scene fields used in the actual render."""
    verify_shadow_view(data, views["shadowView"])
    for key, address in (("audio", 0x6491f), ("afterAudio", 0x6532f),
                         ("lens", 0x63d4f), ("next", 0x63e48)):
        offset, code = views[key]
        require(int(offset, 0) == address and len(code) >= 24 and data.startswith(bytes.fromhex(code), address),
                f"view site {key}")
    require(data[0x64926:0x64928] == b"\x0f\x85" and
            0x6492c + struct.unpack_from("<i", data, 0x64928)[0] == int(views["afterAudio"][0], 0) and
            data[0x63e32:0x63e34] == b"\xeb\x14" and
            data[0x63d4f:0x63d54] == b"\x3dLENS", "unexpected auxiliary render branches")
    for pos, op, name in ((0x66243, "ff95", "callback"), (0x661fa, "f685", "mask"),
                          (0x64647, "8b85", "viewport"), (0x648aa, "4883bd", "listener"),
                          (0x664b2, "83bd", "lensCount"), (0x63d61, "8b88", "lensCount")):
        require(data.startswith(bytes.fromhex(op) + struct.pack("<I", int(views[name], 0)), pos),
                f"view field {name}")
    for pos, op, end, name in ((0x4c143, "488b0d", 0x4c14a, "driver"),
                               (0x6541b, "488b15", 0x65422, "current"),
                               (0x6542c, "488915", 0x65433, "viewProj"),
                               (0x6491f, "803d", 0x64926, "callbackActive")):
        require(data.startswith(bytes.fromhex(op), pos) and
                end + struct.unpack_from("<i", data, pos + len(op)//2)[0] == int(views[name], 0),
                f"view global {name}")
    require(data.startswith(bytes.fromhex("4881c264030000"), 0x65425) and
            int(HF1["camera"]["params"], 0) + 0x1e4 == 0x364, "backdrop projection")


def verify_cpu_report(data, layout):
    """The Hf1 clock query feeds only the CPU diagnostic in IGraph::Init."""
    for key, rva in (("speed", 0x6b770), ("caller", 0x6f112)):
        addr, prefix = layout[key]
        require(int(addr, 0) == rva and len(prefix) >= 24 and data.startswith(bytes.fromhex(prefix), rva),
                f"Hf1 CPU report {key}")
    require(data[0x6f112] == 0xe8 and 0x6f117 + struct.unpack_from("<i", data, 0x6f113)[0] == 0x6b770
            and data.startswith(b"\x0f\x31", 0x6b793) and data.startswith(b"\x0f\x31", 0x6b7af)
            and data.startswith(b"\x3d\xe8\x03\x00\x00\x7e\xf1", 0x6b7a8)
            and data.startswith(b"Detected CPU: %s, %s %iMHz", 0x986d8), "Hf1 CPU report loop")


def verify_props(data, base, layout):
    for field, offset in (("open", 0x35950), ("close", 0x13fb0), ("material", 0x2d110), ("graphClose", 0x6cb80),
                          ("windowClose", 0x75176)):
        addr, prefix = layout[field]
        require(int(addr, 0) == offset and 24 <= len(prefix) <= 48 and
                data.startswith(bytes.fromhex(prefix), offset), f"Hf1 prepared prop {field}")
    for field, slot, target in (("driverTable", 1, 0x13fb0), ("driverTable", 5, 0x18ed0),
                                ("driverTable", 6, 0x18740), ("driverTable", 20, 0x14100),
                                ("modelTable", 0, 0x1bd20), ("modelTable", 20, 0x35950)):
        table = int(layout[field], 0)
        require(table in (0x92738, 0x949b0) and
                struct.unpack_from("<Q", data, table + slot * 8)[0] == base + target,
                f"Hf1 prepared prop {field}")
    require(data.startswith(bytes.fromhex("488bcee82b920500488d4805e8187e0500"), 0x359c7)
            and data.startswith(bytes.fromhex("488d4804c70001000000488bd648898ba0010000e8f2910500"), 0x35a01)
            and data.startswith(bytes.fromhex("498b85a00100004885c0740a498986a0010000ff40fc"), 0x356af),
            "Hf1 prepared prop filename")
    require(data[0x1931c + 49] == 15 and struct.unpack_from("<I", data, 0x192dc + 15 * 4)[0] == 0x18fa8
            and data.startswith(bytes.fromhex("899cbe000b0b0033c0"), 0x18fa8)
            and data.startswith(bytes.fromhex("448b3d"), 0x35980)
            and 0x35987 + struct.unpack_from("<i", data, 0x35983)[0] == 0xb0b00 + 4 * 49
            and data.startswith(bytes.fromhex("e8c4bd0200"), 0x359b7), "Hf1 prepared prop name isolation")
    require(data.startswith(bytes.fromhex("83f8097530488b0d03352500488b01ff90d800000033c9ff156ac30100"), 0x75171) and
            struct.unpack_from("<Q", data, 0x97f20 + 0xd8)[0] == base + 0x6cb80 and
            struct.unpack_from("<Q", data, 0x97f20 + 0x80)[0] == base + 0x71820 and
            data.startswith(bytes.fromhex("488b0d4d7225008b158b782500488b01"), 0x71824) and
            data.startswith(bytes.fromhex("ff501048891d4db92500"), 0x6d121) and
            data.startswith(bytes.fromhex("ff1085c075ec"), 0x6ce0e) and
            data.startswith(bytes.fromhex("ff5010"), 0x6d13a), "Hf1 prepared prop graphClose teardown")
    require(data.startswith(bytes.fromhex("4883c10ce8cff7ffff"), 0x2d938) and
            data.startswith(bytes.fromhex("25000000e13d00000040"), 0x2da96) and
            data.startswith(bytes.fromhex("448bcf"), 0x2db09) and data.startswith(bytes.fromhex("41ff5208"), 0x2db1d) and
            data.startswith(bytes.fromhex("488d0d9a8309008b0481"), 0x1875f), "Hf1 prepared prop material selection")
    for pos, size, state in ((0x2d120, 7, 16), (0x2d131, 6, 17), (0x2d139, 6, 25),
                             (0x2d15d, 7, 13), (0x2d167, 7, 21)):
        require(pos + size + struct.unpack_from("<i", data, pos + 2)[0] == 0xb0b00 + state * 4,
                "Hf1 prepared prop material state")


def verify_block_copy(data, base, layout):
    addr, prefix = layout["duplicate"]
    require(int(addr, 0) == 0x35620 and 24 <= len(prefix) <= 48 and
            data.startswith(bytes.fromhex(prefix), 0x35620), "Hf1 block copy duplicate")
    for slot, target in ((0x78, 0x35620), (0x50, 0x35cb0), (0x168, 0x35680)):
        require(struct.unpack_from("<Q", data, 0x949b0 + slot)[0] == base + target, "Hf1 block copy methods")
    # Frame::Duplicate masks tree membership and preserves the relative
    # suffix. Both registrations consult the same RS_FAST_FIND state that
    # DuplicateHierarchy saves and restores around its recursive copy.
    for site, span in (
            (0x35645, "e88658feff85c07818"),
            (0x35c2d, "488bb9800100004885c08b998c010000"),
            (0x35c50, "488b0f488bd6e84569feff85c07839ffcb4883c708"),
            (0x1af12, "0f1047608b83bc0000002500c040000f1143600f104f700f114b70"),
            (0x1af2d, "0f1087800000000f1183800000000f108f900000000f118b90000000"),
            (0x1af49, "0f1087a00000000f1183a00000000f108fac0000000f118bac000000"),
            (0x1af65, "8b8fbc00000081e19f3ea70f0bc8"),
            (0x1b016, "833da75b0900007408488bcbe889fcffff"),
            (0x1b027, "488b8718010000482b87100100004803831001000048898318010000"),
            (0x356c5, "8b1df9b40700498bd5498bcec705e9b4070000000000"),
            (0x356fd, "e82e090000891dbcb4070085c0"), (0x35727, "e8e4040000"),
            (0x35cc5, "4883c4205be941ffffff"), (0x1c61d, "4c8b8f18010000488d15c9690700"),
            (0x1c66c, "48898f18010000833d4a450900007408488bcfe82ce6ffff"),
            (0x1c76b, "833d52440900007408488bcbe834e5ffff")):
        require(data.startswith(bytes.fromhex(span), site), "Hf1 block copy names")


def verify_sources(data, layout):
    for field, site in (("scan", 0x59c9d), ("hit", 0x59d09), ("miss", 0x59d1f)):
        addr, prefix = layout[field]
        require(int(addr, 0) == site and 24 <= len(prefix) <= 48 and data.startswith(bytes.fromhex(prefix), site),
                f"Hf1 sound lookup {field}")
    # The zero-source branch jumps straight to +59d1f. A five-byte
    # detour on the preceding four-byte flag reload would overlap it.
    require(data.startswith(bytes.fromhex("418bd8895c2428"), 0x59c03) and
            data.startswith(bytes.fromhex("4c8b05f3e92600418b687c85ed747a"), 0x59c96) and
            0x59ca5 + data[0x59ca4] == int(layout["miss"][0], 0) and
            data.startswith(bytes.fromhex("8b5c2428488b87a8010000"), 0x59d1b) and
            data.startswith(bytes.fromhex("ffcd4863cd498b40704c8b3cc8498b4f10"), 0x59caa) and
            data.startswith(bytes.fromhex("498bd6498bccff15f878030085c0740d"), 0x59cec) and
            data.startswith(bytes.fromhex("85ed759eeb12"), 0x59d03) and
            data.startswith(bytes.fromhex("c700010000004c8bc7897004498bd4"), 0x83472) and
            data.startswith(bytes.fromhex("49895e10"), 0x834a3), "Hf1 sound lookup list layout")


def verify_samples(data, layout):
    # ISND_source::Open, reached only through I3D_sound::Open. The
    # prepared path leaves the native RIFF parser and filename intact.
    for key, offset in (("driver", 0x832dc), ("caller", 0x59d63), ("create", 0x8332e), ("finish", 0x8342d)):
        addr, prefix = layout[key]
        require(int(addr, 0) == offset and 24 <= len(prefix) <= 48 and data.startswith(bytes.fromhex(prefix), offset),
                f"Hf1 prepared sample {key}")
    for at, signature in (
        (0x83070, "4055415441554156488d6c24c14881ecf8000000"),
        (0x8309b, "4c8bf1ff5010"), (0x830d2, "8bf083f8ff"),
        (0x8324f, "4533ff"), (0x832cc, "c745bf28000000"),
        (0x832dc, "4c8b0dad5324008945c34183e540418b416083e020"),
        (0x8330f, "894dc3448945c74c895dcf"), (0x8332a, "498b4918"),
        (0x83347, "4d8d4628"), (0x833d3, "4889542420"),
        (0x8342d, "8bcee818b70000"), (0x834a3, "49895e1033c0"),
        (0x9b190, "3f3341c21b1cd21194f500c04fc28aca"),
    ):
        require(data.startswith(bytes.fromhex(signature), at), f"Hf1 prepared sample layout at {at:#x}")


def verify_readers(images, build):
    """Named reads on both consumers, and the one ANSI import used for loose files."""
    names = {b"dtaOpen", b"dtaRead", b"dtaClose", b"dtaSeek"}
    opened = b"dtaOpen"
    if build == X86:
        names = {b"_dtaOpen@8", b"_dtaRead@12", b"_dtaSeek@12", b"_dtaClose@4"}
        opened = b"_dtaOpen@8"
    if build == X64:
        spec = HF1["feedback"]
        with pefile.PE(data=images["IJoy.dll"], fast_load=True) as image:
            data = image.get_memory_mapped_image()
            require(spec["update"] == ["0x5007", data[0x5007:0x5017].hex()] and
                    data[0x5007:0x5014].hex() == "80bbd8010000007419488b4b30" and
                    int(spec["device"], 0) == data[0x5013] and
                    int(spec["acquired"], 0) == int.from_bytes(data[0x5009:0x500d], "little"),
                    "Hf1 IJoy acquisition and device pointer")
    for key in ("Game.exe", "LS3DF.dll", "rw_data.dll"):
        exports = pe(images[key], build, key)
        with pefile.PE(data=images[key], fast_load=True) as image:
            image.parse_data_directories(directories=[1])
            imports = [(d.dll.lower(), item.name) for d in image.DIRECTORY_ENTRY_IMPORT
                       if d.struct.OriginalFirstThunk for item in d.imports]
            if build == X64 and key in ("LS3DF.dll", "rw_data.dll"):
                require(imports.count((b"kernel32.dll", b"GetFileAttributesA")) == 1 and
                        (key != "LS3DF.dll" or imports.count((b"kernel32.dll", b"FindFirstFileA")) == 1),
                        f"unexpected texture probes in {key}")
            if build == X64 and key == "LS3DF.dll":
                code = image.get_memory_mapped_image()
                verify_cpu_report(code, HF1["cpuReport"])
                city = HF1["city"]
                require(city["updateBounds"] == ["0x5c080", code[0x5c080:0x5c090].hex()] and
                        code[0x5c096:0x5c09a].hex() == "0fbae812" and
                        struct.unpack_from("<I", code, 0x5c0bc)[0] == 0x1c8 and
                        struct.unpack_from("<I", code, 0x5c0da)[0] == 0x1d4 and
                        code[0x647ed:0x647f1].hex() == "f30f590d" and
                        int(city["lodQuality"], 0) == 0x647f5 + struct.unpack_from("<i", code, 0x647f1)[0],
                        "Hf1 visual bounds and LOD quality")
            if build == X64 and key == "rw_data.dll":
                layout = HF1["loadLookup"]["archives"]
                data = image.get_memory_mapped_image()
                for symbol in (b"ReadFile", b"CloseHandle", b"SetFilePointer", b"LeaveCriticalSection"):
                    require(imports.count((b"kernel32.dll", symbol)) == 1, f"rw_data {symbol!r}")
                start, prefix = layout["openEntry"]
                require(int(start, 0) == 0x2270 and data.startswith(bytes.fromhex(prefix), 0x2270)
                        and int(layout["openEnd"], 0) == 0x2b02, "Hf1 archive opener")
                for pc, slot in ((0x24a1, 0x7038), (0x45ef, 0x7038), (0x4852, 0x7038),
                                 (0x3c7c, 0x7060), (0x3e0d, 0x7068), (0x50de, 0x7068)):
                    require(data.startswith(b"\xff\x15", pc)
                            and pc + 6 + struct.unpack_from("<i", data, pc + 2)[0] == slot,
                            f"unexpected Hf1 archive cursor call at {pc:x}")
                for pc in (0x24dc, 0x255e, 0x26e3, 0x2720, 0x27a1, 0x461f, 0x4885):
                    require(data.startswith(b"\xff\x15", pc)
                            and pc + 6 + struct.unpack_from("<i", data, pc + 2)[0] == 0x7028,
                            f"unexpected Hf1 archive ReadFile call at {pc:x}")
                for method in ("read", "seek", "absolute"):
                    address, prefix = layout[method]
                    require(data.startswith(bytes.fromhex(prefix), int(address, 0)), f"Hf1 archive {method}")
                require(data[0x51e7:0x51f2].hex() == "8bc5250080ffff8bcd2bc8" and
                        data[0x51d9:0x51e3].hex() == "85ed784a3b6c3b147744" and
                        data[0x5163:0x5167].hex() == "85f67472",
                        "Hf1 absolute seek range and page size")
                for pos, head, name, extra in ((0x4269, "488d0d", "lock", 0), (0x50ff, "488d0d", "lock", 0),
                                              (0x429f, "4c8b05", "handles", 0), (0x428e, "488b0d", "handles", 8)):
                    require(data[pos:pos+3].hex() == head and pos + 7 + struct.unpack_from("<i", data, pos+3)[0]
                            == int(layout[name], 0) + extra, f"Hf1 archive {name}")
                for pos, head, name in ((0x42c6, "4d6bf9", "stride"), (0x4343, "43f64407", "flags"),
                                        (0x42e9, "438b5407", "length"), (0x42ee, "438b4c07", "position"),
                                        (0x42f3, "478b5407", "offset"), (0x51e3, "896c3b", "position"),
                                        (0x42f8, "478b6c07", "inBlock"), (0x51f9, "894c03", "inBlock")):
                    require(data.startswith(bytes.fromhex(head) + bytes([int(layout[name], 0)]), pos),
                            f"Hf1 archive handle {name}")
            if build == X64 and key != "rw_data.dll":
                positions = (0x22e950, 0x22e970, 0x22e968) if key == "Game.exe" else (0x91700, 0x916e0, 0x916f0)
                for name, pos in zip((b"dtaRead", b"dtaSeek", b"dtaClose"), positions):
                    slots = [item.address - image.OPTIONAL_HEADER.ImageBase for d in image.DIRECTORY_ENTRY_IMPORT
                             if d.struct.OriginalFirstThunk and d.dll.lower() == b"rw_data.dll"
                             for item in d.imports if item.name == name]
                    require(slots == [pos], f"{key} {name.decode()} slot")
            if key == "LS3DF.dll" and build == X64:
                # IGraph::TestKey indexes a DIK state byte and returns its top bit.
                data = image.get_memory_mapped_image()
                verify_ogg(images, image, data)
                effects = HF1["effectsApi"]
                for name, table, slot in (("get", 0x95e38, 59), ("set", 0x95e38, 58), ("reset", 0x95e38, 60),
                                          *((n, int(effects[k], 0), i) for k in ("pooled", "emitted")
                                            for n, i in (("update", 6), ("parent", 11)))):
                    target, prefix = effects[name]
                    require(struct.unpack_from("<Q", data, table + slot * 8)[0] ==
                            image.OPTIONAL_HEADER.ImageBase + int(target, 0) and
                            data.startswith(bytes.fromhex(prefix), int(target, 0)), f"LS3D effects {name} slot")
                require(b"?UpdateHRBoundVol@I3D_frame@@AEAAXXZ" in exports and
                        data.startswith(bytes.fromhex("8389bc00000040"), 0x1ce04) and
                        data.startswith(bytes.fromhex("c781c0000000"), 0x1ce64) and
                        data.startswith(bytes.fromhex("c781cc000000"), 0x1ce82), "local hierarchy box")
                # IGraph::CreateITexture and ITexture::Release, Create.
                for table, index, function in ((0x97f20, 1, 0x6d220), (0x99b18, 0, 0x7de20),
                                               (0x99b18, 2, 0x7a140)):
                    target = struct.unpack_from("<Q", data, table + index * 8)[0] - image.OPTIONAL_HEADER.ImageBase
                    require(target == function, "unexpected indicator texture vtable")
                size = int(HF1["draw"]["textureWidth"], 0)
                for at, op, field in ((0x7a333, "66448976", size), (0x7a353, "6644896e", size + 2)):
                    require(data[at:at + 4].hex() == op and data[at + 4] == field, "ITexture dimensions")
                target = struct.unpack_from("<Q", data, 0x97f20 + 43 * 8)[0] - image.OPTIONAL_HEADER.ImageBase
                require(target == 0x74d60 and data[target:target + 6].hex() == "0fb6c2488d0d"
                        and data[target + 10:target + 18].hex() == "0fb60408c0e807c3"
                        and target + 10 + struct.unpack_from("<i", data, target + 6)[0] == int(HF1["input"]["keyboard"], 0),
                        "unexpected IGraph::TestKey source")
                require(data[0x1dbfd:0x1dc00].hex() == "488b8b"
                        and struct.unpack_from("<I", data, 0x1dc00)[0] == int(HF1["world"]["parent"], 0),
                        "unexpected frame parent access in UpdateWMatrixProc")
                render = HF1["render"]
                verify_views(data, render["views"])
                verify_collection(data, image.OPTIONAL_HEADER.ImageBase, render["collection"])
                verify_skin(data, image.OPTIONAL_HEADER.ImageBase, render["skin"])
                changes = HF1["loadLookup"]["frameChanges"]
                textures = HF1["loadLookup"]["textureSearch"]
                for which, offset in (("scan", 0x6d27d), ("hit", 0x6d2ec), ("miss", 0x6d2d0),
                                      ("close", 0x79cc0), ("lock", 0x7d390), ("createClose", 0x7a1a5)):
                    address, prefix = textures[which]
                    require(int(address, 0) == offset and 24 <= len(prefix) <= 48 and
                            data.startswith(bytes.fromhex(prefix), offset),
                            f"Hf1 texture {which}")
                table = int(textures["table"], 0)
                require(struct.unpack_from("<Q", data, 0x99b38)[0] == image.OPTIONAL_HEADER.ImageBase + 0x79cc0
                        and data[0x7a1a5:0x7a1a8].hex() == "ff5020"
                        and data[0x79f78:0x79f7f].hex() == "498b0cc048890a",
                        "Hf1 texture close and slot replacement")
                require(0x6d283 + struct.unpack_from("<i", data, 0x6d27f)[0] == table + 12 and
                        0x6d29c + struct.unpack_from("<i", data, 0x6d298)[0] == table and
                        data[0x6d23a:0x6d243].hex() == "4d8be84c8be24c8bf1" and
                        data[0x6d262:0x6d269].hex() == "41f7c701002000" and
                        data[0x6d290:0x6d295].hex() == "ffcf4863cf" and
                        data[0x6d29c:0x6d2a4].hex() == "488b1cc844397b54" and
                        data[0x6d2a9:0x6d2ad].hex() == "488b4b30" and
                        data[0x6d2be:0x6d2c2].hex() == "488b4b40",
                        "Hf1 texture cache ABI")
                require(struct.unpack_from("<Q", data, 0x99b18 + 6 * 8)[0] == image.OPTIONAL_HEADER.ImageBase + 0x7d390
                        and data[0x7ca03:0x7ca06].hex() == "ff5030"
                        and data[0x7d39f:0x7d3a4].hex() == "4883791800"
                        and data[0x7ccc0:0x7ccc5].hex() == "0fb64120c3"
                        and data[0x7acfd:0x7ad01].hex() == "4c8d5610"
                        and data[0x7ad14:0x7ad17].hex() == "897e4c"
                        and data[0x7a4c9:0x7a4cd].hex() == "488b5e28"
                        and data[0x7a50f:0x7a513].hex() == "48894630"
                        and data[0x7de29:0x7de32].hex() == "8b412483e801894124",
                        "Hf1 archived texture ownership and lock")
                sound, head = HF1["loadLookup"]["soundOpen"]
                verify_samples(data, HF1["loadLookup"]["samples"])
                verify_sources(data, HF1["loadLookup"]["sourceSearch"])
                verify_block_copy(data, image.OPTIONAL_HEADER.ImageBase, HF1["loadLookup"]["blockCopy"])
                create, head_actor = HF1["loadLookup"]["actorFrames"]["create"]
                require(int(create, 0) == 0x14100 and 24 <= len(head_actor) <= 48 and
                        data.startswith(bytes.fromhex(head_actor), 0x14100), "Hf1 prepared actor create")
                verify_props(data, image.OPTIONAL_HEADER.ImageBase, HF1["loadLookup"]["props"])
                require(data[0x59cb7:0x59cbb].hex() == "498b4f10" and
                        data[0x59ccf:0x59cd3].hex() == "4c8d7108", "Hf1 sound filename")
                duplicate, signature = HF1["loadLookup"]["duplicate"]
                require(int(duplicate, 0) == 0x81f26 and data.startswith(bytes.fromhex(signature), 0x81f26)
                        and data[0x81f02:0x81f05].hex() == "418bf0"
                        and data[0x81f1e:0x81f22].hex() == "4c8d4710"
                        and data[0x80eb7:0x80ec4].hex() == "e83410000085c075390fbae609",
                        "Hf1 mono DirectSound duplicate")
                for name, pos in (("tickFrames", 0x4ce67), ("tickModel", 0x35fc0), ("tickSet", 0x1ea50),
                                  ("position", 0x1f021), ("rotation", 0x1f22b), ("scale", 0x1f3d2)):
                    address, prefix = HF1["pacing"]["animation"][name]
                    require(int(address, 0) == pos and 24 <= len(prefix) <= 128 and
                            data.startswith(bytes.fromhex(prefix), pos), f"invalid Hf1 model site {name}")
                require(struct.unpack_from("<Q", data, 0x949d8)[0] == image.OPTIONAL_HEADER.ImageBase + 0x35fc0
                        and data.startswith(bytes.fromhex("e86d8afeff"), 0x35fde)
                        and data.startswith(bytes.fromhex("e98c1bfdff"), 0x4cebf)
                        and data.startswith(bytes.fromhex("ff5028"), 0x4ce77)
                        and data.startswith(bytes.fromhex("807918007406015120895128"), 0x1ea65)
                        and data.startswith(bytes.fromhex("807908000f841c010000"), 0x1eaef)
                        and data.startswith(bytes.fromhex("e850030000"), 0x1eb1b)
                        and data.startswith(bytes.fromhex("498b8ea0010000"), 0x1ef23)
                        and data.startswith(bytes.fromhex("f3440f100529420700"), 0x1eec6)
                        and data[0x930f8:0x930fc] == struct.pack("<f", 40), "invalid Hf1 interpolation ABI")
                addr, prefix = HF1["pacing"]["rotation"]
                require(int(addr, 0) == 0x30ba0 and len(prefix) >= 32 and
                        data.startswith(bytes.fromhex(prefix), 0x30ba0) and
                        data.startswith(bytes.fromhex("660f2f05ff1706007238"), 0x30bb9) and
                        data[0x923c0:0x923c8] == struct.pack("<d", 1.0), "invalid Hf1 rotation branch")
                for key, offset in (("weather", 0x4eb30), ("weatherCall", 0x65f16),
                                    ("weatherSector", 0x4ebb3), ("weatherTime", 0x4ec26),
                                    ("weatherRain", 0x4ef41), ("weatherAlpha", 0x4f0c6),
                                    ("weatherCount", 0x4f201), ("weatherDensity", 0x4f855),
                                    ("weatherWind", 0x4fac3), ("weatherSway", 0x4fc70),
                                    ("weatherStride", 0x50357)):
                    address, prefix = HF1["pacing"][key]
                    require(int(address, 0) == offset and 24 <= len(prefix) <= 128 and
                            data.startswith(bytes.fromhex(prefix), offset),
                            f"invalid Hf1 weather update {key}")
                require(data[0x65f19] == 0xe8 and 0x65f1e + int.from_bytes(
                    data[0x65f1a:0x65f1e], 'little', signed=True) == 0x4eb30 and
                    data.startswith(bytes.fromhex("f6814003000001"), 0x4eba6) and
                    0x4ec2c + struct.unpack_from("<i", data, 0x4ec28)[0] == 0xb0c28 and
                    data.startswith(bytes.fromhex("398750030000"), 0x4f227) and
                    data.startswith(bytes.fromhex("4c8bb748030000418bc70f57c0"), 0x4fab6) and
                    data.startswith(bytes.fromhex("7465418b5e44031da50f0600"), 0x4fc77) and
                    data.startswith(bytes.fromhex("0f28c6410f14c0f20f11442440f2410f114630f3410f117e38"), 0x4fcde),
                    "Hf1 native weather loop")
                startup = HF1["loadLookup"]["startup"]
                for key, offset in (("timer", 0x6e740), ("present", 0x706b0), ("voices", 0x82a70),
                                    ("lightLoad", 0x28680), ("lightRead", 0x8eb40),
                                    ("addSound", 0x50dc9), ("removeSound", 0x51353), ("popSound", 0x51449),
                                    ("addMiss", 0x50df9), ("addFound", 0x50ec5),
                                    ("removeMiss", 0x5136f), ("removeFound", 0x5137f),
                                    ("popMiss", 0x51472), ("popLast", 0x5146b), ("popMiddle", 0x5147f),
                                    ("lightClear", 0x281d0), ("lightCopy", 0x28250),
                                    ("vertexScan", 0x6a7eb), ("vertexFirst", 0x6a800),
                                    ("vertexNew", 0x6a876), ("vertexDestroy", 0x6a5f0),
                                    ("indexScan", 0x5d4b1), ("indexFirst", 0x5d4c0),
                                    ("indexNew", 0x5d535), ("indexDestroy", 0x5cba0),
                                    ("enumFrames", 0x1b050), ("enumNode", 0x1b0e0),
                                    ("enumReset", 0x1b06e), ("enumRemoved", 0x1b2a1), ("modelHeader", 0x61ed0),
                                    ("engineNew", 0x8da80), ("engineMalloc", 0x8ec3c), ("engineFree", 0x8ec78),
                                    ("setState", 0x18ed0), ("getState", 0x18740)):
                    address, prefix = startup[key]
                    require(int(address, 0) == offset and 12 <= len(bytes.fromhex(prefix)) <= 24 and
                            data.startswith(bytes.fromhex(prefix), offset),
                            f"Hf1 startup {key}")
                require(data[0x1b090:0x1b0ad].hex() == "488b9858010000448bce4c8bc548897c2420498bd6488bc8e833000000"
                        and data[0x1b105:0x1b111].hex() == "664181f9ffff0f8488000000"
                        and data[0x1b1a2:0x1b1a9].hex() == "498b9f18010000"
                        and data[0x1b28e:0x1b2a1].hex() == "498bd4498bcf41ffd583f802745483f801744b"
                        and data[0x1b2c0:0x1b2dd].hex() == "488b9858010000458bce4d8bc448896c2420498bd5488bc8e803feffff"
                        and struct.unpack_from("<i", data, 0x1b071)[0] + 0x1b079 == 0xc0f70
                        and struct.unpack_from("<i", data, 0x1b2a4)[0] + 0x1b2a8 == 0xc0f70
                        and data[0x1b0c9:0x1b0ce].hex() == "b80d000080", "Hf1 frame walk and callback")
                for target, mask in zip(struct.unpack_from("<15I", data, 0x1b308),
                                        (1, 2, 4, 8, 16, 32, 64, 256, 128, 1024, 512, 0, 0, 4096, 8192)):
                    require((target == 0x1b2a1 if not mask else data.startswith(b"\xb8" + struct.pack("<I", mask), target)),
                            "Hf1 frame type mask")
                require(data.startswith(bytes.fromhex("33d2e8a3cc02008905b363260085c0790d"), 0x61e9c) and
                        data.startswith(bytes.fromhex("41b804000000"), 0x61eba) and
                        data.startswith(bytes.fromhex("8bc8e869cc02008b8424800000003534445300"), 0x61ed0) and
                        data.startswith(bytes.fromhex("83bc24880000001d"), 0x61f18) and
                        data.startswith(bytes.fromhex("8b0d105f2600e8fbc70200"), 0x62346) and
                        data.startswith(bytes.fromhex("c705ed5e2600ffffffff"), 0x62365) and
                        data.startswith(bytes.fromhex("ff25ba2b0000ff25ac2b0000ff259e2b0000ff25882b0000"), 0x8eb40),
                        "Hf1 4DS handle and header")
                for slot, function in ((0x78, 0x28250), (0x128, 0x281d0), (0x130, 0x28680)):
                    require(struct.unpack_from("<Q", data, 0x93620 + slot)[0] ==
                            image.OPTIONAL_HEADER.ImageBase + function, "Hf1 lit object methods")
                require(data.startswith(bytes.fromhex("ff90280100004883bf2802000000752e"), 0x286b9) and
                        data.startswith(bytes.fromhex("41b80f000000488d5507418bcee88e630600"), 0x287a0) and
                        data.startswith(bytes.fromhex("80f921"), 0x28804) and
                        data.startswith(bytes.fromhex("48638190020000"), 0x281df) and
                        data.startswith(bytes.fromhex("c6840a9802000000"), 0x281ee) and
                        data.startswith(bytes.fromhex("488b8cdfa8020000"), 0x28210) and
                        any(imp.name == b"dtaRead" and imp.address == image.OPTIONAL_HEADER.ImageBase + 0x91700
                            for desc in image.DIRECTORY_ENTRY_IMPORT for imp in desc.imports),
                        "Hf1 lightmap layout and read thunk")
                heap_dll = b"api-ms-win-crt-heap-l1-1-0.dll"
                heap = {imp.name: imp.address - image.OPTIONAL_HEADER.ImageBase
                        for desc in image.DIRECTORY_ENTRY_IMPORT if desc.dll.lower() == heap_dll
                        for imp in desc.imports}
                require(heap.get(b"malloc") == 0x91458 and heap.get(b"free") == 0x91478 and
                        data.startswith(bytes.fromhex("e8ae1100004885c07519"), 0x8da89) and
                        data.startswith(bytes.fromhex("ff2516280000"), 0x8ec3c) and
                        data.startswith(bytes.fromhex("ff25fa270000"), 0x8ec78), "Hf1 LS3DF allocation")
                require(data.startswith(bytes.fromhex("4533c0ba02000000488b4838488b01ff9090000000"), 0x5a726) and
                        data.startswith(bytes.fromhex("4533c033d2488b4838488b01ebab"), 0x5a77c),
                        "Hf1 dormant spatial mode")
                # The gate sites precede the scalar loop back edges. Verify
                # the live bases and counts, saved registers and pop targets.
                for pos, code in (
                        (0x50db0, "48895c24104889742418574883ec20488bb9a8010000488bf2"),
                        (0x50dd8, "0f1f8400000000004839370f84dc0000004883c70883e80175ee488bb9a8010000"),
                        (0x51340, "48895c2408574883ec208b81b4010000488bda"),
                        (0x5135d, "85c0740e48391a74194883c20883e80175f2"),
                        (0x51405, "48638fb401000085c97e624c8b87a801000083f901752d"),
                        (0x51449, "448d49ff498bd0418bc14585c9740e48391a74224883c20883e80175f248391a7507"),
                        (0x5147f, "488b5c243033c044898fb4010000498b4cc8f848890a4883c4205fc3")):
                    require(data.startswith(bytes.fromhex(code), pos), "Hf1 sector sound membership")
                require(data.startswith(bytes.fromhex("405355565741544155415641574883ec38"), 0x5d490) and
                        data.startswith(bytes.fromhex("4d8bf1418be8448be24c8be94c8d7918"), 0x5d4a1) and
                        data.startswith(bytes.fromhex("396f4c72164d8bc68bd5488bcfe86402000083f8ff"), 0x5d4ca) and
                        data.startswith(bytes.fromhex("493b1f758b"), 0x5d530) and
                        data.startswith(bytes.fromhex("49893ee9ed000000"), 0x5d617) and
                        data.startswith(bytes.fromhex("4c8d6120498b0c24488b19483bd9745a"), 0x5d75b) and
                        data.startswith(bytes.fromhex("4c8b7320418b7e0c2bfd7967"), 0x5d770) and
                        data.startswith(bytes.fromhex("488b41208b500c443bc27305488b09eb04488b4910"), 0x5d903) and
                        data.startswith(bytes.fromhex("e822efffffba58000000"), 0x5dc79) and
                        data.startswith(bytes.fromhex("e841eeffffba58000000"), 0x5dd5a) and
                        data.startswith(bytes.fromhex("e871edffffba58000000"), 0x5de2a), "Hf1 index allocation scan")
                require(data.startswith(bytes.fromhex("458bf8448be24c8be9"), 0x6a7c5) and
                        data.startswith(bytes.fromhex("8bac24c000000080bc24d8000000000f858b000000"), 0x6a7d6) and
                        data.startswith(bytes.fromhex("396f5472164d8bc68bd5488bcfe87e02000083f8ff"), 0x6a810) and
                        data.startswith(bytes.fromhex("488b431080781900"), 0x6a82b) and
                        data.startswith(bytes.fromhex("493b5d18758a"), 0x6a870) and
                        data.startswith(bytes.fromhex("49394d20"), 0x6aa32) and
                        data.startswith(bytes.fromhex("e8d426ffff49893e"), 0x6aa57) and
                        data.startswith(bytes.fromhex("4c8d6128498b0c24488b19483bd9745a"), 0x6aabb) and
                        data.startswith(bytes.fromhex("4c8b7320418b7e0c2bfd7967"), 0x6aad0) and
                        data.startswith(bytes.fromhex("48c7c0ffffffff"), 0x6ab25) and
                        data.startswith(bytes.fromhex("488b41208b500c443bc27305488b09eb04488b4910"), 0x6ac63) and
                        data.startswith(bytes.fromhex("488b42208b480c443bc1733d488b12"), 0x6ae93) and
                        data.startswith(bytes.fromhex("488b5210"), 0x6aedc) and
                        data.startswith(bytes.fromhex("e828f6ffff"), 0x6afc3), "Hf1 vertex allocation scan")
                for slot, function in ((0x78, 0x706b0), (0x1f8, 0x70690), (0x200, 0x6e740)):
                    require(struct.unpack_from("<Q", data, 0x97f20 + slot)[0] ==
                            image.OPTIONAL_HEADER.ImageBase + function, "Hf1 IGraph virtuals")
                require(data[0x706c8:0x706cd].hex() == "e8a3230100" and
                        data[0x6e76b:0x6e76f].hex() == "3bc67324" and
                        data[0x6e775:0x6e77b].hex() == "ff1575290200", "Hf1 presentation and pacing")
                require(int(sound, 0) == 0x81ef0 and data.startswith(bytes.fromhex(head), 0x81ef0)
                        and data.startswith(bytes.fromhex("488b5328"), 0x81f0e)
                        and data.startswith(bytes.fromhex("488b4818"), 0x81f22)
                        and data.startswith(bytes.fromhex("ff5028"), 0x81f29), "Hf1 voice creation")
                for key, offset in (("child", 0x1b3a0), ("link", 0x1b620), ("unlink", 0x1bd50), ("name", 0x1c690),
                                    ("model", 0x1c5a0), ("reset", 0x1bef0), ("copy", 0x1aed0),
                                    ("image", 0x1ba50)):
                    address, prefix = changes[key]
                    require(int(address, 0) == offset and data.startswith(bytes.fromhex(prefix), offset),
                            f"unexpected frame writer {key}")
                # LinkTo's inlined AddChild, RemoveChild and the five name writers.
                for at, field in ((0x1b642, 0x140), (0x1b6d2, 0x140), (0x1bde4, 0x140),
                                  (0x1b6bd, 0x148), (0x1b6e5, 0x158), (0x1bd63, 0x150), (0x1bd76, 0x158),
                                  (0x1bd9e, 0x148), (0x1c718, 0x110), (0x1c659, 0x110),
                                  (0x1bfc7, 0x110), (0x1afc6, 0x110), (0x1bab9, 0x110)):
                    require(struct.unpack_from("<I", data, at + 3)[0] == field, f"frame writer at {at:x}")
                find, prefix = HF1["loadLookup"]["find"]
                require(int(find, 0) == 0x4b720 and data.startswith(bytes.fromhex(prefix), int(find, 0)),
                        "unexpected scene FindFrame")
                require(data.startswith(bytes.fromhex("664181f8ffff"), 0x1b3f8) and
                        data.startswith(bytes.fromhex("4185c7"), 0x1b478) and
                        data.startswith(bytes.fromhex("81e300000200410fbae710"), 0x1b495),
                        "Hf1 frame type and literal name filters")
                for i, mask in enumerate((1, 2, 4, 8, 16, 32, 64, 256, 128, 0, 512, 0, 0, 4096, 8192)):
                    label = struct.unpack_from("<I", data, 0x1b5b4 + i * 4)[0]
                    require(label == 0x1b4b9 if not mask else
                            data.startswith(b"\xb8" + struct.pack("<I", mask), label), "Hf1 frame type switch")
                for at, displacement in ((0x4b735, 0x278), (0x4b74f, 0x280), (0x1b400, 0x130),
                                         (0x1b486, 0x110), (0x1b4b9, 0x148), (0x1b4e3, 0x158)):
                    offset = at + (2 if at == 0x1b400 else 3)
                    require(struct.unpack_from("<I", data, offset)[0] == displacement, "unexpected frame lookup layout")
                for at, op, key in ((0x6ec0c, "488905", "window"), (0x6eb79, "8b05", "width"),
                                    (0x6eb65, "8b05", "height")):
                    disp = at + len(op) // 2
                    require(data.startswith(bytes.fromhex(op), at) and
                            disp + 4 + struct.unpack_from("<i", data, disp)[0] == int(render[key], 0),
                            f"unexpected IGraph window setup for {key}")
                fog = int(render["fogProcess"][0], 0)
                require(data[fog:fog+12].hex() == render["fogProcess"][1] and
                        data[fog+10:fog+15].hex() == "4c8b5c2440" and
                        data[fog+30:fog+35].hex() == "448b542448" and
                        all(data[site] == 0xe8 and site + 5 + struct.unpack_from("<i", data, site+1)[0] == fog
                            for site in (0xb047, 0x29fc7, 0x2a2f8, 0x3852c, 0x421cf)) and
                        data[0x67ef4:0x67ef9].hex() == "f6d0880413",
                        "unexpected software vertex fog signature, callers or inverse alpha")
                addr = int(render["driverRender"][0], 0)
                def slot(table, index):
                    return struct.unpack_from("<Q", data, table + index * 8)[0] - image.OPTIONAL_HEADER.ImageBase
                for name, table in (("object", 0x94f78), ("lit", 0x93620),
                                    ("billboard", 0x92058), ("shadow", 0x965b0),
                                    ("object", 0x96808), ("object", 0x969b8)):
                    target = slot(table, 27)
                    require(target == int(render[name][0], 0) and data[target:target+12].hex() == render[name][1],
                            f"unexpected {name} face-group virtual method")
                copy = int(render["copy"][0], 0)
                require(data[copy:copy+12].hex() == render["copy"][1] and data[0x58454] == 0xe8 and
                        struct.unpack_from("<i", data, 0x58455)[0] + 0x58459 == copy,
                        "unexpected single-mesh position copy")
                offsets = {k: int(v, 0) for k, v in render["groups"].items()}
                require(offsets == dict(entrySort=8, entryGroup=24, entrySector=32, entryTexture=40, entryEnv=48,
                                        visualData=16, visualLods=560, shadowOwner=552, lodFirst=40, lodDef=72,
                                        lodCache=80, lodCacheFirst=96, defRigid=16, vertexPos=296,
                                        materialTexture=16, textureName=48, billboardAxis=656, billboardMode=660),
                        "unexpected draw layout")
                for table in (0x96808, 0x969b8):
                    require(slot(table, offsets["vertexPos"] // 8) == 0x57180 and
                            data[0x571bc:0x571c2].hex() == "ff9038010000" and
                            data[0x571c2:0x571c6].hex() == "488b4b50" and
                            data[0x571cb:0x571ce].hex() == "8b5360", "unexpected GetVertexPos")
                for at, signature in ((0x66fbe, "ff90d8000000"), (0x675a5, "ff90d8000000"),
                                      (0x3b198, "4c8b6a18"), (0x2a95b, "488b7218"), (0xb427, "4c8b7a18"),
                                      (0x563e7, "488b8328020000"), (0x57f09, "f7811c02000000000100"),
                                      (0x57f30, "488b5b10"), (0x57f52, "488b8cf330020000"),
                                      (0x57f5f, "488b5148"), (0x57f7c, "2b5a10"), (0x57f83, "8b51604533c0488b4950"),
                                      (0x5838b, "488b4520448b6d28"),
                                      (0x2d0ed, "488b5710"), (0x7a21e, "48894630"), (0x7a50f, "48894630"),
                                      (0x7495, "c7831802000042425244"), (0x74b3, "48c7839002000002000000"),
                                      (0x86be, "8b8390020000"), (0x86ca, "8b8394020000")):
                    require(data[at:at+len(signature)//2].hex() == signature, f"unexpected face group at {at:#x}")
                require(slot(0x95e38, 24) == 0x4b370 and data[0x4b3da:0x4b3dd].hex() == "48c783" and
                        struct.unpack_from("<I", data, 0x4b3dd)[0] == int(HF1["factory"]["frameOwner"], 0) and
                        data[0x4b40c:0x4b41a].hex() == "837b08007e08488b03488bcbff10",
                        "unexpected scene DeleteFrame owner or release")
                read = HF1["input"]["keyboardUpdate"]
                addr_keys = int(read[0], 0)
                require(slot(0x97f20, 38) == addr_keys and data[addr_keys:addr_keys + 12].hex() == read[1] and
                        data[0x74e5a:0x74e5d].hex() == "4c8d05" and
                        0x74e61 + struct.unpack_from("<i", data, 0x74e5d)[0] == int(HF1["input"]["keyboard"], 0),
                        "unexpected keyboard update or state")
                addr_mouse, prefix = HF1["input"]["mouseUpdate"]
                state = int(HF1["input"]["mouse"], 0)
                require(slot(0x97f20, 55) == int(addr_mouse, 0) and
                        data[int(addr_mouse, 0):int(addr_mouse, 0) + 12].hex() == prefix and
                        data[0x74f9f:0x74fa2].hex() == "4c8d05" and
                        0x74fa6 + struct.unpack_from("<i", data, 0x74fa2)[0] == state and
                        data[0x74fa6:0x74fab].hex() == "ba10000000", "unexpected Hf1 mouse sample")
                for axis in range(3):
                    get = slot(0x97f20, 56 + axis)
                    require(data[get:get + 2] == b"\x8b\x05" and
                            get + 6 + struct.unpack_from("<i", data, get + 2)[0] == state + axis * 4,
                            "unexpected Hf1 mouse axis")
                lifetime = HF1["lifetime"]
                for key, (rva, sig) in lifetime.items():
                    require(data.startswith(bytes.fromhex(sig), int(rva, 0)), f"unexpected LS3D lifetime site {key}")
                require(slot(0x92e18, 0) == int(lifetime["frame"][0], 0) == int(HF1["frames"]["release"], 0) and
                        slot(int(HF1["steamships"]["soundMethods"], 0), 0) == 0x1bd20 and
                        slot(0x945e8, 0) == int(lifetime["level"][0], 0) and
                        slot(0x94648, 0) == int(lifetime["mesh"][0], 0) and
                        slot(0x92e18, 16) == int(lifetime["deleting"][0], 0) and
                        data[0x3272d:0x32736].hex() == "8b410883e801894108" and data[0x21e6d] == 0xe8 and
                        0x21e72 + struct.unpack_from("<i", data, 0x21e6e)[0] == int(lifetime["destroy"][0], 0),
                        "unexpected LS3D release, mesh reference or base destructor")
                geometry = {key: int(value, 0) for key, value in HF1["geometry"].items()}
                # Dword displacements on visual accesses, disp8 inside the smaller records.
                offsets = (
                    (0x387f9, "c783", "visualType", "I"), (0x3b1bf, "488b81", "visualMesh", "I"),
                    (0x5c70a, "f20f1183", "boundCentre", "I"), (0x5c725, "f30f118b", "boundRadius", "I"),
                    (0x3b998, "f687", "objectFlags", "I"), (0x32819, "3b59", "meshLods", "B"),
                    (0x32820, "488b4cdf", "meshLod0", "B"), (0x32d1d, "448b43", "lodVerts", "B"),
                    (0x326eb, "488b49", "lodVb", "B"), (0x326e8, "8b51", "lodFirstVert", "B"),
                    (0x32304, "448b41", "lodGroups", "B"), (0x32320, "488b41", "lodFirstGroup", "B"),
                    (0x31b08, "488b42", "groupMat", "B"), (0x32710, "0341", "groupFaces", "B"),
                    (0x32713, "488b49", "groupNext", "B"), (0x3ba08, "498b55", "groupD3dIb", "B"),
                    (0x3235f, "486371", "groupFirstIndex", "B"), (0x31b1f, "f740", "materialFlags", "B"),
                    (0x6b3e9, "8951", "vbFvf", "B"), (0x6b3fa, "8959", "vbStride", "B"),
                    (0xb2e3, "488b4b", "vbD3d", "B"),
                )
                require({k for _, _, k, _ in offsets} == set(geometry), "unverified geometry binding")
                for at, op, k, fmt in offsets:
                    require(data.startswith(bytes.fromhex(op) + struct.pack("<" + fmt, geometry[k]), at),
                            f"mesh field {k} at {at:#x}")
                require(data[0x387ff:0x38803] == b"OBJ_" and data[0x3b99e] == 0x40 and
                        slot(0x94f78, 27) == 0x3b170 and slot(0x93620, 27) == 0x2a8f0,
                        "unexpected visual type or object transform selection")
                lights = {key: int(value, 0) for key, value in HF1["lights"].items()}
                require(slot(lights["sceneTable"], 13) == 0x4b670 and
                        data[0x4b6a5:0x4b6a9].hex() == "0fbae312" and
                        [slot(lights["light"], n) for n in (9, 20, 22, 23, 25, 26)] ==
                        [0x22410, 0x22240, 0x220b0, 0x221d0, 0x22460, 0x21f80] and
                        slot(lights["flare"], 36) == 0x76f0 and data[0x77d2:0x77d5].hex() == "83f801",
                        "unexpected light or sky flare virtual functions")
                for at, op, key in ((0x220b7, "f20f1181", "color"), (0x220c8, "f30f1091", "power"),
                                    (0x220fa, "8b91", "count"), (0x22110, "498b80", "sectors"),
                                    (0x22466, "8b81", "type"), (0x22472, "f30f11a9", "range"),
                                    (0x21fa7, "f3440f1181", "cone"), (0x776f, "8b83", "glows")):
                    require(data.startswith(bytes.fromhex(op) + struct.pack("<I", lights[key]), at),
                            f"unexpected light or flare field {key}")
                frames = HF1["frames"]
                require(slot(0x97f20, 0) == 0x6d1f0 and
                        [slot(0x992e8, n) for n in (1, 3, 4, 5, 6, 11, 12, 13, 14)] ==
                        [0x77f50, 0x77830, 0x76af0, 0x77db0, 0x78800, 0x77330, 0x78490, 0x77260, 0x78710] and
                        [slot(0x96c60, n) for n in (0, 6, 9, 10, 11, *range(20, 35))] ==
                        [0x1bd20, 0x1cc30, 0x5a3d0, 0x1c690, 0x1b620, 0x59be0, 0x59ae0, 0x5a4b0, 0x5a410,
                         0x59f60, 0x5a3e0, 0x5a5f0, 0x5a0f0, 0x5a040, 0x5a0c0, 0x59a20, 0x59970, 0x59990,
                         0x59a00, 0x5a130], "unexpected IShow or sound operations")
                require(slot(0x92738, 20) == 0x14100 and slot(0x95e38, 47) == 0x4c3d0 and
                        [slot(0x949b0, n) for n in (0, 6, 9, 10, 11, 24, 25, 26, 29, 31, 34)] ==
                        [0x1bd20, 0x1cc30, 0x1c790, 0x35cb0, 0x1b620, 0x35b40, 0x358d0,
                         0x35fa0, 0x35860, 0x358b0, 0x354a0] and slot(0x91a30, 2) == 0x5ab0,
                        "unexpected model, placement or animation slot")
                # I3D_model::Open sets the filename, Close releases and clears the same pointer.
                model_name = struct.pack("<I", int(frames["modelName"], 0))
                require(slot(0x949b0, 20) == 0x35950 and slot(0x949b0, 21) == 0x354c0 and
                        data.startswith(bytes.fromhex("48898b") + model_name, 0x35a0e) and
                        data.startswith(bytes.fromhex("488b8f") + model_name, 0x3552f) and
                        data.startswith(bytes.fromhex("48c787") + model_name + bytes(4), 0x35559),
                        "unexpected Hf1 model name")
                for table in (0x92e18, 0x949b0, 0x93108, 0x923d8):
                    require([slot(table, n) for n in (0, 6, 9, 13, 14)] ==
                            [int(frames["release"], 0), 0x1cc30, 0x1c790, 0x1b050, 0x1b360],
                            f"unexpected frame slots at {table:#x}")
                for at, op, k, fmt in ((0x1bd24, "8b41", "refs", "B"), (0x1b111, "8b81", "type", "I"),
                                       (0x1dc1e, "488d4b", "local", "B"), (0x1dc5a, "f30f5883", "scale", "I"),
                                       (0xa605, "488d91", "rotation", "I")):
                    require(data.startswith(bytes.fromhex(op) + struct.pack("<" + fmt, int(frames[k], 0)), at),
                            f"frame field {k} at {at:#x}")
                require(data.startswith(bytes.fromhex("498be8"), 0x1b066) and
                        data.startswith(bytes.fromhex("ff5068"), 0x1b384) and
                        data.startswith(bytes.fromhex("81e1dffeffff"), 0x1ca28) and
                        data.startswith(bytes.fromhex("e8a6500200"), 0xa6b5) and
                        b"?Make@S_quat@@QEAAXAEBUS_matrix@@@Z" in exports, "frame transforms and enumeration")
                # SetState(18) restores the all-geometry recompute flag.
                # The driver tests that same state for mirrors, sectors
                # and the near sector, separately from camera and sound.
                require(slot(0x92738, 5) == 0x18ed0 and slot(0x92738, 6) == 0x18740
                        and data[0x1875f:0x18769].hex() == "488d0d9a8309008b0481"
                        and data[0x18fa8:0x18faf].hex() == "899cbe000b0b00"
                        and data[0x18f18:0x18f27].hex() == "0fb6843e1c9301008b8c86dc920100"
                        and struct.unpack_from("<I", data, 0x192dc + data[0x1931c + 18] * 4)[0] == 0x191d7
                        and data[0x191d7:0x191e6].hex() == "85db0f84c9fdffffc6050a44090001"
                        and all(data[at:at + 2] == b"\x83\x3d" and data[at + 6] == 0
                                and at + 7 + struct.unpack_from("<i", data, at + 2)[0] == 0xb0b00 + 18 * 4
                                for at in (0x653fa, 0x65b20, 0x66273)), "hidden visual state")
                require(slot(0x92738, 7) == addr and data[addr:addr+12].hex() == render["driverRender"][1]
                        and slot(0x95e38, 20) == 0x4c3b0 and slot(0x95e38, 21) == 0x4c140
                        and data[0x4c140:0x4c143].hex() == "488bd1" and data[0x4c14d:0x4c151].hex() == "48ff6038",
                        "unexpected driver or scene render slots")
                camera = HF1["camera"]
                sector = int(camera["getSector"][0], 0)
                table = int(camera["vtable"], 0)
                require(slot(0x95e38, 45) == sector and data[sector:sector+12].hex() == camera["getSector"][1]
                        and [slot(table, n) for n in (17, 20, 21, 22, 26)] ==
                        [0xd810, 0xd010, 0xd0b0, 0xd290, 0xcfa0], "unexpected LS3D camera slots")
                for at, op, k, shift in (
                        (0x64515, "488b8a", "active", 0), (0x64810, "413981", "serial", 0),
                        (0x64819, "498b89", "sector", 0), (0xd840, "4883b9", "owner", 0),
                        (0xd088, "f30f11b3", "params", 0), (0xd081, "80bb", "params", 0x1c),
                        (0xd893, "488dbe", "params", 0x24), (0xd953, "4c8d86", "params", 0x64),
                        (0xd95d, "488d8e", "params", 0xa4), (0xd96c, "488d96", "params", 0x124),
                        (0xd977, "4c8d86", "params", 0x1a4), (0xd981, "488d8e", "params", 0x1e4),
                        (0xd9bd, "4c8d86", "params", 0x224), (0xd9ce, "488d8e", "params", 0x264),
                        (0xde3b, "8986", "end", -4)):
                    require(data.startswith(bytes.fromhex(op) + struct.pack("<I", int(camera[k], 0) + shift), at),
                            f"unexpected camera field {k} at {at:#x}")
                require(data[0x64866:0x64868].hex() == "c605" and
                        0x6486d + struct.unpack_from("<i", data, 0x64868)[0] == int(camera["invalidate"], 0),
                        "unexpected camera geometry invalidation")
                for pos, stage in ((0x6623e, 1), (0x668e4, 2)):
                    require(data[pos:pos+11] == b"\xb9" + struct.pack("<I", stage) + bytes.fromhex("ff9580010000"),
                            "unexpected scene stage dispatch")
        if key == "rw_data.dll":
            require(names.issubset(exports) and imports.count((b"kernel32.dll", b"CreateFileA")) == 1,
                    "unrecognized rw_data file layer")
        else:
            require(imports.count((b"rw_data.dll", opened)) == 1, f"{key} does not import the expected reader")


def verify_profile(exe, profile=HF1):
    """Re-establish game-thread lifecycle facts without loading any of the release DLLs."""
    import capstone
    with pefile.PE(data=exe, fast_load=True) as image:
        image.parse_data_directories(directories=[1, 3])
        heap = {i.name: i.address - image.OPTIONAL_HEADER.ImageBase for dll in image.DIRECTORY_ENTRY_IMPORT
                if dll.dll.lower() == b"api-ms-win-crt-heap-l1-1-0.dll" for i in dll.imports}
        reads = {i.address - image.OPTIONAL_HEADER.ImageBase for dll in image.DIRECTORY_ENTRY_IMPORT
                 for i in dll.imports if dll.dll.lower() == b"rw_data.dll" and i.name == b"dtaRead"}
        ranges = {f.struct.BeginAddress: f.struct.EndAddress for f in image.DIRECTORY_ENTRY_EXCEPTION}
        starts = set(ranges)
        code = image.get_memory_mapped_image()
        image_base = image.OPTIONAL_HEADER.ImageBase
        require(image.FILE_HEADER.Machine == 0x8664, "expected AMD64")
    dis = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    dis.detail = True
    layout = profile["mission"]
    sites = {}
    for key in ("Open", "Close", "UnInit", "Tick", "ExecuteMenu"):
        address, prefix = layout["functions"][key]
        rva = int(address, 0)
        require(rva in starts and code[rva:rva + 12].hex() == prefix, f"invalid Hf1 entry for {key}")
        sites[key] = rva

    def ins(at, op):
        i = next(dis.disasm(code[at:at + 15], at, count=1), None)
        require(i and i.mnemonic == op, f"expected {op} at {at:#x}")
        return i

    def rip(at, op="mov", operand=1):
        i = ins(at, op)
        require(i.operands[operand].type == capstone.x86.X86_OP_MEM and
                i.operands[operand].mem.base == capstone.x86.X86_REG_RIP, f"expected RIP at {at:#x}")
        return i.address + i.size + i.disp

    def field(at, op, key, size, source=layout, adjust=0):
        i = ins(at, op)
        mem = [x for x in i.operands if x.type == capstone.x86.X86_OP_MEM]
        require(len(mem) == 1 and mem[0].size == size and i.disp + adjust == int(source[key], 0),
                f"bad {key} at {at:#x}")

    body = profile["bodyCollision"]
    bullets = profile["bullets"]
    for key, at in (("cast", 0x1c74b1), ("result", 0x1c74dc), ("terminal", 0x1c7d2a),
                    ("part", 0x1c7d8b), ("partResult", 0x1c7e01)):
        pos, signature = bullets[key]
        require(int(pos, 0) == at and code.startswith(bytes.fromhex(signature), at),
                f"Hf1 projectile {key}")
    field(0x1c712c, "mov", "array", 8, bullets)
    field(0x1c7133, "mov", "array", 8, bullets, -8)
    field(0x1c7dea, "lea", "humanParts", 8, bullets)
    field(0x1c757d, "mov", "owner", 8, bullets)
    field(0x1c7442, "mov", "count", 4, body)
    field(0x1c7455, "mov", "proxies", 8, body)
    require(ins(0x1c7119, "mov").op_str == "r13, rcx" and
            ins(0x1c741a, "imul").op_str == "r15, rsi, 0x70" and
            rip(0x1c74d0, "lea") == int(profile["collision"]["self"], 0) and
            ins(0x1c74d7, "call").operands[0].imm == int(profile["pacing"]["shotDynamic"][0], 0) and
            ins(0x1c7dfc, "call").operands[0].imm == int(profile["pacing"]["shotSkeleton"][0], 0) and
            ins(0x1c7d60, "jbe").operands[0].imm == 0x1c76df,
            "Hf1 projectile ray and skeleton dispatch")
    for at, op, disp in ((0x1c74b9, "lea", 0x30), (0x1c74c2, "lea", -0x60), (0x1c74c6, "lea", 0x68),
                         (0x1c74cb, "lea", 0x78), (0x1c74fb, "movss", -0x30), (0x1c750a, "movss", -0x70),
                         (0x1c75f8, "movss", 0x28), (0x1c763e, "mov", 0x30), (0x1c813d, "cmp", 0x38),
                         (0x1c8168, "cmp", 0x60), (0x1c8187, "movzx", 0x68), (0x1c81cc, "movsd", 0x48),
                         (0x1c8227, "mov", 0x40)):
        require(ins(at, op).disp == disp, f"Hf1 shot or stack field at {at:#x}")
    require(ins(0x1c751b, "movaps").op_str == "xmm0, xmm15" and
            ins(0x1c7545, "comiss").op_str == "xmm0, xmm8", "Hf1 shot endpoint registers")
    for key in ("activate", "deactivate", "update"):
        pos, signature = body[key]
        require(int(pos, 0) in starts and code.startswith(bytes.fromhex(signature), int(pos, 0)),
                f"Hf1 human moving collision {key}")
    field(0x198e47, "cmp", "enabled", 1, body)
    field(0x199054, "mov", "count", 4, body)
    field(0x199070, "mov", "proxies", 8, body)
    field(0x19908b, "test", "flags", 1, body)
    require(ins(0x19908b, "test").operands[1].imm == 2 and
            ins(0x1990f5, "call").operands[0].imm == int(profile["recovery"]["move"][0], 0) and
            ins(0x198e58, "je").operands[0].imm == 0x19904b, "Hf1 dead human upper sphere update")
    field(0x17c6da, "cmp", "vehicle", 8, profile["world"])
    field(0x17c730, "cmp", "alive", 1, profile["world"])
    for array, count, enabled in ((0x17c700, 0x17c6ee, 0x17c6f4), (0x17f7a0, 0x17f77f, 0x17f788)):
        field(array, "mov", "proxies", 8, body)
        field(count, "mov", "count", 4, body)
        field(enabled, "mov", "enabled", 1, body)
    field(0x17c738, "test", "flags", 1, body)
    field(0x17f7ba, "test", "flags", 1, body)
    field(0x1d221f, "mov", "cell", 8, body)
    require(ins(0x17c738, "test").operands[1].imm == ins(0x17f7ba, "test").operands[1].imm == 2 and
            ins(0x17c74b, "call").operands[0].imm == int(profile["recovery"]["insert"][0], 0) and
            ins(0x17f7c7, "call").operands[0].imm == 0x1d2200 and
            rip(0x17c744, "lea") == rip(0x17f7c0, "lea") == int(profile["collision"]["self"], 0),
            "human upper volume and grid insertion/removal")
    dogs = profile["animals"]
    for key in ("ai", "hit", "choose", "animate", "addBlood"):
        pos, signature = dogs[key]
        require(int(pos, 0) in starts and code.startswith(bytes.fromhex(signature), int(pos, 0)),
                f"Hf1 dogs {key}")
    for slot, key in ((13, "ai"), (31, "hit")):
        require(struct.unpack_from("<Q", code, 0x233108 + slot*8)[0] == image_base + int(dogs[key][0], 0),
                f"dog virtual slot {slot}")
    for at, key in ((0x3ac99, "choose"), (0x3dcc8, "animate"), (0x3dbc6, "addBlood"), (0x3dcbd, "addBlood")):
        require(ins(at, "call").operands[0].imm == int(dogs[key][0], 0), f"native dog {key}")
    field(0x3ab8a, "movsxd", "state", 4, dogs)
    field(0x3d7ac, "movss", "health", 4, dogs)
    field(0x3d7c8, "movss", "health", 4, dogs)
    field(0x3fbf1, "movss", "move", 4, dogs)
    field(0x3ce0a, "mov", "volumes", 8, dogs)
    field(0x3ce25, "mov", "volumes", 8, dogs, -8)
    field(0x3fba6, "movsd", "position", 8, profile["world"])
    field(0x3d996, "cmp", "effects", 4, dogs)
    field(0x3dbbb, "mov", "game", 8, profile["world"])
    require(ins(0x3fbd4, "lea").disp == int(profile["world"]["direction"], 0) and
            rip(0x3d98f) == int(layout["active"], 0) and
            ins(0x3dbbf, "add").operands[1].imm == int(dogs["blood"], 0) and
            struct.unpack_from("<I", code, 0x3c7c0 + 13*4)[0] == 0x3c6f6 and
            ins(0x3c6f6, "mov").operands[1].imm == 13, "Hf1 dog facing, stand and blood gate")
    transit = profile["transport"]
    for key in ("car", "rail", "trafficKill", "railKill", "select", "selected", "sector", "cloned"):
        pos, prefix = transit[key]
        require(code.startswith(bytes.fromhex(prefix), int(pos, 0)), f"Hf1 transport {key}")
    for table, key in ((0x232758, "car"), (0x237018, "rail"), (0x23ac18, "human")):
        target = profile["combat"]["hit"] if key == "human" else transit[key]
        require(struct.unpack_from("<Q", code, table + 31 * 8)[0] == image_base + int(target[0], 0),
                f"{key} Hit virtual slot")
    for at, key in ((0x25dea, "trafficKill"), (0x928fc, "railKill"), (0x9305d, "railKill"),
                    (0x930ab, "railKill"), (0x184259, "select"), (0x18434b, "sector")):
        require(ins(at, "call").operands[0].imm == int(transit[key][0], 0), f"native transport {key}")
    require(int(transit["selected"][0], 0) == 0x184259 + 5 and int(transit["cloned"][0], 0) == 0x18434b + 5 and
            ins(0x1842e1, "call").disp == 0x78 and ins(0x1843e3, "call").disp == 0x90 and
            rip(0xb33a0) == int(profile["world"]["traffic"], 0), "Hf1 driver duplicate precedes entity initialization")
    field(0xb33c9, "cmp", "trafficCar", 8, profile["world"])
    field(0xb33e3, "mov", "driver", 8, transit)
    field(0xb33ec, "mov", "passenger", 8, transit)
    field(0xb34d4, "mov", "killed", 1, transit)
    field(0x18424d, "movzx", "killed", 1, transit)
    field(0x93023, "mov", "railPeople", 8, transit)
    field(0x9302a, "mov", "railPeople", 8, transit, -8)
    field(0x93046, "cmp", "model", 8, transit)
    field(0x930a1, "lea", "railDriver", 8, transit)
    field(0x931df, "cmp", "wagon", 4, transit)
    field(0x94d7e, "mov", "saved", 4, transit)
    require(ins(0x94d76, "cmp").operands[1].imm == 22 and ins(0x94df1, "mov").operands[1].imm == 17,
            "Hf1 suspended rail rider resumes saved state before dying")

    car_entry = profile["carEntry"]
    for key in ("can", "use", "pull", "resolve", "resolved", "finish", "slide", "choices", "choice", "lock"):
        pos, prefix = car_entry[key]
        require(code.startswith(bytes.fromhex(prefix), int(pos, 0)), f"Hf1 car interaction {key}")
    for at, key in ((0x19980e, "can"), (0x10849c, "use"), (0x1a46a1, "pull"), (0x199846, "resolve"),
                    (0x197d23, "finish"), (0x197d40, "finish"), (0x19a526, "slide"), (0x1a3e6f, "choices"),
                    (0x1a4657, "choice"), (0x18b620, "lock"), (0x199d0c, "lock")):
        require(ins(at, "call").operands[0].imm == int(car_entry[key][0], 0), f"native seat call {key}")
    require(int(car_entry["resolved"][0], 0) == 0x199846 + 5 and
            ins(0x199851, "je").operands[0].imm == ins(0x199815, "je").operands[0].imm and
            ins(0x199d03, "lea").disp == int(profile["cars"]["vehicle"], 0) and
            ins(0x165545, "add").operands[1].imm == 0x40 and
            ins(0x165565, "add").operands[1].imm == 24 and ins(0x1a4653, "mov").disp == 0x28 and
            ins(0x251ec, "lea").disp == 0x18 and ins(0x251f8, "lea").disp == 0x70,
            "Hf1 resolved entry abort, action list and seat choice")
    road = profile["roadSeats"]
    for key in ("owner", "exit"):
        pos, prefix = road[key]
        require(int(pos, 0) in starts and code.startswith(bytes.fromhex(prefix), int(pos, 0)),
                f"Hf1 road seat {key}")
    field(0x2f25d, "mov", "slots", 8, road)
    field(0x2f26e, "mov", "slots", 8, road, -8)
    require(ins(0x2f298, "imul").operands[2].imm == int(road["stride"], 0) and
            ins(0x2f29f, "cmp").disp == 12 and ins(0x2f2b3, "cmp").disp == 16 and
            ins(0x18af65, "call").operands[0].imm == ins(0x19b5e7, "call").operands[0].imm ==
            int(road["owner"][0], 0) and ins(0x19a7e3, "call").operands[0].imm == int(road["exit"][0], 0) and
            ins(0x18b2d4, "call").disp == 11 * 8, "Hf1 seat occupancy and frame link")
    field(0x18af40, "movss", "mass", 4, road)
    field(0x18b192, "mov", "vehicle", 8, profile["world"])
    field(0x18b199, "mov", "last", 8, road)
    field(0x18b227, "mov", "seat", 4, road)
    field(0x19b4d9, "mov", "vehicle", 8, profile["world"])
    field(0x19b4e4, "mov", "pending", 8, road)
    field(0x19b5db, "mov", "seat", 4, road)
    for at, key in ((0x21b1c, "engine"), (0x21b26, "gearbox"), (0x21b30, "energy")):
        field(at, "mov", key, 4, road)
        require(ins(at, "mov").operands[1].imm == 0, f"Hf1 wreck {key}")
    field(0x21bce, "mov", "skipSave", 1, profile["factory"])
    field(0x22137, "mov", "replaced", 1, road)

    dropped, use = profile["drops"], profile["use"]
    for key in ("state", "clear", "flightReturn", "setState"):
        pos, prefix = dropped[key]
        require(code.startswith(bytes.fromhex(prefix), int(pos, 0)), f"Hf1 dropped item site {key}")
    require(ins(0x4a2bc, "call").operands[0].imm == ins(0x4a0e3, "jmp").operands[0].imm ==
            int(use["add"][0], 0) and int(dropped["flightReturn"][0], 0) == 0x4a2bc + 5 and
            ins(0x49ff0, "call").operands[0].imm == ins(0x1a3fed, "call").operands[0].imm ==
            int(use["erase"][0], 0) and ins(0x1b656c, "call").operands[0].imm ==
            ins(0x1b970d, "call").operands[0].imm == int(dropped["clear"][0], 0) and
            ins(0x164d96, "call").operands[0].imm == ins(0x165207, "call").operands[0].imm == 0x1bc8e0 and
            ins(0x49f39, "mov").disp == ins(0xb78f, "mov").disp == 0x28 and
            ins(0x63fc4, "call").operands[0].imm == int(dropped["setState"][0], 0),
            "Hf1 dropped weapon lifecycle")
    require(ins(0x4a238, "lea").disp + 0x40 == ins(0x4a29c, "movups").disp and
            ins(0x4a238, "lea").disp + 0x50 == ins(0x4a2a3, "mov").disp and
            ins(0x4a0b5, "movups").disp == ins(0x166aef, "movups").disp == 0x40 and
            ins(0x4a0b9, "mov").disp == ins(0x166af3, "mov").disp == 0x50 and
            ins(0x166b09, "mov").disp == int(use["registry"], 0) == ins(0x1c3335, "lea").disp and
            ins(0x166b3b, "add").disp == int(use["registry"], 0) + 8,
            "Hf1 inlined pickup registration after a save load")
    field(0x6404d, "movsd", "velocity", 8, dropped)
    field(0x6411f, "movss", "velocity", 4, dropped, -12)
    field(0x1966eb, "mov", "impact", 4, dropped)
    require(ins(0x1a40ff, "call").operands[0].imm == int(profile["inventory"]["model"][0], 0),
            "Hf1 pickup model change")

    bodies = profile["propBodies"]
    for key in ("box", "push", "savePose", "shadow"):
        pos, prefix = bodies[key]
        require(int(pos, 0) in starts and code.startswith(bytes.fromhex(prefix), int(pos, 0)),
                f"Hf1 physical object site {key}")
    require(ins(0x14712b, "call").operands[0].imm == ins(0x793fc, "call").operands[0].imm == 0x7feb0 and
            ins(0x7fec5, "mov").operands[1].imm == 0x20 and
            ins(0x7941e, "call").disp == 18 * 8 and ins(0x79522, "call").disp == 17 * 8 and
            ins(0x79448, "mov").operands[1].imm == 0x3ee66666 and
            ins(0x79471, "call").operands[0].imm == int(bodies["box"][0], 0) and
            ins(0x79484, "call").operands[0].imm == int(profile["factory"]["add"][0], 0) and
            ins(0x79515, "call").operands[0].imm == int(bodies["push"][0], 0) and
            ins(0x651db, "mov").disp == 0x10 and ins(0x651e5, "movups").disp == 4,
            "Hf1 CREATE_PHYSICALOBJECT and ExternalImpuls")
    field(0x96fb, "mov", "parent", 8, bodies)
    field(0x7ab0, "mov", "parent", 8, bodies)
    require(ins(0x96b1, "movsd").disp == ins(0x7acb, "movsd").disp == 0x48 and
            ins(0x96f0, "movups").disp == ins(0x7af8, "movups").disp == 0x54 and
            ins(0x79b0, "call").disp == 23 * 8 and
            ins(0x79d0, "call").operands[0].imm == int(bodies["shadow"][0], 0),
            "Hf1 InternalPlacementReset, GameDone and NoShadowFrame")

    motion = profile["propDynamics"]
    for key in ("step", "update", "done", "erase", "cartridge", "invalidate", "walk", "sound"):
        pos, signature = motion[key]
        require(int(pos, 0) in starts and len(signature) == 32 and code.startswith(bytes.fromhex(signature), int(pos, 0)),
                f"Hf1 native prop {key}")
    for cls, tick, update, done in zip(motion["classes"], (0x49f20, 0x36e80, 0x63320),
                                       (0x38970, 0x38970, 0x69180), (0x7ff30, 0x38400, 0x176a30), strict=True):
        for slot, method in ((13, tick), (14, update), (26, done)):
            require(struct.unpack_from("<Q", code, int(cls, 0) + slot * 8)[0] == image_base + method,
                    f"Hf1 prop dispatch {cls} slot {slot}")
    require(ins(0x49f20, "jmp").operands[0].imm == ins(0x3743e, "call").operands[0].imm ==
            int(motion["step"][0], 0) and ins(0x38970, "jmp").operands[0].imm == int(motion["update"][0], 0)
            and ins(0x38409, "call").operands[0].imm == int(motion["done"][0], 0)
            and ins(0x6425d, "call").operands[0].imm == int(motion["erase"][0], 0)
            and ins(0x645df, "call").operands[0].imm == int(profile["recovery"]["insert"][0], 0),
            "Hf1 public physics, breakable objects and grid handoff")
    for pos, op, offset in ((0x6424f, "lea", 0xe0), (0x1d221f, "mov", 0x18), (0x64568, "movsd", 0x100),
                            (0x63fd8, "divss", 0x258), (0x63fe5, "mov", 0xc4), (0x63fef, "mov", 0x374),
                            (0x69497, "lea", 0x154), (0x694ba, "lea", 0x194), (0x69515, "movups", 0x1d4),
                            (0x69580, "cmp", 0x9e), (0x69589, "lea", 0xa0), (0x695a1, "movsd", 0xac),
                            (0x69600, "movsd", 0x30), (0x69616, "movsd", 0xc8), (0x6962f, "movsd", 0xd4),
                            (0x6964b, "movsd", 0x3c), (0x69694, "cmp", 0x394)):
        require(ins(pos, op).disp == offset, f"Hf1 prop state at {pos:#x}")
    require(ins(0x196efa, "call").operands[0].imm == 0x1e4a40 and
            rip(0x1e4b60, "movss") == rip(0x1e4bd0, "movss") == int(motion["distance"], 0),
            "Hf1 TestMoveColl and slide distance")
    for callers, expected, method in ((motion["spheres"], [0x1e4b5b, 0x1e4bcb, 0x1e4c2f], profile["collision"]["sphere"]),
                                    (motion["ejections"] + [motion["magazine"]], [0x1bffb3, 0x1bfe4f, 0x19673a],
                                     profile["factory"]["add"])):
        require([int(v, 0) for v in callers] == expected and
                all(ins(where - 5, "call").operands[0].imm == int(method[0], 0) for where in expected),
                "Hf1 walking spheres and debris call sites")
    require(ins(0x36b2a, "call").operands[0].imm == 0x14ae0 and ins(0x14c1b, "mulss").disp == 0x98
            and ins(0x36b37, "comiss").disp == 0xa4 and ins(0x36b40, "comiss").disp == 0xa8
            and ins(0x36c36, "cmp").disp == 0x190 and ins(0x7b33, "movzx").disp == 0x70
            and ins(0x36d16, "call").operands[0].imm == int(motion["invalidate"][0], 0)
            and ins(0x36d2f, "jmp").operands[0].imm == int(profile["factory"]["remove"][0], 0),
            "Hf1 casing motion, visibility and retirement")
    require(ins(0x36b94, "mov").disp == 0x1e0 and rip(0x36bda, "movss") == int(motion["distanceLimit"], 0)
            and rip(0x36bfb, "lea") == int(motion["brassVoices"], 0) and rip(0x36c56, "lea") == int(motion["table"], 0)
            and ins(0x36c5d, "call").operands[0].imm == int(motion["sound"][0], 0)
            and ins(0x36c12, "call").disp == 21 * 8 and ins(0x36cd0, "call").disp == 47 * 8
            and ins(0x36c2f, "imul").operands[2].imm == 0x170 and ins(0x36c46, "mov").disp == 0x2c
            and ins(0x36c4d, "mov").disp == 0x28, "Hf1 impact voices and material table")

    effects = profile["effectsApi"]
    for key in ("weatherSave", "exhaust", "tableWrite", "countWrite", "emitters", "deathShare"):
        pos, prefix = effects[key]
        require(code.startswith(bytes.fromhex(prefix), int(pos, 0)), f"Hf1 effect site {key}")
    require(ins(0x795c9, "call").operands[0].imm == int(effects["weatherSave"][0], 0) in starts and
            ins(0x1c22d3, "call").disp == ins(0x1c22f1, "call").disp == 59 * 8 and
            ins(0x1c2348, "call").disp == 58 * 8, "weather detail callback")
    require(ins(0xeb7aa, "call").operands[0].imm == int(effects["exhaust"][0], 0) in starts and
            ins(0xeb7a4, "mov").op_str == "edx, r15d" and
            ins(0xeb7a7, "mov").op_str == "rcx, rsi" and rip(0xddce4) == 0x273c90 and
            rip(0xddcee) == 0x273c98 and ins(0xddcf8, "sar").operands[1].imm == 5 and
            ins(0xddd7a, "mov").disp == ins(0xddd8b, "sub").disp + 8 and
            rip(0x225a75, "mov", 0) == 0x30a1c8 and rip(0x225aa8, "mov", 0) == 0x30a1d0 and
            code[rip(0xdde4c, "movss"):][:4] == struct.pack("<f", .1), "exhaust and emitter tables")
    for pos, op, name, size in ((0xddc9d, "test", "detail", 4), (0xddd8b, "sub", "pipes", 8),
                                (0xddcd5, "movsxd", "type", 4), (0xddcc0, "movss", "limit", 4),
                                (0xddfe3, "movss", "jet", 4)):
        field(pos, op, name, size, effects)

    # G_Camera control through both engine calls. The table stores 17
    # native S_camera_params records with no data pointers.
    cam = profile["nativeCamera"]
    for key, call, add in (("setCar", 0x79983, 0x7997c), ("setMode", 0x18d846, 0x18d83a)):
        site, prefix = cam[key]
        target = int(site, 0)
        require(target in starts and code[target:target + 12].hex() == prefix and
                ins(call, "call").operands[0].imm == target and
                ins(add, "add").operands[1].imm == int(cam["manager"], 0), f"camera {key}")
    table = int(cam["records"], 0)
    require(rip(0x1fc8d0, "lea") == table + 8 and
            [int.from_bytes(code[i:i+4], "little") for i in range(table, table + 17 * 68, 68)] ==
            [1, 3, 6, 11, 7, 8, 9, 12, 13, 14, 17, 23, 5, 21, 22, 19, 20], "native camera table")
    require(ins(0x1fd649, "mov").disp == 8 and ins(0x1fe385, "mov").disp == 24 and
            ins(0x1fe495, "mov").disp == 32, "native camera pointers or mode")

    # MovementIntern is called with the same delta in both ground branches.
    # Do_Jump handles a held box, a carried body, and a seated human first.
    for key, calls in (("move", (0x18c941, 0x18ca46)), ("jump", (0x1a1fcf, 0x128aab))):
        site, prefix = profile["kinematic"][key]
        target = int(site, 0)
        require(target in starts and code[target:target + 12].hex() == prefix and
                all(ins(call, "call").operands[0].imm == target for call in calls), f"kinematic {key}")
    field(0x18c811, "mov", "action", 4, profile["world"])
    field(0x18d5a2, "movss", "velocity", 4, profile["world"])
    field(0x182a75, "cmp", "vehicle", 8, profile["world"])
    field(0x18df0d, "movss", "fall", 4, profile["world"])

    # C_railway::GetVagon, GetNearestVagon, AI and C_human::Intern_UseRailway.
    rail = profile["railway"]
    for key, call in (("nearest", 0x90b07), ("platform", 0x188a2c), ("ray", 0x18d7f4)):
        site, prefix = rail[key]
        target = int(site, 0)
        require(target in starts and code[target:target + 12].hex() == prefix and
                ins(call, "call").operands[0].imm == target, f"railway {key}")
    for step, op, key, width in (
            (0x9265f, "cmp", "count", 4), (0x9266a, "mov", "frames", 8),
            (0x9054e, "mov", "count", 4), (0x8855f, "movss", "speed", 4),
            (0x86d7c, "movss", "target", 4), (0x868c1, "mov", "phase", 4),
            (0x18ba68, "movsxd", "carriage", 4), (0x18ba7a, "mov", "pending", 8),
            (0x18ba81, "mov", "current", 8), (0x18ba9a, "mov", "frames", 8),
            (0x18bc30, "mov", "grids", 8), (0x18d767, "mov", "grids", 8)):
        field(step, op, key, width, rail)
    require(ins(0x18bc2c, "lea").operands[1].mem.scale == 2 and
            ins(0x18bc37, "lea").operands[1].mem.scale * 3 == int(rail["stride"], 0) and
            rip(0x18d7e8, "lea") == int(profile["collision"]["self"], 0) and
            rail["current"] == profile["world"]["vehicle"], "rail grid or vehicle")

    # Both track sweeps in C_traffic_element::Tick enter the same
    # forwarding thunk. Only these calls use the saved animation origin.
    rig = profile["recovery"]
    for key, call in (("tick", 0x62212), ("start", 0x5eebf), ("insert", 0x5d562),
                      ("move", 0x5e9bb), ("rebase", 0x18bc56), ("rebase", 0x18bea8),
                      ("sphere", 0x5efec), ("sphere", 0x5f267), ("contact", None), ("sweep", None)):
        entry, prefix = rig[key]
        target = int(entry, 0)
        require((target in starts or key == "sphere") and code[target:target + 12].hex() == prefix and
                (call is None or ins(call, "call").operands[0].imm == target), f"recovery {key}")
    require(rip(0x5d55b, "lea") == rip(0x5e9b4, "lea") == rip(0x1e5a90, "lea") ==
            int(profile["collision"]["self"], 0) and
            ins(0x1e5a97, "jmp").operands[0].imm == int(profile["collision"]["sphere"][0], 0) and
            int(rig["stepA"], 0) == 0x5efec + 5 and int(rig["stepB"], 0) == 0x5f267 + 5,
            "walker grid or step return")
    require(ins(0x1b9ce5, "call").operands[0].imm == 0x53d70 and
            rip(0x5653a) == rip(0x5a0c2) == int(profile["pedestrians"]["roster"], 0), "traffic dispatcher")
    for slot, key in ((30, "contact"), (33, "sweep")):
        v = rip(0x53d7e, "lea") + 8 * slot
        require(int.from_bytes(code[v:v+8], "little") == image_base + int(rig[key][0], 0), f"traffic {key}")
    for at, op, key, width in (
            (0x1898d1, "mov", "steps", 4), (0x1898f2, "mov", "step", 4),
            (0x12bb1, "mov", "track", 4), (0x12bb8, "mov", "previous", 4),
            (0x12e32, "mov", "offset", 8), (0x11eaf, "mulss", "lift", 4),
            (0x5d50b, "cmp", "walkerMachine", 8), (0x5e8c5, "lea", "walkerDir", 8),
            (0x5d595, "movsd", "origin", 8), (0x5d6a3, "movsd", "travel", 8),
            (0x5eaec, "mov", "wait", 4), (0x5d574, "mov", "hitCar", 8),
            (0x5eab9, "cmp", "hitWait", 1), (0x59f21, "mov", "next", 4),
            (0x5d639, "movzx", "once", 1), (0x59f27, "mov", "nextOnce", 1),
            (0x5d56d, "mov", "inGrid", 1), (0x5d554, "lea", "collision", 8),
            (0x1d2545, "cmp", "cell", 8), (0x1d2550, "movss", "center", 4),
            (0x1b9cef, "mov", "traffic", 8)):
        field(at, op, key, width, rig)
    for at, width, off in ((0x1898b0, 4, 4), (0x1898be, 4, 8), (0x1898d7, 1, 12),
                           (0x1898c7, 4, 16), (0x1898de, 4, 20)):
        field(at, "mov", "steps", width, rig, -off)
    field(0x1898e8, "mov", "action", 4, profile["world"])
    field(0x18bc4b, "lea", "machine", 8, profile["world"])
    field(0x18f4c3, "movss", "lift", 4, rig, -int(profile["world"]["machine"], 0))

    # Commands 96/97 (play/stop) and 77 (change). Stop assigns the
    # requested and active clips. The table ends just before the sentinel.
    anim = profile["anims"]
    for key, call in (("play", 0x759f0), ("stop", 0x75a60), ("change", 0x74da7)):
        target, prefix = anim[key]
        target = int(target, 0)
        # Stop is a leaf tail-call, with no exception directory entry.
        start = (code[target-4:target] == b"\xcc" * 4 and ins(target + 0x32, "ret")) if key == "stop" else target in starts
        require(start and code[target:target + 12].hex() == prefix and
                ins(call, "call").operands[0].imm == target, f"anim {key}")
    field(0x183d63, "mov", "clip", 4, profile["world"])
    field(0x183d70, "mov", "requested", 4, anim)
    field(0x5eeb4, "cmp", "walkerNext", 4, anim)
    field(0x562cc, "mov", "walkerState", 4, anim)
    catalog = int(anim["table"], 0)
    require(rip(0x17dac5, "lea") == catalog and rip(0x17daa2, "cmp", 0) == catalog + 8, "anim table")
    count = anim["count"]
    require(isinstance(count, int) and 0 < count <= 4096 and
            all(int.from_bytes(code[k:k+8], "little") and int.from_bytes(code[k+8:k+12], "little") < 65535
                for k in range(catalog, catalog + count * 16, 16)) and
            code[catalog + count * 16:catalog + count * 16 + 12] == bytes(8) + b"\xff\xff\x00\x00", "anim count")

    # C_traffic_generator::GameDone destroys an array, C_don_ocas::Hit
    # instead looks up the current model in the global roster.
    ped = profile["pedestrians"]
    hit, prefix = ped["hit"]
    require(int(hit, 0) in starts and code[int(hit, 0):int(hit, 0) + 12].hex() == prefix and
            ins(0x59453, "call").operands[0].imm == ins(0x566e2, "call").operands[0].imm == int(hit, 0) and
            rip(0x591be) == int(ped["roster"], 0) == rip(0x591b5) - 8 and
            ins(0x53e35, "mov").operands[1].imm == 18 and
            ins(0x5877b, "mov").operands[1].imm == int(ped["stride"], 0) == 640 and
            ins(0x59579, "lea").disp + 8 == int(ped["collisionFrame"], 0), "pedestrian array or hit")
    for step, op, key, width in (
            (0x5874b, "add", "array", 8), (0x58759, "cmp", "count", 4), (0x56b54, "mov", "active", 1),
            (0x5eb83, "subss", "pos", 4), (0x591f9, "cmp", "model", 8), (0x59475, "movss", "energy", 4),
            (0x5eeae, "mov", "animation", 4), (0x56f25, "mov", "collisionFrame", 8)):
        field(step, op, key, width, ped)

    # Action selection in C_player::Do_AB_OwnerNULL. ExecuteMenu deletes
    # GM_ItemPickUp but its items are owned by the caller until dispatch.
    use = profile["use"]
    for name, caller in (("add", 0x23fde), ("erase", 0x1a3fed), ("returnSite", None)):
        address, prefix = use[name]
        rva = int(address, 0)
        require(code[rva:rva + 12].hex() == prefix and
                (caller is None or rva in starts and ins(caller, "call").operands[0].imm == rva),
                "action " + name)
    field(0x1a3e68, "lea", "registry", 8, use)
    field(0x1a3f06, "mov", "items", 8, use)
    require(ins(0x23fd7, "add").operands[1].imm == ins(0x1a3fe3, "add").operands[1].imm ==
            int(use["registry"], 0) and ins(0x1a3f38, "call").operands[0].imm == 0x1f9700 and
            int(use["returnSite"][0], 0) == 0x1a3f3d and ins(0x1a4117, "lea").disp == -169 and
            ins(0x1a4126, "cmp").operands[1].imm == 1 and ins(0x1a4131, "mov").disp == 16 and
            ins(0x165545, "add").operands[1].imm == 64 and ins(0x165565, "add").operands[1].imm == 24 and
            int(use["record"], 0) == 88, "action picker or item layout")

    # ENEMY_FORCESCRIPT takes a C_entity, SetEvent takes the C_program base.
    # ENEMY_CAR_MOVETO owns S_ELEMENT and C_driver. Check record and path
    # widths independently before exposing any control field.
    order = profile["orders"]
    force, prefix = order["force"]
    start_force = int(force, 0)
    require(start_force in starts and code[start_force:start_force + 12].hex() == prefix and
            ins(0x75bf0, "call").operands[0].imm == start_force and
            ins(0x75be4, "cmp").operands[1].imm == 27 and
            ins(0x117196, "call").operands[0].imm == 0xa5190 and
            ins(0x11717d, "add").operands[1].imm == int(order["chase"], 0), "native order paths")
    for step, op, key, width in (
            (0x10fe5a, "lea", "program", 8), (0x10fed5, "mov", "flags", 4),
            (0x10fd2b, "mov", "state", 4), (0x958f, "mov", "activity", 4),
            (0xa51d8, "mov", "begin", 8), (0xa51dc, "mov", "end", 8),
            (0xac3ee, "mov", "driver", 8), (0xac3ea, "mov", "behavior", 4),
            (0xac3cb, "mov", "timer", 4), (0xa5395, "mov", "path", 8),
            (0xa538e, "mov", "limit", 8), (0x471b7, "cmp", "cursor", 4),
            (0x471b1, "mov", "resume", 4), (0x474f4, "and", "driverState", 4),
            (0xac590, "mov", "roadSpeeds", 1)):
        field(step, op, key, width, order)
    require(ins(0xa4540, "add").operands[1].imm == int(order["stride"], 0) == 96 and
            ins(0xa53f3, "add").operands[1].imm == int(order["nodeSize"], 0) == 136 and
            ins(0xa537c, "mov").operands[1].imm == 0x40200000 and
            int(order["speed"], 0) == 72 and ins(0xac588, "bts").operands[1].imm == 20,
            "chase or drive layout")

    # C_roads::GetNearNode and the packed C_web_path consumed by GetOptimalPath.
    nav = profile["navigation"]
    nearest, prefix = nav["nearest"]
    road_fn = int(nearest, 0)
    require(road_fn in starts and code[road_fn:road_fn+12].hex() == prefix and
            ins(0x5b596, "call").operands[0].imm == road_fn and
            rip(0x5b58b) == rip(0xff330) == 0x26bf00, "road and web query roots")
    for at, key, size in ((0x5b592, "roads", 8), (0x161c66, "first", 8), (0x161c74, "end", 8),
                          (0xff34f, "web", 8), (0xff353, "nodes", 8), (0x153030, "count", 4),
                          (0xff46a, "links", 8)):
        field(at, "mov", key, size, nav)
    field(0xff42d, "movzx", "degree", 1, nav)
    require(ins(0x161d46, "lea").operands[1].mem.scale == 2 and
            ins(0x161d4a, "subss").operands[1].mem.scale * 3 == int(nav["stride"], 0) == 24 and
            ins(0xff35b, "imul").operands[2].imm == int(nav["webStride"], 0) == 34 and
            ins(0xff46f, "lea").operands[1].mem.scale == 8 and ins(0x153156, "movzx").disp == 12,
            "unexpected road or web layout")

    # ACTOR_DUPLICATE and ACTOR_DELETE use the game's deferred queue.
    # DAN_INTERNAL_1 settles the car with the C_Vehicle subobject.
    factory = profile["factory"]
    for key, at in (("create", 0x79cda), ("add", 0x79d13), ("remove", 0x7c3fe), ("calm", 0x7d76b)):
        target, prefix = factory[key]
        entry = int(target, 0)
        require(entry in starts and ins(at, "call").operands[0].imm == entry and
                code[entry:entry + 12].hex() == prefix, f"actor factory {key}")
    for at, key in ((0x79cfe, "owned"), (0x7d770, "skipSave"), (0x7d745, "temporary")):
        field(at, "mov", key, 1, factory)
    for at, slot in ((0x79cf4, 18), (0x79d32, 17), (0x7633c, 3), (0x76357, 6), (0x79c6e, 10),
                     (0x79c81, 11), (0x79c16, 0)):
        require(ins(at, "call").disp == slot * 8, f"actor or frame vtable at {at:x}")
    field(0x762f4, "movss", "direction", 4, profile["world"])
    require(rip(0x2159cf) == int(factory["count"], 0) and rip(0x2159f0, "add") == int(factory["records"], 0)
            and ins(0x2159e9, "imul").operands[2].imm == int(factory["stride"], 0)
            and int(factory["name"], 0) == 3 * 32, "S_car_index table")

    field(0x23caa, "cmp", "temporary", 1, factory)
    require(ins(0x23ce9, "call").operands[0].mem.disp == 0 and
            ins(0x23cf6, "mov").operands[0].mem.disp == 0x88 and code[0x7d77d:0x7d77f] == b"\xff\x10",
            "temporary car native model release")
    # C_program has 16-byte instructions but 32-bit opcodes, counts and PC.
    script = profile["scripts"]
    for key, entry in script.items():
        if isinstance(entry, list):
            addr, prefix = entry
            rva = int(addr, 0)
            require((rva in starts or key in ("ctor", "forget", "advance")) and len(prefix) == 24 and
                    code[rva:rva + 12].hex() == prefix, f"invalid program {key}")
    require(ins(0x14db98, "mov").operands[1].imm == int(script["size"], 0) and
            ins(0x698d8, "ret") and ins(0x7210e, "ret"), "program allocation and leaf bodies")
    for at, key in ((0x14db9d, "allocate"), (0x14dbb1, "ctor"), (0x108940, "step"), (0x394a6, "done"),
                    (0x394dc, "initialize"), (0x1bc37b, "forget"), (0x5b819, "source"),
                    (0x7e872, "next")):
        require(ins(at, "call").operands[0].imm == int(script[key][0], 0), f"native program {key}")
    table = rip(0x69848, "lea")
    for slot, key in ((0, "destroy"), (5, "params"), (6, "decode"), (7, "process")):
        require(struct.unpack_from("<Q", code, table + slot * 8)[0] == 0x140000000 + int(script[key][0], 0),
                f"program vtable {key}")
    for at, slot in ((0x72001, 6), (0x72035, 5), (0x69a91, 7)):
        require(ins(at, "call").disp == slot * 8, f"unexpected program call {at:x}")
    for at, key, size in ((0x72b15, "instructions", 8), (0x72b11, "end", 8), (0x71e90, "previous", 4),
                          (0x71eb1, "saved", 8), (0x6988d, "actor", 8), (0x698ce, "priority", 4),
                          (0x69895, "floats", 8), (0x6989d, "floatCount", 4), (0x698a4, "frames", 8),
                          (0x698af, "frameCount", 4), (0x698b9, "actors", 8), (0x698c4, "actorCount", 4)):
        field(at, "mov", key, size, script)
    field(0x72b19, "movsxd", "pc", 4, script)
    advance = int(script["advance"][0], 0)
    require(ins(0x72b26, "sar").operands[1].imm == 4 and ins(0x72b4a, "ja").operands[0].imm == advance and
            advance + 10 == 0x7e877, "program stride or default branch")

    # C_car's second base, C_Vehicle and its wheels. Check the actual operand
    # widths as well as offsets; the x64 layout is not a scaled retail layout.
    control = profile["control"]
    for key, call in (("engine", 0xeacfe), ("lock", 0x7597d), ("breath", 0x75994)):
        address, prefix = control[key]
        start = int(address, 0)
        # Do_Breath is a leaf with no .pdata entry. Verify both boundaries.
        entry = (code[start-2:start] == b"\xcc\xcc" and ins(start+61, "ret") and
                 code[start+62:start+64] == b"\xcc\xcc") if key == "breath" else start in starts
        require(entry and code[start:start+12].hex() == prefix and
                ins(call, "call").operands[0].imm == start, f"unexpected native control call {key}")
    field(0xe4ba9, "movups", "matrix", 16, control)
    field(0xe4bef, "movups", "matrix", 16, control, -64)
    field(0xe4bba, "movups", "previous", 16, control)
    field(0xe4c04, "movups", "previous", 16, control, -64)
    for at, displacement in ((0xe4c2f, 0), (0xe4c3c, 12), (0xe4c52, 24), (0xe4c8d, 36)):
        field(at, "movsd", "startPose", 8, control, -displacement)
    field(0xeae0f, "mov", "stillTimer", 4, control)
    field(0xeae25, "movsd", "stillPosition", 8, control)
    field(0xea82c, "mov", "restTimer", 4, control)
    cars = profile["cars"]
    support = profile["wheelSupport"]
    for key in ("usable", "wheels", "pass"):
        pos, signature = support[key]
        require(code.startswith(bytes.fromhex(signature), int(pos, 0)), f"Hf1 support {key}")
    require(ins(0x77c4c, "mov").operands[1].imm & 0xffffffff == 0xffffffff and
            ins(0x77c51, "call").operands[0].imm == int(support["usable"][0], 0) and
            ins(0x273ed, "test").operands[1].imm == 2 and ins(0x27444, "test").operands[1].imm == 4 and
            ins(0x273d9, "test").operands[1].imm == 0x40000000 and
            ins(0x2742d, "test").operands[1].imm == ins(0x30429, "test").operands[1].imm == 8 and
            ins(0x2743f, "cmp").operands[1].imm == ins(0x3043f, "cmp").operands[1].imm == 3 and
            ins(0x2747f, "and").operands[1].imm == 0x40000008, "ISCARUSABLE wheel masks")
    off = -int(cars["vehicle"], 0)
    for count, array, flags in ((0x27405, 0x27414, 0x2742d), (0x30402, 0x30413, 0x30429)):
        field(count, "mov", "vehWheelCount", 4, cars, off)
        field(array, "mov", "vehWheels", 8, cars, off)
        field(flags, "test", "wheelFlags", 1, cars)
    require(int(support["wheels"][0], 0) == 0x30402 and
            ins(0x30402, "mov").operands[1].mem.base == capstone.x86.X86_REG_RDI and
            ins(0x30400, "jbe").operands[0].imm == int(support["pass"][0], 0) == 0x30448 and
            ins(0x30442, "jl").operands[0].imm == 0x305f5, "inlined driver entry support test")
    field(0x203e8, "lea", "vehicle", 8, cars)
    field(0xc5c50, "movsd", "vehPos", 8, cars)
    field(0xc5c80, "movsd", "vehCentre", 8, cars)
    field(0xc3f54, "movss", "vehTurn", 4, cars)
    field(0xc3e69, "divss", "vehMass", 4, cars)
    field(0xc4285, "movss", "vehVelocity", 4, cars)
    field(0xddcc8, "comiss", "vehSpeed", 4, cars)
    field(0xddfd3, "movss", "vehRps", 4, cars)
    field(0xddfdb, "divss", "vehRpsMax", 4, cars)
    field(0xddcb3, "cmp", "vehEngineOn", 1, cars)
    field(0xd1d9f, "mov", "vehFuel", 4, cars)
    field(0xcc528, "movss", "vehFuelTank", 4, cars)
    field(0xda716, "mov", "vehEngineHealth", 4, cars)
    field(0xda70a, "mov", "vehEngineHealthMax", 4, cars)
    field(0xd1d42, "mov", "vehSteerMax", 4, cars)
    field(0xd1d4f, "mov", "vehSteerWanted", 4, cars)
    field(0xd1d5c, "mov", "vehSteer", 4, cars)
    field(0xd1ab6, "mov", "vehSteerLinearity", 4, cars)
    field(0xdee87, "cmp", "vehDirect", 1, cars)
    field(0xce33f, "mov", "vehGear", 4, cars)
    field(0xce333, "mov", "vehEffective", 4, cars)
    field(0xcbfed, "mov", "vehGearMax", 4, cars)
    field(0xce7e6, "movss", "vehClutch", 4, cars)
    for key in ("setGear", "setClutch", "gearUp", "gearDown", "clutchInput", "modeInput"):
        at, signature = cars[key]
        require(12 <= len(bytes.fromhex(signature)) <= 64 and code.startswith(bytes.fromhex(signature), int(at, 0)),
                f"Hf1 gearbox {key}")
    field(int(cars["modeInput"][0], 0), "mov", "vehAutomatic", 1, cars, off)
    field(0xd4c44, "movss", "vehClutchValue", 4, cars)
    field(0xd4c52, "movss", "vehClutchValue", 4, cars)
    field(0xd4fcc, "cmp", "vehGearMax", 4, cars)
    field(0xd5066, "mov", "vehGear", 4, cars)
    field(0xc5c1f, "movsd", "vehAxes", 8, cars)
    field(0xd1ad7, "mov", "vehFlags", 4, cars)
    field(0xd1c62, "mov", "vehStep", 4, cars)
    field(0xe4c7b, "movss", "vehStepMax", 4, cars)
    field(0xc38b0, "mov", "vehWheels", 8, cars)
    field(0xc3899, "cmp", "vehWheelCount", 4, cars)
    field(0xd393f, "mov", "wheelFrame", 8, cars)
    field(0xe70eb, "movss", "wheelPoint", 4, cars)
    field(0xe597a, "movss", "wheelLoad", 4, cars)
    field(0xe71b0, "addss", "wheelNormal", 4, cars)
    field(0xe60f3, "movss", "wheelVelocity", 4, cars)
    field(0xe60e3, "movss", "wheelRolling", 4, cars)
    field(0xe7001, "movsd", "wheelForce", 8, cars)
    field(0xd2835, "movss", "wheelSpring", 4, cars)
    field(0xd282d, "mulss", "wheelStiffness", 4, cars)
    field(0xcaed6, "movss", "wheelLength", 4, cars)
    field(0xd2825, "movss", "wheelCompression", 4, cars)
    field(0xe63e0, "movsxd", "wheelType", 4, cars)
    field(0xe6424, "movsxd", "wheelRow", 4, cars)
    field(0xe4f9a, "mov", "wheelMaterial", 4, cars)
    field(0xe619f, "movss", "wheelSlip", 4, cars)
    field(0xe60c1, "mov", "wheelFlags", 4, cars)
    field(0xe5fac, "movss", "vehBrake", 4, cars)
    field(0xe612d, "comiss", "vehHandbrake", 4, cars)
    field(0xe532d, "divss", "vehRatios", 4, cars)
    field(0xc5897, "movsd", "wheelMount", 8, cars)
    field(0xc7761, "movsd", "wheelHub", 8, cars)
    field(0xc9b21, "movss", "wheelRadius", 4, cars)
    field(0xc9b2e, "movss", "wheelFlat", 4, cars)
    field(0xe4227, "mulss", "wheelExtend", 4, cars)
    field(0xe4240, "mulss", "wheelCompress", 4, cars)
    field(0xe5474, "movss", "wheelLong", 4, cars)
    field(0xe547d, "movss", "wheelLateral", 4, cars)
    for key in ("move", "contact"):
        raw, prefix = cars[key]
        target = int(raw, 0)
        require(target in starts and len(prefix) == 24 and code[target:target+12].hex() == prefix,
                f"unexpected native vehicle {key}")
    require(all(ins(site, "call").operands[0].imm == int(cars["move"][0], 0) for site in (0xe4cf5, 0xe4d2e))
            and rip(0x26749, "lea") == int(cars["contact"][0], 0)
            and ins(0x32156, "divss").disp == int(cars["vehicle"], 0) + int(cars["vehMass"], 0)
            and ins(0x32164, "movzx").disp == 3, "unexpected solver or collision callback")
    require(rip(0xe6415) == int(cars["tyres"], 0) and ins(0xe641f, "mov").disp == 0x28 and
            ins(0xe643c, "imul").operands[2].imm == 92, "bad tyre table")
    resources = profile["resources"]
    # Pedestrian umbrella creation and both mission model animation commands.
    for key, site in (("open", 0x54a93), ("animation", 0x77459), ("add", 0x774b8), ("remove", 0x7752a),
                      ("pauseCity", 0x7c6e7)):
        address, prefix = resources[key]
        at = int(address, 0)
        require(len(prefix) >= 24 and code.startswith(bytes.fromhex(prefix), at) and at in starts and
                ins(site, "call").operands[0].imm == at, f"invalid model service {key}")
    require(rip(0x54a81, "lea") == int(resources["models"], 0) and
            rip(0x77452, "lea") == int(resources["animations"], 0) and
            ins(0x54a5d, "call").disp == 20 * 8 and ins(0x54aad, "call").disp == 11 * 8 and
            ins(0x7749a, "call").disp == 24 * 8 and ins(0x7750f, "call").disp == 26 * 8,
            "unexpected scene resource references")
    require(rip(0x1b8cab, "mulss") == int(resources["musicVolume"], 0) and
            ins(0x1b8cbd, "call").disp == 14 * 8 and ins(0x1b3906, "mov").disp == 0x4788,
            "unexpected city music or profile setting")
    collision = profile["collision"]
    for key in ("line", "sphere", "exclude"):
        address, prefix = collision[key]
        at = int(address, 0)
        require(len(prefix) >= 24 and code.startswith(bytes.fromhex(prefix), at), f"collision entry {key}")
        if key != "exclude":
            require(at in starts, f"invalid function start for {key}")
    require(ins(0x1e4a10, "jmp").operands[0].imm == int(collision["line"][0], 0) and
            rip(0x1e5a90, "lea") == int(collision["self"], 0) and
            ins(0x1e5a97, "jmp").operands[0].imm == int(collision["sphere"][0], 0) and
            ins(0x1d8be1, "call").operands[0].imm == ins(0x1e4a27, "jmp").operands[0].imm,
            "unexpected collision wrappers or vertical branch")
    field(0x1d8beb, "cmp", "level", 8, collision)
    field(0x1e371e, "cmp", "level", 8, collision)
    field(0x1d8d2e, "cmp", "dynamicGrid", 8, collision)
    field(0x1d2772, "mov", "owners", 8, collision)
    field(0x1d277c, "mov", "callback", 8, collision)
    field(0x1d2787, "mov", "count", 4, collision)
    require(code.startswith(b"tables\\materials.def\0", rip(0x225980, "lea")) and
            rip(0x2259eb, "mov", 0) == int(collision["materials"], 0) and
            rip(0x225a26, "mov", 0) == int(collision["materialCount"], 0) and
            ins(0x225a03, "movabs").operands[1].imm == 0x642c8590b21642c9,
            "material table or 0x170 record size changed")
    # Native grids, the triangle's three borrowed points and its full
    # plane, local volume extents, the moving object's transform and owner.
    for at, op, offset in (
            (0x1d8f92, "mov", 0x38), (0x1d6c48, "mov", 8), (0x1d6cdd, "mov", 8),
            (0x1d6d1e, "mov", 16), (0x1d6cc5, "mov", 24), (0x1d6d64, "movss", 32),
            (0x1d6ddb, "addss", 44), (0x1d68dd, "movss", 28), (0x1d690e, "lea", 40),
            (0x1d6b92, "lea", 64), (0x1d595e, "mov", 24), (0x1d5972, "mov", 8),
            (0x1d5976, "cmp", 16), (0x1d5983, "mov", 16), (0x1d5a00, "movss", 32),
            (0x1d5ce2, "lea", 52), (0x1d5ddd, "mov", 80), (0x1d6264, "mov", 96)):
        require(ins(at, op).disp == offset, f"collision grid at {at:#x}")
    require(ins(0x14839a, "call").operands[0].imm == sites["Close"], "Open should call Close first")
    require(ins(0x1ceebf, "call").operands[0].imm == ins(0x146584, "call").operands[0].imm == sites["Close"] and
            ins(0x1cf429, "call").operands[0].imm == ins(0x14ed64, "call").operands[0].imm == sites["Close"] and
            ins(0x1cf42e, "call").operands[0].imm == 0x1ca380 and rip(0x1ca3b4) == int(layout["active"], 0) and
            ins(0x1ca3bb, "call").operands[0].imm == ins(0x1cf445, "call").operands[0].imm == sites["UnInit"] and
            code.startswith(bytes.fromhex("488b4b10488b01ff1048c7431000000000"), 0x14ee3c) and
            code.startswith(bytes.fromhex("488b4b10488b01ff1048c7431000000000"), 0x14665c) and
            ins(0x146abd, "je").operands[0].imm == 0x146d0e and ins(0x146d0a, "mov").operands[1].imm == 0 and
            ins(0x146adb, "call").operands[0].imm == 0x1b5a00 and
            rip(0x1b5b3b) == int(profile["draw"]["graph"], 0) and
            ins(0x1b5b45, "call").op_str == "qword ptr [rax + 0x80]", "Hf1 window exit teardown")
    field(0x146ab6, "cmp", "opened", 1)
    field(0x146d0a, "mov", "opened", 1)
    field(0x148954, "mov", "opened", 1)
    field(0x1483f4, "mov", "name", 8)
    for at, filename in ((0x14844c, b"scene.i3d"), (0x148537, b"check.bin"), (0x1487a8, b"cache.bin")):
        require(code.startswith(b"missions\\%s\\" + filename + b"\0", rip(at, "lea")), "mission file reference")
    for active, call in ((0x14fb9b, 0x14fba2), (0x1cb4be, 0x1cb4c8), (0x1f99b2, 0x1f99b9)):
        require(rip(active) == int(layout["active"], 0) and ins(call, "call").operands[0].imm == sites["Tick"],
                f"mission tick owner at {call:#x}")
    require(ins(0x1f970e, "movzx").op_str == "r14d, dl" and ins(0x1f99ad, "test").op_str == "r14b, r14b"
            and ins(0x1f99b0, "je").operands[0].imm == 0x1f99c0, "menu must gate mission updates")
    # The local ai_path_node starts at rsp+0x68. GetPathNode writes the
    # turn at +0x38. Both isInNextConn reads and the two -1 sentinels in
    # GetOptimalPath identify +0x34 as the web index. Hf1 stores at +0x38.
    frame = ins(0xff1bd, "lea").disp + ins(0xff1c2, "sub").operands[1].imm
    node = ins(0xfff4b, "lea").disp
    require(frame == 0x100 and node == 0x68 and ins(0x100614, "lea").disp == node
            and ins(0x1006f7, "lea").disp == node, "Hf1 path node stack layout")
    for at in (0x107573, 0x10757e, 0xfec34):
        require(ins(at, "mov").disp == 0x34, "Hf1 web index consumer")
    for at in (0x10013c, 0x1008f7):
        sentinel = ins(at, "mov")
        require(frame + sentinel.disp - node == 0x34 and sentinel.operands[1].imm & 0xffffffff == 0xffffffff,
                "Hf1 web index sentinel")
    for at in (0x100bc3, 0x100fb8, 0xfe308, 0xfe779, 0xfe97a):
        require(ins(at, "mov").disp == 0x38, "Hf1 path turn writer")
    require(len(profile["pathNodeStores"]) == 3, "missing Hf1 path writers")
    for (value, prefix), call, target, offset in zip(profile["pathNodeStores"],
                                            (0xfff60, 0x100629, 0x100707),
                                            (0x100a10, 0x100a10, 0x100e00), (11, 15, 13)):
        start = int(value, 0)
        write = ins(start + 6, "mov")
        require(code[start:start + 15].hex() == prefix and start == call + offset
                and ins(call, "call").operands[0].imm == target and write.bytes.hex() == "894da0"
                and frame + write.disp - node == 0x38 and frame - 0x64 - node == 0x34,
                f"Hf1 path writer near {call:#x}")
    ships = profile["steamships"]
    for key, expected, method in (("init", 0x177ee0, 0x23a8c8), ("done", 0x177df0, 0x23a8d0)):
        addr, prefix = ships[key]
        require(int(addr, 0) == expected and len(prefix) == 32 and code.startswith(bytes.fromhex(prefix), expected)
                and int.from_bytes(code[method:method+8], "little") == image_base + expected,
                f"unexpected Hf1 steamships {key}")
    # Two 0x38-byte entries. CreateFrame(4) stores a sound at +0x30
    # and links it to the model at +0x10. GameDone frees the model and
    # both optional passengers, leaving the sound's creator reference.
    require(int(ships["table"], 0) == 0x27d0d0 and int(ships["soundMethods"], 0) == 0x96c60 and
            code[0x178ab8:0x178abf].hex() == "83bfa001000000" and
            code[0x178d72:0x178d79].hex() == "488d1d57431000" and
            code[0x178e80:0x178e98].hex() == "ba04000000ff90a00000008b4c2440486bd1384889441330" and
            code[0x178eae:0x178ec5].hex() == "486bd038488b4c1330488b014533c0488b541310ff5058" and
            code[0x178f51:0x178f5a].hex() == "83f8020f8226feffff" and
            code[0x177e62:0x177e77].hex() == "83bba001000000745c488b0d6e521000488b01ff10" and
            [at + 7 + struct.unpack_from("<i", code, at + 3)[0]
             for at in (0x177e77, 0x177e88, 0x177e99, 0x177ea5, 0x177eb6)] ==
            [0x27d0f0, 0x27d0f8, 0x27d118, 0x27d128, 0x27d130], "unexpected Hf1 steamships layout")
    # GetSpecNodeC consumes the first waypoint twice. The direct branch
    # substitutes position and width just before the two distance tests.
    ai = profile["aiRestore"]
    for key, expected in (("first", 0x103fac), ("firstPoint", 0x103fce),
                          ("second", 0x10406b), ("secondPoint", 0x10407d),
                          ("crouch", 0x112af4), ("crouchResult", 0x112b08),
                          ("normal", 0x112c6f), ("normalResult", 0x112c7c)):
        addr, prefix = ai[key]
        sig = bytes.fromhex(prefix)
        require(int(addr, 0) == expected and 12 <= len(sig) <= 24 and code.startswith(sig, expected),
                f"unexpected Hf1 AI {key}")
    require(ins(0x105897, "call").operands[0].imm == 0x103530 and
            ins(0x10585b, "movsd").disp == 0x24 and ins(0x10584c, "movss").disp == 0x2c and
            ins(0x103f9a, "mov").op_str == "rax, qword ptr [rbx + 0x18]" and
            ins(0x103f9e, "mov").op_str == "ecx, dword ptr [rax + 0x34]" and
            ins(0x103fa1, "imul").op_str == "r12, rcx, 0x22" and rip(0x103fa5) == 0x26bf00 and
            [int(nav[k], 0) for k in ("web", "nodes", "count", "webStride")] == [64, 8, 20, 34] and
            all(ins(p, "movzx").op_str == "eax, word ptr [r12 + r13 + 0x10]" for p in (0x103fb4, 0x10406b))
            and all(ins(p, "mulss").op_str == "xmm2, xmm7" for p in (0x103fca, 0x104079)),
            "unexpected Hf1 direct waypoint context")
    for lookup, aim, result, target_offset, aim_offset in (
            (0x112ae5, 0x112af4, 0x112b08, 0x38, 0x40), (0x112c59, 0x112c6f, 0x112c7c, 0x50, 0x60)):
        require(ins(lookup, "call").operands[0].imm == 0x1b8ab0 and
                ins(lookup + 5, "mov").disp == target_offset and
                ins(aim, "mov").op_str == "rcx, qword ptr [rax + 0x88]" and
                ins(result - 3, "call").disp == 0x70 and ins(result, "mov").disp == aim_offset and
                ins(result + 10, "cmp").disp == target_offset and ins(result + 20, "cmp").disp == aim_offset,
                "unexpected Hf1 saved action validation")
    # AISEG-V1.1 uses 32-bit disk records, unlike the widened actor and
    # corner records. The other special types share the actor read site.
    segments = profile["segments"]
    for key, length in (("read", 12), ("actor", 20), ("corner", 16)):
        addr, prefix = segments[key]
        start = int(addr, 0)
        require(code[start:start + length].hex() == prefix, f"invalid Hf1 segment {key}")
    thunk = int(segments["read"][0], 0)
    require(rip(thunk, "jmp", 0) in reads, "Hf1 segment reader import")
    for key, alloc, operand, length in (("actor", 0x14510d, 0x145117, 20), ("corner", 0x1450cf, 0x1450e3, 16)):
        call = ins(int(segments[key][0], 0) + length - 5, "call")
        require(call.operands[0].imm == thunk and ins(alloc, "mov").operands[1].imm == 64
                and ins(operand, "mov").operands[1].imm == 64, f"Hf1 segment {key} read")
    require(ins(0x1450fb, "mov").disp == 0x30 and ins(0x145107, "mov").disp == 0x38,
            "Hf1 segment corner claim fields")
    menus = profile["menus"]
    cursor = int(menus["cursor"], 0)
    saves = profile["saves"]
    # The profile's serialized header is unchanged. The garage follows
    # two vectors and each live entry also contains a native C_car pointer.
    m = int(saves["manager"], 0)
    require(rip(0x1547f0, "lea") == m + int(saves["name"], 0) == m + int(saves["profile"], 0) + 8,
            "Hf1 profile name")
    for key, read, write in (("raceCars", 0x21d9da, 0x21d5d4), ("freeCars", 0x21d9f3, 0x21d5e6),
                             ("freeLevel", int(saves["levelRead"], 0), int(saves["levelWrite"], 0))):
        require(int(saves[key], 0) == ins(read, "mov").disp == ins(write, "mov").disp,
                f"Hf1 profile field {key}")
    require(ins(0x21ffe1, "mov").disp == int(saves["stealCars"], 0) and
            ins(0x21ffde, "mov").disp == 0x1c, "Hf1 saves stealCars permissions")
    garage = ins(0x2203ba, "mov").operands[0].mem
    require(garage.disp == ins(0x220423, "mov").disp == int(saves["garage"], 0) and
            ins(0x2203ae, "mov").disp == garage.disp + 8 and
            ins(0x2203ab, "add").op_str == "r8, r8" and garage.index == capstone.x86.X86_REG_R8 and
            garage.scale * 2 == int(saves["garageStride"], 0), "Hf1 save garage")
    for key in ("guid", "guidCaller", "frame", "actorSize", "actorBuffer", "inventoryRead", "resolve",
                "state", "stateBytes", "stateCursor", "paths", "weapons"):
        addr, prefix = saves[key]
        at = int(addr, 0)
        require(len(prefix) >= 24 and code[at:at + len(prefix) // 2].hex() == prefix,
                f"unexpected Hf1 save {key}")
    require(int(saves["resolve"][0], 0) == 0x1b8ab0 and
            rip(0x1b8ab0) == rip(0x1b8aba) + 8 == int(profile["world"]["globalActors"], 0) + 8 and
            ins(0xb458, "mov").disp == 2 and
            ins(0xb45b, "mov").disp == ins(0x1b8ad9, "cmp").disp == int(saves["number"], 0) == 0x24,
            "Hf1 actor number in GUID write and lookup")
    frame = ins(0x21fc0d, "lea").disp + ins(0x21fc15, "sub").operands[1].imm
    require(ins(0x222519, "mov").op_str == "edi, dword ptr [rbp]" and
            ins(0x2225a8, "lea").disp == ins(0x2225a3, "mov").disp and
            frame - ins(0x2225a8, "lea").disp == int(saves["stateSize"], 0) == 0xc0 and
            int(saves["stateCursor"][0], 0) + 33 == 0x2225bd and
            ins(0x2225b8, "call").operands[0].imm == int(saves["state"][0], 0) and
            ins(0x1c2d9c, "add").operands[1].imm == 0x43 and ins(0x1c2daa, "call").operands[0].imm == 0xa71e0,
            "Hf1 stateSize and decoded game header")
    require(ins(0xa753e, "movzx").disp == 0xae and ins(0xa75d3, "add").operands[1].imm == 0xb8 and
            all(ins(p, "imul").operands[2].imm == 0x88 for p in (0xa7658, 0xa766c)) and
            ins(0xa7719, "movzx").disp == 0x68 and ins(0xa77f1, "mov").disp == 0x70 and
            ins(0xa63ff, "mov").disp == 0x80 and ins(0x1c2f2a, "lea").disp == 25 and
            ins(0x1c3066, "add").operands[1].imm == 16 and
            ins(0x1c333f, "call").operands[0].imm == int(saves["weapons"][0], 0) and
            ins(0x166953, "lea").disp == 56 and ins(0x1669e6, "movsd").disp == 24 and
            ins(0x166a0c, "movups").disp == 36 and ins(0x166ace, "mov").disp == 52,
            "Hf1 chase paths and dropped weapon records")
    data = ins(0x221f9d, "lea").disp
    head = int(saves["actorHead"], 0)
    require(data == ins(0x221f33, "mov").disp and data + head == ins(0x221f74, "lea").disp and
            data + head + 0x84 == frame + ins(0x221ea1, "mov").disp and
            ins(0x221fa5, "call").operands[0].imm == int(saves["guid"][0], 0) and
            int(saves["guidCaller"][0], 0) == 0x221f9d, "Hf1 actor header at GUID load")
    require(ins(0x19374b, "lea").disp == 0x17e and ins(0x1a4f79, "add").operands[1].imm == 0x22 and
            ins(0x21fa30, "mov").operands[1].imm == 0x124 and
            ins(0x21fbeb, "add").operands[1].imm == 0x120 and
            all(ins(a, "call").operands[0].imm == int(saves["inventoryRead"][0], 0)
                for a in (0x193d52, 0x1c31a5)), "Hf1 inventory disk width")
    require(rip(0x1fbc69) == rip(0x1fbc77, operand=0) == cursor and
            rip(0x1fbc6f, "add", 0) == cursor + 4, "Hf1 menu cursor")
    require(rip(0x1f9866, operand=0) == rip(0x1f9954) == int(menus["current"], 0), "Hf1 active menu window")
    require(rip(0x1f97d6, "movss", 0) == rip(0x1f9804, "movss", 0) - 4 == int(menus["scale"], 0),
            "Hf1 menu design to display scale")
    require(rip(0x1f0aaa) == m + int(saves["freeLevel"], 0), "Hf1 freeride progression")
    field(0x1f8b57, "mov", "closing", 1, menus)
    field(0x1eed98, "mov", "track", 4, menus)
    field(0x1fa020, "mov", "controls", 8, menus)
    # GM_Menu's native page lifecycle, factory record chain and vector
    # allocator. Three entries including MenuOpen are leaf functions.
    page = menus["page"]
    for key, call in (("allocate", 0x1ef854), ("constructor", 0x1ef869),
                      ("create", 0x1f985e), ("destroy", 0x1f9c5b),
                      ("exchange", 0x1f035a), ("append", 0x1f9252),
                      ("open", 0x1ef9c1), ("close", 0x15018e), ("insert", 0x1f0cee),
                      ("focusUp", 0x1fbe53), ("focusDown", 0x1fbe46),
                      ("focusPrev", 0x1fbe6a), ("focusNext", 0x1fbe77)):
        value, prefix = page[key]
        target = int(value, 0)
        require((target in starts or key in ("open", "focusPrev", "focusNext")) and
                code[target:target + 12].hex() == prefix and
                ins(call, "call").operands[0].imm == target, f"Hf1 menu {key}")
    require(rip(0x1fa7a0) == rip(0x1fa7b2, operand=0) == int(menus["current"], 0) and
            ins(0x1fa7b9, "jmp").operands[0].imm == int(page["create"][0], 0) and
            ins(0x1f90b0, "test").op_str == "rdx, rdx" and
            ins(0x1f90b3, "je").operands[0].imm == 0x1f92d3, "Hf1 menu open and empty definition")
    require(rip(0x1f9200) == rip(0x1fa59a) == int(page["head"], 0) and
            rip(0x1f9265, "movss") == int(page["margin"], 0) and
            rip(0x1edd24, "lea") == rip(0x1eea20, "lea") == int(page["database"], 0) and
            ins(0x1f9210, "cmp").disp == 16 and ins(0x1f9215, "mov").disp == 24 and
            ins(0x1f9226, "call").op_str == "qword ptr [rax]" and
            ins(0x1f927d, "call").disp == 32, "Hf1 menu component construction")
    for pc, offset in ((0x1f8b27, 8), (0x1f8b2f, 16), (0x1f8b37, 24), (0x1f8b3f, 32),
                       (0x1f8b47, 40), (0x1f8b4f, 48), (0x1f8b63, 68)):
        require(ins(pc, "mov").disp == offset, "Hf1 GM_Menu layout")
    for pc, op, offset in ((0x1e8fd0, "movzx", 96), (0x1e8fe0, "movzx", 88),
                           (0x1e9060, "mov", 96), (0x1e9080, "movss", 88),
                           (0x1e9090, "movss", 92), (0x1eb8f0, "mov", 88), (0x1eb8f3, "mov", 92)):
        require(ins(pc, op).disp == offset, f"Hf1 menu value at {pc:#x}")
    for pc, offset in ((0x1fa04c, 24), (0x1fa10d, 20)):
        require(ins(pc, "jmp").disp == offset * 8, "Hf1 menu control getter")
    saves = profile["saves"]
    for key, calls in (("load", (0x1cb5a9, 0x1cb60b, 0x1ce9c2, 0x21e422)),
                       ("save", (0x21f9e2, 0x21e48f)), ("start", (0x1cea3d, 0x1ceb74)),
                       ("remove", (0x1f8312,)), ("quick", (0x1cb277,))):
        value, prefix = saves[key]
        start = int(value, 0)
        # MSVC omits unwind entries for this leaf (no calls or stack frame).
        leaf = key == "start" and code[start - 4:start] == bytes([0xcc]) * 4 and ins(0x223547, "ret")
        require((start in starts or leaf) and code[start:start + 12].hex() == prefix and
                all(ins(at, "call").operands[0].imm == start for at in calls), f"Hf1 save manager {key}")
    for at in (0x1cb5a2, 0x1cb604, 0x1ce9bb, 0x1cea36, 0x1ceb6d, 0x1f830b, 0x21e414, 0x21e481):
        require(rip(at, "lea") == int(saves["manager"], 0), "Hf1 save manager instance")
    for at in (0x21f77e, 0x21fc8b, 0x22372b):
        field(at, "mov", "profile", 4, saves)
    for at in (0x21fc84, 0x223724):
        field(at, "mov", "slot", 4, saves)
    field(0x21f99f, "cmp", "skipSave", 1, saves)
    field(0x21f9b3, "mov", "skipSave", 1, saves)
    field(0x1cb5df, "mov", "game", 8, profile["world"])
    field(0x1cb5f3, "cmp", "missionEnd", 4, saves)
    require(ins(0x1cb5f3, "cmp").operands[1].imm == 3 and
            ins(0x21c6c7, "imul").operands[2].imm == 0x54 and ins(0x21c6da, "mov").disp == 8,
            "Hf1 retry and profile layout")
    for at in (0x21fca2, 0x223742):
        require(rip(at) == int(saves["alternate"], 0), "Hf1 quick save slot override")
    require(code.startswith(b"savegame\\%s64.sav\0", rip(0x21e3e7, "lea")), "Hf1 quick save filename")
    combat = profile["combat"]
    for key in ("humanCtor", "actorDtor", "deleteActor", "hit", "shoot", "explosion", "carExplosion"):
        value, prefix = combat[key]
        addr = int(value, 0)
        require(addr in starts and len(prefix) in (24, 48) and code[addr:addr+len(prefix)//2].hex() == prefix,
                f"invalid combat entry {key}")
    for key, calls in (("shoot", (0x195d9d, 0x1953f3, 0x176899, 0x1b7b70, 0x1b7d3d)),
                       ("explosion", (0x74193, 0x2170c)), ("carExplosion", (0x785c2,))):
        for at in calls:
            require(ins(at, "call").operands[0].imm == int(combat[key][0], 0), f"native {key} at {at:#x}")
    require(ins(0x195d71, "mov").disp == 0x38 and ins(0x195d8e, "movss").disp == 0x78 and
            ins(0x195d97, "movss").disp == 0x20 and ins(0x1c0fa4, "mov").op_str == "rcx, r9" and
            ins(0x1c0fab, "mov").op_str == "rsi, r8", "shot vectors and power")
    require(ins(0x1c016f, "movaps").op_str == "xmm11, xmm3" and ins(0x1c0173, "mov").op_str == "rbx, r8"
            and ins(0x1c01b2, "movss").disp == 0x90, "explosion range, position and damage")
    require(rip(0x17ac23, "lea") == 0x23ac18 and ins(0x17aeaa, "mov").op_str == "rax, rbx" and
            ins(0x17adf2, "mov").operands[1].imm == 3 and
            ins(0x17af43, "jmp").operands[0].imm == int(combat["actorDtor"][0], 0) and
            rip(0x7499, "lea") == rip(0x752f, "lea") == 0x232058 and
            rip(0x74df) == rip(0x7575) == int(profile["world"]["globalActors"], 0),
            "actor construction or destruction")
    for vtable, rva in ((0x23ac18, int(combat["hit"][0], 0)), (0x23b4c8, 0x1a4b00)):
        require(struct.unpack_from("<Q", code, vtable + 31 * 8)[0] == 0x140000000 + rva, "virtual Hit")
    require(ins(0x1a4b85, "call").operands[0].imm == int(combat["hit"][0], 0) and
            ins(0x1a4b7a, "movss").disp == 0x28 and ins(0x1a4b61, "mov").disp == 0x38,
            "player Hit forwards damage and part")
    field(0x18870d, "cmp", "alive", 1, profile["world"])
    bag = profile["inventory"]
    # LoadMaterialsFromBin publishes the result of the executable's array
    # allocator and frees that pointer when the database is replaced.
    alloc, prefix = bag["allocate"]
    alloc = int(alloc, 0)
    require(ins(0x225956, "call").operands[0].imm == alloc and len(prefix) >= 24 and
            code[alloc:alloc + len(prefix) // 2].hex() == prefix and
            ins(alloc, "jmp").operands[0].imm == int(profile["scripts"]["allocate"][0], 0) and
            rip(0x225921) == rip(0x22595e, operand=0) == rip(0x225b44) == int(bag["table"], 0) and
            rip(0x225999, operand=0) == int(bag["count"], 0), "inventory table, count or allocation")
    # C_program dispatch and native inventory operations. Neither a copied
    # 32-bit slot nor a pointer-width assumption describes the saved records.
    for command, target in ((59, 0x7471a), (61, 0x74852)):
        require(struct.unpack_from("<I", code, 0x7e8b8 + (command - 1) * 4)[0] == target,
                f"unexpected inventory command {command}")
    for at, key in ((0x74798, "insert"), (0x748be, "remove"), (0x747a0, "model"),
                    (0x748c6, "model"), (0x747c2, "choose")):
        val, prefix = bag[key]
        target = ins(at, "call").operands[0].imm
        require(target == int(val, 0) and target in starts and code[target:target+12].hex() == prefix,
                f"inventory {key} at {at:#x}")
    for at in (0x74791, 0x747b1, 0x748ad, 0x1a21ba):
        field(at, "lea", "object", 8, bag)
    require(ins(0x747a5, "cmp").operands[1].imm == 27 and
            ins(0x747b8, "call").operands[0].imm == 0x71dd0, "weapon selection for entity")
    field(0x71ddc, "movzx", "hand", 2, bag)
    field(0x21e87f, "mov", "numExtra", 4, bag)
    for at, key, n in ((0x21e779, "hand", 0), (0x21e7f6, "belt", 1), (0x21e809, "coat", 6),
                       (0x21e894, "extra", 7), (0x224430, "car", 11)):
        field(at, "cmp", key, 2, bag)
        require(int(bag[key], 0) == int(bag["hand"], 0) + 24 * n, f"inventory slot {key}")
    require(ins(0x21e7a2, "add").operands[1].imm == int(bag["slotSize"], 0) == 24 and
            ins(0x21b3c4, "imul").operands[2].imm == 188 and rip(0x21b3a5) == int(bag["count"], 0)
            and rip(0x21b3bd) == int(bag["table"], 0), "inventory record layout, count or table")
    world = profile["world"]
    # C_game::Init selects the last player outside a cutscene, then gets
    # its model's world position. InvalidateActor visits the global registry.
    field(0x14ec2c, "mov", "game", 8, world)
    field(0x1b9b0b, "mov", "player", 8, world)
    field(0x1b9af9, "cmp", "type", 4, world)
    field(0x1b9b77, "mov", "frame", 8, world)
    field(0x1b9b83, "test", "flags", 1, world)
    field(0x1b9b9c, "movsd", "matrix", 8, world, -48)
    field(0x148fbf, "mov", "name", 8, world)
    require(rip(0x1bc330) == rip(0x1bc2f4, "sub") == rip(0x1bc2ea) - 8 == int(world["globalActors"], 0),
            "actor registry base and end")
    field(0x1bc340, "mov", "type", 4, world)
    # Mission::Close and AddTemporaryActor iterate different lists. A
    # traffic element's first byte controls whether its car is in play.
    field(0x146b5d, "mov", "missionActors", 8, world, -8)
    field(0x146b61, "sub", "missionActors", 8, world)
    field(0x1b144a, "mov", "temporaryActors", 8, world)
    field(0x1b1451, "mov", "temporaryActors", 8, world, -8)
    field(0x1b1504, "add", "temporaryActors", 8, world, -8)
    require(rip(0xb120a) == rip(0xb1203) - 8 == int(world["traffic"], 0)
            and ins(0xb1241, "mov").operands[1].mem.scale == 8
            and ins(0xb1245, "cmp").op_str == "byte ptr [rcx], 0", "traffic active element")
    field(0xb1296, "mov", "trafficCar", 8, world)
    field(0xbd141, "mov", "trafficCar", 8, world)
    require(rip(0x18b76d, "lea") == int(world["indicators"], 0)
            and ins(0x18b774, "call").operands[0].imm == 0x20f410, "radar vehicle owner")
    field(0x20f410, "mov", "lastCar", 8, world)
    field(0x1bc3ff, "cmp", "vehicle", 8, world)
    field(0x75860, "mov", "vehicle", 8, world)
    # GameInit copies the local frame position and direction. MovementIntern
    # applies the previous speed ramp and integrates gravity at 9.81 m/s^2.
    field(0x17c195, "mov", "frame", 8, world)
    field(0x17c1a9, "movsd", "position", 8, world)
    field(0x17c1d1, "movsd", "direction", 8, world)
    field(0x17c1df, "mov", "action", 8, world)
    field(0x17c203, "mov", "clip", 4, world)
    field(0x1897bd, "mov", "clip", 4, world)
    field(0x182dcf, "lea", "machine", 8, world)
    field(0x1897e5, "lea", "machine", 8, world)
    field(0x18dedb, "movss", "fall", 4, world)
    field(0x18df0d, "movss", "fall", 4, world)
    require(struct.unpack_from("<d", code, rip(0x18def9, "mulsd"))[0] == 9.81, "fall integration")
    field(0x1109b0, "movsd", "velocity", 8, world)
    field(0x18d5a2, "movss", "velocity", 4, world)
    field(0x18d616, "movss", "ramp", 4, world)
    field(0x18d627, "mulss", "previous", 4, world)
    clock = int(world["animTime"][0], 0)
    require(clock in starts and code[clock:clock+12].hex() == world["animTime"][1]
            and ins(0x182dd6, "call").operands[0].imm == ins(0x1897f8, "call").operands[0].imm == clock
            and [ins(x, "call").disp for x in (0x11d94, 0x11da5, 0x11db4)] == [0xc8, 0x10, 0xf8],
            "unexpected active animation clock")
    sites["animTime"] = clock
    # HUMAN_GETPROPERTY's energy index and the HUD update refer to the same floats.
    field(0x75cd9, "movss", "maximum", 4, world, 4)
    field(0x75cf8, "movss", "health", 4, world, 4)
    field(0x75d20, "cmp", "alive", 1, world)
    field(0x1bb272, "movss", "health", 4, world)
    field(0x1bb27a, "divss", "maximum", 4, world)
    field(0x1c34b7, "movzx", "shown", 1, world)
    field(0x1c34c2, "mov", "money", 4, world)
    field(0x1c37e0, "cmp", "shown", 1, world)
    field(0x1c37e7, "mov", "money", 4, world)
    require(rip(0x1bb292, "lea") == rip(0x1c37ef, "lea") == int(world["indicators"], 0), "HUD owner")
    # These two leaf functions have no unwind record. Require both a calling
    # instruction and the in-image prefix the running adapter checks.
    for key, call in (("scoreSet", 0x7db2d), ("setLives", 0x1bb299)):
        rva = int(world[key][0], 0)
        require(ins(call, "call").operands[0].imm == rva and code[rva:rva + 12].hex() == world[key][1],
                f"unexpected {key} target")
        sites[key] = rva
    lookups = profile["loadLookup"]
    # G_indicators::Tick asks for a plain texture with zero flags on
    # the first map-enabled tick. The graph still decides the winner.
    require(rip(0x212bc6) == int(profile["draw"]["graph"], 0) and
            code.startswith(bytes.fromhex("4533c948895424204533c0"), 0x212bcd) and
            code.startswith(b"0mapar.bmp\0", rip(0x212bd8, "lea")) and
            ins(0x212be2, "call").operands[0].mem.disp == 8, "Hf1 indicator map texture")
    # One private destination. No lookup or branch can intervene between
    # duplicating the base model and assigning the final instance name.
    addr, prefix = lookups["blockCopy"]["caller"]
    require(int(addr, 0) == 0x373a and len(prefix) == 32 and code.startswith(bytes.fromhex(prefix), 0x373a)
            and rip(0x3706) == int(profile["draw"]["driver"], 0)
            and code.startswith(bytes.fromhex("ba09000000ff90a0000000488bf0"), 0x3710)
            and code.startswith(bytes.fromhex("488b540f084c8b00488b12488bc841ff5078"), 0x372c)
            and rip(0x374a, "lea") == 0x22eed8 and code.startswith(b"off%iseg%i\0", 0x22eed8)
            and code.startswith(bytes.fromhex("488d4d97e8063900004c8b06488d5597488bce41ff5050"), 0x3751),
            "Hf1 block copy caller")
    # Each immediate model creation forwards one known filename to the
    # stock cache. The gate at CreateFrame sees RSP after the call.
    for key, site, name, source, cache, call in (
            ("traffic", 0xb4d65, 0xb4da0, "[rbp - 0x10]", 0xb4da9, 0xb4db0),
            ("garage", 0x219038, 0x21904b, "[rsp + 0x140]", 0x219063, 0x21906d),
            ("restore", 0x2210a1, 0x2210c7, "[rbp - 0x70]", 0x2210ce, 0x2210d5),
            ("police", 0xa1752, 0xa1781, "r14", 0xa1787, 0xa178e),
            ("person", 0x8e788, 0x8e7ab, "rbx", 0x8e7b1, 0x8e7b8),
            ("walker", 0x56b80, 0x56bab, "rbx", 0x56b9c, 0x56bb6)):
        addr, prefix = lookups["actorFrames"][key]
        create = ins(site + 8, "call")
        require(int(addr, 0) == site and 32 <= len(prefix) <= 48 and code.startswith(bytes.fromhex(prefix), site)
                and rip(site - 7) == int(profile["draw"]["driver"], 0)
                and ins(site + (0 if key in ("garage", "walker") else 3), "mov").op_str == "edx, 9"
                and create.operands[0].mem.disp == 0xa0 and create.size == (7 if key == "police" else 6)
                and ins(name, "lea" if source.startswith("[") else "mov").op_str == "r8, " + source
                and rip(cache, "lea") == int(profile["resources"]["models"], 0)
                and ins(call, "call").operands[0].imm == int(profile["resources"]["open"][0], 0),
                f"Hf1 prepared actor {key}")
    entry, prefix = lookups["sceneFrame"]
    require(int(entry, 0) == 0x149cdf and 24 <= len(prefix) <= 48 and
            code.startswith(bytes.fromhex(prefix), 0x149cdf) and
            ins(0x149c7c, "lea").op_str == "rcx, [rsp + 0x40]" and
            ins(0x149c81, "call").operands[0].imm == 0x537a0 and
            ins(0x538be, "call").operands[0].imm == 0x40a0 and
            rip(0x149cc5) == int(profile["draw"]["driver"], 0) and
            ins(0x149ce1, "call").op_str == "qword ptr [rax + 0xa0]" and
            ins(0x149ce7, "mov").op_str == "r15, rax" and ins(0x149d0c, "call").operands[0].mem.disp == 0x50 and
            ins(0x149d1e, "call").operands[0].mem.disp == 0xb8 and
            rip(0x14a02a, "lea") == int(profile["resources"]["models"], 0) and
            ins(0x14a031, "call").operands[0].imm == int(profile["resources"]["open"][0], 0),
            "Hf1 prepared scene model")
    for field_name, offset in (("begin", 0x554b), ("finish", 0x59c0), ("grow", 0x1e60)):
        addr, prefix = lookups["placements"][field_name]
        require(int(addr, 0) == offset and 24 <= len(prefix) <= 48 and
                code.startswith(bytes.fromhex(prefix), offset), f"Hf1 prepared placements {field_name}")
    require(ins(0x4d4f, "mov").op_str == "rdi, rdx" and ins(0x4d52, "mov").op_str == "r12, rcx" and
            ins(0x5016, "mov").operands[0].mem.disp == 0x58 and ins(0x557d, "cmp").operands[0].mem.disp == -4 and
            ins(0x5568, "mov").operands[1].mem.disp == 0x1c and ins(0x5610, "cmp").operands[0].mem.disp == 0x20 and
            ins(0x572b, "call").operands[0].imm == 0x5b80 and ins(0x5948, "call").operands[0].imm == 0x1e60 and
            ins(0x59ba, "jne").operands[0].imm == 0x5560 and ins(0x59d8, "add").operands[1].imm == 0x90 and
            ins(0x5939, "add").operands[1].imm == 0x44 and ins(0x5944, "lea").operands[1].mem.disp == 0x58 and
            ins(0x5a71, "call").operands[0].imm == 0x2285f1 and
            code.startswith(b"0rek23.i3d\0", 0x22ee68) and code.startswith(b"0rek17.i3d\0", 0x22ee78),
            "Hf1 prepared placements reader")
    for pos, offset in ((0x5906, 0), (0x5730, 2), (0x5606, 4), (0x58de, 52)):
        require(ins(pos, "mov").operands[0].mem.disp == offset - 0x70, "Hf1 prepared placements fields")
    for pos, size, offset in ((0x5780, 12, 8), (0x57d4, 16, 20), (0x5828, 12, 36),
                              (0x587c, 4, 48), (0x58cc, 12, 56)):
        require(ins(pos, "mov").operands[1].imm == size and ins(pos + 6, "lea").operands[1].mem.disp == offset - 0x70,
                "Hf1 prepared placements transforms")
    for field_name, offset in (("create", 0x5c1f), ("caller", 0x4ace)):
        addr, prefix = lookups["props"][field_name]
        require(int(addr, 0) == offset and 24 <= len(prefix) <= 48 and
                code.startswith(bytes.fromhex(prefix), offset), f"Hf1 prepared prop {field_name}")
    require(rip(0x5c18) == int(profile["draw"]["driver"], 0) and
            rip(0x5c48, "lea") == int(profile["resources"]["models"], 0) and
            ins(0x5baa, "mov").op_str == "rdi, rdx" and ins(0x5c22, "mov").op_str == "edx, 9" and
            ins(0x5c27, "call").op_str == "qword ptr [rax + 0xa0]" and
            ins(0x5c2d, "mov").op_str == "r12, rax" and ins(0x5c3a, "mov").operands[0].mem.disp == 32 and
            ins(0x5c4f, "call").operands[0].imm == int(profile["resources"]["open"][0], 0) and
            ins(0x4917, "mov").op_str == "eax, 0x10" and ins(0x493e, "or").op_str == "r8d, ecx" and
            ins(0x4ace, "call").op_str == "qword ptr [rax + 0xa0]", "Hf1 prepared prop handoff")
    init_address, init_prefix = lookups["gameInit"]
    require(12 <= len(bytes.fromhex(init_prefix)) <= 24 and
            code.startswith(bytes.fromhex(init_prefix), int(init_address, 0)) and
            all(ins(site, "call").operands[0].imm == int(init_address, 0)
                for site in (0x1ce8d6, 0x1cea4d, 0x1ceb90, 0x2211f7)) and
            ins(0x1ceb8c, "mov").operands[1].mem.disp == int(profile["world"]["game"], 0) and
            ins(0x1bb7e9, "mov").op_str == "al, 1", "Hf1 direct mission game init")
    diff_address, diff_prefix = lookups["diff"]
    require(12 <= len(bytes.fromhex(diff_prefix)) <= 24 and
            code.startswith(bytes.fromhex(diff_prefix), int(diff_address, 0)) and
            all(ins(site, "call").operands[0].imm == int(diff_address, 0) for site in (0x74bb5, 0x14fc99)) and
            ins(0x74bb1, "mov").operands[1].mem.disp == int(profile["world"]["game"], 0) and
            ins(0x1be130, "mov").op_str == "rbx, rdx" and ins(0x1be133, "mov").op_str == "r15, rcx" and
            all(ins(site, "mov").op_str == "r8d, 0xffff" for site in (0x1be677, 0x1be857)) and
            all(ins(site, "call").operands[0].mem.disp == 0xb0 for site in (0x1be681, 0x1be861)),
            "Hf1 mission change reader")
    for key, at in (("modelSlot", 0x5b80), ("afterChild", 0x1c94ed)):
        addr, prefix = lookups["frameChanges"][key]
        require(int(addr, 0) == at and code.startswith(bytes.fromhex(prefix), at), f"unexpected {key}")
    require(ins(0x572b, "call").operands[0].imm == 0x5b80 and ins(0x5734, "cmp").op_str == "ax, 0xffff"
            and ins(0x5bb5, "lea").operands[1].mem.disp == 0x18 and ins(0x5bc0, "sar").op_str == "rbx, 5"
            and ins(0x5bd0, "dec").op_str == "ebx" and ins(0x5bfb, "jne").operands[0].imm == 0x5f88
            and ins(0x5f88, "movzx").op_str == "eax, cx", "cache model slot search")
    require(ins(0x1c94cb, "mov").operands[1].mem.disp == 0x13c and ins(0x1c94e3, "dec").op_str == "ebx"
            and ins(0x1c94ea, "call").op_str == "qword ptr [rax + 0x60]"
            and ins(0x1c94f0, "call").operands[0].imm == 0x1c94b0, "recursive child loop")
    settle = lookups["settle"]
    address, prefix = settle["createSaved"]
    require(int(address, 0) == 0x22118d and len(prefix) == 32 and code.startswith(bytes.fromhex(prefix), 0x22118d)
            and ins(0x221126, "mov").op_str == "edx, dword ptr [rbp - 0x30]"
            and ins(0x221130, "call").operands[0].imm == 0x146d20
            and ins(0x221135, "mov").op_str == "rdi, rax"
            and ins(0x22114a, "call").op_str == "qword ptr [r8 + 0x90]"
            and ins(0x221153, "je").operands[0].imm == 0x2211a1
            and ins(0x221155, "mov").op_str == "rdx, rdi"
            and ins(0x22118a, "xor").op_str == "r8d, r8d"
            and ins(0x22118d, "call").operands[0].imm == int(settle["add"][0], 0)
            and ins(0x22119c, "jmp").operands[0].imm == 0x220a26
            and ins(0x1b9e49, "cmp").disp == int(profile["world"]["type"], 0)
            and ins(0x1b9e49, "cmp").operands[1].imm == 4
            and int(profile["world"]["frame"], 0) == 0x88 and int(profile["world"]["name"], 0) == 0x110
            and int(profile["frames"]["local"], 0) == 0x60, "saved vehicle registration")
    address, prefix = settle["grid"]
    require(int(address, 0) == 0x158c7c and len(prefix) == 32 and code.startswith(bytes.fromhex(prefix), 0x158c7c)
            and ins(0x1bb2da, "call").operands[0].imm == 0x159150
            and ins(0x159470, "call").operands[0].imm == 0x158690
            and ins(0x15947d, "jb").operands[0].imm == 0x159460
            and ins(0x158c6c, "mov").op_str == "rcx, qword ptr [rdi + 0x28]"
            and ins(0x158c70, "add").operands[1].imm == int(profile["cars"]["vehicle"], 0)
            and ins(0x158c77, "mov").op_str == "edx, 0x14"
            and ins(0x158c7c, "call").operands[0].imm == int(profile["factory"]["calm"][0], 0)
            and ins(0x158c91, "call").operands[0].imm == 0xd4eb0, "starting grid preparation")
    require(len(settle["parking"]) == 2, "garage parking site count")
    for (address, prefix), (offset, vehicle, budget) in zip(
            settle["parking"], ((0x2191f2, 0x2191e6, 0x2191ed), (0x2193e5, 0x2193de, 0x2193d9))):
        require(int(address, 0) == offset and len(prefix) == 32 and code.startswith(bytes.fromhex(prefix), offset)
                and ins(vehicle, "lea").operands[1].mem.disp == int(profile["cars"]["vehicle"], 0)
                and ins(budget, "mov").operands[1].imm == 40
                and ins(offset, "call").operands[0].imm == int(profile["factory"]["calm"][0], 0),
                "garage parking placement")
    require(len(settle["script"]) == 2, "vehicle script call count")
    for (address, prefix), offset in zip(settle["script"], (0x7c64d, 0x7d76b)):
        require(int(address, 0) == offset and code.startswith(bytes.fromhex(prefix), offset)
                and ins(offset, "call").operands[0].imm == int(profile["factory"]["calm"][0], 0),
                "vehicle script call")
    for key in ("init", "step", "tick", "add", "garage"):
        address, prefix = settle[key]
        require(code.startswith(bytes.fromhex(prefix), int(address, 0)), f"vehicle preparation {key}")
    wake = int(settle["wake"], 0)
    require(ins(int(settle["garage"][0], 0), "call").operands[0].imm == int(settle["add"][0], 0)
            and ins(0x22115f, "cmp").operands[1].imm == 25
            and ins(0x221163, "jae").operands[0].imm == 0x22118a
            and ins(0x221173, "mov").operands[0].mem.disp ==
                int(profile["saves"]["garage"], 0) + int(settle["garageActor"], 0)
            and ins(0x1b9e4f, "add").operands[1].imm == int(profile["cars"]["vehicle"], 0)
            and ins(0xc1b8b, "jae").operands[0].imm == 0xc1bee
            and ins(0xc1bfd, "call").operands[0].imm == 0xeaea0, "saved garage car placement")
    require(ins(int(settle["init"][0], 0), "call").operands[0].imm == int(profile["factory"]["calm"][0], 0)
            and ins(int(settle["step"][0], 0), "call").operands[0].imm == int(settle["tick"][0], 0)
            and ins(0xc1b72, "mov").operands[0].mem.disp == wake
            and ins(0xe9832, "cmp").operands[0].mem.disp == wake
            and ins(0xe90e9, "cmp").operands[0].mem.disp == wake
            and ins(0xebac8, "mov").operands[0].mem.disp == wake
            and ins(0xe93ce, "or").operands[1].imm == 2, "vehicle wake and rest")
    for key, at in (("scan", 0x47a5), ("hit", 0x496f), ("miss", 0x48fd)):
        addr, prefix = lookups["resourceSearch"][key]
        require(int(addr, 0) == at and code.startswith(bytes.fromhex(prefix), at),
                f"unexpected resource cache {key}")
    require(ins(0x46fc, "mov").op_str == "r12, r8" and ins(0x46ff, "mov").op_str == "r15, rcx"
            and ins(0x47ad, "sar").op_str == "rax, 4" and ins(0x4822, "shl").op_str == "rsi, 4"
            and ins(0x4836, "mov").op_str == "edx, dword ptr [rax + 4]"
            and ins(0x4858, "add").op_str == "r9, 8"
            and ins(0x48dc, "je").operands[0].imm == 0x496f
            and ins(0x4981, "call").op_str == "qword ptr [rax + 0x60]", "resource cache ABI")
    progress = int(lookups["progress"][0], 0)
    startup = lookups["startup"]
    for key, at, call, reg, slot in (
            ("gameClock", 0x1cb16e, 0x1cb179, "r9", "0x200"),
            ("gameDraw", 0x1cb62d, 0x1cb62d, "rax", "0xa8"),
            ("gameDisplay", 0x1cb6b6, 0x1cb6b6, "rax", "0x78"),
            ("raceClock", 0x14f9a4, 0x14f9af, "rax", "0x200"),
            ("raceDraw", 0x14ff14, 0x14ff14, "rax", "0xa8"),
            ("raceDisplay", 0x14ff44, 0x14ff44, "rax", "0x78"),
            ("creditsClock", 0x21727c, 0x21728a, "rax", "0x200"),
            ("creditsDisplay", 0x217328, 0x217328, "rax", "0x78"),
            ("menuClock", 0x1f98b4, 0x1f98c2, "rax", "0x200"),
            ("menuDraw", 0x1f9bfd, 0x1f9bfd, "rax", "0xa8"),
            ("menuDisplay", 0x1f9c0d, 0x1f9c0d, "rax", "0x78")):
        address, prefix = profile["pacing"][key]
        require(int(address, 0) == at and 24 <= len(prefix) <= 128 and code.startswith(bytes.fromhex(prefix), at)
                and ins(call, "call").op_str == f"qword ptr [{reg} + {slot}]",
                f"invalid Hf1 frame pacing site {key}")
    pace = profile["pacing"]
    for key, at, length in (("mission", 0x14ec19, 15), ("scene", 0x14ebd7, 17), ("human", 0x198003, 15),
                            ("external", 0x1978f1, 8), ("dog", 0x3b784, 8), ("ped", 0x5b22b, 5),
                            ("pedLeft", 0x5e9c4, 9), ("pedRight", 0x5eae3, 9), ("pedWalking", 0x5f119, 13),
                            ("recordHuman", 0x190673, 12), ("recordActor", 0xab33, 8),
                            ("pump", 0x80389, 15), ("pumpHandle", 0x803f2, 15), ("rail", 0x97b0f, 8),
                            ("blend", 0x137e7, 0),
                            ("transition", 0x13903, 0), ("weight", 0x139ad, 0), ("previous", 0x13c65, 0),
                            ("rest", 0x13f97, 0), ("left", 0x13fb4, 0)):
        addr, prefix = pace["animation"][key]
        require(int(addr, 0) == at and 24 <= len(prefix) <= 128 and code.startswith(bytes.fromhex(prefix), at)
                and (not length or ins(at + length - 3, "call").op_str == "qword ptr [rax + 0x28]"),
                f"invalid Hf1 animation site {key}")
    require(ins(0x136fb, "mov").op_str == "r15d, edx" and
            ins(0x197c33, "call").operands[0].imm == 0x136e0 and
            ins(0x13918, "add").op_str == "ecx, r15d" and
            ins(0x1399a, "sub").op_str == "esi, r10d" and
            ins(0x13c52, "sub").op_str == ins(0x13f87, "sub").op_str == "r13d, r8d" and
            rip(0x137ec, "mulss") == rip(0x1428c, "mulss") == 0x23234c, "invalid Hf1 animation weights")
    for key, at, data in (
            ("tick", 0x1fc050, None), ("caller", 0x1f9bde, None),
            ("angle", 0x1fc0c4, 0x2f32bc), ("scale", 0x1fc05a, 0x2f32c8),
            ("eye", 0x1fc2cc, 0x2f3330), ("speed", 0x1fc447, 0x2f32e0),
            ("goal", 0x1fc486, 0x2f32d0), ("target", 0x1fc21b, 0x2f32f0),
            ("targetSpeed", 0x1fc23b, 0x2f3300), ("targetGoal", 0x1fc501, 0x2f3310)):
        addr, prefix = pace["menuCamera"][key]
        require(int(addr, 0) == at and 24 <= len(prefix) <= 128 and code.startswith(bytes.fromhex(prefix), at)
                and (data is None or (ins(at, "movss").size == (9 if key == "targetSpeed" else 8)
                                      and rip(at, "movss") == data)), f"invalid Hf1 menu camera {key}")
    require(ins(0x1f9bdb, "mov").op_str == "ecx, r13d" and
            ins(0x1f9bde, "call").operands[0].imm == 0x1fc050 and
            ins(0x1fc081, "mov").op_str == "eax, ecx" and
            all(code[rip(at, op):][:4] == struct.pack("<f", value) for at, op, value in (
                (0x1fc09d, "divss", 10000), (0x1fc0cf, "divss", 5000),
                (0x1fc20b, "mulss", .001), (0x1fc213, "movss", .3),
                (0x1fc46e, "movss", .02), (0x1fc47e, "movss", .98))), "invalid Hf1 menu spring")
    for key, at in (("movement", 0x18d608), ("movementState", 0x18dcf5), ("vehicle", 0xe9862),
                    ("scaleTime", 0x1ad740), ("speedKey", 0x1ad813), ("roughness", 0xeb2d1),
                    ("playerSpeed", 0x1c4aac),
                    ("fuel", 0xe9919), ("fuelLeak", 0x3140a),
                    ("chassis", 0xe82d5), ("chassisHit", 0xe8c7c),
                    ("turnStart", 0xe4c34), ("turnAngle", 0xe4e41),
                    ("shotDynamic", 0x1d7630), ("shotTrace", 0x1c74cb), ("shotBox", 0x1d5420),
                    ("shotAabb", 0x1d63e2), ("shotObb", 0x1d64ad), ("shotRank", 0x1e628d),
                    ("shotSkeleton", 0x1e5d70), ("shotBody", 0x1c7dea),
                    ("scatter", 0x19e3b0), ("scatterStep", 0x19e453), ("scatterEnd", 0x19e54c),
                    ("scatterStride", 0x19e5f3), ("scatterHit", 0x19eef0), ("scatterLine", 0x1d6264),
                    ("trialRandom", 0xba60), ("trialPanic", 0x5f4a3), ("trialScream", 0x5f54e),
                    ("trialCrouch", 0x1240d4), ("trialStumble", 0x126113), ("trialIdle", 0x126881),
                    ("trialLook", 0x1272ed), ("trialSearch", 0x130ccc), ("trialBack", 0x130dbb),
                    ("trialHorn", 0xac7ae),
                    ("pedTime", 0x5f669), ("pedVelocity", 0x5ff53), ("pedStride", 0x61d20),
                    ("pedStep", 0x61d49), ("pedCommit", 0x61d73), ("pedFrame", 0x61f0d),
                    ("pedFade", 0x5edd6), ("pedFall", 0x5e69b), ("pedDrop", 0x5e6bd),
                    ("fireStep", 0x17b243), ("fireHeld", 0x19851c), ("fireEnd", 0x17b487),
                    ("fireRestart", 0x17b2ea), ("fireFoot", 0x195490), ("fireCar", 0x195dfb),
                    ("ramp", 0x197987), ("lastVelocity", 0x197a04),
                    ("stride", 0x18d65c), ("travel", 0x18df09), ("groundProbe", 0x18da06),
                    ("support", 0x18dcab), ("normal", 0x1e4b78), ("contactResult", 0x1e5259),
                    ("fallVelocity", 0x18df0d), ("airProbe", 0x18df84), ("landing", 0x18e383),
                    ("vehicleUpdate", 0xeaf36), ("sweep", 0x1e4a40), ("inOwner", 0x1e5280)):
        addr, prefix = pace[key]
        require(int(addr, 0) == at and 24 <= len(prefix) <= 128 and code.startswith(bytes.fromhex(prefix), at),
                f"invalid Hf1 motion site {key}")
    for key, at, reg, src in (("decelerate", 0x1979c6, 0, "rsi"), ("accelerate", 0x197a23, 2, "rsi"),
                              ("turn", 0x197af0, 0, "rsi"), ("turnLimit", 0x1a1d4c, 6, "rax"),
                              ("recoil", 0x19f6fc, 1, "rsi"), ("playerAlpha", 0x19f27c, 0, "rsi"),
                              ("scriptInterval", 0x79655, 0, "r8"),
                              ("projectile", 0x1c7294, 0, "rax"),
                              ("cameraTime", 0x1fe70b, 6, "rax"), ("cameraLook", 0x1fe8e5, 2, "rax")):
        addr, prefix = pace[key]
        i = ins(at, "cvtsi2sd" if key in ("playerAlpha", "cameraLook", "projectile") else "cvtsi2ss")
        require(int(addr, 0) == at and 24 <= len(prefix) <= 128 and code.startswith(bytes.fromhex(prefix), at)
                and i.size == 5 and i.op_str == f"xmm{reg}, {src}", f"invalid Hf1 player interval {key}")
    for key, at in (("ai", 0x16730), ("time", 0x167ea), ("passes", 0x16820), ("step", 0x1ca90),
                    ("parts", 0x1cac3), ("position", 0x1caef), ("velocity", 0x1cd68),
                    ("drag", 0x1919a), ("contact", 0x19262), ("normal", 0x16933),
                    ("retry", 0x173d8), ("wait", 0x17d6a), ("impulse", 0x1ae43), ("push", 0x1a15d)):
        addr, prefix = pace["rigid"][key]
        require(int(addr, 0) == at and len(prefix) == 128 and code.startswith(bytes.fromhex(prefix), at),
                f"invalid Hf1 dynamic body site {key}")
    require(ins(0x16758, "mov").op_str == "ebx, edx" and
            ins(0x167ea, "cvtsi2sd").op_str == "xmm0, rbx" and
            rip(0x167f8, "mulsd") == 0x2326b0 and code[0x2326b0:0x2326b8] == struct.pack("<d", .001) and
            rip(0x16820, "movss") == 0x232670 and code[0x232670:0x232674] == struct.pack("<f", .06) and
            ins(0x16837, "jbe").operands[0].imm == 0x16845 and
            ins(0x16839, "mulss").op_str == "xmm8, xmm7" and
            ins(0x16948, "call").operands[0].imm == ins(0x173d8, "call").operands[0].imm == 0x1ca90 and
            ins(0x1694d, "mov").disp == ins(0x19262, "cmp").disp == 0x3e4 and
            ins(0x1919a, "movss").disp == 0x3c4 and ins(0x173dd, "mov").disp == 0x88 and
            ins(0x1cac3, "movsxd").disp == 0xa8 and ins(0x1cae1, "movsxd").disp == 0xac and
            ins(0x1caca, "imul").operands[2].imm == ins(0x1cae8, "imul").operands[2].imm == 0xc8 and
            ins(0x1cb01, "movsd").disp == ins(0x1cb1d, "movsd").disp == 0x16c and
            ins(0x1caef, "movsd").disp == ins(0x1cda1, "movsd").disp == 0x1b8 and
            ins(0x1cd68, "movsd").disp == 0x1d0 and ins(0x1cd7a, "mulss").disp == 0x14c,
            "invalid Hf1 dynamic integration")
    require(all(ins(at, "mov").disp == 0x140 for at in (0x1a15d, 0x1ae43, 0x17d6a, 0x17d76)) and
            all(ins(at, "mov").operands[1].imm == 5 for at in (0x1a15d, 0x1ae43)) and
            ins(0x17d72, "je").operands[0].imm == 0x17d7c and
            ins(0x17d74, "dec").op_str == "eax" and ins(0x17d89, "test").op_str == "eax, eax" and
            ins(0x17d91, "test").op_str == "cl, cl", "invalid Hf1 support delay")
    for key, at in (("ticks", 0x1c4ecf), ("debrisTime", 0x16caa1), ("glassTime", 0x16ad56),
                    ("debrisForce", 0x16cb36), ("glassForce", 0x16aea4),
                    ("debrisMove", 0x16cb8f), ("glassMove", 0x16af01),
                    ("bodyClamps", 0x63338), ("bodyRun", 0x63382), ("bodyTime", 0x63399),
                    ("bodyShow", 0x691ad), ("bodyRest", 0x6921b),
                    ("bodyMove", 0x66560), ("bodyInputs", 0x665cc), ("bodyCommit", 0x66d75),
                    ("boxMass", 0x65913), ("boxForce", 0x65967), ("boxMotion", 0x659d6),
                    ("wheelContact", 0x66f1d), ("wheelForce", 0x67578), ("wheelStep", 0x67684),
                    ("wheelMotion", 0x6772b), ("wheelReach", 0x677ec)):
        addr, prefix = pace["fragments"][key]
        require(int(addr, 0) == at and len(prefix) == 128 and code.startswith(bytes.fromhex(prefix), at),
                f"invalid Hf1 fragment site {key}")
    for convert, reg, scale in ((0x16caa1, 11, 0x16cab6), (0x16ad56, 4, 0x16ad68),
                                (0x63399, 6, 0x6339e), (0x6921b, 3, 0x69220)):
        i = ins(convert, "cvtsi2ss")
        require(i.size == 5 and i.op_str == f"xmm{reg}, rax" and rip(scale, "mulss") == 0x23234c and
                code[0x23234c:0x232350] == struct.pack("<f", .001), "invalid Hf1 fragment interval")
    require(ins(0x1c4ecf, "lea").disp == 0x2f8 and ins(0x1c4ede, "lea").disp == 0x348 and
            ins(0x1c4ed6, "mov").op_str == ins(0x1c4ee5, "mov").op_str == "edx, r15d" and
            ins(0x1c4ed9, "call").operands[0].imm == 0x16ad20 and
            ins(0x1c4ee8, "call").operands[0].imm == 0x16ca30 and
            ins(0x16ca55, "cmp").op_str == ins(0x16ad35, "cmp").op_str == "edx, 1" and
            ins(0x16cb36, "movsd").disp == 0x30 and ins(0x16cb4e, "mulss").disp == 0x38 and
            ins(0x16cb56, "mov").op_str == "rcx, qword ptr [rdi + rbp]" and
            ins(0x16cb7f, "movsd").disp == 8 and ins(0x16cb8d, "js").operands[0].imm == 0x16cbcb and
            ins(0x16cbae, "addss").op_str == "xmm5, xmm3" and
            ins(0x16cbb2, "addps").op_str == "xmm0, xmm1" and ins(0x16cbb5, "movsd").disp == 0x90 and
            ins(0x16aea4, "movsd").disp == 0x44 and ins(0x16aead, "mulss").disp == 0x40 and
            ins(0x16aefd, "mov").op_str == "rax, qword ptr [rdi + rcx]" and
            ins(0x16af17, "movsd").disp == 0x90 and ins(0x16af2f, "cmp").disp == 0x36 and
            ins(0x16af38, "jne").operands[0].imm == 0x16b001 and
            ins(0x16b013, "addss").op_str == "xmm10, xmm6" and
            ins(0x16b01e, "addss").op_str == "xmm9, xmm8" and
            ins(0x16b023, "addss").op_str == "xmm6, xmm11", "invalid Hf1 glass or debris path")
    require(ins(0x63358, "cmp").op_str == ins(0x691a0, "cmp").op_str == "edx, 0x53" and
            ins(0x63382, "cmp").op_str == ins(0x691ad, "cmp").op_str == "edx, 1" and
            ins(0x63385, "jb").operands[0].imm == 0x633fa and
            ins(0x691b0, "jb").operands[0].imm == 0x69827 and
            ins(0x63387, "movss").disp == 0x254 and ins(0x6919a, "mov").op_str == "r14d, edx" and
            ins(0x69228, "addss").disp == 0x374, "invalid Hf1 physical object interval")
    require(ins(0x665d8, "movaps").op_str == "xmm2, xmm1" and
            ins(0x665e6, "mov").op_str == "r15, r8" and
            [ins(i, "movss").disp for i in [0x66d8b, 0x66d9b, 0x66da6]] == [0x30, 0x34, 0x38] and
            ins(0x6591a, "lea").op_str == "r8, [rsp + 0x48]" and
            ins(0x65928, "divss").disp == ins(0x6759d, "divss").disp == 0x258 and
            ins(0x65976, "mulss").disp == ins(0x67581, "addss").disp == 0x290 and
            ins(0x65989, "addss").disp == ins(0x659de, "movss").disp == 0x268 and
            ins(0x65a00, "call").operands[0].imm == ins(0x6774f, "call").operands[0].imm == 0x66560 and
            ins(0x65a05, "mov").disp == ins(0x67754, "mov").disp == 0x88 and
            ins(0x66f1d, "movss").disp == ins(0x67809, "mov").disp == 0x35c and
            ins(0x66f55, "jbe").operands[0].imm == 0x67578 and
            ins(0x67684, "lea").op_str == "r8, [rbp - 0x50]" and
            ins(0x6772b, "movaps").op_str == "xmm1, xmm14" and
            ins(0x677f1, "movss").disp == -0x50, "invalid Hf1 physical object displacement")
    for key, at in (("blockEntry", 0x69a5a), ("blockCommand", 0x69a89),
                    ("blockReturn", 0x69a94), ("blockVolume", 0x74081),
                    ("blockDelay", 0x72ccd), ("blockAge", 0x72b33), ("blockFade", 0x740db)):
        addr, prefix = pace[key]
        require(int(addr, 0) == at and 24 <= len(prefix) <= 128 and code.startswith(bytes.fromhex(prefix), at),
                f"invalid Hf1 command block {key}")
    require(ins(0x38ab3, "jb").operands[0].imm == 0x69a50 and
            ins(0x69a56, "sub").op_str == "rsp, 0x20" and ins(0x69a5a, "mov").op_str == "edi, edx" and
            ins(0x69a68, "movsxd").disp == 0x30 and
            ins(0x69a7b, "cmp").op_str == "dword ptr [r8 + rcx*8], 6" and
            ins(0x69a8c, "mov").op_str == "edx, edi" and ins(0x69a91, "call").disp == 0x38 and
            ins(0x69a94, "cmp").disp == 0xa0 and ins(0x69a9b, "jne").operands[0].imm == 0x69a60 and
            ins(0x69a9d, "mov").op_str == "rbx, qword ptr [rsp + 0x30]" and
            ins(0x72b33, "mov").disp == ins(0x72b39, "mov").disp == ins(0x729e6, "mov").disp == 0x38 and
            ins(0x72b36, "add").op_str == "edx, r8d" and
            struct.unpack_from("<I", code, 0x7e8b8 + 3 * 4)[0] == 0x72c98 and
            struct.unpack_from("<I", code, 0x7e8b8 + 35 * 4)[0] == 0x74043 and
            ins(0x74081, "cvtsi2ss").op_str == "xmm1, rax" and
            ins(0x74086, "movd").disp == 0xc and ins(0x7408e, "divss").op_str == "xmm1, xmm0" and
            ins(0x740db, "mov").op_str == "eax, dword ptr [rdi + 0xc]" and
            ins(0x740de, "cmp").op_str == "dword ptr [rsi + 0x38], eax" and
            ins(0x740e1, "jae").operands[0].imm == 0x7e86d and
            ins(0x740e7, "jmp").operands[0].imm == 0x7e877 and
            ins(0x72ccd, "cmp").op_str == "edx, r14d" and ins(0x72cd0, "jae").operands[0].imm == 0x7e86d and
            ins(0x72cd6, "jmp").operands[0].imm == 0x7e877, "invalid Hf1 command block or wait path")
    for key, at in (("foot", 0x202793), ("behind", 0x1fed20), ("around", 0x1ff4df),
                    ("velocity", 0x1ffcfc), ("cabin", 0x2004e9), ("pitch", 0x1feb46),
                    ("velocityPitch", 0x1ff9a0), ("oldDir", 0x202846), ("oldPos", 0x202883),
                    ("oldDistance", 0x2028ce), ("oldCabin", 0x200501), ("stability", 0x1fe9b6),
                    ("owner", 0x1fe6d6), ("mode", 0x1fe9cc), ("step", 0x1fe721),
                    ("carSpeed", 0x1fea03), ("walkInput", 0x202775), ("walkTime", 0x2027ad),
                    ("walkOut", 0x2028dc), ("frontIn", 0x1fed0d), ("frontOut", 0x1fee3c),
                    ("aroundIn", 0x1ff4c9), ("aroundOut", 0x1ff56f), ("velocityIn", 0x1ffce7),
                    ("velocityOut", 0x1ffe15), ("cabinOut", 0x20054d), ("pitchOut", 0x1feb77),
                    ("velocityPitchOut", 0x1ff9ca)):
        addr, prefix = pace["following"][key]
        require(int(addr, 0) == at and 24 <= len(prefix) <= 128 and code.startswith(bytes.fromhex(prefix), at),
                f"invalid Hf1 following camera {key}")
    require(ins(0x1fe6d6, "mov").disp == ins(0x202793, "mov").disp == 0x30 and
            ins(0x1fe7ed, "mov").disp == 0x10 and ins(0x1fea03, "mov").disp == 0x18 and
            ins(0x1fe9e0, "mov").disp == 0x20 and ins(0x1fe9cc, "cmp").disp == 0x80 and
            ins(0x1fe721, "movss").op_str == "dword ptr [rsp + 0x38], xmm12" and
            ins(0x2027ad, "movss").op_str == "xmm0, dword ptr [rbp + 0x90]" and
            ins(0x20278d, "jne").operands[0].imm == 0x2028dc and
            ins(0x1fea1b, "movss").disp == ins(0x1ff290, "movss").disp == ins(0x1ff872, "movss").disp == 0x71c and
            ins(0x1fea27, "mulss").disp == 0x24 and ins(0x1fed99, "mulss").disp == 0x20 and
            struct.unpack_from("<7I", code, 0x2023c8) ==
            (0x1fea03, 0x1fea03, 0x1fea03, 0x1ff27c, 0x1ff85a, 0x2001e5, 0x200248),
            "invalid Hf1 camera state, intervals or mode table")
    require(rip(0x202846, "mulss") == rip(0x1fedd4, "movss", 0) == rip(0x1ffdaf, "movss", 0) ==
            rip(0x1ff51f, "movss", 0) == rip(0x202c63, "movss", 0) == 0x2f3530 and
            rip(0x202883, "mulss") == rip(0x1fee1f, "movss", 0) == rip(0x1ffde2, "movss", 0) ==
            rip(0x1ff562, "movss", 0) == rip(0x202c71, "movss", 0) == 0x2f3560 and
            rip(0x2028ce, "mulss") == rip(0x202c93, "movss", 0) == 0x2f3340 and
            rip(0x200501, "movss") == rip(0x200588, "movss", 0) == 0x2f3590 and
            rip(0x1fe9b6, "movss", 0) == rip(0x1fe9d8, "movss", 0) == 0x26c830,
            "invalid Hf1 camera history")
    for at, op, value in ((0x1fea0b, "mulss", 40), (0x1fea2c, "divss", 15), (0x1fea73, "movss", 10),
                          (0x1ff287, "mulss", 40), (0x1ff298, "divss", 15), (0x1ff2d2, "movss", 10),
                          (0x1ff862, "mulss", 40), (0x1ff884, "divss", 15), (0x1ff8c4, "movss", 10),
                          (0x2004f4, "movss", .1), (0x200509, "movss", .9), (0x2027b5, "mulss", 40)):
        require(code[rip(at, op):][:4] == struct.pack("<f", value), f"invalid camera coefficient {at:x}")
    require(ins(0x17b02a, "mov").op_str == "r12d, edx" and ins(0x17b249, "add").op_str == "edx, r12d" and
            ins(0x17b279, "sub").op_str == "edx, eax" and ins(0x17b27f, "mov").disp == 0x260 and
            ins(0x17b285, "mov").disp == ins(0x17b2ea, "mov").disp == 0x264 and
            ins(0x17b2ce, "cmp").op_str == "edx, 3" and ins(0x17b2d1, "je").operands[0].imm == 0x17b487 and
            ins(0x17b487, "lea").disp == 0x580 and ins(0x19851c, "cmp").disp == 0x250 and
            ins(0x19852c, "call").operands[0].imm == 0x1949d0 and
            ins(0x1949f0, "mov").op_str == "rbx, rcx" and ins(0x1949f3, "movsxd").disp == 0x260 and
            ins(0x195489, "lea").disp == ins(0x195df4, "lea").disp == 0x8c and
            ins(0x195490, "mov").size == 7 and ins(0x195dfb, "mov").size == 11 and
            ins(0x19549a, "mov").disp == ins(0x195e0d, "mov").disp == 0x258, "invalid Hf1 fire actions")
    require(ins(0x1c4ec4, "mov").op_str == "edx, r15d" and
            ins(0x1c4eca, "call").operands[0].imm == 0x1c70a0 and
            ins(0x1c7113, "mov").op_str == "r9d, edx" and ins(0x1c728e, "mov").op_str == "eax, r9d" and
            code[rip(0x1c7299, "mulsd"):][:8] == struct.pack("<d", .3), "invalid Hf1 projectile interval")
    require(ins(0x1c719e, "imul").op_str == "rdi, rsi, 0x70" and
            ins(0x1c72ca, "movsd").op_str == "xmm2, qword ptr [rdi + rbx + 0x1c]" and
            ins(0x1c72b9, "movss").op_str == "dword ptr [rbp - 0x70], xmm7" and
            all(ins(i, "call").operands[0].imm == dest for i, dest in (
                (0x1c74d7, 0x1d7630), (0x1d775e, 0x1d5ee0), (0x1d63f0, 0x1d5420),
                (0x1d64bd, 0x1d5420), (0x1c7dfc, 0x1e5d70))) and
            ins(0x1d63e9, "lea").disp == 0x34 and ins(0x1d645a, "mov").disp == 0x58 and
            ins(0x1d64ad, "add").op_str == "rdx, 0x34" and ins(0x1d54ec, "movss").disp == 0x40 and
            ins(0x1d54ca, "mov").disp == 0x48 and ins(0x1d565a, "movss").disp == 0x50 and
            ins(0x1e5d7b, "movss").op_str == "dword ptr [rax + 0x20], xmm3" and
            ins(0x1e6289, "mulss").op_str == "xmm2, xmm0" and
            ins(0x1e6295, "comiss").op_str == "xmm2, dword ptr [rsp + 0x138]" and
            rip(0x1e627d, "mulss") == 0x232508, "invalid Hf1 shot collision tests")
    require(ins(0x19e3bf, "mov").disp == 0x98 and ins(0x19e3ea, "cmp").disp == 0xa0 and
            ins(0x19e46a, "movsd").disp == 0x68 and ins(0x19e4c6, "movsd").disp == 0x74 and
            ins(0x19e528, "movss").disp == 0x80 and ins(0x19e501, "movss").disp == 0x8c and
            ins(0x19e54c, "mov").disp == 0x90 and ins(0x19e5f9, "add").op_str == "rbx, 0x98" and
            ins(0x19e607, "jb").operands[0].imm == 0x19e453 and
            ins(0x19e458, "lea").op_str == "r8, [rsp + 0x20]" and
            ins(0x19e465, "lea").op_str == "rdx, [rsp + 0x30]" and
            code[rip(0x19e4b1, "mulss"):][:4] == struct.pack("<f", .93) and
            code[rip(0x19e422, "movss"):][:4] == struct.pack("<f", 20) and
            ins(0x1d60e0, "movss").disp == 0x20 and ins(0x1d61d5, "movss").disp == 0x2c and
            ins(0x1d6278, "call").operands[0].imm == 0x19eef0, "invalid Hf1 scatter dynamics")
    require(ins(0x5e5ad, "mov").op_str == "r12d, edx" and
            ins(0x5f11d, "mov").op_str == "edx, r12d" and
            ins(0x5f669, "cvtsi2ss").op_str == "xmm9, r12" and
            ins(0x5e69b, "cvtsi2ss").op_str == ins(0x5edd6, "cvtsi2ss").op_str == "xmm0, r12" and
            rip(0x5e6aa, "mulss") == 0x23234c and
            code[rip(0x5e6b5, "mulss"):][:4] == struct.pack("<f", 8.9) and
            ins(0x5e6c1, "movss").disp == 0x94 and ins(0x5e6cd, "call").operands[0].imm == 0x1d2730 and
            ins(0x5ff61, "mulss").op_str == "xmm11, xmm15" and
            ins(0x61d2c, "mulss").op_str == "xmm0, xmm9" and ins(0x61d3b, "mulss").op_str == "xmm15, xmm9" and
            ins(0x61d59, "movss").op_str == "xmm0, dword ptr [rbp - 0x78]" and
            ins(0x61d33, "mov").disp == 0x274 and ins(0x61d73, "test").op_str == "eax, eax" and
            ins(0x61f0d, "mov").disp == 0x50 and ins(0x61f11, "lea").disp == 0x1c,
            "invalid Hf1 pedestrian time and motion")
    require(rip(0xba75, "call", 0) == rip(0xac7ae, "call", 0) == 0x22e930 and
            ins(0xba7c, "idiv").op_str == "ebx" and ins(0xac7c7, "imul").operands[2].imm == 800 and
            ins(0xac7d6, "cmp").op_str == "dword ptr [rdi + rsi + 0x58], eax" and
            ins(0xac7da, "jge").operands[0].imm == 0xac807,
            "invalid Hf1 random generator or chase clock")
    for at, limit, op, rhs, jump in (
            (0x5f4a3, 100, "test", "eax", "jne"), (0x5f54e, 100, "test", "eax", "jne"),
            (0x1240d4, 16, "cmp", "6", "jne"), (0x126113, 300, "cmp", "0x6f", "jne"),
            (0x126881, 0, "cmp", "dword ptr [rsi + 0x1c]", "jae"), (0x1272ed, 0, "cmp", "ebx", "jae"),
            (0x130ccc, 10000, "cmp", "dword ptr [r13 + 0x28]", "jae"),
            (0x130dbb, 16000, "cmp", "dword ptr [r13 + 0x2c]", "jne")):
        if limit:
            require(ins(at - 5, "mov").operands[1].imm == limit, "invalid Hf1 AI random bound")
        cond = ins(at + 5, op)
        require(ins(at, "call").operands[0].imm == 0xba60 and cond.op_str == "eax, " + rhs and
                ins(at + 5 + cond.size, jump), "invalid Hf1 repeated decision")
    require(ins(0x12687e, "mov").op_str == "ecx, dword ptr [rsi + 0x14]" and
            ins(0x1272eb, "mov").op_str == "ecx, dword ptr [rcx]", "invalid Hf1 AI delay")
    require(ins(0x72b0b, "mov").op_str == "r8d, edx" and ins(0x72b59, "mov").disp == 0x7e8b8 and
            struct.unpack_from("<I", code, 0x7e8b8 + 4*(209-1))[0] == 0x79639 and
            ins(0x7965a, "mov").disp == 0x70 and ins(0x7965e, "movss").op_str == "dword ptr [rax + rcx*4], xmm0",
            "invalid Hf1 GETTICKTIME")
    require(ins(0x197987, "movss").op_str == "xmm3, dword ptr [rdi + 0x504]" and
            ins(0x197a0c, "movsd").disp == 0x4f8 and ins(0x197a14, "mov").disp == 0x500 and
            ins(0x18d65c, "mulss").op_str == "xmm8, xmm12" and
            ins(0x18d672, "mulss").op_str == "xmm9, xmm12" and
            ins(0x18d67a, "mulss").op_str == "xmm7, xmm12" and
            ins(0x18d802, "mov").op_str == ins(0x18dc66, "mov").op_str == "r15, rax" and
            ins(0x18da0b, "movss").op_str == "xmm3, dword ptr [rsp + 0x74]" and
            ins(0x18dcab, "subss").op_str == "xmm2, xmm3" and
            code[rip(0x18dcb5, "comiss"):][:4] == struct.pack("<f", .4) and
            code[rip(0x18dcda, "movss"):][:4] == struct.pack("<f", 3) and
            code[rip(0x18def9, "mulsd"):][:8] == struct.pack("<d", 9.81) and
            ins(0x18df09, "movaps").op_str == "xmm1, xmm8" and ins(0x18df23, "movaps").op_str == "xmm0, xmm7" and
            ins(0x18e374, "test").op_str == "r15, r15" and ins(0x1e4b78, "movsd").disp == 0x50 and
            ins(0x1e5268, "mov").disp == 0x88, "invalid Hf1 support or displacement")
    require(ins(0x1c4ab4, "test").op_str == "r15d, r15d" and
            ins(0x1c4ab7, "je").operands[0].imm == 0x1c4ac5 and
            ins(0x1c4ac5, "mulss").op_str == "xmm1, xmm3" and ins(0x1c4ac9, "movss").disp == 0x3f80 and
            ins(0x1c4d04, "mov").op_str == "edx, r15d" and ins(0x1c4d07, "call").operands[0].imm == 0x1fe680 and
            ins(0x1fe6a7, "cmovbe").op_str == "r8d, edx" and
            ins(0x1fe708, "mov").op_str == ins(0x1fe8df, "mov").op_str == "eax, r8d" and
            rip(0x1c4aac, "movss") == rip(0x1fe714, "divss") == 0x22ef4c and
            code[0x22ef4c:0x22ef50] == struct.pack("<f", 1000), "invalid Hf1 player or camera interval")
    require(ins(0x1977d7, "mov").op_str == ins(0x19f184, "mov").op_str == "esi, edx"
            and ins(0x1a177a, "mov").op_str == "ebx, edx" and ins(0x1a1d47, "mov").op_str == "eax, ebx"
            and rip(0x1979cb, "mulss") == rip(0x197a28, "mulss") == 0x23b2ec
            and code[0x23b2ec:0x23b2f0] == struct.pack("<f", .004)
            and rip(0x197afd, "mulss") == rip(0x1a1d51, "mulss") == rip(0x19f6e8, "movss") == 0x23234c
            and code[rip(0x19f281, "mulsd"):][:8] == struct.pack("<d", .003), "invalid Hf1 player time base")
    require(all(ins(at, "call").operands[0].imm == 0x1ad740 for at in (0x14fb83, 0x1cb4b9))
            and ins(0x1ad742, "cmp").op_str == "dword ptr [rcx + 0x158], 4"
            and ins(0x1ad755, "mov").disp == 0x1a0 and ins(0x1ad783, "mov").disp == 0xac
            and ins(0x1ad791, "lea").disp == 0xa0 and ins(0x1ad7b6, "lea").op_str == "rcx, [rdx + rdx*2]"
            and ins(0x1ad7ba, "cmp").op_str == "dword ptr [rdi + rcx*4], r10d"
            and ins(0x1ad7f8, "mulss").op_str == "xmm0, dword ptr [rcx + rdx*4 + 8]"
            and ins(0x1ad802, "add").op_str == "eax, dword ptr [rcx + rdx*4 + 4]"
            and ins(0x1ad75f, "cmp").disp == 0x1ad and ins(0x1ad773, "mov").disp == 0xa8
            and ins(0x1ad806, "mov").disp == 0x1a4 and ins(0x1ad813, "movss").disp == 0x1a8
            and ins(0x1ad82b, "mov").op_str == "dword ptr [rsi], eax", "invalid Hf1 recorder interval")
    for key, at in (("tick", 0x1ae080), ("table", 0x1ad783), ("slope", 0x1ad7f0), ("keys", 0x1ad7b0),
                    ("eye", 0x1ae28d), ("target", 0x1ae4c0), ("eyePoint", 0x1ae2b5), ("eyeOut", 0x1ae3b2),
                    ("atPoint", 0x1ae4e9), ("atOut", 0x1ae5bc), ("direction", 0x1ae5db),
                    ("human", 0x190295), ("blend", 0x19037d),
                    ("track", 0x1904df), ("actor", 0xa8f0), ("vehicle", 0x2953a), ("speed", 0x29587),
                    ("prop", 0x1dcf5), ("humanStart", 0x19023e), ("actorStart", 0xa8a0),
                    ("vehicleStart", 0x294bd), ("propStart", 0x1dc8d)):
        addr, prefix = pace["record"][key]
        require(int(addr, 0) == at and 24 <= len(prefix) <= 128 and code.startswith(bytes.fromhex(prefix), at),
                f"invalid Hf1 recorded motion {key}")
    require(ins(0x1ae249, "lea").op_str == "rbx, [rsp + 0x30]"
            and ins(0x1ae473, "lea").op_str == "rbp, [rsp + 0x70]"
            and all(ins(at, "call").operands[0].imm == 0x1a9820 for at in (0x1ae2b0, 0x1ae4e4))
            and ins(0x1ae301, "mulss").op_str == "xmm1, dword ptr [rbp + 0xc]"
            and ins(0x1ae309, "mulss").op_str == "xmm2, dword ptr [r13 + 0x18]"
            and ins(0x1ae31f, "mulss").disp == ins(0x1ae53f, "mulss").disp == 0x24
            and ins(0x1ae54d, "mulss").op_str == "xmm2, dword ptr [r15 + 0xc]"
            and ins(0x1ae343, "movss").disp == 0x3c and ins(0x1ae58f, "movss").disp == 0x7c
            and ins(0x1ae3be, "movss").disp == 0x64 and ins(0x1ae5c5, "movss").disp == 0x84
            and rip(0x1ae5ef, "mov") == 0x26bf00 and ins(0x1ae5f6, "subps").op_str == "xmm6, xmm0"
            and ins(0x1ae61c, "movss").disp == 0x28 and ins(0x1ae626, "movsd").disp == 0x20,
            "invalid Hf1 camera curve layouts")
    require(all(ins(at, "call").operands[0].imm == 0x1ae080 for at in (0x14fded, 0x1cb4d7))
            and ins(0x1ae12f, "mov").disp == 0x1a0 and ins(0x1abb31, "cmp").disp == 0x1a4
            and ins(0x1abba1, "call").op_str == "qword ptr [rax + 0x10]"
            and all(rip(at, "mov") == 0x26bd84 for at in (0x19021e, 0xa883, 0x2949f, 0x1dc81))
            and ins(0x1901f6, "mov").op_str == "rcx, qword ptr [rax + 8]"
            and ins(0xa8b6, "mov").op_str == "r14, qword ptr [r14 + 8]"
            and ins(0x294c0, "ja").operands[0].imm == 0x29502
            and ins(0x1dc90, "ja").operands[0].imm == 0x1dcd5
            and ins(0x29502, "mov").op_str == ins(0x1dcd5, "mov").op_str == "rdx, qword ptr [rdx + 8]"
            and ins(0x294a5, "mov").op_str == "r9d, edx" and rip(0x29597, "mulss") == 0x23234c
            and ins(0x190452, "add").op_str == "r10d, r14d" and ins(0x1904cf, "movd").op_str == "xmm2, edx"
            and rip(0x190385, "mulss") == 0x23b2ec, "invalid Hf1 playback clocks or key boundaries")
    for key, at in (("driver", 0x1a083f), ("pedals", 0x1a0855), ("throttle", 0xd5220),
                    ("brake", 0xd4a10), ("driveStart", 0xe99c2), ("driveEnd", 0xead03),
                    ("beforeDrive", 0xeacf1), ("forward", 0xe9ddf), ("reverse", 0xe9e78),
                    ("driveSpeed", 0xe9a4e), ("clutch", 0xe4fde), ("driveTime", 0xe9862),
                    ("brakeReverse", 0xd4b18), ("gearInput", 0xd52da), ("turnRate", 0xe507a),
                    ("setSteer", 0xd5ab7), ("steer", 0xdee70), ("steerMode", 0xdee87),
                    ("steerLimit", 0xdeeac), ("steerMax", 0xdeee0), ("steerBack", 0xdef3b),
                    ("steerApply", 0xdef95), ("steerCall", 0xeb686), ("steerNormal", 0xeb66d),
                    ("wakeThrottle", 0xea73d), ("wakeSet", 0xea84f),
                    ("driveWake", 0xe9829)):
        addr, prefix = pace["drive"][key]
        require(int(addr, 0) == at and 24 <= len(prefix) <= 128 and code.startswith(bytes.fromhex(prefix), at),
                f"invalid Hf1 automatic drive {key}")
    require(ins(0x1a0842, "movaps").op_str == "xmm1, xmm14" and
            ins(0x1a0849, "call").operands[0].imm == 0xd5220 and
            ins(0x1a084e, "movaps").op_str == "xmm1, xmm13" and
            ins(0x1a0855, "call").operands[0].imm == 0xd4a10 and
            ins(0xd52da, "cmp").disp == 0x5b4 and ins(0xd52ed, "cmp").disp == 0x644 and
            ins(0xd4b2c, "movss").disp == 0x474 and ins(0xd4af6, "movss").disp == 0x6a0 and
            ins(0xe9829, "and").operands[1].imm & 0xff == 0xfd and ins(0xe982c, "mov").disp == 0x1d0 and
            rip(0xe97d1, "movss") == 0x23250c and rip(0xe97e4, "movss") == 0x2321ac and
            rip(0xe9883, "movss") == 0x233584 and rip(0xe98ac, "movdqa") == 0x2321e0 and
            ins(0xe99c2, "movss").op_str == "xmm4, dword ptr [rbx + 0x474]" and
            ins(0xe9a4e, "movss").disp == 0x684 and ins(0xe9a59, "movsxd").disp == 0x644 and
            ins(0xe9a8b, "andps").op_str == "xmm0, xmm2" and ins(0xe9b32, "cmp").disp == 0x33c and
            ins(0xe9c5c, "movss").disp == 0x574 and ins(0xe4fde, "movss").disp == 0x6b8 and
            ins(0xe4fe6, "mulss").disp == 0x48 and ins(0xe507a, "movss").disp == 0x4ec and
            ins(0xe4d7a, "addss").disp == 0x69c and ins(0xe9ded, "addss").disp == 0x56c and
            ins(0xea73d, "movss").disp == 0x28 and ins(0xea742, "movss").disp == 0x474 and
            ins(0xea74d, "ja").operands[0].imm == 0xea84f and
            ins(0xea84f, "or").op_str == "r9d, 1" and ins(0xea853, "mov").disp == 0x1d0 and
            rip(0xe9df5, "comiss") == rip(0xe9e8a, "comiss") == 0x237e40 and
            struct.unpack_from("<f", code, 0x237e40)[0] == struct.unpack("<f", struct.pack("<f", .002))[0] and
            ins(0xeacf7, "movaps").op_str == "xmm1, xmm11" and ins(0xeacfe, "call").operands[0].imm == 0xe4ac0 and
            ins(0xead03, "cmp").op_str == "byte ptr [rbx + 0x6d8], r12b",
            "invalid Hf1 drive interval, clutch or input mapping")
    require(ins(0x1a0866, "call").operands[0].imm == 0xd5a50 and
            ins(0xd5ab7, "mulss").disp == ins(0xdeef4, "movss").disp == 0x6f8 and
            ins(0xd5ac1, "movss").disp == ins(0xdeeac, "movss").disp == 0x70c and
            ins(0xdee87, "cmp").disp == 0x580 and ins(0xdee91, "movss").disp == 0x684 and
            ins(0xdee9c, "divss").disp == 0x458 and ins(0xdeeb8, "movss").disp == 0x6f0 and
            ins(0xdeee0, "movss").disp == 0x6f4 and ins(0xdef43, "movss").disp == 0x700 and
            ins(0xdef3b, "movss").disp == 0x708 and ins(0xdefa3, "movss").disp == 0x710 and
            ins(0xeb66d, "mov").disp == 0xc0 and ins(0xeb67d, "jne").operands[0].imm == 0xeb690 and
            ins(0xeb67f, "movaps").op_str == "xmm1, xmm11" and
            ins(0xeb686, "call").operands[0].imm == ins(0xe987e, "call").operands[0].imm == 0xdee70,
            "invalid Hf1 normal steering actuator")
    for key, at in (("manualBrake", 0xd4a4d), ("autoBrake", 0xd4abb), ("reverseBrake", 0xd531d),
                    ("forceOnce", 0xe4d2e), ("forceRepeat", 0xe4cf5), ("brakeInput", 0xe6714),
                    ("velocitySum", 0xe7645), ("turnSum", 0xe7a04), ("zeroTravel", 0xe7a60),
                    ("displacement", 0xe7a2a), ("turnDelta", 0xe7b1f), ("carHold", 0xe7932),
                    ("clutchCheck", 0xea62f), ("clutchSelect", 0xea63d), ("clutchGate", 0xea85a),
                    ("clutchIdle", 0xea8ab), ("clutchRelease", 0xeaa0c),
                    ("brakeLimit", 0xe6820), ("parkingInput", 0xe65cb), ("parkingForce", 0xe6679),
                    ("brakeRestore", 0xe72c2),
                    ("parkingBrake", 0xd5084), ("previousSolve", 0xe4f3e)):
        addr, prefix = pace["pedals"][key]
        require(int(addr, 0) == at and 24 <= len(prefix) <= 128 and code.startswith(bytes.fromhex(prefix), at),
                f"invalid Hf1 pedal timing {key}")
    require(ins(0xe9efa, "je").operands[0].imm == 0xea436 and
            ins(0xea45e, "movss").op_str == "xmm5, dword ptr [rbx + 0x630]" and
            ins(0xea62f, "comiss").op_str == "xmm15, xmm6" and ins(0xea63b, "jb").operands[0].imm == 0xea686 and
            ins(0xea63d, "movss").op_str == "xmm0, dword ptr [rbx + 0x6c4]" and
            ins(0xea645, "comiss").op_str == "xmm0, xmm10" and ins(0xea654, "or").disp == 0x1d0 and
            ins(0xea705, "and").operands[1].imm == 0x10000001 and ins(0xea737, "je").operands[0].imm == 0xea85a and
            ins(0xea86a, "mov").disp == 0x6d0 and ins(0xea871, "test").operands[1].imm == 0x20 and
            ins(0xea8ab, "movss").disp == 0x6d4 and ins(0xea8c5, "movss").disp == 0x28 and
            ins(0xea8d3, "jb").operands[0].imm == 0xeaa0c and ins(0xeaa0c, "comiss").op_str == "xmm2, xmm8" and
            ins(0xeaa12, "test").operands[1].imm == 3 and ins(0xeaa18, "mov").disp == 0x6cc and
            ins(0xeaa1e, "mov").disp == 0x6c4, "invalid Hf1 drive clutch release")
    require(ins(0xe7645, "lea").op_str == "rsi, [rdi + 0x21ec]" and
            ins(0xe7932, "mov").op_str == "dword ptr [rsi], 0" and ins(0xe7938, "mov").disp == 0x21f0 and
            ins(0xe79cc, "movss").op_str == ins(0xe7ab1, "movss").op_str == "xmm4, dword ptr [rsp + 0x78]" and
            ins(0xe7a19, "movss").disp == 0x4f4 and ins(0xe7a21, "movss").disp == 0x4f8 and
            ins(0xe7a2a, "mulss").op_str == "xmm3, dword ptr [rsi]" and ins(0xe7a2e, "movsd").disp == 0x21f0 and
            ins(0xe7a3c, "movss").disp == 0x18 and ins(0xe7a48, "movaps").disp == 0x70 and
            ins(0xe7a64, "cmp").operands[1].imm == 0x322bcc77 and ins(0xe7a6e, "jmp").operands[0].imm == 0xe7abb and
            ins(0xe7aca, "mulss").op_str == "xmm6, xmm4" and ins(0xe7b1f, "mulss").op_str == "xmm7, xmm4" and
            ins(0xe7b2b, "mulss").op_str == "xmm8, xmm4", "invalid Hf1 vehicle integration endpoints")
    require(ins(0xe4cf5, "call").operands[0].imm == ins(0xe4d2e, "call").operands[0].imm == 0xe5200 and
            ins(0xe6714, "movss").disp == ins(0xe72c2, "movss").disp == 0x6a0 and
            ins(0xe6827, "mulss").op_str == "xmm9, dword ptr [rbx + 0x124]" and
            ins(0xe65cb, "movss").disp == ins(0xe6679, "movss").disp == 0x504,
            "invalid Hf1 braking force interval")
    require(ins(0xe4f3e, "movss").op_str == "dword ptr [rbx + 0x5b0], xmm13" and
            all(ins(at, "movss").op_str == "xmm0, dword ptr [rcx + 0x5b0]" and
                ins(at+8, "addss").op_str == "xmm0, dword ptr [rcx + 0x49c]" and
                ins(at+16, "movss").op_str == "xmm2, dword ptr [rcx + 0x498]" and
                ins(at+27, "movss").op_str == "dword ptr [rcx + 0x49c], xmm0"
                for at in (0xd4a4d, 0xd4abb, 0xd531d)) and
            ins(0xd4a3f, "cmp").disp == ins(0xd4aad, "cmp").disp == ins(0xd5314, "cmp").disp == 0x582 and
            ins(0xd5084, "movss").op_str == "xmm0, dword ptr [rcx + 0x488]" and
            ins(0xd508c, "addss").disp == 0x5b0 and ins(0xd5094, "movss").disp == 0x484 and
            ins(0xd50ba, "mulss").disp == 0x480 and ins(0xd50c2, "movss").disp == 0x504 and
            ins(0xd50d7, "mov").disp == 0x488, "invalid Hf1 service brake or handbrake ramp")
    for key, at in (("wheelTest", 0xe2e10), ("wheelLaunch", 0xe9243), ("wheelRolling", 0xe9523),
                    ("wheelRate", 0xe3c6f), ("wheelPoint", 0xe3853), ("wheelSurface", 0xe4276),
                    ("wheelIndex", 0xe3bd0),
                    ("wheelTime", 0xe2e98), ("wheelLoad", 0xe3c59), ("wheelSpring", 0xe4204),
                    ("wheelTable", 0xe4d60), ("travelSum", 0xe7abb), ("patchHeight", 0xe3476),
                    ("profileCheck", 0xe38d5), ("profileChange", 0xe394b),
                    ("profileMaterial", 0xe3a37), ("profileOffset", 0xe3429),
                    ("ownRestart", 0xeb35a), ("matRestart", 0xeb49c),
                    ("seedX", 0xeb361), ("seedY", 0xeb3af), ("seedZ", 0xeb3f5),
                    ("surfaceX", 0xeb4bc), ("surfaceY", 0xeb520), ("surfaceZ", 0xeb57e)):
        addr, prefix = pace["road"][key]
        require(int(addr, 0) == at and 24 <= len(prefix) <= 128 and code.startswith(bytes.fromhex(prefix), at),
                f"invalid Hf1 wheel contact {key}")
    require(0xe2e10 in starts and ins(0xe9257, "call").operands[0].imm ==
            ins(0xe953b, "call").operands[0].imm == 0xe2e10 and
            ins(0xe2e98, "movss").op_str == "dword ptr [rbp + 0x10], xmm2" and
            ins(0xe9247, "mov").op_str == ins(0xe952b, "mov").op_str == "byte ptr [rsp + 0x20], 1" and
            ins(0xe2eb0, "mov").disp == 0x5ac and ins(0xe2ee3, "mov").disp == 0xe70 and
            ins(0xe2f09, "test").operands[1].imm == 0x40000000 and
            ins(0xe2f90, "mov").disp == ins(0xe425d, "mov").disp == 0x12c and
            ins(0xe3476, "movss").disp == 0x1d8 and ins(0xe348a, "addss").disp == 0x11c and
            ins(0xe3494, "addss").disp == 0x118 and
            ins(0xe38d5, "cmp").disp == ins(0xe3a37, "mov").disp == 0xc0 and
            ins(0xe38dc, "je").operands[0].imm == 0xe3968 and
            ins(0xe394b, "movss").disp == 0x1d4 and ins(0xe3953, "addss").disp == 0x1d0 and
            rip(0xe3429, "movss") == 0x2321ac and ins(0xe395b, "addss").op_str == "xmm0, xmm13" and
            ins(0xe3960, "movss").disp == ins(0xe4d72, "movss").disp == 0x1e0 and
            ins(0xe7aee, "movss").disp == ins(0xe4d7a, "addss").disp == 0x69c,
            "invalid Hf1 wheel solve, travel or radius")
    require(ins(0xe3bd7, "dec").op_str == "r14d" and
            ins(0xe3bdd, "mov").op_str == "rdi, qword ptr [rax + rcx*8]" and
            ins(0xe3c66, "comiss").op_str == "xmm10, xmm8" and ins(0xe3c74, "jb").operands[0].imm == 0xe41ef and
            ins(0xe3853, "movsd").disp == ins(0xe3193, "movsd").disp == 0x34 and
            ins(0xe37e7, "mov").disp == ins(0xe4276, "mov").disp == 0x130 and
            ins(0xe4282, "test").operands[1].imm == 0x10000, "invalid Hf1 static contact or wheel ordinal")
    require(ins(0xe3bfc, "lea").disp == 0x28 and ins(0xe383f, "movsd").disp == 0x4c and
            ins(0xe3205, "mulss").disp == 0xe90 and ins(0xe4294, "movss").disp == 0x4f8 and
            ins(0xe42b7, "subss").disp == 0x46c and ins(0xe42d9, "movss").disp == 0x21ec and
            ins(0xe3c59, "movss").disp == 0xa0 and ins(0xe3c6f, "divss").disp == 0x10 and
            ins(0xe4204, "movss").disp == 0x98 and ins(0xe4211, "mulss").disp == 0x94 and
            ins(0xe4227, "mulss").disp == 0xa4 and ins(0xe4240, "mulss").disp == 0xa8 and
            ins(0xe424c, "movss").disp == 0x9c, "invalid Hf1 hub velocity or spring")
    require(ins(0xeb2b7, "dec").op_str == "r14d" and
            ins(0xeb2bd, "mov").op_str == "rbp, qword ptr [rax + rcx*8]" and
            ins(0xeb35a, "mov").op_str == ins(0xeb49c, "mov").op_str == "dword ptr [rbp + 0x1e0], r12d" and
            ins(0xeb495, "movsxd").op_str == "rax, dword ptr [rbp + 0xc0]" and
            all(rip(at, "call", 0) == 0x22e930 for at in (0xeb361, 0xeb3af, 0xeb3f5, 0xeb4bc, 0xeb520, 0xeb57e)),
            "invalid Hf1 road profile reset or random source")
    require(ins(0xeb115, "xorps").op_str == "xmm9, xmm9" and ins(0xeb2b0, "mov").disp == 0xe70
            and ins(0xeb2d1, "movss").op_str == "xmm0, dword ptr [rsi + 0x30]"
            and ins(0xeb2d6, "ucomiss").op_str == "xmm0, xmm9"
            and ins(0xeb2dc, "je").operands[0].imm == 0xeb620
            and ins(0xeb2e2, "movss").disp == 0x1d0 and ins(0xeb2ef, "movss").disp == 0x1e0,
            "invalid Hf1 wheel surface switch")
    require(ins(0xe7ac3, "lea").op_str == "r14, [rdi + 0x3d8]" and
            ins(0xe7a3c, "movss").op_str == "dword ptr [rbp + 0x18], xmm3" and
            ins(0xe7a48, "movaps").op_str == "xmmword ptr [rbp + 0x70], xmm2" and
            ins(0xe82cb, "lea").op_str == "rdx, [rbp + 0xe0]" and
            ins(0xe82d2, "mov").op_str == "rcx, r14" and
            ins(0xe8c6e, "lea").op_str == "rcx, [rdi + 0x3d8]" and
            ins(0xe8c75, "lea").op_str == "rdx, [rbp + 0xa0]" and
            ins(0xe82e7, "mov").op_str == "rdx, qword ptr [rdi + 0x418]" and
            ins(0xe8cb5, "test").op_str == "r15b, r15b" and ins(0xe830e, "mov").disp == 0xbc and
            all(ins(i, "movsd").disp == 0x468 for i in (0xe7ddb, 0xe8735)) and
            all(ins(i, "call").operands[0].imm == 0x227213 for i in (0xe82d5, 0xe8c7c)) and
            ins(0xe4c3c, "movsd").disp == 0x78 and ins(0xe4c62, "mov").disp == 0x80 and
            ins(0xe4d94, "lea").op_str == "rdx, [rbx + 0xe78]" and ins(0xe4db2, "movss").disp == 0xe90 and
            ins(0xe4e41, "call").operands[0].imm == 0x2271f5 and ins(0xe4e46, "comiss").op_str == "xmm0, xmm9" and
            ins(0xe4e81, "movss").disp == 0x420 and ins(0xe4edc, "mov").disp == 0x424,
            "invalid Hf1 chassis centre, direction or displacement")
    require(ins(0xe9765, "mov").op_str == "rbx, rcx" and
            ins(0xe9899, "movss").op_str == "xmm1, dword ptr [rbx + 0xe64]" and
            ins(0xe9911, "mulss").disp == 0x570 and ins(0xe9919, "mulss").op_str == "xmm0, xmm11" and
            ins(0xe9922, "comiss").op_str == "xmm5, xmm1" and ins(0xe9925, "movss").disp == 0xe64 and
            ins(0x3027e, "lea").op_str == "r15, [rdi + 0x98]" and
            ins(0x313f7, "movss").op_str == "xmm1, dword ptr [rdi + 0xefc]" and
            ins(0x31408, "sub").op_str == "eax, ecx" and ins(0x3140a, "imul").op_str == "eax, r12d" and
            rip(0x31416, "mulss") == 0x2329c8 and code[0x2329c8:0x2329cc] == struct.pack("<f", .0005) and
            ins(0x31422, "mov").op_str == "rcx, r15" and ins(0x31425, "call").operands[0].imm == 0xd4fa0 and
            ins(0xd4fae, "movss").disp == 0xe64, "invalid Hf1 vehicle tank consumption")
    for at, reg, cvt in ((0x18d608, "xmm12", 0x18d5ff), (0xe9862, "xmm11", 0xe985d),
                         (0xeaf36, "xmm11", 0xeaf2e)):
        i = ins(at, "mulss")
        require(i.size == 9 and i.reg_name(i.operands[0].reg) == reg and rip(at, "mulss") == 0x23234c and
                ins(cvt, "cvtsi2ss").op_str == reg + ", rax", "invalid Hf1 seconds conversion")
    require(code[0x23234c:0x232350] == struct.pack("<f", .001) and
            code[0x232508:0x23250c] == struct.pack("<f", .01) and
            ins(0x18dcf5, "lea").op_str == "r12, [rsi + 0x4d0]" and
            ins(0x18df52, "mov").op_str == "eax, dword ptr [r12]" and
            ins(0x18df0d, "movss").disp == 0x4e0 and ins(0x18df63, "dec").op_str == "eax" and
            ins(0x18df89, "jne").operands[0].imm == 0x18dff4 and
            ins(0x18e386, "comiss").op_str == "xmm7, xmm14" and
            ins(0x18e38a, "jbe").operands[0].imm == 0x18e3d2 and
            ins(0x18df84, "test").operands[1].imm & 0xffffffff == 0xfffffffd and
            ins(0x18d5f5, "mov").op_str == "eax, edx" and
            all(ins(a, "cmovne").op_str == "r15d, edx" for a in (0xe9756, 0xeaed4)) and
            ins(0xe9875, "jne").operands[0].imm == 0xe9883 and
            all(ins(a, "call").operands[0].imm == b for a, b in (
                (0x20b74, 0xe9730), (0x312e8, 0xeaea0), (0x196efa, 0x1e4a40), (0x197102, 0x1e5280))) and
            ins(0x1e4a5c, "movsd").op_str.endswith("[rdx + 0xc]") and
            ins(0x1e529d, "movsd").op_str.endswith("[r8 + 0xc]") and
            ins(0x1e4aee, "movsd").op_str.endswith("[rdx + 0x30]") and
            ins(0x1e533c, "movsd").op_str.endswith("[r8 + 0x30]"), "invalid Hf1 motion ABI")
    skin = (0x1e4dc1, 0x1e4f4f, 0x1e50c3, 0x1e55db, 0x1e5769, 0x1e58dc)
    require(len(pace["contact"]) == len(skin), "invalid Hf1 contact count")
    for (addr, prefix), at in zip(pace["contact"], skin):
        require(int(addr, 0) == at and len(prefix) == 32 and code.startswith(bytes.fromhex(prefix), at) and
                ins(at, "movss").size == 8 and ins(at, "movss").op_str.startswith("xmm1, ") and
                rip(at, "movss") == 0x232508, "invalid Hf1 contact site")
    for key, at in (("afterTimer", 0x1cb180), ("afterFind", 0x73135), ("hidden", 0x1cb63a),
                    ("afterRender", 0x1cb633), ("progressArt", 0x1f21e0),
                    ("grant", 0x1d2c30), ("grantCall", 0x1d313a),
                    ("faceVector", 0x1d45b2), ("faceStep", 0x1d47d0),
                    ("presentSkip", 0x1cb643), ("controlsCall", 0x1cb1cd), ("unlocked", 0x19f3db),
                    ("walk", 0x1a1700), ("drive", 0x1a0510), ("passenger", 0x19f940),
                    ("blockTick", 0x6230), ("blockRange", 0x4400), ("inner", 0x6570),
                    ("initBlocks", 0x1bb419), ("loopBlocks", 0x1cb4ef),
                    ("scriptBlocks", 0x7ca77), ("initRender", 0x1b912a),
                    ("lightCall", 0x14c56a), ("lightSeek", 0x14c843),
                    ("skidLoop", 0xc7b0b), ("skidMark", 0xdb000), ("skidGrow", 0xc01d0),
                    ("entityDecode", 0x10ade0), ("sequence", 0x1abf60), ("sequenceCall", 0x73ec8),
                    ("changeCreate", 0x1be6bf),
                    ("binOpen", 0x148bf0), ("binCall", 0x148912), ("binSlot", 0x145400),
                    ("binCollect", 0x14f340), ("binOmni", 0x1492ea), ("binHeader", 0x14947a),
                    ("templateInsert", 0x4c32), ("templateCreate", 0x1cab20), ("templateCopy", 0x1cade0),
                    ("gameNew", 0x228620), ("gameMalloc", 0x2298ee), ("gameFree", 0x2298e8),
                    ("init", 0x1bb342), ("wait", 0x1b5c23), ("garage", 0x218cb6), ("clear", 0x1bb6df)):
        addr, prefix = startup[key]
        require(int(addr, 0) == at and 12 <= len(bytes.fromhex(prefix)) <= 24 and
                code.startswith(bytes.fromhex(prefix), at), f"Hf1 startup {key}")
    # Only the leaf loop at this one call is eligible for a one-cell
    # view. Verify all branches and stores through its final return.
    require(ins(0x1d313a, "call").operands[0].imm == 0x1d2c30 and
            ins(0x1d3133, "mov").disp == ins(0x1d2f92, "mov").disp == 0x328 and
            ins(0x1d48e2, "mov").disp == 0x38 and ins(0x1d4a63, "mov").disp == 8 and
            ins(0x1d45b9, "mov").disp == 0x48 and ins(0x1d45bd, "mov").disp == 0x40 and
            ins(0x1d47d0, "add").operands[1].imm == 0x30 and
            sha(code[0x1d2c30:0x1d2df8]) == "b18e4047b3ddc1ce7edbf3ce64c28773e4f3f70c7b079319c43bf98e3763d4f9",
            "Hf1 triangle coherence loop")
    require(ins(0x14946d, "mov").op_str == "r8d, 6" and
            all(ins(p, "mov").op_str == "ecx, dword ptr [rsp + 0x5c]" for p in (0x14947a, 0x149494, 0x14e1db)) and
            ins(0x14947e, "call").operands[0].imm == 0x2285e5 and rip(0x2285e5, "jmp", 0) == 0x22e950 and
            ins(0x149483, "cmp").op_str == "eax, 6" and
            ins(0x149498, "call").operands[0].imm == 0x2285f1 and rip(0x2285f1, "jmp", 0) == 0x22e970 and
            ins(0x14e1df, "call").operands[0].imm == 0x2285f7 and rip(0x2285f7, "jmp", 0) == 0x22e968,
            "Hf1 private scene handle")
    require({0x148bf0, 0x145400, 0x14f340}.issubset(starts) and
            ins(0x148912, "call").operands[0].imm == 0x148bf0 and
            rip(0x148faa, "lea") == rip(0x14a050, "lea") == 0x14f340 and
            ins(0x14f356, "mov").op_str == "rax, qword ptr [rcx + 0x110]" and
            ins(0x14f3db, "mov").op_str == "qword ptr [rcx + 0x28], r14" and
            ins(0x14f3f3, "xor").op_str == "eax, eax" and
            ins(0x14545f, "call").operands[0].imm == ins(0x1454c1, "call").operands[0].imm == 0x22989a and
            rip(0x22989a, "jmp", 0) == 0x22e8c8 and
            code.startswith(bytes.fromhex("49893f41884708"), 0x1454cd) and
            code.startswith(bytes.fromhex("49890741c6470801498bc7"), 0x14553a) and
            code.startswith(bytes.fromhex("48895d384c8b7d90"), 0x1491a2) and
            code.startswith(bytes.fromhex("4c8b7508498b4e10488b918802000048895628"), 0x1492ea),
            "Hf1 scene name copy, result and inline sector assignment")
    for at in (0x149043, 0x1490ff, 0x149c9a, 0x149cb2, 0x149d60, 0x14a77c,
               0x14b2d5, 0x14b4b4, 0x14b677, 0x14bd20, 0x14d422, 0x14d85c,
               0x14de58, 0x14e2b6, 0x14e397, 0x14e4b4, 0x14f3d3):
        require(ins(at, "call").operands[0].imm == 0x145400 and
                ins(at + 5, "mov").op_str in ("rdx, qword ptr [rax]", "rcx, qword ptr [rax]") and
                any(i.disp == 0x28 and i.mnemonic in ("mov", "cmp") for i in
                    dis.disasm(code[at + 8:at + 25], at + 8)), f"Hf1 scene name use {at:#x}")
    require(ins(0x1cb641, "jle").operands[0].imm == 0x1cb64d and
            ins(0x1cb643, "dec").op_str == "dword ptr [rdx + 0xb8]" and
            ins(0x1cb649, "xor").op_str == "cl, cl" and ins(0x1cb64b, "jmp").operands[0].imm == 0x1cb64f
            and ins(0x1cb64f, "test").op_str == "cl, cl" and
            ins(0x1cb651, "je").operands[0].imm == ins(0x1cb659, "jne").operands[0].imm == 0x1cb7a9
            and ins(0x1cb657, "test").op_str == "eax, eax", "Hf1 startup frame decision")
    require(rip(0x1cb1c6, "lea") == int(profile["input"]["controls"], 0) and
            ins(0x1cb1cd, "call").operands[0].imm == int(profile["input"]["controlsUpdate"][0], 0)
            and ins(0x19f3db, "cmp").op_str == "byte ptr [rdi + 0xd52], 0"
            and ins(0x19f3f1, "jne").operands[0].imm == 0x19f493
            and ins(0x19f461, "cmp").op_str == "dword ptr [rdi + 0xf8], 0", "Hf1 startup control lock")
    for call, key in ((0x19f426, "walk"), (0x19f47f, "drive"), (0x19f489, "passenger")):
        require(ins(call, "call").operands[0].imm == int(startup[key][0], 0) in starts,
                f"Hf1 startup {key} dispatch")
    # This very same driver is the first-control observer. Validate its
    # native callees and direction only after the common dispatch check.
    driver = int(startup["drive"][0], 0)
    for key, target in (("gearUp", "setGear"), ("gearDown", "setGear"), ("clutchInput", "setClutch"),
                        ("modeInput", None)):
        at = int(cars[key][0], 0)
        require(driver <= at < ranges[driver], f"Hf1 driver site {key}")
        if target:
            require(ins(at, "call").operands[0].imm == int(cars[target][0], 0), f"Hf1 driver call {key}")
        if key in ("gearUp", "gearDown"):
            direction = "inc" if key == "gearUp" else "dec"
            step = next(dis.disasm(code[at-5:at-3], at-5, count=1), None)
            require(step and step.mnemonic == direction and step.op_str == "edx", f"Hf1 gearbox direction {key}")
            field(at-12, "mov", "vehEffective", 4, cars, -int(cars["vehicle"], 0))
    require(0x6230 in starts and 0x4400 in starts and
            rip(0x1bb412, "lea") == rip(0x1cb4e8, "lea") == rip(0x7ca70, "lea") == 0x2733c0 and
            ins(0x7ca77, "call").operands[0].imm == 0x6230 and
            ins(0x1bb419, "call").operands[0].imm == ins(0x1cb4ef, "call").operands[0].imm == 0x6230
            and ins(0x633c, "add").op_str == "ecx, edi" and ins(0x633e, "mov").disp == 0x38
            and ins(0x6341, "cmp").op_str == "ecx, 0x64" and ins(0x634f, "mov").disp == 0x38
            and ins(0x64ff, "call").operands[0].imm == ins(0x6570, "call").operands[0].imm == 0x4400
            and ins(0x6562, "movaps").op_str == "xmm3, xmm8" and ins(0x6568, "movq").op_str == "r8, xmm6"
            and ins(0x4435, "lea").op_str == "rsi, [rax + rax*8]" and ins(0x4439, "shl").op_str == "rsi, 4"
            and ins(0x6586, "cmp").op_str == "byte ptr [rax + rcx*8 + 8], 0"
            and ins(0x6592, "call").operands[0].imm == 0x35f0, "Hf1 startup block activation")
    require(ins(0x1b912a, "call").disp == 0xa8 and ins(0x1b912a, "call").size == 6 and
            rip(0x1b911c) == int(profile["mission"]["active"], 0) and
            ins(0x1b9137, "mov").disp == 0xbc, "Hf1 Init listener render")
    require(ins(0x14c544, "cmp").operands[1].imm == 0x50414d4c and
            ins(0x14c551, "mov").op_str == "edx, dword ptr [rsp + 0x5c]" and
            ins(0x14c56a, "call").op_str == "qword ptr [rax + 0x130]" and
            ins(0x14c589, "je").operands[0].imm == 0x14c843 and
            ins(0x14c846, "mov").op_str == "rdx, qword ptr [rsp + 0x48]" and
            ins(0x14c84b, "mov").op_str == "edx, dword ptr [rdx - 4]" and
            ins(0x14c84e, "call").operands[0].imm == 0x2285f1, "Hf1 scene lightmap and chunk end")
    require(ins(0x228629, "call").operands[0].imm == 0x2298ee and
            ins(0x22862e, "test").op_str == "rax, rax" and ins(0x228631, "jne").operands[0].imm == 0x22864c and
            rip(0x2298ee, "jmp", 0) == heap.get(b"malloc") == 0x22e680 and
            rip(0x2298e8, "jmp", 0) == heap.get(b"free") == 0x22e678, "Hf1 game allocation")
    require(struct.unpack_from("<Q", code, 0x238290)[0] == image_base + 0x10ade0 and
            ins(0x10ae1c, "mov").op_str == "r12, r8" and ins(0x10ae27, "mov").op_str == "rsi, rdx" and
            ins(0x10c823, "mov").op_str == ins(0x6fa47, "mov").op_str == "dword ptr [r12], eax" and
            rip(0x10c827, "call", 0) == rip(0x6fa4b, "call", 0) == 0x22e8d8 and
            ins(0x10c833, "cmp").operands[1].imm == 121 and ins(0x6fa57, "cmp").operands[1].imm == 398 and
            ins(0x10c83a, "mov").op_str == ins(0x6fa8f, "mov").op_str == "eax, dword ptr [rsp + r15*4 + 0x40]" and
            ins(0x10c84d, "call").operands[0].imm == int(script["decode"][0], 0), "Hf1 script word lookup")
    require(ins(0x4c38, "call").op_str == "qword ptr [rax + 0x18]" and
            ins(0x4c41, "mov").op_str == "r8, rdi" and ins(0x4c4a, "call").op_str == "qword ptr [r9 + 0x60]" and
            ins(0x4c4e, "mov").op_str == "rcx, qword ptr [r15 + 0x10]" and
            ins(0x4c52, "mov").op_str == "qword ptr [rcx - 0x10], rbx" and
            struct.unpack_from("<Q", code, 0x23c8d0)[0] == image_base + 0x1cab20 and
            struct.unpack_from("<Q", code, 0x23c918)[0] == image_base + 0x1cade0 and
            rip(0x1cab20) == int(profile["draw"]["driver"], 0) and ins(0x1cab27, "mov").op_str == "edx, 9" and
            ins(0x1cab2f, "jmp").disp == 0xa0 and ins(0x1cadf2, "call").disp == 0x168 and
            ins(0x1cae17, "call").disp == 0x68 and rip(0x1cadfb, "lea") == 0x1cf530 and
            ins(0x1cf530, "mov").op_str == "qword ptr [rcx + 0x10], 0", "Hf1 model cache template")
    require(ins(0x1be178, "lea").op_str == "rcx, [rsp + 0x40]" and
            ins(0x1be151, "mov").disp == 0x5c and ins(0x1be2ec, "mov").operands[1].imm == 1234 and
            ins(0x1be428, "cmp").operands[1].imm == 100 and ins(0x1be47f, "lea").disp == -0x60 and
            [ins(a, "mov").operands[1].imm for a in (0x1be4d4, 0x1be52f, 0x1be58a)] == [12, 12, 16] and
            ins(0x1be681, "call").disp == 0xb0 and ins(0x1be691, "je").operands[0].imm == 0x1be6b5 and
            rip(0x1be6b5) == int(profile["draw"]["driver"], 0) and ins(0x1be6bf, "mov").disp == -0x60 and
            ins(0x1be6c2, "call").disp == 0xa0 and ins(0x1be77d, "call").disp == 0x50 and
            ins(0x1be88a, "call").disp == 0x58 and ins(0x1be99a, "call").operands[0].imm == 0x46d0,
            "Hf1 change model path")
    require(ins(0x73ec8, "call").operands[0].imm == 0x1abf60 and
            ins(0x1abf9a, "call").operands[0].imm == 0x2285fd and
            ins(0x1abfb1, "call").operands[0].imm == 0x2285e5 and
            ins(0x1abfb6, "cmp").operands[1].imm == 0x1631 and
            ins(0x1ac61f, "call").disp == 0xb0 and rip(0x1a92eb, "lea") == 0x232388 and
            ins(0x1a948e, "call").disp == 0xa0, "Hf1 scripted sequence reads")
    require(ins(0xc7b08, "inc").op_str == "r15d" and
            ins(0xc7b0b, "cmp").op_str == "r15d, dword ptr [rdi + 0x338]" and
            ins(0xc7b12, "jl").operands[0].imm == 0xc7950 and ins(0xc7b18, "test").op_str == "r12d, r12d"
            and ins(0xc7891, "mov").disp == 0x5ac and ins(0xc78b0, "mov").disp == 0xe70
            and rip(0xc7950) == rip(0xc7965) == int(profile["draw"]["driver"], 0)
            and ins(0xc795f, "call").disp == ins(0xc7977, "call").disp == 0xa0
            and rip(0xc79a4, "lea") == rip(0xc79cc, "lea") == int(profile["resources"]["models"], 0)
            and ins(0xc79b6, "call").operands[0].imm == ins(0xc79e0, "call").operands[0].imm ==
            int(profile["resources"]["open"][0], 0)
            and code.startswith(b"shlaif01.i3d\0", rip(0xc7998, "lea"))
            and code.startswith(b"shlaif02.i3d\0", rip(0xc79c0, "lea"))
            and rip(0xc79f5) == rip(0xc7a3d) == int(startup["skidScene"], 0)
            and ins(0xc7a0f, "mov").disp == ins(0xc7a4d, "mov").disp == 0x278
            and [ins(x, "call").disp for x in (0xc7a16, 0xc7a21, 0xc7a31, 0xc7a3a,
                                                 0xc7a54, 0xc7a5f, 0xc7a6f, 0xc7a78)] == [88, 96, 72, 48] * 2,
            "Hf1 startup skid models")
    require(ins(0xc7ac4, "add").op_str == "rcx, 0x138" and ins(0xc7a8f, "mov").disp == 0x140 and
            ins(0xc7a96, "cmp").disp == 0x148 and ins(0xc7aba, "add").operands[1].imm == 0x28 and
            ins(0xc7ad0, "call").operands[0].imm == 0xc01d0 and ins(0xdb015, "mov").disp == 0xe70 and
            ins(0xdb07b, "mov").disp == 0x184 and ins(0xdb08c, "mov").disp == 0x138 and
            ins(0xdb093, "mov").disp == 0x140 and ins(0xeb0fe, "call").operands[0].imm == 0xdb000 and
            ins(0xc592b, "mov").disp == 0 and ins(0xc5946, "mov").disp == 0x10,
            "Hf1 tyre mark ring")
    graph = int(profile["draw"]["graph"], 0)
    for site in (0x1b5c23, 0x218cb6, 0x1bb6df):
        require(rip(site) == graph and ins(site + 10, "call").disp == 0x78, "Hf1 transition present")
    require(ins(0x1b5b8d, "mov").operands[1].imm == ins(0x218c58, "mov").operands[1].imm == 0x581
            and ins(0x1bb6da, "xor").op_str == "edx, edx" and ins(0x1bb6dc, "call").disp == 0x60,
            "Hf1 wait and clear")
    require(rip(0x1cb164) == graph and ins(0x1cb16e, "mov").op_str == "edx, 0x10" and
            ins(0x1cb173, "mov").op_str == "r8d, 0x53" and ins(0x1cb179, "call").disp == 0x200 and
            ins(0x1cb62d, "call").disp == 0xa8 and ins(0x1cb62d, "call").size == 6 and
            rip(0x1cb633) == int(profile["mission"]["active"], 0) and
            ins(0x1cb63a, "cmp").disp == ins(0x1cb643, "dec").disp == ins(0x1bb342, "mov").disp == 0xb8
            and ins(0x1bb342, "mov").operands[1].imm == 10 and
            ins(0x73125, "mov").op_str == "r8d, 0x4ffff" and ins(0x7312f, "call").disp == 0xb0,
            "Hf1 hidden mission frames and script search")
    require(0x1f21e0 in starts and struct.unpack_from("<Q", code, 0x240388)[0] == image_base + 0x1f21e0 and
            ins(0x1f21ea, "mov").op_str == "r8d, dword ptr [rcx + 0x50]" and
            ins(0x1f21f4, "je").operands[0].imm == 0x1f2213 and
            all(code.startswith(name, rip(at, "lea")) for at, name in (
                (0x1f2213, b"loadbok.tga\0"), (0x1f2227, b"mafia.tga\0"), (0x1f2247, b"tables\\load.def\0"))) and
            all(ins(p, "call").operands[0].imm == 0x1fba10 for p in (0x1f2222, 0x1f2236, 0x1f22e7)) and
            code.startswith(bytes.fromhex("33c04883c420415f415e5fc3"), 0x1f2352), "Hf1 progress artwork")
    require(progress in starts and len(lookups["intermediate"]) == 11, "progress display")
    for addr, marker in [lookups["progress"], lookups["captureCheck"], *lookups["intermediate"]]:
        require(code.startswith(bytes.fromhex(marker), int(addr, 0)), "progress display signature")
    for addr, _ in lookups["intermediate"]:
        require(ins(int(addr, 0), "call").operands[0].imm == progress, "progress display call")
    for addr in (0x1b922a, 0x1bb399, 0x1c9e54):
        require(ins(addr, "call").operands[0].imm == progress and
                all(int(a, 0) != addr for a, _ in lookups["intermediate"]), "progress boundary")
    for reader, caller, tail, load, flags in (("program", 0x39b08, "afterProgram", 0x7f350, 0xffff),
                                             ("cache", 0x1489b4, "afterCache", 0x4fd7, 1),
                                             ("collision", 0x1d2f86, "afterCollision", 0x1d3ee1, 0x4ffff)):
        entry, prefix = lookups[reader]
        start = int(entry, 0)
        after, suffix = lookups[tail]
        ret = int(after, 0)
        require(start in starts and ins(caller, "call").operands[0].imm == start and
                code.startswith(bytes.fromhex(prefix), start) and ins(load, "mov").op_str.startswith("r8d, ") and
                ins(load, "mov").operands[1].imm == flags
                and ins(ret - 6, "call").op_str == "qword ptr [rax + 0xb0]" and
                code.startswith(bytes.fromhex(suffix), ret), f"unexpected {reader} lookup")
    draw = profile["draw"]
    for key, call in (("GetText", 0x20db7b), ("GetTextOrNULL", 0x205987),
                      ("ConsoleAddText", 0x1cb2de), ("MissionHelpAdd", 0x21bf19),
                      ("RadarAddObject", 0x8d8fc), ("RadarRemoveObject", 0x88085),
                      ("CompassSetDestination", 0x73acf)):
        rva = int(draw[key][0], 0)
        require(ins(call, "call").operands[0].imm == rva and code[rva:rva + 12].hex() == draw[key][1],
                f"unexpected indicator function {key}")
        sites[key] = rva
    for key, rva in (("scopeTexture", 0x206597), ("scopeContinue", 0x2065cb), ("scopeReticle", 0x206ade)):
        require(draw[key] == [hex(rva), code[rva:rva + 14].hex()], f"unexpected scope site {key}")
    require(ins(0x206437, "test").operands[1].imm == 0x20000 and
            ins(0x20659f, "je").operands[0].imm == int(draw["scopeContinue"][0], 0) and
            ins(0x2065af, "mov").op_str == "edx, 5" and ins(0x2065bc, "mov").op_str == "r8d, 2" and
            ins(0x206ad7, "lea").op_str == "r9, [rbp + 0x200]" and
            ins(0x206ad7, "lea").disp == int(draw["scopeVertices"], 0) and
            ins(0x206ae6, "mov").op_str == "edx, 3" and ins(0x206aee, "mov").op_str == "r8d, 6" and
            ins(0x206af4, "call").op_str == "qword ptr [rax + 0xb0]", "Hf1 sight and reticle geometry")
    field(0x2058b0, "mov", "destination", 8, draw)
    field(0x20a294, "test", "flags", 1, draw)
    require(rip(0x73ad4, "or", 0) == int(world["indicators"], 0) + int(draw["flags"], 0),
            "SETCOMPASS does not set the expected indicator flag")
    require(ins(0x209ca4, "mov").disp == 0x50 and ins(0x209d76, "movss").disp == 0x34,
            "indicator radar transform or box layout")
    for key, call in (("DrawAll", 0x1cf55a), ("OutText", 0x1b5c11), ("TextSize", 0x1f2460)):
        rva = int(draw[key][0], 0)
        require(rva in starts and ins(call, "call").operands[0].imm == rva
                and code[rva:rva + 12].hex() == draw[key][1], f"unexpected {key} entry")
        sites[key] = rva
    require(ins(0x1cf544, "cmp").op_str == "ecx, 2" and ins(0x1cf570, "call").operands[0].imm == 0x1f9550
            and rip(0x1cf553, "lea") == rip(0x1b5c0a, "lea") == int(world["indicators"], 0),
            "HUD owner and order before menus")
    for at, key, op in ((0x205ece, "graph", "mov"), (0x205ee6, "driver", "mov"),
                        (0x205f49, "offset", "movss"), (0x20d190, "language", "mov")):
        require(rip(at, op) == int(draw[key], 0), f"unexpected HUD {key}")
    for at, slot in ((0x205ee0, 17), (0x205ef8, 5), (0x20609b, 3), (0x2060c2, 22)):
        i = ins(at, "call")
        require(i.operands[0].mem.base == capstone.x86.X86_REG_RAX and i.disp == slot * 8,
                f"unexpected HUD vtable slot at {at:#x}")
    for at, adjust in ((0x20fb47, 8), (0x20fbbb, 0), (0x20fba8, -4)):
        field(at, "movss", "scale", 4, draw, adjust)
    require(ins(0x20df7a, "imul").operands[2].imm == ins(0x212aca, "imul").operands[2].imm
            == int(draw["fontSize"], 0) and rip(0x212ae8, "lea") == rip(0x20df31, "lea"),
            "OutText and TextSize font layout")
    city = profile["city"]
    for key, caller in (("activate", 0x6592), ("deactivate", 0x6521)):
        site = ins(caller, "call").operands[0].imm
        require(site in starts and city[key] == [hex(site), code[site:site+16].hex()], f"Hf1 city {key}")
    require(rip(0x1cb4e8, "lea") == int(city["cache"], 0) == rip(0x1cb4dc, "cmp", 0) - 0x34 and
            ins(0x634f, "mov").disp == 0x38 and ins(0x6586, "cmp").disp == 8 and
            ins(0x4440, "movss").disp == 0x28 and ins(0x4445, "movss").disp == 0x2c and
            ins(0x444f, "addss").disp == 0x30 and ins(0x3fbb, "sub").disp == 0x10 and
            ins(0x3649, "sub").disp == 0x78 and ins(0x3689, "imul").operands[2].imm == 0x44 and
            ins(0x3692, "cmp").disp == 0x34 and ins(0x36c8, "mov").disp == 0x18 and
            ins(0x36cc, "mov").disp == 8 and ins(0x36e9, "cmp").disp == 8, "Hf1 city blocks and placements")
    require(rip(0x65b1) == int(layout["active"], 0) and ins(0x65b8, "call").operands[0].imm == 0x1475e0 and
            ins(0x1475ee, "mov").disp == 0xc8 and ins(0x1475f5, "sub").disp == 0xc0 and
            ins(0x1475fc, "sar").operands[1].imm == 4 and ins(0x147639, "call").disp == 0x108 and
            ins(0x14764d, "call").op_str == "qword ptr [rax]", "Hf1 city-only fade cleanup")
    ff = profile["feedback"]
    for key, caller in (("start", 0x3092b), ("stop", 0x308f3)):
        addr = ins(caller, "call").operands[0].imm
        require(addr in starts and ff[key] == [hex(addr), code[addr:addr+16].hex()], f"Hf1 feedback {key}")
    require(rip(0x2712a, "lea") == rip(0x30924, "lea") == int(ff["manager"], 0) and
            all(rip(pos, operand=0) == int(ff["effects"], 0) + idx*4
                for idx, pos in enumerate((0x27158, 0x271bd, 0x2723e, 0x272ad, 0x27318))) and
            rip(0x4b10c) == rip(0x4b152) == rip(0x1ca455) == int(ff["joysticks"], 0) and
            rip(0x1ca44c) == int(ff["joysticks"], 0) + 8, "Hf1 feedback effects and joysticks")
    field(0x4b9e5, "mov", "active", 8, ff)
    field(0x4b9d6, "cmp", "id", 4, ff)
    field(0x4bd03, "cmp", "id", 4, ff)
    field(0x306a0, "mov", "slots", 8, profile["roadSeats"])
    field(0x306d5, "cmp", "enabled", 1, ff)
    field(0x306e2, "cmp", "analog", 1, ff)
    controls = profile["input"]
    rva = int(controls["GetValues"][0], 0)
    require(code[rva:rva + 12].hex() == controls["GetValues"][1], "unexpected C_controls::GetValues")
    for load, call in ((0x1cb42e, 0x1cb435), (0x1cb444, 0x1cb44b)):
        require(rip(load, "lea") == int(controls["controls"], 0) and ins(call, "call").operands[0].imm == rva,
                "unexpected controls update consumer")
    field(0xf387f, "mov", "bindings", 8, controls, -8)
    field(0xf3886, "lea", "bindings", 8, controls)
    require(ins(0xf38f2, "add").operands[1].imm == 12, "control entry width")
    sites["GetValues"] = rva
    update = int(controls["controlsUpdate"][0], 0)
    require(update in starts and code[update:update + 12].hex() == controls["controlsUpdate"][1],
            "unexpected C_controls::Update prologue")
    for at in (0x14fa37, 0x1cb1c6, 0x1f996b):
        require(rip(at, "lea") == int(controls["controls"], 0) and
                ins(at + 7, "call").operands[0].imm == update, "unexpected C_controls::Update call")
    for at in (0xf3fe2, 0xf3ff3):
        require(ins(at, "mov").disp == ins(0xf35e6 if at == 0xf3fe2 else 0xf35b9, "mov").disp,
                "control update and read must use the same vector")
    require(rip(0x1a1d59, "movss") == int(controls["sensitivity"], 0) and
            ins(0x1a1d61, "mulss").disp == 18 * 4 and
            struct.unpack_from("<f", code, rip(0x1a1d66, "movss"))[0] == 5.0 and
            ins(0x1a1d6f, "mulss").op_str == "xmm1, xmm13", "unexpected horizontal aim scaling")
    sites["controlsUpdate"] = update
    render = profile["render"]
    cb = int(render["cbScene"][0], 0)
    require(cb in starts and code[cb:cb+12].hex() == render["cbScene"][1]
            and rip(0x1cc4d0) == rip(0x1cb61f) == int(layout["active"], 0)
            and rip(0x1cc4d7, "lea") == cb and ins(0x1cc4de, "mov").op_str == "r8d, 6"
            and ins(0x1cc4eb, "call").disp == 20 * 8 and ins(0x1cb62d, "call").disp == 21 * 8,
            "unexpected scene callback or game render call")
    for pos in (0x1cc4e4, 0x1cb626):
        field(pos, "mov", "scene", 8, render)
    sites["cbScene"] = cb
    require(sha(exe) == profile["images"]["Game.exe"], "unrecognized game image")
    return sites


def dxvk_runtime(arch="x64"):
    raw = subprocess.check_output([sys.executable, "-B", "tools/build_engine_dxvk.py", "--verify", "--arch", arch], cwd=ROOT)
    info = json.loads(raw)
    folder = ROOT / info["path"]
    files = {name: (folder / name).read_bytes() for name in RUNTIME + ["DXVK-LICENSE.txt"]}
    for name, key in zip(RUNTIME, ("host", "adapter", "renderer")):
        require(sha(files[name]) == info[key], f"{name} changed during verification")
    return files


def manifest(obj):
    return (json.dumps(obj, sort_keys=True, indent=2) + "\n").encode()


def payload(build):
    require(build in (X86, X64), "unknown engine")
    compiler, cpu = ("x64", "x86_64") if build == X64 else ("Win32", "i686")
    release = ROOT / f"build/ports-{compiler}/out/Release"
    files = {}
    if build == X64:
        runtime = dxvk_runtime()
        files.update({ADAPTER + k: v for k, v in runtime.items()})
        files[ADAPTER + "MinHook-LICENSE.txt"] = (ROOT / "third_party/minhook/LICENSE.txt").read_bytes()
        hashes = {k: sha(runtime[k]) for k in RUNTIME}
        revision = HF1["release"]
        worker = (ROOT / "build/ports-Win32/out/Release" / COMPAT32).read_bytes()
        pe(worker, X86, COMPAT32)
        with pefile.PE(data=worker, fast_load=True) as image:
            require(not (image.FILE_HEADER.Characteristics & 0x2000), "Win32 worker must be executable")
        files[COMPAT32] = worker
    else:
        x86.source_revision()
        info = x86.verify()
        verify_readers({Path(k).name: (ROOT / k).read_bytes() for k in info["files"]}, X86)
        hashes = {Path(p).name: v for p, v in info["files"].items()}
        revision = info["revision"]
        files["MmlEngine.dll"] = (release / "MmlEngine.dll").read_bytes()
        require(sha(files["MmlEngine.dll"]) == hashes["MmlEngine.dll"], "Win32 host changed")
        runtime = dxvk_runtime("x86")
        require(runtime.pop("MmlEngine.dll") == files["MmlEngine.dll"], "stale Win32 DXVK bundle")
        files.update({WIN32_ADAPTER + k: v for k, v in runtime.items()})
    for mod, path in (("hello_c", release / "mml/mods/hello_c/hello_c.dll"),
                      ("hello_rust", ROOT / f"build/engine-rust/{cpu}-pc-windows-msvc/release/hello_rust.dll")):
        data = path.read_bytes()
        require(b"mml_mod_load" in pe(data, build, mod), "missing mml_mod_load")
        base = f"mml/mods/{mod}/"
        files[base + path.name] = data
        files[base + "mod.json"] = manifest(dict(id=mod, version="0.1.0", entry=path.name, builds=[build]))
    for mod in ("world_marker", "puppet", "orbit_cam", "bounce", "devtools", "bounty", "tally", "dusk", "probe", "props_demo", "engine_note", "hover", "depth_pulse", "atmosphere", "story_reset", "telemetry", "rear_mirror", "draw_probe", "sun_shafts",
                "storm", "wind", "exhaust_fx", *(("sniper_lens", "load_remover") if build == X64 else ())):
        sample = json.loads((ROOT / f"mods/examples/{mod}/mod.json").read_text(encoding="utf-8"))
        dll = (release / f"mml/mods/{mod}" / sample["entry"]).read_bytes()
        require(build in sample["builds"] and b"mml_mod_load" in pe(dll, build, mod), f"invalid {mod}")
        files[f"mml/mods/{mod}/mod.json"] = manifest(sample | {"builds": [build]})
        files[f"mml/mods/{mod}/{sample['entry']}"] = dll
        defaults = ROOT / f"mods/examples/{mod}/config.json"
        if defaults.is_file():
            files[f"mml/mods/{mod}/config.json"] = defaults.read_bytes()
    if build == X64:
        source = ROOT / "mods/examples/fps_unlock"
        path = "mml/mods/fps_unlock/"
        sample = json.loads((source / "x64.json").read_text(encoding="utf-8"))
        binary = (release / path / sample["entry"]).read_bytes()
        require(sample["builds"] == [build] and b"mml_mod_load" in pe(binary, build, "fps_unlock"),
                "invalid frame pacing client")
        files[path + "mod.json"] = manifest(sample)
        files[path + "config.json"] = (source / "x64.config.json").read_bytes()
        files[path + sample["entry"]] = binary
    probe = "sdk_interop_probe"
    path = f"mml/mods/{probe}/"
    client = (release / path / f"{probe}.dll").read_bytes()
    require(b"mml_mod_load" in pe(client, build, probe), "missing SDK test client")
    files[path + f"{probe}.dll"] = client
    files[path + "mod.json"] = manifest(dict(id=probe, version="1", enabled=False,
                                            entry=f"{probe}.dll", builds=[build]))
    side = ROOT / "build/ports-x64/out/Release/mml"
    helper = (side / "sidecar/mml-sidecar64.exe").read_bytes()
    pe(helper, X64, "sidecar")
    half = (side / "mods/hello_side/x64/hello_side.dll").read_bytes()
    require({b"mml_side_load", b"mml_side_api"} <= pe(half, X64, "hello_side"), "wrong sidecar ABI")
    files["mml/sidecar/mml-sidecar64.exe"] = helper
    files["mml/mods/hello_side/x64/hello_side.dll"] = half
    files["mml/mods/hello_side/mod.json"] = manifest(dict(id="hello_side", version="0.1.0", enabled=False,
                                                          entry64="x64/hello_side.dll", builds=[build]))
    files[MARKER] = manifest(dict(schema=1, build=build, revision=revision, files=hashes,
                                 payload={k: sha(v) for k, v in files.items()}))
    return files


def with_local_upscaler(files, build):
    """Expand a validated lab installation only. No vendor DLL enters the MML archive."""
    from deps import PINNED
    extra = {}
    front = "x64" if build == X64 else "Win32"
    path = "mml/mods/antialiasing/"
    mod = ROOT / "mods/examples/antialiasing"
    info = json.loads((mod / "mod.json").read_text(encoding="utf-8"))
    require(build in info["builds"] and not info["enabled"], "unexpected Upscaler manifest")
    extra[path + "mod.json"] = manifest(info | {"builds": [build]})
    extra[path + "config.json"] = (mod / "config.json").read_bytes()
    for arch, key, machine, entry in ((front, "entry", build, b"mml_mod_load"),
                                      ("x64", "entry64", X64, b"mml_side_load")):
        name = path + info[key]
        data = (ROOT / f"build/ports-{arch}/out/Release" / name).read_bytes()
        require(entry in pe(data, machine, name), "wrong Upscaler entry")
        extra[name] = data
    # The NGX neural renderer is a member of the archive pinned in deps.py.
    # Pin its unpacked local file too, so no extraction runs during staging.
    for package, target_dir, names in (
        ("fsr", "x64/", ("amd_fidelityfx_loader_dx12.dll", "amd_fidelityfx_upscaler_dx12.dll")),
        ("ngx", "", ("nvngx_dlss.dll", "nvngx_dlssg.dll", "nvngx_dlssnr.dll")),
    ):
        for name in names:
            if name == "nvngx_dlssnr.dll":
                source, digest = "bin", "2bc19bc09a7b89dd44f73e2ac0108fcc586e2154bdd0830f242f4f040e28789f"
            else:
                source, digest = next((p[2], p[1]) for p in PINNED[package] if p[0].endswith("/" + name))
            data = (ROOT / "third_party/_deps" / package / source / name).read_bytes()
            require(sha(data) == digest, f"unexpected local {name}")
            pe(data, X64, name)
            extra[path + target_dir + name] = data
    doc = json.loads(files[MARKER])
    require(not files.keys() & extra.keys(), "Upscaler overlaps the engine payload")
    doc["payload"].update({k: sha(v) for k, v in extra.items()})
    return files | extra | {MARKER: manifest(doc)}


def pack(files):
    out = io.BytesIO()
    with zipfile.ZipFile(out, mode="w") as archive:
        for name in sorted(files):
            require(not Path(name).anchor and ".." not in Path(name).parts, "invalid entry")
            entry = zipfile.ZipInfo(name)
            entry.compress_type = zipfile.ZIP_DEFLATED
            archive.writestr(entry, files[name])
    data = out.getvalue()
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        require(archive.namelist() == sorted(files) and all(archive.read(k) == v for k, v in files.items()),
                "archive check failed")
    return data


def package(files, build, check=False):
    data = pack(files)
    path = OUTPUT / f"{build}-{sha(data)[:16]}.zip"
    if not path.exists() and not check:
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("xb") as f:
            f.write(data)
    require(path.read_bytes() == data, f"package differs from current artifacts at {path}")
    return path


RESOLVER = ROOT / "build/ports-x64/out/Release/MmlResolve.exe"


def binding_digest(locations):
    """Match the live receipt independently, with addresses relative to their modules."""
    return sha("".join(f"{key}\t{v['module']}\t{v['rva']}\t{v['witnesses']}\n"
                       for key, v in sorted(locations.items())).encode("utf-8"))


def discover(folder, executable=None, detail=False, *, machine="x64"):
    """Inspect local siblings without loading or running any game module."""
    verifier = RESOLVER
    if not verifier.is_file() and machine != "x64":
        verifier = ROOT / "build/x86/tools/MmlResolve.exe"
    require(verifier.is_file(), "build MmlResolve first (use ports/ for x64 support)")
    require(folder.is_dir() and folder.resolve() == folder.absolute(), "expected an unlinked game folder")
    if executable is not None:
        require(executable and Path(executable).name == executable and "/" not in executable and
                "\\" not in executable and ":" not in executable and executable.lower().endswith(".exe"),
                "expected a local executable name")
        candidates = [folder / executable]
    else:
        candidates = sorted(folder.glob("*.exe"))
    matches, errors = [], []
    for path in candidates:
        if not path.is_file() or path.is_symlink() or path.resolve() != path.absolute():
            errors.append(f"{path.name} is missing or linked")
            continue
        command = [str(verifier), *(["--detail"] if detail else []), str(path)]
        process = subprocess.run(command, capture_output=True, timeout=30)
        require(process.returncode in (0, 1) and process.stdout, "MmlResolve failed to inspect " + path.name)
        reply = json.loads(process.stdout)
        if (process.returncode == 0 and reply.get("compatible") is True
                and reply.get("machine") in (("x86", "x64") if machine is None else (machine,))):
            matches.append(reply)
        else:
            why = reply.get("error") or reply.get("rejected") or "unsupported machine or layout"
            errors.append(f"{path.name} ({str(why)[:600]})")
    label = "AMD64" if machine == "x64" else "Mafia"
    require(matches, f"no compatible {label} game in {folder} " + ", ".join(errors))
    require(len(matches) == 1, "multiple compatible games, select --exe from " +
            ", ".join(p["modules"]["game"] for p in matches))
    return matches[0]


def installation(folder, executable):
    report = discover(folder, executable)
    # Only identities travel to the installed manifest. The runtime
    # independently resolves its own addresses on every process start.
    identity = {k: report[k] for k in ("modules", "images", "music", "save_dir")}
    require(identity["modules"]["game"] in identity["images"] and all(
        v in identity["images"] for v in identity["modules"].values()), "incomplete resolver identity")
    return identity


def destination(cfg, build, lab=None):
    labs = cfg["labs"]
    require(cfg.get("game_dir") and cfg.get("players", {}) is not None, "incomplete lab configuration")
    lab = lab or build
    require(build in (X86, X64) and lab in labs and (lab == build or
            (build == X64 and lab.startswith(X64 + "-"))), f"expected a registered {build} lab")
    path = Path(labs[lab])
    require(path.is_absolute() and path.is_dir(), f"missing {build} lab")
    require(path.resolve() == path, "linked lab destination")
    root = path
    if build == X64 and not (path / "A1.dta").is_file():
        root = path.parent
    require(root != Path(root.anchor), "a drive root cannot be an asset directory")
    reserved = [Path(p).resolve() for k, p in labs.items() if k != lab]
    reserved += [Path(x["dir"]).resolve() for x in cfg.get("players", {}).values()]
    current = Path(cfg["game_dir"]).resolve()
    if current != path:
        reserved.append(current)
    require(all(root != p and p not in root.parents and root not in p.parents for p in reserved),
            "the engine needs its own isolated lab")
    require((root / "A1.dta").is_file(), f"missing assets at {root}")
    return path


def target(folder, key):
    dest = folder / key
    require(key and "\\" not in key and ":" not in key and
            all(p and p == p.rstrip(". ") for p in key.split("/")) and
            dest.is_relative_to(folder) and dest.resolve() == dest and not dest.is_symlink(),
            f"unsafe destination {key!r}")
    return dest


@contextmanager
def locked(folder):
    # MmlEngine holds this file exclusively from startup until shutdown.
    # Share neither reads nor writes while a bundle is being installed.
    import ctypes as c
    from ctypes import wintypes as w
    lock = target(folder, "mml/engine.lock")
    lock.parent.mkdir(parents=True, exist_ok=True)
    k = c.WinDLL("kernel32", use_last_error=True)
    k.CreateFileW.argtypes = [w.LPCWSTR, w.DWORD, w.DWORD, w.LPVOID, w.DWORD, w.DWORD, w.HANDLE]
    k.CreateFileW.restype = w.HANDLE
    k.CloseHandle.argtypes = [w.HANDLE]
    handle = k.CreateFileW(str(lock), 0xc0000000, 0, None, 4, 0x80, None)
    if handle == w.HANDLE(-1).value:
        raise OSError(f"engine is active or locked ({c.get_last_error()})")
    try:
        yield
    finally:
        k.CloseHandle(handle)


def install_one(folder, key, old, new):
    dest = target(folder, key)
    dest.parent.mkdir(parents=True, exist_ok=True)
    if new is None:
        require(dest.read_bytes() == old, f"{key} changed before rollback")
        dest.unlink()
        return
    # Same volume. Never replace a file which appeared after the preflight.
    tmp = None
    try:
        with tempfile.NamedTemporaryFile(dir=dest.parent, delete=False, suffix=".mml-update") as f:
            tmp = Path(f.name)
            f.write(new)
            f.flush()
            os.fsync(f.fileno())
        require(tmp.read_bytes() == new and target(folder, key) == dest, f"{key} changed")
        if old is None:
            tmp.rename(dest)  # Windows fails when the destination already exists.
        else:
            require(dest.read_bytes() == old, f"{key} changed during staging")
            tmp.replace(dest)
    finally:
        if tmp is not None and tmp.is_file() and tmp.read_bytes() == new:
            tmp.unlink()


def stage(folder, files, build, executable=None):
    """Only update an isolated lab and only replace files owned by its last bundle."""
    require(build in (X86, X64) and MARKER in files, "unknown engine bundle")
    doc = json.loads(files[MARKER])
    require(doc.get("schema") == 1 and doc.get("build") == build, "wrong engine marker")
    require(doc.get("payload") == {k: sha(v) for k, v in files.items() if k != MARKER},
            "bundle content changed")
    require(len({k.casefold() for k in files}) == len(files), "duplicate target")
    for key in files:
        target(folder, key)
        require(key in (MARKER, "mml/sidecar/mml-sidecar64.exe") or key.startswith("mml/mods/") or
                (key == COMPAT32 or key.startswith(ADAPTER) if build == X64 else
                 key == "MmlEngine.dll" or key in {
                     WIN32_ADAPTER + k for k in ("MmlD3D8.dll", "MmlD3D9.dll", "DXVK-LICENSE.txt")}),
                f"not an MML payload file {key}")
    require("discovery" not in doc and (build == X64 or not executable), "unexpected engine identity")
    with locked(folder):
        stage_locked(folder, files, build, doc, executable)


def stage_locked(folder, files, build, doc, executable=None):
    if build == X64:
        # Keep the original release's full eleven-file integrity check.
        game = target(folder, "Game.exe")
        original = (not executable or executable.lower() == "game.exe") and game.is_file() and (
            sha(game.read_bytes()) == HF1["images"]["Game.exe"])
        if original:
            expected = HF1["images"]
        else:
            binding = installation(folder, executable)
            expected = binding["images"]
            doc = doc | {"discovery": binding}
            files = files | {MARKER: manifest(doc)}
    else:
        expected = {n: doc["files"][n] for n in HF1["deltas"]}
    for name, value in expected.items():
        require(Path(name).name == name and sha(target(folder, name).read_bytes()) == value,
                f"unexpected {name} in {folder}")
    require(not (folder / "mml/bridge.json").exists(), "engine bridge exists, check the lab state first")
    require(not (folder / "MafiaModLoader.asi").exists() and not (folder / "scripts/MafiaModLoader.asi").exists(),
            "a retail host is installed")
    current = {}
    for key in files:
        dest = target(folder, key)
        current[key] = dest.read_bytes() if dest.exists() else None
    old = current[MARKER]
    if old is not None:
        previous = json.loads(old)
        require(previous.get("build") == build and previous.get("schema") == 1, "different engine marker")
        previous_files = previous.get("payload", {})
        # A core refresh does not remove a previously staged optional mod. Keep
        # its original digests until it is next selected. Never adopt local edits.
        retained = {k: v for k, v in previous_files.items() if k.startswith("mml/mods/") and k not in files}
        if retained:
            files = files | {MARKER: manifest(doc | {"payload": retained | doc["payload"]})}
        for key, data in current.items():
            if key != MARKER and data is not None and data != files[key]:
                require(previous_files.get(key) == sha(data), f"local changes in {key}")
    else:
        require(all(v is None or v == files[k] for k, v in current.items()), "existing unowned files")
    if any(v is not None and v != files[k] for k, v in current.items()):
        package({k: v for k, v in current.items() if v is not None}, build + "-backup")
    completed = []
    try:
        for key in sorted(files, key=lambda k: k == MARKER):
            if current[key] != files[key]:
                install_one(folder, key, current[key], files[key])
                completed.append(key)
        require(all(target(folder, k).read_bytes() == v for k, v in files.items()), "staging verification failed")
        require(all(sha(target(folder, k).read_bytes()) == v for k, v in expected.items()),
                "engine changed during staging")
    except BaseException as exc:
        failed = []
        for key in reversed(completed):
            try:
                install_one(folder, key, files[key], current[key])
            except (ValueError, OSError) as rollback:
                failed.append(str(rollback))
        if failed:
            raise RuntimeError(f"could not fully restore the previous bundle: {failed}") from exc
        raise


def main():
    arg = argparse.ArgumentParser(description=__doc__)
    arg.add_argument("--build", choices=[X86, X64], default=X64)
    group = arg.add_mutually_exclusive_group()
    group.add_argument("--check", action="store_true")
    group.add_argument("--stage", action="store_true", help="use only the matching, preconfigured engine lab")
    group.add_argument("--inspect", type=Path, help="identify a retail or x64 game folder without loading it")
    arg.add_argument("--detail", action="store_true", help="include module-relative locations for --inspect")
    arg.add_argument("--local-upscaler", action="store_true", help="stage the compiled providers and verified local runtimes, never package them")
    arg.add_argument("--review-hf1", type=Path, help="verify original Hf1 and all images in memory")
    arg.add_argument("--lab", help="registered lab id for --stage, including mafia-re-x64-<name>")
    arg.add_argument("--exe", help="select one game executable by filename")
    opt = arg.parse_args()
    if opt.inspect is not None:
        if opt.lab or opt.local_upscaler or opt.review_hf1:
            arg.error("--inspect accepts --exe and --detail")
        try:
            print(json.dumps(discover(opt.inspect, opt.exe, opt.detail, machine=None), indent=2))
        except ValueError as exc:
            arg.error(str(exc))
        return
    if opt.detail:
        arg.error("--detail requires --inspect")
    if (opt.lab or opt.exe) and not opt.stage:
        arg.error("--lab and --exe require --stage")
    if opt.exe and opt.build != X64:
        arg.error("--exe requires the x64 adapter")
    if opt.local_upscaler and not opt.stage:
        arg.error("--local-upscaler requires --stage")
    if opt.review_hf1:
        require(opt.build == X64, "Hf1 needs the x64 adapter")
        reviewed = reviewed_images(opt.review_hf1, Path(config()["labs"]["1.2"]))
        verify_readers(reviewed, X64)
        print("Verified Hf1 functions: " + ", ".join(verify_profile(reviewed["Game.exe"])))
        print(f"Verified {len(reviewed)} Hf1 images, {len(HF1['deltas'])} source deltas")
    files = payload(opt.build)
    path = package(files, opt.build, opt.check)
    if opt.stage:
        if opt.local_upscaler:
            files = with_local_upscaler(files, opt.build)
        stage(destination(config(), opt.build, opt.lab), files, opt.build, opt.exe)
    print(json.dumps({"build": opt.build, "path": str(path.relative_to(ROOT)), "files": sorted(files)}))


if __name__ == "__main__":
    main()
