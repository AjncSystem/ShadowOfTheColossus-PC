"""Launcher render sizes: sotc_modes.py only patches multiples of 8 (1600x900 renders at 1536x864)."""
from paths import ROOT
import sys
import unittest

sys.path.insert(0, str(ROOT / 'launcher'))
try:
    import sotc_launcher_win as launcher  # noqa: E402
except ImportError as error:  # no Tkinter
    launcher = None
    REASON = str(error)


@unittest.skipIf(launcher is None, 'launcher not importable')
class RenderSizeTests(unittest.TestCase):
    def test_on_grid_sizes_render_as_they_are(self):
        for size in ('1920x1200', '2560x1440', '3440x1440', '3840x2160'):
            self.assertEqual(launcher.render_size(size), size)

    def test_900p_renders_at_the_same_aspect_on_the_grid(self):
        self.assertEqual(launcher.render_size('1600x900'), '1536x864')
        self.assertEqual(launcher.dlss_render('1600x900', 'dlaa'), '1536x864')

    def test_launcher_sends_the_render_size(self):
        env = launcher.game_environment({**launcher.APP_DEFAULTS, 'output_res': '1600x900'})
        self.assertEqual((env['SOTC_OUTPUT_RES'], env['SOTC_RENDER_RES']), ('1600x900', '1536x864'))

    def test_window_output_leaves_the_size_to_the_loader(self):
        env = launcher.game_environment({**launcher.APP_DEFAULTS, 'output_res': 'window'})
        self.assertEqual((env['SOTC_OUTPUT_RES'], env['SOTC_RENDER_RES']), ('window', 'window'))
        self.assertNotIn('SOTC_RENDER_SCALE', env)
        # PS4 Pro mode stays asked for: the loader turns it off when the window is wider than 16:9.
        env = launcher.game_environment({**launcher.APP_DEFAULTS, 'output_res': 'window', 'neo': True})
        self.assertEqual((env['SOTC_NEO'], env['SOTC_RENDER_RES']), ('1', 'window'))

    @unittest.skipUnless(sys.platform == 'win32', 'DLSS needs Windows')
    def test_window_output_with_dlss_renders_smaller_on_windows(self):
        env = launcher.game_environment({**launcher.APP_DEFAULTS, 'output_res': 'window', 'upscaler': 'dlss',
                                         'dlss_mode': 'performance'})
        self.assertEqual(env['SOTC_RENDER_SCALE'], '2.0')

    @unittest.skipUnless(sys.platform == 'linux', 'checks the Linux fallback')
    def test_window_output_with_windows_upscalers_uses_fsr1_on_linux(self):
        for upscaler in ('dlss', 'fsr4'):
            with self.subTest(upscaler=upscaler):
                env = launcher.game_environment({**launcher.APP_DEFAULTS, 'output_res': 'window',
                                                 'upscaler': upscaler, 'dlss_mode': 'performance'})
                self.assertEqual(env['SOTC_RENDER_RES'], 'window')
                self.assertEqual(env['BB_FSR1'], '1')
                self.assertIsNone(env.get('SOTC_RENDER_SCALE'))
                self.assertIsNone(env.get('SOTC_UPSCALER'))

    def test_window_is_the_first_output_choice(self):
        self.assertEqual(launcher.OUTPUTS[0][0], 'window')


if __name__ == '__main__':
    unittest.main()
