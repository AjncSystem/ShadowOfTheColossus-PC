// SPDX-License-Identifier: GPL-2.0-or-later
// sotc (#480, #533): FSR 3 overscan. SOTC_FG_OVERSCAN=<k> (1 < k <= 1.5), with the game rendering
// and FSR 1 putting out k times the window's size and the view opened by k (sotc_modes.py): FSR 3
// frame generation works on the whole frame, the presenter shows the centre 1/k (the window's own
// view, unchanged), and the UI is drawn again at the window's size (Rasterizer::BeginUiShadow) and
// put over the centre, so it keeps its size and place.

#pragma once

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <utility>

#include "video_core/renderer_vulkan/vk_dlssg.h"
#include "video_core/renderer_vulkan/vk_framegen.h"

namespace Vulkan::Overscan {

inline double K() {
    static const double k = [] {
        const char* v = std::getenv("SOTC_FG_OVERSCAN");
        const double n = v ? std::strtod(v, nullptr) : 1.0;
        return n > 1.0 ? std::min(n, 1.5) : 1.0;
    }();
    return k;
}

inline bool Active() {
    // In every frame generation mode (F8 off, DLSS-G, FSR 3): the view is opened at the start, so
    // showing the whole frame in one of them looked like a zoom out against the others.
    // With DLSS super resolution or FSR 4 too: they put out k times the window (the launcher sets
    // the output and their render size from it), and the presenter shows the centre of that.
    return K() > 1.0;
}

/// The window's size: the output size (SOTC_OUTPUT_RES, k times the window) over k. Zero when
/// unknown. The UI layer is drawn again at this size, whatever the game renders at (DLSS super
/// resolution and FSR 4 render below the output).
inline bool Window(unsigned& width, unsigned& height) {
    static const std::pair<unsigned, unsigned> size = [] {
        unsigned w = 0, h = 0;
        const char* v = std::getenv("SOTC_OUTPUT_RES");
        if (v && std::sscanf(v, "%ux%u", &w, &h) == 2 && w && h) {
            return std::pair<unsigned, unsigned>{
                static_cast<unsigned>(static_cast<double>(w) / K() + 0.5),
                static_cast<unsigned>(static_cast<double>(h) / K() + 0.5)};
        }
        return std::pair<unsigned, unsigned>{0, 0};
    }();
    width = size.first;
    height = size.second;
    return width != 0;
}

/// The window's size for a frame of width x height.
inline unsigned Inner(unsigned size) {
    return static_cast<unsigned>(static_cast<double>(size) / K() + 0.5);
}

} // namespace Vulkan::Overscan
