// SPDX-License-Identifier: GPL-2.0-or-later
// sotc: what the guest's bytes were when the GPU was given a range on a stack page to write.

#pragma once

#include <algorithm>
#include <atomic>
#include <bitset>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "common/types.h"

namespace VideoCore {

/// The pages of a fiber stack, and the 16 KiB under it, are never protected. Buffers share them:
/// the game can free one and use its memory again without a fault, and the "written by the GPU"
/// mark stays. When the stack ends the pages are protected again, and the next access would read
/// the old GPU bytes back over what lives there now.
///
/// This class keeps a copy of the guest's bytes of each marked range on those pages, taken at its
/// last mark. When the stack ends (Plan), a marked range is
///  - dropped where it lies in the memory of the ended stack itself;
///  - dropped when the guest changed any of its bytes since the mark: the guest's are newer;
///  - kept when it did not change, or when there is no copy to tell: a live neighbour, whose data
///    the next access reads back as usual.
/// All of a range goes, not only the bytes that differ: a new value can share bytes with the old
/// one (the high half of a pointer), and those must not come from the GPU either.
///
/// No guest address is touched here: callers read through the backing.
class StackMarks {
public:
    static constexpr u64 PageSize = 4096;

    struct Page {
        u8 bytes[PageSize];
        std::bitset<PageSize> known;
    };
    /// The copies of pages that stopped being stack pages.
    using Copies = std::map<u64, std::unique_ptr<Page>>;
    /// [first, second)
    using Range = std::pair<u64, u64>;

    struct Result {
        std::vector<Range> drop;
        u64 stack_bytes = 0;     ///< dropped: inside the ended stack
        u64 rewritten_bytes = 0; ///< dropped: ranges the guest wrote after their mark
        u64 kept_bytes = 0;      ///< kept: unchanged since the mark
        u64 unknown_bytes = 0;   ///< kept: no copy (part) to compare with
    };

    /// Before the pages [begin, end) enter the stack registry (page aligned, counted).
    void Track(u64 begin, u64 end) {
        std::scoped_lock lock{mutex};
        for (u64 page = begin; page < end; page += PageSize) {
            if (++pages[page].stacks == 1) {
                if (auto* chunk = Chunk(page)) {
                    chunk->fetch_add(1, std::memory_order_release);
                }
            }
        }
    }

    /// After they left it. Returns the copies of the pages no other stack uses.
    Copies Untrack(u64 begin, u64 end) {
        Copies out;
        std::scoped_lock lock{mutex};
        for (u64 page = begin; page < end; page += PageSize) {
            const auto it = pages.find(page);
            if (it == pages.end() || --it->second.stacks != 0) {
                continue;
            }
            out.emplace(page, std::move(it->second.copy)); // null: never marked
            pages.erase(it);
            if (auto* chunk = Chunk(page)) {
                chunk->fetch_sub(1, std::memory_order_release);
            }
        }
        return out;
    }

    /// Nothing on [begin, end) is GPU-written: copies left there belong to marks already gone.
    void Forget(u64 begin, u64 end) {
        std::scoped_lock lock{mutex};
        for (auto it = pages.lower_bound(begin); it != pages.end() && it->first < end; ++it) {
            it->second.copy.reset();
        }
    }

    /// The GPU gets [addr, addr + size) to write. fetch(address, out, bytes) -> bool reads guest
    /// memory. only_missing: leaves the bytes alone that already have a copy.
    template <typename Fetch>
    void Mark(u64 addr, u64 size, Fetch&& fetch, bool only_missing = false) {
        if (size == 0 || !MayHold(addr, size)) {
            return;
        }
        const u64 end = addr + size;
        std::scoped_lock lock{mutex};
        for (auto it = pages.lower_bound(addr & ~(PageSize - 1));
             it != pages.end() && it->first < end; ++it) {
            const u64 lo = std::max(addr, it->first);
            const u64 hi = std::min(end, it->first + PageSize);
            u8 now[PageSize];
            const u64 at = lo - it->first;
            const bool ok = fetch(lo, now, hi - lo);
            auto& copy = it->second.copy;
            if (!copy) {
                if (!ok) {
                    continue;
                }
                copy = std::make_unique<Page>();
            }
            for (u64 i = 0; i < hi - lo; ++i) {
                if (only_missing && copy->known[at + i]) {
                    continue;
                }
                copy->bytes[at + i] = now[i];
                copy->known[at + i] = ok;
            }
        }
    }

    /// marked: the GPU-written ranges of the pages in copies; [stack_lo, stack_hi): the memory of
    /// the stack that ended, without the margin. A range is judged by its part on those pages:
    /// the rest of it was protected all along.
    template <typename Fetch>
    static Result Plan(const Copies& copies, const std::vector<Range>& marked, u64 stack_lo,
                       u64 stack_hi, Fetch&& fetch) {
        Result r;
        for (const auto& [begin, end] : marked) {
            // The runs of the range over pages that left.
            for (u64 lo = begin; lo < end;) {
                if (!copies.contains(lo & ~(PageSize - 1))) {
                    lo = (lo & ~(PageSize - 1)) + PageSize;
                    continue;
                }
                u64 hi = lo;
                while (hi < end && copies.contains(hi & ~(PageSize - 1))) {
                    hi = std::min(end, (hi & ~(PageSize - 1)) + PageSize);
                }
                const u64 in_lo = std::clamp(stack_lo, lo, hi);
                const u64 in_hi = std::clamp(stack_hi, in_lo, hi);
                if (in_hi > in_lo) {
                    r.drop.emplace_back(in_lo, in_hi);
                    r.stack_bytes += in_hi - in_lo;
                }
                Judge(copies, lo, in_lo, fetch, r);
                Judge(copies, in_hi, hi, fetch, r);
                lo = hi;
            }
        }
        return r;
    }

private:
    struct Tracked {
        u32 stacks = 0;
        std::unique_ptr<Page> copy;
    };

    template <typename Fetch>
    static void Judge(const Copies& copies, u64 lo, u64 hi, Fetch& fetch, Result& r) {
        if (hi <= lo) {
            return;
        }
        bool changed = false, known = true;
        for (u64 at = lo; at < hi && !changed;) {
            const u64 page = at & ~(PageSize - 1);
            const u64 next = std::min(hi, page + PageSize);
            const Page* copy = copies.at(page).get();
            u8 now[PageSize];
            if (!copy || !fetch(at, now, next - at)) {
                known = false;
            } else {
                for (u64 i = 0; i < next - at; ++i) {
                    if (!copy->known[at - page + i]) {
                        known = false;
                    } else if (copy->bytes[at - page + i] != now[i]) {
                        changed = true;
                        break;
                    }
                }
            }
            at = next;
        }
        if (changed) {
            r.drop.emplace_back(lo, hi);
            r.rewritten_bytes += hi - lo;
        } else {
            (known ? r.kept_bytes : r.unknown_bytes) += hi - lo;
        }
    }

    // Stack pages per 2 MiB: answers almost every mark without the lock.
    static constexpr u64 ChunkBits = 21;
    static constexpr u64 NumChunks = 1ULL << (40 - ChunkBits);

    std::atomic<u16>* Chunk(u64 addr) {
        return addr >> ChunkBits < NumChunks ? &chunks[addr >> ChunkBits] : nullptr;
    }
    bool MayHold(u64 addr, u64 size) const {
        const u64 last = (addr + size - 1) >> ChunkBits;
        for (u64 i = addr >> ChunkBits; i <= last && i < NumChunks; ++i) {
            if (chunks[i].load(std::memory_order_acquire) != 0) {
                return true;
            }
        }
        return false;
    }

    std::mutex mutex;
    std::map<u64, Tracked> pages;
    std::unique_ptr<std::atomic<u16>[]> chunks{new std::atomic<u16>[NumChunks]()};
};

/// SOTC_STACK_DROP_GPU=0: marks stay when a stack ends, as before.
inline const bool kStackDropGpu = [] {
    const char* v = std::getenv("SOTC_STACK_DROP_GPU");
    return !(v && v[0] == '0');
}();

inline StackMarks& TheStackMarks() {
    static StackMarks& marks = *new StackMarks; // never destroyed: threads outlive main
    return marks;
}

} // namespace VideoCore
