// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_map>
#include <tuple>
#include <vector>
#include <utility>
#include <boost/icl/interval_map.hpp>
#include <boost/icl/interval_set.hpp>
#include <mutex>
#include <shared_mutex>
#include <atomic>
#include "common/alignment.h"
#include "common/adaptive_mutex.h"
#include "common/assert.h"
#include "common/debug.h"
#include "common/div_ceil.h"
#include "common/error.h"
#include "common/multi_level_page_table.h"
#include "common/signal_context.h"
#include "common/thread.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "common/decoder.h"
#include "core/signals.h"
#include "shader_recompiler/ir/passes/srt.h"
#include "video_core/mark_history.h"
#include "video_core/page_manager.h"
#include "video_core/stack_marks.h"
#include "video_core/sotc_stats.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"

// src/runtime_memory.c: the runtime's view of a page next to the host protection (diagnostics).
extern "C" void runtime_memory_describe(uintptr_t address, char* out, size_t capacity);

#ifndef _WIN64
#include <sys/mman.h>
#else
#include <windows.h>
#endif
#include <string>

// sotc: image base for module-relative addresses in logs (0 where unknown).
#ifdef _WIN64
extern "C" IMAGE_DOS_HEADER __ImageBase;
static u64 ImageBaseAddress() {
    return reinterpret_cast<u64>(&__ImageBase);
}
#else
static u64 ImageBaseAddress() {
    return 0;
}
#endif

#ifdef __linux__
#include <thread>
#include <fcntl.h>
#include <ucontext.h>
#include <linux/userfaultfd.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#else
#include "common/spin_lock.h"
#endif

// sotc: the game image's base (probe.c), for SOTC_STALE_READS' eboot offsets.
static std::atomic<uint64_t> guest_image{0};
extern "C" void bb_set_guest_image(uintptr_t base) {
    guest_image.store(base, std::memory_order_relaxed);
}

namespace VideoCore {

namespace {
// sotc: the guest stack registry lock. SignalImpl::Protect holds it SHARED across the host
// protect, so a stack registered meanwhile can never be protected after RegisterGuestStack made it
// accessible (the old code released the lock before protecting: a just-registered fiber stack could
// be write-protected by an in-flight GPU protect, and a fault there cannot push its exception frame:
// silent death at startup). Writers never block to acquire it (LockStacksExclusive spins on try)
// and only edit the map while holding it, so no wait cycle can include this lock.
struct StackLock {
#ifdef _WIN32
    SRWLOCK l = SRWLOCK_INIT;
    void lock_shared() { AcquireSRWLockShared(&l); }
    bool try_lock_shared() { return TryAcquireSRWLockShared(&l) != 0; }
    void unlock_shared() { ReleaseSRWLockShared(&l); }
    bool try_lock() { return TryAcquireSRWLockExclusive(&l) != 0; }
    void unlock() { ReleaseSRWLockExclusive(&l); }
#else
    std::shared_mutex m;
    void lock_shared() { m.lock_shared(); }
    bool try_lock_shared() { return m.try_lock_shared(); }
    void unlock_shared() { m.unlock_shared(); }
    bool try_lock() { return m.try_lock(); }
    void unlock() { m.unlock(); }
#endif
};
StackLock g_guest_stacks_mutex;
/// SOTC_STACK_GUARD=0: the old early release in SignalImpl::Protect (A/B).
int StackGuardMode() {
    static const int v = [] {
        const char* e = std::getenv("SOTC_STACK_GUARD");
        return e ? std::atoi(e) : 1;
    }();
    return v;
}
/// Exclusive hold of the stack registry, acquired without ever blocking (see StackLock).
std::unique_lock<StackLock> LockStacksExclusive() {
    for (u32 spin = 0;; ++spin) {
        if (g_guest_stacks_mutex.try_lock()) {
            return std::unique_lock<StackLock>{g_guest_stacks_mutex, std::adopt_lock};
        }
        SotcStats::stack_reg_spins.fetch_add(1, std::memory_order_relaxed);
#ifdef _WIN32
        if (spin < 64) {
            YieldProcessor();
        } else if (spin < 512) {
            SwitchToThread();
        } else {
            Sleep(1);
        }
#else
        std::this_thread::yield();
#endif
    }
}
// Reference counted: the margin below one stack often covers a neighbouring stack (games pack
// fiber stacks back to back), so finalizing one must not drop the other's protection.
boost::icl::interval_map<VAddr, u32> g_guest_stacks;
// Re-applies the tracker's protection to pages that stop being stack pages.
std::function<void(VAddr, u64)> g_reapply_protection;
// sotc: the buffer cache's side of a stack that ends, see UnregisterGuestStack.
std::function<bool(VAddr, u64)> g_stack_gpu_modified;
std::function<void(VAddr, u64, const std::function<StackMarks::Copies()>&)> g_stack_drop_gpu;
// sotc (Linux): one-page queries for the loader's helper-thread read window (src/probe.c).
std::function<bool(VAddr)> g_page_read_watched;
std::function<bool(VAddr)> g_restore_page;
} // namespace

// The exception frame is written below the faulting stack pointer, so a nearly full stack also
// needs the memory just under it to stay accessible.
constexpr u64 GuestStackMargin = 16_KB;

/// sotc: whether the page belongs to a registered guest stack (logs).
static bool IsGuestStackPage(VAddr page) {
    std::shared_lock lk{g_guest_stacks_mutex};
    return g_guest_stacks.find(page) != g_guest_stacks.end();
}

void RegisterGuestStack(VAddr address, u64 size) {
    if (size == 0) {
        return;
    }
    // Whole pages: protection is page granular, so a page shared with a stack is a stack page
    // for the tracker too (never protected, never written back over).
    const VAddr begin = Common::AlignDown(address - GuestStackMargin, VAddr{4096});
    const VAddr end = Common::AlignUp(address + size, VAddr{4096});
    if (kStackDropGpu) {
        // sotc: from here on every GPU mark on these pages keeps a copy of the guest's bytes; the
        // marks already there get theirs now, while the pages are still protected.
        TheStackMarks().Track(begin, end);
        for (VAddr page = begin; g_stack_gpu_modified && page < end; page += 4096) {
            if (g_stack_gpu_modified(page, 4096)) {
                TheStackMarks().Mark(
                    page, 4096,
                    [](VAddr from, void* out, u64 bytes) {
                        return Core::Memory::Instance()->TryReadBacking(from, out, bytes);
                    },
                    true);
            }
        }
    }
    {
        auto lk = LockStacksExclusive(); // in-flight SignalImpl::Protect calls hold it shared
        g_guest_stacks += std::make_pair(boost::icl::interval<VAddr>::right_open(begin, end), 1u);
    }
    if (kMarkHistory) [[unlikely]] {
        TheMarkHistory().StackStart(begin, end);
    }
    // Protects that computed their ranges before the insert have finished their host protect
    // (they held the lock shared); later ones see the range. Make it accessible now.
    Core::Memory::Instance()->GetAddressSpace().Protect(begin, end - begin,
                                                        Core::MemoryPermission::ReadWrite);
}

void UnregisterGuestStack(VAddr address, u64 size) {
    if (size == 0) {
        return;
    }
    const VAddr begin = Common::AlignDown(address - GuestStackMargin, VAddr{4096});
    const VAddr end = Common::AlignUp(address + size, VAddr{4096});
    const auto leave = [&] {
        {
            auto lk = LockStacksExclusive();
            g_guest_stacks -=
                std::make_pair(boost::icl::interval<VAddr>::right_open(begin, end), 1u);
        }
        if (kMarkHistory) [[unlikely]] {
            TheMarkHistory().StackEnd(begin, end);
        }
        // The pages were left accessible while they were a stack: give the tracker its protection
        // back, or CPU writes there would go unnoticed (pages still used by another stack stay).
        if (g_reapply_protection) {
            g_reapply_protection(begin, end - begin);
        }
    };
    if (!kStackDropGpu) {
        leave();
        return;
    }
    // sotc: old GPU marks must not survive the stack (StackMarks says which are old). With marks
    // in the range it all happens in one draw thread command: a guest access to a page protected
    // again waits for that thread, so no readback comes before the old marks are gone, and no
    // guest write comes between the comparison and the removal of a mark.
    if (g_stack_gpu_modified && g_stack_gpu_modified(begin, end - begin)) {
        g_stack_drop_gpu(address, size, [&] {
            leave();
            return TheStackMarks().Untrack(begin, end);
        });
        return;
    }
    TheStackMarks().Forget(begin, end);
    leave();
    auto copies = TheStackMarks().Untrack(begin, end);
    // A mark that came since the look above: judged by its copy, kept when it has none.
    if (g_stack_gpu_modified && g_stack_gpu_modified(begin, end - begin)) {
        g_stack_drop_gpu(address, size, [&] { return std::move(copies); });
    }
}

// sotc: func is a NonStackRangeFn (non-owning) instead of const std::function&; see page_manager.h.
void ForEachNonStackRange(VAddr address, u64 size, NonStackRangeFn func) {
    if (size == 0) {
        return;
    }
    boost::icl::interval_set<VAddr> ranges;
    const auto window = boost::icl::interval<VAddr>::right_open(address, address + size);
    bool overlaps = false;
    {
        std::shared_lock lk{g_guest_stacks_mutex};
        const auto [first, last] = g_guest_stacks.equal_range(window);
        if (first != last) {
            overlaps = true;
            ranges += window;
            for (auto it = first; it != last; ++it) {
                ranges -= it->first;
            }
        }
    }
    if (!overlaps) {
        // Common case: nothing of the range is a stack.
        func(address, size);
        return;
    }
    static std::atomic<u32> reported{0};
    if (reported++ < 8) {
        LOG_WARNING(Render, "Not writing GPU data back over guest stack pages in {:#x}+{:#x}",
                    address, size);
    }
    for (const auto& range : ranges) {
        func(range.lower(), range.upper() - range.lower());
    }
}

struct PageManager::Impl {
    struct PageState {
        u8 num_write_watchers;
        u8 num_read_watchers;

        Core::MemoryPermission WritePerm() const noexcept {
            return num_write_watchers == 0 ? Core::MemoryPermission::Write
                                           : Core::MemoryPermission::None;
        }

        Core::MemoryPermission ReadPerm() const noexcept {
            return num_read_watchers == 0 ? Core::MemoryPermission::Read
                                          : Core::MemoryPermission::None;
        }

        Core::MemoryPermission Perms() const noexcept {
            return ReadPerm() | WritePerm();
        }

        template <bool is_read>
        u8 GetPage() const {
            if constexpr (is_read) {
                return num_read_watchers;
            } else {
                return num_write_watchers;
            }
        }

        constexpr Core::MemoryPermission Update(PageOp write_op, bool update_write = true,
                                                PageOp read_op = PageOp::None,
                                                bool update_read = false) {
            if (update_read) {
                if (read_op == PageOp::Track) {
                    ASSERT_MSG(num_read_watchers == 0, "Too many watchers");
                } else if (read_op == PageOp::Untrack) {
                    ASSERT_MSG(num_read_watchers > 0, "Not enough watchers");
                }
                num_read_watchers += std::to_underlying(read_op);
            }
            if (update_write) {
                if (write_op == PageOp::Track) {
                    ASSERT_MSG(num_write_watchers < 255, "Too many watchers");
                } else if (write_op == PageOp::Untrack) {
                    ASSERT_MSG(num_write_watchers > 0, "Not enough watchers");
                }
                num_write_watchers += std::to_underlying(write_op);
            }
            return Perms();
        }
    };

    static constexpr size_t ADDRESS_BITS = 40;
    static constexpr size_t NUM_ADDRESS_PAGES = 1ULL << (40 - PM_PAGE_BITS);
    static constexpr size_t NUM_ADDRESS_LOCKS = NUM_ADDRESS_PAGES / NUM_REGION_PAGES;
    inline static Vulkan::Rasterizer* rasterizer;

    Impl() = default;
    virtual ~Impl() = default;

    virtual void OnMap(VAddr address, size_t size) {
        // No-op
        EnsurePages(address, address + size);
    }

    virtual void OnUnmap(VAddr address, size_t size) {
        // No-op
    }

    virtual void Protect(VAddr address, size_t size, Core::MemoryPermission perms) = 0;

    /// Re-applies the protection implied by the watchers of every page in the range, after the
    /// host mapping was recreated with its default protection.
    void ReapplyProtection(VAddr address, u64 size) {
        const u64 page_start = address >> PM_PAGE_BITS;
        const u64 page_end = std::min<u64>(Common::DivCeil(address + size, PM_PAGE_SIZE),
                                           NUM_ADDRESS_PAGES);
        std::vector<u64> locked_pages;
        u64 run_begin{};
        u64 run_pages{};
        Core::MemoryPermission run_perms{};
        const auto flush = [&] {
            if (run_pages != 0) {
                Protect(run_begin << PM_PAGE_BITS, run_pages << PM_PAGE_BITS, run_perms);
                run_pages = 0;
            }
        };
        for (u64 page = page_start; page < page_end; ++page) {
            PageState* state = cached_pages.find(page);
            if (!state) {
                flush();
                continue;
            }
            locks[page].lock();
            locked_pages.push_back(page);
            const auto perms = state->Perms();
            if (perms == Core::MemoryPermission::ReadWrite) {
                flush();
                continue;
            }
            if (run_pages != 0 && perms == run_perms && run_begin + run_pages == page) {
                ++run_pages;
            } else {
                flush();
                run_begin = page;
                run_pages = 1;
                run_perms = perms;
            }
        }
        flush();
        for (const u64 page : locked_pages) {
            locks[page].unlock();
        }
    }

    /// sotc (Linux): true when the tracker read-protects the page holding address.
    bool PageReadWatched(VAddr address) {
        const PageState* state = cached_pages.find(address >> PM_PAGE_BITS);
        return state && state->num_read_watchers != 0;
    }

    /// sotc (Linux): sets the page holding address to exactly the protection its watchers imply
    /// (ReadWrite included, unlike ReapplyProtection). False when the tracker has no state.
    bool RestorePage(VAddr address) {
        const u64 page = address >> PM_PAGE_BITS;
        PageState* state = cached_pages.find(page);
        if (!state) {
            return false;
        }
        locks[page].lock();
        Protect(page << PM_PAGE_BITS, PM_PAGE_SIZE, state->Perms());
        locks[page].unlock();
        return true;
    }

    void EnsurePages(VAddr begin, VAddr end) {
        end = std::min(end, VAddr{1} << ADDRESS_BITS) - 1;
        const size_t start_page = begin >> PM_PAGE_BITS;
        const size_t end_page = end >> PM_PAGE_BITS;
        // sotc: the locks first: a page state another thread can see always has its lock.
        locks.reserve(start_page, end_page);
        cached_pages.reserve(start_page, end_page);
    }

    /// sotc: before Update: names the page, its counters and the caller when the update is about
    /// to take a counter below zero. The assertion in Update still stops the game right after.
    static void ReportUnderflow(const PageState& state, u64 page, const char* source,
                                PageOp write_op, bool update_write, PageOp read_op,
                                bool update_read) {
        const bool write = update_write && write_op == PageOp::Untrack &&
                           state.num_write_watchers == 0;
        const bool read = update_read && read_op == PageOp::Untrack &&
                          state.num_read_watchers == 0;
        if (!write && !read) [[likely]] {
            return;
        }
        std::string where;
#ifdef _WIN64
        void* frames[16]{};
        const u32 count = CaptureStackBackTrace(1, 16, frames, nullptr);
        for (u32 i = 0; i < count; ++i) {
            where += fmt::format(" {:#x}", reinterpret_cast<u64>(frames[i]) - ImageBaseAddress());
        }
#endif
        const VAddr address = page << PM_PAGE_BITS;
        std::fprintf(stderr,
                     "SOTC watchers: %s%s counter of page %#llx would go below zero (%s; write %u, "
                     "read %u); stack (image offsets):%s\n",
                     write ? "write" : "", read ? (write ? "+read" : "read") : "",
                     static_cast<unsigned long long>(address), source, state.num_write_watchers,
                     state.num_read_watchers, where.c_str());
        std::fflush(stderr);
        // These two take locks: after the line above is safely out.
        std::fprintf(stderr, "SOTC watchers: guest stack %d, mapped %d\n",
                     int(IsGuestStackPage(address)),
                     int(rasterizer->IsMapped(address, PM_PAGE_SIZE)));
        std::fflush(stderr);
    }

    void UpdatePageWatchers(VAddr addr, u64 size, PageOp write_op) {
        const u64 page_start = addr >> PM_PAGE_BITS;
        const u64 page_end = Common::DivCeil(addr + size, PM_PAGE_SIZE);

        Core::MemoryPermission perms{};
        u64 range_begin = page_start;
        u64 range_pages = 0;
        u64 potential_pages = 0;

        const auto release_pending = [&] {
            if (range_pages > 0) {
                if (SotcStats::kCmdStats) SotcStats::sys_protect_src[0].fetch_add(1, std::memory_order_relaxed);
                Protect(range_begin << PM_PAGE_BITS, range_pages << PM_PAGE_BITS, perms);
                range_pages = 0;
                potential_pages = 0;
            }
        };

        // Iterate requested pages
        const u64 aligned_addr = page_start << PM_PAGE_BITS;
        const u64 aligned_end = page_end << PM_PAGE_BITS;
        if (!rasterizer->IsMapped(aligned_addr, aligned_end - aligned_addr)) {
            // sotc: frequent while the game streams; the first few are enough.
            static std::atomic<u32> reported{0};
            if (reported.fetch_add(1, std::memory_order_relaxed) < 8) {
                LOG_WARNING(Render,
                            "Tracking memory region {:#x} - {:#x} which is not fully GPU mapped.",
                            aligned_addr, aligned_end);
            }
            EnsurePages(aligned_addr, aligned_end);
        }

        for (u64 page = page_start; page != page_end; ++page) {
            PageState* state = cached_pages.find(page);
            if (!state) {
                continue;
            }

            locks[page].lock();

            const auto old_perms = state->Perms();
            if (page == page_start) {
                perms = old_perms;
            }

            // Apply the change to the page state
            ReportUnderflow(*state, page, "image", write_op, true, PageOp::None, false);
            const auto new_perms = state->Update(write_op);
            if (new_perms != perms) [[unlikely]] {
                // If the protection changed add pending (un)protect action
                release_pending();
                perms = new_perms;
            } else if (range_pages != 0) {
                ++potential_pages;
            }

            // If the page must be (un)protected
            if (new_perms != old_perms) {
                if (range_pages == 0) {
                    // Start a new potential range
                    range_begin = page;
                    potential_pages = 1;
                }
                // Extend current range up to potential range
                range_pages = potential_pages;
            }
        }

        // Add pending (un)protect action
        release_pending();

        for (u64 page = page_start; page != page_end; ++page) {
            if (auto* lock = locks.find(page)) {
                lock->unlock();
            }
        }
    }

    void UpdatePageWatchersForRegion(VAddr base_addr, const Bounds& bounds,
                                     const RegionBits& write_mask, const RegionBits& read_mask,
                                     PageOp write_op, PageOp read_op) {
        const u64 base_page = base_addr >> PM_PAGE_BITS;
        const u64 page_start = bounds.start_word * PAGES_PER_WORD + bounds.start_page;
        const u64 page_end = bounds.end_word * PAGES_PER_WORD + bounds.end_page + 1;

        // sotc: the map notifications run after the runtime's lock is dropped, one thread can run
        // another's (flush_hooks): the game can use memory in a 16 MiB block that has no page
        // states yet. The pages below were skipped then, their watchers not counted, while the
        // region's bits changed; the notification's own invalidation then took a counter that was
        // still zero below zero. A region is one such block: created here when missing.
        if (!cached_pages.find(base_page)) [[unlikely]] {
            EnsurePages(base_addr, base_addr + HIGHER_PAGE_SIZE);
            static std::atomic<u32> early{0};
            if (early.fetch_add(1, std::memory_order_relaxed) < 32) {
                std::fprintf(stderr, "SOTC watchers: region %#llx tracked before it was mapped\n",
                             static_cast<unsigned long long>(base_addr));
            }
        }

        Core::MemoryPermission perms{};
        u64 range_begin = base_page + page_start;
        u64 range_pages = 0;
        u64 potential_pages = 0;

        const auto release_pending = [&] {
            if (range_pages > 0) {
                if (SotcStats::kCmdStats) SotcStats::sys_protect_src[1].fetch_add(1, std::memory_order_relaxed);
                Protect(range_begin << PM_PAGE_BITS, range_pages << PM_PAGE_BITS, perms);
                range_pages = 0;
                potential_pages = 0;
            }
        };

        for (u64 page = page_start; page != page_end; ++page) {
            PageState* state = cached_pages.find(base_page + page);
            if (!state) {
                continue;
            }

            locks[base_page + page].lock();

            const auto old_perms = state->Perms();
            if (page == page_start) {
                perms = old_perms;
            }

            // Apply the change to the page state
            const bool update_write = write_op != PageOp::None && write_mask.GetPage(page);
            const bool update_read = read_op != PageOp::None && read_mask.GetPage(page);
            ReportUnderflow(*state, base_page + page, "buffer region", write_op, update_write,
                            read_op, update_read);
            const auto new_perms = state->Update(write_op, update_write, read_op, update_read);

            if (new_perms != perms) [[unlikely]] {
                // If the protection changed add pending (un)protect action
                release_pending();
                perms = new_perms;
            } else if (range_pages != 0) {
                // If the protection did not change, extend the potential range
                ++potential_pages;
            }

            // If the page must be (un)protected
            if (new_perms != old_perms) {
                if (range_pages == 0) {
                    // Start a new potential range
                    range_begin = base_page + page;
                    potential_pages = 1;
                }
                // Extend current rango up to potential range
                range_pages = potential_pages;
            }
        }

        // Add pending (un)protect action
        release_pending();

        for (u64 page = page_start; page != page_end; ++page) {
            if (auto* lock = locks.find(base_page + page)) {
                lock->unlock();
            }
        }
    }

    struct PageTraits {
        using Entry = PageState;
        static constexpr size_t ADDRESS_SPACE_BITS = ADDRESS_BITS;
        static constexpr size_t L1_BITS = 16;
        static constexpr size_t PAGE_BITS = PM_PAGE_BITS;
        static constexpr bool NULL_CHECK = false;
    };
    Common::MultiLevelPageTable<PageTraits> cached_pages;
    struct MutexTraits {
#ifdef PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP
        using Entry = Common::AdaptiveMutex;
#else
        using Entry = std::mutex;
#endif
        static constexpr size_t ADDRESS_SPACE_BITS = ADDRESS_BITS;
        static constexpr size_t L1_BITS = 16;
        static constexpr size_t PAGE_BITS = PM_PAGE_BITS;
        static constexpr bool NULL_CHECK = false;
    };
    Common::MultiLevelPageTable<MutexTraits> locks;
};

#ifdef __linux__
struct UffdImpl : public PageManager::Impl {
private:
    std::jthread ufd_thread;
    int uffd;

public:
    UffdImpl(Vulkan::Rasterizer* rasterizer_) : Impl() {
        rasterizer = rasterizer_;
        uffd = syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK | UFFD_USER_MODE_ONLY);
        if (uffd == -1) {
            LOG_ERROR(Common_Memory,
                      "userfaultfd syscall failed: {}, falling back to signal implementation",
                      Common::GetLastErrorMsg());
            throw std::runtime_error("userfaultfd");
        }

        // Request uffdio features from kernel.
        uffdio_api api;
        api.api = UFFD_API;
        api.features = UFFD_FEATURE_THREAD_ID;
        const int ret = ioctl(uffd, UFFDIO_API, &api);
        if (ret != 0) {
            LOG_ERROR(Common_Memory,
                      "uffdio_api call failed: {}, falling back to signal implementation",
                      Common::GetLastErrorMsg());
            throw std::runtime_error("uffdio_api");
        }

        // Create uffd handler thread
        ufd_thread = std::jthread([&](std::stop_token token) { UffdHandler(token); });
    }

    ~UffdImpl() = default;

    void OnMap(VAddr address, size_t size) override {
        PageManager::Impl::OnMap(address, size);
        uffdio_register reg;
        reg.range.start = address;
        reg.range.len = size;
        reg.mode = UFFDIO_REGISTER_MODE_WP;
        const int ret = ioctl(uffd, UFFDIO_REGISTER, &reg);
        ASSERT_MSG(ret != -1, "Uffdio register failed with error: {}", Common::GetLastErrorMsg());
    }

    void OnUnmap(VAddr address, size_t size) override {
        uffdio_range range;
        range.start = address;
        range.len = size;
        const int ret = ioctl(uffd, UFFDIO_UNREGISTER, &range);
        ASSERT_MSG(ret != -1, "Uffdio unregister failed with error: {}", Common::GetLastErrorMsg());
    }

    void Protect(VAddr address, size_t size, Core::MemoryPermission perms) override {
        bool allow_write = True(perms & Core::MemoryPermission::Write);
        uffdio_writeprotect wp;
        wp.range.start = address;
        wp.range.len = size;
        wp.mode = allow_write ? UFFDIO_WRITEPROTECT_MODE_DONTWAKE : UFFDIO_WRITEPROTECT_MODE_WP;
        const int ret = ioctl(uffd, UFFDIO_WRITEPROTECT, &wp);
        ASSERT_MSG(ret != -1, "Uffdio writeprotect failed with error: {}",
                   Common::GetLastErrorMsg());
    }

    void UffdHandler(std::stop_token token) {
        Common::SetCurrentThreadName("shadPS4:Uffd");

        auto regions = Core::Memory::Instance()->GetAddressSpace().GetUsableRegions();
        for (auto& region : regions) {
            OnMap(region.lower(), region.upper());
        }
        LOG_INFO(Common_Memory, "registered reserved memory with userfaultfd");

        while (!token.stop_requested()) {
            pollfd pollfd;
            pollfd.fd = uffd;
            pollfd.events = POLLIN;

            // Block until the descriptor is ready for data reads.
            const int pollres = poll(&pollfd, 1, -1);
            switch (pollres) {
            case -1:
                perror("Poll userfaultfd");
                continue;
                break;
            case 0:
                continue;
            case 1:
                break;
            default:
                UNREACHABLE_MSG("Unexpected number of descriptors {} out of poll", pollres);
            }

            // We don't want an error condition to have occured.
            ASSERT_MSG(!(pollfd.revents & POLLERR), "POLLERR on userfaultfd");

            // We waited until there is data to read, we don't care about anything else.
            if (!(pollfd.revents & POLLIN)) {
                continue;
            }

            // Read message from kernel.
            uffd_msg msg;
            const int readret = read(uffd, &msg, sizeof(msg));
            if (readret == -1) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    continue;
                }
                LOG_ERROR(Common_Memory, "Unexpected result of uffd read: {}",
                          Common::GetLastErrorMsg());
                break;
            }
            ASSERT_MSG(readret == sizeof(msg), "Unexpected short read, exiting");
            ASSERT(msg.arg.pagefault.flags & UFFD_PAGEFAULT_FLAG_WP);

            // Notify rasterizer about the fault.
            const VAddr addr = msg.arg.pagefault.address;
            const auto ptid = msg.arg.pagefault.feat.ptid;
            rasterizer->InvalidateMemory(addr, 1, rasterizer->IsGpuSideThreadId(ptid));

            // Some calls to InvalidateMemory never reach the UFFDIO_WRITEPROTECT ioctl in
            // ::Protect, therefore we use MODE_DONTWAKE and wake the thread with UFFDIO_WAKE here
            uffdio_range wake;
            wake.start = msg.arg.pagefault.address;
            wake.len = PageManager::PM_PAGE_SIZE;
            const int ret = ioctl(uffd, UFFDIO_WAKE, &wake);
            ASSERT_MSG(ret != -1, "Waking thread {} failed with: {}", ptid,
                       Common::GetLastErrorMsg());
        }
    }
};
#endif // __linux__

struct SignalImpl : public PageManager::Impl {
    /// sotc: for the fault handlers, which are static.
    inline static SignalImpl* self = nullptr;

    SignalImpl(Vulkan::Rasterizer* rasterizer_) : Impl() {
        rasterizer = rasterizer_;
        self = this;

        // Splitting a mapped placeholder on Windows recreates the neighbouring views with their
        // default protection, silently dropping the write/read tracking of those pages.
        // sotc port: the C runtime re-applies protections itself when it splits views.
        g_reapply_protection = [this](VAddr address, u64 size) {
            ReapplyProtection(address, size);
        };
        g_stack_gpu_modified = [](VAddr address, u64 size) {
            return rasterizer->IsStackGpuModified(address, size);
        };
        g_stack_drop_gpu = [](VAddr address, u64 size,
                              const std::function<StackMarks::Copies()>& leave) {
            rasterizer->DropStackGpuModified(address, size, leave);
        };
        g_page_read_watched = [this](VAddr address) { return PageReadWatched(address); };
        g_restore_page = [this](VAddr address) { return RestorePage(address); };

        // Should be called first.
        constexpr auto priority = std::numeric_limits<u32>::min();
        Core::Signals::Instance()->RegisterAccessViolationHandler(GuestFaultSignalHandler,
                                                                  priority);
        Shader::SetSrtCleanLoad(&SrtWalkerCleanLoad);
    }

    void Protect(VAddr address, size_t size, Core::MemoryPermission perms) override {
        RENDERER_TRACE;
        auto* memory = Core::Memory::Instance();
        auto& impl = memory->GetAddressSpace();
        // sotc: write-only means pages both CPU- and GPU-modified (the asserting opt4 crash, ~1 in
        // 12 Shrine runs). Protect them fully instead: an access faults, the fault reads the GPU
        // data back, and the state settles. The first occurrences log who asked.
        if (perms == Core::MemoryPermission::Write) [[unlikely]] {
            static std::atomic<u32> logged{0};
            if (logged.fetch_add(1, std::memory_order_relaxed) < 8) {
                void* frames[12]{};
                u32 count = 0;
#ifdef _WIN64
                count = CaptureStackBackTrace(1, 12, frames, nullptr);
#endif
                std::string where;
                for (u32 i = 0; i < count; ++i) {
                    where += fmt::format(" {:#x}", reinterpret_cast<u64>(frames[i]) -
                                                       ImageBaseAddress());
                }
                LOG_ERROR(Render, "Write-only protection of {:#x}+{:#x} (CPU- and GPU-modified "
                          "pages), protected fully; stack (image offsets):{}", address, size,
                          where);
            }
            perms = Core::MemoryPermission::None;
        }
        // sotc: the walker's clean-load bitmap follows the read protection: set before
        // protecting, cleared after unprotecting (a stale bit only costs a clean load).
        const bool read_protected = False(perms & Core::MemoryPermission::Read);
        if (read_protected) {
            Shader::SetSrtReadProtectedPages(address, size, true);
        }
        const auto clear_after = [&] {
            if (!read_protected) {
                Shader::SetSrtReadProtectedPages(address, size, false);
            }
        };
        if (perms != Core::MemoryPermission::ReadWrite) {
            // Keep guest stacks accessible, only protect the rest of the range. sotc: the
            // registry stays locked (shared) across the host protect, see StackLock.
            const auto window = boost::icl::interval<VAddr>::right_open(address, address + size);
            std::shared_lock lk{g_guest_stacks_mutex};
            const auto [first, last] = g_guest_stacks.equal_range(window);
            if (first == last) {
                // Common case, no stack in the range (and no interval set to allocate).
                if (StackGuardMode() == 0) {
                    lk.unlock();
                }
                impl.Protect(address, size, perms);
            } else {
                boost::icl::interval_set<VAddr> ranges;
                ranges += window;
                for (auto it = first; it != last; ++it) {
                    ranges -= it->first;
                }
                static std::atomic<u32> reported{0};
                if (reported++ < 8) {
                    LOG_ERROR(Render, "Not protecting guest stack pages in {:#x}+{:#x}", address,
                              size);
                }
                if (StackGuardMode() == 0) {
                    lk.unlock();
                }
                for (const auto& range : ranges) {
                    impl.Protect(range.lower(), range.upper() - range.lower(), perms);
                }
            }
            if (lk.owns_lock()) {
                lk.unlock();
            }
            clear_after();
            return;
        }
        impl.Protect(address, size, perms);
        clear_after();
    }

    // sotc: SOTC_RB_STATS=1 prints, every 10 s, the read faults that cost a readback, grouped by
    // reader (guest or GPU thread), faulting instruction and 64 KiB region.
    // SOTC_RB_STATS=w: the write faults instead.
    static void NoteReadFault(void* context, VAddr addr, bool is_gpu_thread, bool write = false) {
        static const char* const mode = std::getenv("SOTC_RB_STATS");
        if (!mode || (mode[0] == 'w') != write) {
            return;
        }
        static std::mutex stats_mutex;
        static std::map<std::tuple<bool, u64, VAddr>, u64> counts;
        static auto last = std::chrono::steady_clock::now();
#ifdef _WIN32
        const u64 rip = static_cast<EXCEPTION_POINTERS*>(context)->ContextRecord->Rip;
#elif defined(__linux__)
        const u64 rip = static_cast<u64>(static_cast<ucontext_t*>(context)->uc_mcontext.gregs[REG_RIP]);
#else
        const u64 rip = 0;
#endif
        std::scoped_lock lk{stats_mutex};
        ++counts[{is_gpu_thread, rip, addr & ~VAddr{0xFFFF}}];
        const auto now = std::chrono::steady_clock::now();
        if (now - last < std::chrono::seconds(10)) {
            return;
        }
        last = now;
        std::vector<std::pair<u64, std::tuple<bool, u64, VAddr>>> sorted;
        u64 total = 0;
        for (const auto& [key, count] : counts) {
            sorted.emplace_back(count, key);
            total += count;
        }
        std::sort(sorted.rbegin(), sorted.rend());
        std::fprintf(stderr, "SOTC readback faults in 10 s: %llu\n", static_cast<unsigned long long>(total));
        for (size_t i = 0; i < sorted.size() && i < 12; ++i) {
            const auto& [count, key] = sorted[i];
            char where[512] = "?";
#ifdef _WIN32
            HMODULE module = nullptr;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCSTR>(std::get<1>(key)), &module)) {
                char path[MAX_PATH];
                GetModuleFileNameA(module, path, MAX_PATH);
                const char* name = std::strrchr(path, '\\');
                std::snprintf(where, sizeof(where), "%s+%#llx", name ? name + 1 : path,
                              static_cast<unsigned long long>(std::get<1>(key) -
                                                              reinterpret_cast<u64>(module)));
            } else {
                MEMORY_BASIC_INFORMATION info{};
                VirtualQuery(reinterpret_cast<void*>(std::get<1>(key)), &info, sizeof(info));
                std::snprintf(where, sizeof(where), "alloc %p+%#llx", info.AllocationBase,
                              static_cast<unsigned long long>(
                                  std::get<1>(key) - reinterpret_cast<u64>(info.AllocationBase)));
            }
#endif
            std::fprintf(stderr, "  %6llu %s rip=%#llx (%s) region=%#llx\n",
                         static_cast<unsigned long long>(count), std::get<0>(key) ? "gpu  " : "guest",
                         static_cast<unsigned long long>(std::get<1>(key)), where,
                         static_cast<unsigned long long>(std::get<2>(key)));
        }
        counts.clear();
    }

    // sotc: after a write fault is handled the trackers consider the page writable. The same
    // thread faulting on the same instruction and page again right away (no other fault in
    // between) means the OS protection disagrees with them: something protected the page without
    // the trackers, and the handler would "resolve" the fault forever without changing anything
    // (seen on cold starts: ~18 rounds, then the process died silently). Make the page writable,
    // which is what the trackers already believe, and log it.
    static void RepairStuckWriteFault(void* context, VAddr addr) {
        // SOTC_DESYNC_REPAIR: 0 off, 1 repair, unset/2 count only. With the repeat-fault grace
        // the storms this was meant for are gone, and its buffer-bit guard cannot see texture
        // watchers or a racing GPU sync (it could unprotect a page they just protected), so by
        // default it only counts and logs.
        static const int mode = [] {
            const char* v = std::getenv("SOTC_DESYNC_REPAIR");
            return v ? std::atoi(v) : 2;
        }();
        if (mode == 0) {
            return;
        }
        static thread_local u64 last_rip = 0;
        static thread_local VAddr last_page = 0;
        static thread_local u32 repeats = 0;
        const u64 rip = reinterpret_cast<u64>(Common::GetRip(context));
        const VAddr page = Common::AlignDown(addr, VAddr{4096});
        if (rip != last_rip || page != last_page) {
            last_rip = rip;
            last_page = page;
            repeats = 0;
            return;
        }
        if (++repeats < 2) {
            return;
        }
        repeats = 0;
        // Only a real desync is repaired: the buffer tracker wants the page writable (CPU-modified)
        // and the host still refuses writes. A tracker that wants it protected means the GPU
        // thread re-protected it after uploading (legitimate ping-pong): leave it alone, or CPU
        // writes would be missed and the GPU would keep stale data.
        if (!rasterizer->GetBufferCache().IsRegionCpuModified(page, 4096)) {
            SotcStats::desync_legit.fetch_add(1, std::memory_order_relaxed);
            static std::atomic<u32> logged_legit{0};
            if (logged_legit.fetch_add(1, std::memory_order_relaxed) < 24) {
                char state[160];
                runtime_memory_describe(page, state, sizeof(state));
                LOG_WARNING(Render, "Repeated write fault at {:#x} (rip {:#x}), tracker wants it "
                            "protected; {}", addr, rip, state);
            }
            return;
        }
#ifdef _WIN32
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<void*>(page), &mbi, sizeof(mbi)) &&
            (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY |
                            PAGE_EXECUTE_WRITECOPY)) != 0) {
            return;
        }
#endif
        SotcStats::desync_repairs.fetch_add(1, std::memory_order_relaxed);
        if (mode != 1) {
            return;
        }
        Core::Memory::Instance()->GetAddressSpace().Protect(page, 4096,
                                                            Core::MemoryPermission::ReadWrite);
        static std::atomic<u32> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 16) {
            char state[160];
            runtime_memory_describe(page, state, sizeof(state));
            LOG_WARNING(Render, "Page tracking desync: write fault at {:#x} (rip {:#x}) kept "
                        "recurring, page made writable; now {}", addr, rip, state);
        }
    }

    static bool GuestFaultSignalHandler(void* context, void* fault_address) {
        // sotc: a fault of the command processor while the draw thread binds the draws
        // (Liverpool::IsBackThreaded) is handled on the draw thread, after what is queued: that
        // work may produce the bytes this read wants, and a readback records commands, which only
        // the draw thread may do.
        // sotc: a walker load through a null SRT pointer (address below 64 KiB, never mapped) is
        // left to SrtWalkerSignalHandler (reads zero) without waiting for the draw thread: a
        // pointer that stays null faults on every draw since the walker is no longer patched.
        if (reinterpret_cast<VAddr>(fault_address) < 0x10000 && !Common::IsWriteError(context) &&
            Shader::IsSrtWalkerCode(Common::GetRip(context))) {
            return false;
        }
        if (rasterizer->RunsGpuWorkElsewhere()) {
            bool handled = false;
            rasterizer->RunOnDrawThread(
                [&] { handled = HandleGuestFault(context, fault_address, true); });
            return handled;
        }
        return HandleGuestFault(context, fault_address, rasterizer->IsGpuSideThread());
    }

    /// sotc: a read fault on a page the watchers do not read-protect: the host protection is out
    /// of step with them, and no readback will ever change it, because only a change of the
    /// watchers touches the page. The load faulted forever while the game waited for it: a freeze
    /// about once in 30 rides, the page PAGE_NOACCESS with no GPU bit (ride benchmark, 5 Nov; a job
    /// worker at eboot 0xf9c40, the draw thread in the replicate HLE). Applies what the watchers
    /// say. SOTC_STALE_READ_REPAIR=0: off. Returns true when the load can be retried.
    static bool RepairOutOfStepRead(VAddr addr) {
#ifdef _WIN32
        static const bool enabled = [] {
            const char* v = std::getenv("SOTC_STALE_READ_REPAIR");
            return !v || v[0] != '0';
        }();
        // Any read fault of the process comes here, also at addresses past the guest's: the table
        // only spans ADDRESS_BITS.
        if (!enabled || !self || (addr >> Impl::ADDRESS_BITS) != 0) {
            return false;
        }
        const u64 page = addr >> PageManager::PM_PAGE_BITS;
        PageState* state = self->cached_pages.find(page);
        if (!state || state->num_read_watchers != 0) {
            return false; // the usual case: a readback follows
        }
        const VAddr page_addr = page << PageManager::PM_PAGE_BITS;
        const auto refuses_reads = [&] {
            MEMORY_BASIC_INFORMATION mbi{};
            return VirtualQuery(reinterpret_cast<void*>(page_addr), &mbi, sizeof(mbi)) &&
                   mbi.State == MEM_COMMIT && mbi.Protect == PAGE_NOACCESS;
        };
        if (!refuses_reads()) {
            return false;
        }
        {
            std::scoped_lock lock{self->locks[page]};
            if (state->num_read_watchers != 0) {
                return false; // a GPU write protected it just now
            }
            self->Protect(page_addr, PageManager::PM_PAGE_SIZE, state->Perms());
        }
        if (refuses_reads()) {
            return false; // the guest's own protection, not the watchers'
        }
        SotcStats::read_fault_out_of_step.fetch_add(1, std::memory_order_relaxed);
        static std::atomic<u32> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 32) {
            std::fprintf(stderr, "SOTC read protection out of step at %#llx, lifted\n",
                         static_cast<unsigned long long>(addr));
        }
        return true;
#else
        return false;
#endif
    }

    static bool HandleGuestFault(void* context, void* fault_address, bool is_gpu_thread) {
        const auto addr = reinterpret_cast<VAddr>(fault_address);
        const auto size = std::min<u64>(8, PageManager::GetNextPageAddr(addr) - addr);
        if (!Common::IsWriteError(context) && RepairOutOfStepRead(addr)) {
            return true;
        }
        if (!Common::IsWriteError(context) && !is_gpu_thread && TryCleanGuestLoad(context)) {
            return true;
        }
        if (!Common::IsWriteError(context) && is_gpu_thread && TryCleanWalkerLoad(context)) {
            if (SotcStats::kCmdStats) { // sotc: read only by the SOTC_CMD_STATS printer
                SotcStats::fault_walker.fetch_add(1, std::memory_order_relaxed);
            }
            return true;
        }
        if (Common::IsWriteError(context)) {
            // sotc: read only by the SOTC_CMD_STATS printer; every guest thread faults here, and
            // the counter shared a cache line with command-processor counters.
            if (SotcStats::kCmdStats) {
                SotcStats::fault_writes.fetch_add(1, std::memory_order_relaxed);
            }
            NoteReadFault(context, addr, is_gpu_thread, true);
            SotcStats::fault_rip = reinterpret_cast<u64>(Common::GetRip(context));
            const bool handled = is_gpu_thread
                                     ? rasterizer->InvalidateMemory(addr, size, true)
                                     : rasterizer->InvalidateMemoryOnGuestFault(addr, size);
            if (!handled) {
                return false;
            }
            rasterizer->MarkWriteAhead(addr);
            RepairStuckWriteFault(context, addr);
            return true;
        } else {
            if (is_gpu_thread && SotcStats::kCmdStats) { // sotc: SOTC_CMD_STATS printer only
                SotcStats::fault_gpu_reads.fetch_add(1, std::memory_order_relaxed);
            }
            NoteReadFault(context, addr, is_gpu_thread);
            SotcStats::fault_rip = reinterpret_cast<u64>(Common::GetRip(context));
            return rasterizer->ReadMemory(addr, size, is_gpu_thread);
        }
        return false;
    }

#ifdef _WIN32
    static DWORD64* ContextRegister(CONTEXT* ctx, ZydisRegister reg) {
        switch (ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, reg)) {
        case ZYDIS_REGISTER_RAX: return &ctx->Rax;
        case ZYDIS_REGISTER_RCX: return &ctx->Rcx;
        case ZYDIS_REGISTER_RDX: return &ctx->Rdx;
        case ZYDIS_REGISTER_RBX: return &ctx->Rbx;
        case ZYDIS_REGISTER_RSI: return &ctx->Rsi;
        case ZYDIS_REGISTER_RDI: return &ctx->Rdi;
        case ZYDIS_REGISTER_R8: return &ctx->R8;
        case ZYDIS_REGISTER_R9: return &ctx->R9;
        case ZYDIS_REGISTER_R10: return &ctx->R10;
        case ZYDIS_REGISTER_R11: return &ctx->R11;
        case ZYDIS_REGISTER_R12: return &ctx->R12;
        case ZYDIS_REGISTER_R13: return &ctx->R13;
        case ZYDIS_REGISTER_R14: return &ctx->R14;
        case ZYDIS_REGISTER_R15: return &ctx->R15;
        default: return nullptr;
        }
    }
#elif defined(__linux__)
    static u64* ContextRegister(ucontext_t* ctx, ZydisRegister reg) {
        auto* g = reinterpret_cast<u64*>(ctx->uc_mcontext.gregs);
        switch (ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, reg)) {
        case ZYDIS_REGISTER_RAX: return &g[REG_RAX];
        case ZYDIS_REGISTER_RCX: return &g[REG_RCX];
        case ZYDIS_REGISTER_RDX: return &g[REG_RDX];
        case ZYDIS_REGISTER_RBX: return &g[REG_RBX];
        case ZYDIS_REGISTER_RSI: return &g[REG_RSI];
        case ZYDIS_REGISTER_RDI: return &g[REG_RDI];
        case ZYDIS_REGISTER_R8: return &g[REG_R8];
        case ZYDIS_REGISTER_R9: return &g[REG_R9];
        case ZYDIS_REGISTER_R10: return &g[REG_R10];
        case ZYDIS_REGISTER_R11: return &g[REG_R11];
        case ZYDIS_REGISTER_R12: return &g[REG_R12];
        case ZYDIS_REGISTER_R13: return &g[REG_R13];
        case ZYDIS_REGISTER_R14: return &g[REG_R14];
        case ZYDIS_REGISTER_R15: return &g[REG_R15];
        default: return nullptr;
        }
    }
#endif

    /// Clean-load callback of the generated walkers (GPU command processor thread).
    static bool SrtWalkerCleanLoad(u64 address, u32 size, u64* out) {
        // No GPU mapping check: without one the page is not protected and the backing holds
        // what a plain load would read.
        if (!rasterizer->IsGpuSideThread()) {
            return false;
        }
        *out = 0;
        if (!rasterizer->ReadCleanMemory(address, out, size)) {
            return false;
        }
        return true;
    }

    /// SRT walkers read user data tables that often share a page with bytes the GPU wrote. The
    /// page is read-protected for those bytes, but the backing already holds every byte the GPU
    /// did not write: complete such a load from the backing instead of a full GPU readback. The
    /// page stays protected, so reads of the GPU-written bytes still fault and read back.
    /// Idea from srt_walker_clean_reads of Pink-shadPS4 (luizgustavs). SOTC_CLEAN_READS=0 = off.
    /// sotc: SOTC_CLEAN_GUEST_READS=1: the same for plain loads of the game's own threads (mov of
    /// 4 or 8 bytes). At area changes (forest entrance, 3 Nov) the game's allocators scan their
    /// free-block bitmaps (eboot 0x1a6d60, 0x1a8b38) in 64 KiB pages where compute shaders wrote
    /// a few hundred bytes elsewhere: each scan waited for the GPU to finish the frame (6.6 of
    /// 10.6 s of readback waits). Bytes the GPU wrote, or whose readback is in flight (they stay
    /// GPU-modified until applied), still fault and read back.
    /// sotc: SOTC_STALE_READS (eboot offsets, e.g. 0x1a6d60,0x1a6d3a; none by default): these
    /// loads also read GPU-written bytes without waiting for the GPU. Tested on 3 Nov with the
    /// visibility bitmap scans: the whole scene flickered (the game needs this frame's bits), so
    /// it stays off; kept for experiments. The bitmap they scan (0x1a6d20: find
    /// the set bits) is rewritten by compute shaders every frame, so each scan waited for the GPU
    /// to finish the frame (84% of the readback waits at the forest entrance). The value is the
    /// one of the last readback of its 64 KiB window, at most SOTC_STALE_MS (default 100) old:
    /// past that, the load reads back as before.
    static bool StaleSite(u64 rip) {
        static const std::vector<u64> sites = [] {
            std::vector<u64> out;
            const char* v = std::getenv("SOTC_STALE_READS");
            std::string list = v ? v : "";
            size_t pos = 0;
            while (pos < list.size()) {
                const size_t comma = list.find(',', pos);
                const std::string item =
                    list.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                if (const u64 offset = std::strtoull(item.c_str(), nullptr, 0)) {
                    out.push_back(offset);
                }
                if (comma == std::string::npos) {
                    break;
                }
                pos = comma + 1;
            }
            return out;
        }();
        const u64 image = guest_image.load(std::memory_order_relaxed);
        return image && rip >= image &&
               std::find(sites.begin(), sites.end(), rip - image) != sites.end();
    }

    /// The last time a stale site's 64 KiB window was read back (any thread).
    static bool StaleFresh(VAddr address) {
        static const u64 max_ns = [] {
            const char* v = std::getenv("SOTC_STALE_MS");
            return (v ? std::strtoull(v, nullptr, 10) : 100ull) * 1'000'000ull;
        }();
        static std::mutex mutex;
        static std::unordered_map<VAddr, u64> refreshed;
        const VAddr window = address >> 16;
        const u64 now = SotcStats::NowNs();
        std::scoped_lock lock{mutex};
        auto [it, added] = refreshed.try_emplace(window, now);
        if (added || now - it->second > max_ns) {
            it->second = now; // this load reads back: the next ones use its value
            return false;
        }
        return true;
    }

    static bool TryCleanGuestLoad(void* context) {
#ifdef _WIN32
        static const bool enabled = [] {
            const char* v = std::getenv("SOTC_CLEAN_GUEST_READS");
            return v && v[0] == '1';
        }();
        if (!enabled) {
            return false;
        }
        const void* rip = Common::GetRip(context);
        ZydisDecodedInstruction instruction;
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
        const auto status = Common::Decoder::Instance()->decodeInstruction(
            instruction, operands, const_cast<void*>(rip), 15);
        const bool movzx = instruction.mnemonic == ZYDIS_MNEMONIC_MOVZX;
        if (!ZYAN_SUCCESS(status) || (instruction.mnemonic != ZYDIS_MNEMONIC_MOV && !movzx) ||
            operands[0].type != ZYDIS_OPERAND_TYPE_REGISTER ||
            operands[1].type != ZYDIS_OPERAND_TYPE_MEMORY) {
            return false;
        }
        auto* ctx = static_cast<EXCEPTION_POINTERS*>(context)->ContextRecord;
        const auto& mem = operands[1].mem;
        const u32 dst_size = operands[0].size / 8;
        const u32 size = movzx ? operands[1].size / 8 : dst_size;
        DWORD64* dst = ContextRegister(ctx, operands[0].reg.value);
        const bool size_ok = movzx ? ((size == 1 || size == 2) && (dst_size == 4 || dst_size == 8))
                                   : (size == 4 || size == 8);
        if (!dst || !size_ok || mem.segment != ZYDIS_REGISTER_DS ||
            mem.base == ZYDIS_REGISTER_NONE || mem.base == ZYDIS_REGISTER_RIP) {
            return false;
        }
        const DWORD64* base = ContextRegister(ctx, mem.base);
        if (!base) {
            return false;
        }
        VAddr address = *base + static_cast<u64>(mem.disp.value);
        if (mem.index != ZYDIS_REGISTER_NONE) {
            const DWORD64* index = ContextRegister(ctx, mem.index);
            if (!index) {
                return false;
            }
            address += *index * mem.scale;
        }
        bool stale = false;
        if (rasterizer->GetBufferCache().IsRangeGpuWrittenLocked(address, size)) {
            if (!StaleSite(reinterpret_cast<u64>(rip))) {
                return false;
            }
            if (!StaleFresh(address)) {
                SotcStats::stale_refreshes.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            stale = true;
        }
        u64 value = 0;
        if (!Core::Memory::Instance()->TryCopySparseMemory(address, reinterpret_cast<u8*>(&value),
                                                           size)) {
            return false;
        }
        // A 32-bit destination zero-extends into the full register, as the mov would.
        *dst = value;
        ctx->Rip += instruction.length;
        (stale ? SotcStats::stale_guest_reads : SotcStats::clean_guest_reads)
            .fetch_add(1, std::memory_order_relaxed);
        return true;
#else
        return false;
#endif
    }

    static bool TryCleanWalkerLoad(void* context) {
#if defined(_WIN32) || defined(__linux__)
        static const bool enabled = [] {
            const char* v = std::getenv("SOTC_CLEAN_READS");
            return v ? std::atoi(v) != 0 : true;
        }();
        const void* rip = Common::GetRip(context);
        if (!enabled || !Shader::IsSrtWalkerCode(rip)) {
            return false;
        }
        ZydisDecodedInstruction instruction;
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
        const auto status = Common::Decoder::Instance()->decodeInstruction(
            instruction, operands, const_cast<void*>(rip), 15);
        if (!ZYAN_SUCCESS(status) || instruction.mnemonic != ZYDIS_MNEMONIC_MOV ||
            operands[0].type != ZYDIS_OPERAND_TYPE_REGISTER ||
            operands[1].type != ZYDIS_OPERAND_TYPE_MEMORY) {
            return false;
        }
#ifdef _WIN32
        auto* ctx = static_cast<EXCEPTION_POINTERS*>(context)->ContextRecord;
        using RegisterValue = DWORD64;
#else
        auto* ctx = static_cast<ucontext_t*>(context);
        using RegisterValue = u64;
#endif
        const auto& mem = operands[1].mem;
        const u32 size = operands[0].size / 8;
        RegisterValue* dst = ContextRegister(ctx, operands[0].reg.value);
        if (!dst || (size != 4 && size != 8) || mem.segment != ZYDIS_REGISTER_DS ||
            mem.base == ZYDIS_REGISTER_NONE) {
            return false;
        }
        const RegisterValue* base = ContextRegister(ctx, mem.base);
        if (!base) {
            return false;
        }
        VAddr address = *base + static_cast<u64>(mem.disp.value);
        if (mem.index != ZYDIS_REGISTER_NONE) {
            const RegisterValue* index = ContextRegister(ctx, mem.index);
            if (!index) {
                return false;
            }
            address += *index * mem.scale;
        }
        if (!rasterizer->IsMapped(address, size) || rasterizer->IsRangeGpuWritten(address, size)) {
            return false;
        }
        u64 value = 0;
        if (!Core::Memory::Instance()->TryCopySparseMemory(address, reinterpret_cast<u8*>(&value),
                                                           size)) {
            return false;
        }
        // A 32-bit destination zero-extends into the full register, as the mov would.
        *dst = value;
#ifdef _WIN32
        ctx->Rip += instruction.length;
#else
        ctx->uc_mcontext.gregs[REG_RIP] += instruction.length;
#endif
        // Later walker loads in this page try the clean path before faulting.
        Shader::MarkSrtCleanPages(address, size);
        return true;
#else
        return false;
#endif
    }
};

PageManager::PageManager(Vulkan::Rasterizer* rasterizer_) {
#ifdef __linux__
    if (EmulatorSettings.IsUserfaultfdTracking()) {
        try {
            impl = std::make_unique<UffdImpl>(rasterizer_);
            LOG_INFO(Config, "Memory tracking method: userfaultfd");
            return;
        } catch (const std::runtime_error& e) {
            // if uffd is unsupported, falls back to SignalImpl
        }
    }
    LOG_INFO(Config, "Memory tracking method: signals");
#endif
    impl = std::make_unique<SignalImpl>(rasterizer_);
}

PageManager::~PageManager() = default;

/// sotc: does the tracker want this page read-protected? 1 when it does not know.
extern "C" int bbgpu_page_read_watched(uintptr_t address) {
    if (!SignalImpl::self || (address >> SignalImpl::ADDRESS_BITS) != 0) {
        return 1;
    }
    const auto* state = SignalImpl::self->cached_pages.find(address >> 12);
    return !state || state->num_read_watchers != 0;
}

void PageManager::OnGpuMap(VAddr address, size_t size) {
    impl->OnMap(address, size);
}

void PageManager::OnGpuUnmap(VAddr address, size_t size) {
    impl->OnUnmap(address, size);
}

void PageManager::UpdatePageWatchers(VAddr addr, u64 size, PageOp write_op) const {
    impl->UpdatePageWatchers(addr, size, write_op);
}

void PageManager::UpdatePageWatchersForRegion(VAddr base_addr, const Bounds& bounds,
                                              const RegionBits& write_mask,
                                              const RegionBits& read_mask, PageOp write_op,
                                              PageOp read_op) const {
    impl->UpdatePageWatchersForRegion(base_addr, bounds, write_mask, read_mask, write_op, read_op);
}

} // namespace VideoCore

extern "C" int bbgpu_page_read_tracked(uintptr_t address) {
    return VideoCore::g_page_read_watched && VideoCore::g_page_read_watched(address) ? 1 : 0;
}

extern "C" int bbgpu_page_restore(uintptr_t address) {
    return VideoCore::g_restore_page && VideoCore::g_restore_page(address) ? 1 : 0;
}
