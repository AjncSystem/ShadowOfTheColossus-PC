"""The launcher's update offer: download and install where the launcher can replace itself (the
frozen Windows launcher, an AppImage), only the release page when it runs from the sources."""
from paths import ROOT
from pathlib import Path
import sys
import types
import unittest
import unittest.mock

sys.path.insert(0, str(ROOT / 'launcher'))
try:
    import sotc_launcher_win as launcher  # noqa: E402
except ImportError:  # no Tkinter
    launcher = None

RELEASE = {'version': '99.0', 'notes': 'notes', 'page': 'https://example.invalid/release'}


@unittest.skipIf(launcher is None, 'launcher not importable')
class OfferUpdateTests(unittest.TestCase):
    def offer(self, frozen, appimage):
        """Runs offer_update on a stand-in window whose dialog answers yes; returns whether it
        installed the release and whether it opened the release page."""
        window = types.SimpleNamespace(updating=True, app={}, messagebox=unittest.mock.Mock(),
                                       refresh_status=unittest.mock.Mock(),
                                       install_update=unittest.mock.Mock())
        window.messagebox.askyesno.return_value = True
        with unittest.mock.patch.object(sys, 'frozen', frozen, create=True), \
                unittest.mock.patch.object(launcher.sotc_update, 'running_appimage', return_value=appimage), \
                unittest.mock.patch.object(launcher, 'open_external') as open_external:
            launcher.Launcher.offer_update(window, RELEASE, None, True)
        return window.install_update.called, open_external.called

    def test_appimage_installs(self):
        self.assertEqual(self.offer(False, Path('/games/SotC.AppImage')), (True, False))

    def test_frozen_installs(self):
        self.assertEqual(self.offer(True, None), (True, False))

    def test_sources_open_the_page(self):
        self.assertEqual(self.offer(False, None), (False, True))


if __name__ == '__main__':
    unittest.main()
