// SPDX-License-Identifier: GPL-2.0-or-later
// sotc: SotC Enhance (SOTC_ENHANCE, Home key): the port's own image pass on the scene at the
// output size, after the upscaler and before the post process pass (the HUD is not touched).
// Level 0 off, 1 Light (adaptive sharpening, clarity, vibrance; enhance.comp). Levels 2 and 3
// (Medium, Moderate) are planned and act as Light for now.
#pragma once

#include <vector>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/image.h"

namespace Vulkan::HostPasses {

class EnhancePass {
public:
    void Create(vk::Device device, VmaAllocator allocator, u32 num_images);

    /// The enhanced scene (eShaderReadOnlyOptimal), or input when level is 0. The input must be
    /// in eShaderReadOnlyOptimal.
    vk::ImageView Render(vk::CommandBuffer cmdbuf, vk::ImageView input, vk::Extent2D size,
                         int level);

    /// The level in effect: the Home key / F1 menu's (SotcLive::enhance), else SOTC_ENHANCE.
    static int Level();

private:
    struct Img {
        bool dirty{true};
        VideoCore::UniqueImage image;
        vk::UniqueImageView view;
    };

    void CreateImage(Img& img);

    vk::Device device{};
    vk::UniqueDescriptorSetLayout descriptor_set_layout{};
    vk::UniqueSampler sampler{};
    vk::UniquePipelineLayout pipeline_layout{};
    vk::UniquePipeline pipeline{};
    vk::Extent2D cur_size{};
    u32 cur_image{};
    std::vector<Img> imgs;
};

} // namespace Vulkan::HostPasses
