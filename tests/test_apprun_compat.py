# SPDX-License-Identifier: GPL-2.0-or-later
"""packaging/linux/AppRun: the bundled libstdc++/libgcc_s go first in LD_LIBRARY_PATH only when the
host's copy is older or missing (the block between the compat-libs markers, run on its own)."""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
APPRUN = ROOT / 'packaging' / 'linux' / 'AppRun'


def compat_block():
    text = APPRUN.read_text(encoding='utf-8')
    match = re.search(r'# >>> compat-libs.*?\n(.*?)# <<< compat-libs', text, re.S)
    if not match:
        raise AssertionError('compat-libs markers not found in AppRun')
    return match.group(1)


@unittest.skipUnless(sys.platform.startswith('linux') and shutil.which('bash'), 'bash on Linux')
class AppRunCompatTests(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix='sotc_apprun_'))
        self.addCleanup(shutil.rmtree, self.tmp)
        self.app = self.tmp / 'app'
        self.host = self.tmp / 'host'
        self.host.mkdir()

    @staticmethod
    def fake(path, *versions):
        """A stand-in library: only the symbol version strings matter to AppRun."""
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(b'\0ELF\0' + b'\0'.join(v.encode() for v in versions) + b'\0')

    def bundle(self, glibcxx='GLIBCXX_3.4.33', gcc='GCC_14.0.0'):
        self.fake(self.app / 'lib/compat-libstdc++/libstdc++.so.6', 'GLIBCXX_3.4.30', glibcxx)
        self.fake(self.app / 'lib/compat-libgcc_s/libgcc_s.so.1', 'GCC_3.0', gcc)

    def run_block(self, ld_library_path=None):
        env = {'PATH': os.environ.get('PATH', '/usr/bin:/bin'), 'APP': str(self.app),
               'SOTC_HOST_LIB_DIRS': str(self.host)}
        if ld_library_path is not None:
            env['LD_LIBRARY_PATH'] = ld_library_path
        script = 'set -uo pipefail\n' + compat_block() + 'printf "%s" "${LD_LIBRARY_PATH:-}"\n'
        result = subprocess.run(['bash', '-c', script], env=env, capture_output=True, text=True,
                                timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        return [p for p in result.stdout.split(':') if p]

    def test_older_host_libstdcxx_uses_bundled(self):
        self.bundle()
        self.fake(self.host / 'libstdc++.so.6', 'GLIBCXX_3.4.30', 'GLIBCXX_3.4.32')
        self.fake(self.host / 'libgcc_s.so.1', 'GCC_3.0', 'GCC_14.0.0')
        self.assertEqual(self.run_block(), [str(self.app / 'lib/compat-libstdc++')])

    def test_newer_host_keeps_host_copies(self):
        self.bundle()
        self.fake(self.host / 'libstdc++.so.6', 'GLIBCXX_3.4.33', 'GLIBCXX_3.4.36')
        self.fake(self.host / 'libgcc_s.so.1', 'GCC_3.0', 'GCC_15.1.0')
        self.assertEqual(self.run_block(), [])

    def test_same_version_keeps_host_copies(self):
        self.bundle()
        self.fake(self.host / 'libstdc++.so.6', 'GLIBCXX_3.4.33')
        self.fake(self.host / 'libgcc_s.so.1', 'GCC_14.0.0')
        self.assertEqual(self.run_block(), [])

    def test_missing_host_copies_use_bundled(self):
        self.bundle()
        self.assertEqual(self.run_block(), [str(self.app / 'lib/compat-libstdc++'),
                                            str(self.app / 'lib/compat-libgcc_s')])

    def test_numeric_not_lexical_comparison(self):
        # 3.4.9 < 3.4.33 although "9" > "3" as text.
        self.bundle()
        self.fake(self.host / 'libstdc++.so.6', 'GLIBCXX_3.4.9')
        self.fake(self.host / 'libgcc_s.so.1', 'GCC_14.0.0')
        self.assertEqual(self.run_block(), [str(self.app / 'lib/compat-libstdc++')])

    def test_existing_library_path_is_kept_after(self):
        self.bundle()
        self.fake(self.host / 'libgcc_s.so.1', 'GCC_14.0.0')
        self.assertEqual(self.run_block('/opt/x'), [str(self.app / 'lib/compat-libstdc++'), '/opt/x'])

    def test_no_bundled_copies_changes_nothing(self):
        self.assertEqual(self.run_block('/opt/x'), ['/opt/x'])


if __name__ == '__main__':
    unittest.main()
