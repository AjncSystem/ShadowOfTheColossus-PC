// SPDX-License-Identifier: GPL-2.0-or-later
// The checks and the report of SOTC_INDIRECT_ARGS (video_core/sotc_indirect_args.h); no GPU.
#include <cassert>
#include <cstdlib>
#include <vector>
#include "video_core/sotc_gpu_markers.h"

namespace Args = SotcIndirectArgs;

int main() {
#ifdef _WIN32
    _putenv_s("SOTC_INDIRECT_ARGS", "1");
#else
    setenv("SOTC_INDIRECT_ARGS", "1", 1);
#endif
    assert(Args::On());
    assert(Args::ParseSkip(nullptr) == 0 && Args::ParseSkip("1") == 0);
    assert(Args::ParseSkip("gpu") == Args::SkipGpu && Args::ParseSkip("empty") == Args::SkipEmpty);
    assert(Args::ParseSkip("all") == (Args::SkipGpu | Args::SkipEmpty));

    std::vector<uint32_t> memory(Args::SlotCount * Args::SlotWords);
    Args::mapped = memory.data();

    // The newest write that covers the arguments wins.
    Args::writes.Note(Args::WriterShader, 0x1000, 0x100, 0xaaaa, 1);
    Args::writes.Note(Args::WriterFill, 0x1010, 0x10, 0, 2);
    Args::writes.Note(Args::WriterShader, 0x2000, 0x100, 0xbbbb, 3);
    assert(Args::writes.Find(0x1010, 20).writer == Args::WriterFill);
    assert(Args::writes.Find(0x1040, 20).program == 0xaaaa);
    assert(Args::writes.Find(0x1100, 20).writer == Args::WriterNone);

    Args::Draw d{.indexed = true, .stride = 20, .max_count = 1, .bound_indices = 300,
                 .address = 0x1010, .arena_offset = 0x1010, .arena_size = 0x10000};
    uint32_t ok[Args::SlotWords] = {300, 1, 0};
    uint32_t past[Args::SlotWords] = {300, 1, 1};
    uint32_t huge[Args::SlotWords] = {0x7fffffff, 1, 0};
    uint32_t empty[Args::SlotWords] = {0, 0, 9999};
    assert(!Args::Suspicious(d, ok) && !Args::Suspicious(d, empty));
    assert(Args::Suspicious(d, past) && Args::Suspicious(d, huge));
    d.address = 0x1011;
    assert(Args::Suspicious(d, ok));
    d.address = 0x1010;

    const uint32_t a = Args::Claim(d);
    assert(memory[a * Args::SlotWords] == Args::Unwritten);
    Args::slots[a].seq = 10;
    memory[a * Args::SlotWords] = 300;
    memory[a * Args::SlotWords + 1] = 1;
    memory[a * Args::SlotWords + 2] = 0; // first index: the whole copy arrived
    const uint32_t b = Args::Claim(d);
    Args::slots[b].seq = 11; // the GPU never got to this copy
    for (uint32_t i = 0; i < Args::SlotCount - 2; ++i) {
        const uint32_t s = Args::Claim(d);
        memory[s * Args::SlotWords] = memory[s * Args::SlotWords + 1] = 1;
        memory[s * Args::SlotWords + 2] = 0;
    }
    Args::Dump(10, 12); // prints 11 as the first not finished, 10 as finished
    Args::Claim(d);     // a and b are checked when their slots are used again
    Args::Claim(d);
    assert(Args::totals.checked == 2 && Args::totals.not_copied == 1 && Args::totals.bad == 0);

    // The marker line tells an empty draw from one whose count only the GPU knows.
    SotcGpuMarkers::PrintEntry(
        "cpu", SotcGpuMarkers::Claim(1, 1, 2, 3, 4, 5, 0, 0, Args::PathCpu, 0x1010));
    SotcGpuMarkers::PrintEntry(
        "gpu", SotcGpuMarkers::Claim(1, 1, 2, 3, 4, 5, 0, 0, Args::PathGpu, 0x1010));
    return 0;
}
