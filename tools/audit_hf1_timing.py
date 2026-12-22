"""Inventory runtime timing candidates in a local Mafia-RE tree. Emits no source text."""
import argparse
import collections
import json
import pathlib
import re
import subprocess

ROOTS = ('game', 'ls3df', 'ijoy', 'rw_data', 'common')
SCORES = {'GAME': 'Game', 'LS3DF': 'LS3DF', 'IJOY': 'IJoy', 'RWDATA': 'rw_data'}
MARK = re.compile(r'^[ \t]*//\s*(?:FUNCTION|STUB):\s+(\w+)\s+(0x[\da-fA-F]+)', re.M)
TOKEN = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'', re.S)
INTERVAL = (r'\b(?:[a-z]\w*_)?(?:time|ms|msec|dt|delta|elapsed|ticks?|'
            r'(?:frame|step|tick|delta|driverTick)Time|time_?step|time_?delta)\b')
SMALL = r'(?<![\d.])[01](?:\.0*)?[ufl]*\b'
COMPARE = r'\s*(?:[<>]=?|[!=]=)\s*'
RULES = {key: re.compile(value, re.I) for key, value in {
    'clock': r'\b(?:GetTimer|NullTimer|GetTickCount\w*|timeGetTime|Sleep|QueryPerformance\w*|GetTime|clock)\s*\(',
    'step': r'\b(?:time_?step|step_?time|delta_?time|frame_?time|time_?delta|elapsed|time_?scale|substeps?|fps|ms|msec|time_?slice)\b',
    'short_interval': (INTERVAL + COMPARE + SMALL + '|' + SMALL + COMPARE + INTERVAL +
                       r'|!\s*' + INTERVAL + r'|\bif\s*\(\s*' + INTERVAL + r'\s*\)' +
                       r'|\b(?:max|min|clamp)\s*\(\s*(?:' + INTERVAL + r'\s*,\s*' + SMALL +
                       '|' + SMALL + r'\s*,\s*' + INTERVAL + ')'),
    'whole_time': (r'(?:\(\s*(?:unsigned\s+)?(?:u?int|dword|long|short)\s*\)|'
                   r'\b(?:static_cast\s*<\s*(?:unsigned\s+)?(?:u?int|long|short)\s*>|'
                   r'u?int|long|short|floorf?|truncf?|roundf?)\s*\()[^;,\n]{0,64}' + INTERVAL),
    'frame_number': r'\b\w*(?:frame_?(?:counter|count|cnt|num|no|id|index)|(?:cnt|num|count|skip|last|curr|next|game|init)_?frames?)\w*\b',
    'visibility': r'\b\w*(?:render_?(?:number|cnt|time)|last_?render|GetRendered|IsRendered)\w*\b',
    'driver_time': r'\b(?:driverTickTime|game_?time|[A-Za-z0-9_]*last_?time|last_?update|anim_?time)\b',
    'random': r'\b(?:\w*rand(?:om)?\w*|rnd\w*)\s*\(',
    'counter': r'(?:\+\+|--)\s*[\w*]|[\w\]]\s*(?:\+\+|--)',
    'constant_step': r'[+-]=\s*[-+]?(?:\d|\.\d)',
    'damping': r'(?:\*=|\*|/=)\s*[-+]?(?:0?\.\d+|1\.\d+)|\b(?:lerp|slerp|damp\w*|smooth\w*)\s*\(',
    'timeline': r'\b\w*(?:timeline|time_line|scale_?time|update_?time|tick\w*|timer\w*)\s*\(',
    'draw': r'\b(?!(?:Get|Is)Rendered\b)\w*(?:render\w*|draw\w*|present\w*|paint\w*)\s*\(',
    'input': r'\b\w*(?:key\w*|joy\w*|mouse\w*|input\w*)\s*\(',
}.items()}
DRAW = re.compile(r'(?:render|draw|paint|present|primitiv|::show|::blit|cbScene|'
                  r'UpdateWeatherSystem|Update(?:Env)?Texture|AddFGroups|ProcessMirror|TestVisibility)', re.I)


def scores(root):
    index, summary = {}, {}
    for module, name in SCORES.items():
        counts = collections.Counter()
        for row in (root / 'docs' / 'progress' / (name + '.txt')).read_text(encoding='utf-8').splitlines():
            if not row.startswith('0x'):
                continue
            address, score, symbol = row.split(None, 2)
            if symbol.startswith('vtable '):
                continue
            status = score if score in ('stub', 'missing') else ('full' if score.startswith('100.00%') else 'partial')
            counts[status] += 1
            index[module, int(address, 16)] = symbol
        summary[module] = dict(counts)
    return index, summary


def scan(path, text, symbols):
    # Markers are navigation hints only. Adjacent inline helpers can share a marker.
    markers = {}
    offset, line = 0, 1
    for m in MARK.finditer(text):
        if m[1] not in SCORES:  # Skip alternate versions on the same definition.
            continue
        line += text.count('\n', offset, m.start())
        offset = m.start()
        markers[line] = (m[1], int(m[2], 16))
    code = TOKEN.sub(lambda m: ' ' + '\n' * m.group().count('\n'), text)
    owner, depth, matches = None, 0, {}
    for line, item in enumerate(code.split('\n'), 1):
        if line in markers:
            owner = markers[line]
        if not item.strip():
            continue
        for kind, rule in RULES.items():
            if kind == 'counter' and re.search(r'\bfor\s*\(', item):
                # Suppress the iteration expression, keep increments in the body.
                item_for_rule = re.sub(r'\bfor\s*\([^\n]*?\)\s*', '', item)
            else:
                item_for_rule = item
            if rule.search(item_for_rule):
                matches.setdefault(owner, {}).setdefault(kind, []).append(line)
        depth += item.count('{') - item.count('}')
        if depth <= 0 and '}' in item:
            owner = None
    for key, sites in matches.items():
        name = symbols.get(key, '') if key else ''
        yield dict(file=path, marker=('%s:%08x' % key) if key else None, symbol=name, sites=sites,
                   draw_review=bool(DRAW.search(name) and sites.keys() & {
                       'clock', 'random', 'frame_number', 'visibility', 'driver_time', 'timeline',
                       'counter', 'constant_step', 'damping', 'input', 'short_interval', 'whole_time'}))


def report(root):
    symbols, coverage = scores(root)
    revision = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=root, text=True).strip()
    candidates, totals, files = [], {}, []
    for tree in ROOTS:
        if not (root / tree).is_dir():
            raise FileNotFoundError(root / tree)
        for f in sorted((root / tree).rglob('*')):
            if f.suffix.lower() not in ('.h', '.c', '.cpp', '.inl', '.hpp', '.cc', '.cxx'):
                continue
            path = f.relative_to(root).as_posix()
            files.append(path)
            group = '/'.join(path.split('/')[:2]) if path.count('/') > 1 else tree
            counts = totals.setdefault(group, collections.Counter())
            counts['files'] += 1
            for record in scan(path, f.read_bytes().decode('latin1'), symbols):
                candidates.append(record)
                for k, lines in record['sites'].items():
                    counts[k] += len(lines)
                counts['draw_review'] += int(record['draw_review'])
    return dict(revision=revision, comparison=coverage, totals=totals, files=files, candidates=candidates)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=pathlib.Path,
                        default=pathlib.Path(__file__).resolve().parents[1] / 're/ext/mafia-re')
    parser.add_argument('--json', action='store_true')
    parser.add_argument('--match', help='list file or symbol regular expression matches')
    parser.add_argument('--draw-review', action='store_true', help='list draw-time candidates')
    parser.add_argument('--kind', choices=RULES)
    args = parser.parse_args()
    result = report(args.root.resolve())
    if args.json:
        print(json.dumps(result, indent=2))
    elif args.match or args.kind or args.draw_review:
        for record in result['candidates']:
            if args.match and not re.search(args.match, record['file'] + ' ' + record['symbol'], re.I):
                continue
            if args.draw_review and not record['draw_review']:
                continue
            if args.kind and args.kind not in record['sites']:
                continue
            print(record['file'], record['symbol'] or record['marker'] or 'unmarked',
                  ' '.join(k + '=' + ','.join(map(str, v)) for k, v in record['sites'].items()
                           if not args.kind or args.kind == k))
    else:
        print(result['revision'], len(result['files']), 'source files')
        print(result['comparison'])
        keys = ['files', *RULES, 'draw_review']
        print('area', *keys)
        all_counts = collections.Counter()
        for group, counts in sorted(result['totals'].items()):
            print(group, *(counts[k] for k in keys))
            all_counts.update(counts)
        print('total', *(all_counts[k] for k in keys))


if __name__ == '__main__':
    main()
