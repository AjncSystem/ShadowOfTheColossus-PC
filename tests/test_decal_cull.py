"""The decals' cull moved to the frame's first job (sotc_modes.DECAL_CULL).

The patch's encoding is always checked. With the player's own eboot, which is not in the repository
(SOTC_TEST_ELF=<out/eboot.elf>), also the bytes it replaces, and that nothing in the game uses the function
the added code is placed over."""
from paths import ROOT
import os
import struct
import sys
import unittest

sys.path.insert(0, str(ROOT / 'scripts'))
import sotc_modes  # noqa: E402

ELF = os.environ.get('SOTC_TEST_ELF', '')
SITES = {address - sotc_modes.BASE: (original, data) for address, original, data in sotc_modes.DECAL_CULL}
ADDED, CLEAR, JOB, LATER = 0x1a8dd0, 0xca99b, 0xc7264, 0xc549c
WRITE_LABEL, CULL_DECALS = 0x925c0, 0xc5200


def target(site, code, at=0):
    """Where the call or jmp rel32 at code[at] goes."""
    return site + at + 5 + struct.unpack_from('<i', code, at + 1)[0]


class DecalCull(unittest.TestCase):
    def test_sites(self):
        self.assertEqual(set(SITES), {ADDED, CLEAR, JOB, LATER})
        for original, data in SITES.values():
            self.assertEqual(len(original), len(data))

    def test_added_code(self):
        code = SITES[ADDED][1]
        self.assertEqual(code[0], 0x50)  # push rax: the stack is aligned for the two calls
        self.assertEqual((code[1], target(ADDED, code, 1)), (0xe8, WRITE_LABEL))
        self.assertEqual((code[29], target(ADDED, code, 29)), (0xe8, CULL_DECALS))
        self.assertEqual(code[-1], 0xc3)

    def test_first_job(self):
        original, data = SITES[JOB]
        self.assertEqual((original[0], target(JOB, original)), (0xe8, WRITE_LABEL))
        self.assertEqual((data[0], target(JOB, data)), (0xe8, ADDED))

    def test_later_job(self):
        # je to the end of the launch -> jmp to the same place
        original, data = SITES[LATER]
        self.assertEqual((original[:2], data[0]), (b'\x0f\x84', 0xe9))
        self.assertEqual(target(LATER, data), LATER + 6 + struct.unpack_from('<i', original, 2)[0])

    def test_labels_cleared(self):
        # vmovsd [rax+disp8], xmm1: the two labels the game clears there, and the decals'
        stores = b''.join(b'\xc5\xfb\x11\x48' + bytes([offset]) for offset in (0x40, 0x68, 0x78))
        self.assertEqual(SITES[CLEAR][1], stores + b'\x90')

    @unittest.skipUnless(ELF, 'SOTC_TEST_ELF not set')
    def test_eboot(self):
        with open(ELF, 'rb') as f:
            raw = f.read()
        first = struct.unpack_from('<Q', raw, 0x20)[0]  # the first segment is the code, at image offset 0
        offset, size = struct.unpack_from('<Q', raw, first + 8)[0], struct.unpack_from('<Q', raw, first + 32)[0]
        code = raw[offset:offset + size]
        for site, (original, _) in SITES.items():
            self.assertEqual(code[site:site + len(original)], original, hex(site))
        # Nothing refers to the function: no pointer, and no call, jump or rip-relative operand.
        self.assertNotIn(struct.pack('<Q', ADDED), raw)
        for start in range(4):
            words = memoryview(code)[start:start + (size - start) // 4 * 4].cast('i')
            found = [hex(start + 4 * i) for i, value in enumerate(words) if value == ADDED - (start + 4 * i + 4)]
            self.assertEqual(found, [])


if __name__ == '__main__':
    unittest.main()
