"""The page tracker's table reserved by several threads at once (tests/test_page_table.cpp)."""
from paths import ROOT
import os
import subprocess
import unittest

SUFFIX = '.exe' if os.name == 'nt' else ''
FOUND = [p for p in (ROOT / d / f'page-table-test{SUFFIX}' for d in ('out/gpu', 'out/gpu-fork', 'out')) if p.is_file()]


@unittest.skipUnless(FOUND, 'build page-table-test first')
class PageTableTests(unittest.TestCase):
    def test_concurrent_reserve_keeps_every_count(self):
        exe = max(FOUND, key=lambda p: p.stat().st_mtime)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
