// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <condition_variable>
#include <cstdio>
#include <cstdlib>

#include "core/emulator_settings.h"
#include "core/libraries/videoout/buffer.h"
#include <imgui.h> // sotc port: ImTextureID only
#include "video_core/renderer_vulkan/host_passes/enhance_pass.h"
#include "video_core/renderer_vulkan/host_passes/fsr_pass.h"
#include "video_core/renderer_vulkan/host_passes/pp_pass.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include "video_core/texture_cache/texture_cache.h"

namespace Frontend {
class WindowSDL;
}

namespace AmdGpu {
struct Liverpool;
}

namespace Vulkan {

struct Frame {
    u32 width;
    u32 height;
    VmaAllocation allocation;
    vk::Image image;
    vk::ImageView image_view;
    vk::Fence present_done;
    vk::Semaphore ready_semaphore;
    u64 ready_tick;
    bool is_hdr{false};
    vk::Format format{}; ///< sotc: of image and image_view (PostProcessingPass::PipelineFor)
    u8 id{};
    /// sotc: this frame without the HUD (Rasterizer::TakeHudless) for frame generation, or null.
    Frame* hudless{};
    /// sotc: Overscan (sotc_overscan.h): the UI layer at the window's size, or null.
    vk::Image overscan_ui{};
    u32 overscan_ui_width{}, overscan_ui_height{};
    bool overscan_hdr{}; ///< the frame is the game's HDR10 (fg_overscan.comp hdr)
    float overscan_white{}, overscan_curve{1.0f};
    /// sotc: when the game last read the controller before this frame (SotcLatency), 0: unknown.
    u64 input_ns{};

    ImTextureID imgui_texture;
};

enum SchedulerType {
    Draw,
    Present,
    CpuFlip,
};

class Rasterizer;

class Presenter {
public:
    Presenter(Frontend::WindowSDL& window, AmdGpu::Liverpool* liverpool);
    ~Presenter();

    HostPasses::PostProcessingPass::Settings& GetPPSettingsRef() {
        return pp_settings;
    }

    HostPasses::FsrPass::Settings& GetFsrSettingsRef() {
        return fsr_settings;
    }

    Frontend::WindowSDL& GetWindow() const {
        return window;
    }

    Rasterizer& GetRasterizer() const {
        return *rasterizer.get();
    }

    bool IsHDRSupported() const {
        return swapchain.HasHDR();
    }

    void SetHDR(bool enable) {
        if (!IsHDRSupported()) {
            return;
        }
        if (const char* white = std::getenv("SOTC_HDR_WHITE"); white && std::atof(white) > 0) {
            pp_settings.hdr_white = static_cast<float>(std::atof(white));
        }
        if (EmulatorSettings.IsSdrToHdr()) {
            // sotc: the swapchain stays HDR10; an SDR game frame (hdr 2) is expanded by the pp pass.
            pp_settings.hdr = enable ? 1 : 2;
            return;
        }
        swapchain.SetHDR(enable);
        pp_settings.hdr = enable ? 1 : 0;
    }

    VideoCore::Image& RegisterVideoOutSurface(
        const Libraries::VideoOut::BufferAttributeGroup& attribute, VAddr cpu_address) {
        vo_buffers_addr.emplace_back(cpu_address);
        auto desc = VideoCore::TextureCache::ImageDesc{attribute, cpu_address};
        const auto image_id = texture_cache.FindImage(desc);
        auto& image = texture_cache.GetImage(image_id);
        image.usage.vo_surface = 1u;
        // sotc: images made again at this buffer keep the mark (TextureCache::RegisterImage)
        texture_cache.NoteVideoOutSurface(cpu_address, image.info.size.width, image.info.size.height);
        return image;
    }

    bool IsVideoOutSurface(const AmdGpu::ColorBuffer& color_buffer) const;

    Frame* PrepareFrame(const Libraries::VideoOut::BufferAttributeGroup& attribute,
                        VAddr cpu_address);

    Frame* PrepareBlankFrame(bool present_thread);

    void Present(Frame* frame, bool is_reusing_frame = false, bool is_game_frame = true);
    Frame* PrepareLastFrame();

private:
    /// sotc: game_frame: a game frame (PrepareFrame), held back by SOTC_MAX_FRAMES_AHEAD.
    Frame* GetRenderFrame(bool game_frame = false);

    void RecreateFrame(Frame* frame, u32 width, u32 height);

    /// sotc: FSR 3 frame generation: presents the frame between the last game frame and
    /// `frame`. False when there is none.
    bool PresentGenerated(Frame* frame);

    void SetExpectedGameSize(s32 width, s32 height);

private:
    float expected_ratio{1920.0 / 1080.0f};
    u32 expected_frame_width{1920};
    u32 expected_frame_height{1080};

    Frontend::WindowSDL& window;
    Instance instance;
    HostPasses::FsrPass fsr_pass;
    /// sotc: the same FSR 1 for the frame without the HUD (frame generation), with its own images:
    /// fsr_pass's ring holds the game frame's.
    HostPasses::FsrPass fsr_pass_hudless;
    HostPasses::FsrPass::Settings fsr_settings{};
    HostPasses::EnhancePass enhance_pass; // sotc: SotC Enhance (Home key)
    HostPasses::PostProcessingPass::Settings pp_settings{};
    HostPasses::PostProcessingPass pp_pass;
    AmdGpu::Liverpool* liverpool;
    Scheduler draw_scheduler;
    Scheduler present_scheduler;
    Scheduler flip_scheduler;
    Swapchain swapchain;
    Runtime runtime;
    std::unique_ptr<Rasterizer> rasterizer;
    VideoCore::TextureCache& texture_cache;
    vk::UniqueCommandPool command_pool;
    std::vector<Frame> present_frames;
    std::vector<Frame> hudless_frames; ///< sotc: Frame::hudless, one per present frame
    std::queue<Frame*> free_queue;
    Frame* last_submit_frame;
    std::mutex free_mutex;
    std::condition_variable free_cv;
    std::condition_variable_any frame_cv;
    std::vector<VAddr> vo_buffers_addr;
};

} // namespace Vulkan
