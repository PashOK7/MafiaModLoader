"""The offline survey must keep inline code, version markers and source coordinates."""
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'tools'))
import audit_hf1_timing as audit


class Inventory(unittest.TestCase):
    def test_markers_and_trivia(self):
        symbols = {('LS3DF', 0x1234): 'Engine::Render'}
        src = '''/* nothing
        advance++; Sleep(1);
        */
        // FUNCTION: LS3DF 0x1234
        // FUNCTION: LS3DF11 0x99
        void Engine::Render() {
            const char *test = "GetTimer(0, 0)"; // timeGetTime()
            if (n == driverTickTime) return;
            for (int i=0; i!=10; ++i) {
                if (rand()) level *= .93f;
            }
        }
        inline void pending() { ++game_frames; }
        '''
        render, inline = audit.scan('path.h', src, symbols)
        self.assertEqual(render['marker'], 'LS3DF:00001234')
        self.assertTrue(render['draw_review'])
        self.assertEqual(render['sites'], {'draw': [6], 'driver_time': [8], 'random': [10], 'damping': [10]})
        self.assertIsNone(inline['marker'])
        self.assertEqual(inline['sites']['counter'], [13])
        self.assertEqual(inline['sites']['frame_number'], [13])

    def test_zero_guards_and_rounding(self):
        src = '''if (time < 1u) time = 1;
            if (!delta_time || disabled) return;
            if (0 != driverTickTime) advance();
            if (ms) step();
            dt = std::max(1.0f, dt);
            ms = clamp(ms, 1, 83);
            if (time > 16 || total > 1 || phase == 0) return;
            auto a = (uint)(1000 * time);
            auto b = static_cast<unsigned int>(tickTime);
            auto c = int(frame_time * scale);
            auto d = floorf(dt);
            // if (time == 0) return;
        '''
        item, = audit.scan('path.cpp', src, {})
        self.assertEqual(item['sites']['short_interval'], [1, 2, 3, 4, 5, 6])
        self.assertEqual(item['sites']['whole_time'], [8, 9, 10, 11])

    def test_visibility_and_weather(self):
        symbols = {('LS3DF', 0xa): 'Scene::m_UpdateWeatherSystem'}
        rows = list(audit.scan('scene.cpp',
                               '// FUNCTION: LS3DF 0xa\nvoid f() {\n if (GetRendered()) phase += .01f;\n}\n',
                               symbols))
        self.assertEqual(len(rows), 1)
        self.assertTrue(rows[0]['draw_review'])
        self.assertEqual(rows[0]['sites'], {'visibility': [3], 'constant_step': [3]})


if __name__ == '__main__':
    unittest.main(verbosity=2)
