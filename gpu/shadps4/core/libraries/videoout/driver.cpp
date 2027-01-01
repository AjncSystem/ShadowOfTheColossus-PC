// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <cstring>
#include <cmath>
#include <cwchar>
#include <mutex>
#include <atomic>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dwmapi.h>
#endif
#include "common/assert.h"
#include "common/debug.h"
#include "common/thread.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/videoout/driver.h"
#include "core/libraries/videoout/videoout_error.h"
#include "imgui/renderer/imgui_core.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/renderer_vulkan/vk_framegen.h"
#include "bbport_mem_report.h"
#include "bbport_overlay.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/sotc_gpu_times.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/sotc_fps_cap.h"
#include "video_core/sotc_crumbs.h"
#include "video_core/sotc_event.h"
#include "video_core/sotc_stats.h"
#include "video_core/sotc_ui_lang.h"

extern std::unique_ptr<Vulkan::Presenter> presenter;
extern std::unique_ptr<AmdGpu::Liverpool> liverpool;

// sotc: the game window (gpu/shim/window.cpp), for the monitor it is on.
extern std::atomic<void*> g_sotc_game_hwnd;

namespace Libraries::VideoOut {

// sotc (#549, #530): flips paced on the real display's refresh. The capped flips (30 FPS, and the
// launcher's 60 FPS limit) were counted on the emulated vblank grid, a timer at BB_VBLANK_HZ
// that knows nothing of the screen: on a 59.94 Hz one its 33.333 ms gain 0.034 ms per frame on
// the display's 33.367, so every ~16 s the release crossed a real vblank and, with a millisecond
// of jitter, frames were shown for 1 and 3 refreshes in turn (stutter with a flat frametime
// graph), and on 70.07 or 75.03 Hz the 2/3 pattern drifted as well.
// Here a watcher thread reads the exact refresh of the monitor the game window is on
// (QueryDisplayConfig: numerator / denominator, 60000/1001 = 59.94) every second, and the
// vblank phase from DWM when its clock is that monitor's. Each flip is aimed at a real vblank,
// refresh / fps refreshes after the previous one (a rate within 2% of a whole number is taken as
// that number; otherwise whole steps that alternate steadily, 2 and 3 for 30 FPS at 75 Hz), and
// released from SOTC_DISPLAY_PHASE_MS (default 0.5) after the vblank before it, so it never sits
// on a refresh boundary. A late frame goes out at once and the count goes on from there.
// SOTC_DISPLAY_PACING=0: the emulated grid as before. Windows only; elsewhere nothing changes.
namespace DisplayPacing {

struct Display {
    bool ok = false;
    double hz = 0.0;
    double period_ms = 0.0;
};
static std::atomic<u64> g_period_ps{0};    // the window's monitor, picoseconds; 0 = unknown
static std::atomic<double> g_anchor_ms{-1.0}; // a real vblank (steady clock, ms); < 0 = no phase

static double NowMs() {
    return std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

static bool Enabled() {
    static const bool on = [] {
        const char* v = std::getenv("SOTC_DISPLAY_PACING");
        return !v || v[0] != '0';
    }();
    return on;
}

#ifdef _WIN32
// The refresh of the monitor holding the game window, exactly, and its name.
static bool QueryMonitor(HWND hwnd, double& hz, std::wstring& name) {
    HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info)) {
        return false;
    }
    UINT32 num_paths = 0, num_modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &num_paths, &num_modes) != ERROR_SUCCESS) {
        return false;
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(num_paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(num_modes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &num_paths, paths.data(), &num_modes,
                           modes.data(), nullptr) != ERROR_SUCCESS) {
        return false;
    }
    for (UINT32 i = 0; i < num_paths; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = paths[i].sourceInfo.adapterId;
        source.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
            std::wcscmp(source.viewGdiDeviceName, info.szDevice) != 0) {
            continue;
        }
        const auto rate = paths[i].targetInfo.refreshRate;
        if (rate.Numerator == 0 || rate.Denominator == 0) {
            return false;
        }
        hz = double(rate.Numerator) / double(rate.Denominator);
        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        target.header.size = sizeof(target);
        target.header.adapterId = paths[i].targetInfo.adapterId;
        target.header.id = paths[i].targetInfo.id;
        name = DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS &&
                       target.monitorFriendlyDeviceName[0]
                   ? target.monitorFriendlyDeviceName
                   : info.szDevice;
        return hz >= 20.0 && hz <= 500.0;
    }
    return false;
}

// A real vblank from DWM, when DWM's clock runs at the monitor's rate (within 0.5%).
static double QueryAnchorMs(double period_ms) {
    DWM_TIMING_INFO info{};
    info.cbSize = sizeof(info);
    if (FAILED(DwmGetCompositionTimingInfo(nullptr, &info)) || info.qpcRefreshPeriod == 0 ||
        info.qpcVBlank == 0) {
        return -1.0;
    }
    LARGE_INTEGER now{}, freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    const double to_ms = 1000.0 / double(freq.QuadPart);
    const double dwm_period = double(info.qpcRefreshPeriod) * to_ms;
    if (std::abs(dwm_period - period_ms) > period_ms * 0.005) {
        return -1.0;
    }
    const double ago = (double(now.QuadPart) - double(info.qpcVBlank)) * to_ms;
    return NowMs() - ago;
}
#endif

// sotc (#549): SOTC_DISPLAY_HZ=<rate> (the launcher's "Monitor refresh" when not Automatic): the
// rate to pace on instead of the detected one; 0 when unset or out of 20-500.
static double ForcedHz() {
    static const double hz = [] {
        const char* v = std::getenv("SOTC_DISPLAY_HZ");
        const double n = v ? std::strtod(v, nullptr) : 0.0;
        return n >= 20.0 && n <= 500.0 ? n : 0.0;
    }();
    return hz;
}

// Every second: the window's monitor and its refresh; a line in the log when they change.
static void StartWatcher() {
#ifndef _WIN32
    // Elsewhere only a chosen rate paces (no phase: a grid of the pacer's own at that rate).
    if (const double forced = ForcedHz(); forced > 0.0) {
        g_period_ps.store(u64(1e12 / forced), std::memory_order_relaxed);
        std::fprintf(stderr, "SOTC DISPLAY: %.3f Hz chosen (SOTC_DISPLAY_HZ)\n", forced);
    }
#else
    static std::once_flag once;
    std::call_once(once, [] {
        std::thread([] {
            Common::SetCurrentThreadName("sotc:DisplayWatch");
            double last_hz = 0.0;
            std::wstring last_name;
            for (;;) {
                HWND hwnd = static_cast<HWND>(::g_sotc_game_hwnd.load(std::memory_order_relaxed));
                double hz = 0.0;
                std::wstring name;
                const double forced = ForcedHz();
                bool found = hwnd && QueryMonitor(hwnd, hz, name);
                if (forced > 0.0) {
                    if (found && std::abs(forced - hz) > 0.01 * hz && std::abs(forced - last_hz) > 0.001) {
                        std::fprintf(stderr,
                                     "SOTC DISPLAY: %.3f Hz chosen, the monitor reports %.3f Hz\n",
                                     forced, hz);
                    }
                    if (!found) {
                        name = L"(chosen)";
                    }
                    hz = forced;
                    found = true;
                }
                if (found) {
                    const double period_ms = 1000.0 / hz;
                    g_period_ps.store(u64(period_ms * 1e9), std::memory_order_relaxed);
                    g_anchor_ms.store(QueryAnchorMs(period_ms), std::memory_order_relaxed);
                    if (std::abs(hz - last_hz) > 0.001 || name != last_name) {
                        last_hz = hz;
                        last_name = name;
                        const double r30 = hz / 30.0;
                        const bool even30 = std::abs(r30 - std::round(r30)) <= 0.02 * r30;
                        char utf8[128]{};
                        WideCharToMultiByte(CP_UTF8, 0, name.c_str(), -1, utf8, sizeof(utf8) - 1,
                                            nullptr, nullptr);
                        if (even30) {
                            std::fprintf(stderr,
                                         "SOTC DISPLAY: monitor %s, %.3f Hz, pacing 30 FPS = %.0f "
                                         "refreshes%s%s\n",
                                         utf8, hz, std::round(r30), forced > 0.0 ? " (chosen)" : "",
                                         Enabled() ? "" : " (SOTC_DISPLAY_PACING=0: not used)");
                        } else {
                            std::fprintf(stderr,
                                         "SOTC DISPLAY: monitor %s, %.3f Hz, pacing 30 FPS = %.2f "
                                         "refreshes (not whole: frames alternate without drift; a 60 or 120 Hz "
                                         "screen is smooth)%s\n",
                                         utf8, hz, r30,
                                         Enabled() ? "" : " (SOTC_DISPLAY_PACING=0: not used)");
                        }
                    }
                } else {
                    g_period_ps.store(0, std::memory_order_relaxed);
                }
                std::this_thread::sleep_for(std::chrono::seconds(1));
            }
        }).detach();
    });
#endif
}

// sotc: with FSR 3 frame generation two frames reach the screen per game frame, so the game rate
// must be the monitor's refresh over an even number or the frames are shown for 1 and 2 refreshes
// in turn (60 and 120 on 144 Hz shook: letters and fast camera turns). The paced rate becomes
// hz / (2n), the closest to the chosen one: 72 for 60 on 144 Hz, 36 for 30 on 144 Hz, 60 and 30 on
// 120 Hz, 30 on 60 Hz. The game's logic follows the real time. Off unless SOTC_FG_DISPLAY_RATE=1
// (the launcher's "FSR 3: pace by the monitor's rate", unticked by default: players wanted 30/60).
static double FrameGenRate(double fps) {
    static const bool on = [] {
        const char* v = std::getenv("SOTC_FG_DISPLAY_RATE");
        return v && v[0] == '1';
    }();
    const u64 ps = g_period_ps.load(std::memory_order_relaxed);
    if (!on || ps == 0 || Vulkan::FrameGen::Current() != Vulkan::FrameGen::Mode::Fsr) {
        return fps;
    }
    const double hz = 1e12 / double(ps);
    const double n = std::max(1.0, std::round(hz / (2.0 * fps)));
    const double rate = hz / (2.0 * n);
    static double logged = 0.0;
    if (std::abs(rate - logged) > 0.01) {
        logged = rate;
        std::fprintf(stderr, "SOTC FG DISPLAY RATE: %.0f FPS asked, %.3f FPS paced (%.3f Hz / %.0f)\n",
                     fps, rate, hz, 2.0 * n);
    }
    return rate;
}

// One paced frame rate (30 or 60): aims each flip at a real vblank.
class Pacer {
public:
    // True when a frame that is ready may go out now. Unknown display: true (caller's rule).
    bool Due(double fps, bool& known) {
        known = false;
        const u64 ps = g_period_ps.load(std::memory_order_relaxed);
        if (!Enabled() || ps == 0) {
            synced = false;
            return true;
        }
        known = true;
        const double period = double(ps) / 1e9;
        const double anchor = g_anchor_ms.load(std::memory_order_relaxed);
        const double now = NowMs();
        // The vblank grid as an offset from a fixed origin, so the vblank index keeps counting
        // when DWM reports a newer vblank (its last one moves every frame we present: counting
        // from it took the index back and stalled the game at the first test).
        double offset;
        if (anchor >= 0.0) {
            offset = std::fmod(anchor, period);
        } else {
            if (own_anchor < 0.0) {
                own_anchor = now - period * 0.5; // no phase from DWM: a grid at the exact rate
            }
            offset = std::fmod(own_anchor, period);
        }
        if (have_offset) {
            // Stay on the same side of the wrap as the offset used so far.
            while (offset - last_offset > period * 0.5) {
                offset -= period;
            }
            while (last_offset - offset > period * 0.5) {
                offset += period;
            }
        }
        last_offset = offset;
        have_offset = true;
        const double since = now - offset;
        const long long index = static_cast<long long>(std::floor(since / period));
        const double phase = since - double(index) * period;
        if (fps != last_fps) {
            last_fps = fps;
            synced = false;
        }
        current = index;
        if (!synced) {
            return true; // the first frame goes out at once and starts the count
        }
        static const double phase_from = [] {
            const char* v = std::getenv("SOTC_DISPLAY_PHASE_MS");
            return v ? std::clamp(std::strtod(v, nullptr), 0.0, 8.0) : 0.5;
        }();
        // Never hold a frame long: 100 ms after the last flip it goes (and the count restarts).
        if (now - last_release_ms > 100.0) {
            synced = false;
            return true;
        }
        return index > target - 1 || (index == target - 1 && phase >= phase_from);
    }
    // After the flip went out (only when Due said known).
    void Flipped(double fps) {
        const u64 ps = g_period_ps.load(std::memory_order_relaxed);
        if (ps == 0) {
            return;
        }
        const double hz = 1e12 / double(ps);
        double cadence = hz / fps;
        if (std::abs(cadence - std::round(cadence)) <= 0.02 * cadence) {
            cadence = std::round(cadence);
        }
        cadence = std::max(cadence, 1.0);
        const long long shown = synced ? std::max(target, current + 1) : current + 1;
        // sotc: every 30 s, the refreshes each frame was aimed to stay (from its own vblank to the
        // next frame's) and how many came too late for their vblank.
        if (synced) {
            ++steps[std::clamp<long long>(shown - last_shown, 0, 4)];
            late += shown > target;
        }
        last_shown = shown;
        if (const double now = NowMs(); now - stats_ms >= 30000.0) {
            if (stats_ms > 0.0) {
                std::fprintf(stderr,
                             "SOTC DISPLAY PACING 30 s (%.0f FPS at %.3f Hz): refreshes per frame "
                             "1:%llu 2:%llu 3:%llu 4+:%llu, late %llu\n",
                             fps, hz, steps[1], steps[2], steps[3], steps[4], late);
            }
            steps[0] = steps[1] = steps[2] = steps[3] = steps[4] = 0;
            late = 0;
            stats_ms = now;
        }
        acc += cadence;
        const long long step = static_cast<long long>(std::floor(acc + 1e-9));
        acc -= double(step);
        target = shown + std::max<long long>(step, 1);
        last_release_ms = NowMs();
        synced = true;
    }

private:
    bool synced = false;
    long long target = 0, current = 0;
    double acc = 0.0, last_fps = 0.0, own_anchor = -1.0, stats_ms = 0.0, last_offset = 0.0;
    double last_release_ms = 0.0;
    bool have_offset = false;
    long long last_shown = 0;
    unsigned long long steps[5] = {}, late = 0;
};

} // namespace DisplayPacing

// sotc: printf into the SOTC_FPS report, which is written to stderr in one go.
[[gnu::format(printf, 2, 3)]] static void ReportPrintf(std::string& out, const char* format, ...) {
    va_list args;
    va_start(args, format);
    va_list copy;
    va_copy(copy, args);
    const int size = std::vsnprintf(nullptr, 0, format, copy);
    va_end(copy);
    if (size > 0) {
        const size_t at = out.size();
        out.resize(at + size + 1);
        std::vsnprintf(out.data() + at, size + 1, format, args);
        out.resize(at + size);
    }
    va_end(args);
}

// sotc: see SubmitFlipInternal. SOTC_EARLY_VO_LABEL=0 restores the upstream behaviour.
static bool EarlyVoLabel() {
    static const bool on = [] {
        const char* v = std::getenv("SOTC_EARLY_VO_LABEL");
        return !v || std::strcmp(v, "0") != 0;
    }();
    return on;
}

constexpr static bool Is32BppPixelFormat(PixelFormat format) {
    switch (format) {
    case PixelFormat::A8R8G8B8Srgb:
    case PixelFormat::A8B8G8R8Srgb:
    case PixelFormat::A2R10G10B10:
    case PixelFormat::A2R10G10B10Srgb:
    case PixelFormat::A2R10G10B10Bt2020Pq:
        return true;
    default:
        return false;
    }
}

constexpr u32 PixelFormatBpp(PixelFormat pixel_format) {
    switch (pixel_format) {
    case PixelFormat::A16R16G16B16Float:
        return 8;
    default:
        return 4;
    }
}

VideoOutDriver::VideoOutDriver(u32 width, u32 height) {
    main_port.resolution.full_width = width;
    main_port.resolution.full_height = height;
    main_port.resolution.pane_width = width;
    main_port.resolution.pane_height = height;
    present_thread = std::jthread([&](std::stop_token token) { PresentThread(token); });
}

VideoOutDriver::~VideoOutDriver() {
    // sotc: the vblank thread queues present jobs; stop it before the presenter thread.
    present_thread = {};
    present_job_thread = {};
}

int VideoOutDriver::Open(const ServiceThreadParams* params) {
    if (main_port.is_open) {
        return ORBIS_VIDEO_OUT_ERROR_RESOURCE_BUSY;
    }
    main_port.is_open = true;
    liverpool->SetVoPort(&main_port);
    return 1;
}

void VideoOutDriver::Close(s32 handle) {
    std::scoped_lock lock{mutex};

    // Mark as closed
    main_port.is_open = false;
    main_port.flip_rate = 0;
    main_port.prev_index = -1;
    main_port.submit_prev_index = -1;

    // Clear port information
    std::memset(main_port.buffer_labels.data(), 0, sizeof(main_port.buffer_labels));
    std::memset(main_port.groups.data(), 0, sizeof(main_port.groups));
    std::memset(&main_port.vblank_status, 0, sizeof(main_port.vblank_status));
    main_port.flip_status = FlipStatus{};

    // Re-initialize buffers
    std::memset(main_port.buffer_slots.data(), 0, sizeof(main_port.buffer_slots));
    for (auto& buffer : main_port.buffer_slots) {
        buffer.group_index = -1;
    }

    // Clear events
    for (auto event : main_port.flip_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->RemoveEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                                Kernel::OrbisKernelEvent::Filter::VideoOut);
        }
    }
    main_port.flip_events.clear();
    for (auto event : main_port.vblank_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->RemoveEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                                Kernel::OrbisKernelEvent::Filter::VideoOut);
        }
    }
    main_port.vblank_events.clear();
}

VideoOutPort* VideoOutDriver::GetPort(int handle) {
    if (handle != 1) [[unlikely]] {
        return nullptr;
    }
    return &main_port;
}

int VideoOutDriver::RegisterBuffers(VideoOutPort* port, s32 startIndex, void* const* addresses,
                                    s32 bufferNum, const BufferAttribute* attribute) {
    const s32 group_index = port->FindFreeGroup();
    if (group_index >= MaxDisplayBufferGroups) {
        return ORBIS_VIDEO_OUT_ERROR_NO_EMPTY_SLOT;
    }

    if (startIndex + bufferNum > MaxDisplayBuffers || startIndex > MaxDisplayBuffers ||
        bufferNum > MaxDisplayBuffers) {
        LOG_ERROR(Lib_VideoOut,
                  "Attempted to register too many buffers startIndex = {}, bufferNum = {}",
                  startIndex, bufferNum);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    const s32 end_index = startIndex + bufferNum;
    if (bufferNum > 0 &&
        std::any_of(port->buffer_slots.begin() + startIndex, port->buffer_slots.begin() + end_index,
                    [](auto& buffer) { return buffer.group_index != -1; })) {
        return ORBIS_VIDEO_OUT_ERROR_SLOT_OCCUPIED;
    }

    if (attribute->reserved0 != 0 || attribute->reserved1 != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid reserved members");
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (attribute->aspect_ratio != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid aspect ratio = {}", attribute->aspect_ratio);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    if (attribute->width > attribute->pitch_in_pixel) {
        LOG_ERROR(Lib_VideoOut, "Buffer width {} is larger than pitch {}", attribute->width,
                  attribute->pitch_in_pixel);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (attribute->tiling_mode < TilingMode::Tile || attribute->tiling_mode > TilingMode::Linear) {
        LOG_ERROR(Lib_VideoOut, "Invalid tilingMode = {}",
                  static_cast<u32>(attribute->tiling_mode));
        return ORBIS_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }

    LOG_INFO(Lib_VideoOut,
             "startIndex = {}, bufferNum = {}, pixelFormat = {}, aspectRatio = {}, "
             "tilingMode = {}, width = {}, height = {}, pitchInPixel = {}, option = {:#x}",
             startIndex, bufferNum, GetPixelFormatString(attribute->pixel_format),
             attribute->aspect_ratio, static_cast<u32>(attribute->tiling_mode), attribute->width,
             attribute->height, attribute->pitch_in_pixel, attribute->option);

    auto& group = port->groups[group_index];
    std::memcpy(&group.attrib, attribute, sizeof(BufferAttribute));
    group.is_occupied = true;

    for (u32 i = 0; i < bufferNum; i++) {
        const uintptr_t address = reinterpret_cast<uintptr_t>(addresses[i]);
        port->buffer_slots[startIndex + i] = VideoOutBuffer{
            .group_index = group_index,
            .address_left = address,
            .address_right = 0,
        };

        // Reset flip label also when registering buffer
        port->buffer_labels[startIndex + i] = 0;
        port->SignalVoLabel();

        presenter->RegisterVideoOutSurface(group, address);
        LOG_INFO(Lib_VideoOut, "buffers[{}] = {:#x}", i + startIndex, address);
    }

    return group_index;
}

int VideoOutDriver::UnregisterBuffers(VideoOutPort* port, s32 attributeIndex) {
    if (attributeIndex >= MaxDisplayBufferGroups || !port->groups[attributeIndex].is_occupied) {
        LOG_ERROR(Lib_VideoOut, "Invalid attribute index {}", attributeIndex);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    auto& group = port->groups[attributeIndex];
    group.is_occupied = false;

    for (auto& buffer : port->buffer_slots) {
        if (buffer.group_index != attributeIndex) {
            continue;
        }
        buffer.group_index = -1;
    }

    return ORBIS_OK;
}

int VideoOutDriver::ChangeBufferAttribute(VideoOutPort* port, s32 attributeIndex,
                                          const BufferAttribute* attribute) {
    if (attributeIndex >= MaxDisplayBufferGroups || !port->groups[attributeIndex].is_occupied) {
        LOG_ERROR(Lib_VideoOut, "Invalid attribute index {}", attributeIndex);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    if (attribute->reserved0 != 0 || attribute->reserved1 != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid reserved members");
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (attribute->aspect_ratio != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid aspect ratio = {}", attribute->aspect_ratio);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    if (attribute->width > attribute->pitch_in_pixel) {
        LOG_ERROR(Lib_VideoOut, "Buffer width {} is larger than pitch {}", attribute->width,
                  attribute->pitch_in_pixel);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (attribute->tiling_mode < TilingMode::Tile || attribute->tiling_mode > TilingMode::Linear) {
        LOG_ERROR(Lib_VideoOut, "Invalid tilingMode = {}",
                  static_cast<u32>(attribute->tiling_mode));
        return ORBIS_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }

    LOG_INFO(Lib_VideoOut,
             "attributeIndex = {}, pixelFormat = {}, aspectRatio = {}, "
             "tilingMode = {}, width = {}, height = {}, pitchInPixel = {}, option = {:#x}",
             attributeIndex, GetPixelFormatString(attribute->pixel_format), attribute->aspect_ratio,
             static_cast<u32>(attribute->tiling_mode), attribute->width, attribute->height,
             attribute->pitch_in_pixel, attribute->option);

    std::unique_lock lock{port->port_mutex};
    std::memcpy(&port->groups[attributeIndex].attrib, attribute, sizeof(BufferAttribute));
    return 0;
}

// sotc: src/runtime_memory.c, live view splits since the last call.
extern "C" uint64_t runtime_memory_carve_splits(void);
extern "C" void runtime_memory_lock_stats(uint64_t* writes, double* wait_ms, double* hold_ms,
                                          double* worst_ms);
extern "C" void runtime_memory_lock_stats2(double* worst_hold_ms, uint64_t* read_waits,
                                           double* read_wait_ms);
extern "C" void runtime_memory_carve_stats(uint64_t* mib, uint64_t* runs, double* split_ms,
                                           double* worst_ms, double* other_ms);
extern "C" void runtime_memory_lock_sites(char* readers, char* writers, size_t capacity);
extern "C" void runtime_memory_cache_stats(uint64_t* misses, uint64_t* stale, uint64_t* fast);
extern "C" uint64_t runtime_memory_clamp_gap_hits();
// sotc: src/runtime_file.c, guest file read time since the last call.
extern "C" uint64_t runtime_file_read_ns_take(void);

// sotc: SOTC_ASYNC_PRESENT=1. Measured with DLSS-G: Streamline's present returns in 0.1 ms
// (its pacer presents on a thread of its own), so the vblank thread keeps presenting by default.
// FSR 3 frame generation presents the game frame half a frame after the generated one: from
// the first FSR 3 frame on, the presenter has a thread of its own (vblank thread only).
bool VideoOutDriver::AsyncPresent() {
    static const bool async = [] {
        const char* v = std::getenv("SOTC_ASYNC_PRESENT");
        return v && v[0] == '1';
    }();
    static bool fsr = false;
    if (!fsr && Vulkan::FrameGen::Current() == Vulkan::FrameGen::Mode::Fsr) {
        fsr = true;
        std::fprintf(stderr, "SOTC FRAMEGEN: FSR 3, presenting on the presenter thread\n");
    }
    return async || fsr;
}

void VideoOutDriver::RunPresentJob(std::function<void()> job, bool droppable) {
    if (!AsyncPresent()) {
        job();
        return;
    }
    {
        std::scoped_lock lock{present_job_mutex};
        if (droppable && !present_jobs.empty()) {
            return; // a blank or repeated frame while the presenter is still busy
        }
        if (!present_job_thread.joinable()) {
            present_job_thread =
                std::jthread([this](std::stop_token token) { PresentJobThread(token); });
        }
        present_jobs.push(std::move(job));
    }
    present_job_cv.notify_one();
}

void VideoOutDriver::PresentJobThread(std::stop_token token) {
    Common::SetCurrentThreadName("shadPS4:Presenter");
    while (!token.stop_requested()) {
        std::function<void()> job;
        {
            std::unique_lock lock{present_job_mutex};
            if (!present_job_cv.wait(lock, token, [this] { return !present_jobs.empty(); })) {
                return;
            }
            job = std::move(present_jobs.front());
            present_jobs.pop();
        }
        job();
    }
}

void VideoOutDriver::Flip(const Request& req) {
    {
        const u64 age = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - req.arrival)
                            .count();
        SotcStats::flip_age_ns.fetch_add(age, std::memory_order_relaxed);
        SotcStats::flip_age_count.fetch_add(1, std::memory_order_relaxed);
        if (SotcStats::kTickWatch) {
            SotcStats::gpu_busy_frames.fetch_add(1, std::memory_order_relaxed);
        }
        if (age > SotcStats::flip_age_max_ns.load(std::memory_order_relaxed)) {
            SotcStats::flip_age_max_ns.store(age, std::memory_order_relaxed);
        }
    }
    // Update HDR status before presenting, and present the frame.
    present_since_ns.store(SotcStats::NowNs(), std::memory_order_relaxed);
    RunPresentJob([frame = req.frame, hdr = req.port->is_hdr] {
        presenter->SetHDR(hdr);
        presenter->Present(frame);
    });
    present_since_ns.store(0, std::memory_order_relaxed);
    SotcStats::flip_count.fetch_add(1, std::memory_order_relaxed);
    {
        // sotc: a performance line in the event log every minute (average FPS, frames slower
        // than 50 ms, the slowest, video memory in use).
        using Clock = std::chrono::steady_clock;
        static Clock::time_point minute_start = Clock::now(), last_flip = minute_start;
        static u32 minute_flips = 0, slow = 0;
        static double worst_ms = 0.0;
        const Clock::time_point now = Clock::now();
        const double gap_ms = std::chrono::duration<double, std::milli>(now - last_flip).count();
        last_flip = now;
        ++minute_flips;
        worst_ms = std::max(worst_ms, gap_ms);
        slow += gap_ms > 50.0;
        const double seconds = std::chrono::duration<double>(now - minute_start).count();
        // sotc: once, the memory settings this session resolved, in the user's log (what the
        // PERF lines are read against). The arena values resolve on first use, so the line
        // waits for them, at most 30 s of flips ("?": not resolved by then).
        static const Clock::time_point first_flip = now;
        static bool config_logged = false;
        if (!config_logged && (SotcCrumbs::ConfigResolved() ||
                               now - first_flip >= std::chrono::seconds{30})) {
            config_logged = true;
            SotcCrumbs::PrintConfig(SotcStats::vram_budget.load(std::memory_order_relaxed));
        }
        if (seconds >= 60.0) {
            // sotc: after the text that was there (unchanged), the memory gauges of the
            // "SOTC VRAM" line in MiB with short keys, the same in both languages: bud = budget,
            // vma = VMA blocks/held in them, ar = buffer arenas, img = images MiB/count. Memory
            // growth then shows in every user's log, not only with SOTC_FPS.
            SotcEvent::Log("PERF",
                           SotcUi::T("Último minuto: %.1f FPS médio, %u quadros acima de 50 ms, pior %.0f ms, memória de vídeo %llu MB"
                                     " | bud %llu vma %llu/%llu ar %llu img %llu/%llu",
                                     "Last minute: %.1f FPS average, %u frames over 50 ms, worst %.0f ms, video memory %llu MB"
                                     " | bud %llu vma %llu/%llu ar %llu img %llu/%llu"),
                           minute_flips / seconds, slow, worst_ms,
                           static_cast<unsigned long long>(SotcStats::vram_used.load(std::memory_order_relaxed) >> 20),
                           static_cast<unsigned long long>(SotcStats::vram_budget.load(std::memory_order_relaxed) >> 20),
                           static_cast<unsigned long long>(SotcStats::vma_block_bytes.load(std::memory_order_relaxed) >> 20),
                           static_cast<unsigned long long>(SotcStats::vma_allocation_bytes.load(std::memory_order_relaxed) >> 20),
                           static_cast<unsigned long long>(SotcStats::arena_bytes.load(std::memory_order_relaxed) >> 20),
                           static_cast<unsigned long long>(SotcStats::image_bytes.load(std::memory_order_relaxed) >> 20),
                           static_cast<unsigned long long>(SotcStats::image_count.load(std::memory_order_relaxed)));
            const u64 skipped_cpu = SotcStats::rb_hot_cpu_skipped.exchange(0, std::memory_order_relaxed);
            const u64 skipped_late = SotcStats::rb_hot_late_skipped.exchange(0, std::memory_order_relaxed);
            const u64 skipped_alias = SotcStats::rb_hot_alias_skipped.exchange(0, std::memory_order_relaxed);
            if (skipped_cpu || skipped_late || skipped_alias) {
                std::fprintf(stderr, "SOTC RBHOT skipped: %llu KB at gather, %llu KB at apply, %llu KB aliased\n",
                             static_cast<unsigned long long>(skipped_cpu >> 10),
                             static_cast<unsigned long long>(skipped_late >> 10),
                             static_cast<unsigned long long>(skipped_alias >> 10));
            }
            if (const u64 skipped = skipped_cpu + skipped_late) {
                SotcEvent::Log("MEMORY",
                               SotcUi::T("Leituras da GPU não aplicadas sobre memória que o jogo reescreveu: %llu KB",
                                         "GPU readbacks not applied over memory the game rewrote: %llu KB"),
                               static_cast<unsigned long long>(skipped >> 10));
            }
            minute_start = now;
            minute_flips = 0;
            slow = 0;
            worst_ms = 0.0;
        }
    }

    // sotc: SOTC_FPS=1 prints the flip rate every five seconds.
    const bool fps_log = SotcStats::kFpsLog; // sotc: the switch the counters use (sotc_stats.h)
    if (fps_log) {
        static auto window_start = std::chrono::steady_clock::now();
        static const auto run_start = window_start;
        static u32 flips = 0;
        static uint64_t commands_seen = 0; // sotc: SotcStats::commands at the last line
        ++flips;
        const auto now = std::chrono::steady_clock::now();
        // sotc: frame times of this window, and where the command processor spent the time of
        // slow frames (SotcStats::FrameTimer sites) -> the "SOTC FRAMES" line.
        // Column FrameCauses ("io") is the time guest threads spent in file reads (all threads, so
        // it can exceed the frame); the last one counts bytes copied to the GPU ("copyMB").
        constexpr int kColumns = SotcStats::FrameCauses + 2;
        static auto last_flip = now;
        static std::vector<float> frame_ms;
        static double worst_ms = 0.0;
        static uint64_t worst_ns[kColumns]{}, slow_ns[kColumns]{};
        static u32 slow_frames = 0;
        const double interval_ms = std::chrono::duration<double, std::milli>(now - last_flip).count();
        last_flip = now;
        uint64_t cause_ns[kColumns];
        for (int c = 0; c < SotcStats::FrameCauses; ++c) {
            cause_ns[c] = SotcStats::frame_ns[c].exchange(0, std::memory_order_relaxed);
        }
        cause_ns[SotcStats::FrameCauses] = runtime_file_read_ns_take();
        cause_ns[SotcStats::FrameCauses + 1] = SotcStats::frame_copy_bytes.exchange(0);
        frame_ms.push_back(static_cast<float>(interval_ms));
        if (interval_ms > worst_ms) {
            worst_ms = interval_ms;
            std::copy(std::begin(cause_ns), std::end(cause_ns), std::begin(worst_ns));
        }
        if (interval_ms > 50.0) {
            ++slow_frames;
            for (int c = 0; c < kColumns; ++c) {
                slow_ns[c] += cause_ns[c];
            }
        }
        // sotc: SOTC_DRAW_SPLIT: this frame's share of the split counters (sotc_stats.h) and of the
        // CPU time of the draw, command processor and recorder threads, summed for the window, kept
        // for its worst frame and summed over its frames above 40 ms. The last column is the
        // deepest draw thread queue (a maximum, not a sum). All in TSC ticks until printed.
        constexpr int kSplitColumns = int{SotcStats::SplitParts} + int{SotcStats::SplitThreads} + 1;
        constexpr int kSplitQueue = kSplitColumns - 1;
        static uint64_t split_seen[kSplitColumns]{}, split_sum[kSplitColumns]{},
            split_worst[kSplitColumns]{}, split_slow[kSplitColumns]{};
        static double split_worst_ms = 0.0;
        static u32 split_frames = 0, split_slow_frames = 0;
        static std::vector<std::string> slow_ops_lines; // sotc: SOTC_SLOW_OPS, printed per window
        static uint64_t split_tick0 = 0, split_ns0 = 0;
        if (SotcStats::kDrawSplit) {
            uint64_t current[kSplitColumns]{};
            for (int c = 0; c < SotcStats::SplitParts; ++c) {
                current[c] = SotcStats::split_ticks[c].load(std::memory_order_relaxed);
            }
            for (int t = 0; t < SotcStats::SplitThreads; ++t) {
                current[SotcStats::SplitParts + t] =
                    SotcStats::SplitThreadCycles(static_cast<SotcStats::SplitThread>(t));
            }
            uint64_t frame[kSplitColumns]{};
            for (int c = 0; c < kSplitQueue; ++c) {
                // A thread registered since the last flip starts from its first reading.
                frame[c] = split_seen[c] || c < SotcStats::SplitParts ? current[c] - split_seen[c] : 0;
                split_seen[c] = current[c];
            }
            frame[kSplitQueue] = SotcStats::split_queue_max.exchange(0, std::memory_order_relaxed);
            if (split_tick0 == 0) { // first flip: only the starting point
                split_tick0 = SotcStats::Ticks();
                split_ns0 = SotcStats::NowNs();
            } else {
                const auto add = [&](uint64_t* to) {
                    for (int c = 0; c < kSplitQueue; ++c) {
                        to[c] += frame[c];
                    }
                    to[kSplitQueue] = std::max(to[kSplitQueue], frame[kSplitQueue]);
                };
                ++split_frames;
                add(split_sum);
                if (interval_ms > split_worst_ms) {
                    split_worst_ms = interval_ms;
                    std::copy(std::begin(frame), std::end(frame), std::begin(split_worst));
                }
                if (interval_ms > 40.0) {
                    ++split_slow_frames;
                    add(split_slow);
                }
            }
            if (SotcStats::kSlowOps) {
                std::unordered_map<uint64_t, SotcStats::SlowOp> ops;
                {
                    std::scoped_lock lock{SotcStats::slow_ops_mutex};
                    ops.swap(SotcStats::slow_ops);
                }
                if (interval_ms > 40.0 && split_tick0 && slow_ops_lines.size() < 24) {
                    const double ns = double(SotcStats::NowNs() - split_ns0);
                    const double ticks_per_ms =
                        ns > 0 ? (SotcStats::Ticks() - split_tick0) / (ns / 1e6) : 1.0;
                    std::vector<std::pair<uint64_t, SotcStats::SlowOp>> top(ops.begin(), ops.end());
                    std::ranges::sort(top, [](const auto& a, const auto& b) {
                        return a.second.ticks > b.second.ticks;
                    });
                    uint64_t all = 0;
                    for (const auto& [key, op] : top) {
                        all += op.ticks;
                    }
                    static constexpr const char* kinds[] = {"func",     "draw",
                                                            "indirect", "dispatch",
                                                            "dispatch-indirect", "command"};
                    std::string line = fmt::format("SOTC SLOW OPS frame {:.1f} ms, ops {:.1f} ms:",
                                                   interval_ms, all / ticks_per_ms);
                    for (size_t i = 0; i < top.size() && i < 8; ++i) {
                        const auto& [key, op] = top[i];
                        line += fmt::format(" {} {:#x} {:.1f} ms/{}", kinds[std::min<u64>(key >> 60, 5)],
                                            key & ((u64{1} << 60) - 1), op.ticks / ticks_per_ms,
                                            op.count);
                    }
                    const auto eop_ms = [&](SotcStats::EopPart part) {
                        return SotcStats::eop_ticks[part].load(std::memory_order_relaxed) /
                               ticks_per_ms;
                    };
                    line += fmt::format(
                        " | labels {} ({} deferred): fence {:.1f}, invalidate {:.1f}, flush {:.1f} ms",
                        SotcStats::eop_ticks[SotcStats::EopLabels].load(),
                        SotcStats::eop_ticks[SotcStats::EopDeferred].load(),
                        eop_ms(SotcStats::EopFence), eop_ms(SotcStats::EopInvalidate),
                        eop_ms(SotcStats::EopFlush));
                    slow_ops_lines.push_back(std::move(line));
                }
                for (auto& part : SotcStats::eop_ticks) {
                    part.store(0, std::memory_order_relaxed);
                }
            }
        }
        if (now - window_start >= std::chrono::seconds(5)) {
            const double seconds = std::chrono::duration<double>(now - window_start).count();
            std::string report; // sotc: written at once off this thread (see ReportPrintf)
            bool mem_line_due = false; // sotc: SOTC MEM walk, also off this thread
            {
                std::sort(frame_ms.begin(), frame_ms.end());
                const auto pct = [&](double p) {
                    return frame_ms[std::min(frame_ms.size() - 1,
                                             static_cast<size_t>(p * frame_ms.size()))];
                };
                const auto columns = [](const uint64_t* ns) {
                    std::string text;
                    char item[48];
                    for (int c = 0; c < kColumns; ++c) {
                        std::snprintf(item, sizeof(item), "%s%s %.1f", c ? ", " : "",
                                      c < SotcStats::FrameCauses ? SotcStats::kFrameCauseNames[c]
                                      : c == SotcStats::FrameCauses ? "io"
                                                                    : "copyMB",
                                      ns[c] / 1e6);
                        text += item;
                    }
                    return text;
                };
                const uint64_t compiles = SotcStats::frame_compiles.exchange(0);
                // sotc: frames later than the window's usual pace (median + 10%), whatever the
                // vblank rate: a missed 30 FPS frame shows at 50 ms at 60 Hz, 41.7 ms at 120 Hz.
                const double late_ms = pct(0.5) * 1.1;
                const auto late = std::count_if(frame_ms.begin(), frame_ms.end(),
                                                [&](float ms) { return ms > late_ms; });
                ReportPrintf(report,
                             "SOTC FRAMES p50 %.1f ms, p99 %.1f ms (1%% low %.1f FPS), worst %.1f ms "
                             "[%s]; >50 ms: %u [%s]; compiled %llu; late %lld of %zu\n",
                             pct(0.5), pct(0.99), 1000.0 / pct(0.99), worst_ms,
                             columns(worst_ns).c_str(), slow_frames, columns(slow_ns).c_str(),
                             static_cast<unsigned long long>(compiles),
                             static_cast<long long>(late), frame_ms.size());
                // sotc: the overlay's copy of this window (bbport_overlay.cpp).
                SotcStats::ov_compiles_window.store(static_cast<uint32_t>(compiles));
                SotcStats::ov_compiles_total.fetch_add(compiles);
                int cause = -1;
                for (int c = 0; c < SotcStats::FrameCauses; ++c) {
                    if (worst_ns[c] > 2000000 && (cause < 0 || worst_ns[c] > worst_ns[cause])) {
                        cause = c;
                    }
                }
                SotcStats::ov_worst_cause.store(cause);
                SotcStats::ov_worst_cause_ms.store(cause < 0 ? 0.0f : float(worst_ns[cause] / 1e6));
                std::string allocs;
                for (int k = 0; k < SotcStats::AllocKinds; ++k) {
                    const uint64_t count = SotcStats::alloc_count[k].exchange(0);
                    const uint64_t bytes = SotcStats::alloc_bytes[k].exchange(0);
                    const uint64_t ns = SotcStats::alloc_ns[k].exchange(0);
                    if (count) {
                        char item[96];
                        std::snprintf(item, sizeof(item), "%s%s %llu (%.1f MiB, %.1f ms)",
                                      allocs.empty() ? "" : ", ", SotcStats::kAllocKindNames[k],
                                      static_cast<unsigned long long>(count), bytes / 1048576.0,
                                      ns / 1e6);
                        allocs += item;
                    }
                }
                if (!allocs.empty()) {
                    ReportPrintf(report, "SOTC ALLOC %s\n", allocs.c_str());
                }
                if (const std::string ws = BbMemReport::WsDiagLine(); !ws.empty()) {
                    ReportPrintf(report, "SOTC WS %s; host heap %llu MiB (VMA blocks %llu MiB)\n",
                                 ws.c_str(),
                                 static_cast<unsigned long long>(SotcStats::host_heap_usage.load() >> 20),
                                 static_cast<unsigned long long>(SotcStats::host_vma_block_bytes.load() >> 20));
                }
                // sotc: heaps vs other private memory, every 12th report (a minute at 5 s),
                // only under SOTC_MEM=1. The walk grows with the address space's regions
                // (180 ms fresh, 800+ ms after 20 min of play) and stalls the game once a
                // minute even when run off the flip thread: HeapSummary locks the heaps and
                // the VirtualQuery loop contends the VM lock the game's page protections
                // need. Computed in the writer thread below so an enabled walk at least
                // never blocks the flip.
                static const bool mem_diag = [] {
                    const char* v = std::getenv("SOTC_MEM");
                    return v && v[0] == '1';
                }();
                static u32 mem_reports = 0;
                mem_line_due = mem_diag && mem_reports++ % 12 == 0;
                if (const uint64_t translate = SotcStats::compile_phase_ns[0].exchange(0)) {
                    const auto take = [](int i) {
                        return SotcStats::compile_phase_ns[i].exchange(0) / 1e6;
                    };
                    const double emit = take(1), patch = take(2), module = take(3), reg = take(4);
                    ReportPrintf(report,
                                 "SOTC COMPILE translate %.1f, emit %.1f, patch lookup %.1f, "
                                 "module %.1f, register %.1f ms\n",
                                 translate / 1e6, emit, patch, module, reg);
                }
                frame_ms.clear();
                worst_ms = 0.0;
                std::fill(std::begin(worst_ns), std::end(worst_ns), 0);
                std::fill(std::begin(slow_ns), std::end(slow_ns), 0);
                slow_frames = 0;
            }
            const uint64_t readbacks = SotcStats::readbacks.exchange(0, std::memory_order_relaxed);
            const uint64_t readback_ns =
                SotcStats::readback_ns.exchange(0, std::memory_order_relaxed);
            const uint64_t copies = SotcStats::readback_copies.exchange(0);
            const uint64_t copies_changed = SotcStats::readback_copies_changed.exchange(0);
            const uint64_t bytes = SotcStats::readback_bytes.exchange(0);
            const uint64_t bytes_changed = SotcStats::readback_bytes_changed.exchange(0);
            const double cmds_per_frame =
                flips ? double(SotcStats::TakeDelta(SotcStats::commands, commands_seen)) / flips : 0.0;
            SotcStats::ov_cmds_per_frame.store(float(cmds_per_frame));
            SotcStats::ov_readbacks_per_s.store(float(readbacks / seconds));
            SotcStats::ov_readback_ms_per_s.store(float(readback_ns / 1e6 / seconds));
            ReportPrintf(report,
                         "SOTC FPS %.1f at %.0fs; %.0f cmds/frame; readbacks %.0f/s (ahead %llu, finish %llu, heap %llu, early %llu), %.0f ms/s; "
                         "changed copies %llu/%llu, bytes %llu/%llu; vram %llu/%llu MB, "
                         "arenas %llu (%llu MB)\n",
                         flips / seconds, std::chrono::duration<double>(now - run_start).count(),
                         cmds_per_frame, readbacks / seconds,
                         static_cast<unsigned long long>(SotcStats::readback_ahead.exchange(0)),
                         static_cast<unsigned long long>(SotcStats::readback_finish.exchange(0)),
                         static_cast<unsigned long long>(SotcStats::heap_guard_builds.exchange(0)),
                         static_cast<unsigned long long>(SotcStats::early_flushes.exchange(0)),
                         readback_ns / 1e6 / seconds,
                         static_cast<unsigned long long>(copies_changed),
                         static_cast<unsigned long long>(copies),
                         static_cast<unsigned long long>(bytes_changed),
                         static_cast<unsigned long long>(bytes),
                         static_cast<unsigned long long>(SotcStats::vram_used.load() >> 20),
                         static_cast<unsigned long long>(SotcStats::vram_budget.load() >> 20),
                         static_cast<unsigned long long>(SotcStats::arena_allocs.load()),
                         static_cast<unsigned long long>(SotcStats::arena_bytes.load() >> 20));
            if (SotcStats::kVisDirect) {
                ReportPrintf(report,
                             "SOTC VIS DIRECT: %llu bitmaps written in the game's memory, %llu honest "
                             "labels, %llu fallbacks, %llu unmaps that waited for the GPU\n",
                             static_cast<unsigned long long>(SotcStats::vis_direct_binds.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::vis_honest_labels.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::vis_fallbacks.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::vis_unmap_waits.exchange(0)));
                if (SotcStats::kVisDirectOrder) {
                    ReportPrintf(report,
                                 "SOTC VIS ORDER: %llu labels held for a direct dispatch or behind "
                                 "one, %llu submissions for it, %lld still held\n",
                                 static_cast<unsigned long long>(SotcStats::vis_held_labels.exchange(0)),
                                 static_cast<unsigned long long>(SotcStats::vis_held_flushes.exchange(0)),
                                 static_cast<long long>(SotcStats::vis_labels_pending.load()));
                }
            }
            if (const u64 queued = SotcStats::release_queued.exchange(0)) {
                ReportPrintf(report,
                             "SOTC RELEASE DEFER: %llu queued, %llu after the GPU, %llu at once; "
                             "%llu blocks waiting\n",
                             static_cast<unsigned long long>(queued),
                             static_cast<unsigned long long>(SotcStats::release_done.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::release_forced.exchange(0)),
                             static_cast<unsigned long long>(
                                 SotcStats::release_pending_blocks.load()));
            }
            if (SotcStats::kTexDirect) {
                ReportPrintf(report,
                             "SOTC TEX DIRECT: %llu uploads read by the GPU in the game's memory "
                             "(%llu MiB), %llu by copy\n",
                             static_cast<unsigned long long>(SotcStats::tex_direct_uploads.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::tex_direct_bytes.exchange(0) >> 20),
                             static_cast<unsigned long long>(SotcStats::tex_direct_fallbacks.exchange(0)));
                {
                    using SotcStats::tex_direct_why;
                    using SotcStats::tex_direct_why_bytes;
                    const auto c = [](std::atomic<uint64_t>& v) {
                        return static_cast<unsigned long long>(v.exchange(0));
                    };
                    const unsigned long long b0 = c(tex_direct_why_bytes[0]) >> 20,
                                             b1 = c(tex_direct_why_bytes[1]) >> 20,
                                             b2 = c(tex_direct_why_bytes[2]) >> 20,
                                             b3 = c(tex_direct_why_bytes[3]) >> 20,
                                             b4 = c(tex_direct_why_bytes[4]) >> 20;
                    ReportPrintf(report,
                                 "SOTC TEX DIRECT copies by reason: no run %llu (%llu MiB), outside %llu "
                                 "(%llu MiB), across chunks %llu (%llu MiB), not imported %llu (%llu "
                                 "MiB), alignment %llu (%llu MiB)\n",
                                 c(tex_direct_why[0]), b0, c(tex_direct_why[1]), b1,
                                 c(tex_direct_why[2]), b2, c(tex_direct_why[3]), b3,
                                 c(tex_direct_why[4]), b4);
                }
                if (SotcStats::kTexGather) {
                    ReportPrintf(report,
                                 "SOTC TEX GATHER: %llu uploads gathered by the GPU (%llu MiB, %llu "
                                 "regions)\n",
                                 static_cast<unsigned long long>(
                                     SotcStats::tex_gather_uploads.exchange(0)),
                                 static_cast<unsigned long long>(
                                     SotcStats::tex_gather_bytes.exchange(0) >> 20),
                                 static_cast<unsigned long long>(
                                     SotcStats::tex_gather_regions.exchange(0)));
                }
            }
            if (SotcStats::kRbAge) {
                const auto c0 = SotcStats::rb_age_count[0].exchange(0);
                const auto c1 = SotcStats::rb_age_count[1].exchange(0);
                const auto n0 = SotcStats::rb_age_ns[0].exchange(0);
                const auto n1 = SotcStats::rb_age_ns[1].exchange(0);
                ReportPrintf(report,
                             "SOTC RB AGE: data ready %llu (GPU wait %.1f ms), still written %llu "
                             "(GPU wait %.1f ms); clean guest reads %llu, stale %llu "
                             "(refreshed %llu)\n",
                             static_cast<unsigned long long>(c0), n0 / 1e6,
                             static_cast<unsigned long long>(c1), n1 / 1e6,
                             static_cast<unsigned long long>(
                                 SotcStats::clean_guest_reads.exchange(0)),
                             static_cast<unsigned long long>(
                                 SotcStats::stale_guest_reads.exchange(0)),
                             static_cast<unsigned long long>(
                                 SotcStats::stale_refreshes.exchange(0)));
            }
            if (const u64 ages = SotcStats::flip_age_count.exchange(0)) {
                ReportPrintf(report, "SOTC flip wait: %.1f ms average, %.1f ms worst (%llu flips)\n",
                             SotcStats::flip_age_ns.exchange(0) / 1e6 / ages,
                             SotcStats::flip_age_max_ns.exchange(0) / 1e6,
                             static_cast<unsigned long long>(ages));
            }
            if (const u64 grouped = SotcStats::rb_group_readbacks.exchange(0)) {
                ReportPrintf(report,
                             "SOTC RB GROUP: %llu readbacks brought along %llu ranges of the same "
                             "visibility program (%llu KiB)\n",
                             static_cast<unsigned long long>(grouped),
                             static_cast<unsigned long long>(SotcStats::rb_group_regions.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::rb_group_bytes.exchange(0) >> 10));
            }
            if (const u64 served = SotcStats::rb_safepoint_finishes.exchange(0)) {
                ReportPrintf(report, "SOTC RB SAFEPOINT: %llu readback finishes served inside long ops\n",
                             static_cast<unsigned long long>(served));
            }
            if (const u64 idle_flushes = SotcStats::idle_flushes.exchange(0)) {
                ReportPrintf(report, "SOTC IDLE FLUSH: %.0f submits/s when the draw thread ran dry\n",
                             idle_flushes / seconds);
            }
            // sotc: SOTC_GPU_TIMES (sotc_gpu_times.h): where the sampled frames' GPU time went.
            if (const auto gpu_times = Vulkan::SotcGpuTimes::Report(); !gpu_times.empty()) {
                ReportPrintf(report, "%s", gpu_times.c_str());
            }
            if (SotcStats::kTickWatch) {
                const u64 idle = SotcStats::gpu_idle_ns.exchange(0);
                const u64 busy = SotcStats::gpu_busy_ns.exchange(0);
                const u64 frames = std::max<u64>(SotcStats::gpu_busy_frames.exchange(0), 1);
                ReportPrintf(report,
                             "SOTC GPU BUSY: %.0f%% of the time with work queued (%.1f ms per "
                             "frame busy, %.1f idle)\n",
                             idle + busy ? 100.0 * busy / (idle + busy) : 0.0,
                             busy / 1e6 / frames, idle / 1e6 / frames);
                ReportPrintf(report,
                             "SOTC GPU IDLE BY: draw thread busy %.1f ms, command processor busy "
                             "%.1f ms, both idle (game) %.1f ms per frame\n",
                             SotcStats::gpu_idle_draw_ns.exchange(0) / 1e6 / frames,
                             SotcStats::gpu_idle_cp_ns.exchange(0) / 1e6 / frames,
                             SotcStats::gpu_idle_game_ns.exchange(0) / 1e6 / frames);
            }
            ReportPrintf(report,
                         "SOTC readback finish:%llu for bytes the guest asked, %llu binds, "
                         "%llu window, %llu hot; dirty retries %llu, hot dropped %llu, "
                         "requeued %llu\n",
                         static_cast<unsigned long long>(
                             SotcStats::readback_finish_asked.exchange(0)),
                         static_cast<unsigned long long>(
                             SotcStats::readback_finish_binds.exchange(0)),
                         static_cast<unsigned long long>(
                             SotcStats::readback_finish_window.exchange(0)),
                         static_cast<unsigned long long>(
                             SotcStats::readback_finish_hot.exchange(0)),
                         static_cast<unsigned long long>(
                             SotcStats::readback_dirty_retries.exchange(0)),
                         static_cast<unsigned long long>(
                             SotcStats::rb_dirty_hot_dropped.exchange(0)),
                         static_cast<unsigned long long>(SotcStats::rb_requeues.exchange(0)));
            if (const u64 pushes = SotcStats::rb_push.exchange(0)) {
                ReportPrintf(report,
                             "SOTC RB PUSH: %llu copies (%.0f KiB), %llu faults served, %llu stale, "
                             "%llu unused, %llu skipped, %llu unmaps waited for a copy\n",
                             static_cast<unsigned long long>(pushes),
                             SotcStats::rb_push_bytes.exchange(0) / 1024.0,
                             static_cast<unsigned long long>(SotcStats::rb_push_hits.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::rb_push_stale.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::rb_push_unused.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::rb_push_skipped.exchange(0)),
                             static_cast<unsigned long long>(
                                 SotcStats::rb_push_release_waits.exchange(0)));
                if (const u64 checked = SotcStats::rb_push_verify_bytes.exchange(0)) {
                    ReportPrintf(report, "SOTC RB PUSH VERIFY: %llu bytes compared, %llu differ\n",
                                 static_cast<unsigned long long>(checked),
                                 static_cast<unsigned long long>(
                                     SotcStats::rb_push_verify_differ.exchange(0)));
                }
            }
            if (const u64 streamed = SotcStats::rb_stream_windows.exchange(0)) {
                ReportPrintf(report, "SOTC readback stream windows: %llu\n",
                             static_cast<unsigned long long>(streamed));
            }
            static uint64_t last_images_new = 0;
            const uint64_t images_new = SotcStats::images_new.load();
            ReportPrintf(report,
                         "SOTC GC: %.1f ticks/frame, freed %.0f/s (%llu written back), images new "
                         "%.0f/s, cached %llu (%llu MB), reused slots %llu\n",
                         flips ? double(SotcStats::gc_ticks.exchange(0)) / flips : 0.0,
                         SotcStats::gc_freed.exchange(0) / seconds,
                         static_cast<unsigned long long>(SotcStats::gc_downloads.exchange(0)),
                         (images_new - last_images_new) / seconds,
                         static_cast<unsigned long long>(SotcStats::cached_images.load()),
                         static_cast<unsigned long long>(SotcStats::cached_image_bytes.load() >> 20),
                         static_cast<unsigned long long>(SotcStats::reuse_size_frees.exchange(0)));
            last_images_new = images_new;
            // sotc: SOTC_RB_NARROW: GPU-written pages that the wide readback window would have
            // downloaded and unprotected (and the GPU protected again), left protected instead.
            if (const uint64_t kib = SotcStats::rb_narrow_kib.load(std::memory_order_relaxed)) {
                ReportPrintf(report,
                             "SOTC RB narrow %llu KiB windows: %.0f KiB/s of GPU-written pages "
                             "left protected, %llu hot readbacks\n",
                             static_cast<unsigned long long>(kib),
                             SotcStats::rb_narrow_kept_bytes.exchange(0) / 1024.0 / seconds,
                             static_cast<unsigned long long>(
                                 SotcStats::rb_hot_entries.load(std::memory_order_relaxed)));
            }
            if (SotcStats::kBufHoistStats) { // sotc: test #50
                ReportPrintf(report,
                             "SOTC BUF HOIST: %llu uploads could move to the submission start "
                             "(%.1f MiB), %llu could not (%.1f MiB, range already used); while "
                             "binding 0x79704cba: %.1f MiB could, %.1f MiB could not\n",
                             static_cast<unsigned long long>(SotcStats::hoist_free_n.exchange(0)),
                             SotcStats::hoist_free_bytes.exchange(0) / 1048576.0,
                             static_cast<unsigned long long>(SotcStats::hoist_used_n.exchange(0)),
                             SotcStats::hoist_used_bytes.exchange(0) / 1048576.0,
                             SotcStats::hoist_free_79.exchange(0) / 1048576.0,
                             SotcStats::hoist_used_79.exchange(0) / 1048576.0);
                ReportPrintf(report,
                             "SOTC BUF GUARD (full): %.1f MiB pass; fail: %.1f MiB DMA shader in "
                             "flight, %.1f MiB used in this command buffer, %.1f MiB used in flight\n",
                             SotcStats::guard_pass_bytes.exchange(0) / 1048576.0,
                             SotcStats::guard_dma_bytes.exchange(0) / 1048576.0,
                             SotcStats::guard_current_bytes.exchange(0) / 1048576.0,
                             SotcStats::guard_inflight_bytes.exchange(0) / 1048576.0);
            }
            if (SotcStats::kUploadPrepass) { // sotc: test #49
                ReportPrintf(report,
                             "SOTC UPLOAD PREPASS: %llu texture uploads before the frame (%.1f MiB); "
                             "in the frame: %llu image already used, %llu source not on the host\n",
                             static_cast<unsigned long long>(SotcStats::prepass_uploads.exchange(0)),
                             SotcStats::prepass_bytes.exchange(0) / 1048576.0,
                             static_cast<unsigned long long>(SotcStats::prepass_used.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::prepass_source.exchange(0)));
            }
            if (SotcStats::kIndirectMergeStats) { // sotc: test #48
                ReportPrintf(report,
                             "SOTC INDIRECT MERGE: %llu GPU-argument draws, %llu could join the "
                             "previous (longest run %llu); not: pipeline %llu, bindings %llu, state "
                             "%llu, args not contiguous %llu, count/multi %llu\n",
                             static_cast<unsigned long long>(SotcStats::imerge_total.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::imerge_ok.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::imerge_longest.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::imerge_pipeline.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::imerge_bind.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::imerge_state.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::imerge_args.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::imerge_count.exchange(0)));
            }
            if (SotcStats::kFastBind) {
                const uint64_t eligible = SotcStats::fast_bind_eligible.exchange(0);
                const uint64_t hits = SotcStats::fast_bind_hits.exchange(0);
                std::fprintf(stderr, "SOTC FASTBIND hits %llu/%llu (%.1f%%)\n",
                             static_cast<unsigned long long>(hits),
                             static_cast<unsigned long long>(eligible),
                             100.0 * double(hits) / double(std::max<u64>(eligible, 1)));
            }
            if (const uint64_t list_runs = SotcStats::lists_runs.exchange(0)) {
                // sotc: BbToggle::InstanceLists
                ReportPrintf(report,
                             "SOTC LISTS: %llu draws in %llu operations and %llu draw calls; one "
                             "by one: %llu draws with GPU arguments, %llu runs with the pipeline "
                             "not built yet, %llu runs of a pipeline without list\n",
                             static_cast<unsigned long long>(SotcStats::lists_draws.exchange(0)),
                             static_cast<unsigned long long>(list_runs),
                             static_cast<unsigned long long>(SotcStats::lists_calls.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::lists_split.exchange(0)),
                             static_cast<unsigned long long>(
                                 SotcStats::lists_not_built.exchange(0)),
                             static_cast<unsigned long long>(
                                 SotcStats::lists_ineligible.exchange(0)));
            }
            if (const uint64_t sweeps = SotcStats::dma_sweeps.exchange(0)) {
                const uint64_t ranges = SotcStats::dma_sweep_ranges.exchange(0);
                const uint64_t uploading = SotcStats::dma_sweep_uploading.exchange(0);
                const uint64_t runs = SotcStats::dma_sweep_runs.exchange(0);
                const uint64_t sweep_ns = SotcStats::dma_sweep_ns.exchange(0);
                const uint64_t idle_ns = SotcStats::dma_sweep_idle_ns.exchange(0);
                ReportPrintf(report,
                             "SOTC DMA sweeps %.0f/s, %.1f ranges each (%.1f runs), %.0f/s "
                             "uploading; %.1f ms/s (%.1f in sweeps that uploaded nothing)\n",
                             sweeps / seconds, double(ranges) / sweeps, double(runs) / sweeps,
                             uploading / seconds, sweep_ns / 1e6 / seconds,
                             idle_ns / 1e6 / seconds);
            }
            if (const uint64_t images = SotcStats::census_count.load(std::memory_order_relaxed)) {
                const auto mib = [](const std::atomic<uint64_t>& v) {
                    return static_cast<unsigned long long>(v.load(std::memory_order_relaxed) >> 20);
                };
                ReportPrintf(report,
                             "SOTC IMAGES %llu: gpu-written tiled %llu MiB, linear %llu MiB; "
                             "sampled streamed %llu MiB, other %llu MiB; below base mip %llu MiB, "
                             "below min_lod %llu MiB; live %llu MiB\n",
                             static_cast<unsigned long long>(images), mib(SotcStats::census_gpu_tiled),
                             mib(SotcStats::census_gpu_linear), mib(SotcStats::census_streamed),
                             mib(SotcStats::census_other), mib(SotcStats::census_below_base),
                             mib(SotcStats::census_below_minlod), mib(SotcStats::census_live));
                // sotc: mip-tail images (SOTC_MIP_TAIL): what they hold and leave out, what the
                // full-chain candidates would save, and the decisions since the last line.
                const auto take = [](std::atomic<uint64_t>& v) {
                    return static_cast<unsigned long long>(v.exchange(0));
                };
                ReportPrintf(
                    report,
                    "SOTC MIPTAIL rebased %llu MiB in %llu (dropped %llu MiB guest), projected "
                    "%llu MiB (hwcnt %llu); created %llu, reuse-full %llu, skip gpu %llu "
                    "live-full %llu layout %llu, writer-freed %llu, dedup-freed %llu, "
                    "maybe-dirty %llu, VIOLATIONS %llu\n",
                    mib(SotcStats::census_rebased),
                    static_cast<unsigned long long>(
                        SotcStats::census_rebased_count.load(std::memory_order_relaxed)),
                    mib(SotcStats::census_dropped), mib(SotcStats::census_projected),
                    mib(SotcStats::census_projected_hwcnt), take(SotcStats::rebase_created),
                    take(SotcStats::rebase_reuse_full), take(SotcStats::rebase_skip_gpu),
                    take(SotcStats::rebase_skip_live_full), take(SotcStats::rebase_skip_layout),
                    take(SotcStats::rebase_writer_freed), take(SotcStats::rebase_dedup_freed),
                    take(SotcStats::rebase_maybe_dirty),
                    static_cast<unsigned long long>(
                        SotcStats::rebase_violations.load(std::memory_order_relaxed)));
            }
            const uint64_t grace_marks = SotcStats::fault_grace_marks.exchange(0);
            const uint64_t grace_caps = SotcStats::fault_grace_cap_hits.exchange(0);
            const uint64_t grace_bytes = SotcStats::fault_grace_hot_upload_bytes.exchange(0);
            const uint64_t reg_spins = SotcStats::stack_reg_spins.exchange(0);
            const uint64_t carves = runtime_memory_carve_splits();
            {
                // sotc: the guest memory table's writers (maps, unmaps, protection changes)
                uint64_t writes = 0;
                double wait_ms = 0, hold_ms = 0, worst_ms = 0;
                runtime_memory_lock_stats(&writes, &wait_ms, &hold_ms, &worst_ms);
                double worst_hold_ms = 0, read_wait_ms = 0, split_ms = 0, split_worst_ms = 0,
                       other_ms = 0;
                uint64_t read_waits = 0, split_mib = 0, split_runs = 0;
                runtime_memory_lock_stats2(&worst_hold_ms, &read_waits, &read_wait_ms);
                runtime_memory_carve_stats(&split_mib, &split_runs, &split_ms, &split_worst_ms,
                                           &other_ms);
                if (writes) {
                    ReportPrintf(report,
                                 "SOTC memory lock: %llu writes, writers waited %.1f ms (worst "
                                 "%.1f), held %.1f ms (worst %.1f); readers waited %llu times, "
                                 "%.1f ms; view splits remapped %llu MiB, %llu protection runs, "
                                 "%.1f ms (worst %.1f), other carves %.1f ms\n",
                                 static_cast<unsigned long long>(writes), wait_ms, worst_ms,
                                 hold_ms, worst_hold_ms,
                                 static_cast<unsigned long long>(read_waits), read_wait_ms,
                                 static_cast<unsigned long long>(split_mib),
                                 static_cast<unsigned long long>(split_runs), split_ms,
                                 split_worst_ms, other_ms);
                    char readers[512], writers[512];
                    runtime_memory_lock_sites(readers, writers, sizeof(readers));
                    uint64_t misses = 0, stale = 0;
                    uint64_t fast = 0;
                    runtime_memory_cache_stats(&misses, &stale, &fast);
                    ReportPrintf(report,
                                 "SOTC memory lock sites: readers waited in %s; held in %s; "
                                 "region cache misses %llu, stale %llu, read without the lock "
                                 "%llu, clamps past the mapping without the lock %llu\n",
                                 readers[0] ? readers : "-", writers[0] ? writers : "-",
                                 static_cast<unsigned long long>(misses),
                                 static_cast<unsigned long long>(stale),
                                 static_cast<unsigned long long>(fast),
                                 static_cast<unsigned long long>(runtime_memory_clamp_gap_hits()));
                }
            }
            if (const uint64_t deferred = SotcStats::upload_deferred.exchange(0)) {
                // sotc: first texture uploads put off by the per-frame budget (texture_cache.cpp)
                ReportPrintf(report,
                             "SOTC upload budget: %llu first uploads put off (%llu MiB), %llu "
                             "images filled with zeros meanwhile\n",
                             static_cast<unsigned long long>(deferred),
                             static_cast<unsigned long long>(
                                 SotcStats::upload_deferred_bytes.exchange(0) >> 20),
                             static_cast<unsigned long long>(
                                 SotcStats::upload_zero_filled.exchange(0)));
            }
            if (const uint64_t guard_ns = SotcStats::heap_guard_ns.exchange(0)) {
                // sotc: the BPE heap guard's free-tree walks (bpe_heap_guard.cpp), this window
                ReportPrintf(report,
                             "SOTC heap guard walks: %.1f ms (slowest %.1f ms: %llu free blocks "
                             "from %llu visits); repeats skipped %llu; writes vouched by the "
                             "previous guard %llu\n",
                             guard_ns / 1e6, SotcStats::heap_guard_worst_ns.exchange(0) / 1e6,
                             static_cast<unsigned long long>(
                                 SotcStats::heap_guard_worst_blocks.exchange(0)),
                             static_cast<unsigned long long>(
                                 SotcStats::heap_guard_worst_adds.exchange(0)),
                             static_cast<unsigned long long>(
                                 SotcStats::heap_guard_repeats.exchange(0)),
                             static_cast<unsigned long long>(
                                 SotcStats::heap_guard_stale_hits.exchange(0)));
            }
            {
                auto x = [](std::atomic<uint64_t>& v) {
                    return static_cast<unsigned long long>(v.exchange(0));
                };
                ReportPrintf(report,
                             "SOTC guard diag: builds world %llu batch %llu; cover miss %llu %llu %llu %llu; "
                             "find ok %llu why %llu %llu %llu %llu %llu %llu; pieces ok %llu bad %llu out %llu fence-in %llu chain %llu\n",
                             x(SotcStats::hg_build_path[0]), x(SotcStats::hg_build_path[1]),
                             x(SotcStats::hg_cover_why[0]), x(SotcStats::hg_cover_why[1]),
                             x(SotcStats::hg_cover_why[2]), x(SotcStats::hg_cover_why[3]),
                             x(SotcStats::hg_find_why[0]), x(SotcStats::hg_find_why[1]),
                             x(SotcStats::hg_find_why[2]), x(SotcStats::hg_find_why[3]),
                             x(SotcStats::hg_find_why[4]), x(SotcStats::hg_find_why[5]),
                             x(SotcStats::hg_find_why[6]), x(SotcStats::hg_piece[0]), x(SotcStats::hg_piece[1]),
                             x(SotcStats::hg_piece[2]), x(SotcStats::hg_piece[3]),
                             x(SotcStats::hg_piece[4]));
            }
            if (grace_marks || grace_caps || grace_bytes || reg_spins || carves) {
                ReportPrintf(report,
                             "SOTC fault grace: marks %llu, cap hits %llu, hot uploads %llu KiB; "
                             "stack registry spins %llu; live view splits %llu\n",
                             static_cast<unsigned long long>(grace_marks),
                             static_cast<unsigned long long>(grace_caps),
                             static_cast<unsigned long long>(grace_bytes >> 10),
                             static_cast<unsigned long long>(reg_spins),
                             static_cast<unsigned long long>(carves));
            }
            const uint64_t repairs = SotcStats::desync_repairs.exchange(0);
            const uint64_t legit = SotcStats::desync_legit.exchange(0);
            if (repairs || legit) {
                ReportPrintf(report,
                             "SOTC page tracking desync repairs %llu (repeated faults left alone "
                             "%llu)\n",
                             static_cast<unsigned long long>(repairs),
                             static_cast<unsigned long long>(legit));
            }
            // sotc: video memory against the budget the texture cache collects for; emergency
            // collections mean an allocation already failed (6 GB cards in large areas).
            if (const uint64_t budget = SotcStats::vram_budget.load(std::memory_order_relaxed)) {
                ReportPrintf(report,
                             "SOTC VRAM %llu/%llu MiB (VMA blocks %llu MiB holding %llu MiB, "
                             "buffer arenas %llu MiB, images %llu MiB in "
                             "%llu; GC freed %llu, kept tiled %llu), emergency collections %llu\n",
                             static_cast<unsigned long long>(
                                 SotcStats::vram_used.load(std::memory_order_relaxed) >> 20),
                             static_cast<unsigned long long>(budget >> 20),
                             static_cast<unsigned long long>(
                                 SotcStats::vma_block_bytes.load(std::memory_order_relaxed) >> 20),
                             static_cast<unsigned long long>(
                                 SotcStats::vma_allocation_bytes.load(std::memory_order_relaxed) >>
                                 20),
                             static_cast<unsigned long long>(
                                 SotcStats::arena_bytes.load(std::memory_order_relaxed) >> 20),
                             static_cast<unsigned long long>(
                                 SotcStats::image_bytes.load(std::memory_order_relaxed) >> 20),
                             static_cast<unsigned long long>(
                                 SotcStats::image_count.load(std::memory_order_relaxed)),
                             static_cast<unsigned long long>(SotcStats::gc_freed.exchange(0)),
                             static_cast<unsigned long long>(SotcStats::gc_kept_tiled.exchange(0)),
                             static_cast<unsigned long long>(
                                 SotcStats::vram_emergency.exchange(0)));
            }
            // sotc: write-fault readbacks whose pages were still GPU-modified (totals).
            if (const uint64_t pending = SotcStats::write_fault_gpu_pending.load(),
                stale = SotcStats::write_fault_stale_gpu.load();
                pending || stale) {
                std::fprintf(stderr,
                             "SOTC write faults over GPU data: left protected %llu, stale page "
                             "bits cleared %llu\n",
                             static_cast<unsigned long long>(pending),
                             static_cast<unsigned long long>(stale));
            }
            // sotc: cold buffer arena memory given back (BufferCache::MaybeEvictCold), totals.
            if (const uint64_t runs = SotcStats::arena_evict_runs.load(std::memory_order_relaxed)) {
                std::fprintf(
                    stderr,
                    "SOTC ARENA evicted %llu MiB in %llu runs (%.1f ms, compare %.1f ms), rebound %llu MiB, "
                    "faulted back %llu MiB, kept unequal %llu MiB\n",
                    static_cast<unsigned long long>(
                        SotcStats::arena_evicted.load(std::memory_order_relaxed) >> 20),
                    static_cast<unsigned long long>(runs),
                    SotcStats::arena_evict_ns.load(std::memory_order_relaxed) / 1e6,
                    SotcStats::arena_compare_ns.load(std::memory_order_relaxed) / 1e6,
                    static_cast<unsigned long long>(
                        SotcStats::arena_rebound.load(std::memory_order_relaxed) >> 20),
                    static_cast<unsigned long long>(
                        SotcStats::arena_pinned.load(std::memory_order_relaxed) >> 20),
                    static_cast<unsigned long long>(
                        SotcStats::arena_evict_mismatch.load(std::memory_order_relaxed) >> 20));
            }
            if (const uint64_t waits = SotcStats::cp_waits.exchange(0)) {
                ReportPrintf(report, "SOTC CP waits for the draw thread %.0f/s\n", waits / seconds);
            }
            if (flips) {
                const double idle_ms = SotcStats::draw_idle_ns.exchange(0) / 1e6;
                const double parse_ms = SotcStats::cp_parse_ns.exchange(0) / 1e6;
                std::fprintf(stderr, "SOTC threads per frame: draw busy %.2f ms, command parse %.2f ms\n",
                             (seconds * 1000.0 - idle_ms) / flips, parse_ms / flips);
            }
            Vulkan::DrawPhase::ReplayReport(); // sotc: SOTC_DRAW_REPLAY_PROBE (no-op otherwise)
            if (SotcStats::kDrawSplit && split_frames && split_tick0) {
                const double ns = double(SotcStats::NowNs() - split_ns0);
                const double ticks_per_ms =
                    ns > 0 ? (SotcStats::Ticks() - split_tick0) / (ns / 1e6) : 1.0;
                const auto line = [&](const uint64_t* v, double frames) {
                    using namespace SotcStats;
                    const auto ms = [&](int c) { return v[c] / ticks_per_ms / frames; };
                    constexpr int threads = SplitParts; // the thread columns follow the parts
                    char text[2560];
                    std::snprintf(
                        text, sizeof(text),
                        "draw cpu %.1f ms (idle spin %.1f; idle %.1f), cp cpu %.1f, recorder cpu "
                        "%.1f; ops draw %.1f, indirect %.1f, dispatch %.1f, func %.1f, commands "
                        "%.1f; bind %.1f [buffers %.1f (clamp %.1f, obtain %.1f), textures %.1f "
                        "(desc %.1f, find %.1f, view %.1f [lock %.1f, track %.1f, make %.1f]), dma %.1f]; texture uploads "
                        "%.1f [hash %.1f, staging %.1f, copy %.1f (%.1f MB in %.0f copies, %.0f of "
                        "2 MB+, %.0f page faults), detile %.1f, record %.1f]; guest readbacks "
                        "on the draw thread [begin %.1f (submit %.1f), apply %.1f (dirty reread "
                        "%.1f), %.1f handed back]; "
                        "draw waits gpu "
                        "%.1f, submit %.1f, recorder %.1f, frame %.1f; queue max %llu; guest "
                        "readback waits %.1f [queue %.1f, submit %.1f, gpu %.1f, finish %.1f]",
                        ms(threads + SplitThreadDraw), ms(SplitIdleSpin), ms(SplitIdle),
                        ms(threads + SplitThreadCp), ms(threads + SplitThreadRecorder),
                        ms(SplitDraw), ms(SplitIndirect), ms(SplitDispatch), ms(SplitFunc),
                        ms(SplitCommands), ms(SplitBind), ms(SplitBindBuffers),
                        ms(SplitBufClamp), ms(SplitBufObtain), ms(SplitBindTextures),
                        ms(SplitTexDesc), ms(SplitTexFind), ms(SplitTexView), ms(SplitTexLock),
                        ms(SplitTexTrack), ms(SplitTexMakeView), ms(SplitBindDma),
                        ms(SplitTexRefresh),
                        ms(SplitTexHash), ms(SplitTexStaging), ms(SplitTexCopy),
                        v[SplitTexBytes] / 1048576.0 / frames, v[SplitTexCopies] / frames,
                        v[SplitTexBig] / frames, v[SplitTexFaults] / frames,
                        ms(SplitTexDetile), ms(SplitTexRecord), ms(SplitRbBegin),
                        ms(SplitRbBeginFlush), ms(SplitRbApply), ms(SplitRbDirty),
                        v[SplitRbRetries] / frames, ms(SplitWaitGpu),
                        ms(SplitWaitSubmit), ms(SplitWaitRecorder), ms(SplitWaitFrame),
                        static_cast<unsigned long long>(v[kSplitQueue]), v[SplitRbCount] / frames,
                        ms(SplitRbQueue), ms(SplitRbSubmit), ms(SplitRbGpu), ms(SplitRbFinish));
                    return std::string{text};
                };
                std::fprintf(stderr, "SOTC DRAW SPLIT per frame (%u frames): %s\n", split_frames,
                             line(split_sum, split_frames).c_str());
                for (const auto& slow_line : slow_ops_lines) {
                    std::fprintf(stderr, "%s\n", slow_line.c_str());
                }
                slow_ops_lines.clear();
                std::fprintf(stderr, "SOTC DRAW SPLIT worst frame %.1f ms: %s\n", split_worst_ms,
                             line(split_worst, 1.0).c_str());
                if (split_slow_frames) {
                    std::fprintf(stderr, "SOTC DRAW SPLIT frames > 40 ms: %u, per frame: %s\n",
                                 split_slow_frames, line(split_slow, split_slow_frames).c_str());
                }
            }
            split_frames = 0;
            split_slow_frames = 0;
            split_worst_ms = 0.0;
            std::fill(std::begin(split_sum), std::end(split_sum), 0);
            std::fill(std::begin(split_worst), std::end(split_worst), 0);
            std::fill(std::begin(split_slow), std::end(split_slow), 0);
            if (const uint64_t faults =
                    SotcStats::srt_walker_faults.load(std::memory_order_relaxed)) {
                std::fprintf(stderr, "SOTC SRT walker loads that read zero: %llu\n",
                             static_cast<unsigned long long>(faults));
            }
            // sotc: compute pipelines built by workers (SOTC_ASYNC_COMPUTE), totals.
            if (const uint64_t built =
                    SotcStats::async_compute_built.load(std::memory_order_relaxed)) {
                std::fprintf(
                    stderr,
                    "SOTC ASYNC COMPUTE built %llu (%.0f ms on workers), recorder waited %llu "
                    "times (%.0f ms)\n",
                    static_cast<unsigned long long>(built),
                    SotcStats::async_compute_build_ns.load(std::memory_order_relaxed) / 1e6,
                    static_cast<unsigned long long>(
                        SotcStats::async_compute_waits.load(std::memory_order_relaxed)),
                    SotcStats::async_compute_wait_ns.load(std::memory_order_relaxed) / 1e6);
            }
            // sotc: graphics shaders translated by workers (SOTC_ASYNC_TRANSLATE), totals.
            if (const uint64_t built =
                    SotcStats::async_translate_built.load(std::memory_order_relaxed)) {
                std::fprintf(stderr,
                             "SOTC ASYNC TRANSLATE %llu stages (%.0f ms on workers), %llu draws "
                             "skipped, %llu stale; compute built by the recorder %llu\n",
                             static_cast<unsigned long long>(built),
                             SotcStats::async_translate_ns.load(std::memory_order_relaxed) / 1e6,
                             static_cast<unsigned long long>(
                                 SotcStats::async_translate_skips.load(std::memory_order_relaxed)),
                             static_cast<unsigned long long>(
                                 SotcStats::async_translate_stale.load(std::memory_order_relaxed)),
                             static_cast<unsigned long long>(SotcStats::async_compute_self_built.load(
                                 std::memory_order_relaxed)));
            }
            // sotc: compute shaders translated ahead (SOTC_COMPUTE_PREFETCH), totals.
            if (const uint64_t queued =
                    SotcStats::prefetch_queued.load(std::memory_order_relaxed)) {
                std::fprintf(stderr,
                             "SOTC COMPUTE PREFETCH %llu queued: %llu ready, %llu waited (%.0f "
                             "ms), %llu taken back\n",
                             static_cast<unsigned long long>(queued),
                             static_cast<unsigned long long>(
                                 SotcStats::prefetch_ready.load(std::memory_order_relaxed)),
                             static_cast<unsigned long long>(
                                 SotcStats::prefetch_waited.load(std::memory_order_relaxed)),
                             SotcStats::prefetch_wait_ns.load(std::memory_order_relaxed) / 1e6,
                             static_cast<unsigned long long>(
                                 SotcStats::prefetch_taken_back.load(std::memory_order_relaxed)));
            }
            const bool cmd_stats = SotcStats::kCmdStats; // sotc: as the counters (sotc_stats.h)
            if (cmd_stats && flips) {
                double k[6];
                for (int i = 0; i < 6; ++i) {
                    k[i] = double(SotcStats::cmd_kinds[i].exchange(0)) / flips;
                }
                ReportPrintf(report,
                             "SOTC cmds/frame: draw %.0f, indirect %.0f gpu-args + %.0f cpu-args "
                             "(%.0f empty), dispatch %.0f, dispatch-indirect %.0f\n",
                             k[0], k[1], k[2], k[3], k[4], k[5]);
                ReportPrintf(report,
                             "SOTC faults/s: guest writes %.0f, walker loads %.0f, CP reads %.0f\n",
                             SotcStats::fault_writes.exchange(0) / seconds,
                             SotcStats::fault_walker.exchange(0) / seconds,
                             SotcStats::fault_gpu_reads.exchange(0) / seconds);
                ReportPrintf(report,
                             "SOTC per frame: uploads %.0f (%.0f KB), render pass breaks %.0f\n",
                             double(SotcStats::uploads.exchange(0)) / flips,
                             double(SotcStats::upload_bytes.exchange(0)) / 1024.0 / flips,
                             double(SotcStats::render_breaks.exchange(0)) / flips);
                std::fprintf(stderr,
                             "SOTC sys/frame: protects %.0f (%.0f writable, %.0f KB), "
                             "texture cache locks %.0f (%.0f contended, %.3f ms waiting), vk allocs %.1f, frees %.1f; protects from images %.0f, "
                             "buffers %.0f; invalidated KB: map %.0f, mprotect %.0f, hle %.0f, "
                             "all %.0f\n",
                             double(SotcStats::sys_protects.exchange(0)) / flips,
                             double(SotcStats::sys_unprotects.exchange(0)) / flips,
                             double(SotcStats::sys_protect_bytes.exchange(0)) / 1024.0 / flips,
                             double(SotcStats::sys_tc_locks.exchange(0)) / flips,
                             double(SotcStats::sys_tc_contended.exchange(0)) / flips,
                             SotcStats::sys_tc_wait_ns.exchange(0) / 1e6 / flips,
                             double(SotcStats::sys_vk_allocs.exchange(0)) / flips,
                             double(SotcStats::sys_vk_frees.exchange(0)) / flips,
                             double(SotcStats::sys_protect_src[0].exchange(0)) / flips,
                             double(SotcStats::sys_protect_src[1].exchange(0)) / flips,
                             SotcStats::inv_map.exchange(0) / 1024.0 / flips,
                             SotcStats::inv_protect.exchange(0) / 1024.0 / flips,
                             SotcStats::inv_hle.exchange(0) / 1024.0 / flips,
                             SotcStats::inv_buffer.exchange(0) / 1024.0 / flips);
            }
            flips = 0;
            // The flip thread does not wait for the log: one stderr write took 7-10 ms (bench log
            // file, Radeon RX 6650 XT session), ~15 of them a frame of 80-100 ms every 5 s.
            // sotc: thread creation can fail when Windows is out of commit (std::system_error from
            // __libcpp_thread_create, uncaught: the game died here after 2 h 49 min, 19 Nov). The
            // report is diagnostics only: write it here instead, and never let it throw.
            try {
                std::thread([text = report, mem_line_due] {
                    std::fwrite(text.data(), 1, text.size(), stderr);
                    if (mem_line_due) {
                        if (const std::string mem = BbMemReport::Line(); !mem.empty()) {
                            std::fprintf(stderr, "SOTC MEM %s\n", mem.c_str());
                        }
                    }
                }).detach();
            } catch (...) {
                try {
                    std::fwrite(report.data(), 1, report.size(), stderr);
                } catch (...) {
                }
            }
            window_start = now;
        }
    }

    // Update flip status.
    auto* port = req.port;
    {
        std::unique_lock lock{port->port_mutex};
        auto& flip_status = port->flip_status;
        flip_status.count++;
        flip_status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
        flip_status.tsc = Libraries::Kernel::sceKernelReadTsc();
        flip_status.flip_arg = req.flip_arg;
        flip_status.current_buffer = req.index;
        if (req.eop) {
            --flip_status.gc_queue_num;
        }
        --flip_status.flip_pending_num;
    }

    // Trigger flip events for the port.
    for (auto event : port->flip_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->TriggerEvent(
                static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                Kernel::OrbisKernelEvent::Filter::VideoOut,
                reinterpret_cast<void*>(static_cast<u64>(OrbisVideoOutInternalEventId::Flip) |
                                        (req.flip_arg << 16)));
        }
    }

    // Reset prev flip label
    if (!EarlyVoLabel() && port->prev_index != -1) {
        port->buffer_labels[port->prev_index] = 0;
        port->SignalVoLabel();
    }
    // save to prev buf index
    port->prev_index = req.index;
}

void VideoOutDriver::DrawBlankFrame() {
    RunPresentJob(
        [] {
            const auto empty_frame = presenter->PrepareBlankFrame(true);
            presenter->Present(empty_frame, false, false);
        },
        true);
}

void VideoOutDriver::DrawLastFrame() {
    RunPresentJob(
        [] {
            const auto frame = presenter->PrepareLastFrame();
            if (frame != nullptr) {
                presenter->Present(frame, true);
            }
        },
        true);
}

bool VideoOutDriver::SubmitFlip(VideoOutPort* port, s32 index, s64 flip_arg,
                                bool is_eop /*= false*/) {
    {
        std::unique_lock lock{port->port_mutex};
        if (index != -1 && port->flip_status.flip_pending_num > 16) {
            LOG_ERROR(Lib_VideoOut, "Flip queue is full");
            return false;
        }

        if (is_eop) {
            ++port->flip_status.gc_queue_num;
        }
        ++port->flip_status.flip_pending_num; // integral GPU and CPU pending flips counter
        port->flip_status.submit_tsc = Libraries::Kernel::sceKernelReadTsc();
    }

    if (!is_eop) {
        // Non EOP flips can arrive from any thread so ask GPU thread to perform them
        liverpool->SendOrderedCommand(
            [=, this]() { SubmitFlipInternal(port, index, flip_arg, is_eop); }, 4);
    } else {
        SubmitFlipInternal(port, index, flip_arg, is_eop);
    }

    return true;
}

void VideoOutDriver::SubmitFlipInternal(VideoOutPort* port, s32 index, s64 flip_arg, bool is_eop) {
    Vulkan::Frame* frame;
    if (index == -1) {
        frame = presenter->PrepareBlankFrame(false);
    } else {
        const auto& buffer = port->buffer_slots[index];
        ASSERT_MSG(buffer.group_index >= 0, "Trying to flip an unregistered buffer!");
        const auto& group = port->groups[buffer.group_index];
        // sotc: the game configures the output mode as BT.2020 PQ and then as Any, so the
        // buffer format decides (A2R10G10B10 BT.2020 PQ when its HDR option is on).
        port->is_hdr = group.attrib.pixel_format == PixelFormat::A2R10G10B10Bt2020Pq;
        frame = presenter->PrepareFrame(group, buffer.address_left);
    }

    // sotc: the buffer shown before this flip is free once the copy of this one is recorded:
    // PrepareFrame read it on the GPU timeline, ahead of anything the game renders into the old
    // buffer next. Upstream frees it only when the present thread takes this flip on a vblank
    // tick, and the command processor waits for that in the VO label wait at the start of the
    // next frame.
    if (EarlyVoLabel()) {
        if (port->submit_prev_index != -1) {
            port->buffer_labels[port->submit_prev_index] = 0;
            port->SignalVoLabel();
        }
        port->submit_prev_index = index;
    }

    const auto arrival = std::chrono::steady_clock::now();
    // sotc: at most SOTC_FLIP_QUEUE (default 1) flips wait for the present thread. The early label
    // above lets the game run ahead of a frame limit, so the waiting flips filled the whole frame
    // pool, which follows the swapchain: with its 8 images every frame was shown 8 frames late
    // (measured 266 ms at the 30 FPS cap, issue #128, from 0.70-opt12). The command processor waits
    // here instead, as the game does on the PS4. Not while a present is stuck (NVIDIA blocks one up
    // to ~140 ms every ~11 s): the deep pool is there to bridge that without a hitch; the backlog
    // is gone a few frames later. 0: no limit, as before.
    static const size_t flip_queue = [] {
        const char* v = std::getenv("SOTC_FLIP_QUEUE");
        return v && v[0] ? size_t(std::strtoul(v, nullptr, 10)) : size_t{1};
    }();
    std::unique_lock lock{mutex};
    if (flip_queue != 0 && requests.size() >= flip_queue) {
        constexpr u64 stuck_ns = 20'000'000;
        const auto give_up = arrival + std::chrono::milliseconds(200); // paused, or shutting down
        while (requests.size() >= flip_queue && std::chrono::steady_clock::now() < give_up) {
            const u64 since = present_since_ns.load(std::memory_order_relaxed);
            if (since != 0 && SotcStats::NowNs() - since > stuck_ns) {
                break;
            }
            flip_taken_cv.wait_for(lock, std::chrono::milliseconds(2));
        }
    }
    requests.push({
        .frame = frame,
        .port = port,
        .flip_arg = flip_arg,
        .index = index,
        .eop = is_eop,
        .arrival = arrival,
    });
}

void VideoOutDriver::PresentThread(std::stop_token token) {
    const std::chrono::nanoseconds vblank_period(1000000000 /
                                                 EmulatorSettings.GetVblankFrequency());

    // sotc: take flips on a finer grid than the vblank. With flips only at vblank boundaries, a
    // frame that misses one waits for the next: at 120 Hz every frame time is a multiple of
    // 8.33 ms, and a scene hovering around 10 ms shows as 8/17/8 ms judder. So the thread ticks
    // SOTC_FLIP_SUBTICKS (default 8) times per vblank and may flip on any tick, while the guest
    // still sees vblanks at BB_VBLANK_HZ (raising BB_VBLANK_HZ wakes the guest more and slows it).
    static const u32 flip_subticks = [] {
        const char* v = std::getenv("SOTC_FLIP_SUBTICKS");
        const long n = v ? std::strtol(v, nullptr, 10) : 8;
        return u32(std::clamp(n, 1l, 16l));
    }();
    const std::chrono::nanoseconds tick_period = vblank_period / flip_subticks;

    Common::SetCurrentThreadName("shadPS4:PresentThread");
    Common::SetCurrentThreadRealtime(tick_period);

    Common::AccurateTimer timer{tick_period};
    u32 subtick = 0;

    // sotc: the flip rate is the minimum interval between two flips, counted from the last flip,
    // as on the console: a 30 FPS frame that misses its vblank is shown one vblank later (50 ms).
    // Taking requests only on vblanks where count % (rate + 1) == 0 made it wait for the next
    // even vblank instead: 66.7 ms, the game dropping from 30 to 15 FPS at every late frame. The
    // interval is in 60 Hz vblanks, scaled to BB_VBLANK_HZ, so a faster vblank only shortens the
    // wait of a late frame. Rate 0 (60 FPS, the fps60 mode) still flips at every vblank.
    // SOTC_FLIP_PACING=0 restores the parity rule.
    static const bool flip_pacing = [] {
        const char* v = std::getenv("SOTC_FLIP_PACING");
        return !v || v[0] != '0';
    }();
    const u64 vblanks_per_60hz = std::max<u64>(1, EmulatorSettings.GetVblankFrequency() / 60);
    // sotc: SOTC_FPS_LIMIT=<fps> (the launcher's 60 FPS mode) limits the uncapped game to at least
    // vblank_hz / fps vblanks between flips; a late frame still goes out at the next vblank (at
    // 120 Hz a 20 ms frame shows at 25 ms, not at 33 ms as with 60 Hz vblanks).
    // The in-game menu changes it while playing (SotcFpsCap::limit_fps: 60 or unlimited).
    const auto vblanks_for = [](long fps) {
        return fps > 0 ? std::max<u64>(1, EmulatorSettings.GetVblankFrequency() / u64(fps)) : u64{0};
    };
    const u64 start_limit_vblanks = [&] {
        const char* v = std::getenv("SOTC_FPS_LIMIT");
        return vblanks_for(v ? std::strtol(v, nullptr, 10) : 0);
    }();
    u64 last_flip_vblank = 0;
    bool flipped = false;

    // sotc: the uncapped game paces itself on flip completions. The vblank grid snapped every
    // flip to 8.33 ms multiples: a scene hovering around 10 ms shows as alternating 8/17 ms
    // frames (the judder of heavy scenes). Instead, pace flips at the game's own production
    // rate: release a flip at last flip + EMA of the submit intervals, so release stays smooth
    // when submits arrive in bursts, and never hold one past submit + a vblank period, which is
    // the worst the grid did. SOTC_FLIP_PACER=0 starts on the vblank grid, and F6 switches
    // while playing (SotcFpsCap::flip_pacer, bbport_overlay.cpp).
    auto last_flip_time = std::chrono::steady_clock::now();
    auto prev_arrival = last_flip_time;
    std::chrono::nanoseconds arrival_ema = vblank_period;
    // sotc: the FPS limit (the launcher's 60 FPS mode) paced the same way. It took a flip only
    // once limit_vblanks vblanks had passed, so a frame slower than the limit waited for the next
    // 8.33 ms boundary: at 40-55 FPS the frames alternated 16.7 / 25 ms. With the pacer a flip
    // goes out as soon as it is due on its own timeline (limit_next), at subtick resolution;
    // limit_next advances by exactly one limit period while the game keeps up, so the cap stays
    // at 60 and is not rounded up to the tick grid.
    auto limit_next = last_flip_time;

    const auto receive_request = [this] -> Request {
        std::scoped_lock lk{mutex};
        if (!requests.empty()) {
            const auto request = requests.front();
            requests.pop();
            flip_taken_cv.notify_all();
            return request;
        }
        return {};
    };

    const auto peek_arrival = [this]() -> std::optional<std::chrono::steady_clock::time_point> {
        std::scoped_lock lk{mutex};
        if (requests.empty()) {
            return std::nullopt;
        }
        return requests.front().arrival;
    };

    // sotc (#549, #530): capped flips aimed at the real display's vblanks (DisplayPacing).
    DisplayPacing::StartWatcher();
    DisplayPacing::Pacer display_pacer;
    while (!token.stop_requested()) {
        timer.Start();
        double paced_fps = 0.0; // set when this tick's flip is paced on the real display

        if (DebugState.IsGuestThreadsPaused()) {
            if (subtick == 0) {
                DrawLastFrame();
            }
            subtick = (subtick + 1) % flip_subticks;
            timer.End();
            continue;
        }

        // Check if it's time to take a request.
        // sotc: the flip rate counts from the last flip instead of fixed vblank phases: at 30 fps
        // (flip rate 1) a frame ready just after an even vblank went out two vblanks later
        // (67 ms) instead of at the next one (50 ms). On by default after a 16 min session on a
        // Radeon RX 6650 XT ("muito melhor"; heavy areas hold a steady 20 fps instead of
        // stuttering); SOTC_FLIP_LATE=0 restores the fixed phases.
        static const bool flip_late = [] {
            const char* v = std::getenv("SOTC_FLIP_LATE");
            return !v || v[0] != '0';
        }();
        static u64 last_flip_count = 0;
        auto& vblank_status = main_port.vblank_status;
        // sotc: the game's rate, or none when uncapped (F7, sotc_fps_cap.h).
        const int flip_rate = SotcFpsCap::EffectiveRate();
        bool take_request;
        if (!flip_pacing) {
            take_request = vblank_status.count % (flip_rate + 1) == 0;
        } else if (!flipped) {
            take_request = true;
        } else if (flip_rate <= 0) {
            const int live_limit = SotcFpsCap::limit_fps.load(std::memory_order_relaxed);
            u64 limit_vblanks = live_limit >= 0 ? vblanks_for(live_limit) : start_limit_vblanks;
            // sotc: SOTC_FPS_DYNAMIC: the 60 FPS limit lowered while the game cannot keep it.
            if (const int dyn = SotcFpsCap::dynamic_limit.load(std::memory_order_relaxed);
                dyn > 0 && limit_vblanks == vblanks_for(60)) {
                limit_vblanks = vblanks_for(dyn / 100); // the vblank grid's rounding; paced: exact
            }
            const bool paced = SotcFpsCap::flip_pacer.load(std::memory_order_relaxed);
            // sotc (#549): the 60 FPS limit itself (not the dynamic step) on the real display.
            const bool limit_is_60 =
                (live_limit >= 0 ? live_limit == 60 : start_limit_vblanks == vblanks_for(60)) &&
                SotcFpsCap::dynamic_limit.load(std::memory_order_relaxed) == 0;
            bool known60 = false;
            const double fps60 = DisplayPacing::FrameGenRate(60.0);
            const bool due60 = limit_is_60 && display_pacer.Due(fps60, known60);
            if (known60) {
                take_request = due60 && peek_arrival().has_value();
                paced_fps = fps60;
            } else if (limit_vblanks != 0 && !paced) {
                take_request = vblank_status.count - last_flip_vblank >= limit_vblanks;
            } else if (limit_vblanks != 0) {
                const auto now = std::chrono::steady_clock::now();
                const auto arrival = peek_arrival();
                take_request = arrival && now + tick_period / 2 >= limit_next &&
                               (now + tick_period / 2 >= last_flip_time + arrival_ema ||
                                now >= *arrival + vblank_period);
                if (take_request) {
                    // sotc: the dynamic FPS step at its exact period (48 on a 144 Hz screen is not
                    // a whole number of 120 Hz vblanks).
                    const int dyn = SotcFpsCap::dynamic_limit.load(std::memory_order_relaxed);
                    const std::chrono::nanoseconds limit_period =
                        dyn > 0 && limit_vblanks == vblanks_for(dyn / 100)
                            ? std::chrono::nanoseconds{100'000'000'000LL / dyn}
                            : std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  vblank_period * limit_vblanks);
                    limit_next = (now - limit_next < tick_period ? limit_next : now) + limit_period;
                }
            } else if (!paced) {
                take_request = subtick == 0;
            } else if (const auto arrival = peek_arrival()) {
                const auto now = std::chrono::steady_clock::now();
                take_request =
                    now >= last_flip_time + arrival_ema || now >= *arrival + vblank_period;
            } else {
                take_request = false;
            }
        } else {
            // sotc (#549, #530): on the real display when it is known (DisplayPacing).
            const double fps = DisplayPacing::FrameGenRate(60.0 / double(flip_rate + 1));
            bool known = false;
            const bool due = display_pacer.Due(fps, known);
            if (known) {
                take_request = due && peek_arrival().has_value();
                paced_fps = fps;
            } else {
                const u64 interval = u64(flip_rate + 1) * vblanks_per_60hz;
                take_request = vblank_status.count - last_flip_vblank >= interval;
            }
        }
        const auto request = take_request ? receive_request() : Request{};
        if (!request) {
            // sotc: redraws without a flip stay on the vblank grid, not the subtick grid.
            if (subtick == 0 && timer.GetTotalWait().count() < 0) { // Dont draw too fast
                if (!main_port.is_open) {
                    DrawBlankFrame();
                } else if (ImGui::Core::MustKeepDrawing() || BbOverlay::LoadingShown()) {
                    // sotc: also the port's loading screen while the game shows nothing.
                    DrawLastFrame();
                }
            }
        } else {
            last_flip_count = vblank_status.count;
            Flip(request);
            if (paced_fps > 0.0) {
                display_pacer.Flipped(paced_fps);
            }
            last_flip_vblank = vblank_status.count;
            last_flip_time = std::chrono::steady_clock::now();
            // sotc: track the game's production rate from the submit intervals (clamped so a
            // load stall doesn't poison it).
            const auto delta = std::clamp(
                std::chrono::duration_cast<std::chrono::nanoseconds>(request.arrival -
                                                                     prev_arrival),
                std::chrono::nanoseconds{0}, std::chrono::nanoseconds{100'000'000});
            prev_arrival = request.arrival;
            arrival_ema += (delta - arrival_ema) / 8;
            flipped = true;
            // sotc: SOTC_FPS_DYNAMIC (sotc_fps_cap.h): the game's own frame interval decides.
            if (SotcFpsCap::dynamic_low > 0 && flip_rate <= 0) {
                enum class Dyn { High, Low, Probe };
                static Dyn state = Dyn::High;
                static std::chrono::nanoseconds slow{0}, total{0};
                static auto since = last_flip_time;
                const int live = SotcFpsCap::limit_fps.load(std::memory_order_relaxed);
                const bool at_60 = (live >= 0 ? vblanks_for(live) : start_limit_vblanks) ==
                                   vblanks_for(60);
                // A frame counts as slow below 50 FPS: 50-60 FPS stays at the 60 limit (the step only
                // takes over where the game really cannot keep up).
                // sotc: SOTC_FPS_DYNAMIC_SLOW_FPS (default 50; test #52 of MEMORIA-TESTES.md): the
                // rate under which a frame counts as slow. At 50-53 FPS (the dense forest) a 144 Hz
                // screen shows frames for 2 or 3 vblanks in turn (judder) and the step (48 = 3
                // vblanks, even) never engaged; 57 lets it take those stretches.
                static const auto frame_60 = std::chrono::nanoseconds{[] {
                    const char* v = std::getenv("SOTC_FPS_DYNAMIC_SLOW_FPS");
                    const long fps = v ? std::clamp(std::strtol(v, nullptr, 10), 30L, 59L) : 50L;
                    return 1'000'000'000LL / fps;
                }()};
                // sotc: 19/11: a 2-3 s dip of an area change (39-42 FPS) took the step, which then
                // held 48 for 10-15 s after the PC could do 60 again (the player saw that as the
                // drop). SOTC_FPS_DYNAMIC_SLOW_MS (default 5000, was 1500): slow time before the
                // step; SOTC_FPS_DYNAMIC_HOLD_S (default 4, was 10): time at the step before trying
                // 60, doubled after each failed try up to 10 s (heavy stretches do not swing).
                static const auto slow_limit = std::chrono::milliseconds{[] {
                    const char* v = std::getenv("SOTC_FPS_DYNAMIC_SLOW_MS");
                    return v ? std::strtol(v, nullptr, 10) : 5000L;
                }()};
                static const auto hold_first = std::chrono::seconds{[] {
                    const char* v = std::getenv("SOTC_FPS_DYNAMIC_HOLD_S");
                    return v ? std::max(1L, std::strtol(v, nullptr, 10)) : 4L;
                }()};
                static auto hold = hold_first;
                const auto set = [&](Dyn next, int limit) {
                    state = next;
                    since = last_flip_time;
                    slow = total = std::chrono::nanoseconds{0};
                    SotcFpsCap::dynamic_limit.store(limit, std::memory_order_relaxed);
                    std::fprintf(stderr, "SOTC FPS DYNAMIC: %s\n",
                                 next == Dyn::High   ? "60"
                                 : next == Dyn::Low  ? "low"
                                                     : "trying 60");
                };
                if (!at_60) {
                    if (state != Dyn::High) {
                        set(Dyn::High, 0);
                    }
                } else if (state == Dyn::High) {
                    // Slow time builds up and drains back: a run of slow frames lowers it.
                    slow = delta > frame_60 ? slow + delta
                                            : std::max(std::chrono::nanoseconds{0}, slow - delta);
                    if (slow > slow_limit) {
                        hold = hold_first;
                        set(Dyn::Low, SotcFpsCap::dynamic_low);
                    }
                } else if (state == Dyn::Low) {
                    if (last_flip_time - since > hold) {
                        set(Dyn::Probe, 0);
                    }
                } else { // Probe: 60 again for 2 s; back to low when over a quarter was slow
                    total += delta;
                    if (delta > frame_60) {
                        slow += delta;
                    }
                    if (last_flip_time - since > std::chrono::seconds{2}) {
                        if (slow * 4 > total) {
                            hold = std::min(hold * 2, std::chrono::seconds{10});
                            set(Dyn::Low, SotcFpsCap::dynamic_low);
                        } else {
                            hold = hold_first;
                            set(Dyn::High, 0);
                        }
                    }
                }
            }
            FRAME_END;
        }

        // sotc: the vblank fires on the first subtick of each vblank period, keeping the same
        // flip-then-vblank order the thread had when it ticked once per vblank.
        if (subtick == 0) {
            // Needs lock here as can be concurrently read by `sceVideoOutGetVblankStatus`
            std::scoped_lock lock{main_port.vo_mutex};

            // Trigger flip events for the port
            for (auto event : main_port.vblank_events) {
                auto equeue = Kernel::GetEqueue(event);
                if (equeue != nullptr) {
                    equeue->TriggerEvent(
                        static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                        Kernel::OrbisKernelEvent::Filter::VideoOut,
                        reinterpret_cast<void*>(
                            static_cast<u64>(OrbisVideoOutInternalEventId::Vblank) |
                            (vblank_status.count << 16)));
                }
            }

            // Update vblank status
            vblank_status.count++;
            vblank_status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
            vblank_status.tsc = Libraries::Kernel::sceKernelReadTsc();
            main_port.vblank_cv.notify_all();
        }
        subtick = (subtick + 1) % flip_subticks;

        timer.End();
    }
}

} // namespace Libraries::VideoOut
