// SPDX-License-Identifier: GPL-2.0-or-later
// The page tracker's table (watcher counts), reserved by several threads at once as the game's map
// notifications do: every block is created once, and no two blocks share their storage.
#include <atomic>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>
#include "common/multi_level_page_table.h"

struct Traits {
    using Entry = std::atomic<unsigned>;
    static constexpr size_t ADDRESS_SPACE_BITS = 40;
    static constexpr size_t L1_BITS = 16;
    static constexpr size_t PAGE_BITS = 12;
    static constexpr bool NULL_CHECK = false;
};

int main() {
    constexpr unsigned Threads = 8, Rounds = 300, Blocks = 24;
    constexpr size_t PagesPerBlock = 4096;
    for (unsigned round = 0; round < Rounds; ++round) {
        // A small pool chunk: the pool grows during the round as well.
        auto table = std::make_unique<Common::MultiLevelPageTable<Traits>>(4);
        if (table->find(0)) {
            std::puts("FAIL: a block exists before it is reserved");
            return 1;
        }
        std::atomic<unsigned> ready{0};
        std::vector<std::thread> threads;
        for (unsigned t = 0; t < Threads; ++t) {
            threads.emplace_back([&] {
                ++ready;
                while (ready.load() != Threads) {
                }
                for (size_t b = 0; b < Blocks; ++b) {
                    const size_t page = b * PagesPerBlock;
                    table->reserve(page, page + PagesPerBlock - 1);
                    ++*table->find(page + 7);
                }
            });
        }
        for (auto& thread : threads) {
            thread.join();
        }
        for (size_t b = 0; b < Blocks; ++b) {
            const unsigned count = table->find(b * PagesPerBlock + 7)->load();
            if (count != Threads) {
                std::printf("FAIL: round %u, block %zu counts %u of %u\n", round, b, count, Threads);
                return 1;
            }
        }
    }
    std::puts("PASS");
}
