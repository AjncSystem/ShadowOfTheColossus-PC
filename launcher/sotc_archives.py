# SPDX-License-Identifier: GPL-2.0-or-later
"""Are the game's .psarc archives whole? (#570)

A copy of the game that stopped halfway leaves an archive short, usually pakN.psarc (12 GB). The
game then closes about a second after it starts, with code 3 at eboot+0xa5d064, and its log lists
files that are inside that archive.

An archive starts with a table of where each of its files is, so the size it must have is known
without reading the rest. A file with the right size and wrong bytes in the middle is not found.
"""
from pathlib import Path

from sotc_discovery import find_update

# The archives of the EU release (CUSA08809). Other dumps are not checked for missing ones.
EU_ARCHIVES = ('pak0.psarc', 'pak1.psarc', 'pak2.psarc', 'pak3.psarc', 'pakN.psarc', 'cachedFiles.psarc')
MAX_TABLE = 64 << 20  # the largest one of the game is 2.4 MB
_CHECKED = {}


def expected_size(path):
    """The size the archive must have, from its own table. ValueError: the table is no good."""
    with open(path, 'rb') as file:
        header = file.read(32)
        if len(header) < 32 or header[:4] != b'PSAR':
            raise ValueError('not an archive')
        number = lambda data, a, b: int.from_bytes(data[a:b], 'big')
        table_end, entry, count, block = (number(header, a, a + 4) for a in (12, 16, 20, 24))
        if entry < 30 or not count or not block or not 32 + entry * count <= table_end <= MAX_TABLE:
            raise ValueError('bad table')
        table = file.read(table_end - 32)
    if len(table) < table_end - 32:
        return table_end  # cut inside the table: it must be at least this long
    width = 2 if block <= 1 << 16 else 3 if block <= 1 << 24 else 4
    sizes = entry * count
    end = table_end
    for at in range(0, sizes, entry):
        offset = number(table, at + 25, at + 30)
        if offset < end:
            continue  # the files are in order, so only the later ones can set the end
        first, length = number(table, at + 16, at + 20), number(table, at + 20, at + 25)
        blocks = -(-length // block)
        start = sizes + first * width
        if start + blocks * width > len(table):
            raise ValueError('bad table')
        total = 0
        for i in range(blocks):  # 0: a whole block, stored as it is
            size = number(table, start + i * width, start + (i + 1) * width)
            total += size or min(block, length - i * block)
        end = offset + total
    return end


def _check(path):
    """None when the archive is whole, or ('short', size, expected) or ('damaged', size, 0)."""
    try:
        stat = path.stat()
        key = (str(path), stat.st_size, stat.st_mtime_ns)
        if key not in _CHECKED:
            try:
                expected = expected_size(path)
                _CHECKED[key] = ('short', stat.st_size, expected) if stat.st_size < expected else None
            except ValueError:
                _CHECKED[key] = ('damaged', stat.st_size, 0)
        return _CHECKED[key]
    except OSError:
        return 'damaged', 0, 0


def archive_problems(game_dir, title=''):
    """[(path, kind, size, expected)] of the archives that are 'missing', 'short' or 'damaged' in
    the game folder and its update. An archive of the update takes the place of the game's."""
    found = {}
    for folder in (game_dir, find_update(game_dir)):
        try:
            for path in (Path(folder).iterdir() if folder else ()):
                if path.suffix.lower() == '.psarc':
                    found[path.name.lower()] = path
        except OSError:
            pass
    problems = [(path, *bad) for _name, path in sorted(found.items()) if (bad := _check(path))]
    # No archive at all: an unpacked dump, which has the files themselves.
    if found and title == 'CUSA08809':
        problems += [(Path(game_dir) / name, 'missing', 0, 0) for name in EU_ARCHIVES if name.lower() not in found]
    return problems
