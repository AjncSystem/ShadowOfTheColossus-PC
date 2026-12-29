// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/types.h"

namespace VideoCore {

/**
 * sotc: SOTC_MARK_HISTORY=1, a diagnostic (off by default, changes no guest memory and no mark).
 *
 * Readbacks of old GPU data land in reused heap blocks (eboot+0x14913e, 0x49657: after the
 * credits). This tells where the GPU mark of such a readback came from: made while the page was a
 * fiber's stack (whose writes the tracker does not see), before that, or after it, by a shader that
 * still writes to the old address.
 *
 * Everything is kept in memory: a record per page, more for the pages that are or were a guest
 * stack (each marked range, and the guest's bytes when it was last marked), and a ring of events.
 * It is printed only when the heap guard keeps metadata, when a readback replaces bytes the guest
 * wrote after the mark on a page that was a stack, and at a crash.
 *
 * Guest memory is only read by the callers, through its backing and with no lock of this class
 * held: a fault handler may come in here on another thread.
 */
class MarkHistory {
public:
    static constexpr u64 PageSize = 4096;

    static u64 NowMs() { // the clock of the "SOTC CAM" lines
        return static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch())
                                    .count());
    }

    /// [begin, end): whole pages, the margin below the stack included
    void StackStart(u64 begin, u64 end, u64 now = NowMs()) {
        std::scoped_lock lock{mutex};
        Push({now, Kind::StackStart, begin, end - begin, 0});
        for (u64 page = begin / PageSize; page < (end + PageSize - 1) / PageSize; ++page) {
            Chunk& chunk = MakeChunk(page);
            Page& p = chunk.pages[page % ChunkPages];
            if (p.stack_starts == 0) {
                ++chunk.stack_pages;
                ++stack_pages;
            }
            ++p.stack_starts;
            if (p.stacks++ == 0) {
                p.stack_start_ms = now;
            }
        }
    }
    void StackEnd(u64 begin, u64 end, u64 now = NowMs()) {
        std::scoped_lock lock{mutex};
        Push({now, Kind::StackEnd, begin, end - begin, 0});
        for (u64 page = begin / PageSize; page < (end + PageSize - 1) / PageSize; ++page) {
            Page* p = FindPage(page);
            if (p && p->stacks != 0 && --p->stacks == 0) {
                p->stack_end_ms = now;
            }
        }
    }

    /// A shader got [addr, addr + size) to write. grew: part of it had no mark.
    /// read(address, out, size): the guest's bytes, false when unmapped.
    template <typename Read>
    void Mark(u64 addr, u64 size, u64 program, const void* caller, bool grew, Read&& read,
              u64 now = NowMs()) {
        if (size == 0) {
            return;
        }
        const bool timed = (++calls & 63) == 0;
        const auto t0 = timed ? std::chrono::steady_clock::now()
                              : std::chrono::steady_clock::time_point{};
        const u64 first = addr / PageSize;
        const u64 last = (addr + size - 1) / PageSize;
        std::vector<u64> stack_marked;
        std::string note;
        {
            std::scoped_lock lock{mutex};
            const bool big = last - first >= BigMarkPages;
            for (u64 page = first; page <= last;) {
                const u64 chunk_end = (page / ChunkPages + 1) * ChunkPages;
                Chunk* chunk = big ? FindChunk(page) : &MakeChunk(page);
                if (big && chunk && chunk->stack_pages == 0) {
                    chunk = nullptr;
                }
                if (!chunk) { // a large buffer away from any stack: only counted
                    page = chunk_end;
                    continue;
                }
                for (; page <= last && page < chunk_end; ++page) {
                    Page& p = chunk->pages[page % ChunkPages];
                    if (big && p.stack_starts == 0) {
                        continue;
                    }
                    if (grew || p.mark.count == 0) {
                        p.mark = {addr, size, now, now, program, program, caller, 0,
                                  p.stacks != 0, false, 0};
                    }
                    Touch(p.mark, addr, size, program, caller, p.stacks != 0, now);
                    if (p.stack_starts != 0 && stack_marked.size() < 64) {
                        stack_marked.push_back(page);
                    }
                }
            }
            if (!stack_marked.empty() && grew) {
                Push({now, Kind::Mark, addr, size, program});
            }
            if (now - last_note >= 60'000) {
                if (last_note != 0) {
                    Append(note,
                           "SOTC mark history: %llu GPU marks, about %.1f ms of the last %.0f s; "
                           "%llu pages were stacks, %llu of them marked; %llu reports\n",
                           ull(calls), double(timed_ns) * 64 / 1e6, double(now - last_note) / 1e3,
                           ull(stack_pages), ull(details), ull(reports));
                }
                timed_ns = 0;
                last_note = now;
            }
        }
        for (const u64 page : stack_marked) {
            const u64 lo = std::max(addr, page * PageSize);
            const u64 hi = std::min(addr + size, (page + 1) * PageSize);
            std::array<u8, PageSize> bytes;
            const bool ok = read(lo, bytes.data(), hi - lo);
            std::scoped_lock lock{mutex};
            Page* p = FindPage(page);
            if (!p) {
                continue;
            }
            if (!p->detail) {
                p->detail = std::make_unique<Detail>();
                ++details;
            }
            NoteRange(*p->detail, addr, size, program, caller, grew, p->stacks != 0, now);
            if (ok) {
                const u64 at = lo % PageSize;
                std::memcpy(p->detail->bytes.data() + at, bytes.data(), hi - lo);
                for (u64 i = at; i < at + (hi - lo); ++i) {
                    p->detail->known.set(i);
                }
            }
        }
        if (timed) {
            const auto ns = std::chrono::steady_clock::now() - t0;
            std::scoped_lock lock{mutex};
            timed_ns += static_cast<u64>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(ns).count());
        }
        if (!note.empty()) {
            std::fputs(note.c_str(), stderr);
        }
    }

    /// A guest write the tracker saw (its fault)
    void GuestWrite(u64 addr, u64 size, u64 now = NowMs()) {
        std::scoped_lock lock{mutex};
        const u64 first = addr / PageSize;
        const u64 last = std::min((addr + std::max<u64>(size, 1) - 1) / PageSize, first + 63);
        for (u64 page = first; page <= last; ++page) {
            if (Page* p = FindPage(page)) {
                p->guest_write_ms = now;
                if (p->stack_starts != 0) {
                    Push({now, Kind::GuestWrite, page * PageSize, PageSize, 0});
                }
            }
        }
    }

    struct Loss {
        u64 bytes = 0; ///< changed by the guest after the mark and about to be replaced
        u64 first = 0;
        u64 last = 0;
    };
    /// Before a readback is written: old = the guest's bytes there now, data = the GPU's
    Loss Compare(u64 addr, const u8* old, const u8* data, u64 size) {
        Loss loss;
        std::scoped_lock lock{mutex};
        for (u64 i = 0; i < size;) {
            const u64 at = (addr + i) % PageSize;
            const u64 n = std::min(PageSize - at, size - i);
            const Page* p = FindPage((addr + i) / PageSize);
            if (p && p->detail) {
                for (u64 k = 0; k < n; ++k) {
                    if (p->detail->known.test(at + k) && old[i + k] != p->detail->bytes[at + k] &&
                        old[i + k] != data[i + k]) {
                        loss.first = loss.bytes++ == 0 ? addr + i + k : loss.first;
                        loss.last = addr + i + k;
                    }
                }
            }
            i += n;
        }
        return loss;
    }

    /// The readback of [addr, addr + size) is over: its marks go (stack pages were skipped)
    void Copied(u64 addr, u64 size, u64 now = NowMs()) {
        std::scoped_lock lock{mutex};
        bool stack = false;
        const u64 first = addr / PageSize;
        const u64 last = (addr + size - 1) / PageSize;
        for (u64 page = first; size != 0 && page <= last; ++page) {
            Page* p = FindPage(page);
            if (!p) {
                page |= FindChunk(page) ? 0 : ChunkPages - 1;
                continue;
            }
            stack |= p->stack_starts != 0;
            p->mark.copied_ms = now;
            if (p->detail) {
                for (Range& r : p->detail->ranges) {
                    if (r.count != 0 && r.addr < addr + size && addr < r.addr + r.size) {
                        r.copied_ms = now;
                    }
                }
                // Those bytes have no mark any more: a guest write from here on loses nothing
                const u64 lo = std::max(addr, page * PageSize);
                const u64 hi = std::min(addr + size, (page + 1) * PageSize);
                for (u64 i = lo; i < hi; ++i) {
                    p->detail->known.reset(i % PageSize);
                }
            }
        }
        if (stack) {
            Push({now, Kind::Copy, addr, size, 0});
        }
    }

    /// True (and counted) when this one is to be printed: the first 24, then powers of two
    bool TakeReport() {
        std::scoped_lock lock{mutex};
        return ++reports <= 24 || (reports & (reports - 1)) == 0;
    }

    struct Write {
        u64 addr, size, gathered_ms;
        const u8* data; ///< the GPU's bytes
        const u8* old;  ///< the guest's bytes before the write (null: not read), old_size of them
        u64 old_size;
        u64 kept;  ///< bytes of heap metadata the guard kept
        u64 block; ///< the heap block holding addr, 0 unknown
        bool hot;
        Loss loss;
    };
    /// read: as in Mark, for the heap's block headers (the guard kept them)
    template <typename Read>
    std::string Report(const Write& w, Read&& read, u64 now = NowMs()) {
        std::string out;
        const bool zero = std::all_of(w.data, w.data + w.size, [](u8 v) { return v == 0; });
        u64 changed = 0;
        for (u64 i = 0; w.old && i < w.old_size; ++i) {
            changed += w.old[i] != w.data[i];
        }
        {
            std::scoped_lock lock{mutex};
            Append(out,
                   "SOTC MARK report %llu at %llu ms: write %#llx+%#llx%s, GPU bytes %s, gathered "
                   "%llu ms ago; %llu guest bytes differ, %llu of metadata kept\n",
                   ull(reports), ull(now), ull(w.addr), ull(w.size), w.hot ? " (hot)" : "",
                   zero ? "all zero" : "not all zero", ull(Age(now, w.gathered_ms)), ull(changed),
                   ull(w.kept));
            if (w.loss.bytes) {
                Append(out,
                       "SOTC MARK  the guest changed %llu of those bytes after the mark "
                       "(%#llx..%#llx): the write replaces them\n",
                       ull(w.loss.bytes), ull(w.loss.first), ull(w.loss.last));
            }
            const u64 first = w.addr / PageSize;
            const u64 last = (w.addr + w.size - 1) / PageSize;
            for (u64 page = first; page <= std::min(last, first + 3); ++page) {
                PrintPage(out, page, now);
            }
            if (last > first + 3) {
                Append(out, "SOTC MARK  (%llu more pages)\n", ull(last - first - 3));
            }
            PrintEvents(out, first * PageSize, (last + 1) * PageSize, 12, now);
        }
        PrintBlocks(out, w, read);
        return out;
    }

    /// From the crash handler: the last events, and nothing when another thread is in here
    std::string CrashReport(u64 now = NowMs()) {
        std::string out;
        std::unique_lock lock{mutex, std::try_to_lock};
        if (!lock.owns_lock()) {
            return "SOTC mark history: busy, nothing printed\n";
        }
        Append(out, "SOTC mark history at %llu ms: %llu GPU marks, %llu reports; last events:\n",
               ull(now), ull(calls), ull(reports));
        PrintEvents(out, 0, ~0ULL, 32, now);
        return out;
    }

private:
    static constexpr u64 ChunkPages = 512;
    static constexpr u64 BigMarkPages = 64;

    struct Range {
        u64 addr, size;
        u64 first_ms, last_ms;             ///< marked since, marked again last
        u64 first_program, last_program;   ///< shader hashes (1: a draw)
        const void* caller;                ///< who asked for the buffer, last
        u64 count;
        bool first_on_stack, last_on_stack; ///< the page was a stack then
        u64 copied_ms;                      ///< read back last (0: never)
    };
    struct Detail {
        std::array<Range, 8> ranges{};
        std::array<u8, PageSize> bytes{};
        std::bitset<PageSize> known;
    };
    struct Page {
        Range mark{};
        u64 stack_start_ms = 0, stack_end_ms = 0, guest_write_ms = 0;
        u32 stacks = 0; ///< registered now (neighbours overlap)
        u32 stack_starts = 0;
        std::unique_ptr<Detail> detail;
    };
    struct Chunk {
        std::array<Page, ChunkPages> pages;
        u32 stack_pages = 0;
    };
    enum class Kind { StackStart, StackEnd, Mark, GuestWrite, Copy };
    struct Event {
        u64 ms;
        Kind kind;
        u64 addr, size, program;
    };

    static unsigned long long ull(u64 value) { return value; }
    static u64 Age(u64 now, u64 then) { return now > then ? now - then : 0; }

#ifdef __GNUC__
    __attribute__((format(printf, 2, 3)))
#endif
    static void Append(std::string& out, const char* format, ...) {
        char line[512];
        va_list args;
        va_start(args, format);
        const int n = std::vsnprintf(line, sizeof(line), format, args);
        va_end(args);
        if (n > 0) {
            out.append(line, std::min<size_t>(static_cast<size_t>(n), sizeof(line) - 1));
        }
    }

    Chunk* FindChunk(u64 page) {
        const auto it = chunks.find(page / ChunkPages);
        return it == chunks.end() ? nullptr : it->second.get();
    }
    Chunk& MakeChunk(u64 page) {
        auto& chunk = chunks[page / ChunkPages];
        if (!chunk) {
            chunk = std::make_unique<Chunk>();
        }
        return *chunk;
    }
    Page* FindPage(u64 page) {
        Chunk* chunk = FindChunk(page);
        return chunk ? &chunk->pages[page % ChunkPages] : nullptr;
    }

    static void Touch(Range& r, u64 addr, u64 size, u64 program, const void* caller, bool on_stack,
                      u64 now) {
        r.addr = addr;
        r.size = size;
        r.last_ms = now;
        r.last_program = program;
        r.caller = caller;
        r.last_on_stack = on_stack;
        ++r.count;
    }
    static void NoteRange(Detail& detail, u64 addr, u64 size, u64 program, const void* caller,
                          bool grew, bool on_stack, u64 now) {
        Range* slot = &detail.ranges[0];
        for (Range& r : detail.ranges) {
            if (r.count != 0 && r.addr == addr && r.size == size) {
                slot = &r;
                break;
            }
            if (r.last_ms < slot->last_ms) { // an empty one, else the oldest
                slot = &r;
            }
        }
        if (slot->count == 0 || slot->addr != addr || slot->size != size ||
            (grew && slot->copied_ms >= slot->last_ms)) {
            *slot = {addr, size, now, now, program, program, caller, 0, on_stack, on_stack, 0};
        }
        Touch(*slot, addr, size, program, caller, on_stack, now);
    }

    void Push(const Event& event) {
        ring[ring_next++ % ring.size()] = event;
    }

    /// Where a time falls in the page's life as a stack
    static const char* When(const Page& p, u64 ms, bool on_stack) {
        if (p.stack_starts == 0) {
            return "NEVER-A-STACK";
        }
        if (on_stack) {
            return p.stacks != 0 || ms <= p.stack_end_ms ? "WHILE-A-STACK" : "?";
        }
        return p.stacks == 0 && ms >= p.stack_end_ms ? "AFTER-THE-STACK" : "BEFORE-THE-STACK";
    }

    void PrintRange(std::string& out, const Page& p, const Range& r, u64 now) const {
        Append(out,
               "SOTC MARK    %#llx+%#llx: marked %llu ms ago %s by shader %#llx, last %llu ms ago "
               "%s by %#llx (%llu times, caller %p)",
               ull(r.addr), ull(r.size), ull(Age(now, r.first_ms)),
               When(p, r.first_ms, r.first_on_stack), ull(r.first_program),
               ull(Age(now, r.last_ms)), When(p, r.last_ms, r.last_on_stack), ull(r.last_program),
               ull(r.count), r.caller);
        if (r.copied_ms != 0) {
            Append(out, ", read back %llu ms ago", ull(Age(now, r.copied_ms)));
        }
        out += '\n';
    }
    void PrintPage(std::string& out, u64 page, u64 now) {
        const Page* p = FindPage(page);
        if (!p) {
            Append(out, "SOTC MARK  page %#llx: no record (only a buffer over 256 KiB, or none)\n",
                   ull(page * PageSize));
            return;
        }
        Append(out, "SOTC MARK  page %#llx: ", ull(page * PageSize));
        if (p->stack_starts == 0) {
            out += "never a stack";
        } else {
            Append(out, "stack %u times, last from %llu ms ago ", p->stack_starts,
                   ull(Age(now, p->stack_start_ms)));
            if (p->stacks != 0) {
                out += "and still";
            } else {
                Append(out, "to %llu ms ago", ull(Age(now, p->stack_end_ms)));
            }
        }
        if (p->guest_write_ms != 0) {
            Append(out, "; last guest write seen %llu ms ago\n", ull(Age(now, p->guest_write_ms)));
        } else {
            out += "; no guest write seen\n";
        }
        if (p->mark.count != 0) {
            PrintRange(out, *p, p->mark, now);
        }
        if (p->detail) {
            for (const Range& r : p->detail->ranges) {
                if (r.count != 0 && (r.addr != p->mark.addr || r.size != p->mark.size ||
                                     r.first_ms != p->mark.first_ms)) {
                    PrintRange(out, *p, r, now);
                }
            }
        }
    }
    void PrintEvents(std::string& out, u64 lo, u64 hi, size_t most, u64 now) const {
        static constexpr const char* names[] = {"stack starts", "stack ends", "GPU mark",
                                                "guest write", "readback"};
        std::vector<const Event*> found;
        const u64 count = std::min<u64>(ring_next, ring.size());
        for (u64 i = 0; i < count && found.size() < most; ++i) {
            const Event& e = ring[(ring_next - 1 - i) % ring.size()];
            if (e.addr < hi && lo < e.addr + e.size) {
                found.push_back(&e);
            }
        }
        for (auto it = found.rbegin(); it != found.rend(); ++it) {
            const Event& e = **it;
            Append(out, "SOTC MARK  event %llu ms ago: %s %#llx+%#llx", ull(Age(now, e.ms)),
                   names[static_cast<size_t>(e.kind)], ull(e.addr), ull(e.size));
            if (e.kind == Kind::Mark) {
                Append(out, " shader %#llx", ull(e.program));
            }
            out += '\n';
        }
    }
    /// The blocks the write covers: what was there is the clue to their owner (word 0 of an
    /// object is its vtable, in the game's image)
    template <typename Read>
    static void PrintBlocks(std::string& out, const Write& w, Read&& read) {
        u64 block = w.block;
        for (int n = 0; block != 0 && n < 8 && block < w.addr + w.size; ++n) {
            std::array<u64, 2> header{};
            if (!read(block, header.data(), sizeof(header))) {
                break;
            }
            const u64 size = header[1] & ~u64{7};
            Append(out, "SOTC MARK  heap block %#llx: %s, %#llx bytes", ull(block),
                   header[1] & 1 ? "in use" : "free", ull(size));
            for (u64 i = 0; i < 4 && i * 8 < size; ++i) {
                const u64 at = block + 0x10 + i * 8;
                u64 word = 0;
                if (w.old && at >= w.addr && at + 8 <= w.addr + w.old_size) {
                    std::memcpy(&word, w.old + (at - w.addr), 8);
                } else if (at + 8 > w.addr && at < w.addr + w.size) {
                    out += " ?";
                    continue;
                } else if (!read(at, &word, 8)) {
                    break;
                }
                Append(out, " %#llx", ull(word));
            }
            out += '\n';
            if (size == 0) {
                break;
            }
            block += size + 0x10;
        }
    }

    std::mutex mutex;
    std::unordered_map<u64, std::unique_ptr<Chunk>> chunks;
    std::array<Event, 1024> ring{};
    u64 ring_next = 0;
    std::atomic<u64> calls{0};
    u64 timed_ns = 0, last_note = 0, stack_pages = 0, details = 0, reports = 0;
};

inline const bool kMarkHistory = [] {
    const char* v = std::getenv("SOTC_MARK_HISTORY");
    return v && v[0] == '1';
}();
/// Never destroyed: threads and the crash handler may still use it while the process ends
inline MarkHistory& TheMarkHistory() {
    static MarkHistory& history = *new MarkHistory;
    return history;
}

} // namespace VideoCore
