"""The game's memory in the crash report: the reader (tools/crash_memory.py), the launcher's report
and, when they are built, the writer alone and a real crash of a tiny synthetic image."""
from paths import ROOT
from pathlib import Path
import os
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path[:0] = [str(ROOT / 'tools'), str(ROOT / 'launcher')]
import crash_memory  # noqa: E402
try:
    import sotc_launcher_win as launcher  # noqa: E402
except ImportError:  # no Tkinter
    launcher = None

SUFFIX = '.exe' if os.name == 'nt' else ''


def newest_build(*names):
    found = [p for p in (ROOT / n for n in names) if p.is_file()]
    return max(found, key=lambda p: p.stat().st_mtime) if found else None


PROBE = newest_build(f'out/bb-probe{SUFFIX}', f'out/gpu/bb-probe{SUFFIX}')
WRITER = newest_build(f'out/crash-memory-test{SUFFIX}', f'out/gpu/crash-memory-test{SUFFIX}')


def record(address, reason, content):
    return struct.pack('<QII', address, reason, len(content)) + content


def sample():
    registers = [0] * 16
    registers[1] = 0x1021ab4260
    header = struct.pack('<8s3Q2I16Q', b'SOTCMEM1', 0x16e50000, 0x90, 0x90, 0xc0000005, 7, *registers)
    first = bytearray(1024)
    struct.pack_into('<QQ2f', first, 0x260, 0x1021ab4400, 0x16e50000 + 0x67b140, 1.0, 186.5)
    return (header + record(0x1021ab4000, 2 << 16 | 1, bytes(first)) + record(0x1021ab3c00, 2 << 16 | 1, b'\1' * 1024)
            + record(0x1021ab4400, 4 << 16 | 17, b'\2' * 1024))


class ReaderTests(unittest.TestCase):
    def test_joins_blocks_and_finds_registers(self):
        memory = crash_memory.CrashMemory(sample())
        self.assertEqual([(a, len(c)) for a, c in memory.ranges], [(0x1021ab3c00, 3072)])
        self.assertEqual(memory.registers['rbx'], 0x1021ab4260)
        self.assertEqual(memory.reasons[0x1021ab4400], 'frame 1, rbp-0x78')
        word = memory.read(memory.registers['rbx'], 24)
        self.assertEqual(memory.describe(int.from_bytes(word[:8], 'little')), 'saved')
        self.assertEqual(memory.describe(int.from_bytes(word[8:16], 'little')), 'image+0x67b140')
        self.assertEqual(crash_memory.floats(word[16:]), '1 / 186.5')
        self.assertEqual(memory.read(0x1021ab4800, 8), b'')

    def test_a_cut_file_keeps_its_whole_blocks(self):
        memory = crash_memory.CrashMemory(sample()[:-10])
        self.assertEqual([(a, len(c)) for a, c in memory.ranges], [(0x1021ab3c00, 2048)])

    def test_other_files_are_refused(self):
        with self.assertRaises(ValueError):
            crash_memory.CrashMemory(b'MDMP' + bytes(400))

    def test_command_line(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'a.mem'
            path.write_bytes(sample())
            for args, text in (([], '3 KiB saved'), (['rbx'], '1 / 186.5'), (['0x1021ab4260', '0x10'], 'image+0x67b140')):
                r = subprocess.run([sys.executable, str(ROOT / 'tools/crash_memory.py'), str(path), *args],
                                   capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn(text, r.stdout)


@unittest.skipIf(launcher is None, 'launcher not importable')
class ReportTests(unittest.TestCase):
    def test_report_takes_the_newest_dump_and_memory(self):
        with tempfile.TemporaryDirectory() as tmp:
            data = Path(tmp)
            (data / 'crashes').mkdir()
            (data / 'last_run.log').write_text('log')
            for day in range(1, 8):
                for name in (f'2026-01-0{day}_bb-probe.dmp', f'2026-01-0{day}_bb-probe.mem', f'2026-01-0{day}_0x3.log'):
                    path = data / 'crashes' / name
                    path.write_text(name)
                    os.utime(path, (day * 1000, day * 1000))
            names = [p.name for p in launcher.report_files(data)]
            self.assertEqual([n for n in names if n.endswith(('.dmp', '.mem'))],
                             ['2026-01-07_bb-probe.dmp', '2026-01-07_bb-probe.mem'])
            self.assertEqual(len([n for n in names if n.endswith('0x3.log')]), 6)
            launcher.keep_crash_log(data, 3)
            for kind in ('*.dmp', '*.mem'):
                self.assertEqual(len(list((data / 'crashes').glob(kind))), 5)

    def test_report_without_crashes(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertEqual(launcher.report_files(Path(tmp)), [])


@unittest.skipUnless(WRITER, 'build crash-memory-test first')
class WriterTests(unittest.TestCase):
    def test_writer_alone(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'writer.mem'
            r = subprocess.run([str(WRITER), str(path)], capture_output=True, text=True, timeout=30)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(crash_memory.CrashMemory(path.read_bytes()).ranges)


@unittest.skipUnless(PROBE and b'SOTCMEM1' in PROBE.read_bytes(), 'build a bb-probe with crash memory first')
class CrashTests(unittest.TestCase):
    MARK = b'the damaged object'

    def crash(self, tmp, **env):
        """An image of one code and one data page: rbx = the data page + 0x800, then a read of 0x90."""
        code = b'\x48\x8d\x1d' + struct.pack('<i', 0x1800 - 7) + b'\xb8\x90\0\0\0' + b'\x48\x8b\x00' + b'\xc3'
        image = code.ljust(4096, b'\xcc') + bytes(0x800) + self.MARK.ljust(0x800, b'\0')
        (Path(tmp) / 'user').mkdir()
        boot = Path(tmp) / 'boot.bin'
        boot.write_bytes(struct.pack('<8sQQQQQ', b'BBPROBE1', len(image), 0, 2, 0, 0)
                         + struct.pack('<6Q', 0, 4096, 5, 4096, 4096, 6) + image)
        r = subprocess.run([str(PROBE), str(boot), '--cpu-only', '--user', str(Path(tmp) / 'user')],
                           capture_output=True, text=True, errors='replace', timeout=60, env={**os.environ, **env})
        self.assertEqual(r.returncode, 3 if os.name == 'nt' else 139, r.stdout + r.stderr)
        self.assertIn('rax=0000000000000090', r.stderr)
        crashes = Path(tmp) / 'user/crashes'
        if os.name == 'nt':
            self.assertEqual(len(list(crashes.glob('*.dmp'))), 1, r.stderr)
        return list(crashes.glob('*.mem')), r.stderr

    def test_crash_saves_the_memory_at_a_register(self):
        with tempfile.TemporaryDirectory() as tmp:
            files, log = self.crash(tmp, SOTC_CRASH_MEMORY='1')
            self.assertEqual(len(files), 1, log)
            memory = crash_memory.CrashMemory(files[0].read_bytes())
            self.assertEqual(memory.fault, 0x90)
            self.assertEqual(memory.registers['rbx'], memory.image + 0x1800)
            self.assertEqual(memory.read(memory.registers['rbx'], len(self.MARK)), self.MARK)
            self.assertEqual(memory.read(memory.image, 1), b'', 'the code was saved')

    def test_switch_turns_it_off(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertEqual(self.crash(tmp, SOTC_CRASH_MEMORY='0')[0], [])


if __name__ == '__main__':
    unittest.main()
