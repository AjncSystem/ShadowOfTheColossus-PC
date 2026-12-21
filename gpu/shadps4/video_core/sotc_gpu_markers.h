// SPDX-FileCopyrightText: Copyright 2026 SotC-PC
// SPDX-License-Identifier: GPL-2.0-or-later

// sotc: GPU markers per draw and dispatch (VK_AMD_buffer_marker), for the device-lost report of
// AMD cards without VK_EXT_device_fault (Polaris: RX 470-590, #524 #543 #550), where a hung
// command buffer leaves no other trace. Before each marked command the GPU writes its number when
// the command reaches the top of the pipe, and again at the bottom of the pipe once it and all
// work before it are done. After a device loss the two numbers name the last command that
// finished and the ones that started without finishing; a ring on the CPU side keeps what each
// number was (kind, shader hashes, pipeline, submit tick, frame).
//
// On by default only on AMD without VK_EXT_device_fault; SOTC_GPU_MARKERS=0 turns it off,
// SOTC_GPU_MARKERS=1 turns it on for any AMD card. Cost: two marker writes per draw and a 40-byte
// ring entry, no waits; nothing changes on other cards (the extension is not even enabled).

#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace SotcGpuMarkers {

enum Kind : uint32_t { KDraw = 0, KDrawIndirect = 1, KDispatch = 2, KDispatchIndirect = 3 };

inline const char* KindName(uint32_t kind) {
    switch (kind) {
    case KDraw:
        return "draw";
    case KDrawIndirect:
        return "indirect draw";
    case KDispatch:
        return "compute dispatch";
    case KDispatchIndirect:
        return "indirect compute dispatch";
    default:
        return "?";
    }
}

/// -1: off by default, 0: off, 1: forced on (any AMD). Read once.
inline int EnvChoice() {
    static const int choice = [] {
        const char* v = std::getenv("SOTC_GPU_MARKERS");
        if (!v || !v[0]) {
            return -1;
        }
        return v[0] == '0' ? 0 : 1;
    }();
    return choice;
}

/// Decides whether markers are wanted on this card (the extension still has to be present).
inline bool Wanted(uint32_t vendor_id, bool has_device_fault) {
    if (vendor_id != 0x1002) {
        return false;
    }
    const int choice = EnvChoice();
    if (choice >= 0) {
        return choice == 1;
    }
    return !has_device_fault;
}

constexpr uint32_t kRingBits = 16; // 65536 commands: several frames of ~7000 draws
constexpr uint32_t kRingSize = 1u << kRingBits;

struct Entry {
    std::atomic<uint32_t> seq{0}; ///< marker number written last (0: never)
    uint32_t kind{};
    uint32_t flip{};
    uint64_t hash_main{}; ///< pixel shader of a draw (vertex shader without one), compute shader
    uint64_t hash_vs{};
    uint64_t pipeline{}; ///< VkPipeline handle
    uint64_t tick{};     ///< scheduler tick of the submit this command goes into
};

inline Entry ring[kRingSize];
inline std::atomic<uint32_t> next_seq{1};

/// Set by the instance once the marker buffer exists: two uint32 the GPU writes
/// ([0] top of pipe = started, [1] bottom of pipe = finished).
inline std::atomic<bool> on{false};
inline volatile uint32_t* mapped = nullptr;

inline bool On() {
    return on.load(std::memory_order_relaxed);
}

/// Claims a number and fills its ring entry; the caller writes the GPU markers with it.
inline uint32_t Claim(uint32_t kind, uint64_t hash_main, uint64_t hash_vs, uint64_t pipeline,
                      uint64_t tick, uint32_t flip) {
    uint32_t seq = next_seq.fetch_add(1, std::memory_order_relaxed);
    if (seq == 0) { // after 4 billion commands: 0 means "nothing yet"
        seq = next_seq.fetch_add(1, std::memory_order_relaxed);
    }
    Entry& e = ring[seq & (kRingSize - 1)];
    e.kind = kind;
    e.flip = flip;
    e.hash_main = hash_main;
    e.hash_vs = hash_vs;
    e.pipeline = pipeline;
    e.tick = tick;
    e.seq.store(seq, std::memory_order_release);
    return seq;
}

inline void PrintEntry(const char* what, uint32_t seq) {
    if (seq == 0) {
        std::fprintf(stderr, "SOTC gpu markers: %s: none\n", what);
        return;
    }
    const Entry& e = ring[seq & (kRingSize - 1)];
    if (e.seq.load(std::memory_order_acquire) != seq) {
        std::fprintf(stderr, "SOTC gpu markers: %s: #%u (no longer in the ring)\n", what, seq);
        return;
    }
    std::fprintf(stderr,
                 "SOTC gpu markers: %s: #%u %s, shader %016llx (vs %016llx), pipeline 0x%llx, "
                 "submit tick %llu, frame %u\n",
                 what, seq, KindName(e.kind), static_cast<unsigned long long>(e.hash_main),
                 static_cast<unsigned long long>(e.hash_vs),
                 static_cast<unsigned long long>(e.pipeline),
                 static_cast<unsigned long long>(e.tick), e.flip);
}

/// Device-lost report: what the GPU last finished and what it started without finishing.
inline void Dump() {
    if (!On() || !mapped) {
        return;
    }
    const uint32_t started = mapped[0];
    const uint32_t finished = mapped[1];
    const uint32_t recorded = next_seq.load(std::memory_order_relaxed) - 1;
    std::fprintf(stderr,
                 "SOTC gpu markers: last started #%u, last finished #%u, last recorded #%u "
                 "(%u started without finishing)\n",
                 started, finished, recorded,
                 started >= finished ? started - finished : 0u);
    PrintEntry("last finished", finished);
    // The command after the last finished one is the first that did not finish: the one the GPU
    // hung in, or one stuck behind it. A few more for context.
    const uint32_t last = started > finished ? started : finished + 1;
    const uint32_t shown_end = last - finished > 8 ? finished + 8 : last;
    for (uint32_t s = finished + 1; s <= shown_end && s != 0; ++s) {
        PrintEntry(s == finished + 1 ? "first not finished" : "started, not finished", s);
    }
    if (shown_end < last) {
        std::fprintf(stderr, "SOTC gpu markers: ... %u more started up to #%u\n", last - shown_end,
                     last);
        PrintEntry("last started", last);
    }
    std::fflush(stderr);
}

} // namespace SotcGpuMarkers
