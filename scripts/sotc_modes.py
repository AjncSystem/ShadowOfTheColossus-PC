#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""sotc: game modes and engine settings for Shadow of the Colossus EU 1.01 (CUSA08809) and US 1.00
(CUSA08034), the same eboot build.

    python scripts/sotc_modes.py GAME --out out --modes af16,fps60 --cvars "r_motionBlurEnable=0 ..."

Writes two files for the loader:
  out/patches.bin  code patches (BBPATCH2, bb-probe --patches):
                   fps60  removes the game's 30 FPS cap (illusion's GoldHEN patch, the shadPS4
                          SotC fork's "SotC-Modes")
                   fps60game  the game's own 60 FPS target (PS4 Pro Performance mode): it asks for
                          60 FPS and its timing follows
                   --render WxH (e.g. 3840x1600)  the game renders at this size instead of
                          1920x1080, with its aspect for the cameras (Hor+: a wider view, not a
                          stretched one); PS4 mode only, the PS4 Pro path keeps its sizes
                   --render window  the size of the game window, known only once bb-probe has
                          opened it: these writes go to out/render-sites.bin instead, and
                          bb-probe fills them in from the window (src/render_window.c)
  out/cmdline.bin  the engine command line the game appends to its own (SOTCCMD1,
                   bb-probe --sotc-cmdline): cvars of the Bluepoint engine, e.g.
                   +r_motionBlurEnable=0. Modes that are only cvars:
                   af16   16x anisotropic filtering on every texture
                   hdr    the game's HDR rendering (needs the HDR10 output: Windows HDR on)
The original bytes are checked first: another game version gets neither file's changes.
"""
import argparse
import os
import re
from pathlib import Path
import struct
from prepare import parse_self, sfo

# The supported releases: title ID -> (region, version shown). The EU 1.01 update has no eboot
# (only Arabic text), so both run the same eboot, byte for byte in code and data.
GAMES = {'CUSA08809': ('EU', '01.01'), 'CUSA08034': ('US', '01.00')}
SUPPORTED = 'EU 1.01 / US 1.00'
BASE = 0x400000
# The lea that loads the string the game appends to its command line ("+VSyncWindow=10%").
CMDLINE_LEA = 0x009367b9
CMDLINE_ORIGINAL = '+VSyncWindow=10%'
# Code patches: mode -> [(address, expected original bytes, new bytes)]
MODES = {
    'fps60': [
        # the frame limiter's import stub (sceVideoOutSetFlipRate) returns 0
        (0x01390090, bytes.fromhex('ff25a20567'), bytes.fromhex('31c0c3')),
    ],
    # Room for 4x the grass, for the longer grass distances: the virtual geometry buffers (80-byte
    # blades and their index list) hold 0x18000; the grass compute drops every blade past that, the
    # farthest patches first: a band of grass pops in and out ahead once the grass distance is raised.
    'grassbuf': [
        (0x004d92b9, bytes.fromhex('b900800100'), bytes.fromhex('b900000600')),
        (0x004d92e5, bytes.fromhex('b900800100'), bytes.fromhex('b900000600')),
        # the patch chunks (up to 64 blades each) the grass compute fills: 0x8000 of 16 bytes
        (0x004d928d, bytes.fromhex('b900800000'), bytes.fromhex('b900000200')),
        # the weed blades (80 bytes): 0x24000
        (0x004d9311, bytes.fromhex('b900400200'), bytes.fromhex('b900000900')),
        # the companion 0x8000 batch limits (#548): the CullBatches output / PrepPlacementArgs
        # input buffer (16 bytes) and the maxBatches the two CullBatches paths write into its
        # constant buffer
        (0x004d9261, bytes.fromhex('b900800000'), bytes.fromhex('b900000200')),
        (0x004da41a, bytes.fromhex('c785e0f8ffff00800000'), bytes.fromhex('c785e0f8ffff00000200')),
        (0x004ddfef, bytes.fromhex('c785e0f8ffff00800000'), bytes.fromhex('c785e0f8ffff00000200')),
    ],
    # The engine's own 60 FPS target, the one of the PS4 Pro Performance mode: TargetFramesPerSeconds
    # 1 (60 FPS) where the game sets 2 (30 FPS), i.e. the graphics mode code on a PS4 (0x70a6d0) and
    # the options code without the Performance mode (0x49a2d8). The game then asks flip rate 0 itself
    # and its timing code (display+0x28: 59.94 instead of 29.97) keeps step: without it, some physics
    # and timers run twice as fast at 60 FPS (AjncSystem #100, #120, #49).
    'fps60game': [
        (0x00b0a7a6, bytes.fromhex('c745b802000000'), bytes.fromhex('c745b801000000')),
        (0x0089a47f, bytes.fromhex('c7458402000000'), bytes.fromhex('c7458401000000')),
        (0x0089a499, bytes.fromhex('c7458002000000'), bytes.fromhex('c7458001000000')),
        # The PS4 Pro path of the same graphics mode code: Cinematic (mode 2) sets 2 there, so in
        # Pro mode the game ran at 60 FPS on a 30 FPS clock and physics ran twice as fast: the 5th
        # colossus (Avion) flew up forever (#421, #425); its Performance mode (1) was fine.
        (0x00b0a886, bytes.fromhex('c745c802000000'), bytes.fromhex('c745c801000000')),
    ],
}
# The game's time step (0x65ccc0). It is not the real frame time: it is the target's frame time D
# (1/29.97 s, or 1/59.94 with fps60game) plus or minus whole multiples of D * this cvar (0.5; the
# name is spelled as in the engine), the rest carried to the next frame. So frames shorter than
# D/2 on average get a step of 0 now and then: above 60 FPS with the 30 FPS target (fps60, or 60
# FPS / unlimited chosen in game after a start at 30), above 120 FPS with fps60game. The game still
# runs such a frame, but characters do not read their orders in it (0xa31bd0 returns at step 0) while
# scripts clear them at their next turn. An order given once is lost when the frame that should read
# it has step 0: the last fight's shaman then never plays the animation that ends the scene (seen
# frame by frame, 29 Dec: 2 of 4 runs stuck with half the steps at 0, 0 of 4 with 0.25).
# 0.25 halves the grain: no step of 0 up to twice that rate. The game's speed stays the real
# time's, since the rest is still carried. SOTC_STEP_TOLERANCE=0.5 is the game's own value.
STEP_CVAR = 'gameDeltaTimeCorrectionTolorance'
STEP_TOLERANCE = 0.25


def step_cvar(value):
    """The cvar for SOTC_STEP_TOLERANCE ('' = the port's), or None for the game's own 0.5. The engine
    loops while the rest is over the grain, so 0 would hang it; above 0.5 more steps are 0."""
    tolerance = STEP_TOLERANCE
    if value.strip():
        try:
            tolerance = float(value)
        except ValueError:
            tolerance = 0.0
        if not 0.05 <= tolerance <= 0.5:
            raise SystemExit(f'SOTC_STEP_TOLERANCE={value}: a number from 0.05 to 0.5')
    return None if tolerance == 0.5 else f'{STEP_CVAR}={tolerance:g}'


# Modes made of cvars only.
CVAR_MODES = {
    'fps60game': ['TargetFramesPerSeconds=1'],  # until the options code runs (MODES above)
    'af16': ['progSamplerAnisoLevel=16', 'progSamplerAnisoLevel_BasePS4=16', 'progSamplerAnisoLevel_Perf=16',
             'progSamplerAnisoLevel_Cinematic=16', 'linearSamplerAnisoLevel=16'],
    # the game's HDR path (sotc.py also turns on the HDR10 output, BB_HDR): r_WantsHDR_Game is
    # its menu option (2 = on); r_WantsHDR=0 leaves the switch to that menu
    'hdr': ['r_WantsHDR=0', 'r_WantsHDR_Game=2'],
}
# Render size (PS4 mode; the PS4 Pro values next to them stay): (address, kind, original).
# 'W'/'H' an integer immediate (the last 4 bytes of the instruction at address), 'w'/'h' a float
# (the PS4 entry of a [PS4, Pro] table), 'w2'/'h2' half of it, 'a' the aspect float W/H,
# 'P' the render target pool (322.5 MiB at 1080p, scaled by the pixel count), 'v' the width of a
# 1080 line canvas of the render's aspect (1080 * W/H).
# Page allocator (0x41a1e0): it carves a new chunk only when the free-page tally at pool+0x74 is
# 0, and the tally drifts above the bitmap's real free count. With the bitmap empty and the tally
# not 0, the scan found no bit and read bitmap[-1] (crash at 0x41a371). On a failed scan: tally 0,
# then the game's own path for a tally of 0 (0x41a1e0: the other pool when this one has no chunk
# left, else carve one) and scan again. That path takes eax 0 and ecx = the pages gathered so far
# ([rbp-0x60]); the scan loop left the bitmap's word count in ecx. Up to 0.81.2 the patch entered at
# 0x41a1f1 with it: pages missing = 2 - 0x8f0 (#558), so the block mapped the whole free run over
# the blocks after it, and a pool with no chunk left crashed at 0x41a2c0 (read of 0x58) without
# trying the other pool. tests/test_page_allocator.py runs the game's code with the patch.
#   xor eax,eax; mov [r14+0x74],eax; mov ecx,[rbp-0x60]; jmp 0x41a1e0; nop
POOL_FIX = (0x41a321, bytes.fromhex('eb34666666662e0f1f840000000000'),
            bytes.fromhex('31c0' '41894674' '8b4da0' 'e9b1feffff' '90'))
# The projected decals (stains, moss, cracks) are culled with the rest of the scene. The game culls its scene
# on the GPU in the frame's first job (0x4c6670), but its decals in a dispatch recorded after the shadow maps
# (0x4c53d0), and its render thread waits for that dispatch's label (0x51e1cf) to know which ones to draw. The
# port writes a label when its draw thread gets there: after every shadow draw of the frame. What the game
# builds after the decals cannot be sent until then, so the draw thread runs out of work once per frame. The
# decals' cull only needs what the main view's cull has just used (camera, section list, occluder depth map),
# so it is recorded right behind it, in the first job. Same shader, same inputs, same decals drawn. RX 6800 XT, i7-12700KF, 30 Dec:
# 43.8 -> 59.8 FPS at the temple's door after the 1st colossus, 68.2 -> 73.1 inside the Shrine.
# SOTC_DECAL_CULL=0 keeps the game's order. Source of the added code: scripts/sotc_decals.S.
DECAL_CULL = [
    # the added code, over a function nothing calls: the main view's label, then the decals' cull
    (0x005a8dd0, bytes.fromhex('554889e54157415641554154534883ec2848894db84989ff4863c24989f4458b5c8768418b84879800000048'),
     bytes.fromhex('50e8ea97eeff498b8424e00000004987842498000000488904244c89e7e80ec4f1ff584989842498000000c3')),
    # the decals' label is cleared with the other two before the job starts (xmm1 is 0 there):
    # vmovsd [rax+0x40], xmm1; vmovsd [rax+0x68], xmm1; vmovsd [rax+0x78], xmm1; nop
    (0x004ca99b, bytes.fromhex('48c740400000000048c7406800000000'),
     bytes.fromhex('c5fb114840c5fb114868c5fb11487890')),
    # the end of the job: call 0x4925c0 (the main view's label) -> call the added code
    (0x004c7264, bytes.fromhex('e857b3fcff'),
     bytes.fromhex('e8671b0e00')),
    # the later job is not launched: je -> jmp
    (0x004c549c, bytes.fromhex('0f8490000000'),
     bytes.fromhex('e99100000090')),
]
# Above this many rendered pixels the larger render target pool pushes the game's free system
# memory figure under texturePoolReserveSystemMemMiBs (220), and the texture streamer drops every
# texture to mip 3 every second or so (fine textures flicker). Reserve 0 there; it needs POOL_FIX.
# sotc: #455: any render size above 1920x1080 (it was 4.2 million pixels): the render target pool
# grows with the size, and at 2560x1080 (21:9, which turns PS4 Pro mode off) the reserve held the
# textures back; with it at 0 they reached the finest level in ~4 min, FPS and stability unchanged.
LOW_MEM_PIXELS = 1920 * 1080
RENDER_SITES = [
    # display init (0x495a90): back buffer, display targets, scene size. The display object's
    # aspect (0x495b3e, WIDE_ASPECT) is added in render_patches: the 3D scene and the HUD's health
    # bar both read it.
    (0x00495bec, 'H', 'b938040000'), (0x00495bf7, 'W', 'b880070000'),
    (0x00495c91, 'W', 'ba80070000'), (0x00495c96, 'H', 'b938040000'),
    (0x00495d34, 'W', 'ba80070000'), (0x00495d39, 'H', 'b938040000'),
    (0x00495d61, 'W', 'b880070000'), (0x00495d7c, 'H', 'b938040000'),
    # the render target allocator: its check for the PS4 size, its pool (PS4 Pro: 573 MiB)
    (0x0049b693, 'W', '3d80070000'), (0x0049b6c6, 'H', '817c242038040000'),
    (0x0049b74f, 'P', 'be00002814'),
    # render target sizes
    (0x004a2ae9, 'W', '41be80070000'), (0x004a2af2, 'H', '41bf38040000'),
    # display width / height getters
    (0x0056f2f3, 'W', 'b880070000'), (0x0056f313, 'H', 'b838040000'),
    (0x00662ac6, 'W', 'c705109ac80280070000'), (0x00662ad0, 'H', 'c7050a9ac80238040000'),
    # viewport descriptors {W, H, ...}
    (0x00ab5888, 'W', 'c7054a2db80280070000'), (0x00ab5899, 'H', 'c7053d2db80238040000'),
    (0x00ab5978, 'W', 'c70780070000'), (0x00ab597e, 'H', 'c7470438040000'),
    (0x00ab6001, 'W', 'c70080070000'), (0x00ab6007, 'H', 'c7400438040000'),
    # float tables [PS4, Pro]: pixel sizes and screen centres
    (0x013c34a0, 'w', '0000f044'), (0x013c34a8, 'h', '00008744'),
    (0x013d7518, 'w', '0000f044'), (0x013d7520, 'h', '00008744'),
    (0x01667f14, 'w', '0000f044'), (0x01667f1c, 'h', '00008744'),
    (0x01667f24, 'w', '0000f044'), (0x01667f2c, 'h', '00008744'),
    (0x01667f34, 'w', '0000f044'), (0x01667f3c, 'h', '00008744'),
    (0x01667f44, 'w2', '00007044'), (0x01667f4c, 'w2', '00007044'),
    (0x01667f54, 'w', '0000f044'), (0x01667f5c, 'h', '00008744'),
    (0x01667f64, 'w2', '00007044'), (0x01667f6c, 'h2', '00000744'),
    (0x01667f74, 'w2', '00007044'), (0x01667f7c, 'h2', '00000744'),
    (0x01667f84, 'w', '0000f044'), (0x01667f8c, 'h', '00008744'),
    (0x01667f94, 'w2', '00007044'), (0x01667f9c, 'h2', '00000744'),
    # the default camera's aspect (16/9)
    (0x0166633c, 'a', '398ee33f'),
    # HUD gauges: {0, 0, 1920.0, h} rectangles the stamina bar's fill is laid out in, in units of a
    # 1080 line canvas ('v': 1080 * W/H, not the render width: with DLSS the render is smaller and
    # the bar broke again). Left at 1920 the yellow bar stopped short of the grip circle in 21:9
    # and filled the wrong way (#301, found with SOTC_RENDER_EXTRA and the user's tests, 26 Oct).
    (0x008e2cf1, 'v', 'c78550feffff0000f044'),
    (0x00920309, 'v', 'c78560feffff0000f044'),
]
WIDE_ASPECT = (0x00495b3e, 'a', 'c74304398ee33f')  # the display object's aspect (16/9)
# sotc: Vert+ for windows taller than 16:9. The camera projection (0x5580a0: out, &fov, reversed
# depth flag, aspect, near, far) builds m11 = 1/tan(fov/2) and m00 = m11/aspect from a vertical
# FOV, so a narrower aspect keeps the height and loses the sides (Hor-). It is rewritten in place
# (same prologue, 174 of its 192 bytes): the depth terms are stored before the tan call, and when
# the aspect is the window's (within 4 ulps; the main camera passes the display object's aspect)
# m11 = (A*9/16)/tan(fov/2), so m00 = 1/((16/9)*tan(fov/2)): the horizontal view of 16:9, with
# more above and below. Other aspects (light and probe cameras) keep the original matrix.
VERT_PLUS_AT = 0x005580a0
VERT_PLUS_ORIGINAL = (
    '554889e54156534883ec10c5fa1155e8c5fa114decc5fa1145e44189d64889fbc5fa1006c5fa5905402ce500'
    'e83f73e300c5fa100d372ce5004584f6c5f25ec0c5fa5e55e47414c5fa1065e8c5fa106decc5d25cccc5d25ed9'
    'eb12c5fa1065e8c5fa106decc5da5ccdc5da5ed9c5d259e4c5d85725172ce500c5fa1113c5e857d24889d8c5f8'
    '115304c5fa114314c5f8115318c5fa115b2848c7432c0000803fc7433400000000c5da5ec9c5fa114b38c7433c'
    '000000004883c4105b415e5dc3')
# {ADD} = 4 - bits(A), {INVK} = A*9/16 (float). Source: scripts/sotc_vertplus.S.
VERT_PLUS_CODE = (
    '554889e54156534883ec104889fbc5fa1145e484d2740ac5f25cdac5f25ee3eb08c5ea5cd9c5ea5ee3c5f259ea'
    'c5d0572d5b2ce500c5d25eebc5fa116328c5fa116b38c5e857d2c5f8115304c5f811531848c7432c0000803f'
    '31c9894b34894b3cc5fa1006c5fa5905ff2be500e8fe72e300c5fa100df62be5008b45e405{ADD}83f8087709'
    'b8{INVK}c5f96ec8c5f25ec0c5fa114314c5fa5e45e4c5fa11034889d84883c4105b415e5dc3')
RT_POOL = 0x14280000
# Render sizes the patches take (the launcher's grid, RENDER_ALIGN; upstream's limits).
RENDER_MIN, RENDER_MAX, RENDER_ALIGN = (640, 360), (7680, 4320), 8
# The game's own size (no render size patches) and the base of the per-size values.
RENDER_BASE = (1920, 1080)
RENDER_WINDOW = 'window'
# EU 1.01 / US 1.00: the command line lea and the fps60 site.
VERSION_CHECKS = [(CMDLINE_LEA, bytes.fromhex('488d352debad00')), (0x01390090, bytes.fromhex('ff25a20567'))]
CVAR = re.compile(r'^[A-Za-z_][A-Za-z0-9_]*((=[-+.0-9A-Za-z_%]+)|(\([-+.0-9A-Za-z_,% ]*\)))?$')  # NAME=VALUE, NAME(ARGS) or a flag such as nointro


def image_bytes(elf, ph, vaddr, length):
    for p in ph:
        if p['type'] in (1, 0x61000010) and p['vaddr'] <= vaddr and vaddr + length <= p['vaddr'] + p['filesz']:
            offset = p['offset'] + vaddr - p['vaddr']
            return bytes(elf[offset:offset + length])
    return None


def title_id(game):
    """TITLE_ID of the game folder's sce_sys/param.sfo, '' without one."""
    try:
        return str(sfo((Path(game) / 'sce_sys' / 'param.sfo').read_bytes()).get('TITLE_ID', ''))
    except (OSError, ValueError):
        return ''


def game_serial(game):
    """The supported title ID of a game folder; CUSA08809 (EU) when it can't be read."""
    serial = title_id(game)
    return serial if serial in GAMES else next(iter(GAMES))


def save_template(root, serial):
    """The save folder of the game serial in root (<root>/<serial>), else the other release's
    (EU and US run the same build, so their saves are expected to load in either); None."""
    for candidate in (serial, *GAMES):
        if (Path(root) / candidate).is_dir():
            return Path(root) / candidate
    return None


def is_supported(elf, ph):
    return all(image_bytes(elf, ph, address - BASE, len(original)) == original for address, original in VERSION_CHECKS)


def render_pool(w, h):
    """The render target pool for WxH: the PS4 one (1080p) scaled by the pixels, 64 KiB pages."""
    pool = max(RT_POOL, RT_POOL * w * h // (RENDER_BASE[0] * RENDER_BASE[1]))
    return (pool + 0xffff) & ~0xffff


def is_wide(w, h):
    """True for a WxH wider than 16:9 by more than 2% (the launcher's is_wide)."""
    return w * 9 > h * 16 * 1.02


def is_tall(w, h):
    """True for a WxH taller than 16:9 by more than 2% (Vert+)."""
    return h * 16 > w * 9 * 1.02


def vert_plus_patch(w, h, overscan=1.0):
    """The projection rewrite for a WxH window (VERT_PLUS_AT), padded with int3. overscan > 1: the
    view opened that much both ways (FSR 3 overscan: the window's view is the centre 1/overscan)."""
    bits = struct.unpack('<I', struct.pack('<f', w / h))[0]
    invk = min(w / h * RENDER_BASE[1] / RENDER_BASE[0], 1.0) / overscan
    code = bytes.fromhex(VERT_PLUS_CODE.format(ADD=struct.pack('<I', (4 - bits) & 0xffffffff).hex(),
                                               INVK=struct.pack('<f', invk).hex()))
    return code + b'\xcc' * (len(bytes.fromhex(VERT_PLUS_ORIGINAL)) - len(code))


def render_values(w, h):
    """The bytes each kind of render size site gets for WxH (src/render_window.c computes the same)."""
    return {'W': struct.pack('<I', w), 'H': struct.pack('<I', h), 'w': struct.pack('<f', w),
            'h': struct.pack('<f', h), 'w2': struct.pack('<f', w / 2), 'h2': struct.pack('<f', h / 2),
            'a': struct.pack('<f', w / h), 'P': struct.pack('<I', render_pool(w, h)),
            'v': struct.pack('<f', RENDER_BASE[1] * w / h)}


def render_sites(elf, ph):
    """(image offset, kind) of every render size write, after checking each site's original bytes;
    the display object's aspect (WIDE_ASPECT) has the kind 'A': written only when the size is wide,
    or tall with Vert+ (aspect_switch). SystemExit when a site does not hold the expected bytes."""
    # SOTC_RENDER_KEEP=<addr>,<addr>: sites left at the 1920x1080 value (finding the HUD's sites,
    # #301: health and stamina bars stretched in 21:9).
    keep = {int(a, 16) for a in os.environ.get('SOTC_RENDER_KEEP', '').replace(' ', ',').split(',') if a}
    sites = []
    for address, kind, original in [*RENDER_SITES, (WIDE_ASPECT[0], 'A', WIDE_ASPECT[2])]:
        original = bytes.fromhex(original)
        if image_bytes(elf, ph, address - BASE, len(original)) != original:
            raise SystemExit(f'render size: unexpected bytes at {address:#x}')
        if address in keep:
            print(f'Render size: {address:#x} kept at 1920x1080')
            continue
        length = 4  # every value is 4 bytes, at the end of its instruction or table entry
        sites.append((address - BASE + len(original) - length, kind))
    # SOTC_RENDER_EXTRA=<addr>,<addr>: more 4-byte floats of 1920/960/1080/540 to scale (finding
    # the stamina bar's site, #301).
    extra = {1920.0: 'w', 960.0: 'w2', 1080.0: 'h', 540.0: 'h2'}
    for a in os.environ.get('SOTC_RENDER_EXTRA', '').replace(' ', ',').split(','):
        if not a:
            continue
        address = int(a, 16)
        current = struct.unpack('<f', image_bytes(elf, ph, address - BASE, 4))[0]
        if current not in extra:
            raise SystemExit(f'render size: {address:#x} holds {current}, not 1920/960/1080/540')
        sites.append((address - BASE, extra[current]))
        print(f'Render size: {address:#x} {current:g} scaled too')
    original = bytes.fromhex(VERT_PLUS_ORIGINAL)
    if image_bytes(elf, ph, VERT_PLUS_AT - BASE, len(original)) != original:
        raise SystemExit(f'render size: unexpected bytes at {VERT_PLUS_AT:#x}')
    return sites


def aspect_switch(w, h):
    """(display aspect written, Vert+ written) for WxH: the display object's aspect also sets the
    3D scene's. Left at 16:9 (C2, for #301) the scene was the 16:9 image stretched sideways in
    21:9 and 32:9 (#327, #331, #341; the moon of the opening is not round): on by default above
    16:9, and the health bar's grey stub in 21:9 (#301) comes back with it; SOTC_WIDE_ASPECT=0
    keeps 16:9 (stretched scene, no stub). Taller than 16:9 the display aspect follows the size
    too, with the projection kept at the 16:9 horizontal view (Vert+, VERT_PLUS_AT); left at 16:9
    the scene was the 16:9 image squeezed sideways. SOTC_VERT_PLUS=0 keeps the squeeze."""
    vert_plus = is_tall(w, h) and os.environ.get('SOTC_VERT_PLUS', '1') == '1'
    aspect = os.environ.get('SOTC_WIDE_ASPECT', '1' if is_wide(w, h) or vert_plus else '0') == '1'
    return aspect, vert_plus


def parse_render_size(size):
    match = re.fullmatch(r'(\d+)x(\d+)', size)
    if not match:
        raise SystemExit(f'bad render size {size!r} (WxH, e.g. 3840x1600)')
    w, h = int(match[1]), int(match[2])
    if not (RENDER_MIN[0] <= w <= RENDER_MAX[0] and RENDER_MIN[1] <= h <= RENDER_MAX[1]) or w % RENDER_ALIGN or h % RENDER_ALIGN:
        raise SystemExit(f'render size {size}: {RENDER_MIN[0]}x{RENDER_MIN[1]} to {RENDER_MAX[0]}x{RENDER_MAX[1]}, '
                         f'multiples of {RENDER_ALIGN}')
    return w, h


def render_patches(elf, ph, size):
    """The writes for render size WxH; SystemExit when a site does not hold the expected bytes."""
    w, h = parse_render_size(size)
    values = render_values(w, h)
    aspect, vert_plus = aspect_switch(w, h)
    writes = []
    for offset, kind in render_sites(elf, ph):
        if kind == 'A':
            if aspect:
                writes.append((offset, values['a']))
        else:
            writes.append((offset, values[kind]))
    # sotc (#480, #533): SOTC_FG_OVERSCAN=<k> (FSR 3 overscan): the render size given is the
    # window's times k and the view is opened by k, so the window shows the centre unchanged.
    overscan = float(os.environ.get('SOTC_FG_OVERSCAN', '1') or 1)
    if overscan > 1.0 and not is_wide(w, h) and not is_tall(w, h):
        writes.append((VERT_PLUS_AT - BASE, vert_plus_patch(w, h, overscan)))
        print(f'Render size: view opened {overscan:g}x for {w}x{h} (overscan)')
    elif vert_plus:
        writes.append((VERT_PLUS_AT - BASE, vert_plus_patch(w, h)))
        print(f'Render size: Vert+ for {w}x{h}')
    return writes


def render_table(elf, ph):
    """--render window: out/render-sites.bin, the render size writes for bb-probe to fill in once
    the game window exists (src/runtime_render_window.c, which also picks the render size). Little
    endian: 'SOTCRS01'; the render target pool at the game's own size, the pixels above which the
    texture pool reserve goes to 0 (cmdline-large.bin), the smallest and largest render size, its
    grid and the game's own size; then the sites (count, then image offset and kind, 4 bytes, NUL
    padded); then the Vert+ rewrite (image offset, the code with ADD and INVK at 0, and their
    positions)."""
    sites = render_sites(elf, ph)
    blob = struct.pack('<8sQQ', b'SOTCRS01', RT_POOL, LOW_MEM_PIXELS)
    blob += struct.pack('<7Q', *RENDER_MIN, *RENDER_MAX, RENDER_ALIGN, *RENDER_BASE)
    blob += struct.pack('<Q', len(sites))
    for offset, kind in sites:
        blob += struct.pack('<Q4s', offset, kind.encode('ascii'))
    code = VERT_PLUS_CODE.format(ADD='{ADD}', INVK='{INVK}')
    add, invk = code.index('{ADD}') // 2, code.replace('{ADD}', '00000000').index('{INVK}') // 2
    template = bytes.fromhex(code.replace('{ADD}', '00000000').replace('{INVK}', '00000000'))
    template += b'\xcc' * (len(bytes.fromhex(VERT_PLUS_ORIGINAL)) - len(template))
    blob += struct.pack('<QQ', VERT_PLUS_AT - BASE, len(template)) + template + struct.pack('<QQ', add, invk)
    return blob


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('game', type=Path)
    parser.add_argument('--out', type=Path, default=Path(__file__).resolve().parent.parent / 'out')
    parser.add_argument('--modes', default='', help='comma-separated: ' + ', '.join([*MODES, *CVAR_MODES]))
    parser.add_argument('--cvars', default='', help='engine cvars NAME=VALUE separated by spaces')
    parser.add_argument('--render', default='', help='render size WxH instead of 1920x1080, e.g. 3840x1600, or '
                        'window (the game window\'s, set by bb-probe)')
    args = parser.parse_args()
    elf, _, ph, _, _ = parse_self((args.game / 'eboot.bin').read_bytes())
    supported = is_supported(elf, ph)
    writes, cvars = [], []
    if supported and image_bytes(elf, ph, POOL_FIX[0] - BASE, len(POOL_FIX[1])) == POOL_FIX[1]:
        writes.append((POOL_FIX[0] - BASE, POOL_FIX[2]))
    if supported and os.environ.get('SOTC_DECAL_CULL', '1') != '0':
        if all(image_bytes(elf, ph, address - BASE, len(original)) == original for address, original, _ in DECAL_CULL):
            writes += [(address - BASE, data) for address, _, data in DECAL_CULL]
            print('Decals: culled with the scene')
        else:
            print('Decals: unexpected bytes, the game\'s own order kept')
    for mode in filter(None, (m.strip().lower() for m in args.modes.split(','))):
        if mode not in MODES and mode not in CVAR_MODES:
            raise SystemExit(f'unknown mode {mode!r} (known: {", ".join([*MODES, *CVAR_MODES])})')
        if not supported:
            print(f'Mode {mode}: this eboot is not {SUPPORTED}, not applied')
            continue
        writes += [(address - BASE, data) for address, _, data in MODES.get(mode, [])]
        cvars += CVAR_MODES.get(mode, [])
        print(f'Mode {mode}: on')
    table = args.out / 'render-sites.bin'
    large_cmdline = False
    if args.render == RENDER_WINDOW:
        if supported:
            table.write_bytes(render_table(elf, ph))
            print('Render size: the game window\'s (bb-probe)')
            large_cmdline = (POOL_FIX[0] - BASE, POOL_FIX[2]) in writes
        else:
            print(f'Render size: this eboot is not {SUPPORTED}, the game window\'s size is not applied')
    elif args.render and args.render != '1920x1080':
        if supported:
            writes += render_patches(elf, ph, args.render)
            print(f'Render size {args.render}: on')
            w, h = map(int, args.render.split('x'))
            if w * h > LOW_MEM_PIXELS and (POOL_FIX[0] - BASE, POOL_FIX[2]) in writes:
                cvars.append('texturePoolReserveSystemMemMiBs=0')
        else:
            print(f'Render size {args.render}: this eboot is not {SUPPORTED}, not applied')
    elif float(os.environ.get('SOTC_FG_OVERSCAN', '1') or 1) > 1.0 and supported:
        # sotc (#480, #533): the overscan without a render size of its own (PS4 Pro mode keeps
        # its render sizes): only the view, opened by k for the 16:9 window.
        overscan = float(os.environ['SOTC_FG_OVERSCAN'])
        writes.append((VERT_PLUS_AT - BASE, vert_plus_patch(1920, 1080, overscan)))
        print(f'Render size: view opened {overscan:g}x at the game\'s own render size (overscan)')
    # sotc: PS4 Pro mode too (SOTC_NEO=1): its larger render targets push the game's free system
    # memory figure under the reserve as well, and with Maximum textures the streamer's constant
    # drops showed as colour garbage after loads (user, 26 Oct: 1 hour without a crash or
    # garbage outside two areas with it). SOTC_POOL_RESERVE=0/1 forces the reserve off/on.
    pool_fix = (POOL_FIX[0] - BASE, POOL_FIX[2]) in writes
    reserve = os.environ.get('SOTC_POOL_RESERVE', '')
    reserve_off = 'texturePoolReserveSystemMemMiBs=0' in cvars
    if pool_fix and not reserve_off and reserve != '1' and (
            reserve == '0' or os.environ.get('SOTC_NEO') == '1'):
        cvars.append('texturePoolReserveSystemMemMiBs=0')
        reserve_off = True
    elif reserve_off and reserve == '1':
        cvars.remove('texturePoolReserveSystemMemMiBs=0')
        reserve_off = False
    if reserve_off:
        print('Texture pool reserve: 0 (page allocator fix on)')
    # The player's own value (engine cvars, SOTC_CVARS) is the only one sent.
    own_step = any(re.split(r'[=(]', item.lstrip('+'))[0].lower() == STEP_CVAR.lower() for item in args.cvars.split())
    step = step_cvar(os.environ.get('SOTC_STEP_TOLERANCE', '')) if supported and not own_step else None
    if step:
        cvars.append(step)
        print(f'Time step grain: {step}')
    for item in args.cvars.split():
        item = item.lstrip('+')
        if not CVAR.match(item):
            raise SystemExit(f'bad cvar {item!r} (NAME=VALUE or NAME)')
        cvars.append(item)
    if args.render != RENDER_WINDOW or not supported:
        table.unlink(missing_ok=True)
    blob = struct.pack('<8sQQ', b'BBPATCH2', BASE, len(writes))
    for offset, data in writes:
        blob += struct.pack('<QQ', offset, len(data)) + data
    (args.out / 'patches.bin').write_bytes(blob)
    cmdline = args.out / 'cmdline.bin'
    if supported and cvars:
        text = ' '.join([CMDLINE_ORIGINAL, *('+' + c for c in cvars)])
        cmdline.write_bytes(struct.pack('<8sQ', b'SOTCCMD1', CMDLINE_LEA - BASE) + text.encode('ascii'))
    elif cmdline.exists():
        cmdline.unlink()
    # The game window's size: above LOW_MEM_PIXELS bb-probe takes this command line instead, with
    # the texture pool reserve at 0 as for a fixed render size that large.
    large = args.out / 'cmdline-large.bin'
    if large_cmdline and not reserve_off:
        text = ' '.join([CMDLINE_ORIGINAL, *('+' + c for c in cvars), '+texturePoolReserveSystemMemMiBs=0'])
        large.write_bytes(struct.pack('<8sQ', b'SOTCCMD1', CMDLINE_LEA - BASE) + text.encode('ascii'))
    elif large.exists():
        large.unlink()


if __name__ == '__main__':
    main()
