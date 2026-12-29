"""Prepare temporary compute and graphics manifests from the local PS4 dump."""
import argparse
import collections
from contextlib import ExitStack
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile


def shaders(path, stats, decoder, graphics=None, particle=None):
    with path.open('rb') as stream:
        magic, version, codec, end, width, count, block, flags = struct.unpack(
            '>4sI4s5I', stream.read(32))
        if (magic, version, codec, width, block, flags) != (b'PSAR', 65540, b'zlib', 30, 65536, 12):
            raise ValueError(f'Unsupported archive header in {path}')
        if not 32 + count * width <= end <= 64 << 20 or not count:
            raise ValueError('Invalid PSARC index')
        index = stream.read(end - 32)
        if len(index) != end - 32:
            raise ValueError('Truncated PSARC index')

        def raw(entry, limit):
            length = int.from_bytes(entry[20:25], 'big')
            pos = int.from_bytes(entry[25:], 'big')
            if length > limit or pos < end:
                raise ValueError('Invalid PSARC extent')
            stream.seek(pos)
            data = stream.read(length)
            if len(data) != length:
                raise ValueError('Truncated PSARC entry')
            return data

        # The directory is in name order, while the TOC is sorted by path digest.
        names = raw(index[:width], 16 << 20).rstrip(b'\0').split(b'\0')
        if len(names) != count - 1:
            raise ValueError('Unsupported PSARC directory')
        entries = {index[i:i+16]: index[i:i+width] for i in range(width, count * width, width)}
        for name in names:
            if not name.endswith(b'.csdr'):
                continue
            stats['files'] += 1
            entry = entries[hashlib.md5(name, usedforsecurity=False).digest()]
            data = raw(entry, 4 << 20)
            if data.startswith((b'\x8c\x06', b'\x8c\x0a')):
                stats['compressed'] += 1
                if data[8] not in (1, 2) or not decoder:
                    continue
                decoder.stdin.write(struct.pack('<I', len(data)) + data)
                decoder.stdin.flush()
                length, = struct.unpack('<I', decoder.stdout.read(4))
                if not length:
                    stats['undecoded'] += 1
                    continue
                data = decoder.stdout.read(length)
                stats['decoded'] += 1
            if not data.startswith(b'\x01\0\0\0'):
                stats['multi_stage'] += 1
                if graphics is not None:
                    graphics(name, data)
                continue
            header = data.find(b'Shdr\x07\0\x02\0')
            if header < 0 or header + 10 > len(data) or data[header+8] != 4:
                stats['other_stage'] += 1
                if graphics is not None:
                    graphics(name, data)
                continue
            start = header + 16 + data[header+9] * 4
            if start < header + 52 or start + 8 > len(data) or data[start:start+4] != b'\xff\x03\xeb\xbe':
                stats['invalid'] += 1
                continue
            meta = start + 8 + 8 * struct.unpack_from('<I', data, start+4)[0]
            if meta + 28 > len(data) or data[meta:meta+8] != b'OrbShdr\x07' or (data[meta+8] >> 2) & 15 != 4:
                stats['invalid'] += 1
                continue
            length = int.from_bytes(data[meta+9:meta+12], 'little')
            shader, = struct.unpack_from('<Q', data, meta+16)
            regs = struct.unpack_from('<5I', data, header+32)
            x, y, z = regs[2:]
            if not shader or not 8 <= length <= meta-start or length % 4 or not 1 <= x*y*z <= 1024:
                stats['invalid'] += 1
                continue
            stats['compute'] += 1
            if particle:
                particle(name, shader, data[start:start+length])
            yield shader, (regs, data[start:start+length])


def particle_widths(code):
    """Estimate record extents from GCN BUFFER_LOAD/STORE_DWORD[Xn] accesses."""
    words = struct.unpack(f'<{len(code)//4}I', code)
    extents = {}
    for word, operand in zip(words, words[1:]):
        op = (word >> 18) & 127
        if word >> 26 != 56 or not (12 <= op <= 15 or 28 <= op <= 31):
            continue
        slot = (operand >> 16) & 31
        end = (word & 4095) + 4 * (1, 2, 4, 3)[op & 3]
        if end <= 512 and not end % 4:
            extents[slot] = max(extents.get(slot, 0), end)
    emitter = max((v for v in extents.values() if 216 <= v <= 384), default=216)
    particle = max((v for v in extents.values() if 24 <= v < 200 and v not in (68, 100)),
                   default=68 if 68 in extents.values() else 56)
    return emitter, particle


def graphics_record(name, data, types=(1, 2)):
    """Paired stage records carry shader registers and interpolator semantics."""
    stages = []
    for stage in types:
        header = data.find(b'Shdr\x07\0\x02\0' + bytes([stage]))
        if header < 0 or header + 76 > len(data):
            return
        start = header + 16 + data[header+9] * 4
        if data[start:start+4] != b'\xff\x03\xeb\xbe' or start + 8 > len(data):
            return
        footer = start + 8 + 8 * struct.unpack_from('<I', data, start+4)[0]
        if footer + 28 > len(data) or data[footer:footer+8] != b'OrbShdr\x07':
            return
        length = int.from_bytes(data[footer+9:footer+12], 'little')
        shader, = struct.unpack_from('<Q', data, footer+16)
        if not shader or length % 4 or not 8 <= length <= footer-start:
            return
        regs = data[header+32:start]
        if len(regs) < (24 if stage == 1 else 44):
            return
        # No guest fetch program or user pointers are available during preflight.
        code = data[start:start+length]
        if stage == 1 and any(w & 0xff80ff00 == 0xbe802100 for w, in struct.iter_unpack('<I', code)):
            return
        stages.append((shader, regs, code))
    kind = name.rsplit(b'/', 1)[-1].split(b'_', 1)[0]
    return kind, stages


def write_graphics(path, pairs):
    with path.open('wb') as out:
        out.write(struct.pack('<4sI', b'SGW1', len(pairs)))
        for key in sorted(pairs):
            kind, stages = pairs[key]
            mode = 0 if kind.startswith((b'depth', b'shadow', b'editorz')) else (
                1 if kind.startswith(b'gbuffer') else 3 if kind == b'runtimepbrlighting' else 2)
            out.write(struct.pack('<I', 4 if len(stages) == 1 else mode))
            for shader, regs, code in stages:
                out.write(struct.pack('<QII', shader, len(regs), len(code)))
                out.write(regs)
                out.write(code)


def missing_pairs(pairs, report):
    """A stage can translate in a separate process after a worker rejected it."""
    completed = {(int(v, 16), int(f, 16)) for v, f in re.findall(
        rb'SOTC stage pair ([0-9a-f]{16}) ([0-9a-f]{16}) ', report)}
    return {key: pair for key, pair in pairs.items() if key not in completed}


def driver_tag():
    if os.getenv('SOTC_DRIVER_TAG'):
        return os.environ['SOTC_DRIVER_TAG']
    if os.name != 'nt':
        version = Path('/proc/driver/nvidia/version')
        paths = [version, *Path('/usr/share/vulkan/icd.d').glob('*.json')]
        return {str(p): p.read_text(errors='replace') for p in paths if p.is_file()}
    import winreg
    # Modern Windows drivers register per adapter, including on hybrid laptops.
    display = r'SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}'
    drivers = []
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, display) as key:
            for i in range(winreg.QueryInfoKey(key)[0]):
                name = winreg.EnumKey(key, i)
                if name.isdigit():
                    try:
                        with winreg.OpenKey(key, name) as adapter:
                            drivers.append([winreg.QueryValueEx(adapter, value)[0]
                                            for value in ('MatchingDeviceId', 'DriverVersion')])
                    except OSError:
                        continue
    except OSError:
        pass
    return sorted(drivers)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('game', type=Path)
    parser.add_argument('--compile', action='store_true', help='Run the local warmup-only build')
    parser.add_argument('--all-layouts', action='store_true', help='Search all four layout groups')
    parser.add_argument('--compute-only', action='store_true', help='Skip graphics for comparison runs')
    parser.add_argument('--play', action='store_true', help='Warm once, then start the source launcher')
    parser.add_argument('--settings', action='store_true', help='Use source launcher settings for preflight')
    parser.add_argument('--reuse', action='store_true', help='Reuse a completed preflight')
    args = parser.parse_args()
    game = args.game.resolve()
    roots = [game, Path(str(game)+'-patch')]
    if os.getenv('SOTC_UPDATE_DIR'):
        roots.append(Path(os.environ['SOTC_UPDATE_DIR']))
    archives = {p.name.lower(): p for root in roots for p in root.glob('*.psarc')}
    if not archives:
        parser.error('No game archives found')
    stats = collections.Counter()
    programs = {}
    pairs = {}
    standalone = collections.defaultdict(lambda: {1: {}, 2: {}})
    effects = {}
    widths = {}

    def particle(name, shader, code):
        stem = name.removesuffix(b'.csdr').removesuffix(b'_shipping')
        prefix, _, role = stem.rpartition(b'_')
        if role not in (b'emit', b'spawn', b'update'):
            return
        emitter, stride = particle_widths(code)
        group = effects.setdefault(prefix, {})
        group[role] = (shader, emitter, stride)

    def collect(name, data):
        if data[:4] == b'\1\0\0\0':
            for stage in (1, 2):
                result = graphics_record(name, data, (stage,))
                if result:
                    record = result[1][0]
                    standalone[name.rsplit(b'/', 2)[-2]][stage][record[0]] = record
                    return
            stats['unsupported_stage'] += 1
            return
        result = graphics_record(name, data)
        if result:
            kind, stages = result
            pairs.setdefault(tuple(stage[0] for stage in stages), result)
    conflicts = set()
    port = Path(__file__).resolve().parents[1]
    data = Path(os.environ.get('SOTC_DATA_DIR') or port).resolve()
    user = Path(os.environ.get('SOTC_USER_DIR') or data/'user')
    cache = user/'cache'/'sotc_vk_pipelines.bin'
    stamp = user/'cache'/'archive-warmup.json'
    helper = port/'out'/'csdr'/'release'/('sotc-csdr.exe' if os.name == 'nt' else 'sotc-csdr')
    probe = port/'out'/('bb-probe.exe' if os.name == 'nt' else 'bb-probe')
    if (port/'bin'/probe.name).is_file():
        probe = port/'bin'/probe.name
        helper = probe.with_name(helper.name)
    layouts = range(4) if args.all_layouts else [0]
    if args.play or args.compile:
        if not probe.is_file() or not helper.is_file():
            parser.error('Build bb-probe and tools/csdr first')
        if args.play or args.settings:
            sys.path.insert(0, str(port/'launcher'))
            import sotc_launcher_win as launcher
            settings = launcher.load_settings()
            settings['game_dir'] = str(game)
            settings['user_dir'] = str(user)
            os.environ.update(launcher.game_environment(settings))
            os.environ.setdefault('SOTC_WAIT_PRELOAD', '1')
            os.environ.setdefault('SOTC_DRIVER_CACHE_PERIODIC', '0')
            os.environ.setdefault('SOTC_DRIVER_CACHE_IDLE_SAVE', '0')
        signature = {'layouts': list(layouts), 'driver': driver_tag(),
                     'vendor': os.getenv('SOTC_GPU_VENDOR', ''),
                     'compute_only': args.compute_only,
                     'modes': os.getenv('SOTC_MODES', ''), 'lod': os.getenv('SOTC_LOD_FEEDBACK', ''),
                     'files': {str(p): [p.stat().st_size, p.stat().st_mtime_ns]
                               for p in [*archives.values(), probe, helper, Path(__file__)]}}
        if (args.play or args.reuse) and cache.is_file() and cache.stat().st_size > 32 and stamp.is_file():
            if stamp.read_text() == json.dumps(signature, sort_keys=True):
                print('Reusing completed archive warmup.', flush=True)
                if args.play:
                    raise SystemExit(launcher.play_without_window(settings))
                return
    with ExitStack() as stack:
        decoder = None
        if helper.is_file():
            decoder = stack.enter_context(subprocess.Popen([str(helper)], stdin=subprocess.PIPE,
                                                            stdout=subprocess.PIPE))
        for path in sorted(archives.values()):
            for shader, record in shaders(path, stats, decoder, collect, particle):
                if programs.setdefault(shader, record) != record:
                    conflicts.add(shader)
    for shader in conflicts:
        del programs[shader]
    # Engine passes keep the two stages in separate files. Link by the
    # exported semantics, using the shared fullscreen vertex group for
    # fragment-only passes. Do not fabricate tessellation or geometry stages.
    screen = standalone[b'vs_fullscreen'][1]
    for vh, vs in screen.items():
        if not vs[1][21]:
            pairs.setdefault((vh, 0), (b'depth', (vs,)))
    for group, stages in standalone.items():
        vertices = stages[1] or screen
        if group == b'runtimepbrlighting':
            # Directional lights also use the shared fullscreen triangle.
            vertices = vertices | screen
        for fh, fs in stages[2].items():
            ins = fs[1][40]
            required = set(fs[1][len(fs[1])-4*((ins+1)//2):][:2*ins:2])
            for vh, vs in vertices.items():
                outs = vs[1][21]
                supplied = set(vs[1][len(vs[1])-4*((outs+1)//2):][:2*outs:2])
                if required <= supplied:
                    pairs.setdefault((vh, fh), (group, (vs, fs)))
    for group in effects.values():
        # Emit touches only the common prefix. Sibling spawn/update programs
        # often read additional fields at the end of the same emitter record.
        emitter = max(e for _, e, _ in group.values())
        for role, (shader, _, stride) in group.items():
            widths.setdefault(shader, (emitter, stride, (b'emit', b'spawn', b'update').index(role)+1))
    print(dict(stats), 'conflicts', len(conflicts), 'unique compute', len(programs), flush=True)
    print('Graphics pairs', len(pairs), collections.Counter(
        kind for kind, _ in pairs.values()).most_common(16), flush=True)
    if not (args.compile or args.play):
        return
    if not programs:
        raise SystemExit('No compatible compute programs')
    with tempfile.TemporaryDirectory() as temp:
        manifest = Path(temp) / 'compute.bin'
        graphics = Path(temp) / 'graphics.bin'
        retry = Path(temp) / 'retry.bin'
        write_graphics(graphics, pairs)
        with manifest.open('wb') as out:
            out.write(struct.pack('<4sI', b'SCW2', len(programs)))
            for shader, (regs, code) in sorted(programs.items()):
                out.write(struct.pack('<Q9I', shader, *regs, len(code), *widths.get(shader, (0, 0, 0))))
                out.write(code)
        env = dict(os.environ, SOTC_GAME_DIR=str(game), BB_GPU_LOG='error',
                   SOTC_WINDOW_BEHIND='1', BB_FULLSCREEN='0',
                   SOTC_WARMUP_ONLY='1', SOTC_WAIT_PRELOAD='1', SOTC_DRIVER_CACHE_PERIODIC='1')
        # Debug wrappers belong to the game. Workers need their own log pipes.
        env.pop('SOTC_WRAP', None)
        data.mkdir(parents=True, exist_ok=True)
        for layout in layouts:
            print(f'Compiling layout {layout + 1} of {len(layouts)}', flush=True)
            env['SOTC_ARCHIVE_LAYOUT'] = str(layout)
            log = data/f'archive-{layout}.log'
            batches = 0
            missed = {}
            with log.open('wb') as output:
                # Release the driver's temporary objects before the graphics batch.
                env.pop('SOTC_ARCHIVE_GRAPHICS', None)
                if not os.getenv('SOTC_ARCHIVE_REPORT'):
                    env.pop('SOTC_ARCHIVE_REPORT', None)
                env['SOTC_ARCHIVE_COMPUTES'] = str(manifest)
                for batch in (['compute'] if args.compute_only else ['compute', 'graphics', 'retry']):
                    if batch == 'retry' and not missed:
                        break
                    batches += 1
                    print(f'Building {batch} candidates', flush=True)
                    if batch == 'graphics':
                        del env['SOTC_ARCHIVE_COMPUTES']
                        env['SOTC_ARCHIVE_REPORT'] = '1'
                        env['SOTC_ARCHIVE_GRAPHICS'] = str(graphics)
                    if batch == 'retry':
                        env['SOTC_ARCHIVE_GRAPHICS'] = str(retry)
                    run = '--run' if getattr(sys, 'frozen', False) else str(port/'sotc.py')
                    subprocess.run([sys.executable, run], env=env, cwd=port,
                                   stdout=output, stderr=subprocess.STDOUT, check=True)
                    if batch == 'graphics':
                        missed = missing_pairs(pairs, log.read_bytes())
                        if missed:
                            print(f'Retrying {len(missed)} graphics pairs separately', flush=True)
                            write_graphics(retry, missed)
            lines = log.read_bytes().splitlines()
            summary = [line for line in lines if line.startswith((b'SOTC archive compute:',
                                                                   b'SOTC archive graphics:'))]
            if (len(summary) != batches
                    or lines.count(b'SOTC standalone warm-up complete') != len(summary)
                    or not cache.is_file() or cache.stat().st_size <= 32):
                raise SystemExit(f'Incomplete warmup, check {log}')
            if not args.compute_only:
                remaining = missing_pairs(pairs, log.read_bytes())
                print(f'Graphics coverage {len(pairs) - len(remaining)}/{len(pairs)} pairs', flush=True)
                if remaining:
                    raise SystemExit(f'Incomplete graphics batch, check {log}')
            for line in summary:
                print(line.decode(), flush=True)
        temporary = stamp.with_suffix('.tmp')
        temporary.write_text(json.dumps(signature, sort_keys=True))
        temporary.replace(stamp)
    if args.play:
        raise SystemExit(launcher.play_without_window(settings))


if __name__ == '__main__':
    main()
