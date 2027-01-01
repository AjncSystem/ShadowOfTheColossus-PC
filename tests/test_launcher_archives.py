"""The check of the game's .psarc archives before it starts (#570). Made-up archives only."""
from paths import ROOT
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(ROOT / 'launcher'))
sys.path.insert(0, str(ROOT / 'scripts'))
import sotc_archives  # noqa: E402
try:
    import sotc_launcher_win as launcher  # noqa: E402
except ImportError:  # no Tkinter
    launcher = None

BLOCK = 65536


def archive(files):
    """files: for each file, (its length, the stored size of each of its blocks; 0 = a whole one)."""
    entries, sizes, data = b'', b'', 0
    table = 32 + 30 * len(files) + 2 * sum(len(blocks) for _length, blocks in files)
    first = 0
    for length, blocks in files:
        entries += bytes(16) + struct.pack('>I', first) + length.to_bytes(5, 'big') + (table + data).to_bytes(5, 'big')
        sizes += b''.join(struct.pack('>H', size) for size in blocks)
        data += sum(size or min(BLOCK, length - i * BLOCK) for i, size in enumerate(blocks))
        first += len(blocks)
    header = struct.pack('>4sI4sIIIII', b'PSAR', 0x10004, b'zlib', table, 30, len(files), BLOCK, 12)
    return header + entries + sizes + bytes(data)


WHOLE = archive([(100, [40]), (BLOCK * 2 + 10, [0, 900, 0]), (0, []), (BLOCK, [0])])


class ArchiveTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.game = Path(folder.name) / 'CUSA08809'
        self.game.mkdir()
        sotc_archives._CHECKED.clear()

    def fill(self, **other):
        for name in sotc_archives.EU_ARCHIVES:
            data = other.get(name.split('.')[0], WHOLE)
            if data is not None:
                (self.game / name).write_bytes(data)

    def problems(self, title='CUSA08809'):
        return [(path.name, kind) for path, kind, _have, _want in sotc_archives.archive_problems(self.game, title)]

    def test_expected_size_is_the_real_one(self):
        self.fill()
        self.assertEqual(sotc_archives.expected_size(self.game / 'pak0.psarc'), len(WHOLE))
        self.assertEqual(self.problems(), [])

    def test_short_archives(self):
        for cut in (1, 900, len(WHOLE) - 200, len(WHOLE) - 40):  # the last two: inside the table
            self.fill(pakN=WHOLE[:-cut])
            sotc_archives._CHECKED.clear()
            self.assertEqual(self.problems(), [('pakN.psarc', 'short')], cut)

    def test_damaged_archives(self):
        for data in (b'', bytes(5000), b'PSAR' + bytes(5000), WHOLE[:12] + b'\xff' * 16 + WHOLE[28:]):
            self.fill(pak1=data)
            sotc_archives._CHECKED.clear()
            self.assertEqual(self.problems(), [('pak1.psarc', 'damaged')])

    def test_missing_archive(self):
        self.fill(pakN=None)
        self.assertEqual(self.problems(), [('pakN.psarc', 'missing')])
        self.assertEqual(self.problems('CUSA08034'), [])  # we do not know the list of the US dump

    def test_unpacked_dump_is_not_reported(self):
        self.assertEqual(self.problems(), [])

    def test_update_takes_the_place_of_the_game_s(self):
        self.fill(cachedFiles=WHOLE[:-5])
        update = self.game.with_name('CUSA08809-patch')
        update.mkdir()
        (update / 'cachedfiles.psarc').write_bytes(WHOLE)
        self.assertEqual(self.problems(), [])
        (update / 'cachedfiles.psarc').write_bytes(WHOLE[:-5])
        self.assertEqual(self.problems(), [('cachedfiles.psarc', 'short')])

    def test_copied_again(self):
        self.fill(pakN=WHOLE[:-5])
        self.assertEqual(len(self.problems()), 1)
        (self.game / 'pakN.psarc').write_bytes(WHOLE)
        self.assertEqual(self.problems(), [])


@unittest.skipIf(launcher is None, 'launcher not importable')
class WarningTests(unittest.TestCase):
    def start(self, text, answer):
        window = mock.MagicMock()
        window.process, window.updating, window.app = None, False, {'game_dir': 'x'}
        window.messagebox.askyesno.return_value = answer
        with mock.patch.object(launcher, 'archives_text', return_value=text), \
                mock.patch.object(launcher, 'game_info', return_value=('CUSA08809', '01.01')), \
                mock.patch.object(launcher, 'free_commit_gb', return_value=None), \
                mock.patch.object(launcher, 'write_key_bindings'), \
                mock.patch.object(launcher, 'game_environment', side_effect=OSError('stop here')):
            launcher.Launcher.play(window)
        return window

    def test_asks_only_when_something_is_wrong(self):
        window = self.start('', False)
        window.messagebox.askyesno.assert_not_called()
        window.set_log.assert_called_once()

    def test_no_keeps_the_game_closed(self):
        window = self.start('pakN.psarc: incomplete', False)
        self.assertIn('pakN.psarc', window.messagebox.askyesno.call_args[0][1])
        window.set_log.assert_not_called()

    def test_yes_starts_it_anyway_and_notes_it(self):
        window = self.start('pakN.psarc: incomplete', True)
        window.set_log.assert_called_once()
        self.assertEqual(window.archive_note, 'pakN.psarc: incomplete')
        self.assertEqual(launcher.archive_log_lines(window.archive_note), 'Game archive problem: pakN.psarc: incomplete\n')


if __name__ == '__main__':
    unittest.main()
