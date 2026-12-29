"""Reads the SOTC_MARK_HISTORY=1 reports of a log and says where each stale readback's mark came from.

    python tools/mark_report.py out/pr553/marcas-m1.log

OLD         the last GPU write was made while (or before) the page was a stack: the mark outlived it
LATE SHADER a shader got the range again after the stack had ended
NO STACK    the page was never a fiber stack: another cause
UNKNOWN     no record of the mark for the written address"""
import re
import sys

HEAD = re.compile(r'SOTC MARK report (\d+) at (\d+) ms: write (0x[0-9a-f]+)\+(0x[0-9a-f]+)( \(hot\))?, GPU bytes (all zero|not all zero), '
                  r'gathered (\d+) ms ago; (\d+) guest bytes differ, (\d+) of metadata kept')
LOST = re.compile(r'SOTC MARK  the guest changed (\d+) of those bytes')
RANGE = re.compile(r'SOTC MARK    (0x[0-9a-f]+)\+(0x[0-9a-f]+): marked (\d+) ms ago (\S+) by shader (\S+), last (\d+) ms ago (\S+) by (\S+) '
                   r'\((\d+) times, caller (\S+)\)')
BLOCK = re.compile(r'SOTC MARK  heap block (0x[0-9a-f]+): (in use|free), (0x[0-9a-f]+) bytes(.*)')
IMAGE = re.compile(r'Image at (?:0x)?([0-9A-Fa-f]+)')
KINDS = {'WHILE-A-STACK': 'OLD', 'BEFORE-THE-STACK': 'OLD', 'AFTER-THE-STACK': 'LATE SHADER', 'NEVER-A-STACK': 'NO STACK'}


def reports(lines):
    found, image = [], 0
    for line in lines:
        if m := IMAGE.search(line):
            image = int(m[1], 16)
        if m := HEAD.search(line):
            found.append({'number': int(m[1]), 'ms': int(m[2]), 'addr': int(m[3], 16), 'size': int(m[4], 16), 'zero': m[6] == 'all zero',
                          'gathered': int(m[7]), 'changed': int(m[8]), 'kept': int(m[9]), 'lost': 0, 'ranges': [], 'blocks': []})
        elif not found:
            continue
        elif m := LOST.search(line):
            found[-1]['lost'] = int(m[1])
        elif m := RANGE.search(line):
            found[-1]['ranges'].append({'addr': int(m[1], 16), 'size': int(m[2], 16), 'first': int(m[3]), 'first_when': m[4], 'last': int(m[6]),
                                        'last_when': m[7], 'shader': m[8], 'count': int(m[9]), 'caller': m[10]})
        elif m := BLOCK.search(line):
            words = [None if w == '?' else int(w, 16) for w in m[4].split()]
            vtable = words[0] - image if image and words and words[0] and image <= words[0] < image + 0x5000000 else None
            found[-1]['blocks'].append({'addr': int(m[1], 16), 'free': m[2] == 'free', 'size': int(m[3], 16), 'vtable': vtable})
    for r in found:
        r['verdict'], r['mark'] = verdict(r)
    return found


def verdict(report):
    """The mark that covers the written address (its latest, if several do) decides."""
    over = [m for m in report['ranges'] if m['addr'] <= report['addr'] < m['addr'] + m['size']]
    if not over:
        return 'UNKNOWN', None
    mark = min(over, key=lambda m: m['last'])
    return KINDS.get(mark['last_when'], 'UNKNOWN'), mark


def main(path):
    with open(path, encoding='utf-8', errors='replace') as f:
        lines = f.read().splitlines()
    alive = [line for line in lines if line.startswith('SOTC mark history:')]
    found = reports(lines)
    print(f'{len(found)} reports; {alive[-1] if alive else "NO SOTC mark history LINE: the diagnostic was off or the run was under 2 minutes"}')
    for r in found:
        print(f"#{r['number']} at {r['ms']} ms  {r['addr']:#x}+{r['size']:#x}  {r['verdict']}  zero={r['zero']} changed={r['changed']} "
              f"lost={r['lost']} metadata={r['kept']}")
        if m := r['mark']:
            print(f"    mark {m['addr']:#x}+{m['size']:#x}: first {m['first']} ms ago {m['first_when']}, last {m['last']} ms ago {m['last_when']}, "
                  f"shader {m['shader']}, {m['count']} times, caller {m['caller']}")
        for b in r['blocks']:
            print(f"    block {b['addr']:#x} {'free' if b['free'] else 'in use'} {b['size']:#x} bytes"
                  + (f", object with vtable eboot+{b['vtable']:#x}" if b['vtable'] is not None else ''))
    kinds = [r['verdict'] for r in found]
    print('TOTAL', ', '.join(f'{k}: {kinds.count(k)}' for k in ('OLD', 'LATE SHADER', 'NO STACK', 'UNKNOWN')))
    return found


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
