"""Launcher monitor refresh (#549): Automatic or a chosen rate, passed as SOTC_DISPLAY_HZ."""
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
class DisplayHzTests(unittest.TestCase):
    def env(self, display_hz):
        return launcher.game_environment({**launcher.APP_DEFAULTS, 'display_hz': display_hz})

    def test_default_is_automatic(self):
        self.assertEqual(launcher.APP_DEFAULTS['display_hz'], 'auto')
        self.assertNotIn('SOTC_DISPLAY_HZ', self.env('auto'))

    def test_chosen_rate_reaches_the_game(self):
        for value, _text in launcher.DISPLAY_HZ[1:]:
            self.assertEqual(self.env(value)['SOTC_DISPLAY_HZ'], value)

    def test_rate_used(self):
        self.assertEqual(launcher.display_hz_used('auto', 59.94), 59.94)
        self.assertEqual(launcher.display_hz_used('75', 60.0), 75.0)
        self.assertIsNone(launcher.display_hz_used('auto', None))

    def test_line(self):
        self.assertIn('✓', launcher.refresh_line('auto', 60.0))
        self.assertIn('✓', launcher.refresh_line('59.94', 59.94))
        self.assertNotIn('✓', launcher.refresh_line('75', 75.0))
        # A chosen rate far from the reported one is pointed out; a close one is not.
        self.assertIn('75', launcher.refresh_line('60', 75.0).split('—')[-1])
        self.assertEqual(launcher.refresh_line('60', 59.94).count('—'), 1)
        self.assertEqual(launcher.refresh_line('auto', None), '')


if __name__ == '__main__':
    unittest.main()
