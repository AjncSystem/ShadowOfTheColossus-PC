"""Closing the launcher during a game: it stays until the game's log and saves backup are done (#564)."""
from paths import ROOT
import queue
import sys
import unittest
from unittest import mock

sys.path.insert(0, str(ROOT / 'launcher'))
try:
    import sotc_launcher_win as launcher  # noqa: E402
except ImportError as error:  # no Tkinter
    launcher = None
    REASON = str(error)


@unittest.skipIf(launcher is None, 'launcher not importable')
class CloseTests(unittest.TestCase):
    def window(self, process):
        w = mock.MagicMock()
        w.process, w.closing = process, False
        w.output, w.ui_calls = queue.Queue(), queue.Queue()
        w.output.put((0,))
        return w

    def test_no_game_leaves_at_once(self):
        w = self.window(None)
        launcher.Launcher.close(w)
        w.root.destroy.assert_called_once()

    def test_game_running_waits_for_its_end(self):
        w = self.window(mock.Mock())
        launcher.Launcher.close(w)
        w.root.withdraw.assert_called_once()
        w.root.destroy.assert_not_called()
        w.exit_backup.side_effect = lambda: w.root.destroy.assert_not_called()
        launcher.Launcher.drain_output(w)
        w.exit_backup.assert_called_once()
        w.root.destroy.assert_called_once()
        w.root.after.assert_not_called()

    def test_game_ending_with_the_window_open_keeps_it(self):
        w = self.window(mock.Mock())
        launcher.Launcher.drain_output(w)
        w.root.destroy.assert_not_called()

    def test_option_is_gone(self):
        self.assertNotIn('close_on_play', (ROOT / 'launcher/sotc_launcher_win.py').read_text(encoding='utf-8'))


if __name__ == '__main__':
    unittest.main()
