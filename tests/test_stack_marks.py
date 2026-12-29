"""Which GPU marks are dropped when a guest stack ends (tests/test_stack_marks.cpp)."""
from paths import ROOT
import os
import subprocess
import unittest

SUFFIX = '.exe' if os.name == 'nt' else ''
FOUND = [p for p in (ROOT / d / f'stack-marks-test{SUFFIX}' for d in ('out/gpu', 'out/gpu-fork', 'out')) if p.is_file()]


@unittest.skipUnless(FOUND, 'build stack-marks-test first')
class StackMarksTests(unittest.TestCase):
    def test_cases(self):
        exe = max(FOUND, key=lambda p: p.stat().st_mtime)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
