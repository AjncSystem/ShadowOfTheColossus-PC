"""Settings of older versions: the newest default wins (load_settings, DEFAULT_UPGRADES)."""
from paths import ROOT
import json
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


@unittest.skipIf(launcher is None, 'launcher not importable')
class UpgradeTests(unittest.TestCase):
    def load(self, saved, running='0.81.3', ini=None):
        with tempfile.TemporaryDirectory() as tmp:
            config = Path(tmp) / 'launcher_settings.json'
            if saved is not None:
                config.write_text(json.dumps(saved), encoding='utf-8')
            with mock.patch.multiple(launcher, CONFIG_FILE=config, LEGACY_CONFIG_FILE=Path(tmp) / 'none',
                                     VERSION=running, settings_file=lambda: config,
                                     clear_shader_cache_after_update=lambda s: None,
                                     ini_settings=lambda: dict(ini or {})):
                return launcher.load_settings()

    def test_fast_readbacks_end_off(self):
        for version in (None, '0.60', '0.71', '0.72', '0.80.2', '0.81', '0.81.1', '0.81.2'):
            for running in ('0.81.2', '0.81.3') if version != '0.81.2' and version != '0.81.1' else ('0.81.3',):
                saved = {'fps_mode': '30', 'rb_hot': True}
                if version:
                    saved['settings_version'] = version
                settings = self.load(saved, running)
                self.assertFalse(settings['rb_hot'], (version, running))
                self.assertEqual(settings['settings_version'], running)

    def test_dynamic_fps_ends_off(self):
        self.assertFalse(self.load({'fps_mode': '60'})['fps_dynamic'])

    def test_sotc_ini_without_settings(self):
        self.assertFalse(self.load(None, ini={'fps_mode': '30'})['rb_hot'])

    def test_players_choice_stays(self):
        saved = {'fps_mode': '30', 'rb_hot': True, 'settings_version': '0.81.3'}
        self.assertTrue(self.load(saved)['rb_hot'])

    def test_future_entry_waits_for_its_version(self):
        saved = {'fps_mode': '30', 'rb_hot': True, 'settings_version': '0.81.2'}
        self.assertTrue(self.load(saved, running='0.81.2')['rb_hot'])


if __name__ == '__main__':
    unittest.main()
