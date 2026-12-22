"""Offline SDK audit against both configured retail labs and a local VC6-pdb build.

llvm-pdbutil pretty uses DIA on Windows. PDB addresses refer to the locally
compiled image only. Never copy them into the retail game tables.
"""
import argparse
from collections import defaultdict, Counter
import json
from pathlib import Path
import re
import struct
import subprocess

from check_builds import Img
import kb_mafia_re as src
import kb_structs as kb

ROOT = src.ROOT
REPORT = ROOT / 're/mafia-re-audit.local.json'
PRODUCTS = {'game.exe': 'game/Game.exe', 'ls3df.dll': 'ls3df/LS3DF.dll'}


def symbols(binary):
    pdb = binary.with_suffix('.pdb')
    raw = binary.read_bytes()
    db = pdb.read_bytes()
    pe = Img(binary).pe
    pe.parse_data_directories(directories=[6])
    records = [raw[e.struct.PointerToRawData:][:e.struct.SizeOfData]
               for e in pe.DIRECTORY_ENTRY_DEBUG if e.struct.Type == 2]
    if len(records) != 1 or not records[0].startswith(b'NB10') or pe.FILE_HEADER.Machine != 0x14C:
        raise ValueError(f'{binary} requires an x86 VC6-pdb build')
    signature, age = struct.unpack_from('<II', records[0], 8)

    def pretty(*flags):
        text = subprocess.check_output(['llvm-pdbutil', 'pretty', *flags, str(pdb)],
                                       encoding='utf-8', errors='replace')
        if not (re.search(r'Guid:\s*\{%08X-' % signature, text, re.I) and
                re.search(r'Age:\s*%d\b' % age, text)):
            raise ValueError(f'{pdb} does not match {binary}')
        return text
    funcs = pretty('-module-syms', '-sym-types=funcs')
    names = defaultdict(dict)
    for rva, sig in re.findall(r'^ +func \[0x([\da-fA-F]+)[^\]]*\] (.+)$', funcs, re.M):
        sig = re.sub(r'^\(\w+\)\s*', '', sig)
        key, _, _ = sig.partition('(')
        key = re.sub(r'\s*([<>,*&])\s*', r'\1', key.strip())
        key = re.split(r'[\s*&](?![^<]*>)', key)[-1]
        names[key][rva] = sig
    fields, sizes = kb.sdk_rows()
    wanted = {r[0] for r in fields} | set(sizes) | {'S_shoot', 'I3D_model', 'C_animations_machine_de_luxe'}
    types = pretty('-classes', '-class-definitions=layout', '-include-types=^(' + '|'.join(sorted(wanted)) + ')$')
    if binary.read_bytes() != raw or pdb.read_bytes() != db:
        raise RuntimeError('Local build changed while reading symbols')
    hashes = {'binary': src.digest(raw), 'pdb': src.digest(db)}
    return names, layouts(types), hashes


def layouts(text):
    result = {}
    for name, size, body in re.findall(r'^    (?:struct|class) (\S+) \[sizeof = (\d+)\]\s*(?::[^{]*)?\{'
                                       r'\n(.*?)^    \}', text, re.M | re.S):
        members = []
        for indent, kind, off, width, decl in re.findall(
                r'^( +)(data|base) \+0x(\w+) \[sizeof=(\d+)\] (.+)$', body, re.M):
            members.append((int(off, 16), int(width), len(indent), kind, decl))
        result[name] = (int(size), members)
    return result


def layout_checks(classes):
    fields, sizes = kb.sdk_rows()
    rows, totals = [], []
    scalar = {'i32': 4, 'u32': 4, 'ptr': 4, 'str': 4, 'f32': 4, 'u16': 2, 'u8': 1}
    scalar.update({k: x[0] for k, x in classes.items()})
    for name, pair in sizes.items():
        n = classes.get('S_shoot' if name == 'S_shot' else name, (None,))[0]
        totals.append(dict(type=name, sdk12=pair[0], sdk10=pair[1], pdb12=n, match=n == pair[0] and n is not None))
    for cls, off, ten, field, typ, source, key in fields:
        owner = 'I3D_model' if (cls, field) == ('I3D_frame', 'model_file') else cls
        if owner == 'S_shot':
            owner = 'S_shoot'
        size, members = classes.get(owner, (0, []))
        typ0 = typ.split(':')[0]
        base = typ0.split('[')[0]
        extent = int(typ0.split('[')[1][:-1]) if '[' in typ0 else 1
        width = scalar.get(base, 0) * extent
        matches = sorted((m for m in members if m[0] == off), key=lambda m: m[2])
        status = 'unresolved'
        detail = []
        if off is not None and width and off + width <= size:
            if matches:
                start, n, depth, kind, decl = matches[0]
                detail = [decl]
                # SDK byte anchors identify only the beginning of these two aggregates.
                if key in ('humanParts', 'humanActs') and width == 1 and n > 1:
                    status = 'byte-anchor'
                if n == width:
                    status = 'start' if depth == 6 else 'nested'
                    if base in ('ptr', 'str') and '*' not in decl:
                        status = 'type-review'
                    if base == 'str' and not re.search(r'\bchar\s*\*', decl):
                        status = 'type-review'
                elif n < width and extent > 1:
                    end = start + n
                    for pos, length, level, _, label in members:
                        if level == depth and pos == end and end < off + width:
                            end += length
                            detail.append(label)
                    if end == off + width:
                        status = 'adjacent'
            else:
                for pos, length, depth, kind, decl in members:
                    if depth == 6 and pos < off and off + width <= pos + length and re.search(r'\[\d+\]$', decl):
                        if (off - pos) % width == 0:
                            status = 'array-element'
                            detail = [decl]
        rows.append(dict(owner=cls, field=field, sdk12=off, sdk10=ten, type=typ, width=width, source=source,
                         key=key, pdb_owner=owner, pdb_fields=detail, evidence=status))
    return rows, totals


def stack_returns(img, addr, size):
    """Reachable, in-range near returns. Do not decode switch data as instructions."""
    if not addr or size <= 0:
        return []
    start = addr - img.base
    data = img.at(start, size)
    work, seen, values = [0], set(), set()
    while work:
        offset = work.pop()
        if offset in seen or not 0 <= offset < len(data):
            continue
        for insn in img.md.disasm(data[offset:], addr + offset):
            pos = insn.address - addr
            if pos in seen:
                break
            seen.add(pos)
            if insn.mnemonic == 'ret':
                values.add(int(insn.op_str or '0', 0))
                break
            if insn.mnemonic.startswith(('j', 'loop')):
                if insn.op_str.startswith('0x'):
                    work.append(int(insn.op_str, 16) - addr)
                if insn.mnemonic == 'jmp':
                    break
            if insn.mnemonic in ('int3', 'ud2', 'retf', 'hlt'):
                break
    return sorted(values)


def functions(mod, entries, names, images):
    bounds = [{int(r['start'], 16): int(r['size'], 16) for r in
               src.csv_rows(ROOT / 'knowledge' / mod / f'bounds{suffix}.csv')} for suffix in ('', '_10')]
    for r in entries:
        if not r['sdk']:
            continue
        key = re.sub(r'\s+', '', r['name'].partition('(')[0])
        variants = names.get(key, {})
        for field in r['sdk']:
            addresses = (r['va'], field['va10'])
            pops = [stack_returns(image, va, bound.get(va, 0)) for image, va, bound in zip(images, addresses, bounds)]
            comparison = 'no-pair' if not all(pops) else 'same' if pops[0] == pops[1] else 'review'
            if field['field'] in ('menuFocusUp', 'menuFocusDown', 'menuFocusPrev', 'menuFocusNext') and pops == [[4], [8]]:
                comparison = 'separate-focus-abi'
            yield dict(field=field['field'], name=r['name'], va12=r['va'], va10=field['va10'],
                       twin10=r.get('va10'), score=r['score'], locations=r['locations'],
                       local_candidates=[dict(rva=int(k, 16), signature=v) for k, v in sorted(variants.items())],
                       ret12=pops[0], ret10=pops[1], comparison=comparison)


def run(build):
    index = src.build()
    labs = json.loads((ROOT / 'mml.config.json').read_text(encoding='utf-8-sig'))['labs']
    report = dict(revision=index['revision'], modules={})
    classes = {}
    for mod, product in PRODUCTS.items():
        names, defs, hashes = symbols(build / product)
        for name, layout in defs.items():
            if name in classes and classes[name][0] != layout[0]:
                raise ValueError(f'{name} size differs between local PDBs')
            classes.setdefault(name, layout)
        images = [Img(Path(labs[b]) / mod) for b in ('1.2', '1.0')]
        rows = list(functions(mod, index['modules'][mod], names, images))
        report['modules'][mod] = dict(local=hashes, fields=rows)
        print(mod, len(rows), 'SDK functions,', sum(len(r['local_candidates']) == 1 for r in rows),
              'unique name matches, retail ret sizes', dict(Counter(r['comparison'] for r in rows)))
        for row in rows:
            if row['comparison'] == 'review':
                print('REVIEW', row['field'], row['ret12'], row['ret10'])
    rows, sizes = layout_checks(classes)
    report.update(fields=rows, sizes=sizes)
    print('SDK fields', len(rows), dict(Counter(r['evidence'] for r in rows)))
    print('SDK sizes', sum(r['match'] for r in sizes), '/', len(sizes))
    for row in sizes + rows:
        if row.get('match') is False or row.get('evidence') in ('unresolved', 'type-review'):
            print('REVIEW', row)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, default=ROOT / 'build/mafia-re-symbols')
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    old = REPORT.read_bytes() if REPORT.exists() else None
    report = run(args.build)
    if args.check:
        if not old or json.loads(old) != report:
            raise SystemExit('Local SDK audit is missing or out of date')
    else:
        src.save(REPORT, report, src.digest(old) if old is not None else None)
    print(REPORT)


if __name__ == '__main__':
    main()
