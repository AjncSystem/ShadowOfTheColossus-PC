"""Synthetic PSARC fixtures. No game data or GPU needed."""
import collections
import hashlib
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import archive_warmup
from archive_warmup import graphics_record, missing_pairs, particle_widths, shaders, write_graphics


def archive(record):
    names = [b'x.csdr', b'ignored.bin']
    directory = b'\0'.join(names) + b'\0'
    end = 32 + 3 * 30
    header = struct.pack('>4sI4s5I', b'PSAR', 65540, b'zlib', end, 30, 3, 65536, 12)

    def entry(name, size, pos):
        digest = hashlib.md5(name, usedforsecurity=False).digest() if name else bytes(16)
        return digest + bytes(4) + size.to_bytes(5, 'big') + pos.to_bytes(5, 'big')

    return (header + entry(None, len(directory), end) + entry(names[1], 1, end + len(directory))
            + entry(names[0], len(record), end + len(directory) + 1) + directory + b'x' + record)


def compute():
    data = bytearray(112)
    data[0] = 1
    data[4:13] = b'Shdr\x07\0\x02\0\x04'
    data[13] = 11
    struct.pack_into('<5I', data, 36, 1, 2, 16, 8, 1)
    struct.pack_into('<II', data, 64, 0xbeeb03ff, 1)
    data[80:88] = b'OrbShdr\x07'
    struct.pack_into('<I', data, 88, (16 << 8) | (4 << 2))
    struct.pack_into('<Q', data, 96, 123)
    return data


class ArchiveTest(unittest.TestCase):
    def test_automatic_prelaunch(self):
        sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
        try:
            import sotc
        finally:
            sys.path.pop(0)
        with tempfile.TemporaryDirectory() as temp, \
             mock.patch.dict(os.environ, {'SOTC_USER_DIR': temp}, clear=True), \
             mock.patch.object(sys, 'argv', ['play']), \
             mock.patch('subprocess.run') as run, mock.patch('builtins.print'):
            run.return_value.returncode = 0
            sotc.prepare_pipelines(Path('game'))
            self.assertEqual(run.call_args.args[0][-4:], ['game', '--compile', '--all-layouts', '--reuse'])
            os.environ['SOTC_WARMUP_ONLY'] = '1'
            sotc.prepare_pipelines(Path('game'))
            run.assert_called_once()
            del os.environ['SOTC_WARMUP_ONLY']
            os.environ['SOTC_DRIVER_CACHE'] = '0'
            sotc.prepare_pipelines(Path('game'))
            run.assert_called_once()

    def test_vertex_only_manifest(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'graphics.bin'
            write_graphics(path, {(1, 0): (b'depth', [(1, bytes(24), bytes(8))])})
            self.assertEqual(struct.unpack_from('<4sIIQII', path.read_bytes()), (b'SGW1', 1, 4, 1, 24, 8))

    def test_preflight_reuse_and_invalidation(self):
        with tempfile.TemporaryDirectory() as temp:
            port = Path(temp)
            data = port / 'data'
            script = port / 'tools' / 'archive_warmup.py'
            helper = port / 'out' / 'csdr' / 'release' / 'sotc-csdr'
            probe = port / 'out' / 'bb-probe'
            for file in (script, helper, probe):
                file.parent.mkdir(parents=True, exist_ok=True)
                file.with_suffix('.exe' if os.name == 'nt' and file != script else file.suffix).touch()
            (port / 'test.psarc').write_bytes(archive(compute()))
            cache = data / 'user' / 'cache' / 'sotc_vk_pipelines.bin'
            cache.parent.mkdir(parents=True)
            marker = cache.with_name('archive-warmup.json')
            args = ['warmup', str(port), '--compile', '--all-layouts', '--reuse']
            calls = []

            def batch(command, *, env, stdout, **kwargs):
                self.assertEqual(env['SOTC_WARMUP_ONLY'], '1')
                graphics = 'SOTC_ARCHIVE_GRAPHICS' in env
                self.assertNotEqual(graphics, 'SOTC_ARCHIVE_COMPUTES' in env)
                calls.append((env['SOTC_ARCHIVE_LAYOUT'], graphics))
                cache.write_bytes(bytes(64))
                stdout.write(b'SOTC archive graphics: ok\n' if graphics else b'SOTC archive compute: ok\n')
                stdout.write(b'SOTC standalone warm-up complete\n')

            with mock.patch.object(archive_warmup, '__file__', str(script)), \
                 mock.patch.dict(os.environ, {'SOTC_DATA_DIR': str(data)}, clear=True), \
                 mock.patch.object(sys, 'argv', args), mock.patch('builtins.print'), \
                 mock.patch('subprocess.Popen'), mock.patch('subprocess.run', side_effect=batch) as run:
                archive_warmup.main()
                self.assertEqual(calls, [(str(i), g) for i in range(4) for g in (False, True)])
                self.assertTrue(marker.is_file())
                archive_warmup.main()
                self.assertEqual(len(calls), 8)
                os.environ['SOTC_DRIVER_TAG'] = 'changed'
                archive_warmup.main()
                self.assertEqual(len(calls), 16)
                os.environ['SOTC_GPU_VENDOR'] = '1002'
                archive_warmup.main()
                self.assertEqual(len(calls), 24)
                archive_warmup.main()
                self.assertEqual(len(calls), 24)
                cache.write_bytes(bytes(4))
                marker.unlink()
                run.side_effect = lambda *args, **kwargs: None
                with self.assertRaisesRegex(SystemExit, 'Incomplete warmup'):
                    archive_warmup.main()
                self.assertFalse(marker.exists())

    def test_retry_only_missing_pairs(self):
        pairs = {(1, 2): 'first', (1, 3): 'second', (2, 1): 'reverse'}
        report = b'SOTC stage pair 0000000000000001 0000000000000002 compiled'
        self.assertEqual(missing_pairs(pairs, report * 2),
                         {(1, 3): 'second', (2, 1): 'reverse'})
        self.assertEqual(missing_pairs(pairs, b''), pairs)

    def test_trial_groups(self):
        # Groups select depth, G-buffer, ordinary color and additive lighting trials.
        kinds = [b'depthfadeout', b'shadow', b'gbufferdynamicambient', b'alpha',
                 b'runtimepbrlighting']
        pairs = {(n, n+10): (kind, [(h, bytes(24), bytes(8)) for h in (n, n+10)])
                 for n, kind in enumerate(kinds, 1)}
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'graphics.bin'
            write_graphics(path, pairs)
            raw = path.read_bytes()
        self.assertEqual(struct.unpack_from('<4sI', raw), (b'SGW1', 5))
        self.assertEqual([struct.unpack_from('<I', raw, pos)[0]
                          for pos in range(8, len(raw), 4 + 2 * (16 + 24 + 8))],
                         [0, 0, 1, 2, 3])

    def test_particle_load_widths(self):
        # GCN x3 and x4 are not in ascending opcode order.
        code = struct.pack('<4I', (56 << 26) | (15 << 18) | 216, 3 << 16,
                           (56 << 26) | (30 << 18) | 48, 5 << 16)
        self.assertEqual(particle_widths(code), (228, 64))

    def test_linked_graphics_records(self):
        def make_stage(kind, shader):
            data = bytearray(128)
            data[:10] = b'Shdr\x07\0\x02\0' + bytes([kind, 16])
            struct.pack_into('<II', data, 80, 0xbeeb03ff, 1)
            data[96:104] = b'OrbShdr\x07'
            struct.pack_into('<I', data, 104, 16 << 8)
            struct.pack_into('<Q', data, 112, shader)
            return data
        pair = make_stage(1, 16) + make_stage(2, 24)
        kind, stages = graphics_record(b'materials/depth_example.csdr', pair)
        self.assertEqual(kind, b'depth')
        self.assertEqual([s[0] for s in stages], [16, 24])
        self.assertIsNone(graphics_record(b'x', pair[:-20]))
        struct.pack_into('<I', pair, 88, 0xbe802100)
        self.assertIsNone(graphics_record(b'x', pair))

    def test_variable_usage_slots(self):
        data = compute()
        data[13] = 12
        data[64:64] = bytes(4)
        self.assertEqual(self.scan(archive(data))[0][1][0], (1, 2, 16, 8, 1))

    def scan(self, blob):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'test.psarc'
            path.write_bytes(blob)
            return list(shaders(path, collections.Counter(), None))

    def test_directory_order_and_metadata(self):
        data = compute()
        self.assertEqual(self.scan(archive(data)), [(123, ((1, 2, 16, 8, 1), data[64:80]))])

    def test_truncated_payload(self):
        with self.assertRaises(ValueError):
            self.scan(archive(compute())[:-1])

    def test_invalid_geometry_and_code(self):
        for offset, value in [(44, 0), (44, 2048), (68, 10000), (88, 0xffffff10), (96, 0)]:
            with self.subTest(offset=offset):
                data = compute()
                struct.pack_into('<I', data, offset, value)
                self.assertEqual(self.scan(archive(data)), [])


if __name__ == '__main__':
    unittest.main()
