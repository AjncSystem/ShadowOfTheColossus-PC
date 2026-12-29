"""SOTC_MARK_HISTORY: tools/mark_report.py, and the reports of the C++ class when mark-history-test is built."""
from paths import ROOT
import os
import subprocess
import sys
import unittest

sys.path.insert(0, str(ROOT / 'tools'))
import mark_report  # noqa: E402

SUFFIX = '.exe' if os.name == 'nt' else ''
FOUND = [p for p in (ROOT / d / f'mark-history-test{SUFFIX}' for d in ('out/gpu', 'out/gpu-fork', 'out')) if p.is_file()]
SAMPLE = '''Image at 0000000010000000 (below 2 GiB)
SOTC MARK report 1 at 9000 ms: write 0x1143bd9820+0xfa0, GPU bytes all zero, gathered 5 ms ago; 12 guest bytes differ, 32 of metadata kept
SOTC MARK  the guest changed 12 of those bytes after the mark (0x1143bd9820..0x1143bd9e69): the write replaces them
SOTC MARK  page 0x1143bd9000: stack 1 times, last from 8000 ms ago to 6000 ms ago; no guest write seen
SOTC MARK    0x1143bd9820+0xfa0: marked 7000 ms ago WHILE-A-STACK by shader 0xabc, last 7000 ms ago WHILE-A-STACK by 0xabc (1 times, caller 0x0)
SOTC MARK  heap block 0x1143bd9810: in use, 0x640 bytes 0x11234560 0 0 0
SOTC MARK report 2 at 9500 ms: write 0x1143bd9000+0x40, GPU bytes not all zero, gathered 0 ms ago; 1 guest bytes differ, 40 of metadata kept
SOTC MARK  page 0x1143bd9000: no record (only a buffer over 256 KiB, or none)
'''


class MarkReportTests(unittest.TestCase):
    def test_sample(self):
        a, b = mark_report.reports(SAMPLE.splitlines())
        self.assertEqual((a['verdict'], a['lost'], a['kept'], a['zero']), ('OLD', 12, 32, True))
        self.assertEqual(a['blocks'], [{'addr': 0x1143bd9810, 'free': False, 'size': 0x640, 'vtable': 0x1234560}])
        self.assertEqual((b['verdict'], b['zero']), ('UNKNOWN', False))

    def test_latest_mark_decides(self):
        late = SAMPLE.replace('last 7000 ms ago WHILE-A-STACK', 'last 100 ms ago AFTER-THE-STACK')
        self.assertEqual(mark_report.reports(late.splitlines())[0]['verdict'], 'LATE SHADER')

    @unittest.skipUnless(FOUND, 'build mark-history-test first')
    def test_class(self):
        exe = max(FOUND, key=lambda p: p.stat().st_mtime)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        got = [x['verdict'] for x in mark_report.reports(r.stdout.splitlines())]
        self.assertEqual(got, ['OLD', 'LATE SHADER', 'LATE SHADER', 'NO STACK', got[-1]])


if __name__ == '__main__':
    unittest.main()
