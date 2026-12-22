"""Offline Mafia-RE source index and MCP checks. No game is launched."""
import json
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from kb_mafia_re import scan, progress, INDEX, SOURCE, digest
from mcp_smoke import Client


def marks(text):
    return [x[-1] for x in scan('test.cpp', text)]


class Parser(unittest.TestCase):
    def test_bounds(self):
        a, b = marks('''// FUNCTION: GAME 0x1000
void run() {
    /* } */ if (true) { puts("}"); } // }
    const char c = '{';
}
// FUNCTION: GAME 0x1100
void stop() {}
''')
        self.assertEqual(a['span'], [2, 5])
        self.assertEqual(b['span'], [7, 7])

    def test_no_borrowed_code(self):
        a, b, c, d = marks('''// FUNCTION: GAME 0x12
// ?folded
// SYNTHETIC: GAME 0x13
// FUNCTION: GAME 0x14
void later();
// FUNCTION: GAME 0x15
void later() {}
''')
        for loc in a, b, c:
            self.assertNotIn('span', loc)
        self.assertEqual(d['span'], [7, 7])
        self.assertNotIn('span', marks('// FUNCTION: GAME 0x12\nvoid bad(){\n// FUNCTION: GAME 0x13\nvoid other() {}}')[0])

    def test_shared_and_versioned(self):
        items = marks('''// FUNCTION: LS3DF 0x10001111
// FUNCTION: LS3DF11 0x10001234
// FUNCTION: GAME 0x401222
void run() {
#if ENGINE_VERSION >= 3950
    if (yes) {
#else
    if (other) {
#endif
    }
}
''')
        self.assertEqual([i['span'] for i in items], [[4, 11], [4, 11]])

    def test_progress(self):
        p = progress('0x400100  100.00%* fn\n0x401234  missing   Unknown FUNCTION')
        self.assertEqual(p[0x400100]['score'], '100.00%*')
        self.assertEqual(p[0x401234]['score'], 'missing')
        with self.assertRaises(ValueError):
            progress('0x400100 1.00% foo\n0x400100 1.00% bar')


@unittest.skipUnless(INDEX.is_file(), 'optional local map not generated')
class LiveIndex(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.index = json.loads(INDEX.read_bytes())
        cls.c = Client()

    @classmethod
    def tearDownClass(cls):
        cls.c.close()

    def test_files_and_spans(self):
        for name, expected in self.index['files'].items():
            self.assertEqual(digest((SOURCE / name).read_bytes()), expected, name)
        for module, rows in self.index['modules'].items():
            self.assertEqual([r['va'] for r in rows], sorted({r['va'] for r in rows}), module)
            for r in rows:
                for loc in r['locations']:
                    if 'span' in loc:
                        self.assertLess(loc['line'], loc['span'][0])
                        self.assertLessEqual(loc['span'][0], loc['span'][1])

    def test_all_sdk_addresses(self):
        counts = [0, 0]
        for module, rows in self.index['modules'].items():
            for r in rows:
                for s in r['sdk']:
                    for i, (build, va) in enumerate((('1.2', r['va']), ('1.0', s['va10']))):
                        if not va or (i and not s['start10'] and 'va10' not in r):
                            continue
                        ok, text = self.c.tool('kb_function', {'build': build, 'key': hex(va), 'code': False})
                        self.assertTrue(ok, text)
                        out = json.loads(text)
                        self.assertEqual(out['module'], module)
                        self.assertEqual(out['address'], f'{va:08X}')
                        self.assertEqual(out['mafia_re']['address'], f"{r['va']:08X}")
                        self.assertIn(s['field'], out['mafia_re']['sdk'])
                        self.assertNotIn('code', out['mafia_re'])
                        if i:
                            self.assertIn('reference_only', out['mafia_re'])
                            self.assertNotIn('callers', out)
                        counts[i] += 1
        self.assertTrue(all(counts), counts)
        print('SDK addresses checked, 1.2 and 1.0', counts)

    def test_query(self):
        for args in [dict(key='game+20b2'), dict(key='cacheTick'), dict(key='5A85C2', build='1.0')]:
            ok, text = self.c.tool('kb_function', {**args, 'max_lines': 3})
            self.assertTrue(ok, text)
            self.assertIn('--- Mafia-RE 1.2', text)
            self.assertIn('"remaining_lines"', text)
            if args.get('build') == '1.0':
                self.assertNotIn('--- MafiaReverse', text)
        for key in ('ls3d+FFFFFFFF', 'game+FFFFFFFF', '0xFFFFFFFFFFFFFFFF'):
            self.assertFalse(self.c.tool('kb_function', {'key': key})[0])
        ok, text = self.c.tool('kb_search', dict(query='cacheTick', limit=1))
        self.assertTrue(ok, text)
        self.assertEqual(json.loads(text)['mafia_re']['matches'][0]['address'], '004020B0')
        ok, text = self.c.tool('kb_search', dict(query='GAMEF_FAR_BLOCKS', source_text=True, limit=1))
        self.assertTrue(ok, text)
        self.assertEqual(len(json.loads(text)['mafia_re']['text']['matches']), 1)


if __name__ == '__main__':
    unittest.main()
