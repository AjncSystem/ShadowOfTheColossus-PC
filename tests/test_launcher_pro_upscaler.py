"""#531: the Graphics tab warns when PS4 Pro mode keeps DLSS / FSR 4 at the Pro render size."""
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
class ProUpscalerWarningTests(unittest.TestCase):
    def test_warns_for_dlss_and_fsr4_with_the_pro_on(self):
        for upscaler in ('dlss', 'fsr4'):
            text = launcher.pro_upscaler_warning(upscaler, True, '2560x1440', 'performance')
            self.assertIn('PS4 Pro', text)

    def test_silent_otherwise(self):
        w = launcher.pro_upscaler_warning
        self.assertEqual(w('fsr1', True, '2560x1440'), '')
        self.assertEqual(w('fsr4', False, '2560x1440', 'performance'), '')
        self.assertEqual(w('dlss', True, '2560x1440', 'dlaa'), '')
        self.assertEqual(w('fsr4', True, '3440x1440', 'performance'), '')  # wide output: Pro off

    def test_settings_and_environment_unchanged(self):
        s = {**launcher.APP_DEFAULTS, 'upscaler': 'fsr4', 'neo': True, 'output_res': '2560x1440'}
        before = dict(s)
        launcher.pro_upscaler_warning(s['upscaler'], s['neo'], s['output_res'])
        self.assertEqual(s, before)
        self.assertEqual(launcher.game_environment(s)['SOTC_NEO'], '1')


if __name__ == '__main__':
    unittest.main()
