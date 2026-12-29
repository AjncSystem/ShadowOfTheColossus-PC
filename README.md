# Shadow of the Colossus — PC native port · v0.81

<a href="https://recomplauncher.com/game/shadowofthecolossus-pc"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

[Download](../../releases/latest) · [Linux](#linux) · [Changelog](CHANGELOG.md) · [How it works](#how-the-port-works) · [What was fixed and how](#technical-reference-what-was-fixed-and-how) · [SotC Enhance](#-sotc-enhance-press-home-in-game-new-in-v080) · [Trophies](#-trophies-new-in-v080) · [Building](#building)

> [!CAUTION]
> ⚠️ **No game or Sony files are included.** You need your own game dump. Since v0.75 the sound
> plays without anything from your console (built-in mixer); your console's two sound modules are optional. This project is not affiliated with Sony Interactive
> Entertainment or Bluepoint Games.

> [!CAUTION]
> ⚠️ **Install the game on an SSD, NVMe if you can.** Every new area streams hundreds of MB of
> textures and models from the game folder; on a hard disk the area changes stutter far more and
> can freeze for seconds. Put the game dump (and, ideally, the port's folder) on an SSD.

---

**Status: the game can be finished from start to end** (first done in v0.60.3: the last colossus,
the ending and the credits, with high quality textures, PS4 Pro mode and 60 FPS on).

A native Windows and Linux port of the PS4 **Shadow of the Colossus** (Bluepoint, 2018; CUSA08809
EU 1.01 or CUSA08034 US 1.00). The game's own x86-64 code runs directly on the PC's CPU and the PS4
GPU is translated to Vulkan. It is not a full emulator: it is a loader with the system functions the
game needs, in the style of [bloodborne_pc](https://github.com/Supermedo/bloodborne_pc).

| | |
|---|---|
| **Platforms** | Windows 10/11 64-bit · Linux x86-64 (AppImage, glibc 2.38+) |
| **GPU** | Vulkan 1.3 (NVIDIA, AMD, Intel). DLSS / DLSS-G on NVIDIA RTX; FSR 4.1 on Radeon RX 6000+ (FSR 3.1 elsewhere); FSR 1 and FSR 3 frame generation on any GPU |
| **CPU** | x86-64 with AVX. BMI1 / LZCNT / MOVBE are emulated when missing (Sandy/Ivy Bridge), on Windows and on Linux. SSE4a is emulated on Intel |
| **Frame rate** | 30 FPS (as on PS4), 60 FPS through the game's own Performance mode, unlimited; dynamic FPS steps for 60–240 Hz screens |
| **Output** | 720p to 4K, 16:10, 21:9 and 32:9 without stretching, PS4 Pro mode, HDR10 (experimental) |
| **Sound** | Built-in NGS2 mixer (no console files needed), stereo / 5.1 / 7.1, volume up to 500% with a real limiter |
| **Download** | ~95 MB (Windows zip), ~33 MB (Linux AppImage) |

## Screenshots

| Launcher: Play | Launcher: Display & FPS |
|:---:|:---:|
| ![Launcher, Play page: ready check, quick settings, play modes](docs/images/launcher-play.jpg) | ![Launcher, Display & FPS page: FPS modes, frame generation, HDR](docs/images/launcher-graphics.jpg) |
| **Launcher: Sound** | **Launcher: Controls** |
| ![Launcher, Sound page: channels, device, volume up to 500%, sound engine](docs/images/launcher-sound.jpg) | ![Launcher, Controls page: live controller test, button icons, vibration](docs/images/launcher-controls.jpg) |

| In-game menu (F1): Display | In-game menu (F1): Performance |
|:---:|:---:|
| ![F1 menu, Display tab](docs/images/f1-display.jpg) | ![F1 menu, Performance tab](docs/images/f1-performance.jpg) |

<details>
<summary>More F1 tabs: Grass, Sound, Controls, Game, Debug</summary>

| Grass | Sound |
|:---:|:---:|
| ![F1 menu, Grass tab](docs/images/f1-grass.jpg) | ![F1 menu, Sound tab](docs/images/f1-sound.jpg) |
| **Controls** | **Game** |
| ![F1 menu, Controls tab](docs/images/f1-controls.jpg) | ![F1 menu, Game tab](docs/images/f1-game.jpg) |
| **Debug** | |
| ![F1 menu, Debug tab](docs/images/f1-debug.jpg) | |

</details>

### ✨ SotC Enhance: press **Home** in game (new in v0.80)

The port's own image pass after the upscaler: adaptive sharpening and a gentle contrast touch that keeps the game's colours. **Home** switches it live, with no restart: **Off → Light → Soft → Aggressive → Off** (also in the F1 Display tab and the launcher). It costs about **0.07 ms a frame** on any GPU and is off by default. Each picture below is **one frame**, split into the four settings:

![SotC Enhance at the Shrine of Worship: one frame split into Off, Light, Soft and Aggressive](docs/images/enhance-shrine.jpg)

<details>
<summary>More comparisons: open field, distant landscape and a close-up</summary>

![SotC Enhance in the open field: Off, Light, Soft, Aggressive](docs/images/enhance-field.jpg)

![SotC Enhance on a distant landscape: Off, Light, Soft, Aggressive](docs/images/enhance-landscape.jpg)

| Close-up: Soft (left) and Aggressive (right) |
|:---:|
| ![Close-up of the Shrine's columns: Soft on the left, Aggressive on the right](docs/images/enhance-zoom-soft-aggressive.jpg) |

</details>

### 🏆 Trophies (new in v0.80)

Trophies the game awards are recorded in `user/trophies` and announced with an on-screen card and sound. The **Trophies** tab in F1 lists **all 38 trophies from the start**, each with **what to do to earn it** (hidden ones only once earned), progress by grade, unlock dates and an All / Earned / Missing filter. Locked trophies are dimmed; earned ones show their date. The names and descriptions are written by the project; no game text is shipped.

| Trophies tab (English) | Trophies tab, earned only (Portuguese) |
|:---:|:---:|
| ![F1 Trophies tab: progress 11/38, every trophy with how to earn it, locked ones dimmed, earned ones with their date](docs/images/trophies-all.jpg) | ![F1 Trophies tab filtered to earned trophies, in Portuguese](docs/images/trophies-earned-pt.jpg) |

---

## Download and use

1. Download `SotC-PC.zip` from [Releases](../../releases/latest) and unzip it into a folder (Linux: the AppImage, see [Linux](#linux)).
2. Run **`SotC.exe`**. On first start the launcher searches the PC's drives for:
   - the game folder (the CUSA08809 or CUSA08034 dump with `eboot.bin`, `sce_module` and `sce_sys`);
   - the sound modules (`libSceNgs2.sprx` and `libSceUlt.sprx`, optional) of an installed shadPS4;
   - a shadPS4 save of the game, which it offers to import;
   - the game's DLCs, if any (shadPS4's `addcont` folder, or a folder with one subfolder per DLC).
3. Check the **Game** page. The **game library** works like shadPS4's.
4. Click **PLAY**. The launcher's update check offers new releases and installs them, keeping the `user` folder (settings, saves, shader cache).

| What | Where from | What for |
|---|---|---|
| CUSA08809 (EU 1.01) or CUSA08034 (US 1.00) game dump | your PS4, through GoldHEN | the game |
| decrypted `libSceNgs2.sprx`, `libSceUlt.sprx` (optional) | your PS4 (`/system/common/lib/`), or shadPS4's `user/sys_modules` | the firmware's sound mixer (the port's built-in mixer plays the sound without them) |

The patch modes (60 FPS, 16x filtering) apply to EU 1.01 and US 1.00 (the same executable); other
versions run at 30 FPS. Each release keeps its own saves (`user/savedata/1/<title ID>`) and shader
cache, and only DLC of the same region is used. The port also installs and updates through
[RecompLauncher](https://recomplauncher.com/game/shadowofthecolossus-pc).

**Play modes** (launcher, Play page): **Normal** (as on PS4), **Pro** (PS4 Pro quality mode),
**Extreme** (Pro at 60 FPS, Maximum textures, DLSS on RTX) and **Custom**. The first-start setup
checks the CPU, RAM, GPU and disk and recommends one.

### In-game menu (F1) and shortcuts

Press **F1** (or **Insert**, or **L3+R3** on the controller) while playing. Tabs switch with
**Q / E** (or L1 / R1). Options that change while playing apply at once; options marked **◆**
apply at the next start (they are saved in the launcher's settings and a band asks for a restart).
Everything is saved automatically.

| Tab | What is there |
|---|---|
| **Display** | Fullscreen, output resolution, upscaler (FSR 1 / DLSS / FSR 4.1 / bilinear), RCAS sharpening, PS4 Pro mode, game HDR, 16x filtering, V-Sync mode, fog, vignette, SSAO, motion blur |
| **Performance** | FPS cap, dynamic FPS, frame pacing, frame generation, DLSS-G multiplier, steady HUD with frame generation, texture quality, far shadow reuse, video memory use, performance overlay |
| **Grass** | Grass detail, distance and height, weed distance and height, grass shadows, fade (all "as on PS4" by default) |
| **Sound** | Volume (up to 500%), channels, subwoofer in stereo, console sound modules |
| **Controls** | Vibration, mouse camera, sensitivity, invert Y, button icons (PlayStation / Xbox) |
| **Game** | Menu language, game language |
| **Trophies** | Progress by grade, all 38 trophies with how to earn each one (the project's own guide; hidden ones only once earned), unlock dates, All / Earned / Missing filter, trophy sound volume |
| **Debug** | Bluepoint's debug menu, skip logos / intro, texture memory watch, DLSS vs FSR 1 comparison, texture capture / reload |

| Key | What it does |
|---|---|
| **F1** / Insert / L3+R3 | Opens or closes the in-game menu |
| **F6** | Frame pacing: vblank grid ↔ smooth (the game's rate) |
| **F7** | FPS cap: 30 → 60 → unlimited |
| **F8** | Frame generation: off → DLSS-G → FSR 3 (where available) |
| **F10** | Performance overlay |
| **F11** | Window / fullscreen |
| **Home** | SotC Enhance: off → Light → Soft → Aggressive |

### Texture quality

| Level | What it does | Possible problems |
|---|---|---|
| **Off** | The game's 256×256 versions only. | Blurry ground, rocks and leaves. For GPUs short of video memory. |
| **High (stable)** — default | The game streams its high resolution textures; when its texture memory runs low the visible textures ask for a coarser level, with hysteresis, so it frees space before it runs out. | A little less sharp in large open areas, where that memory is almost always full. |
| **Maximum (sharp)** | The finest level always, without that protection. | Uses more video memory. Experimental in PS4 Pro mode. If the game closes in very wide views (fault `0x1a371`), go back to High. |

Cards with less than 8 GB of video memory get a light profile automatically (**Card memory: Automatic**).

---

## How the port works

The PS4 game is not emulated instruction by instruction. Its x86-64 code is loaded into memory and
runs natively; only what the PS4 provides around it is replaced.

```
 game dump (eboot.bin + sce_module PRXs)
        │  scripts/prepare.py, link_modules.py — decrypted ELF → boot image (BBPROBE5)
        ▼
 bb-probe.exe (src/probe.c) ── maps the image below 2 GiB (the game keeps 31-bit pointers)
        │                     ── CPU patches (gpu/sotc/sotc_patches.cpp): red zone, SSE4a/BMI emulation
        │                     ── binds the game's imports to the runtime
        ├── C runtime (src/runtime_*.c): kernel, memory, threads, files, pad, audio (NGS2 mixer), video out
        └── GPU library (gpu/, vendored shadPS4 video core)
              ├── command processor thread: parses the GCN command streams (PM4)
              ├── draw thread: binds resources and records Vulkan commands
              ├── recorder / copy threads: uploads, readbacks, submissions
              ├── shader recompiler: GCN → SPIR-V, translated in worker threads, cached on disk
              └── presenter: FSR 1 / DLSS / FSR 4.1, RCAS, frame generation (DLSS-G / FSR 3), HDR10
```

Key facts that shape every fix:

- **Shared memory model.** The PS4 has one memory the CPU and GPU both use. On PC the port keeps
  guest memory and GPU copies in sync: it protects pages, uploads what the CPU wrote and reads back
  what the GPU wrote (*readbacks*). Most crashes and texture garbage in this port's history came
  from that boundary.
- **Direct memory**: the game gets 9152 MB of direct memory (falls back to the console's 5056 MB
  when Windows refuses).
- **The game's own allocators** (the BPE heap and the 64 KiB page pool) are guarded by the port,
  because the GPU can still be using memory the game has already freed.
- **60 FPS** goes through the game's own Performance mode (`TargetFramesPerSeconds`), so game
  time follows real time and physics stay right.
- **Shader cache**: the translated shaders are kept on disk per mode; it is only rebuilt when the
  shader translation changes.

---

## Technical reference: what was fixed and how

Each row: the symptom players saw, the cause found, the fix, the switch that turns the fix off
(for testing; leave it alone otherwise) and the release. Full history: [CHANGELOG](CHANGELOG.md).

### Memory, crashes and texture corruption

| Symptom | Cause | Fix | Switch | Since |
|---|---|---|---|---|
| Crash `0x1a371` / `0x49500` at the end of the game and on loading saves | The GPU wrote stale data into memory the game had freed, corrupting its allocator; the heap guard covered only one heap | The BPE heap guard covers every heap of its class, including those the world creates in 1 MB pieces | — | 0.59, 0.60.3 |
| Rainbow garbage on textures, crashes "out of nowhere" (`0x49500`) after loads | Speculative "hot" readbacks wrote GPU data over memory the game had already reused | Speculative readbacks off; later back with a final check and per-page locking | `SOTC_RB_HOT` | 0.60.6, 0.60.6-opt11 |
| Crash `0x1a371`, textures dropping to the lowest level every second | The game's free-page counter drifted from the real map | Page allocator fix (tabnul) and texture pool reserve at 0 | — | 0.60.6-C1 |
| Crash in high-quality textures in wide views (`0x1a371`) | The game's texture pool ran out | Visible textures ask for coarser mips below 8% free, finer again above 16% (hysteresis) | — | 0.60.3, 0.60.4 |
| Crash `0x49800` after a load | Two heap guard shortcuts let the GPU write to a block just freed | Shortcuts off (re-enabled in 0.72, they broke the ending; off again in 0.73) | `SOTC_GUARD_STALE`, `SOTC_GUARD_USER_POINTER` | 0.70, 0.73 |
| Time Attack crashes near the 5th colossus; colour mosaic after loading a save | The game's 64 KiB page pool freed the same physical page twice | The port tracks the last owner of each physical page and skips pages already given to another block | `SOTC_POOL_OWNER=0` | 0.71 |
| Stretched textures and a close at the ending | The game frees texture memory while still drawing from it | Those textures keep their contents for 400 frames; an area or arena load lifts the hold | `SOTC_POOL_FREEZE=0` | 0.72.2, 0.73 |
| Crash `0x564d24`, 30–40 s after loading a save | Game objects found cleared | Safety nets for those objects | — | 0.73 |
| Silent crash in the heap guard | Heap fields read through a protected view | Read through the backing view, which is never protected | — | 0.74.2 |
| Rare crash `0x499cc` in the game's allocator | A null link | Guard (logged when it acts) | — | 0.78 |
| Crash `0x494ab` on horseback after hours | A free found the previous block's header cleared | Resumes on the game's own no-trim path (logged) | `SOTC_FIX_NULL_OBJECTS=0` | 0.79.2 |
| Hitches after ~1 h on 12 GB+ cards | "Normal" video memory use started aggressive cleanup at 60% | "Normal" keeps 4 GB free, capped at High's 75% | `SOTC_VRAM_HEADROOM_MB=0` | 0.79.2 |
| Game closed when Windows refused to create a thread | Unchecked thread creation | Survived and logged | — | 0.78 |
| Out-of-video-memory crashes (`EnsureResident: Assertion Failed`) | Buffers in one huge allocation; idle memory never returned | 64 MB buffer chunks, idle memory given back, exact-size and system-RAM fallbacks | — | 0.58, 0.59 |
| Crash when the driver has no memory for a buffer (RX 9070 XT, RX 7600) | No fallback | Retry without dedicated memory, then in system RAM | — | 0.78 |
| Memory leak (~60 MB/min) | — | Fixed (Oussama268) | — | 0.60.5 |
| Up to 1.8 GB of video memory held empty after an area change | Large textures shared blocks that could not be freed | Textures of 2048² and up get memory of their own, returned at once | — | 0.72.2 |

### CPU and game logic

| Symptom | Cause | Fix | Switch | Since |
|---|---|---|---|---|
| Wrong physics at 60 FPS (colossi flying, the 2nd colossus' wall) | The old patch ran the game's 30 FPS clock faster | 60 FPS through the game's own Performance mode (`fps60game`): game time at 59.94 Hz | `SOTC_MODES=af16` (old mode) | 0.60 |
| 5th colossus (Avion) flying up forever | PS4 Pro + Cinematic mode ran on the 30 FPS clock | The 60 FPS mode covers that path | — | 0.76 |
| Title-screen hang on some PCs | CPU cores disagreeing on the TSC | The game clock comes from Windows | — | 0.60 |
| Older CPUs could not run the game | No BMI1 / LZCNT / MOVBE | Emulated at load time (AVX still required) | — | 0.76 |
| Intel CPUs: hero falling through the floor, crash `0xf42ce0` | The linked modules' function list replaced the game's (55,790 → 731), so SSE4a emulation went in without the stack (red zone) protection | The lists add up; the log shows `58984 functions ... red zone: 3 functions / 176 instructions` | — | 0.76.2 |
| Close at "Resource Loading" with Control Flow Guard on | — | Fixed (Oussama268) | — | 0.74.2 |

### Graphics: shaders, pipelines and vendors

| Symptom | Cause | Fix | Switch | Since |
|---|---|---|---|---|
| Untextured, flat or black surfaces on GTX 10xx | No fragment shader barycentrics; the game interpolates by hand | Geometry-shader emulation, invariant position (no z-fighting) | `SOTC_BARYCENTRIC_GS=0` | 0.60, C1 |
| Black 3D models on Intel Arc A-series | Same missing feature; the emulation only turned on with NVIDIA's driver | Also on with Intel's Windows driver and Mesa ANV, only when the feature is missing | `SOTC_BARYCENTRIC_GS=0/1` | 0.79 |
| Game closed on RX 6000 near the 4th colossus and the bridge to the 9th | The driver refused a pipeline (a shader variant one binding short; game bytes uploaded into a depth buffer of another format) | Both causes fixed; a refused pipeline's draws are skipped (`SOTC PIPELINE FAILED`) instead of closing | — | 0.74.2 |
| Magenta/green colours on AMD GCN (RX 470–590, Vega) | A compute shader read a lane that does not exist on wave64 | Fixed (marko0905) | `SOTC_WAVE64_ABSENT_LANES=0` | 0.74.2 |
| Dashed lines over the sky on AMD | A subgroup shuffle on helper pixels, undefined on AMD | Quad operations, which every driver guarantees | `SOTC_QUAD_SWIZZLE=0` | 0.76.1 |
| Soft shadows / AO around Wander flickering on AMD | Wrong address for the characters' capsule records | Fixed (marko0905) | — | 0.77 |
| Stripes on shadows and water on AMD | Direct memory access | Off by default on AMD | launcher option | 0.59.1 |
| Decals painting over objects in front of them | Missing early fragment tests | Early depth tests for SotC (`IsSotc()`, both serials) | — | C1 |
| GPU hang ~2 min into the intro on 32-lane paths | Missing LDS barriers | Barriers on NVIDIA and sub-64 subgroups | `SOTC_AMD64_LDS=0` | 0.57, 0.60.5 |
| Far shadows blinking | Shadow reuse redrew far cascades every other frame | Off by default (it gained no FPS) | launcher option | 0.59.1 |
| Grey/white rectangles over the sky, dust and particles in some sessions | The GPU gathered textures from game memory when it ran, after the game had reused those pages (24 GB+ PCs) | Texture gathering off by default (DrawReplay also off since 0.79.1) | `SOTC_TEX_GATHER=1` (on) | 0.80 |

### Frame rate, pacing and stutter

| Symptom | Cause | Fix | Switch | Since |
|---|---|---|---|---|
| Area changes at near 0 FPS (534 ms frames) | Memory-table locks, GB remaps, region lookups, unbounded texture streaming | Lock wakes, view chunks, fast region/protect/write paths, batch split, guard dedup | `SOTC_LOCK_WAKE`, `SOTC_VIEW_CHUNK_MB`, `SOTC_REGION_FAST`, `SOTC_PROTECT_FAST`, `SOTC_WRITE_FAST`, `SOTC_BATCH_SPLIT`, `SOTC_GUARD_DEDUP` (=0) | 0.70 |
| Uneven frame times | Frames shown off the vblank grid | Flip pacer (tabnul): jitter 5.2 → 1.2 ms | F6 | 0.70-opt12 |
| Swinging 40–60 FPS | — | Dynamic FPS: steps to a rate that divides the screen's refresh after 5 s under 50, retries 60 after 4 s | launcher option | 0.73, 0.77 |
| Hitches right after loading a save (SSD) | Archive read-ahead on top of the save's load | Read-ahead only on hard disks | `SOTC_PREFETCH=0/1` | 0.77 |
| Hitches at area entry | Textures in several memory pieces copied by the CPU mid-draw | Gathered by the GPU (24 GB RAM+) | `SOTC_TEX_GATHER` | 0.77 |
| Shader stalls | Compute shaders translated on demand | Translated ahead in worker threads | `SOTC_COMPUTE_PREFETCH` | 0.77 |
| Long recompile after every update | The cache was cleared on every update | Cleared only when the translation changes | `SOTC_CACHE_CLEAR_EVERY_UPDATE=1` | 0.77 |
| CPU-bound draw thread | Rebuilding identical state every draw | Depth / G-buffer fast paths (Lukto02), reused descriptor binds (`SOTC_FAST_BIND`, reviewed), ThinLTO + PGO build | `SOTC_FAST_BIND=0` | 0.73, 0.74, 0.78 |
| GPU threads fighting game workers on SMT CPUs | Shared physical cores | Draw, command processor and recorder on their own cores (6+ cores, not on hybrid Intel) | `SOTC_PIN=0/1` | 0.78 |
| Loading 106 s after a GPU driver update | Driver pipeline cache lost | Pipeline cache saved and reloaded | — | 0.60.5 |

### Image, upscaling and frame generation

| Feature / fix | Details | Since |
|---|---|---|
| Widescreen 16:10, 21:9, 32:9 | No stretching; health/stamina bars right in wide screens (C2, C3); PS4 Pro mode stays 16:9 | 0.58, C2, C3 |
| Screens taller than 16:9 | Vert+: the 16:9 horizontal view with more above and below (simonwjackson, `SOTC_VERT_PLUS=0` off); "Window size" output | 0.80.1 |
| NVIDIA DLSS | RTX 20+, also in PS4 Pro mode and 4K (2x + FSR 1); Preset E with a current-frame bias | C1, 0.71 |
| AMD FSR 4.1 | Official SDK 2.4: FSR 4.1 on RX 6000+, FSR 3.1 elsewhere | 0.72 |
| Frame generation | DLSS-G (RTX 40/50, 2x–6x on RTX 50) and FSR 3 (any GPU); HUD-less composition so text and bars stay still (`SOTC_FG_UI_COPY=0` turns the HUD copy off) | 0.58, 0.70, 0.74 |
| HDR10 | Experimental output and the game's HDR rendering | 0.71 |
| SotC Enhance | The port's own pass after the upscaler: adaptive sharpening and a gentle contrast touch, Light / Soft / Aggressive, live on Home (`SOTC_ENHANCE=0/1/2/3`) | 0.80 |
| High quality textures | The game was never told which textures were in use, so it never streamed them | 0.58.1 |
| Water | `S_WQM_B64` was ignored (flat water); a shader loop guard cut reflection rays short | 0.56, 0.0.13 |
| Dark-area colours at high brightness | A continuous gamma curve | 0.76 |

### Sound

| Feature / fix | Details | Since |
|---|---|---|
| Sound without console files | Built-in NGS2 mixer (Oussama268, from HayatoG/tlg_pc), ATRAC9 via LibAtrac9, default for everyone | 0.75 |
| Right music volume | Compared channel by channel with the console's module: within ~1 dB | 0.76 |
| Volume above 100% | A real limiter instead of clipping (`SOTC_AUDIO_LIMITER=0` restores clipping) | 0.76 |
| Output | Stereo / 5.1 / 7.1 downmix (ITU coefficients), device by name, up to 500% | 0.75 |

### Launcher and packaging

| Fix | Details | Since |
|---|---|---|
| Settings lost in read-only folders | Launcher and F1 now use the same file (`user`, or `%APPDATA%\sotc-launcher`) | 0.77 |
| F1 changes lost through RecompLauncher | The settings file is created at start; F1 creates one if missing | 0.79 |
| Updater pointed at a fork | The update repository lives in a packaged file; a test fails if a merge changes it | 0.74.1 |
| Download size | Minimal FFmpeg (the game only decodes MP4 H.264/HEVC/AAC) and no numpy: 149 → 95 MB | 0.79 |

---

## Diagnostics

Attach `user/last_run.log` (and `user/events.log`) to issues; the launcher's **Report** button zips
them. Useful lines:

| Log line | Meaning |
|---|---|
| `GPU: <name> (vendor …, driver …, Vulkan …)` | The GPU and driver in use |
| `GPU: shader profile: … barycentrics N …` | `0` means the GPU lacks fragment shader barycentrics |
| `No fragment shader barycentrics: emulated by a geometry shader` | The GTX 10xx / Arc A-series emulation is on |
| `CPU patches: … 58984 functions … red zone: 3 functions / 176 instructions` | The game was prepared correctly |
| `SOTC PIPELINE FAILED` | The driver refused a pipeline; its draws were skipped |
| `SOTC SCREEN FPS …` | The lowest on-screen FPS each second |

Known crash addresses (`guest offset` in the log):

| Address | Known cause | Fixed in |
|---|---|---|
| `0x1a371` | Page allocator / Maximum textures in wide views | 0.60.3, C1 |
| `0x49500` | Incomplete heap guard; speculative readbacks | 0.60.3, 0.60.6 |
| `0x49800` | Heap guard shortcuts | 0.70 |
| `0x499cc` | Null link in the allocator | 0.78 |
| `0x494ab` | Heap free with a cleared previous-block link | 0.79.2 |
| `0x564d24` | Game object found cleared | 0.73 |
| `0xf42ce0` | Function list overwritten (Intel CPUs) | 0.76.2 |
| `0xa469b7` | Bluepoint's debug menu left on | keep it off for normal play |

Developer switches for testing are listed in [docs/sotc/README-SotC.md](docs/sotc/README-SotC.md).
Verification modes compare a fast path with the full one on every draw:
`SOTC_FAST_BIND_VERIFY=1`, `SOTC_DRAWREPLAY_VERIFY=1`.

---

## Known issues

- **First start after an update** that changes the shader translation: the first load is slower
  and each area hitches once while the cache is rebuilt.
- **Grey/white rectangles** over the sky or particles: fixed in 0.80 (`SOTC_TEX_GATHER` off); if you
  still see them, attach `user/last_run.log` to #488.
- **Intel Arc**: the driver can crash in `igvk64.dll` while shaders compile (Intel's own issue,
  IGCIT #1614); a fresh install sometimes avoids it. Performance on Arc is still low.
- **Texture quality Maximum** in PS4 Pro mode is experimental.
- **Frame generation** works best from a steady base (30 FPS + F8 → 60 on screen).
- **Bluepoint's debug menu** can cause rare crashes: keep it off for normal play.
- **Underwater**, the water surface can show a checkerboard on RDNA4 (RX 9070 XT, #476).

## Linux

A native Linux port, no Wine or Proton: the same game and video core, with the runtime using
Linux signals in place of Windows exceptions.

| GPU | Status |
|---|---|
| **AMD** | Works (tested on Fedora): the game starts and renders the intro. |
| **NVIDIA** | **Works** (#529): RTX 4050 Laptop, driver 620.85, 30 FPS, 60 with FSR 3 frame generation. DLSS / DLSS-G are Windows only. |
| **Intel** | **Needs testing.** |

On NVIDIA or Intel, please open an issue with the result, your GPU model, driver version and
`~/.local/share/sotc-pc/last_run.log`.

**Usage (AppImage):**

```
chmod +x SotC-PC-*-linux-x86_64.AppImage
./SotC-PC-*-linux-x86_64.AppImage            # the launcher: settings, then Play
./SotC-PC-*-linux-x86_64.AppImage --play     # the game with the launcher's settings (Steam launch options)
./SotC-PC-*-linux-x86_64.AppImage --setup    # without the launcher: picks the game and sound folders again
```

- The AppImage opens the same launcher as on Windows (FPS, PS4 Pro mode, upscaler, textures,
  controls, saves...), with its own Python and Tk inside: nothing to install. Without a display
  (a terminal, SSH) it starts the game from `sotc.ini` as before. A `sotc.ini` written by hand
  is read into the launcher on its first start.
- Requirements: x86-64 Linux with glibc 2.38 or newer (Fedora 39+, Ubuntu 24.04+) and a Vulkan
  1.3 driver (Mesa or NVIDIA). Works on Wayland (the launcher through XWayland) and X11.
- The sound modules are optional (the built-in mixer plays the sound); when shadPS4's folder has them (`~/.local/share/shadPS4/sys_modules`) they are found automatically.
- Settings, saves and the logs live in `~/.local/share/sotc-pc/`. The `sotc.ini` options
  (resolution, FSR, fullscreen, language, 60 FPS, controls) are listed in
  [docs/sotc/LINUX.md](docs/sotc/LINUX.md); the launcher's settings take precedence over them.
- Building and making the AppImage: [Building](#building).

---

## Release history

<details>
<summary>Every release, newest first</summary>

| Version | Improvements and fixes |
|---|---|
| **0.81** | 🎞️ **Smooth 30 FPS with V-Sync**: pacing follows the monitor's real refresh rate, with a "Monitor refresh" choice in the launcher (#549). 🌾 Grass distance sliders move the grass cut too (#548). ⚠️ PS4 Pro warning with DLSS/FSR 4 (#531). 🐧 Steam Machine GPU detection (#544). |
| **0.80.2** | 🟦 **Intel Arc**: no crash in the driver while saving the pipeline cache (#491, #505). 🟥 **RX 570 / older AMD**: far fewer stalls in new areas. 🖼️ Textures written mid-frame seen by reused binds. 🩺 Better crash logs. All from **Oussama268**'s fork. |
| **0.80.1** | 🖥️ **Vert+ for screens taller than 16:9** (16:10, 4:3, handhelds; simonwjackson, #515) and a **Window size** output. ⚠️ Warning on Unlimited FPS (colossi physics, #534). 🎞️ Frame generation without the interface always on (#533). |
| **0.80** | 🖼️ **Grey/white rectangles over the sky and particles fixed** (#488, #504, #526: `SOTC_TEX_GATHER` off by default). ✨ **SotC Enhance**: the port's own image pass, Light / Soft / Aggressive, switched live with **Home** (~0.07 ms). 🏆 **Trophies** (Alexatre, #520): record, on-screen card with icon and sound, F1 Trophies tab, platinum. Plus everything from 0.79.2. 🐧 AppImage self-update (#532). |
| **0.79.2** | 🧯 **Crash on horseback after hours of play fixed** (`0x494ab`, #523). ⚡ **No more hitches after an hour of play on 12 GB+ cards** (#525: "Normal" keeps 4 GB free, never above "High"). 🐧 Linux: CPUs without BMI1/LZCNT/MOVBE supported (#528). |
| **0.79.1** | 🖼️ **Grey/white rectangles over the sky, dust and particles fixed** (#488, #504: DrawReplay off by default again, `SOTC_DRAWREPLAY=1` turns it on). 🐧 Linux: Xbox button icons in the AppImage (#481), SOTC_PIN, FSR 3 frame generation only (#513). |
| **0.79** | 🖼️ **Intel Arc A-series: black 3D models fixed** (#491). ⚙️ **F1 changes kept when playing through RecompLauncher** (#507). 🧰 Clear message when `boot.bin` cannot be written (#495). 📦 **Package from 149 to 95 MB** (minimal FFmpeg, no numpy). |
| **0.78** | ⚡ **Lighter draw thread** (Lukto02, from the Lucas-blip-png fork): draws that repeat the same state no longer hash their bind key or copy the shader data every time, and descriptor reuse got its safety review. ⚡ **GPU threads on their own cores on SMT CPUs with 6+ cores** (#464, SotC-Work; Ryzen 5 5600X +6-11%). 🧯 **Running out of video memory no longer closes the game right away** (#293, Lucas-blip-png). A rare allocator crash (`0x499cc`) avoided. |
| **0.77** | ⚡ **No long hitches after loading a save on SSDs** (the archive read-ahead now runs only on hard disks). 🌑 **Soft shadows/AO around Wander no longer flicker on AMD** (#461, marko0905; the shader cache is rebuilt once). ⚙️ **Settings kept in read-only folders** (#467). ⚡ **Fewer hitches at area changes**: textures the CPU still copied (~13 GB a session) are gathered by the GPU (area entry 7-9 frames over 50 ms → 1 on the test route); compute shaders are translated before they are needed; the shader cache is no longer cleared by every update; the dynamic FPS no longer holds the lower step for 10-15 s after a short dip. 🖥️ Dynamic FPS steps that divide 75/100/165 Hz screens (#454); texture pool reserve off above 1080p, 21:9 included (#455). |
| **0.76.2** | 🛠️ **Intel CPUs: the hero falling through the floor and the crash at the title screen fixed** (since 0.76): the CPU patches lost the game's function list once the linked modules' lists were read, so a stack-protection patch was not applied. |
| **0.76.1** | 🌌 **Dashed lines in the sky on AMD Radeon fixed** (#432, #433): one sky shader read values from neighbouring pixels in a way AMD's driver does not support at triangle edges. The shader cache is rebuilt once. |
| **0.76** | 🎮 **New F1 menu** with tabs (changes apply live, or ask for a restart). 🖥️ **Older CPUs without BMI1/LZCNT/MOVBE run the game** (Oussama268, Lucas-blip-png; AVX still required). 🔊 **Music at the console's volume** with the built-in mixer (Oussama268, #426) and a real limiter above 100%. 🦅 The 5th colossus no longer flies up forever in PS4 Pro + 60 FPS (#421). ⚡ Fewer area-load hitches (Oussama268, #435, #437). 🎨 Gamma curve fix (joaobatista235). RecompLauncher support (elripalda). |
| **0.75** | 🔊 **Sound without the console's modules** (Oussama268, from HayatoG/tlg_pc): a built-in NGS2 mixer plays the game's sound, by default for everyone; your console's libSceNgs2.sprx / libSceUlt.sprx are optional (tick "Use my console's sound modules"). A new **Sound** page: Stereo 2.0 / Surround 5.1 / 7.1 output, the sound device, volume up to 500% and the sound engine. The "What's new" screen shows English notes in other languages than Portuguese (#410). |
| **0.74.2** | **AMD Radeon crashes fixed** (Oussama268, #413): a graphics pipeline the driver refuses no longer closes the game (RX 6000 near the 4th colossus and on the bridge to the 9th), and two causes of the refusal fixed (a shader variant one binding short of its layout, guest bytes uploaded into a depth buffer kept in another format). **Random colours on AMD GCN** (RX 470–590, Vega) fixed (marko0905, #411). A silent crash in the heap guard fixed (mrgroeff, #409). The game no longer closes at "Resource Loading" with Control Flow Guard on (Oussama268, #414, #322). The shader cache is rebuilt once. |
| **0.74.1** | **Launcher updates fixed:** the launchers of v0.73 and v0.74 looked for updates in Oussama268's fork (its release address came in with the opt13 merge) and never offered a new version. They now check this repository again. **Download v0.74.1 by hand once**; later versions update from the launcher. |
| **0.74** | **Lighter draw thread:** Lukto02's draw-thread fast paths (#308) for depth-only and G-buffer draws: when no render register, image or state changed since the last draw, the render target setup, render pass start and dynamic state are reused (99% hit rate in the open world, 0 differences in verify mode). In the user's open-world rides the game stays at 60 FPS 40–50% of the time (23–32% before). **DLSS-G 3x/4x/6x and Dynamic** frame generation multiplier (RTX 50; #314). **Thread priorities on 4-thread CPUs** (#312). |
| **0.73** | **Optimized build** (ThinLTO + PGO trained on the open world): FPS matches or beats Oussama268's fork. **Dynamic FPS** on by default in the 60 FPS mode (below 50 FPS it locks to a steady step that suits the screen: 48 at 144 Hz, 40 at 120 Hz, 30 at 60 Hz, and goes back to 60). **Oussama268's 0.72.1-opt13 merged** (less riding stutter, render target reuse, freeze and black textures fixed, DLAA). **Extreme mode sharp again** (Maximum mip 0, High mip 1). **Stability:** the ending, the intro skip and the Time Attack mosaic fixed (heap guard shortcuts off again), a frozen-picture fix, crash 0x564d24 fixed. Window title with the port version and play time. |
| **0.72.2** | **Ending fixed:** no stretched textures or flicker at the end of the game and no close between the ending and the intro (textures the game freed while drawing them keep their contents for 400 frames). **Smoother area changes:** High/Maximum textures back at mip 2, area-change memory releases without a full GPU wait, and with 24 GB of RAM or more new textures read by the GPU straight from the game's memory. **Large textures get memory of their own** (no more 1.8 GB held empty after an area change). **Updating clears the shader cache once.** Window title with the port version and the play time. |
| **0.72.1** | **Cards with less than 8 GB of video memory get a light profile automatically:** Maximum textures at mip 1 (without the 3 s bank linger, with the page pool safety switch), High at mip 2 as in 0.71, video memory use capped at Default, no staging reserve in video memory. 8 GB cards and up keep everything. **"Card memory" in the launcher's quick settings** (Play page): Automatic (by the card), Light or Full. |
| **0.72** | **Improvements the 0.71 page pool fix made safe, now on by default:** fast GPU readbacks (~25% more FPS at the Shrine), sharper textures (finer mips: High mip 1, Maximum mip 0, with measured mips) and Maximum keeping texture banks 3 s, the heap guard shortcuts. **New upscaler: AMD FSR 4.1** (official AMD FSR SDK 2.4, Vulkan; FSR 4.1 on Radeon RX 6000/7000/9000, FSR 3.1 on other cards; experimental). **Play modes keep the grass as on PS4.** Fewer stutters at area changes (staging reserve, texture copies with fewer page faults), the right video memory budget on integrated GPUs, launcher fixes.|
| **0.71** | 🔧 Critical Fixes & Performance No More Texture Mosaics & Crashes: Fixed a critical memory bug where the game's 64 KiB page pool freed pages twice, causing textures and the heap to conflict. Tested through every Time Attack colossus on Maximum settings with zero crashes and perfect textures. Stutter Reduction: Smoother transitions between areas thanks to optimized staging buffers and a rebuilt shader cache. Visual Cleaning: Native motion blur is now disabled by default to fix the "shadow trail" artifact in dark areas. Optimized DLSS with Preset E and a current-frame bias for sharper imagery. Includes HUD-less frame generation by default. Experimental HDR10: Added a new experimental HDR10 output mode for the base SDR game. 🎮 All-New Custom Launcher Redesigned with a Shadow of the Colossus aesthetic (night stone, golden typography, and reactive sword-light highlights) inspired by the bloodborne_pc launcher. Play Modes: Quick presets for Normal, Pro, Extreme (60 FPS, max textures, extended grass/shadow distance, DLSS), and Custom. First-Time Setup Guide: A thematic 5-step hardware wizard that benchmarks your PC (CPU, GPU, RAM, Storage) and picks your ideal play mode. Advanced Save Manager: Import/export your progress via .zip or shadPS4, with manual and automatic backups upon game close or crash. Quality of Life: Global settings search (Ctrl+F), an interactive controller button tester, multi-monitor selection, a one-click bug report tool, and a dedicated help section. |
| **0.70-opt12** | **Much less stutter:** frames are shown at an even rhythm (tabnul's flip pacer; frame-time jitter 5.2 → 1.2 ms), **in 60 FPS mode too** (no more 17/25 ms judder below 60), hitches over 100 ms down from 15 to 2 per 5-minute demo, worst frame 194 → 113 ms, **no more 900 ms freezes from the v0.70 shader cache** (it translated thousands of shaders again every session), stale or colored small textures fixed, Shrine 40 → 43.5 FPS. Everything from v0.70. The shader cache is rebuilt on first start. |
| **0.70** | **Area changes no longer drop to near zero FPS** (worst frame 534 ms → 58–75 ms, no forced loading screens; 1–6 frames are still lost per change), **fix for a rare crash in the game's allocator after a load** (`0x49800`), **DLSS no longer shakes** in PS4 Pro mode at 30 FPS, **the HUD stays still with frame generation** on FSR 1, a cheaper LOD feedback, new draw thread diagnostics. **Install the game on an SSD.** |
| **0.60.6-C3** | Fix for the C2 stamina bar with DLSS (wide screens, and 16:9 outside PS4 Pro mode); the 30 FPS cap holds in PS4 Pro mode too. |
| **0.60.6-C2** | **Widescreen health and stamina bars fixed** (21:9 / 32:9, #301), **controller vibration toggle** (launcher and in-game menu, #292), **more FPS at the Shrine** (Lucas-blip-png's barrier change), **frame generation without the interface** (no shaking text, experimental), **DLSS Ultra Performance**. |
| **0.60.6-C1** | **Community release.** tabnul's **page allocator fix** (an hour in Maximum + PS4 Pro without a crash, far less colour garbage after loads), **Maximum textures in PS4 Pro mode** (experimental), **NVIDIA DLSS** for RTX 20 and newer (tabnul; here also in PS4 Pro mode and at 4K), **grass** distance/height/detail live in the in-game menu (tabnul), the **US release CUSA08034** (NathanMBR), fixes for weak CPUs and GTX 10xx (JihedMrouki), Oussama268's readback and bind work (new "More FPS" option), **F7: 30 → 60 → unlimited**, a launcher **Debug** page (debug menu on F6 / Start+Select, skip the logos). |
| **0.60.6-opt11** | **US version (CUSA08034) supported** (same eboot as EU 1.01; own saves and shader cache), **+25% FPS at the Shrine and steadier frame times** (speculative GPU readbacks back on, now with a safety check and per-page locking, so no rainbow textures), descriptor binds reused by default, grass, HDR and DLSS menu fixes, logo skip, low-memory warning in the launcher, shader cache file check and invariant positions (GTX 10xx). The shader cache is rebuilt on first start. Riding stutter is still there. |
| **0.60.6** | **No more rainbow garbage on textures and far fewer "closed out of nowhere" crashes** (the cause: speculative GPU readbacks written over memory the game had reused, after loading a save or a new area), **no more black dots on sandy ground**, **in-game menu cleaned up** (FPS, upscaler and sharpening now change at once; Bloodborne leftovers removed), **hard disk read-ahead** (fewer stalls in new areas on HDDs), textures refreshed on every load, a readable session event log (`user/events.log`). |
| **0.60.5** | **Texture quality selector: Off / High / Maximum** (#235: sharp again), **memory leak fixed** (~60 MB/min, long-session stutter), **+3% average and +12% minimum FPS** (descriptor binds reused), **loading after a GPU driver update: 106 s → 7 s**, possible fix for **white characters on AMD GCN** (RX 470–590, Vega), **4-thread CPUs** no longer stuck loading, a hang watchdog, short hitches no longer flash a black loading screen, code review fixes. |
| **0.60.4** | **No more cyan blocks on stone or blinking flowers** with high quality textures (the 0.60.3 crash protection switched the texture detail every second or two; now with hysteresis). |
| **0.60.3** | **The game can be finished from start to end** (played from the last colossus through the ending and credits): fix for the high quality textures crash in wide views (#186), fix for the crash on the load after the credits, +2.7% FPS at the Shrine. |
| **0.60.2** | **Quick settings in the in-game menu** (60 FPS, frame generation, high quality textures, far shadows, volume: apply at once and are kept), **the mouse works in the menu**, **animated loading screen while the shaders are prepared** at start. |
| **0.60.1** | **In-game menu** (Insert / F1 / L3+R3: FPS, GPU and VRAM, fullscreen, resolution, sharpening, mouse camera, effects), **Bloodborne leftovers removed** (~11,700 lines), the game exe has the SotC icon. |
| **0.60** | **Textures on GTX 10xx**, no title-screen hang, **starts on low-memory PCs**, **60 FPS through the game's own Performance mode** (right physics), **each copy has its own `user` folder**, +6% FPS at the Shrine, FSR 3 without black tiles on RX 7000. |
| **0.59.1** | **Far shadows no longer blink** (AMD and NVIDIA; new launcher option), **AMD stripes** on shadows and water fixed, Intel fixes, the log shows the GPU and driver. |
| **0.59** | **More FPS** (Oussama268's fork: draw thread, shaders translated in parallel; bridge 30 → 37–40 FPS), **fix for the ending and save-load crash** (still being tested: report in the issues), **F11 fullscreen**, **video memory use** and **volume** options, launcher **self-update**, ultrawide with PS4 Pro mode, fixes for 6 GB cards and Chinese Windows. |
| **0.58.1** | **High quality textures** (sharp leaves and rocks; the game had not streamed its high resolution versions since 0.0.13) and the **game window's own icon** (or the game's, or a picture of yours). |
| **0.58** | **Community release** (Lucas-blip-png, Gabriell-os, Oussama268, jownatan, xeodeo, nakaionyt/y7ngboy, tabnul): **fewer crashes** (out of video memory, game freezing, post-colossus crash in PS4 Pro mode), **+15% FPS** and less video memory, AMD fixes (RDNA3/4 black tiles), **21:9/32:9 widescreen**, **FPS 30/60/unlimited**, **Xbox button icons**, FSR 3 / DLSS-G frame generation (experimental), launcher in Spanish, Chinese, Korean and Russian. |
| **0.57** | **AMD cards:** fix for the green/pink fog and characters (AMD now uses the NVIDIA 32-lane path; diagnosis from issue #7, not yet tested on an AMD card). **New launcher option** to turn off direct memory access: ~10% more FPS, flatter distant water. |
| **0.56** | **Open-world water with waves:** lakes and rivers below the waterfalls are no longer flat as a mirror (a shader instruction, `S_WQM_B64`, was ignored). **The upper lake ripples and reflects far away** (direct memory access on by default, as in Pink-shadPS4). Distant trees without "colored garbage". |
| **0.0.13** | **No more crashes:** fixed the 0.0.12 crash in the intro/menu (the game asked for more textures than its pool holds). Tested ~40 min across the map with two save loads. **Lake reflections** over almost the whole surface, with ripples (a shader loop guard cut the reflection rays short). |
| **0.0.12** | **Sharp textures back, without crashes:** fixed the memory corruption that closed the game after loading a save, and texture streaming is back (much sharper rocks and walls). **Water:** splashes, rings and foam while swimming; the lake reflects the sky and the sun's glint; environment reflections use each probe's correct cubemap (fix from Pink-shadPS4). |
| **0.0.11** | Fixed the "colored garbage" grass texture of 0.0.10. |


</details>

Full details in the [CHANGELOG](CHANGELOG.md) (in Portuguese, with English summaries for recent releases).

---

## Building

### Windows

Windows with [MSYS2](https://www.msys2.org/) (CLANG64); packages:
[packaging/windows/README.md](packaging/windows/README.md). To freeze `SotC.exe`: a Windows
Python with PyInstaller and Pillow (`WINPYTHON`).

```
bash build.sh                              # out/bb-probe.exe
bash packaging/windows/package_sotc.sh     # dist/SotC-PC.zip
```

### Linux

Precisa de / needs GCC 14+ (C++23), CMake, Ninja, Python 3, glslang, SDL3 e / and Vulkan
headers 1.4+. O FFmpeg das distribuições não serve / distribution FFmpeg won't do: o do Fedora
vem sem H.264/HEVC (os vídeos do jogo / the game's videos), e o do Ubuntu arrasta ~100
bibliotecas para a AppImage / drags ~100 libraries into the AppImage. O
`packaging/linux/build_ffmpeg.sh` compila um FFmpeg mínimo / builds a minimal one into
`out/ffmpeg`, que o / which `build.sh` usa sozinho / picks up by itself.

**Fedora (43+):**

```
sudo dnf install gcc gcc-c++ make cmake ninja-build cargo pkgconf-pkg-config python3 python3-tkinter python3-pillow-tk git nasm patchelf \
    vulkan-headers vulkan-loader-devel glslang VulkanMemoryAllocator-devel SDL3-devel \
    fmt-devel boost-devel robin-map-devel xxhash-devel zydis-devel libX11-devel
git submodule update --init --recursive
bash packaging/linux/build_ffmpeg.sh        # out/ffmpeg (uma vez / once)
./build.sh                                  # out/bb-probe, out/gpu/libbbgpu.so
./sotc.sh                                   # roda / runs (sotc.ini: SOTC_GAME_DIR, SOTC_SYS_MODULES)
bash packaging/linux/build_appimage.sh      # dist/SotC-PC-<versão>-linux-x86_64.AppImage
```

**Ubuntu 24.04:** o GCC 13, o SDL e os headers do Vulkan do sistema são antigos / the system
GCC 13, SDL and Vulkan headers are too old:

```
sudo apt install build-essential gcc-14 g++-14 cmake ninja-build cargo pkg-config python3 python3-tk python3-pil python3-pil.imagetk git nasm \
    patchelf libvulkan-dev glslang-tools libvulkan-memory-allocator-dev libfmt-dev libboost-dev \
    libxxhash-dev libzydis-dev libx11-dev libxext-dev libwayland-dev libxkbcommon-dev \
    libpulse-dev libasound2-dev
# SDL3, Vulkan-Headers e / and robin-map da fonte / from source (cmake + install):
#   https://github.com/libsdl-org/SDL (release-3.2.x), https://github.com/KhronosGroup/Vulkan-Headers,
#   https://github.com/Tessil/robin-map
bash packaging/linux/build_ffmpeg.sh
CC=gcc-14 CXX=g++-14 CPATH=/usr/local/include ./build.sh
bash packaging/linux/build_appimage.sh
```

**NixOS:** `./build.sh` entra sozinho no / enters `shell.nix` by itself (FFmpeg do Nix / Nix's FFmpeg).

Testes / tests: `./build.sh --test`. A AppImage leva o loader, a biblioteca de GPU, os scripts, o
lançador com o Python, o Tcl/Tk e o Pillow da máquina de build e as bibliotecas que eles usam, menos o
sistema base (glibc, libstdc++, loader do Vulkan, fontconfig, freetype) e as que o driver de vídeo
e o servidor de som do sistema carregam (Wayland, X11/xcb, libdrm, gbm, expat, zlib, zstd, PipeWire, ALSA) / The AppImage carries the
loader, GPU library, scripts, the launcher with the build machine's Python, Tcl/Tk and Pillow, and their
libraries except the base system (glibc, libstdc++, Vulkan loader, fontconfig, freetype) and those
the host's graphics driver and sound server load (Wayland, X11/xcb, libdrm, gbm, expat, zlib, zstd,
PipeWire, ALSA). Precisa de / needs `patchelf`; o `appimagetool` é baixado em /
is downloaded into `out/tools` (ou / or `APPIMAGETOOL=<caminho / path>`).

Packaging refuses any `.sprx`/`.prx`: Sony firmware never goes into the package. Test tools:
`tools/`. Diagnostic variables: [docs/sotc/README-SotC.md](docs/sotc/README-SotC.md).

## Credits

- [bloodborne_pc](https://github.com/Supermedo/bloodborne_pc) (Supermedo, deadinside28 and
  forks): loader, native runtime and launcher. Original README: [docs/bbport](docs/bbport/README.md).
  The launcher's look (`launcher/sotc_theme.py`) comes from its 1.9 launcher theme, with the
  [Cinzel](https://github.com/NDISCOVER/Cinzel) and [Inter](https://github.com/rsms/inter) fonts
  (SIL Open Font License).
- [shadPS4](https://github.com/shadps4-emu/shadPS4) and the shadPS4 SotC fork: Vulkan video core.
- [Pink-shadPS4](https://github.com/luizgustavs/Pink-shadPS4) (luizgustavs): culling cvars, BPE
  heap guard, periodic submission, command recording thread, shader fixes (fetch-shader
  constants, `V_ALIGNBIT`, `V_CVT_PK_U8_F32`), dynamic T# tables (`dynamic_tsharp_array_size`),
  the LOD statistics approach and direct memory access for SotC.
- Community pull requests and forks: **Oussama268**, **Lucas-blip-png**, **Gabriell-os**,
  **jownatan**, **xeodeo**, **nakaionyt / y7ngboy**, **tabnul**, **EdouardSence**, **Einar**,
  **KingJhoss**, **nosekefik**, **raulbezerro-dev**, **Lukto02**, **SotC-Work**, **marko0905**, **mrgroeff**, **joaobatista235**, **elripalda**, **NathanMBR**, **JihedMrouki**, **ludoviciphilip** and everyone who reports issues with logs.
- 60 FPS patch: illusion (GoldHEN cheats).

License: **GPL-2.0-or-later** ([LICENSE](LICENSE)).
