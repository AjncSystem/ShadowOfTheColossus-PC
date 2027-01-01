// SPDX-FileCopyrightText: Copyright 2027 SotC-PC
// SPDX-License-Identifier: GPL-2.0-or-later

// sotc: diagnostics for the indirect draws whose arguments stay on the GPU (#550, RX 580: the
// first draw that does not finish before the device loss is one of them, or an empty one).
// Everything here is off by default.
//
// SOTC_INDIRECT_ARGS=1: right before each such draw the GPU copies the arguments it is about to
// read into host memory. The device-lost report prints them with the guest address, the stride,
// the indices bound and the last GPU write that covered them. The copies are also checked when
// their slot is used again, so wrong arguments are reported without a crash. =2 prints a summary
// every 600 frames as well. Cost: each of these draws (about 170-240 a frame in heavy scenes) ends
// the render pass for a 20-byte copy and a barrier. It changes the timing of the GPU.
//
// SOTC_SKIP_INDIRECT=gpu|empty|all: leaves out the draws with GPU arguments, the draws whose
// arguments the CPU read as empty (0 indices or 0 instances), or both. "gpu" takes real objects
// out of the picture: it is a test, not a fix.
//
// No Vulkan in here: the rasterizer records the copy.

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace SotcIndirectArgs {

/// How a marked draw got its arguments (also in the marker lines, sotc_gpu_markers.h).
enum Path : uint32_t { PathNone = 0, PathCpu = 1, PathGpu = 2 };

inline int Mode() {
    static const int mode = [] {
        const char* v = std::getenv("SOTC_INDIRECT_ARGS");
        return v && v[0] == '1' ? 1 : v && v[0] == '2' ? 2 : 0;
    }();
    return mode;
}
inline bool On() {
    return Mode() != 0;
}

enum SkipBits : uint32_t { SkipGpu = 1, SkipEmpty = 2 };
inline uint32_t ParseSkip(const char* v) {
    if (!v) {
        return 0;
    }
    return std::strcmp(v, "gpu") == 0     ? SkipGpu
           : std::strcmp(v, "empty") == 0 ? SkipEmpty
           : std::strcmp(v, "all") == 0   ? SkipGpu | SkipEmpty
                                          : 0;
}
/// True when SOTC_SKIP_INDIRECT leaves this draw out; counts it in the log (1, 2, 4, 8...).
inline bool Skips(Path path, uint32_t count, uint32_t instances) {
    static const uint32_t bits = [] {
        const uint32_t b = ParseSkip(std::getenv("SOTC_SKIP_INDIRECT"));
        if (b) {
            std::fprintf(stderr, "SOTC skip indirect: on (TEST), GPU arguments %d, empty %d\n",
                         int((b & SkipGpu) != 0), int((b & SkipEmpty) != 0));
        }
        return b;
    }();
    if (bits == 0) [[likely]] {
        return false;
    }
    const bool gpu = path == PathGpu;
    if (gpu ? !(bits & SkipGpu) : !((bits & SkipEmpty) && (count == 0 || instances == 0))) {
        return false;
    }
    static uint64_t skipped[2]{}; // draw thread only
    const uint64_t n = ++skipped[gpu];
    if ((n & (n - 1)) == 0) {
        std::fprintf(stderr, "SOTC skip indirect: %llu %s left out\n",
                     static_cast<unsigned long long>(n),
                     gpu ? "draws with GPU arguments" : "empty draws");
    }
    return true;
}

/// Who wrote the arguments.
enum Writer : uint32_t { WriterShader, WriterFill, WriterCopy, WriterUpload, WriterNone };
inline const char* WriterName(uint32_t w) {
    switch (w) {
    case WriterShader:
        return "shader";
    case WriterFill:
        return "DMA fill";
    case WriterCopy:
        return "DMA copy";
    case WriterUpload:
        return "upload from the CPU";
    default:
        return "unknown";
    }
}

struct Write {
    uint64_t addr{};
    uint64_t size{};
    uint64_t program{};
    uint64_t tick{};
    uint32_t writer{WriterNone};
};

/// The last GPU writes, newest first in Find.
class Writes {
public:
    static constexpr uint32_t Count = 2048;
    void Note(uint32_t writer, uint64_t addr, uint64_t size, uint64_t program, uint64_t tick) {
        std::scoped_lock lock{mutex};
        ring[next++ % Count] = {addr, size, program, tick, writer};
    }
    Write Find(uint64_t addr, uint64_t size) {
        std::scoped_lock lock{mutex};
        for (uint64_t i = next; i > 0 && next - i < Count; --i) {
            const Write& w = ring[(i - 1) % Count];
            if (w.addr < addr + size && addr < w.addr + w.size) {
                return w;
            }
        }
        return {};
    }

private:
    std::mutex mutex;
    std::array<Write, Count> ring{};
    uint64_t next{};
};
inline Writes writes;

/// What the writes on this thread are while one of the DMA paths of the rasterizer runs.
inline thread_local uint32_t current_writer = WriterShader;
struct WriterScope {
    explicit WriterScope(uint32_t w) : old{current_writer} {
        current_writer = w;
    }
    ~WriterScope() {
        current_writer = old;
    }
    uint32_t old;
};

constexpr uint32_t SlotCount = 4096;
constexpr uint32_t SlotWords = 8; ///< 5 of arguments, [5] the count of a draw with a count buffer
constexpr uint32_t SlotBytes = SlotWords * 4;
constexpr uint32_t Unwritten = 0xDEADBEEF;

struct Draw {
    uint32_t seq{}; ///< marker number (0: markers off)
    bool used{};
    bool indexed{};
    bool barrier{}; ///< a barrier was written for this draw
    bool skipped{};
    uint32_t stride{};
    uint32_t max_count{};
    uint32_t bound_indices{}; ///< indices the draw made resident and up to date
    uint64_t address{};
    uint64_t count_address{};
    uint64_t arena_offset{};
    uint64_t arena_size{};
    uint64_t vs_hash{};
    uint64_t tick{};
    uint32_t flip{};
    Write writer{};
};

inline Draw slots[SlotCount];
inline std::atomic<uint64_t> next_slot{0};
inline volatile uint32_t* mapped = nullptr;
inline uint64_t missed = 0; ///< draws not copied: their slot was still in use by the GPU

/// The reason the arguments cannot be right, or null.
inline const char* Suspicious(const Draw& d, const uint32_t (&a)[SlotWords]) {
    if (d.address & 3 || d.arena_offset & 3) {
        return "address not a multiple of 4";
    }
    if (d.arena_offset + uint64_t{d.stride} * d.max_count > d.arena_size) {
        return "arguments past the end of the buffer";
    }
    if (d.count_address && a[5] > d.max_count) {
        return "draw count over the maximum";
    }
    if (a[0] == 0 || a[1] == 0) {
        return nullptr; // draws nothing
    }
    if (a[0] > 10'000'000) {
        return "huge index count";
    }
    if (a[1] > 1'000'000) {
        return "huge instance count";
    }
    if (d.indexed && uint64_t{a[2]} + a[0] > d.bound_indices) {
        return "indices past the index buffer";
    }
    return nullptr;
}

inline void ReadSlot(uint32_t slot, uint32_t (&a)[SlotWords]) {
    for (uint32_t i = 0; i < SlotWords; ++i) {
        a[i] = mapped[slot * SlotWords + i];
    }
}

inline void Print(const char* what, uint32_t slot) {
    const Draw& d = slots[slot];
    uint32_t a[SlotWords];
    ReadSlot(slot, a);
    std::fprintf(stderr,
                 "SOTC indirect args: %s: #%u vs %016llx, guest 0x%llx, stride %u, max %u, buffer "
                 "offset 0x%llx of 0x%llx, barrier %d%s, tick %llu, frame %u\n",
                 what, d.seq, static_cast<unsigned long long>(d.vs_hash),
                 static_cast<unsigned long long>(d.address), d.stride, d.max_count,
                 static_cast<unsigned long long>(d.arena_offset),
                 static_cast<unsigned long long>(d.arena_size), int(d.barrier),
                 d.skipped ? ", LEFT OUT" : "", static_cast<unsigned long long>(d.tick), d.flip);
    bool copied = false;
    for (uint32_t i = 0; i < (d.indexed ? 5u : 4u); ++i) {
        copied |= a[i] != Unwritten;
    }
    if (!copied) {
        std::fprintf(stderr, "SOTC indirect args:   the GPU did not get to the copy\n");
    } else if (d.indexed) {
        const char* why = Suspicious(d, a);
        std::fprintf(stderr,
                     "SOTC indirect args:   indices %u x %u, first index %u, vertex offset %d, "
                     "first instance %u; %u indices bound: %s\n",
                     a[0], a[1], a[2], static_cast<int>(a[3]), a[4], d.bound_indices,
                     why ? why : (a[0] == 0 || a[1] == 0) ? "empty" : "looks valid");
    } else {
        const char* why = Suspicious(d, a);
        std::fprintf(stderr,
                     "SOTC indirect args:   vertices %u x %u, first vertex %u, first instance %u: "
                     "%s\n",
                     a[0], a[1], a[2], a[3],
                     why ? why : (a[0] == 0 || a[1] == 0) ? "empty" : "looks valid");
    }
    if (d.count_address) {
        std::fprintf(stderr, "SOTC indirect args:   count %u from 0x%llx\n", a[5],
                     static_cast<unsigned long long>(d.count_address));
    }
    const Write& w = d.writer;
    if (w.writer == WriterNone) {
        std::fprintf(stderr, "SOTC indirect args:   last write: not among the last %u\n",
                     Writes::Count);
    } else {
        std::fprintf(stderr,
                     "SOTC indirect args:   last write: %s %016llx, 0x%llx+0x%llx, tick %llu%s\n",
                     WriterName(w.writer),
                     static_cast<unsigned long long>(w.writer == WriterShader ? w.program : 0),
                     static_cast<unsigned long long>(w.addr), static_cast<unsigned long long>(w.size),
                     static_cast<unsigned long long>(w.tick),
                     w.tick == d.tick ? " (same submit)" : "");
    }
}

struct Totals {
    uint64_t checked{}, empty{}, bad{}, not_copied{}, no_barrier{};
    uint32_t largest{};
};
inline Totals totals;

/// A slot the GPU is done with: its arguments are checked before it is used again.
inline void Check(uint32_t slot) {
    Draw& d = slots[slot];
    if (!d.used) {
        return;
    }
    uint32_t a[SlotWords];
    ReadSlot(slot, a);
    ++totals.checked;
    totals.no_barrier += !d.barrier;
    if (a[0] == Unwritten && a[1] == Unwritten) {
        ++totals.not_copied;
        return;
    }
    totals.empty += a[0] == 0 || a[1] == 0;
    totals.largest = a[0] > totals.largest ? a[0] : totals.largest;
    if (Suspicious(d, a) && ++totals.bad <= 50) {
        Print("WRONG", slot);
    }
}

/// The slot for the next draw, filled with the "not copied" mark.
inline uint32_t Claim(const Draw& d) {
    const uint32_t slot =
        static_cast<uint32_t>(next_slot.load(std::memory_order_relaxed) % SlotCount);
    Check(slot);
    for (uint32_t i = 0; i < SlotWords; ++i) {
        mapped[slot * SlotWords + i] = Unwritten;
    }
    slots[slot] = d;
    slots[slot].used = true;
    next_slot.fetch_add(1, std::memory_order_release);
    return slot;
}

inline void Summary() {
    std::fprintf(stderr,
                 "SOTC indirect args: %llu draws copied, %llu checked: %llu empty, %llu WRONG, %llu "
                 "not copied, largest count %u, %llu without a barrier of their own; %llu missed\n",
                 static_cast<unsigned long long>(next_slot.load()),
                 static_cast<unsigned long long>(totals.checked),
                 static_cast<unsigned long long>(totals.empty),
                 static_cast<unsigned long long>(totals.bad),
                 static_cast<unsigned long long>(totals.not_copied), totals.largest,
                 static_cast<unsigned long long>(totals.no_barrier),
                 static_cast<unsigned long long>(missed));
}

/// Device-lost report. finished/started: the GPU markers (0, 0 when they are off).
inline void Dump(uint32_t finished, uint32_t started) {
    if (!On() || !mapped) {
        return;
    }
    Summary();
    const uint64_t end = next_slot.load(std::memory_order_acquire);
    const uint64_t begin = end > SlotCount ? end - SlotCount : 0;
    uint32_t shown = 0;
    if (finished != 0) {
        // The draws the GPU started or was about to start, oldest first, then the last done.
        for (uint64_t i = begin; i < end && shown < 24; ++i) {
            const uint32_t seq = slots[i % SlotCount].seq;
            if (seq > finished && seq <= (started > finished ? started : finished + 1)) {
                Print(seq == finished + 1 ? "FIRST NOT FINISHED" : "started, not finished",
                      static_cast<uint32_t>(i % SlotCount));
                ++shown;
            }
        }
        if (shown == 0) {
            std::fprintf(stderr, "SOTC indirect args: no draw with GPU arguments among the "
                                 "unfinished ones\n");
        }
        shown = 0;
        for (uint64_t i = end; i > begin && shown < 4; --i) {
            const Draw& d = slots[(i - 1) % SlotCount];
            if (d.seq != 0 && d.seq <= finished) {
                Print("finished before", static_cast<uint32_t>((i - 1) % SlotCount));
                ++shown;
            }
        }
    } else {
        for (uint64_t i = end; i > begin && shown < 16; --i, ++shown) {
            Print("recent (markers off)", static_cast<uint32_t>((i - 1) % SlotCount));
        }
    }
    std::fflush(stderr);
}

} // namespace SotcIndirectArgs
