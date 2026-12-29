# Archive pipeline warmup

The launcher prepares a local Vulkan driver cache before starting the game.
Press Play as usual. The first run compiles four groups of pipelines and can
take several minutes. Later launches reuse the cache. Preparation reads your
extracted PS4 game files and works without a save or previous playthrough.
If preparation fails, the launcher logs the error and continues with runtime
compilation. An incomplete batch gets another attempt on the next launch.

Source builds require Rust with Cargo for the decoder. To test preparation
separately in a Windows source checkout, set SOTC_GAME_DIR to the game
directory and run the following commands with a separate profile.

~~~powershell
cargo build --locked --release --manifest-path tools/csdr/Cargo.toml --target-dir out/csdr
$env:SOTC_DATA_DIR = "$PWD\out\first-launch"
python tools/archive_warmup.py "$env:SOTC_GAME_DIR" --all-layouts --compile --settings
~~~

For a scan only, omit all three flags. Leave --all-layouts off for one group. Expect the
full search to take several minutes and use roughly 2 GiB for the cache on an
RTX 4090. Allow additional space for temporary files. Times, sizes and hit
rates depend on the game build, settings, GPU and driver.

The launcher checks the archive, build, graphics modes and driver information
before reusing a completed run. Windows uses registered display adapter versions.
Linux checks Vulkan ICD manifests and the NVIDIA driver version when available.
Set SOTC_DRIVER_TAG to override driver detection. Use --compile without --reuse to force a run.
Keep the cache local to this device. A driver update can invalidate it.

The scanner indexes base and patch PSARC files, decodes CSDR records and passes
local shader code to the renderer in temporary manifests. Compute layouts use
GCN load/store offsets and sibling emit, spawn and update records. Graphics layouts
use linked stages or match standalone stages by semantic. Four passes model
different stream formats and direct or indirect draws. Inside each pass, the
compiler starts with four layouts per depth pair, five per G-buffer pair and eight
per other graphics pair. Additional trials match the shader's ordered resources
against stream families. These cover texture arrays, integer lighting inputs,
skinning streams, material strides, storage-only passes and early depth testing. Compute programs
start with five trials, or six for particle programs to cover record padding.
These are bounded searches. Several trials can produce identical shader code.
Runtime bindings and render targets can still produce other combinations.

Compute and graphics run in separate processes for each layout group so driver
resources are released between batches. Pairs missing from the compiler report
get one retry in an isolated batch, with coverage logged per layout group.
The renderer never binds speculative pipelines. It persists the Vulkan driver
cache and builds the real pipeline on demand. Full pair coverage means at least
one translation per pair. The driver may still need new variants during play.

Normal launches wait for recorded graphics pipelines by default and defer
driver cache saves to window close. Override with SOTC_WAIT_PRELOAD=0 for
background graphics preload or SOTC_DRIVER_CACHE_PERIODIC=1 for periodic saves.
The preparation subprocesses enable periodic saving. The four preflight logs
are in the data folder.

SOTC_CACHE_FEEDBACK=1 reports Vulkan feedback flags and duration per pipeline.
Bit 0 indicates valid feedback and bit 1 reports an application cache hit.
Compare identical recorded workloads in separate copies of the user directory
with and without the Vulkan cache. Graphics stage hashes are logged for retries.
SOTC_ARCHIVE_REPORT=1 adds compute hashes. Count each pipeline once in the replay.
The preflight build counts include repeated candidates. Only a replay measures
how many actual pipeline requests the driver can service from the cache.

Run `python tests/test_archive_warmup.py` for the synthetic archive and launcher
tests. They need neither a game dump nor a GPU.
