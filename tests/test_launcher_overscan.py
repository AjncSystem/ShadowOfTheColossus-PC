"""Launcher: the FSR 3 overscan (#480, #533) applies with the game's HDR, and says why when not."""
from paths import ROOT
import sys
import unittest

sys.path.insert(0, str(ROOT / 'launcher'))
try:
    import sotc_launcher_win as launcher  # noqa: E402
except ImportError:  # no Tkinter
    launcher = None


@unittest.skipIf(launcher is None, 'launcher not importable')
class OverscanTests(unittest.TestCase):
    def env(self, **values):
        return launcher.game_environment({**launcher.APP_DEFAULTS, 'framegen': 'fsr',
                                          'output_res': '1920x1080', **values})

    def test_on_with_game_hdr(self):
        for upscaler in ('fsr1', 'dlss'):
            env = self.env(upscaler=upscaler, hdr=True)
            self.assertEqual(env.get('SOTC_FG_OVERSCAN'), '1.133333', upscaler)
            self.assertEqual(env['SOTC_OUTPUT_RES'], '2176x1224', upscaler)

    def test_on_with_pro_mode(self):
        """PS4 Pro mode keeps its render sizes: the larger output only, the view opened alone."""
        for upscaler in ('fsr1', 'dlss'):
            env = self.env(upscaler=upscaler, neo=True, hdr=True)
            self.assertEqual(env['SOTC_NEO'], '1', upscaler)
            self.assertEqual(env.get('SOTC_FG_OVERSCAN'), '1.133333', upscaler)
            self.assertEqual(env['SOTC_OUTPUT_RES'], '2176x1224', upscaler)
            self.assertNotIn('SOTC_RENDER_RES', env, upscaler)

    def test_not_used_says_why(self):
        env = self.env(hdr_sdr=True)
        self.assertNotIn('SOTC_FG_OVERSCAN', env)
        self.assertIn('FSR 3 edges setting on but not used', env.get('SOTC_NOTE', ''))


if __name__ == '__main__':
    unittest.main()
