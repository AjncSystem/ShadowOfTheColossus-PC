"""The launcher finds bb-gpu-capabilities by the platform's name (#544: --play on Linux looked
for the Windows .exe and never learned the card's video memory)."""
from paths import ROOT
import sys
import tempfile
import unittest
import unittest.mock
from pathlib import Path

sys.path.insert(0, str(ROOT / 'launcher'))
try:
    import sotc_launcher_win as launcher  # noqa: E402
except ImportError:  # no Tkinter
    launcher = None


@unittest.skipIf(launcher is None, 'launcher not importable')
class GpuCapabilitiesExeTests(unittest.TestCase):
    def find(self, windows, place):
        with tempfile.TemporaryDirectory() as folder:
            port = Path(folder)
            name = 'bb-gpu-capabilities.exe' if windows else 'bb-gpu-capabilities'
            if place:
                (port / place).mkdir()
                (port / place / name).write_bytes(b'')
            with unittest.mock.patch.object(launcher, 'IS_WINDOWS', windows), \
                    unittest.mock.patch.object(launcher, 'PORT_DIR', port):
                return launcher.gpu_capabilities_exe().relative_to(port).as_posix()

    def test_linux_package(self):
        self.assertEqual(self.find(False, 'bin'), 'bin/bb-gpu-capabilities')

    def test_linux_build(self):
        self.assertEqual(self.find(False, 'out'), 'out/bb-gpu-capabilities')

    def test_windows_package(self):
        self.assertEqual(self.find(True, 'bin'), 'bin/bb-gpu-capabilities.exe')


if __name__ == '__main__':
    unittest.main()
