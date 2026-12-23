"""Importing saves never loses the ones in use: the game's own folder, and its .bak, as the source."""
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT / 'launcher'), str(ROOT / 'scripts')]
try:
    import sotc_launcher_win as launcher
except Exception:  # noqa: BLE001 - no Tk / Pillow here
    launcher = None


@unittest.skipIf(launcher is None, 'launcher not importable')
class ImportSaves(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.data = Path(temp.name)
        self.target = self.data / 'savedata' / '1' / launcher.GAME_ID
        self.bak = self.target.with_name(self.target.name + '.bak')
        self.save(self.target, 'current')

    def save(self, folder, text):
        (folder / 'SAVE0' / 'sce_sys').mkdir(parents=True)
        (folder / 'SAVE0' / 'sce_sys' / 'param.sfo').write_bytes(b'x')
        (folder / 'SAVE0' / 'USR-DATA').write_text(text)

    def read(self, folder):
        return (folder / 'SAVE0' / 'USR-DATA').read_text()

    def window(self, chosen=None):
        window = launcher.Launcher.__new__(launcher.Launcher)
        window.messagebox = mock.Mock()
        window.messagebox.askyesno.return_value = True
        window.filedialog = types.SimpleNamespace(askdirectory=lambda **_k: str(chosen))
        values = {'game_dir': '', 'user_dir': str(self.data)}
        window.var = lambda name: types.SimpleNamespace(get=lambda: values[name])
        window.refresh_saves = window.refresh_status = lambda: None
        return window

    def test_the_folder_in_use_is_left_alone(self):
        window = self.window(self.target)
        window.import_save_folders(window.find_saves(self.target))
        window.import_save()
        window.copy_save(self.target)
        self.assertEqual(self.read(self.target), 'current')

    def test_the_bak_copy_can_be_restored(self):
        self.save(self.bak, 'good copy')
        self.window(self.bak).import_save()
        self.assertEqual(self.read(self.target), 'good copy')
        self.assertEqual(self.read(self.bak), 'current')

    def test_another_folder_replaces_and_backs_up(self):
        self.save(self.data / 'other', 'other')
        window = self.window()
        window.import_save_folders(window.find_saves(self.data / 'other'))
        self.assertEqual(self.read(self.target), 'other')
        self.assertEqual(len(list((self.data / 'backups').glob('*.zip'))), 1)

    def test_a_failed_copy_changes_nothing(self):
        self.save(self.data / 'other', 'other')
        with mock.patch.object(launcher.shutil, 'copytree', side_effect=OSError('disk full')):
            with self.assertRaises(OSError):
                launcher.swap_in_saves(self.data / 'other', self.target)
            with self.assertRaises(OSError):
                launcher.replace_folder(self.data / 'other' / 'SAVE0', self.target / 'SAVE0')
        self.assertEqual(self.read(self.target), 'current')


if __name__ == '__main__':
    unittest.main()
