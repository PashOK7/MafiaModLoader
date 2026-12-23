"""Build the retail instruction catalogues from local, reviewed SDK inputs.

The four source digests guard against teaching from a patched installation.
They are not part of runtime identification. No game bytes are emitted.
"""
import argparse
import bisect
from dataclasses import replace
from pathlib import Path
import struct
import sys

import capstone as cs
import pefile
from capstone import x86

from discovery_tables import HEADER, OUT, check, layout, members, sha
from gen_discovery import Module, Rule, emit

SOURCES = {
    12: ("71a445c90cacc28bca6c4cde3468d65012bafab8bef9e0a9ae8f3d5299b30730",
         "e211c85009440d6c032f2074d79184f074a9a046574648745c2594b4cef178a6"),
    10: ("9f3c6ee5c0c5629a076cd22fb777c0ea0b889f1be3e093780a357a7025ed3dda",
         "fbbe56c594d91e7076ed727c25b00f727260b3ea1400063a408a4d366b385604"),
}
MODULES = ("Game.exe", "LS3DF.dll")


class Intel32(Module):
    def __init__(self, raw, role):
        super().__init__(raw, role, False)
        pe = pefile.PE(data=raw, fast_load=True)
        pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_BASERELOC"]])
        self.relocations = sorted(e.rva for group in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", ())
                                  for e in group.entries if e.type == pefile.RELOCATION_TYPE["IMAGE_REL_BASED_HIGHLOW"])
        # Retail images have no AMD64 unwind directory. Start code probes
        # at reviewed entry points. For a data witness also require a
        # decoded reference to exactly the selected operand.
        self.boundaries = []
        self.segments = []
        self.dis.skipdata = True
        for a, b, kind in self.regions:
            if kind != "Text":
                continue
            self.segments.append((a, b))
            self.boundaries.extend(i[0] for i in self.dis.disasm_lite(self.mem[a:b], a))
        self.dis.skipdata = False

    def span(self, start, *args, **kwargs):
        result = super().span(start, *args, **kwargs)
        if result and self.relocations:
            # Decoding can cross a jump table embedded in .text. Reject the
            # window if even one relocated word would survive in the digest.
            first = bisect.bisect_left(self.relocations, start - 3)
            last = bisect.bisect_left(self.relocations, start + result[0])
            if self.relocations[first:last] != [op.pos for op in result[-1] if op.absolute]:
                return None
        return result

    def before(self, at, distance):
        first = bisect.bisect_left(self.boundaries, at - distance)
        if first < len(self.boundaries) and self.boundaries[first] <= at:
            return self.boundaries[first]
        return at

    def instruction(self, at):
        if at in self.decoded:
            return self.decoded[at]
        i = next(self.dis.disasm(self.mem[at:at+15], at, count=1), None)
        if not i:
            return None
        end = at + i.size
        parts = []
        if i.group(cs.CS_GRP_BRANCH_RELATIVE) and i.imm_size == 4:
            pos = at + i.imm_offset
            dest = end + self.displacement(pos)
            op = self.operand(pos, end, dest, "branch")
            if op:
                parts.append(op)
        else:
            offsets = []
            # A single store can carry both the address of a global and
            # the address of a vtable. Preserve object and stack offsets.
            disp_end = i.imm_offset or i.size
            if (i.disp_offset and i.disp_offset + 4 == disp_end and
                any(m.type == x86.X86_OP_MEM and m.mem.base not in (x86.X86_REG_ESP, x86.X86_REG_EBP)
                    for m in i.operands)):
                offsets.append(i.disp_offset)
            if (i.imm_offset and i.imm_offset + 4 == i.size and
                any(m.type == x86.X86_OP_IMM for m in i.operands)):
                offsets.append(i.imm_offset)
            for offset in offsets:
                pos = at + offset
                dest = (self.displacement(pos) & 0xffffffff) - self.base
                if self.region(dest):
                    op = self.operand(pos, end, dest)
                    if op:
                        parts.append(replace(op, absolute=True))
        self.decoded[at] = end, parts[0] if parts else None, i.id
        if len(parts) > 1:
            self.extra[at] = parts[1:]
        return self.decoded[at]

    def references32(self, at, bias):
        needle = struct.pack("<I", self.base + at + bias)
        for a, b in self.segments:
            while True:
                pos = self.mem.find(needle, a, b)
                if pos < 0:
                    break
                a = pos + 1
                start = self.boundaries[bisect.bisect_right(self.boundaries, pos) - 1]
                row = self.instruction(start)
                if not row:
                    continue
                op = next((o for o in [row[1], *self.extra.get(start, ())] if o and o.pos == pos), None)
                if op and op.absolute and op.target == at + bias:
                    yield start, op

    def data(self, name, at, bias):
        found = []
        for start, op in self.references32(at, bias):
            if any(abs(op.pos - r.start) < 70 for r in found):
                continue
            for before, after in ((0, 64), (48, 52), (0, 128), (96, 112), (180, 128),
                                  (0, 256), (256, 96), (0, 384), (0, 512), (480, 128)):
                left = self.before(start, before)
                match = self.span(left, op.end, start + after, stop_at_padding=after < 112)
                if not match:
                    continue
                edge = next((j for j, o in enumerate(match[-1])
                             if o.pos == op.pos and o.target == at + bias and o.absolute), None)
                if edge is None:
                    continue
                found.append(Rule(name, self.role, at, left, ["Capture"], edge, -bias, *match))
                break
            if len(found) == 2:
                break
        check(found, f"no instruction reference for {name} at {at:#x}")
        return found



def rules(header, folder, abi, role):
    raw = (folder / MODULES[role]).read_bytes()
    check(sha(raw) == SOURCES[abi][role], f"expected reviewed {abi} {MODULES[role]}")
    image = Intel32(raw, role)
    rows = []
    for name, value in layout(header, abi, role).items():
        if not value:
            continue
        at = value if role else value - image.base
        if image.region(at) == "Text":
            rows.append(image.code(name, at, 1))
        else:
            # Both language readers address the Lang record at its start.
            # The two-letter suffix is the field at +4.
            rows.extend(image.data(name, at, -4 if name == "menuLang" else 0))
    return rows



def catalogue(header, folders):
    sections = []
    for abi, folder in folders.items():
        for role, name in enumerate(("Game", "Scene")):
            data = rules(header, folder, abi, role)
            source = sha(str(layout(header, abi, role)).encode())
            sections.append(emit(f"retail{name}{abi}", source, data).replace("tools/gen_discovery.py", "tools/gen_retail.py"))
    return "\n".join(sections)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--retail12", type=Path)
    parser.add_argument("--retail10", type=Path)
    parser.add_argument("--members", action="store_true", help="generate the field list from the SDK alone")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    header = HEADER.read_text(encoding="utf-8")
    outputs = {"retail_members.inc": members(header)}
    if not args.members:
        if not args.retail12 or not args.retail10:
            parser.error("supply both reviewed folders or select --members")
        outputs["retail.inc"] = catalogue(header, {12: args.retail12, 10: args.retail10})
    if args.check:
        for path, text in outputs.items():
            check((OUT / path).read_text(encoding="ascii") == text, f"outdated {path}")
            print(f"Verified {path}")
    else:
        sys.stdout.write(outputs["retail_members.inc" if args.members else "retail.inc"])


if __name__ == "__main__":
    main()
