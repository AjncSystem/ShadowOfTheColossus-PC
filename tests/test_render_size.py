"""Render size patches (sotc_modes.py --render): the display object's aspect away from 16:9, and
the Vert+ projection below it."""
from paths import ROOT  # noqa: F401
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch
import sotc_modes

ORIGINALS = {address: bytes.fromhex(original)
             for address, _, original in [*sotc_modes.RENDER_SITES, sotc_modes.WIDE_ASPECT]}
ORIGINALS[sotc_modes.VERT_PLUS_AT] = bytes.fromhex(sotc_modes.VERT_PLUS_ORIGINAL)


def fake_image_bytes(elf, ph, vaddr, length):
    """The original bytes at every render size site, as in the EU 1.01 / US 1.00 eboot."""
    return ORIGINALS[vaddr + sotc_modes.BASE][:length]


def render_writes(size, env):
    clean = {k: v for k, v in os.environ.items() if not k.startswith('SOTC_')}
    with patch.object(sotc_modes, 'image_bytes', fake_image_bytes), patch.dict(os.environ, {**clean, **env}, clear=True):
        return dict(sotc_modes.render_patches(None, None, size))


def aspect_write(size, env):
    """The float written over the display object's aspect for size, None when it is not."""
    address, _, original = sotc_modes.WIDE_ASPECT
    at = address - sotc_modes.BASE + len(bytes.fromhex(original)) - 4
    writes = render_writes(size, env)
    return struct.unpack('<f', writes[at])[0] if at in writes else None


def vert_plus_write(size, env):
    """The projection rewrite written for size, None when it is not."""
    return render_writes(size, env).get(sotc_modes.VERT_PLUS_AT - sotc_modes.BASE)


def projection(code, fov, aspect):
    """m00 and m11 of the projection the rewrite computes for a vertical FOV (radians) and an
    aspect, from the two constants vert_plus_patch puts in it (an emulation, not a disassembly)."""
    import math
    add = struct.unpack('<I', code[code.index(bytes.fromhex('8b45e405')) + 4:][:4])[0]
    invk = struct.unpack('<f', code[code.index(bytes.fromhex('8b45e405')) + 14:][:4])[0]
    bits = struct.unpack('<I', struct.pack('<f', aspect))[0]
    t = math.tan(fov / 2)
    m11 = (invk if (bits + add) & 0xffffffff <= 8 else 1.0) / t
    return m11 / aspect, m11


class WideAspectTest(unittest.TestCase):
    def test_wide_renders_patch_the_display_aspect(self):
        # Left at 16:9 the 3D scene was stretched sideways (#327, #331, #341).
        for size in ('2560x1080', '3440x1440', '3840x1600', '5120x1440', '1704x720'):
            w, h = map(int, size.split('x'))
            self.assertAlmostEqual(aspect_write(size, {}), w / h, places=5, msg=size)

    def test_16_9_keeps_it(self):
        for size in ('1920x1080', '2560x1440', '3840x2160', '1704x960', '2448x1376'):
            self.assertIsNone(aspect_write(size, {}), size)
            self.assertIsNone(vert_plus_write(size, {}), size)

    def test_wide_has_no_vert_plus(self):
        for size in ('2560x1080', '5120x1440'):
            self.assertIsNone(vert_plus_write(size, {}), size)

    def test_tall_renders_get_vert_plus(self):
        # Taller than 16:9 the display aspect follows the window and the projection keeps the 16:9
        # horizontal view: left at 16:9 the scene was the 16:9 image squeezed sideways.
        for size in ('1920x1200', '2448x1848', '1600x1200', '1240x1080', '640x480', '1080x1920'):
            w, h = map(int, size.split('x'))
            self.assertAlmostEqual(aspect_write(size, {}), w / h, places=5, msg=size)
            code = vert_plus_write(size, {})
            self.assertEqual(len(code), len(bytes.fromhex(sotc_modes.VERT_PLUS_ORIGINAL)), size)

    def test_vert_plus_keeps_the_16_9_horizontal_view(self):
        import math
        fov = math.radians(50)
        wide_m00 = 1 / math.tan(fov / 2) / (16 / 9)
        for size in ('2448x1848', '1600x1200', '1080x1920'):
            w, h = map(int, size.split('x'))
            m00, m11 = projection(vert_plus_write(size, {}), fov, w / h)
            self.assertAlmostEqual(m00, wide_m00, places=5, msg=size)  # same left and right edges
            self.assertLess(m11, 1 / math.tan(fov / 2), size)            # more above and below
            # Another camera's aspect (lights, probes) keeps the original matrix.
            m00, m11 = projection(vert_plus_write(size, {}), fov, 1.0)
            self.assertAlmostEqual(m11, 1 / math.tan(fov / 2), places=5, msg=size)

    def test_switch(self):
        self.assertIsNone(aspect_write('2560x1080', {'SOTC_WIDE_ASPECT': '0'}))
        self.assertIsNone(aspect_write('1920x1200', {'SOTC_VERT_PLUS': '0'}))
        self.assertIsNone(vert_plus_write('1920x1200', {'SOTC_VERT_PLUS': '0'}))


def window_table():
    """render-sites.bin (sotc_modes.py --render window) for the EU 1.01 / US 1.00 eboot."""
    clean = {k: v for k, v in os.environ.items() if not k.startswith('SOTC_')}
    with patch.object(sotc_modes, 'image_bytes', fake_image_bytes), patch.dict(os.environ, clean, clear=True):
        return sotc_modes.render_table(None, None)


RENDER_WINDOW_TEST = Path(ROOT) / 'out' / ('render-window-test.exe' if os.name == 'nt' else 'render-window-test')
# Window sizes: the shape ladder, a 4K window, portrait, sizes off the render grid, a window smaller
# and one larger than the render limits.
WINDOWS = [(1920, 1080), (2448, 1848), (1600, 1200), (1240, 1080), (2560, 1080), (5120, 1440), (640, 480),
           (3840, 2160), (1080, 1920), (1337, 777), (1600, 900), (2001, 1111), (600, 400), (10240, 2880)]


class RenderWindowTableTest(unittest.TestCase):
    def test_table_lists_every_site(self):
        blob = window_table()
        magic, pool, low_mem, *limits = struct.unpack_from('<8sQQ7Q', blob)
        self.assertEqual(magic, b'SOTCRS01')
        self.assertEqual((pool, low_mem), (sotc_modes.RT_POOL, sotc_modes.LOW_MEM_PIXELS))
        self.assertEqual(limits, [*sotc_modes.RENDER_MIN, *sotc_modes.RENDER_MAX, sotc_modes.RENDER_ALIGN,
                                  *sotc_modes.RENDER_BASE])
        count, = struct.unpack_from('<Q', blob, 80)
        self.assertEqual(count, len(sotc_modes.RENDER_SITES) + 1)  # and the display aspect

    @unittest.skipUnless(RENDER_WINDOW_TEST.is_file(), 'build.sh --test builds render-window-test')
    def test_the_loader_writes_what_sotc_modes_writes(self):
        sys.path.insert(0, str(Path(ROOT) / 'launcher'))
        try:
            import sotc_launcher_win as launcher
        except ImportError:
            launcher = None
        with tempfile.TemporaryDirectory() as folder:
            table = Path(folder) / 'render-sites.bin'
            table.write_bytes(window_table())
            clean = {k: v for k, v in os.environ.items() if not k.startswith('SOTC_')}
            for w, h in WINDOWS:
                lines = subprocess.run([str(RENDER_WINDOW_TEST), str(table), str(w), str(h)], env=clean, check=True,
                                       capture_output=True, text=True).stdout.splitlines()
                if (w, h) == sotc_modes.RENDER_BASE:
                    self.assertEqual(lines, ['render none'])
                    continue
                size = lines[0].split()[1]
                rw, rh = sotc_modes.parse_render_size(size)  # within the limits, on the grid
                if launcher and sotc_modes.RENDER_MIN[0] <= w <= sotc_modes.RENDER_MAX[0] and \
                        sotc_modes.RENDER_MIN[1] <= h <= sotc_modes.RENDER_MAX[1]:
                    self.assertEqual(size, launcher.render_size(f'{w}x{h}'), (w, h))
                # The window's shape within 1% (the render grid), at any size.
                self.assertAlmostEqual(rw / rh, w / h, delta=w / h * 0.01, msg=(w, h))
                loader = sorted((int(o), bytes.fromhex(d)) for o, d in (line.split() for line in lines[1:]))
                expected = sorted(render_writes(size, {}).items())
                self.assertEqual(loader, expected, (w, h))

    @unittest.skipUnless(RENDER_WINDOW_TEST.is_file(), 'build.sh --test builds render-window-test')
    def test_upscaler_scale_as_the_launcher(self):
        sys.path.insert(0, str(Path(ROOT) / 'launcher'))
        try:
            import sotc_launcher_win as launcher
        except ImportError:
            self.skipTest('launcher not importable')
        with tempfile.TemporaryDirectory() as folder:
            table = Path(folder) / 'render-sites.bin'
            table.write_bytes(window_table())
            for w, h in [(2448, 1848), (3840, 2160), (2560, 1080), (1240, 1080)]:
                for mode, factor in launcher.DLSS_FACTORS.items():
                    if mode == 'dlaa':
                        continue
                    out = subprocess.run([str(RENDER_WINDOW_TEST), str(table), str(w), str(h), str(factor)],
                                         check=True, capture_output=True, text=True).stdout.splitlines()[0]
                    expected = launcher.dlss_render(f'{w}x{h}', mode)
                    # The game's own size needs no writes (sotc.py drops a 1920x1080 render size too).
                    if expected == '%dx%d' % sotc_modes.RENDER_BASE:
                        expected = 'none'
                    self.assertEqual(out, 'render ' + expected, (w, h, mode))


if __name__ == '__main__':
    unittest.main()
