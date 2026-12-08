// SPDX-License-Identifier: GPL-2.0-or-later
// sotc: breadcrumbs for the user's log (user/last_run.log), always on: the last queue submits and
// the memory settings a session resolved, printed when the device is lost or a GPU wait hangs
// (Instance::ReportDeviceFault, Semaphore::Wait), so a report explains itself without another run.
// Everything here prints with std::fprintf(stderr): LOG_INFO does not reach that log.
// SOTC_CRUMBS=0 turns the recording, the block and the early GPU wait report off.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

namespace SotcCrumbs {

inline const bool kOn = [] {
    const char* v = std::getenv("SOTC_CRUMBS");
    return !v || v[0] != '0';
}();

/// Milliseconds since the process started (static initialisation, like the event log's clock in
/// src/runtime_event.c, so the two agree to within a few ms).
inline const std::chrono::steady_clock::time_point kStart = std::chrono::steady_clock::now();
inline uint64_t NowMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - kStart)
                                     .count());
}

/// Which queue operation an entry is.
enum Path : uint32_t {
    Graphics = 'G', ///< Scheduler::SubmitExecution (work semaphore tick)
    Ahead = 'A',    ///< Scheduler::SubmitAheadAndWait (a fence, no tick: its sequence number)
    Sparse = 'B',   ///< BufferCache::SubmitPendingArenaBinds (memory semaphore tick)
    Cull = 'C',     ///< SotcCullQueue (its own semaphore's tick)
};

/// The last submits of one queue. Each ring has ONE writer at a time: the thread that holds the
/// mutex of that queue (Scheduler::submit_mutex, or the cull queue's queue_mutex), so recording
/// is plain stores: no locked instruction, no shared counter bumped per draw. The fields are
/// atomics only so that the reader (another thread, when things already went wrong) is defined
/// behaviour; a relaxed store is an ordinary mov. The reader may see one entry half written.
struct Ring {
    static constexpr uint32_t Size = 32;
    struct Entry {
        std::atomic<uint64_t> tick{0};
        std::atomic<uint64_t> sema{0}; ///< VkSemaphore the tick belongs to (0: none)
        std::atomic<uint64_t> ms{0};
        std::atomic<uint32_t> path{0};
        std::atomic<uint32_t> cmdbufs{0}; ///< command buffers (Sparse: buffers bound)
        std::atomic<uint32_t> waits{0};   ///< semaphores waited for (Sparse: ranges bound)
        std::atomic<int32_t> result{0};   ///< VkResult of the queue call
    };
    Entry entries[Size];
    std::atomic<uint64_t> count{0}; ///< entries ever written

    /// Call with the queue's mutex held.
    void Record(Path path, uint64_t sema, uint64_t tick, uint32_t cmdbufs, uint32_t waits,
                int32_t result) {
        const uint64_t n = count.load(std::memory_order_relaxed);
        Entry& e = entries[n % Size];
        e.tick.store(tick, std::memory_order_relaxed);
        e.sema.store(sema, std::memory_order_relaxed);
        e.ms.store(NowMs(), std::memory_order_relaxed);
        e.path.store(path, std::memory_order_relaxed);
        e.cmdbufs.store(cmdbufs, std::memory_order_relaxed);
        e.waits.store(waits, std::memory_order_relaxed);
        e.result.store(result, std::memory_order_relaxed);
        count.store(n + 1, std::memory_order_release);
    }

    static void Print(const Entry& e, const char* indent) {
        const uint32_t path = e.path.load(std::memory_order_relaxed);
        std::fprintf(stderr, "%s%c tick %llu sema %#llx at %llu ms: %u cmdbufs, %u waits, result %d\n",
                     indent, path ? static_cast<char>(path) : '?',
                     static_cast<unsigned long long>(e.tick.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(e.sema.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(e.ms.load(std::memory_order_relaxed)),
                     e.cmdbufs.load(std::memory_order_relaxed),
                     e.waits.load(std::memory_order_relaxed),
                     e.result.load(std::memory_order_relaxed));
    }

    /// Oldest first.
    void Dump(const char* name) const {
        const uint64_t n = count.load(std::memory_order_acquire);
        const uint64_t first = n > Size ? n - Size : 0;
        std::fprintf(stderr, "SOTC crumbs: %s, last %llu of %llu submits (G graphics, A ahead, "
                             "B sparse bind, C cull):\n",
                     name, static_cast<unsigned long long>(n - first),
                     static_cast<unsigned long long>(n));
        for (uint64_t i = first; i < n; ++i) {
            Print(entries[i % Size], "  ");
        }
    }

    /// The newest entry of this semaphore's tick, or nullptr.
    const Entry* Find(uint64_t sema, uint64_t tick) const {
        const uint64_t n = count.load(std::memory_order_acquire);
        const uint64_t first = n > Size ? n - Size : 0;
        for (uint64_t i = n; i-- > first;) {
            const Entry& e = entries[i % Size];
            if (e.sema.load(std::memory_order_relaxed) == sema &&
                e.tick.load(std::memory_order_relaxed) == tick) {
                return &e;
            }
        }
        return nullptr;
    }
};

inline Ring submits;      ///< graphics queue: writers hold Scheduler::submit_mutex
inline Ring cull_submits; ///< SOTC_CULL_QUEUE's queue: writers hold its queue_mutex

inline const Ring::Entry* Find(uint64_t sema, uint64_t tick) {
    const Ring::Entry* e = submits.Find(sema, tick);
    return e ? e : cull_submits.Find(sema, tick);
}

/// NowMs() of the game's last "Loading a save or a new area" (bbgpu_request_texture_flush, from
/// src/runtime_file.c; needs SOTC_LOAD_FLUSH, the default), 0: none yet.
inline std::atomic<uint64_t> last_load_ms{0};

/// Memory settings as resolved, for the one line at start (videoout/driver.cpp). kUnset until
/// the code that resolves a value ran (the arena ones resolve on first use).
inline constexpr uint64_t kUnset = ~0ull;
inline std::atomic<uint64_t> cfg_gc_percent{kUnset};  ///< SOTC_VRAM_GC_PERCENT as clamped
inline std::atomic<uint64_t> cfg_gc_trigger{kUnset};  ///< bytes: collection starts
inline std::atomic<uint64_t> cfg_gc_pressure{kUnset}; ///< bytes
inline std::atomic<uint64_t> cfg_gc_critical{kUnset}; ///< bytes
inline std::atomic<uint64_t> cfg_arena_evict{kUnset}; ///< bytes, SOTC_ARENA_EVICT_MB after the small-card cap (0: never)
inline std::atomic<uint64_t> cfg_vma_block{kUnset};   ///< bytes (0: VMA's default)
inline std::atomic<uint64_t> cfg_arena_chunk{kUnset}; ///< bytes

inline bool ConfigResolved() {
    for (const auto* v : {&cfg_gc_percent, &cfg_gc_trigger, &cfg_gc_pressure, &cfg_gc_critical,
                          &cfg_arena_evict, &cfg_vma_block, &cfg_arena_chunk}) {
        if (v->load(std::memory_order_relaxed) == kUnset) {
            return false;
        }
    }
    return true;
}

/// The one line: "SOTC memory config: ...". Sizes in MiB.
inline void PrintConfig(uint64_t budget_bytes) {
    char text[7][24];
    const std::atomic<uint64_t>* values[7] = {&cfg_gc_percent, &cfg_gc_trigger, &cfg_gc_pressure,
                                              &cfg_gc_critical, &cfg_arena_evict, &cfg_vma_block,
                                              &cfg_arena_chunk};
    for (int i = 0; i < 7; ++i) {
        const uint64_t v = values[i]->load(std::memory_order_relaxed);
        if (v == kUnset) {
            std::snprintf(text[i], sizeof(text[i]), "?");
        } else {
            std::snprintf(text[i], sizeof(text[i]), "%llu",
                          static_cast<unsigned long long>(i == 0 ? v : v >> 20));
        }
    }
    std::fprintf(stderr,
                 "SOTC memory config: budget %llu MiB, GC at %s%% (collect from %s, pressure %s, "
                 "critical %s MiB), arena eviction limit %s MiB (0: never), VMA block %s MiB "
                 "(0: VMA's default), arena chunk %s MiB, crumbs %s\n",
                 static_cast<unsigned long long>(budget_bytes >> 20), text[0], text[1], text[2],
                 text[3], text[4], text[5], text[6], kOn ? "on" : "off (SOTC_CRUMBS=0)");
}

} // namespace SotcCrumbs
