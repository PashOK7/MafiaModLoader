"""Build the optional, machine-local Mafia-RE source map. See knowledge/README.md.

Index the existing checkout only. No downloads, executable imports from the checkout,
changes to shared KB names, or standalone copies of upstream source.
"""
import argparse
import collections
import csv
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 're/ext/mafia-re'
INDEX = ROOT / 're/mafia-re.local.json'
MODULES = {'GAME': ('game.exe', 'Game', 'Exe', 0), 'LS3DF': ('ls3df.dll', 'LS3DF', 'Ls3d', 0x10000000)}
MARKER = re.compile(r'^\s*//\s*(FUNCTION|GLOBAL|LIBRARY|SYNTHETIC|TEMPLATE|VTABLE|STUB):\s*(GAME|LS3DF)\s+(0x[\da-fA-F]+)\b')
ANY_MARKER = re.compile(r'^\s*//\s*(\w+):\s*(\w+)\s+0x[\da-fA-F]+\b')
# One output line per input line. Braces inside comments and literals never count.
NO_CODE = re.compile(r'''//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*' ''', re.S | re.X)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def git(source, *args):
    return subprocess.check_output(['git', '-C', str(source), '--no-optional-locks', *args]).decode('utf-8').strip()


def inventory(source):
    revision = git(source, 'rev-parse', 'HEAD')
    if not re.fullmatch(r'[0-9a-f]{40}', revision):
        raise ValueError('Expected a Mafia-RE Git checkout')
    files = git(source, 'ls-files', '-z').rstrip('\0').split('\0')
    paths = [f for f in files if Path(f).suffix.lower() in ('.cpp', '.h', '.hpp', '.c', '.inl', '.inc')]
    if not paths or git(source, 'status', '--porcelain', '--untracked-files=no', '--ignore-submodules=all'):
        raise ValueError('Expected clean tracked Mafia-RE sources. Keep local edits separate from the reference checkout.')
    return revision, paths


def body(lines, clean, marker):
    """Return one-based inclusive body range including declaration, or no range.

    Adjacent same-build markers and compiler-generated names often have no definition
    here. Never consume the following function as their body.
    """
    start = None
    depth = 0
    target = MARKER.match(lines[marker])[2]
    branches = []
    for j in range(marker + 1, len(lines)):
        code = clean[j].strip()
        another = ANY_MARKER.match(lines[j])
        if another and another[1] == 'FUNCTION' and (depth or another[2] == target):
            return None
        if depth and code.startswith('#'):
            # Multiple engine versions may each open the same loop. Require the
            # branches to rejoin at the same nesting depth before continuing.
            if code.startswith('#if'):
                branches.append([depth, None])
            elif branches and code.startswith(('#else', '#elif', '#endif')):
                entry, end = branches[-1]
                if end is not None and depth != end:
                    return None
                if code.startswith('#endif'):
                    branches.pop()
                else:
                    branches[-1][1] = depth
                    depth = entry
            continue
        if not depth:
            if another and another[1] != 'FUNCTION':
                return None
            if not code:
                if lines[j].lstrip().startswith(('// ?', '// _', '// $')):
                    return None
                continue
            if code.startswith('#'):
                if code.startswith(('#if', '#else', '#elif', '#endif')):
                    continue
                return None
            if start is None:
                start = j
            if j - start > 24:
                return None
        for ch in code:
            if ch == '{':
                if not depth and '(' not in ' '.join(clean[start:j + 1]).split('{')[0]:
                    return None
                depth += 1
            elif ch == '}':
                depth -= 1
                if depth == 0 and not branches:
                    return [start + 1, j + 1]
                if depth <= 0:
                    return None
            elif ch == ';' and not depth:
                return None
    return None


def scan(path, text):
    clean = NO_CODE.sub(lambda m: '\n' * m[0].count('\n'), text).split('\n')
    lines = text.split('\n')
    for i, line in enumerate(lines):
        m = MARKER.match(line)
        if not m:
            continue
        kind, mod, addr = m.groups()
        loc = {'file': path, 'line': i + 1, 'kind': kind}
        if kind == 'FUNCTION':
            span = body(lines, clean, i)
            if span:
                loc['span'] = span
        if kind in ('GLOBAL', 'LIBRARY', 'VTABLE') and i + 1 < len(lines):
            label = lines[i + 1].strip()
            if not ANY_MARKER.match(label):
                loc['label'] = label.removeprefix('//').strip()[:180]
        yield mod, int(addr, 16), loc


def progress(text):
    result = {}
    for line in text.splitlines():
        if not line.startswith('0x'):
            continue
        addr, score, name = line.split(None, 2)
        va = int(addr, 16)
        if va in result or not re.fullmatch(r'(?:\d+(?:\.\d+)?%\*?|missing|stub)', score):
            raise ValueError('Unexpected upstream progress entry ' + line)
        result[va] = {'name': name, 'score': score}
    if not result:
        raise ValueError('No upstream progress entries')
    return result


def csv_rows(path):
    with path.open(encoding='utf-8-sig', newline='') as f:
        return list(csv.DictReader(f))


def join_sdk(kb, var, base):
    import check_builds
    header = (ROOT / 'sdk/include/mml/game/game_build.h').read_text(encoding='utf-8')
    fields = check_builds.struct_fields(header, var + 'Build')
    current, older = (check_builds.table(header, 'k' + var + v, fields) for v in ('12', '10'))
    bounds = {int(r['start'], 16) for r in csv_rows(kb / 'bounds.csv')}
    bounds10 = {int(r['start'], 16) for r in csv_rows(kb / 'bounds_10.csv')}
    result = collections.defaultdict(list)
    for key, addr in current.items():
        if isinstance(addr, int) and addr and addr + base in bounds:
            ten = older[key] + base if older[key] else None
            result[addr + base].append({'field': key, 'va10': ten, 'start10': ten in bounds10})
    return result


def build(source=SOURCE):
    revision, paths = inventory(source)
    data = {'format': 1, 'revision': revision, 'files': {}, 'modules': {}}
    entries = collections.defaultdict(lambda: collections.defaultdict(list))
    for path in paths:
        file = source / path
        if not file.resolve().is_relative_to(source.resolve()):
            raise ValueError('Path outside source root')
        raw = file.read_bytes()
        data['files'][path] = digest(raw)
        for mod, addr, loc in scan(path, raw.decode('utf-8-sig', 'replace').replace('\r\n', '\n')):
            entries[mod][addr].append(loc)
    for mod, (name, title, var, base) in MODULES.items():
        kb = ROOT / 'knowledge' / name
        scores = progress((source / 'docs/progress' / (title + '.txt')).read_text(encoding='utf-8'))
        sdk = join_sdk(kb, var, base)
        twins = {int(r['va12'], 16): r for r in csv_rows(kb / 'twins_10.csv')}
        records = []
        for va in sorted(set(entries[mod]) | set(scores) | set(sdk)):
            locs = entries[mod][va]
            info = scores.get(va, {})
            label = info.get('name') or next((x['label'] for x in locs if x.get('label')), '')
            record = {'va': va, 'name': label, 'score': info.get('score'), 'locations': locs, 'sdk': sdk.get(va, [])}
            twin = twins.get(va)
            if twin:
                va10 = int(twin['va10'], 16)
                if any(s['va10'] and s['va10'] != va10 for s in record['sdk']):
                    raise ValueError(f'{name} {va:08X}: SDK and twin addresses disagree')
                record.update(va10=va10, how=twin['how'], confidence=twin.get('score') or None)
            records.append(record)
        data['modules'][name] = records
    if inventory(source) != (revision, paths):
        raise ValueError('Mafia-RE changed while indexing')
    return data


def save(path, data, expected):
    path.parent.mkdir(exist_ok=True, parents=True)
    with tempfile.NamedTemporaryFile(mode='w', dir=path.parent, encoding='utf-8', delete=False) as out:
        temp = Path(out.name)
        json.dump(data, out, ensure_ascii=False, separators=(',', ':'))
    try:
        if (digest(path.read_bytes()) if path.exists() else None) != expected:
            raise RuntimeError(f'{path} changed during generation')
        os.replace(temp, path)
    finally:
        temp.unlink(missing_ok=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--check', action='store_true', help='compare against the local index without writing')
    args = p.parse_args()
    original = INDEX.read_bytes() if INDEX.exists() else None
    data = build()
    print(data['revision'], len(data['files']), 'files')
    for mod, rows in data['modules'].items():
        print(mod, len(rows), 'addresses,', sum(bool(r['score']) for r in rows), 'progress entries,',
              sum(any('span' in x for x in r['locations']) for r in rows), 'with function bodies,',
              sum(bool(r['va10']) for r in rows if 'va10' in r), 'twins,',
              sum(len(r['sdk']) for r in rows), 'SDK fields')
    if args.check:
        if original is None or json.loads(original) != data:
            raise SystemExit('Run python tools/kb_mafia_re.py to refresh the local index')
    else:
        save(INDEX, data, digest(original) if original is not None else None)
    print('OK', INDEX)


if __name__ == '__main__':
    main()
