"""The lock around the light probe search (src/runtime_probe_lock.c, eboot 0x1371e0).

The stubs are read from the C file, so what is tested is what the loader writes. Their encoding is
always checked. The game's own loop is run with them, on this CPU, from the player's eboot, which is
not in the repository: SOTC_TEST_ELF=<out/eboot.elf>, else that part is skipped. The helpers here
only record their calls: the C ones, and the threads, need a built bb-probe."""
from paths import ROOT
import ctypes
import os
import platform
import re
import struct
import sys
import unittest

SOURCE = (ROOT / 'src/runtime_probe_lock.c').read_text(encoding='utf-8')
PROBE = (ROOT / 'src/probe.c').read_text(encoding='utf-8')
CODE_ONLY = re.sub(r'/\*.*?\*/', '', SOURCE, flags=re.S)
ELF = os.environ.get('SOTC_TEST_ELF', '')
NATIVE = platform.machine().lower() in ('amd64', 'x86_64') and struct.calcsize('P') == 8

try:
    import capstone
except ImportError:
    capstone = None


def array(name):
    body = re.search(r'%s\[\]=\{([^}]*)\}' % name, CODE_ONLY)[1]
    return bytearray(int(x, 0) for x in body.replace('\n', ' ').split(',') if x.strip())


C = {k: int(v, 0) for body in re.findall(r'enum \{([^}]*)\}', CODE_ONLY)
     for k, v in re.findall(r'(\w+)=(\w+)', body)}
SITES = [('ENTER_AT', 'enter_original'), ('WALK_AT', 'walk_original'), ('LEAVE_AT', 'leave_original'),
         ('LOCK_FN', 'lock_original'), ('UNLOCK_FN', 'unlock_original')]


def rel32(field, target):
    return struct.pack('<i', target - (field + 4))


def stubs(image, room, enter, leave, walk):
    """The three stubs as runtime_probe_lock_install lays them out: [(address, bytes)]."""
    a, b, c = array('enter_stub'), array('leave_stub'), array('walk_stub')
    a[C['ENTER_H']:C['ENTER_H'] + 8] = struct.pack('<Q', enter)
    a[C['ENTER_J']:C['ENTER_J'] + 4] = rel32(room + C['ENTER_J'], image + C['LOOP_AT'])
    b[C['LEAVE_JB']:C['LEAVE_JB'] + 4] = rel32(room + 64 + C['LEAVE_JB'], image + C['LOOP_AT'])
    b[C['LEAVE_H']:C['LEAVE_H'] + 8] = struct.pack('<Q', leave)
    b[C['LEAVE_J']:C['LEAVE_J'] + 4] = rel32(room + 64 + C['LEAVE_J'], image + C['DONE_AT'])
    c[C['WALK_H']:C['WALK_H'] + 8] = struct.pack('<Q', walk)
    c[C['WALK_J']:C['WALK_J'] + 4] = rel32(room + 128 + C['WALK_J'], image + C['WALK_BACK'])
    return [(room, bytes(a)), (room + 64, bytes(b)), (room + 128, bytes(c))]


def eboot():
    with open(ELF, 'rb') as f:
        raw = f.read()
    first = struct.unpack_from('<Q', raw, 0x20)[0]
    return raw[struct.unpack_from('<Q', raw, first + 8)[0]:][:0x140000]


class EncodingTests(unittest.TestCase):
    def test_sites(self):
        for at, name in SITES:
            self.assertGreaterEqual(len(array(name)), 5, name)  # room for a jump
        self.assertEqual(C['ENTER_AT'] + len(array('enter_original')), C['LOOP_AT'])
        self.assertEqual(C['WALK_AT'] + len(array('walk_original')), C['WALK_BACK'])
        self.assertEqual(C['LEAVE_AT'] + len(array('leave_original')), C['DONE_AT'])
        jump, = struct.unpack('<i', array('leave_original')[2:])
        self.assertEqual(C['DONE_AT'] + jump, C['LOOP_AT'])

    def test_stub_fields(self):
        for name, size, fields in (('enter_stub', 64, [('ENTER_H', 8), ('ENTER_J', 4)]),
                                   ('leave_stub', 64, [('LEAVE_JB', 4), ('LEAVE_H', 8), ('LEAVE_J', 4)]),
                                   ('walk_stub', 64, [('WALK_H', 8), ('WALK_J', 4)])):
            stub = array(name)
            self.assertLessEqual(len(stub), size)
            for field, width in fields:
                self.assertEqual(bytes(stub[C[field]:C[field] + width]), bytes(width), field)
            self.assertEqual(C[fields[-1][0]] + 4, len(stub))  # ends with its jump back
            self.assertEqual(stub[C[fields[-1][0]] - 1], 0xe9)

    def test_walk_stub_runs_the_replaced_instructions(self):
        self.assertIn(bytes(array('walk_original')) + b'\xe9', bytes(array('walk_stub')))

    def test_room_is_not_shared(self):
        self.assertEqual(PROBE.count('SOTC_TRAMPOLINE_SIZE-SOTC_CMDLINE_ROOM-SOTC_PROBE_LOCK_ROOM'), 2)
        self.assertIn('char text[SOTC_CMDLINE_ROOM];', PROBE)
        self.assertLess(PROBE.index('apply_sotc_cpu_patches(sotc_cpu,'), PROBE.index('runtime_probe_lock_install('))

    @unittest.skipUnless(capstone, 'needs capstone')
    def test_disassembly(self):
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        got = [' '.join(f'{i.mnemonic} {i.op_str}'.split()) for _, code in stubs(0, 0x4000000, 0x1111, 0x2222, 0x3333)
               for i in md.disasm(code, _)]
        self.assertEqual(got, [
            'mov rdi, r13', 'movabs rax, 0x1111', 'call rax', 'mov rdx, qword ptr [rbp - 0x68]', 'xor eax, eax', 'jmp 0x1372a0',
            'jb 0x1372a0', 'mov rdi, r13', 'movabs rax, 0x2222', 'call rax', 'jmp 0x137388',
            'push rax', 'push rdx', 'push rsi', 'sub rsp, 8', 'mov rdi, r13', 'movabs rax, 0x3333', 'call rax', 'add rsp, 8',
            'pop rsi', 'pop rdx', 'pop rax', 'mov rdi, qword ptr [rsi]', 'mov rcx, rsi', 'jmp 0x1372e6'])


class Memory:
    """Executable memory, only in this test's process."""
    def __init__(self, size):
        if sys.platform == 'win32':
            k = ctypes.WinDLL('kernel32')
            k.VirtualAlloc.restype = ctypes.c_void_p
            k.VirtualAlloc.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_uint32]
            self.at = k.VirtualAlloc(None, size, 0x3000, 0x40)
        else:
            import mmap
            self.map = mmap.mmap(-1, size, prot=7)
            self.at = ctypes.addressof(ctypes.c_char.from_buffer(self.map))
        if not self.at:
            raise OSError('no executable memory')

    @staticmethod
    def put(at, data):
        ctypes.memmove(at, bytes(data), len(data))


@unittest.skipUnless(os.path.isfile(ELF) and NATIVE, 'SOTC_TEST_ELF not set (or not an x86-64 Python)')
class GameLoopTests(unittest.TestCase):
    IMAGE = 0x140000

    @classmethod
    def setUpClass(cls):
        cls.code = eboot()
        cls.image = Memory(cls.IMAGE + 0x4000).at
        cls.room, cls.shims = cls.image + cls.IMAGE, cls.image + cls.IMAGE + 0x1000
        cls.kind = ctypes.CFUNCTYPE(None, ctypes.c_uint64, ctypes.c_uint64)
        cls.calls = []
        cls.on_walk = staticmethod(lambda node: None)
        cls.hooks = [cls.kind(lambda a, b: cls.calls.append(('enter', a))),
                     cls.kind(lambda a, b: cls.calls.append(('leave', a))),
                     cls.kind(lambda a, b: (cls.calls.append(('walk', b)), cls.on_walk(b)))]
        cls.shim_at = []
        for i, hook in enumerate(cls.hooks):
            # sysv arguments to this Python's ABI, then every register the callee may change is changed
            code = bytes.fromhex('4889f94889f24883ec28') if sys.platform == 'win32' else bytes.fromhex('4883ec08')
            code += b'\x48\xb8' + struct.pack('<Q', ctypes.cast(hook, ctypes.c_void_p).value) + b'\xff\xd0'
            code += bytes.fromhex('4883c428') if sys.platform == 'win32' else bytes.fromhex('4883c408')
            code += bytes.fromhex('48c7c0ffffffff' '4889c1' '4889c2' '4889c6' '4889c7' '4989c0' '4989c1' '4989c2' '4989c3'
                                  '0f57c0' '0f57c9' 'c3')
            cls.shim_at.append(cls.shims + 256 * i)
            Memory.put(cls.shim_at[-1], code)
        # void run(frame, cache): saves what the caller owns, sets the loop's registers and enters it
        first, second = ('4889cd', '4989d5') if sys.platform == 'win32' else ('4889fd', '4989f5')
        cls.run_at = cls.shims + 0x800
        code = bytes.fromhex('5355575641544155415641574883ec08' + first + second + '488b5598')  # rdx: the keys, live here
        Memory.put(cls.run_at, code + b'\xe9' + rel32(cls.run_at + len(code) + 1, cls.image + C['ENTER_AT']))
        cls.exit_at = cls.shims + 0x900
        Memory.put(cls.exit_at, bytes.fromhex('4883c408415f415e415d415c5e5f5d5bc3'))
        cls.run_fn = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_void_p)(cls.run_at)

    def test_original_bytes(self):
        for at, name in SITES:
            self.assertEqual(self.code[C[at]:C[at] + len(array(name))], bytes(array(name)), at)

    @unittest.skipUnless(capstone, 'needs capstone')
    def test_one_way_in_and_out(self):
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        lines = list(md.disasm(self.code[0x1371e0:0x137590], 0x1371e0))
        self.assertGreater(lines[-1].address, 0x137560)  # decoded to the end
        inside = range(C['ENTER_AT'], C['DONE_AT'])
        for i in lines:
            if i.address in inside:
                self.assertNotIn(i.mnemonic, ('call', 'ret', 'syscall'))
            if not i.mnemonic.startswith('j'):
                continue
            target = int(i.op_str, 16)
            if i.address in inside:
                self.assertIn(target, [*inside, C['DONE_AT']] if i.address == C['LEAVE_AT'] else inside)
                self.assertFalse(target != C['LOOP_AT'] and i.address == C['LEAVE_AT'])
            else:
                self.assertNotIn(target, inside)
            for at, name in SITES[:3]:
                self.assertNotIn(target, range(C[at] + 1, C[at] + len(array(name))))

    def search(self, patched, pause, present, wanted):
        """Runs the loop over a map of the probes `present`; the positions found for `wanted`."""
        Memory.put(self.image, self.code[:self.IMAGE])
        Memory.put(self.image + C['DONE_AT'], b'\xe9' + rel32(self.image + C['DONE_AT'] + 1, self.exit_at))
        if patched:
            for at, code in stubs(self.image, self.room, *self.shim_at):
                Memory.put(at, code)
            for at, name, to in ((C['ENTER_AT'], 'enter_original', 0), (C['LEAVE_AT'], 'leave_original', 64),
                                 *(((C['WALK_AT'], 'walk_original', 128),) if pause else ())):
                patch = b'\xe9' + rel32(self.image + at + 1, self.room + to)
                Memory.put(self.image + at, patch.ljust(len(array(name)), b'\x90'))
        # node: left, parent, right, colour, is-nil, key at 0x20, probe at 0x28 (its position at +0x28)
        nodes = ctypes.create_string_buffer(0x30 * (len(present) + 1))
        probes = ctypes.create_string_buffer(0x40 * (len(present) + 1))
        head = ctypes.addressof(nodes)

        def build(lo, hi, parent):
            if lo >= hi:
                return head
            mid = (lo + hi) // 2
            at, probe = head + 0x30 * (mid + 1), ctypes.addressof(probes) + 0x40 * mid
            ctypes.memmove(probe + 0x28, struct.pack('<QQ', present[mid] * 3 + 1, present[mid] * 5 + 2), 16)
            left, right = build(lo, mid, at), build(mid + 1, hi, at)
            ctypes.memmove(at, struct.pack('<QQQBB6xIIQ', left, parent, right, 1, 0, present[mid], 0, probe), 0x30)
            return at
        root = build(0, len(present), head)
        ctypes.memmove(head, struct.pack('<QQQBB6xIIQ', head, root, head, 1, 1, 0, 0, 0), 0x30)
        cache = ctypes.create_string_buffer(0x200)
        struct.pack_into('<QQ', cache, 0x110, head, len(present))
        keys = (ctypes.c_uint32 * len(wanted))(*wanted)
        found = ctypes.create_string_buffer(b'\xaa' * (16 * len(wanted)), 16 * len(wanted))
        frame = ctypes.create_string_buffer(0x200)
        struct.pack_into('<Q', frame, 0x100 - 0x88, ctypes.addressof(found))
        struct.pack_into('<QQ', frame, 0x100 - 0x68, ctypes.addressof(keys), ctypes.addressof(keys) + 4 * len(wanted))
        self.calls.clear()
        self.run_fn(ctypes.addressof(frame) + 0x100, ctypes.addressof(cache))
        return ([struct.unpack_from('<QQ', found, 16 * i) for i in range(len(wanted))], ctypes.addressof(cache),
                range(head + 0x30, head + 0x30 * (len(present) + 1), 0x30))

    CASES = [(range(203), range(203)), (range(0, 400, 3), range(0, 420, 7)), ([5], [5]), ([5], [4, 6]), ([], [1, 2]),
             (range(1, 60), [59])]

    def test_same_result_as_the_game(self):
        for present, wanted in self.CASES:
            present, wanted = list(present), list(wanted)
            expected = [(k * 3 + 1, k * 5 + 2) if k in present else (0, 0) for k in wanted]
            self.assertEqual(self.search(False, False, present, wanted)[0], expected)
            self.assertEqual(self.calls, [])
            for pause in (False, True):
                found, cache, nodes = self.search(True, pause, present, wanted)
                self.assertEqual(found, expected)
                # locked once before the first read, released once after the last
                self.assertEqual([self.calls[0], self.calls[-1]], [('enter', cache), ('leave', cache)])
                middle = self.calls[1:-1]
                self.assertTrue(all(kind == 'walk' and node in nodes for kind, node in middle))
                self.assertEqual(bool(middle), pause and any(p >= w for p in present for w in wanted))


if __name__ == '__main__':
    unittest.main()
