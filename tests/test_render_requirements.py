"""Missing live test dependencies must be identified before changing settings."""
import unittest
from game import test_render_controls as render


class RenderRequirements(unittest.TestCase):
    def test_water_required_before_writing(self):
        class Disabled:
            def call(self, method):
                if method != 'mods.list':
                    raise AssertionError(method)
                return [{'id': 'river_water', 'loaded': False}, {'id': 'atmosphere', 'loaded': True}]
        with self.assertRaisesRegex(RuntimeError, 'river_water at startup'):
            render.test_render_controls(Disabled())
        mods = [{'id': 'river_water', 'loaded': True}]
        self.assertEqual(render.render_fixtures({'mods': mods}), mods)

    def test_current_and_legacy_water_layouts(self):
        def layout(*keys):
            return {'settings': {'sections': [{'controls': [{'key': k} for k in keys]}]}}
        legacy = {'settings': {'controls': [{'key': 'foam'}]}}
        self.assertEqual(render.material_slider(legacy), ('foam', 2))
        self.assertEqual(render.material_slider(layout('foam')), ('foam', 2))
        current = layout('wave_speed', 'wave_height', 'reflection_strength')
        self.assertEqual(render.material_slider(current), ('reflection_strength', 1))
        with self.assertRaisesRegex(RuntimeError, 'unrecognized river_water'):
            render.material_slider(layout('wave_speed', 'wave_height'))

    def test_world_state_required_even_when_fog_disabled(self):
        with self.assertRaisesRegex(RuntimeError, 'gfx.state=off'):
            render.world_fog({'state': 'off'})
        self.assertFalse(render.world_fog({'world': {'fog': {'on': False}}})['on'])


if __name__ == '__main__':
    unittest.main()
