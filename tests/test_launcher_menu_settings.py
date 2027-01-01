"""What the game's menu (F1) saves survives the launcher writing the settings file (#574)."""
from paths import ROOT
import json
import re
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(ROOT / 'launcher'))
try:
    import sotc_launcher_win as launcher  # noqa: E402
except ImportError as error:  # no Tkinter
    launcher = None
    REASON = str(error)

OVERLAY = (ROOT / 'gpu/shim/bbport_overlay.cpp').read_text(encoding='utf-8')


@unittest.skipIf(launcher is None, 'launcher not importable')
class MenuSettingsTests(unittest.TestCase):
    def collect(self, file, app, **widgets):
        """The settings file after the launcher, open since before the game, saves again."""
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'launcher_settings.json'
            if file is not None:
                path.write_text(json.dumps(file), encoding='utf-8')
            window = mock.Mock(app=dict(app), MENU_KEYS=launcher.Launcher.MENU_KEYS)
            window.vars = {key: mock.Mock(get=mock.Mock(return_value=value)) for key, value in widgets.items()}
            with mock.patch.multiple(launcher, CONFIG_DIR=Path(folder), CONFIG_FILE=path, _SETTINGS_FILE=path):
                launcher.Launcher.collect(window)
            return json.loads(path.read_text(encoding='utf-8'))

    def test_choice_made_in_the_game_is_kept(self):
        for app in ({}, {'trophy_sound': 'high'}):
            self.assertEqual(self.collect({'trophy_sound': 'off'}, app)['trophy_sound'], 'off')

    def test_the_launcher_s_own_settings_still_win(self):
        self.assertEqual(self.collect({'volume': '100', 'trophy_sound': 'low'}, {}, volume='200'),
                         {'volume': '200', 'trophy_sound': 'low'})

    def test_no_file_or_no_choice_yet(self):
        self.assertEqual(self.collect(None, {'a': 1}), {'a': 1})
        self.assertEqual(self.collect({}, {'a': 1}), {'a': 1})

    def test_every_setting_the_menu_saves_is_known(self):
        saved = set(re.findall(r'SaveLauncherSetting\("(\w+)"', OVERLAY))
        self.assertIn('trophy_sound', saved)
        self.assertEqual(saved - set(launcher.Launcher.LIVE_KEYS) - set(launcher.Launcher.MENU_KEYS), set())


if __name__ == '__main__':
    unittest.main()
