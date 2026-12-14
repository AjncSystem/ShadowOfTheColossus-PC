// SPDX-License-Identifier: GPL-2.0-or-later
// sotc: input latency marks (SOTC_LATENCY_LOG=1): the time from the game's last controller read
// (runtime_pad.c -> bbgpu_note_input) to the present call of the frame made after it, and how
// many presentation frames were ahead of the screen (presenter queue and GPU). Printed every 300 game frames.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include "video_core/sotc_stats.h"

namespace SotcLatency {

inline bool Enabled() {
    static const bool on = [] {
        const char* v = std::getenv("SOTC_LATENCY_LOG");
        return v && v[0] == '1';
    }();
    return on;
}

inline double in_flight_sum = 0.0;
inline unsigned in_flight_count = 0, in_flight_max = 0;

/// Presenter thread or command processor (GetRenderFrame): frames on the GPU, this one counted.
inline void NoteInFlight(unsigned n) {
    if (!Enabled()) {
        return;
    }
    in_flight_sum += n;
    ++in_flight_count;
    in_flight_max = std::max(in_flight_max, n);
}

/// Presenter thread, after the game frame's present call.
inline void NotePresent(uint64_t input_ns) {
    static double sum = 0.0, worst = 0.0;
    static unsigned count = 0;
    if (!Enabled() || !input_ns) {
        return;
    }
    const double ms = (static_cast<double>(SotcStats::NowNs()) - static_cast<double>(input_ns)) / 1e6;
    if (ms < 0.0 || ms > 1000.0) {
        return;
    }
    sum += ms;
    worst = std::max(worst, ms);
    if (++count >= 300) {
        std::fprintf(stderr,
                     "SOTC LATENCY input->present: average %.1f ms, worst %.1f ms; frames ahead "
                     "GPU average %.2f, most %u\n",
                     sum / count, worst, in_flight_count ? in_flight_sum / in_flight_count : 0.0,
                     in_flight_max);
        sum = worst = 0.0;
        count = 0;
        in_flight_sum = 0.0;
        in_flight_count = in_flight_max = 0;
    }
}

} // namespace SotcLatency
