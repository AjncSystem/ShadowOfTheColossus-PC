// SPDX-License-Identifier: GPL-2.0-or-later
// sotc: SotC Enhance, see enhance_pass.h and host_shaders/enhance.comp.

#include <algorithm>
#include <cstdlib>

#include "common/assert.h"
#include <cstdio>
#include "video_core/host_shaders/enhance_comp.h"
#include "video_core/renderer_vulkan/host_passes/enhance_pass.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/sotc_live.h"

namespace Vulkan::HostPasses {

namespace {
struct EnhanceConstants {
    float levels[3][4]; // sharpen, clarity, vibrance, overshoot
    s32 size[2];
    s32 level;
    s32 split;
};

// Light (approved as the base, 9 Dec 2026), Soft (clearly more defined, no "oversharpened" look)
// and Aggressive (strongly marked; the overshoot past the 3x3 range and the luma change stay
// capped in the shader: no white halos, no blown colours). SOTC_ENHANCE_SHARPEN,
// SOTC_ENHANCE_CLARITY and SOTC_ENHANCE_VIBRANCE override the Light ones for tests.
float EnvFloat(const char* name, float fallback) {
    const char* v = std::getenv(name);
    return v && *v ? static_cast<float>(std::atof(v)) : fallback;
}
} // namespace

int EnhancePass::Level() {
    static const int env_level = [] {
        const char* v = std::getenv("SOTC_ENHANCE");
        return v ? std::clamp(std::atoi(v), 0, 3) : 0;
    }();
    const int live = SotcLive::enhance.load(std::memory_order_relaxed);
    return live >= 0 ? live : env_level;
}

void EnhancePass::Create(vk::Device device, VmaAllocator allocator, u32 num_images,
                         float ns_per_tick) {
    this->device = device;
    this->ns_per_tick = ns_per_tick;
    static const bool times = [] {
        const char* v = std::getenv("SOTC_ENHANCE_TIMES");
        return v && v[0] == '1';
    }();
    if (times && ns_per_tick > 0.0f) {
        auto [res, pool] = device.createQueryPoolUnique(
            {.queryType = vk::QueryType::eTimestamp, .queryCount = 2 * num_images});
        if (res == vk::Result::eSuccess) {
            query_pool = std::move(pool);
            query_written.assign(num_images, false);
        }
    }
    sampler = Check<"create enhance sampler">(device.createSamplerUnique(vk::SamplerCreateInfo{
        .magFilter = vk::Filter::eNearest,
        .minFilter = vk::Filter::eNearest,
        .mipmapMode = vk::SamplerMipmapMode::eNearest,
        .addressModeU = vk::SamplerAddressMode::eClampToEdge,
        .addressModeV = vk::SamplerAddressMode::eClampToEdge,
        .addressModeW = vk::SamplerAddressMode::eClampToEdge,
        .maxAnisotropy = 1.0f,
    }));
    const std::array<vk::DescriptorSetLayoutBinding, 3> bindings{{
        {.binding = 0,
         .descriptorType = vk::DescriptorType::eSampledImage,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 1,
         .descriptorType = vk::DescriptorType::eStorageImage,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 2,
         .descriptorType = vk::DescriptorType::eSampler,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute,
         .pImmutableSamplers = &sampler.get()},
    }};
    descriptor_set_layout =
        Check<"create enhance descriptor set layout">(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptor,
            .bindingCount = bindings.size(),
            .pBindings = bindings.data(),
        }));
    const vk::PushConstantRange push{
        .stageFlags = vk::ShaderStageFlagBits::eCompute,
        .offset = 0,
        .size = sizeof(EnhanceConstants),
    };
    pipeline_layout = Check<"enhance pipeline layout">(device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &descriptor_set_layout.get(),
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push,
    }));
    const auto module = CompileSPV(ENHANCE_COMP, device);
    ASSERT(module);
    SetObjectName(device, module, "enhance.comp");
    pipeline = Check<"enhance compute pipeline">(device.createComputePipelineUnique(
        {}, vk::ComputePipelineCreateInfo{
                .stage{.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"},
                .layout = pipeline_layout.get(),
            }));
    device.destroyShaderModule(module);

    imgs.resize(num_images);
    for (auto& img : imgs) {
        img.image = VideoCore::UniqueImage(device, allocator);
    }
}

void EnhancePass::CreateImage(Img& img) {
    img.dirty = false;
    img.view.reset();
    img.image.Destroy();
    img.image.Create(vk::ImageCreateInfo{
        .imageType = vk::ImageType::e2D,
        .format = vk::Format::eR16G16B16A16Sfloat,
        .extent{.width = cur_size.width, .height = cur_size.height, .depth = 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled |
                 vk::ImageUsageFlagBits::eStorage,
        .initialLayout = vk::ImageLayout::eUndefined,
    });
    SetObjectName(device, static_cast<vk::Image>(img.image), "SotC Enhance Image");
    img.view = Check<"create enhance image view">(device.createImageViewUnique({
        .image = img.image,
        .viewType = vk::ImageViewType::e2D,
        .format = vk::Format::eR16G16B16A16Sfloat,
        .subresourceRange{
            .aspectMask = vk::ImageAspectFlagBits::eColor, .levelCount = 1, .layerCount = 1},
    }));
}

vk::ImageView EnhancePass::Render(vk::CommandBuffer cmdbuf, vk::ImageView input, vk::Extent2D size,
                                  int level) {
    if (level <= 0 || !input || imgs.empty() || size.width == 0 || size.height == 0) {
        return input;
    }
    if (size != cur_size) {
        std::fprintf(stderr, "SOTC ENHANCE: level %d at %ux%u\n", level, size.width, size.height);
        cur_size = size;
        for (auto& img : imgs) {
            img.dirty = true;
        }
    }
    const u32 slot = cur_image;
    auto& img = imgs[cur_image];
    cur_image = (cur_image + 1) % imgs.size();
    if (query_pool) {
        ReadTimes(slot);
        cmdbuf.resetQueryPool(query_pool.get(), 2 * slot, 2);
        cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, query_pool.get(), 2 * slot);
    }
    if (img.dirty) {
        CreateImage(img);
    }

    const vk::ImageSubresourceRange range{
        .aspectMask = vk::ImageAspectFlagBits::eColor, .levelCount = 1, .layerCount = 1};
    const auto barrier = [&](vk::ImageLayout from, vk::ImageLayout to, vk::PipelineStageFlags2 src,
                             vk::AccessFlags2 src_access, vk::PipelineStageFlags2 dst,
                             vk::AccessFlags2 dst_access) {
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = src,
            .srcAccessMask = src_access,
            .dstStageMask = dst,
            .dstAccessMask = dst_access,
            .oldLayout = from,
            .newLayout = to,
            .image = img.image,
            .subresourceRange = range,
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    };
    barrier(vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
            vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eShaderRead,
            vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderStorageWrite);

    // The input was written by the upscaler (compute or DLSS) just before.
    const vk::MemoryBarrier2 input_ready{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &input_ready});

    static const float sharpen = EnvFloat("SOTC_ENHANCE_SHARPEN", 0.45f); // Light
    static const float clarity = EnvFloat("SOTC_ENHANCE_CLARITY", 0.18f);
    static const float vibrance = EnvFloat("SOTC_ENHANCE_VIBRANCE", 0.10f);
    // SOTC_ENHANCE_SPLIT (comparison shots only): 1 = off | the level in two halves,
    // 4 = off | Light | Soft | Aggressive in four columns; a thin line between them.
    static const int split = [] {
        const char* v = std::getenv("SOTC_ENHANCE_SPLIT");
        return !v ? 0 : v[0] == '4' ? 4 : v[0] == '1' ? 2 : 0;
    }();
    const EnhanceConstants consts{
        {{sharpen, clarity, vibrance, 0.0f}, {0.85f, 0.32f, 0.16f, 0.08f}, {1.4f, 0.5f, 0.24f, 0.16f}},
        {static_cast<s32>(size.width), static_cast<s32>(size.height)},
        std::clamp(level, 1, 3),
        split};

    const std::array<vk::DescriptorImageInfo, 3> info{{
        {.imageView = input, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal},
        {.imageView = img.view.get(), .imageLayout = vk::ImageLayout::eGeneral},
        {.sampler = sampler.get()},
    }};
    const std::array<vk::WriteDescriptorSet, 3> writes{{
        {.dstBinding = 0,
         .descriptorCount = 1,
         .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &info[0]},
        {.dstBinding = 1,
         .descriptorCount = 1,
         .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &info[1]},
        {.dstBinding = 2,
         .descriptorCount = 1,
         .descriptorType = vk::DescriptorType::eSampler,
         .pImageInfo = &info[2]},
    }};
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline.get());
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, pipeline_layout.get(), 0, writes);
    cmdbuf.pushConstants(pipeline_layout.get(), vk::ShaderStageFlagBits::eCompute, 0,
                         sizeof(consts), &consts);
    cmdbuf.dispatch((size.width + 15) / 16, (size.height + 15) / 16, 1);
    if (query_pool) {
        cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eComputeShader, query_pool.get(),
                               2 * slot + 1);
        query_written[slot] = true;
    }

    barrier(vk::ImageLayout::eGeneral, vk::ImageLayout::eShaderReadOnlyOptimal,
            vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderStorageWrite,
            vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eShaderRead);
    return img.view.get();
}

void EnhancePass::ReadTimes(u32 slot) {
    if (!query_written[slot]) {
        return;
    }
    u64 ticks[2]{};
    // The slot's last frame went one ring ago: its result is normally ready; skip it if not.
    if (device.getQueryPoolResults(query_pool.get(), 2 * slot, 2, sizeof(ticks), ticks,
                                   sizeof(u64), vk::QueryResultFlagBits::e64) !=
        vk::Result::eSuccess) {
        return;
    }
    query_written[slot] = false;
    const double ms = static_cast<double>(ticks[1] - ticks[0]) * ns_per_tick / 1e6;
    time_sum_ms += ms;
    time_max_ms = std::max(time_max_ms, ms);
    if (++time_count == 300) {
        std::fprintf(stderr, "SOTC ENHANCE TIMES %ux%u: average %.3f ms, max %.3f ms\n",
                     cur_size.width, cur_size.height, time_sum_ms / time_count, time_max_ms);
        time_sum_ms = time_max_ms = 0.0;
        time_count = 0;
    }
}

} // namespace Vulkan::HostPasses
