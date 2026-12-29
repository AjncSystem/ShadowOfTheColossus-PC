// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_write_log.h"
#include "video_core/mark_history.h" // before windows.h (its min and max macros)

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#ifdef _WIN32
#include <windows.h>
#undef near
#else
#include <sys/uio.h>
#include <ucontext.h>
#include <unistd.h>
#endif
#include <x86intrin.h>

namespace BbWriteLog {
namespace {
struct Entry {
    std::uint64_t address, size, first, tsc;
    std::uint32_t source, tid;
};
constexpr std::size_t Size = 1 << 20;
std::array<Entry, Size> ring;
std::atomic<std::uint64_t> head{0};
// Writes that contained the suspicious qword (see Note), with the exact address.
std::array<Entry, 256> hits;
std::atomic<std::uint64_t> hits_head{0};
constexpr std::uint64_t Pattern = 0x0000005300000000ull;

bool ReadSafely(std::uint64_t address, std::uint64_t* out) {
#ifdef _WIN32
    SIZE_T done = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), out,
                             sizeof(*out), &done) &&
           done == sizeof(*out);
#else
    iovec local{out, sizeof(*out)}, remote{reinterpret_cast<void*>(address), sizeof(*out)};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == ssize_t(sizeof(*out));
#endif
}

void Push(std::array<Entry, Size>& r, std::atomic<std::uint64_t>& h, const Entry& e) {
    r[h.fetch_add(1, std::memory_order_relaxed) % r.size()] = e;
}
} // namespace

void Record(std::uint64_t address, const void* data, std::uint64_t size, Source source);

int Mode() {
    static const int mode = [] {
        const char* env = std::getenv("BB_WRITE_LOG");
        return env ? std::atoi(env) : 0;
    }();
    return mode;
}

bool Enabled() {
    return Mode() == 1;
}

void NoteIntent(std::uint64_t address, const void* data, std::uint64_t size, Source source) {
    if (Mode() == 2) {
        Record(address, data, size, source);
    }
}

void Note(std::uint64_t address, const void* data, std::uint64_t size, Source source) {
    if (Enabled()) {
        Record(address, data, size, source);
    }
}

void Record(std::uint64_t address, const void* data, std::uint64_t size, Source source) {
    // Per-source totals every 10 s (which kind of write runs when the guest's data breaks).
    static std::atomic<std::uint64_t> counts[32], byte_totals[32], last_report{0};
    const std::uint32_t slot = source < 32 ? source : 31;
    counts[slot].fetch_add(1, std::memory_order_relaxed);
    byte_totals[slot].fetch_add(size, std::memory_order_relaxed);
    const std::uint64_t tsc_now = __rdtsc();
    std::uint64_t prev = last_report.load(std::memory_order_relaxed);
    if (tsc_now - prev > 30'000'000'000ull && last_report.compare_exchange_strong(prev, tsc_now)) {
        std::string line = "Write log totals:";
        for (std::uint32_t i = 0; i < 32; ++i) {
            if (const std::uint64_t c = counts[i].exchange(0)) {
                line += " src" + std::to_string(i) + "=" + std::to_string(c) + "/" +
                        std::to_string(byte_totals[i].exchange(0) >> 10) + "KiB";
            }
        }
        std::fprintf(stderr, "%s\n", line.c_str());
    }
    static thread_local const std::uint32_t tid = static_cast<std::uint32_t>(gettid());
    Entry e{address, size, 0, __rdtsc(), source, tid};
    std::memcpy(&e.first, data, size < 8 ? size : 8);
    Push(ring, head, e);
    // Only small writes are scanned: scanning downloads of megabytes delays them enough to hide
    // the race this log is for.
    if (size > 64) {
        return;
    }
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::uint64_t at = (8 - (address & 7)) & 7; at + 8 <= size; at += 8) {
        std::uint64_t v;
        std::memcpy(&v, bytes + at, 8);
        if (v == Pattern) {
            Entry hit = e;
            hit.address = address + at;
            hit.first = v;
            hits[hits_head.fetch_add(1, std::memory_order_relaxed) % hits.size()] = hit;
        }
    }
}
} // namespace BbWriteLog

extern "C" void bbgpu_dump_guest_writes(void* ucontext) {
    using namespace BbWriteLog;
    if (VideoCore::kMarkHistory) {
        std::fputs(VideoCore::TheMarkHistory().CrashReport().c_str(), stderr);
    }
    if (Mode() == 0) {
        return;
    }
#ifdef _WIN32
    // The loader passes EXCEPTION_POINTERS (see signal_context.cpp).
    const CONTEXT* c = static_cast<const EXCEPTION_POINTERS*>(ucontext)->ContextRecord;
    const std::uint64_t regs[] = {c->Rax, c->Rbx, c->Rcx, c->Rdx, c->Rsi, c->Rdi, c->R14, c->R15,
                                  c->R12, c->R13};
#else
    const auto* uc = static_cast<const ucontext_t*>(ucontext);
    const auto* g = uc->uc_mcontext.gregs;
    const std::uint64_t regs[] = {std::uint64_t(g[REG_RAX]), std::uint64_t(g[REG_RBX]),
                                  std::uint64_t(g[REG_RCX]), std::uint64_t(g[REG_RDX]),
                                  std::uint64_t(g[REG_RSI]), std::uint64_t(g[REG_RDI]),
                                  std::uint64_t(g[REG_R14]), std::uint64_t(g[REG_R15]),
                                  std::uint64_t(g[REG_R12]), std::uint64_t(g[REG_R13])};
#endif
    const char* names[] = {"rax", "rbx", "rcx", "rdx", "rsi", "rdi", "r14", "r15", "r12", "r13"};
    for (int i = 0; i < 10; ++i) {
        std::fprintf(stderr, "Write log: %s=%#llx\n", names[i], (unsigned long long)regs[i]);
    }
    const char* sources[] = {"backing",      "WriteData",           "fence",
                             "EOP (decoded)", "WriteData (decoded)", "EOS (decoded)"};
    const std::uint64_t now = __rdtsc();
    const auto print = [&](const Entry& e, const char* what) {
        std::fprintf(stderr,
                     "Write log: %s %s %#llx +%llu first %#llx tid %u, %.3f s before the fault\n",
                     what, e.source < 6 ? sources[e.source]
                           : e.source == 11 ? "buffer readback"
                           : e.source == 12 ? "fence/label"
                           : e.source == 13 ? "image download"
                           : e.source == 10 ? "buffer readback (heap guard) or backing"
                           : e.source == 20 ? "replace from CPU"
                           : "backing (other)",
                     (unsigned long long)e.address,
                     (unsigned long long)e.size, (unsigned long long)e.first, e.tid,
                     double(now - e.tsc) / 3.0e9);
    };
    const std::uint64_t nh = hits_head.load();
    for (std::uint64_t i = nh > hits.size() ? nh - hits.size() : 0; i < nh; ++i) {
        print(hits[i % hits.size()], "pattern");
    }
    // The block the guest read (rax) and all logged writes into it or its neighbours.
    const std::uint64_t block = regs[0];
    for (std::uint64_t at = block - 0x30; at < block + 0x60; at += 8) {
        // sotc: rax can be garbage: a direct read here would fault inside the crash handler.
        std::uint64_t value = 0;
        if (block < 0x10000 || !ReadSafely(at, &value)) {
            continue;
        }
        std::fprintf(stderr, "Write log: [%#llx] = %#llx\n", (unsigned long long)at,
                     (unsigned long long)value);
    }
    {
        const std::uint64_t n = head.load();
        int shown = 0;
        for (std::uint64_t i = n; i-- > (n > Size ? n - Size : 0) && shown < 200;) {
            const Entry& e = ring[i % Size];
            if (e.address + e.size > block - 0x30 && e.address < block + 0x60) {
                print(e, "in block");
                ++shown;
            }
        }
        shown = 0;
        for (std::uint64_t i = n; i-- > (n > Size ? n - Size : 0) && shown < 40;) {
            const Entry& e = ring[i % Size];
            if ((e.first & 0xffffffffull) == 0x53 || (e.first >> 32) == 0x53) {
                print(e, "value 0x53");
                ++shown;
            }
        }
    }
    const std::uint64_t n = head.load();
    // sotc: the writes over the heap block header each register points at or just after, newest
    // first: who broke a header the game's heap reads (rbx, r12 and r13 in the free at 0x495e0).
    for (int k = 0; k < 10; ++k) {
        const std::uint64_t r = regs[k];
        if (r < 0x100000000ull || r >= 0x10000000000ull) {
            continue;
        }
        int covering = 0;
        for (std::uint64_t i = n; i-- > (n > Size ? n - Size : 0) && covering < 16;) {
            const Entry& e = ring[i % Size];
            if (e.address < r + 0x10 && e.address + e.size > r - 0x10) {
                print(e, names[k]);
                ++covering;
            }
        }
        std::fprintf(stderr, "Write log: %s: %d logged writes cover its header\n", names[k], covering);
    }
    // Writes that cover the chunk header the guest read (rax..rax+0x40) or the registers.
    int shown = 0;
    for (std::uint64_t i = n; i-- > (n > Size ? n - Size : 0) && shown < 64;) {
        const Entry& e = ring[i % Size];
        bool near = false;
        for (const auto r : regs) {
            near |= r + 0x1000 > e.address && r < e.address + e.size + 0x1000;
        }
        if (near) {
            print(e, "near");
            ++shown;
        }
    }
    std::fprintf(stderr, "Write log: %llu writes logged\n", (unsigned long long)n);
}
