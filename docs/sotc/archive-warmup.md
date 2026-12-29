# Archive pipeline warmup

This optional tool prepares a local Vulkan driver cache before the first game frame.
It needs a source build of the renderer, Python with the launcher's dependencies,
Rust with Cargo, and your own extracted PS4 game files. It works without a save,
recorded pipelines or a previous playthrough. Normal startup stays asynchronous.

Run these commands from the Windows source checkout after setting SOTC_GAME_DIR
to your game directory. This example uses a separate profile for settings and saves.

~~~powershell
cargo build --locked --release --manifest-path tools/csdr/Cargo.toml --target-dir out/csdr
$env:SOTC_DATA_DIR = "$PWD\out\first-launch"
python tools/archive_warmup.py "$env:SOTC_GAME_DIR" --all-layouts --play
~~~

For a scan only, omit both flags. Replace --play with --compile --settings
to prepare the cache and exit. Leave --all-layouts off for one group. Expect the
full search to take several minutes and use roughly 2 GiB for the cache on an
RTX 4090. Allow additional space for temporary files. Times, sizes and hit
rates depend on the game build, settings, GPU and driver.

Set SOTC_DRIVER_TAG to the current driver version on every invocation to
invalidate the completion marker on changes. The --play option checks the
marker and cache before starting. Use --compile without --reuse to force a run.
Keep the cache local to this device. A driver update can invalidate it.

The scanner indexes base and patch PSARC files, decodes CSDR records and passes
local shader code to the renderer in temporary manifests. Compute layouts use
GCN load/store offsets and sibling emit, spawn and update records. Graphics layouts
use linked stages or match standalone stages by semantic. Four passes model
different stream formats and direct or indirect draws. Inside each pass, the
compiler tries four layouts per depth pair, five per G-buffer pair and eight
per other graphics pair. These cover texture arrays, integer lighting inputs,
skinning streams, material strides, storage-only passes and early depth testing. Compute programs
get five trials, or six for particle programs to cover record padding.
These are bounded searches. Several trials can produce identical shader code.
Runtime bindings and render targets can still produce other combinations.

Compute and graphics run in separate processes for each layout group so driver
resources are released between batches. Pairs missing from the compiler report
get one retry in an isolated batch, with coverage logged per layout group.
The renderer never binds speculative pipelines. It persists the Vulkan driver
cache and builds the real pipeline on demand. Full pair coverage means at least
one translation per pair. The driver may still need new variants during play.

The --play path waits for recorded graphics pipelines by default and defers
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
