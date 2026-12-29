// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <boost/container/small_vector.hpp>

#include "common/assert.h"
#include "shader_recompiler/backend/spirv/emit_spirv_discard_frag.h"
#include "shader_recompiler/backend/spirv/emit_spirv_quad_rect.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

namespace Vulkan {

using Shader::Backend::SPIRV::AuxShaderType;

static constexpr std::array LogicalStageToStageBit = {
    vk::ShaderStageFlagBits::eFragment,
    vk::ShaderStageFlagBits::eTessellationControl,
    vk::ShaderStageFlagBits::eTessellationEvaluation,
    vk::ShaderStageFlagBits::eVertex,
    vk::ShaderStageFlagBits::eGeometry,
    vk::ShaderStageFlagBits::eCompute,
};

// sotc: diagnostics of Profile::barycentric_via_gs, for the Intel Arc A-series reports (models
// still black or missing with the emulation on, issue #191 / AjncSystem #491): what the emulation
// geometry shader outputs against the device limits, and the pipelines that get none. They only
// read the modules: no shader changes (the shader cache stays valid). Cold path: once per
// pipeline built, only with the emulation on.
namespace {

struct GsOutputs {
    u32 components{}; ///< components of the outputs that have a Location
    u32 locations{};  ///< highest location used + 1
};

/// Counted from the module itself, so that geometry shaders read from the pipeline cache count
/// as well (the pixel shader's interpolation data they were made from is not stored).
GsOutputs CountGsOutputs(std::span<const u32> spv) {
    constexpr u32 OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypeArray = 28;
    constexpr u32 OpTypePointer = 32, OpConstant = 43, OpVariable = 59, OpDecorate = 71;
    constexpr u32 DecorationLocation = 30, StorageClassOutput = 3;
    struct Size {
        u32 components{}, locations{};
    };
    std::unordered_map<u32, Size> types;        // pointers have the size of what they point to
    std::unordered_map<u32, u32> constants;     // array lengths
    std::unordered_map<u32, u32> locations;     // decorated id -> Location
    std::vector<std::pair<u32, u32>> variables; // output variable id, its pointer type
    for (size_t i = 5; i < spv.size();) {
        const u32 op = spv[i] & 0xffff;
        const u32 count = spv[i] >> 16;
        if (count == 0 || i + count > spv.size()) {
            break;
        }
        const u32* w = &spv[i];
        if ((op == OpTypeInt || op == OpTypeFloat) && count >= 2) {
            types[w[1]] = {1, 1};
        } else if (op == OpTypeVector && count >= 4) {
            types[w[1]] = {w[3], 1};
        } else if (op == OpTypeArray && count >= 4) {
            const Size element = types[w[2]];
            const u32 length = constants[w[3]];
            types[w[1]] = {element.components * length, element.locations * length};
        } else if (op == OpTypePointer && count >= 4) {
            types[w[1]] = types[w[3]];
        } else if (op == OpConstant && count >= 4) {
            constants[w[2]] = w[3];
        } else if (op == OpVariable && count >= 4 && w[3] == StorageClassOutput) {
            variables.emplace_back(w[2], w[1]);
        } else if (op == OpDecorate && count >= 4 && w[2] == DecorationLocation) {
            locations[w[1]] = w[3];
        }
        i += count;
    }
    GsOutputs outputs;
    for (const auto& [id, type] : variables) {
        const auto location = locations.find(id);
        if (location == locations.end()) {
            continue; // the built-in block
        }
        const Size size = types[type];
        outputs.components += size.components;
        outputs.locations = std::max(outputs.locations, location->second + size.locations);
    }
    return outputs;
}

/// One line at the first geometry shader, then one for each new maximum that is over a limit.
void NoteBarycentricGs(const Instance& instance, std::span<const u32> spv, u64 fs_hash,
                       bool preloading) {
    // gl_Position, gl_PointSize, gl_ClipDistance[1], gl_CullDistance[1]: the block it declares.
    constexpr u32 BuiltIn = 7;
    const GsOutputs outputs = CountGsOutputs(spv);
    const auto& limits = instance.GetLimits();
    const u32 total = (outputs.components + BuiltIn) * 3; // it emits three vertices
    // A location counts as four components against the limits, whatever its type.
    const u32 widest = std::max(outputs.components + BuiltIn, outputs.locations * 4);
    const bool over = widest > limits.maxGeometryOutputComponents ||
                      std::max(outputs.components, outputs.locations * 4) >
                          limits.maxFragmentInputComponents ||
                      total > limits.maxGeometryTotalOutputComponents;
    static std::mutex mutex;
    static bool first = true;
    static GsOutputs max;
    std::scoped_lock lock{mutex};
    const bool new_max = outputs.components > max.components || outputs.locations > max.locations;
    max.components = std::max(max.components, outputs.components);
    max.locations = std::max(max.locations, outputs.locations);
    if (!first && !(new_max && over)) {
        return;
    }
    first = false;
    std::fprintf(stderr,
                 "SOTC BARYCENTRIC GS outputs: %u components in %u locations (+%u built-in, 3 "
                 "vertices: %u in total), pixel shader %016llx%s; device limits: "
                 "maxGeometryOutputComponents %u, maxFragmentInputComponents %u, "
                 "maxGeometryTotalOutputComponents %u%s\n",
                 outputs.components, outputs.locations, BuiltIn, total,
                 static_cast<unsigned long long>(fs_hash), preloading ? " (from the cache)" : "",
                 limits.maxGeometryOutputComponents, limits.maxFragmentInputComponents,
                 limits.maxGeometryTotalOutputComponents, over ? " - OVER A LIMIT" : "");
}

/// A pipeline whose pixel shader needs the emulation (or may: `need_known` false, a pipeline
/// read from the cache) but that cannot get the geometry shader. Once per pixel shader: 16 lines
/// for the ones that need it and 4 for the ones that may. Counted apart: the preload comes first
/// and logs a "may" for every pipeline with a guest geometry shader, tessellation or lines,
/// which must not use up the lines of the real ones nor hide a later "needs it" of the same
/// shader.
void NoteBarycentricGsMissing(u64 fs_hash, bool need_known, const std::string& why) {
    static std::mutex mutex;
    static std::unordered_set<u64> seen_known;
    static std::unordered_set<u64> seen_unknown;
    std::scoped_lock lock{mutex};
    if (need_known) {
        if (seen_known.size() >= 16 || !seen_known.insert(fs_hash).second) {
            return;
        }
    } else if (seen_unknown.size() >= 4 || seen_known.contains(fs_hash) ||
               !seen_unknown.insert(fs_hash).second) {
        return;
    }
    std::fprintf(stderr, "SOTC BARYCENTRIC GS missing: pixel shader %016llx %s, the pipeline has %s\n",
                 static_cast<unsigned long long>(fs_hash),
                 need_known ? "needs it" : "may need it (not stored in the pipeline cache)",
                 why.c_str());
}

} // Anonymous namespace

GraphicsPipeline::GraphicsPipeline(
    const Instance& instance, Scheduler& scheduler, DescriptorHeap& desc_heap,
    const Shader::Profile& profile, const GraphicsPipelineKey& key_,
    vk::PipelineCache pipeline_cache, std::span<const Shader::Info*, MaxShaderStages> infos,
    std::span<const Shader::RuntimeInfo, MaxShaderStages> runtime_infos,
    const Shader::Gcn::FetchShaderData* fetch_shader_, std::span<const vk::ShaderModule> modules,
    SerializationSupport& sdata, bool preloading, bool async_build)
    : Pipeline{instance, scheduler, desc_heap, profile, pipeline_cache}, key{key_} {
    if (fetch_shader_) {
        fetch_shader = *fetch_shader_;
    }

    const vk::Device device = instance.GetDevice();
    std::ranges::copy(infos, stages.begin());
    // sotc: built on a pipeline worker (SOTC_ASYNC_SHADERS), the guest registers already belong
    // to later draws: skip the buffer sharp reads, whose result is unused (as when preloading).
    BuildDescSetLayout(preloading || async_build);
    const auto debug_str = GetDebugString();

    const vk::PushConstantRange push_constants = {
        .stageFlags = AllGraphicsStageBits,
        .offset = 0,
        .size = sizeof(Shader::PushData),
    };

    const vk::DescriptorSetLayout set_layout = *desc_layout;
    const vk::PipelineLayoutCreateInfo layout_info = {
        .setLayoutCount = 1U,
        .pSetLayouts = &set_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push_constants,
    };
    auto [layout_result, layout] = instance.GetDevice().createPipelineLayoutUnique(layout_info);
    ASSERT_MSG(layout_result == vk::Result::eSuccess,
               "Failed to create graphics pipeline layout: {}", vk::to_string(layout_result));
    pipeline_layout = std::move(layout);
    SetObjectName(device, *pipeline_layout, "Graphics PipelineLayout {}", debug_str);

    // sotc: not on a pipeline worker either: the vertex buffer sharps are read from the user
    // data registers and guest tables of the draw, which belong to later draws by then. The
    // command processor filled sdata with them when it queued the job
    // (PipelineCache::QueueAsyncPipeline).
    if (!preloading && !async_build) {
        VertexInputs<AmdGpu::Buffer> guest_buffers;
        if (!instance.IsVertexInputDynamicState()) {
            const auto& vs_info = runtime_infos[u32(Shader::SwStage::Vertex)].sw.vs;
            GetVertexInputs(sdata.vertex_attributes, sdata.vertex_bindings, sdata.divisors,
                            guest_buffers, vs_info.step_rate_0, vs_info.step_rate_1);
        }
    }

    const vk::PipelineVertexInputDivisorStateCreateInfo divisor_state = {
        .vertexBindingDivisorCount = static_cast<u32>(sdata.divisors.size()),
        .pVertexBindingDivisors = sdata.divisors.data(),
    };

    const vk::PipelineVertexInputStateCreateInfo vertex_input_info = {
        .pNext = sdata.divisors.empty() ? nullptr : &divisor_state,
        .vertexBindingDescriptionCount = static_cast<u32>(sdata.vertex_bindings.size()),
        .pVertexBindingDescriptions = sdata.vertex_bindings.data(),
        .vertexAttributeDescriptionCount = static_cast<u32>(sdata.vertex_attributes.size()),
        .pVertexAttributeDescriptions = sdata.vertex_attributes.data(),
    };

    const auto topology = LiverpoolToVK::PrimitiveType(key.prim_type);
    const vk::PipelineInputAssemblyStateCreateInfo input_assembly = {
        .topology = topology,
    };

    const bool is_rect_list = key.prim_type == AmdGpu::PrimitiveType::RectList;
    const bool is_quad_list = key.prim_type == AmdGpu::PrimitiveType::QuadList;
    const vk::PipelineTessellationStateCreateInfo tessellation_state = {
        .patchControlPoints = is_rect_list ? 3U : (is_quad_list ? 4U : key.patch_control_points),
    };

    vk::StructureChain raster_chain = {
        vk::PipelineRasterizationStateCreateInfo{
            .depthClampEnable = key.depth_clamp_enable &&
                                (!key.depth_clip_enable || instance.IsDepthClipEnableSupported()),
            .rasterizerDiscardEnable = false,
            .polygonMode = LiverpoolToVK::PolygonMode(key.polygon_mode),
            .lineWidth = 1.0f,
        },
        vk::PipelineRasterizationProvokingVertexStateCreateInfoEXT{
            .provokingVertexMode = key.provoking_vtx_last == AmdGpu::ProvokingVtxLast::First
                                       ? vk::ProvokingVertexModeEXT::eFirstVertex
                                       : vk::ProvokingVertexModeEXT::eLastVertex,
        },
        vk::PipelineRasterizationDepthClipStateCreateInfoEXT{
            .depthClipEnable = key.depth_clip_enable,
        },
    };

    if (!instance.IsProvokingVertexSupported()) {
        raster_chain.unlink<vk::PipelineRasterizationProvokingVertexStateCreateInfoEXT>();
    }
    if (!instance.IsDepthClipEnableSupported()) {
        raster_chain.unlink<vk::PipelineRasterizationDepthClipStateCreateInfoEXT>();
    }

    if (!preloading) {
        const auto& fs_info = runtime_infos[u32(Shader::SwStage::Fragment)].hw.fs;
        sdata.multisampling = {
            .rasterizationSamples = LiverpoolToVK::NumSamples(
                key.num_samples, instance.GetColorSampleCounts() & instance.GetDepthSampleCounts()),
            .sampleShadingEnable =
                fs_info.addr_flags.persp_sample_ena || fs_info.addr_flags.linear_sample_ena,
        };
    }

    const vk::PipelineViewportDepthClipControlCreateInfoEXT clip_control = {
        .negativeOneToOne = key.clip_space == AmdGpu::ClipSpace::MinusWToW,
    };

    const vk::PipelineViewportStateCreateInfo viewport_info = {
        .pNext = instance.IsDepthClipControlSupported() ? &clip_control : nullptr,
    };

    boost::container::static_vector<vk::DynamicState, 32> dynamic_states = {
        vk::DynamicState::eViewportWithCount,  vk::DynamicState::eScissorWithCount,
        vk::DynamicState::eBlendConstants,     vk::DynamicState::eDepthTestEnable,
        vk::DynamicState::eDepthWriteEnable,   vk::DynamicState::eDepthCompareOp,
        vk::DynamicState::eDepthBiasEnable,    vk::DynamicState::eDepthBias,
        vk::DynamicState::eStencilTestEnable,  vk::DynamicState::eStencilReference,
        vk::DynamicState::eStencilCompareMask, vk::DynamicState::eStencilWriteMask,
        vk::DynamicState::eStencilOp,          vk::DynamicState::eCullMode,
        vk::DynamicState::eFrontFace,          vk::DynamicState::eRasterizerDiscardEnable,
        vk::DynamicState::eLineWidth,          vk::DynamicState::ePrimitiveRestartEnable,
    };

    if (instance.IsDepthBoundsSupported()) {
        dynamic_states.push_back(vk::DynamicState::eDepthBoundsTestEnable);
        dynamic_states.push_back(vk::DynamicState::eDepthBounds);
    }
    if (instance.IsDynamicColorWriteMaskSupported()) {
        dynamic_states.push_back(vk::DynamicState::eColorWriteMaskEXT);
    }
    if (instance.IsVertexInputDynamicState()) {
        dynamic_states.push_back(vk::DynamicState::eVertexInputEXT);
    } else if (!sdata.vertex_bindings.empty()) {
        dynamic_states.push_back(vk::DynamicState::eVertexInputBindingStride);
    }

    const vk::PipelineDynamicStateCreateInfo dynamic_info = {
        .dynamicStateCount = static_cast<u32>(dynamic_states.size()),
        .pDynamicStates = dynamic_states.data(),
    };

    boost::container::static_vector<vk::PipelineShaderStageCreateInfo, MaxShaderStages>
        shader_stages;
    auto stage = u32(Shader::SwStage::Vertex);
    if (infos[stage]) {
        shader_stages.emplace_back(vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eVertex,
            .module = modules[stage],
            .pName = "main",
        });
    }
    stage = u32(Shader::SwStage::Geometry);
    if (infos[stage]) {
        shader_stages.emplace_back(vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eGeometry,
            .module = modules[stage],
            .pName = "main",
        });
    }
    stage = u32(Shader::SwStage::TessellationControl);
    if (infos[stage]) {
        shader_stages.emplace_back(vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eTessellationControl,
            .module = modules[stage],
            .pName = "main",
        });
    } else if (is_rect_list || is_quad_list) {
        const auto type = is_quad_list ? AuxShaderType::QuadListTCS : AuxShaderType::RectListTCS;
        if (!preloading) {
            const auto& fs_info = runtime_infos[u32(Shader::SwStage::Fragment)].hw.fs;
            sdata.tcs = Shader::Backend::SPIRV::EmitAuxilaryTessShader(type, fs_info);
        }
        shader_stages.emplace_back(vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eTessellationControl,
            .module = CompileSPV(sdata.tcs, instance.GetDevice()),
            .pName = "main",
        });
    }
    stage = u32(Shader::SwStage::TessellationEval);
    if (infos[stage]) {
        shader_stages.emplace_back(vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eTessellationEvaluation,
            .module = modules[stage],
            .pName = "main",
        });
    } else if (is_rect_list || is_quad_list) {
        if (!preloading) {
            const auto& fs_info = runtime_infos[u32(Shader::SwStage::Fragment)].hw.fs;
            sdata.tes = Shader::Backend::SPIRV::EmitAuxilaryTessShader(
                AuxShaderType::PassthroughTES, fs_info);
        }
        shader_stages.emplace_back(vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eTessellationEvaluation,
            .module = CompileSPV(sdata.tes, instance.GetDevice()),
            .pName = "main",
        });
    }
    // sotc: Profile::barycentric_via_gs: the geometry shader that hands the pixel shader its
    // per-vertex inputs and barycentrics, on triangles without a guest geometry/tess stage.
    const Shader::Info* fs_stage_info = infos[u32(Shader::SwStage::Fragment)];
    const bool triangles = topology == vk::PrimitiveTopology::eTriangleList ||
                           topology == vk::PrimitiveTopology::eTriangleStrip ||
                           topology == vk::PrimitiveTopology::eTriangleFan || is_rect_list ||
                           is_quad_list;
    // Preloaded pipelines take it from the cache: the interpolation data it needs is not stored.
    if (!preloading && profile.barycentric_via_gs && fs_stage_info && triangles &&
        !infos[u32(Shader::SwStage::Geometry)] &&
        !infos[u32(Shader::SwStage::TessellationEval)]) {
        const auto& fs_runtime = runtime_infos[u32(Shader::SwStage::Fragment)].hw.fs;
        if (Shader::Backend::SPIRV::NeedsBarycentricGs(fs_runtime, *fs_stage_info)) {
            sdata.gs = Shader::Backend::SPIRV::EmitBarycentricGeometryShader(fs_runtime,
                                                                             *fs_stage_info);
        }
    }
    // sotc: diagnostics only (see NoteBarycentricGs above); SOTC_BARYCENTRIC_GS_DIAG=0 silences
    // them.
    static const bool gs_diag = [] {
        const char* v = std::getenv("SOTC_BARYCENTRIC_GS_DIAG");
        return !v || v[0] != '0';
    }();
    if (gs_diag && profile.barycentric_via_gs && fs_stage_info) {
        const bool guest_gs = infos[u32(Shader::SwStage::Geometry)] != nullptr;
        const bool guest_tess = infos[u32(Shader::SwStage::TessellationEval)] != nullptr;
        if (!sdata.gs.empty()) {
            NoteBarycentricGs(instance, sdata.gs, fs_stage_info->pgm_hash, preloading);
        } else if (guest_gs || guest_tess || !triangles) {
            // Loads and interpolation qualifiers are not in the pipeline cache: for a preloaded
            // pipeline the need is unknown.
            if (preloading ||
                Shader::Backend::SPIRV::NeedsBarycentricGs(
                    runtime_infos[u32(Shader::SwStage::Fragment)].hw.fs, *fs_stage_info)) {
                NoteBarycentricGsMissing(fs_stage_info->pgm_hash, !preloading,
                                         guest_gs     ? "a guest geometry shader"
                                         : guest_tess ? "guest tessellation"
                                                      : "topology " + vk::to_string(topology));
            }
        }
    }
    if (!sdata.gs.empty()) {
        shader_stages.emplace_back(vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eGeometry,
            .module = CompileSPV(sdata.gs, instance.GetDevice()),
            .pName = "main",
        });
    }
    stage = u32(Shader::SwStage::Fragment);
    if (infos[stage]) {
        shader_stages.emplace_back(vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eFragment,
            .module = modules[stage],
            .pName = "main",
        });
    } else if (runtime_infos[u32(Shader::SwStage::Fragment)].hw.fs.clip_distance_emulation) {
        if (!preloading) {
            const auto& vs = runtime_infos[static_cast<u32>(Shader::SwStage::Vertex)].hw.vs;

            sdata.fragment = Shader::Backend::SPIRV::EmitDiscardFragmentShader(vs.outputs);
        }
        shader_stages.emplace_back(vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eFragment,
            .module = CompileSPV(sdata.fragment, instance.GetDevice()),
            .pName = "main",
        });
    }

    // sotc: 64 where every stage can be pinned to it; on Intel the recompiler's lane count
    // (Instance::RequiredSubgroupSize).
    std::array<vk::PipelineShaderStageRequiredSubgroupSizeCreateInfo, MaxShaderStages>
        subgroup_size_cis{};
    for (size_t i = 0; i < shader_stages.size(); ++i) {
        auto& stage = shader_stages[i];
        const u32 size = instance.RequiredSubgroupSize(stage.stage);
        subgroup_size_cis[i].requiredSubgroupSize = size;
        stage.pNext = size != 0 ? &subgroup_size_cis[i] : nullptr;
    }

    const auto depth_format =
        instance.GetSupportedFormat(LiverpoolToVK::DepthFormat(key.z_format, key.stencil_format),
                                    vk::FormatFeatureFlagBits2::eDepthStencilAttachment);
    std::array<vk::Format, Shader::IR::NumRenderTargets> color_formats;
    for (s32 i = 0; i < key.num_color_attachments; ++i) {
        const auto& col_buf = key.color_buffers[i];
        const auto format = LiverpoolToVK::SurfaceFormat(col_buf.data_format, col_buf.num_format);
        const auto color_format =
            instance.GetSupportedFormat(format, vk::FormatFeatureFlagBits2::eColorAttachment);
        if (!instance.IsFormatSupported(color_format,
                                        vk::FormatFeatureFlagBits2::eColorAttachment)) {
            LOG_WARNING(Render_Vulkan,
                        "color buffer format {} does not support COLOR_ATTACHMENT_BIT",
                        vk::to_string(color_format));
        }
        color_formats[i] = color_format;
    }

    std::array<vk::SampleCountFlagBits, AmdGpu::NUM_COLOR_BUFFERS> color_samples;
    std::ranges::transform(key.color_samples, color_samples.begin(), [&instance](u8 num_samples) {
        return num_samples ? LiverpoolToVK::NumSamples(num_samples, instance.GetColorSampleCounts())
                           : vk::SampleCountFlagBits::e1;
    });
    const vk::AttachmentSampleCountInfoAMD mixed_samples = {
        .colorAttachmentCount = key.num_color_attachments,
        .pColorAttachmentSamples = color_samples.data(),
        .depthStencilAttachmentSamples =
            LiverpoolToVK::NumSamples(key.depth_samples, instance.GetDepthSampleCounts()),
    };

    const vk::PipelineRenderingCreateInfo pipeline_rendering_ci = {
        .pNext = instance.IsMixedDepthSamplesSupported() ? &mixed_samples : nullptr,
        .colorAttachmentCount = key.num_color_attachments,
        .pColorAttachmentFormats = color_formats.data(),
        .depthAttachmentFormat = key.z_format != AmdGpu::DepthBuffer::ZFormat::Invalid
                                     ? depth_format
                                     : vk::Format::eUndefined,
        .stencilAttachmentFormat = key.stencil_format != AmdGpu::DepthBuffer::StencilFormat::Invalid
                                       ? depth_format
                                       : vk::Format::eUndefined,
    };

    std::array<vk::PipelineColorBlendAttachmentState, AmdGpu::NUM_COLOR_BUFFERS> attachments;
    for (u32 i = 0; i < key.num_color_attachments; i++) {
        const auto& control = key.blend_controls[i];

        const auto src_color = LiverpoolToVK::BlendFactor(control.color_src_factor);
        const auto dst_color = LiverpoolToVK::BlendFactor(control.color_dst_factor);
        const auto color_blend = LiverpoolToVK::BlendOp(control.color_func);

        const auto src_alpha = control.separate_alpha_blend
                                   ? LiverpoolToVK::BlendFactor(control.alpha_src_factor)
                                   : src_color;
        const auto dst_alpha = control.separate_alpha_blend
                                   ? LiverpoolToVK::BlendFactor(control.alpha_dst_factor)
                                   : dst_color;
        const auto alpha_blend =
            control.separate_alpha_blend ? LiverpoolToVK::BlendOp(control.alpha_func) : color_blend;

        // Vulkan ignores blend factors for min/max, but a factor that zeroes one operand
        // makes the operation collapse to a plain selection: min(s, 0) is 0 and max(s, 0)
        // is s for normalized alpha. Rewrite those to the equivalent add so the result is
        // exact instead of leaving the other operand to survive.
        auto eff_src_alpha = src_alpha;
        auto eff_dst_alpha = dst_alpha;
        auto eff_alpha_blend = alpha_blend;
        if (alpha_blend == vk::BlendOp::eMin || alpha_blend == vk::BlendOp::eMax) {
            const bool takes_max = alpha_blend == vk::BlendOp::eMax;
            if (src_alpha == vk::BlendFactor::eOne && dst_alpha == vk::BlendFactor::eZero) {
                eff_alpha_blend = vk::BlendOp::eAdd;
                eff_src_alpha = takes_max ? vk::BlendFactor::eOne : vk::BlendFactor::eZero;
                eff_dst_alpha = vk::BlendFactor::eZero;
            } else if (src_alpha == vk::BlendFactor::eZero && dst_alpha == vk::BlendFactor::eOne) {
                eff_alpha_blend = vk::BlendOp::eAdd;
                eff_src_alpha = vk::BlendFactor::eZero;
                eff_dst_alpha = takes_max ? vk::BlendFactor::eOne : vk::BlendFactor::eZero;
            }
        }

        const auto color_scaled_min_max =
            (color_blend == vk::BlendOp::eMin || color_blend == vk::BlendOp::eMax) &&
            (src_color != vk::BlendFactor::eOne || dst_color != vk::BlendFactor::eOne) &&
            !key.color_buffers[i].blend_self_scale;
        const auto alpha_scaled_min_max =
            (eff_alpha_blend == vk::BlendOp::eMin || eff_alpha_blend == vk::BlendOp::eMax) &&
            (eff_src_alpha != vk::BlendFactor::eOne || eff_dst_alpha != vk::BlendFactor::eOne);
        if (color_scaled_min_max || alpha_scaled_min_max) {
            LOG_WARNING(
                Render_Vulkan,
                "Unimplemented use of min/max blend op with blend factor not equal to one.");
        }

        attachments[i] = vk::PipelineColorBlendAttachmentState{
            .blendEnable = control.enable,
            .srcColorBlendFactor = src_color,
            .dstColorBlendFactor = dst_color,
            .colorBlendOp = color_blend,
            .srcAlphaBlendFactor = eff_src_alpha,
            .dstAlphaBlendFactor = eff_dst_alpha,
            .alphaBlendOp = eff_alpha_blend,
            .colorWriteMask =
                instance.IsDynamicColorWriteMaskSupported()
                    ? vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                          vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA
                    : key.write_masks[i],
        };

        // The shader squares its color output for this attachment (see PsColorBuffer), so the
        // factors must not scale the operands again.
        if (key.color_buffers[i].blend_self_scale) {
            LOG_WARNING(
                Render_Vulkan,
                "Emulating scaled min/max blend with squared shader output on attachment {}", i);
            attachments[i].srcColorBlendFactor = vk::BlendFactor::eOne;
            attachments[i].dstColorBlendFactor = vk::BlendFactor::eOne;
        }

        // On GCN GPU there is an additional mask which allows to control color components exported
        // from a pixel shader. A situation possible, when the game may mask out the alpha channel,
        // while it is still need to be used in blending ops. For such cases, HW will default alpha
        // to 1 and perform the blending, while shader normally outputs 0 in the last component.
        // Unfortunatelly, Vulkan doesn't provide any control on blend inputs, so below we detecting
        // such cases and override alpha value in order to emulate HW behaviour.
        const auto has_alpha_masked_out =
            (key.cb_shader_mask.GetMask(i) & AmdGpu::ColorBufferMask::ComponentA) == 0;
        const auto has_src_alpha_in_src_blend = src_color == vk::BlendFactor::eSrcAlpha ||
                                                src_color == vk::BlendFactor::eOneMinusSrcAlpha;
        const auto has_src_alpha_in_dst_blend = dst_color == vk::BlendFactor::eSrcAlpha ||
                                                dst_color == vk::BlendFactor::eOneMinusSrcAlpha;
        if (has_alpha_masked_out && has_src_alpha_in_src_blend) {
            attachments[i].srcColorBlendFactor = src_color == vk::BlendFactor::eSrcAlpha
                                                     ? vk::BlendFactor::eOne
                                                     : vk::BlendFactor::eZero; // 1-A
        }
        if (has_alpha_masked_out && has_src_alpha_in_dst_blend) {
            attachments[i].dstColorBlendFactor = dst_color == vk::BlendFactor::eSrcAlpha
                                                     ? vk::BlendFactor::eOne
                                                     : vk::BlendFactor::eZero; // 1-A
        }
    }

    const vk::PipelineColorBlendStateCreateInfo color_blending = {
        .logicOpEnable =
            instance.IsLogicOpSupported() && key.logic_op != AmdGpu::ColorControl::LogicOp::Copy,
        .logicOp = LiverpoolToVK::LogicOp(key.logic_op),
        .attachmentCount = key.num_color_attachments,
        .pAttachments = attachments.data(),
        .blendConstants = std::array{1.0f, 1.0f, 1.0f, 1.0f},
    };

    // Required by spec unless VK_EXT_extended_dynamic_state3 is supported.
    // In practice, we use dynamic state for all of it.
    constexpr vk::PipelineDepthStencilStateCreateInfo depth_stencil_info = {};

    static const bool feedback_enabled = std::getenv("SOTC_CACHE_FEEDBACK") != nullptr;
    vk::PipelineCreationFeedback feedback{};
    const vk::PipelineCreationFeedbackCreateInfo feedback_info{
        .pNext = &pipeline_rendering_ci, .pPipelineCreationFeedback = &feedback,
    };
    const vk::GraphicsPipelineCreateInfo pipeline_info = {
        .pNext = feedback_enabled ? static_cast<const void*>(&feedback_info) : &pipeline_rendering_ci,
        .stageCount = static_cast<u32>(shader_stages.size()),
        .pStages = shader_stages.data(),
        .pVertexInputState = !instance.IsVertexInputDynamicState() ? &vertex_input_info : nullptr,
        .pInputAssemblyState = &input_assembly,
        .pTessellationState = &tessellation_state,
        .pViewportState = &viewport_info,
        .pRasterizationState = &raster_chain.get(),
        .pMultisampleState = &sdata.multisampling,
        .pDepthStencilState =
            !instance.IsExtendedDynamicState3Supported() ? &depth_stencil_info : nullptr,
        .pColorBlendState = &color_blending,
        .pDynamicState = &dynamic_info,
        .layout = *pipeline_layout,
    };

    // sotc: SOTC_PIPE_TRACE=1: the resources the layout was made from, per stage, right before
    // the pipeline is created (a validation error about the layout follows its own line).
    static const bool pipe_trace = std::getenv("SOTC_PIPE_TRACE") != nullptr;
    if (pipe_trace) {
        std::string line;
        for (const auto* stage : stages) {
            if (stage) {
                line += fmt::format(" [stage {} {:#x}: buffers {} images {} samplers {}]",
                                    u32(stage->sw_stage), stage->pgm_hash, stage->buffers.size(),
                                    stage->images.size(), stage->samplers.size());
            }
        }
        std::fprintf(stderr, "SOTC PIPE TRACE pipeline%s%s\n", preloading ? " (preload)" : "",
                     line.c_str());
    }
    auto [pipeline_result, pipe] = [&] {
        const DriverCacheGate::Use cache_use; // sotc: not while the driver cache is being read
        return device.createGraphicsPipelineUnique(pipeline_cache, pipeline_info);
    }();
    if (feedback_enabled && pipeline_result == vk::Result::eSuccess) {
        std::fprintf(stderr, "SOTC graphics cache feedback %zu flags %u ns %llu\n",
                     std::hash<GraphicsPipelineKey>{}(key), static_cast<u32>(feedback.flags),
                     static_cast<unsigned long long>(feedback.duration));
    }
    if (pipeline_result != vk::Result::eSuccess && preloading) {
        // sotc: the driver can refuse a pipeline rebuilt from the cache (ErrorUnknown on AMD).
        // Left without a handle, the preload drops it and the game compiles it when it is drawn.
        LOG_WARNING(Render_Vulkan, "Cached graphics pipeline {} failed to build: {}", debug_str,
                    vk::to_string(pipeline_result));
        return;
    }
    if (pipeline_result != vk::Result::eSuccess) {
        // sotc: a driver that refuses a pipeline (ErrorUnknown on a Radeon RX 6750 XT near the
        // 4th colossus, AjncSystem issue #397) ended the game here with an assertion. Left
        // without a handle, its draws are skipped (PipelineCache::GetGraphicsPipeline) and it is
        // not saved in the pipeline cache: a missing effect instead of a crash.
        std::fprintf(stderr, "SOTC PIPELINE FAILED graphics %s: %s (its draws are skipped)\n",
                     debug_str.c_str(), vk::to_string(pipeline_result).c_str());
        return;
    }
    pipeline = std::move(pipe);
    SetObjectName(device, *pipeline, "Graphics Pipeline {}", debug_str);
}

GraphicsPipeline::~GraphicsPipeline() = default;

template <typename Attribute, typename Binding>
void GraphicsPipeline::GetVertexInputs(
    VertexInputs<Attribute>& attributes, VertexInputs<Binding>& bindings,
    VertexInputs<vk::VertexInputBindingDivisorDescriptionEXT>& divisors,
    VertexInputs<AmdGpu::Buffer>& guest_buffers, u32 step_rate_0, u32 step_rate_1) const {
    BuildVertexInputs(instance, fetch_shader, stages[u32(Shader::SwStage::Vertex)], attributes,
                      bindings, divisors, guest_buffers, step_rate_0, step_rate_1);
}

// sotc: the body of GetVertexInputs, unchanged, as a static function: the pipeline cache calls
// it for a pipeline that does not exist yet (see the declaration).
template <typename Attribute, typename Binding>
void GraphicsPipeline::BuildVertexInputs(
    const Instance& instance, const Shader::Gcn::FetchShaderData& fetch_shader,
    const Shader::Info* vs_stage, VertexInputs<Attribute>& attributes,
    VertexInputs<Binding>& bindings,
    VertexInputs<vk::VertexInputBindingDivisorDescriptionEXT>& divisors,
    VertexInputs<AmdGpu::Buffer>& guest_buffers, u32 step_rate_0, u32 step_rate_1) {
    using InstanceIdType = Shader::Gcn::VertexAttribute::InstanceIdType;
    if (fetch_shader.Empty() || fetch_shader.attributes.empty()) {
        return;
    }
    const auto& vs_info = *vs_stage;
    for (u32 semantic = 0; semantic < fetch_shader.attributes.size(); ++semantic) {
        const auto& attrib = fetch_shader.attributes[semantic];
        const auto step_rate = attrib.GetStepRate();
        const auto buffer = attrib.GetSharp(vs_info);
        const auto format = LiverpoolToVK::SurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt());
        // sotc: SOTC_FORMAT_LOG=1: a vertex format the driver cannot fetch (AMD legacy driver)
        static const bool format_log = [] {
            const char* v = std::getenv("SOTC_FORMAT_LOG");
            return v && v[0] == '1';
        }();
        if (format_log && !instance.IsFormatSupported(format, vk::FormatFeatureFlagBits2::eVertexBuffer)) {
            static std::atomic<u32> logged{0};
            if (logged.fetch_add(1, std::memory_order_relaxed) < 16) {
                std::fprintf(stderr, "SOTC FORMAT unsupported vertex attribute: %s (data %u, number %u, stride %u)\n",
                             vk::to_string(format).c_str(), u32(buffer.GetDataFmt()),
                             u32(buffer.GetNumberFmt()), u32(buffer.GetStride()));
            }
        }
        attributes.push_back(Attribute{
            .location = semantic,
            .binding = semantic,
            .format = format,
            .offset = 0,
        });
        bindings.push_back(Binding{
            .binding = semantic,
            .stride = buffer.GetStride(),
            .inputRate = step_rate == InstanceIdType::None ? vk::VertexInputRate::eVertex
                                                           : vk::VertexInputRate::eInstance,
        });
        const u32 divisor = step_rate == InstanceIdType::OverStepRate0
                                ? step_rate_0
                                : (step_rate == InstanceIdType::OverStepRate1 ? step_rate_1 : 1);
        if constexpr (std::is_same_v<Binding, vk::VertexInputBindingDescription2EXT>) {
            bindings.back().divisor = divisor;
        } else if (step_rate != InstanceIdType::None) {
            divisors.push_back(vk::VertexInputBindingDivisorDescriptionEXT{
                .binding = semantic,
                .divisor = divisor,
            });
        }
        guest_buffers.emplace_back(buffer);
    }
}

// Declare templated GetVertexInputs for necessary types.
template void GraphicsPipeline::GetVertexInputs(
    VertexInputs<vk::VertexInputAttributeDescription>& attributes,
    VertexInputs<vk::VertexInputBindingDescription>& bindings,
    VertexInputs<vk::VertexInputBindingDivisorDescriptionEXT>& divisors,
    VertexInputs<AmdGpu::Buffer>& guest_buffers, u32 step_rate_0, u32 step_rate_1) const;
template void GraphicsPipeline::GetVertexInputs(
    VertexInputs<vk::VertexInputAttributeDescription2EXT>& attributes,
    VertexInputs<vk::VertexInputBindingDescription2EXT>& bindings,
    VertexInputs<vk::VertexInputBindingDivisorDescriptionEXT>& divisors,
    VertexInputs<AmdGpu::Buffer>& guest_buffers, u32 step_rate_0, u32 step_rate_1) const;
// sotc: the one the pipeline cache calls from its own translation unit.
template void GraphicsPipeline::BuildVertexInputs(
    const Instance& instance, const Shader::Gcn::FetchShaderData& fetch_shader,
    const Shader::Info* vs_stage, VertexInputs<vk::VertexInputAttributeDescription>& attributes,
    VertexInputs<vk::VertexInputBindingDescription>& bindings,
    VertexInputs<vk::VertexInputBindingDivisorDescriptionEXT>& divisors,
    VertexInputs<AmdGpu::Buffer>& guest_buffers, u32 step_rate_0, u32 step_rate_1);

void GraphicsPipeline::BuildDescSetLayout(bool preloading) {
    boost::container::small_vector<vk::DescriptorSetLayoutBinding, 32> bindings;
    u32 binding{};

    for (const auto* stage : stages) {
        if (!stage) {
            continue;
        }
        const auto stage_bit = LogicalStageToStageBit[u32(stage->sw_stage)];
        for (const auto& buffer : stage->buffers) {
            const auto sharp =
                preloading ? AmdGpu::Buffer{}
                           : buffer.GetSharp(*stage); // See for the comment in compute PL creation
            bindings.push_back({
                .binding = binding++,
                .descriptorType = vk::DescriptorType::eStorageBuffer,
                .descriptorCount = 1,
                .stageFlags = stage_bit,
            });
        }
        for (const auto& image : stage->images) {
            const u32 num_bindings = image.NumBindings(*stage);
            bindings.push_back({
                .binding = binding,
                .descriptorType = image.is_written ? vk::DescriptorType::eStorageImage
                                                   : vk::DescriptorType::eSampledImage,
                .descriptorCount = num_bindings,
                .stageFlags = stage_bit,
            });
            binding += num_bindings;
        }
        for (const auto& sampler : stage->samplers) {
            bindings.push_back({
                .binding = binding++,
                .descriptorType = vk::DescriptorType::eSampler,
                .descriptorCount = 1,
                .stageFlags = stage_bit,
            });
        }
    }
    uses_push_descriptors = binding < instance.MaxPushDescriptors();
    const auto flags = uses_push_descriptors
                           ? vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR
                           : vk::DescriptorSetLayoutCreateFlagBits{};
    const vk::DescriptorSetLayoutCreateInfo desc_layout_ci = {
        .flags = flags,
        .bindingCount = static_cast<u32>(bindings.size()),
        .pBindings = bindings.data(),
    };
    auto [layout_result, layout] =
        instance.GetDevice().createDescriptorSetLayoutUnique(desc_layout_ci);
    ASSERT_MSG(layout_result == vk::Result::eSuccess,
               "Failed to create graphics descriptor set layout: {}", vk::to_string(layout_result));
    desc_layout = std::move(layout);
}

} // namespace Vulkan
