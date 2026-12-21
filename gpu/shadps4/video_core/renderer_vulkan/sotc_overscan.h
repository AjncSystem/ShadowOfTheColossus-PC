// SPDX-License-Identifier: GPL-2.0-or-later
// sotc (#480, #533): FSR 3 overscan. SOTC_FG_OVERSCAN=<k> (1 < k <= 1.5), with the game rendering
// and FSR 1 putting out k times the window's size and the view opened by k (sotc_modes.py): FSR 3
// frame generation works on the whole frame, the presenter shows the centre 1/k (the window's own
// view, unchanged), and the UI is drawn again at the window's size (Rasterizer::BeginUiShadow) and
// put over the centre, so it keeps its size and place. Without DLSS super resolution.

#pragma once

#include <algorithm>
#include <cstdlib>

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
    return K() > 1.0 && !Dlssg::SuperResolution();
}

/// The window's size for a frame of width x height.
inline unsigned Inner(unsigned size) {
    return static_cast<unsigned>(static_cast<double>(size) / K() + 0.5);
}

} // namespace Vulkan::Overscan
