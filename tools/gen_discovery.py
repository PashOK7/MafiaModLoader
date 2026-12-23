"""Derive the loader's instruction fingerprints from an authenticated reference.

This is a maintainer tool. Normal builds use the checked-in catalogue. The
generator never reads a target variant and emits no executable bytes. Only
addresses in the reviewed reference profile are used to *teach* the resolver.
"""
import argparse
import bisect
import collections
from dataclasses import dataclass
import json
from pathlib import Path
import re
import struct
import sys

import capstone as cs
from capstone import x86
import pefile

from discovery_tables import CONTINUATIONS, OUT, ROOT, SCALARS, check, sha, walk

ROLES = ("Game", "Scene", "Archive", "Controller")
SEED = 8
MASK32 = (1 << 32) - 1



def tag(data):
    # A cheap bucket key only. Every candidate must pass the entire digest.
    a, b = struct.unpack("<II", data)
    return (((a * 0x9e3779b1) ^ b) * 0x85ebca77 & MASK32)


@dataclass(frozen=True)
class Operand:
    pos: int
    end: int
    target: int
    kind: str
    symbol: str = ""
    absolute: bool = False


@dataclass
class Rule:
    name: str
    role: int
    at: int
    start: int
    flags: list
    result: int
    adjust: int
    size: int
    seed: int
    key: int
    digest: str
    edges: list


class Module:
    def __init__(self, raw, role, x64=True):
        self.role, self.x64 = role, x64
        p = pefile.PE(data=raw, fast_load=True)
        p.parse_data_directories(directories=[0, 1, 3])
        self.base = p.OPTIONAL_HEADER.ImageBase
        check(p.FILE_HEADER.Machine == (0x8664 if x64 else 0x14c), "unexpected reference machine")
        self.mem = p.get_memory_mapped_image()
        self.regions = []
        for s in p.sections:
            kind = "Text" if s.Characteristics & 0x20000000 else (
                "Write" if s.Characteristics & 0x80000000 else "ReadOnly")
            self.regions.append((s.VirtualAddress, s.VirtualAddress + s.Misc_VirtualSize, kind))
        self.functions = {r.struct.BeginAddress: r.struct.EndAddress
                          for r in getattr(p, "DIRECTORY_ENTRY_EXCEPTION", ())} if x64 else {}
        self.starts = sorted(self.functions)
        self.imports = {i.address - self.base: i.name.decode("ascii") if i.name else "#" + str(i.ordinal)
                        for d in getattr(p, "DIRECTORY_ENTRY_IMPORT", ()) for i in d.imports}
        self.exports = {e.name.decode("ascii"): e.address
                        for e in getattr(getattr(p, "DIRECTORY_ENTRY_EXPORT", None), "symbols", ()) if e.name}
        self.dis = cs.Cs(cs.CS_ARCH_X86, cs.CS_MODE_64 if x64 else cs.CS_MODE_32)
        self.dis.detail = True
        self.decoded = {}
        self.extra = {}
        self.bounds = {}
        self.counts = {}

    def owner(self, at):
        j = bisect.bisect_right(self.starts, at) - 1
        if j >= 0:
            start = self.starts[j]
            if at < self.functions[start]:
                return start
        return None

    def before(self, at, distance):
        """Use only known instruction boundaries to get context before a short site."""
        owner = self.owner(at)
        if owner is None or owner == at:
            return at
        if owner not in self.bounds:
            self.bounds[owner] = [i[0] for i in self.dis.disasm_lite(self.mem[owner:self.functions[owner]], owner)]
        starts = self.bounds[owner]
        j = bisect.bisect_left(starts, at)
        if j == len(starts) or starts[j] != at:
            return at
        return starts[bisect.bisect_left(starts, at - distance)]

    def region(self, rva):
        return next((kind for a, b, kind in self.regions if a <= rva < b), None)

    def displacement(self, pos):
        return struct.unpack_from("<i", self.mem, pos)[0]

    def thunk(self, at):
        if self.mem[at:at+2] != b"\xff\x25":
            return None
        slot = (at + 6 if self.x64 else -self.base) + self.displacement(at + 2)
        return self.imports.get(slot)

    def operand(self, pos, end, dest, kind=None):
        target = self.region(dest)
        symbol = ""
        if dest in self.imports:
            target, symbol = "Slot", self.imports[dest]
        elif target == "Text" and self.thunk(dest):
            target, symbol = "Jump", self.thunk(dest)
        elif not dest:
            target = "Origin"
        if kind == "branch" and target not in ("Text", "Jump"):
            return None
        if not target:
            return None
        return Operand(pos, end, dest, target, symbol)

    def switch(self, i, start):
        """Recognize MSVC's image-base indexed case and byte remap tables.
        Hash every case relative to the dispatch instruction, and every
        remapped ordinal. A changed destination invalidates this match.
        """
        if i.id not in (x86.X86_INS_MOV, x86.X86_INS_MOVZX) or i.disp_size != 4 or (
                i.disp <= 0 or self.region(i.disp) != "Text"):
            return None
        mem = next((o.mem for o in i.operands if o.type == x86.X86_OP_MEM and o.mem.index), None)
        if not mem or mem.scale not in (1, 4):
            return None
        preceding = list(self.dis.disasm(self.mem[start:i.address], start))
        if not any(j.id == x86.X86_INS_LEA and j.operands[0].reg == mem.base and
                   j.operands[1].mem.base == x86.X86_REG_RIP and j.address + j.size + j.disp == 0
                   for j in preceding):
            return None
        bounds = [a.operands[1].imm + 1 for a, b in zip(preceding, preceding[1:])
                  if a.id == x86.X86_INS_CMP and a.operands[1].type == x86.X86_OP_IMM and
                  b.id == x86.X86_INS_JA and 0 <= a.operands[1].imm < 4096]
        if not bounds:
            return None
        count = bounds[-1]
        pos = i.address + i.disp_offset
        if mem.scale == 1:
            values = self.mem[i.disp:i.disp+count]
            kind = "Remap"
        else:
            for j in preceding:
                if j.id == x86.X86_INS_MOVZX and self.region(j.disp) == "Text" and any(
                        o.type == x86.X86_OP_MEM and o.mem.base == mem.base and o.mem.index for o in j.operands):
                    count = max(self.mem[j.disp:j.disp+count]) + 1
            targets = struct.unpack_from(f"<{count}I", self.mem, i.disp)
            check(all(self.region(a) == "Text" for a in targets), "non-code case destination")
            values = b"".join(struct.pack("<i", a - pos) for a in targets)
            kind = "Cases"
        return Operand(pos, i.address + i.size, i.disp, kind, f"{count}:{sha(values)}")

    def instruction(self, at):
        if at in self.decoded:
            return self.decoded[at]
        i = next(self.dis.disasm(self.mem[at:at+15], at, count=1), None)
        if not i:
            return None
        end = at + i.size
        op = None
        if i.group(cs.CS_GRP_BRANCH_RELATIVE) and i.imm_size == 4:
            pos = at + i.imm_offset
            dest = end + self.displacement(pos)
            check(dest == i.operands[0].imm, "invalid rel32")
            op = self.operand(pos, end, dest, "branch")
        elif self.x64 and any(m.type == x86.X86_OP_MEM and m.mem.base == x86.X86_REG_RIP for m in i.operands):
            # Some Capstone 5 builds report a 16-bit displacement on a
            # 66-prefixed SIMD load. RIP addressing always uses disp32.
            pos = at + i.disp_offset
            check(pos + 4 <= end and self.displacement(pos) == i.disp, "invalid RIP operand")
            op = self.operand(pos, end, end + i.disp)
        self.decoded[at] = end, op, i.id
        return self.decoded[at]

    def span(self, start, minimum, preferred, stop_at_padding=True, locals_at=()):
        """Stop at alignment padding where possible. A short signature may
        include the next instruction, so decode through its last operand.
        """
        pos, moves = start, []
        while pos < preferred:
            row = self.instruction(pos)
            if not row:
                break
            end, op, opcode = row
            if stop_at_padding and opcode in (x86.X86_INS_NOP, x86.X86_INS_INT3) and pos >= minimum and pos - start >= 20:
                break
            if self.x64 and not op and opcode in (x86.X86_INS_MOV, x86.X86_INS_MOVZX) and any(
                    e.kind == "Origin" for e in moves):
                i = next(self.dis.disasm(self.mem[pos:end], pos, count=1))
                op = self.switch(i, start)
            if pos in locals_at:
                i = next(self.dis.disasm(self.mem[pos:end], pos, count=1))
                check(not op and i.id == x86.X86_INS_LEA and i.operands[1].mem.base == x86.X86_REG_RBP
                      and i.disp_size == 1 and i.disp < 0 and not i.disp % 8, "expected a local filename")
                op = Operand(pos + i.disp_offset, end, -1, "Local")
            if op:
                moves.append(op)
                moves.extend(self.extra.get(pos, ()))
            pos = end
            if stop_at_padding and opcode == x86.X86_INS_RET and pos >= minimum and pos - start >= 24:
                break
        if pos < minimum or self.region(pos - 1) != "Text":
            return None
        # Branches internal to a window must retain their exact displacement.
        moves = [o for o in moves if not (o.kind == "Text" and not o.absolute and start <= o.target < pos)]
        pattern = bytearray(self.mem[start:pos])
        fixed = []
        cur = start
        for o in moves:
            width = 1 if o.kind == "Local" else 4
            check(cur <= o.pos and o.pos + width <= pos, "overlapping operands")
            if cur != o.pos:
                fixed.append((cur - start, self.mem[cur:o.pos]))
            pattern[o.pos-start:o.pos-start+width] = bytes(width)
            cur = o.pos + width
        if cur != pos:
            fixed.append((cur - start, self.mem[cur:pos]))
        if not fixed:
            return None
        off, needle = max(fixed, key=lambda x: len(x[1]))
        if len(needle) < SEED or sum(len(s) for _, s in fixed) < 16:
            return None
        if not self.unique(start, pos, off, needle, fixed):
            return None
        best = 1 << 30
        for delta, fragment in sorted(fixed, key=lambda x: -len(x[1])):
            for i in range(len(fragment) - SEED + 1):
                key = fragment[i:i+SEED]
                if key not in self.counts:
                    self.counts[key] = self.mem.count(key)
                if self.counts[key] < best:
                    best, seed = self.counts[key], delta + i
                if best == 1:
                    break
            if best == 1:
                break
        return pos - start, seed, tag(pattern[seed:seed+SEED]), sha(pattern), moves

    def unique(self, start, end, off, needle, fixed):
        for lo, hi, kind in self.regions:
            if kind != "Text":
                continue
            cur = lo
            while True:
                k = self.mem.find(needle, cur, hi)
                if k < 0:
                    break
                cur = k + 1
                where = k - off
                if where == start or where < lo or where + end - start > hi:
                    continue
                if all(self.mem.startswith(s, where+d) for d, s in fixed):
                    return False
        return True

    def code(self, name, at, length):
        check(self.region(at) == "Text", f"non-executable site {name}")
        flags = []
        if at in self.functions:
            flags.append("Entry")
        elif self.owner(at) is not None:
            flags.append("Inside")
        if self.thunk(at):
            op = self.instruction(at)[1]
            check(op and op.kind == "Slot", "invalid import jump")
            return Rule(name, self.role, at, at, ["ImportJump"], 0, 0, 6, 0, 0, "", [op])
        for before, after in ((0, 96), (36, 76), (0, 112), (100, 160), (0, 288), (0, 512), (0, 1024)):
            start = self.before(at, before)
            # If no preceding context was found, keep the full forward window.
            end = max(start + before + after, at + length)
            result = self.span(start, at + length, end, stop_at_padding=after < 112)
            if result:
                return Rule(name, self.role, at, start, flags, at - start, 0, *result)
        raise ValueError(f"{name} has no unique instruction window at {at:#x}")

    def traffic(self, name, at, model_open):
        # The producer and consumer can move relative to one another when
        # an intervening short branch expands. Both must name the same local.
        lines = list(self.dis.disasm(self.mem[self.owner(at):at+128], self.owner(at)))
        local = [i for i in lines if i.id == x86.X86_INS_LEA and i.operands[1].mem.base == x86.X86_REG_RBP]
        use = next(i for i in local if i.address >= at and i.operands[0].reg == x86.X86_REG_R8)
        prior = [i for i in local if i.address < at and i.disp == use.disp]
        a, b = prior[-2:]
        check((a.operands[0].reg, b.operands[0].reg) == (x86.X86_REG_RCX, x86.X86_REG_RDX), "traffic producer")
        call = next(i for i in lines if i.address > use.address and i.id == x86.X86_INS_CALL)
        check(call.operands[0].imm == model_open, "traffic model call")
        producer = next(i for i in lines if i.address > b.address and i.id == x86.X86_INS_CALL)
        for key, site, begin, end, loc in (
                ("proof.trafficName", a.address, a.address, producer.address + producer.size, (a.address, b.address)),
                (name, at, self.before(at, 7), call.address + call.size, (use.address,))):
            match = self.span(begin, end, end, locals_at=loc)
            check(match, f"invalid filename context {key}")
            yield Rule(key, self.role, site, begin, ["Inside"], site - begin, 0, *match)

    def references(self, wanted):
        """Find candidate operands. Every selected reference is decoded again
        and must reproduce the target before its context can be fingerprinted.
        """
        hits = collections.defaultdict(list)
        for lo, hi, kind in self.regions:
            if kind != "Text":
                continue
            for pos in range(lo + 1, hi - 3):
                if self.mem[pos - 1] & 0xc7 != 5:
                    continue
                dest = pos + 4 + self.displacement(pos)
                for tail in (0, 1, 2, 4):
                    if dest + tail in wanted:
                        hits[dest + tail].append((pos, tail))
        return hits

    def witnesses(self, name, at, add, hits):
        found = []
        for pos, tail in hits:
            if any(abs(pos - r.start) < 64 for r in found):
                continue
            for start in range(max(pos + 4 + tail - 15, 0), pos):
                row = self.instruction(start)
                if not row:
                    continue
                end, op, _ = row
                if not op or op.pos != pos or end != pos + 4 + tail or op.target != at + add:
                    continue
                left = start
                match = self.span(left, end, left + 64)
                if not match:
                    left = self.before(start, 36)
                    match = self.span(left, end, left + 96)
                if not match:
                    break
                edge = next((j for j, o in enumerate(match[-1]) if o.pos == pos), None)
                if edge is None:
                    break
                found.append(Rule(name, self.role, at, left, ["Capture"], edge, -add, *match))
                break
            if len(found) == 2:
                break
        check(found, f"no instruction reference for {name} at {at:#x}")
        return found



def continuations(modules, rows):
    named = {r.name: r for r in rows}
    pairs = []
    for key, target in CONTINUATIONS.items():
        first = named["pacing." + key]
        p = modules[first.role]
        if isinstance(target, str):
            last = named["pacing." + target]
        else:
            anchor, count, opcode = target
            start = named["pacing." + anchor]
            check(first.role == start.role and first.at <= start.at, "unexpected splice anchor")
            body = list(p.dis.disasm_lite(p.mem[start.at:start.at+1024], start.at, count=count))
            check(len(body) == count and body[-1][2] == opcode, f"unexpected instruction ending {key}")
            last = p.code("proof.resume." + key, body[-1][0] + body[-1][1], 16)
            rows.append(last)
        check(first.role == last.role and first.at + 5 <= last.at and p.owner(first.at) is not None
              and p.owner(first.at) == p.owner(last.at), f"unexpected resumption point for {key}")
        pairs.append((first.name, last.name))
    return pairs


def hf1(folder):
    raw = (ROOT / "ports/toiko-hf1.json").read_bytes().replace(b"\r\n", b"\n")
    profile = json.loads(raw)
    modules = []
    for j, name in enumerate(("Game.exe", "LS3DF.dll", "rw_data.dll", "IJoy.dll")):
        data = (folder / name).read_bytes()
        check(sha(data) == profile["images"][name], f"expected the reviewed reference for {name}")
        modules.append(Module(data, j))
    result = []
    scalars = {k: j for j, keys in SCALARS.items() for k in keys.split()}
    referenced = set()
    globals_by_role = collections.defaultdict(list)
    for name, at, prefix in walk(profile):
        if prefix is not None:
            match = [p for p in modules if p.mem.startswith(prefix, at)]
            check(len(match) == 1, f"ambiguous reference image for {name}")
            check(12 <= len(prefix) <= 64, f"invalid prefix for {name}")
            if name == "loadLookup.actorFrames.traffic":
                result.extend(match[0].traffic(name, at, int(profile["resources"]["open"][0], 0)))
            else:
                result.append(match[0].code(name, at, len(prefix)))
            continue
        key = re.sub(r"\.\d+$", "", name)
        if key in ("ogg.imports", "ogg.slots", "loadLookup.archives.openEnd", "saves.levelRead", "saves.levelWrite"):
            continue  # Derived from imports and the actual RUNTIME_FUNCTION.
        if key not in scalars:
            check(at < 0x5000 or name in ("world.money", "world.shown"), f"unclassified field {name}")
            continue
        referenced.add(key)
        j = scalars[key]
        p = modules[j]
        if p.region(at) == "Text":
            result.append(p.code(name, at, 1))
        else:
            # S_camera_params records are referenced via the field at +8.
            bias = 8 if name == "nativeCamera.records" else 0
            globals_by_role[j].append((name, at, bias))
    check(referenced == set(scalars), "missing scalar anchors " + str(set(scalars) - referenced))
    for j, targets in globals_by_role.items():
        p = modules[j]
        refs = p.references({at + bias for name, at, bias in targets})
        for name, at, bias in targets:
            result.extend(p.witnesses(name, at, bias, refs[at + bias]))
    # Match the actual serialization and deserialization of freeLevel. It
    # belongs to the save manager even when a menu no longer checks it.
    for name in ("levelRead", "levelWrite"):
        result.append(modules[0].code("proof." + name, int(profile["saves"][name], 0), 15))
    for row in result:
        if row.name.startswith("ogg."):
            row.flags.append("Optional")
    return sha(raw), result, continuations(modules, result)


def emit(label, profile_hash, rows, resumes=()):
    # Numeric ids express identity, never an address. Aliases get the same
    # id. A reference to another named site has to land on that same site.
    probes, edges = [], []
    ids = {}
    for r in rows:
        ids.setdefault((r.role, r.at), len(ids) + 1)
    for r in rows:
        first = len(edges)
        for e in r.edges:
            link = ids.get((r.role, e.target), 0)
            tail = e.end - e.pos - (1 if e.kind == "Local" else 4)
            check(0 <= tail <= 8 and 0 <= e.pos - r.start < 2048, "bad operand width")
            symbol = json.dumps(e.symbol) if e.symbol else "nullptr"
            mode = ", true" if e.absolute else ""
            edges.append(f"    {{{e.pos - r.start}, {tail}, {e.kind}, {link}, {symbol}{mode}}},")
        flags = " | ".join(r.flags) or "0"
        probes.append(f'    {{"{r.name}", {ROLES[r.role]}, {flags}, {ids[r.role, r.at]}, '
                      f'{r.result}, {r.adjust}, {r.size}, {r.seed}, 0x{r.key:08x}u, '
                      f'{first}, {len(r.edges)}, "{r.digest}"}},')
    check(len(edges) < 65536 and len(ids) < 65536, "catalogue too large")
    return "\n".join([
        "// Generated by tools/gen_discovery.py. Instruction digests and operand metadata only.",
        f'constexpr char {label}Source[] = "{profile_hash}";',
        f"constexpr Edge {label}Edges[] = {{", *edges, "};",
        f"constexpr Probe {label}Probes[] = {{", *probes, "};",
        *([f"constexpr Resume {label}Resumes[] = {{",
           *(f'    {{"{start}", "{end}"}},' for start, end in resumes), "};"] if resumes else []), "",
    ])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, required=True, help="directory with reviewed Hf1 images")
    parser.add_argument("--check", action="store_true", help="compare against the committed catalogue")
    args = parser.parse_args()
    text = emit("hf1", *hf1(args.reference))
    if args.check:
        check((OUT / "hf1.inc").read_text(encoding="ascii") == text, "outdated Hf1 catalogue")
        print("Verified the Hf1 instruction catalogue")
    else:
        sys.stdout.write(text)


if __name__ == "__main__":
    main()
