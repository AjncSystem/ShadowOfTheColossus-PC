#!/usr/bin/env python3
"""sotc: the game's memory saved by a crash (user/crashes/*.mem, src/runtime_crash_memory.c).

  crash_memory.py file.mem                 registers, and what was saved for each
  crash_memory.py file.mem rbx             the memory at a register (or: fault, 0x1021ab4260)
  crash_memory.py file.mem rbx 0x200       that many bytes of it (default 0x100)

Each 8-byte word is shown as a number, as two floats when both look like one, and with what it
points to: saved memory, or an offset of the game's executable (image+)."""
import math
import struct
import sys

HEADER = struct.Struct('<8sQQQII16Q')
RECORD = struct.Struct('<QII')
REGISTERS = ('rax', 'rbx', 'rcx', 'rdx', 'rsi', 'rdi', 'rbp', 'rsp', 'r8', 'r9', 'r10', 'r11', 'r12', 'r13', 'r14', 'r15')
IMAGE_MAX = 0x10000000


class CrashMemory:
    def __init__(self, data):
        """A file cut short (the disk was full, the process was ended) gives the blocks it has."""
        if len(data) < HEADER.size or data[:8] != b'SOTCMEM1':
            raise ValueError('not a crash memory file')
        _, self.image, self.rip, self.fault, self.code, self.thread, *registers = HEADER.unpack_from(data)
        self.registers = dict(zip(REGISTERS, registers))
        blocks, at = [], HEADER.size
        while at + RECORD.size <= len(data):
            address, reason, size = RECORD.unpack_from(data, at)
            at += RECORD.size
            if at + size > len(data):
                break
            blocks.append((address, reason, data[at:at + size]))
            at += size
        self.reasons = {address: self.reason(reason) for address, reason, _ in blocks}
        self.ranges = []  # (address, bytes), neighbours joined
        for address, _, content in sorted(blocks):
            if self.ranges and self.ranges[-1][0] + len(self.ranges[-1][1]) == address:
                self.ranges[-1] = (self.ranges[-1][0], self.ranges[-1][1] + content)
            else:
                self.ranges.append((address, content))

    @staticmethod
    def reason(value):
        kind, index = value >> 16, value & 0xffff
        if kind == 1:
            return 'fault address'
        if kind == 2 and index < 16:
            return REGISTERS[index]
        if kind == 3:
            return f'frame {index}'
        if kind == 4:
            return f'frame {index // 16}, rbp-{0x80 - index % 16 * 8:#x}'
        return f'reason {value:#x}'

    def read(self, address, size):
        """Up to size bytes at address; empty when it was not saved."""
        for start, content in self.ranges:
            if start <= address < start + len(content):
                return content[address - start:address - start + size]
        return b''

    def describe(self, value):
        if self.read(value, 1):
            return 'saved'
        if self.image <= value < self.image + IMAGE_MAX:
            return f'image+{value - self.image:#x}'
        return ''


def floats(word):
    pair = struct.unpack('<2f', word)
    ok = lambda f: f == 0 or (math.isfinite(f) and 1e-4 < abs(f) < 1e7)
    return f'{pair[0]:g} / {pair[1]:g}' if any(pair) and all(map(ok, pair)) else ''


def main(args):
    if not 1 <= len(args) <= 3:
        sys.exit(__doc__)
    with open(args[0], 'rb') as file:
        memory = CrashMemory(file.read())
    if len(args) == 1:
        print(f'code {memory.code:#x}, thread {memory.thread}, image {memory.image:#x}')
        for name, value in [('rip', memory.rip), ('fault', memory.fault), *memory.registers.items()]:
            print(f'  {name:5} {value:016x}  {memory.describe(value)}')
        print(f'{sum(len(c) for _, c in memory.ranges) // 1024} KiB saved:')
        for start, content in memory.ranges:
            why = dict.fromkeys(r for a, r in sorted(memory.reasons.items()) if start <= a < start + len(content))
            print(f'  {start:#x}..{start + len(content):#x}  {", ".join(why)}')
        return
    where = args[1].lower()
    address = memory.fault if where == 'fault' else memory.registers.get(where)
    if address is None:
        address = int(where, 0)
    content = memory.read(address, int(args[2], 0) if len(args) == 3 else 0x100)
    if not content:
        sys.exit(f'{address:#x} was not saved')
    for at in range(0, len(content) - 7, 8):
        word = content[at:at + 8]
        value = int.from_bytes(word, 'little')
        print(f'{address + at:#x}  +{at:#05x}  {value:016x}  {floats(word):24} {memory.describe(value)}'.rstrip())


if __name__ == '__main__':
    main(sys.argv[1:])
