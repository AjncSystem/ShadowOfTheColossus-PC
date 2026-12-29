// SPDX-License-Identifier: GPL-2.0-or-later
#include "common/hash.h"
#include "shader_recompiler/archive_layout.h"
#include "shader_recompiler/backend/spirv/emit_spirv_quad_rect.h"
#include "shader_recompiler/info.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/sotc_stats.h"
#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace Vulkan {
namespace {
using Shader::HwStage;
using Shader::SwStage;
struct Stage {
    u64 hash{};
    std::vector<u32> regs, code;
};
struct Pair {
    u32 mode{};
    Stage vs, ps;
};

bool ReadStage(std::ifstream& in, Stage& stage, bool vertex) {
    u32 regs{}, bytes{};
    if (!in.read(reinterpret_cast<char*>(&stage.hash), 8) ||
        !in.read(reinterpret_cast<char*>(&regs), 4) ||
        !in.read(reinterpret_cast<char*>(&bytes), 4) || !stage.hash || regs % 4 ||
        regs < (vertex ? 24u : 44u) || regs > 1024 || bytes < 8 || bytes % 4 || bytes > 262144) {
        return false;
    }
    stage.regs.resize(regs / 4);
    stage.code.resize(bytes / 4);
    return in.read(reinterpret_cast<char*>(stage.regs.data()), regs) &&
           in.read(reinterpret_cast<char*>(stage.code.data()), bytes) &&
           stage.code[0] == 0xbeeb03ff;
}

void Common(Shader::RuntimeInfo& rt, const Stage& stage, bool vertex) {
    rt.Initialize(vertex ? HwStage::Vertex : HwStage::Fragment,
                  vertex ? SwStage::Vertex : SwStage::Fragment);
    AmdGpu::ShaderProgram program{};
    static_assert(sizeof(program.settings) == 8);
    std::memcpy(&program.settings, stage.regs.data(), 8);
    rt.props.num_user_data = program.settings.num_user_regs;
    rt.props.num_input_vgprs = program.settings.vgpr_comp_cnt;
    rt.props.num_allocated_vgprs = program.NumVgprs();
    rt.props.fp_denorm_mode32 = program.settings.fp_denorm_mode32;
    rt.props.fp_denorm_mode16_64 = program.settings.fp_denorm_mode64;
    rt.props.fp_round_mode32 = program.settings.fp_round_mode32;
    rt.props.fp_round_mode16_64 = program.settings.fp_round_mode64;
}

// Reconstruct export and interpolation state from the two linked PSSL headers.
// Attachment formats depend on the pass. This state exists only during driver
// warmup.
bool Configure(const Pair& pair, GraphicsPipelineKey& key, Shader::RuntimeInfo& vertex,
               Shader::RuntimeInfo& fragment) {
    Common(vertex, pair.vs, true);
    if (!pair.ps.hash && Shader::archive_trial)
        vertex.hw.vs.clip_disable = true;
    // The material indirect draw path supplies firstInstance in VS user
    // register 2.
    const char* layout = std::getenv("SOTC_ARCHIVE_LAYOUT");
    const int variant = layout ? std::atoi(layout) : 0;
    if (vertex.props.num_user_data == 3 && !(variant & 1)) {
        vertex.sw.vs.instance_sgpr_offset = 0x4c + 2;
    }
    if (pair.ps.hash) {
        Common(fragment, pair.ps, false);
        const auto& p = pair.ps.regs;
        auto& fs = fragment.hw.fs;
        fs.en_flags = std::bit_cast<AmdGpu::PsInput>(p[4]);
        fs.addr_flags = std::bit_cast<AmdGpu::PsInput>(p[5]);
        fs.front_face_all_bits =
            std::bit_cast<AmdGpu::BarycentricControl>(p[7]).front_face_all_bits;
        fs.num_inputs = p[10] & 255;
        const u32 outputs = (pair.vs.regs[5] >> 8) & 255;
        if (fs.num_inputs > 32 || outputs > 32 || 44 + 2 * fs.num_inputs > p.size() * 4 ||
            24 + 2 * outputs > pair.vs.regs.size() * 4) {
            return false;
        }
        // Input usage slots precede the variable-length semantic tables.
        const auto* vs = reinterpret_cast<const u8*>(pair.vs.regs.data() + pair.vs.regs.size() -
                                                     (outputs + 1) / 2);
        const auto* ps = reinterpret_cast<const u8*>(p.data() + p.size() - (fs.num_inputs + 1) / 2);
        for (u32 i = 0; i < fs.num_inputs; ++i) {
            auto& input = fs.inputs[i];
            input.param_index = i; // shaders without a semantic remap use declaration order
            // A custom interpolant asks for the three raw vertex values.
            input.is_default = (ps[2 * i + 1] & 16) != 0;
            input.is_flat = input.is_default || (ps[2 * i + 1] & 4) != 0;
            input.default_value = ps[2 * i + 1] & 3;
            for (u32 j = 0; j < outputs; ++j) {
                if (vs[2 * j] == ps[2 * i]) {
                    input.param_index = vs[2 * j + 1] & 31;
                    break;
                }
            }
        }
        fs.z_export_format = static_cast<AmdGpu::ShaderExportFormat>(p[2] & 15);
        fs.mrtz_mask = (p[8] & 1) | ((p[8] & 6) ? 2 : 0) | ((p[8] >> 6) & 4);
        fs.early_fragment_tests = (p[8] & 16) && !fs.mrtz_mask;
        if (Shader::archive_trial == 3 && !fs.mrtz_mask) {
            fs.early_fragment_tests = !fs.early_fragment_tests;
        }
    }
    key.prim_type = AmdGpu::PrimitiveType::TriangleList;
    key.polygon_mode = AmdGpu::PolygonMode::Fill;
    key.clip_space = AmdGpu::ClipSpace::ZeroToW;
    key.depth_clamp_enable = true;
    key.z_format = AmdGpu::DepthBuffer::ZFormat::Z32Float;
    key.stencil_format = AmdGpu::DepthBuffer::StencilFormat::Stencil8;
    key.logic_op = AmdGpu::ColorControl::LogicOp::Copy;
    key.num_samples = key.depth_samples = 1;
    if (!pair.ps.hash) {
        // The full-screen clear uses a rectangle with no fragment exports.
        // The renderer expands its three vertices with auxiliary tessellation.
        if (Shader::archive_trial >= 2) {
            key.prim_type = AmdGpu::PrimitiveType::RectList;
            vertex.sw.vs.tess_emulated_primitive = true;
            if (Shader::archive_trial >= 4) {
                key.z_format = AmdGpu::DepthBuffer::ZFormat::Invalid;
                key.stencil_format = AmdGpu::DepthBuffer::StencilFormat::Invalid;
                key.depth_clamp_enable = false;
            }
        }
        return true;
    }
    auto& fs = fragment.hw.fs;
    key.cb_shader_mask.raw = pair.ps.regs[9];
    if (Shader::archive_trial == 5) {
        // Depth and storage-only variants of color passes have no live MRTs.
        key.cb_shader_mask.raw = 0;
        return true;
    }
    if ((!pair.mode && Shader::archive_trial < 8) ||
        (pair.mode == 3 && Shader::archive_trial >= 8 && variant < 2)) {
        return true;
    }
    using D = AmdGpu::DataFormat;
    using N = AmdGpu::NumberFormat;
    constexpr D gbuffer[] = {D::Format32,    D::Format32,    D::Format32, D::Format32,
                             D::Format16_16, D::Format32_32, D::Format32};
    for (u32 i = 0; i < 8; ++i) {
        const u32 mask = key.cb_shader_mask.GetMask(i);
        if (!mask) {
            continue;
        }
        auto& color = key.color_buffers[i];
        const bool deferred = Shader::archive_trial >= 8 && key.cb_shader_mask.GetMask(6) &&
                              key.cb_shader_mask.GetMask(0) == 1;
        const bool packed = (pair.mode == 1 || deferred) && i < 7;
        color.data_format = packed ? gbuffer[i] : D::Format16_16_16_16;
        color.num_format = packed && i != 4 ? N::Uint : N::Float;
        color.export_format =
            static_cast<AmdGpu::ShaderExportFormat>((pair.ps.regs[3] >> (4 * i)) & 15);
        color.swizzle = AmdGpu::IdentityMapping;
        if (Shader::archive_trial >= 8 && key.cb_shader_mask.GetMask(0) != 1 &&
            key.cb_shader_mask.GetMask(4)) {
            color.data_format = D::Format16_16_16_16;
            color.num_format = N::Float;
            if (i == 1)
                color.data_format = D::Format16_16;
            if (i == 2 || i == 3 || i == 6) {
                color.data_format = D::Format32;
                color.num_format = N::Uint;
            }
            if (i == 4) {
                color.data_format = D::Format8;
                color.num_format = N::Unorm;
            }
            if (i > 0)
                color.swizzle.a = color.swizzle.b = AmdGpu::CompSwizzle::Zero;
            if (i == 5) {
                color.data_format = D::Format32_32;
                color.num_format = N::Uint;
            }
            if (i > 1 && i != 5)
                color.swizzle.g = AmdGpu::CompSwizzle::Zero;
        }
        if (packed && !(Shader::archive_trial >= 8 && key.cb_shader_mask.GetMask(0) != 1)) {
            color.swizzle.a = color.swizzle.b = AmdGpu::CompSwizzle::Zero;
            if (i != 4 && i != 5) {
                color.swizzle.g = AmdGpu::CompSwizzle::Zero;
            }
        }
        key.color_samples[i] = 1;
        if (pair.mode == 3) {
            auto& blend = key.blend_controls[i];
            blend.enable = blend.separate_alpha_blend = 1;
            blend.color_src_factor = blend.color_dst_factor =
                AmdGpu::BlendControl::BlendFactor::One;
            blend.alpha_src_factor = AmdGpu::BlendControl::BlendFactor::One;
        }
        key.write_masks[i] = vk::ColorComponentFlags{15u};
        fs.color_buffers[i] = color;
    }
    return true;
}
} // namespace

void PipelineCache::WarmUpArchiveGraphics(const char* path) {
    std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
    u32 magic{}, count{};
    if (!in.read(reinterpret_cast<char*>(&magic), 4) || magic != 0x31574753 ||
        !in.read(reinterpret_cast<char*>(&count), 4) || count > 65536) {
        std::_Exit(2);
    }
    std::vector<Pair> pairs(count);
    for (auto& pair : pairs) {
        if (!in.read(reinterpret_cast<char*>(&pair.mode), 4) || pair.mode > 4 ||
            !ReadStage(in, pair.vs, true) || (pair.mode != 4 && !ReadStage(in, pair.ps, false)) ||
            in.tellg() > 512 * 1024 * 1024) {
            std::_Exit(2);
        }
    }
    std::atomic<u32> next{}, built{}, translated{};
    SotcStats::warmup_done.store(0);
    SotcStats::warmup_total.store(count);
    auto compile = [&](const Pair& pair, u32 vertex_trial = UINT32_MAX) {
        GraphicsPipelineKey key;
        constexpr auto v = u32(SwStage::Vertex), f = u32(SwStage::Fragment);
        std::array<Shader::RuntimeInfo, MaxShaderStages> runtimes{};
        if (!Configure(pair, key, runtimes[v], runtimes[f])) {
            return;
        }
        AsyncPipelineJob::Translate ps{}, vs{};
        ps.archive_candidate = vs.archive_candidate = true;
        ps.hw_stage = HwStage::Fragment;
        ps.sw_stage = SwStage::Fragment;
        ps.hash = pair.ps.hash;
        ps.code = pair.ps.code;
        ps.runtime_info = runtimes[f];
        if (ps.hash) {
            RunAsyncTranslate(ps);
            if (ps.failed || !ps.module)
                return;
            ps.new_program->info.AddBindings(vs.start);
        }
        const auto device = instance.GetDevice();
        vs.hw_stage = HwStage::Vertex;
        vs.sw_stage = SwStage::Vertex;
        vs.hash = pair.vs.hash;
        vs.code = pair.vs.code;
        vs.runtime_info = runtimes[v];
        if (vertex_trial != UINT32_MAX)
            Shader::archive_trial = vertex_trial;
        RunAsyncTranslate(vs);
        if (!vs.failed && vs.module) {
            if (std::getenv("SOTC_ARCHIVE_REPORT")) {
                std::fprintf(
                    stderr, "SOTC stage pair %016llx %016llx %016llx %016llx\n",
                    static_cast<unsigned long long>(vs.hash),
                    static_cast<unsigned long long>(ps.hash),
                    static_cast<unsigned long long>(XXH3_64bits(vs.spv.data(), vs.spv.size() * 4)),
                    static_cast<unsigned long long>(XXH3_64bits(ps.spv.data(), ps.spv.size() * 4)));
            }
            ++translated;
            key.stage_hashes[v] = HashCombine(vs.hash, 0);
            if (ps.hash) {
                key.stage_hashes[f] = HashCombine(ps.hash, 0);
                key.mrt_mask = ps.new_program->info.mrt_mask;
            }
            key.num_color_attachments = std::bit_width(key.mrt_mask);
            std::array<const Shader::Info*, MaxShaderStages> stages{};
            std::array<vk::ShaderModule, MaxShaderStages> shaders{};
            stages[v] = &vs.new_program->info;
            if (ps.hash)
                stages[f] = &ps.new_program->info;
            shaders[v] = vs.module;
            shaders[f] = ps.module;
            GraphicsPipeline::SerializationSupport data{};
            if (key.prim_type == AmdGpu::PrimitiveType::RectList) {
                using namespace Shader::Backend::SPIRV;
                data.tcs = EmitAuxilaryTessShader(AuxShaderType::RectListTCS, runtimes[f].hw.fs);
                data.tes = EmitAuxilaryTessShader(AuxShaderType::PassthroughTES, runtimes[f].hw.fs);
            }
            data.multisampling.rasterizationSamples = vk::SampleCountFlagBits::e1;
            {
                GraphicsPipeline pipeline(instance, scheduler, desc_heap, profile, key,
                                          *pipeline_cache, stages, runtimes, nullptr, shaders, data,
                                          true, true);
                if (pipeline.Handle()) {
                    ++built;
                }
            }
            device.destroyShaderModule(vs.module);
        }
        device.destroyShaderModule(ps.module);
    };
    std::vector<std::jthread> workers;
    for (size_t i = 0; i < std::max<size_t>(1, async_workers.size()); ++i) {
        workers.emplace_back([&] {
            for (;;) {
                const u32 n = next.fetch_add(1);
                if (n >= count) {
                    break;
                }
                const auto& pair = pairs[n];
                Shader::archive_extra_trials = 0;
                // Depth-only draws have no packed lighting attachments.
                const u32 trials = pair.mode == 0 ? 2 : pair.mode == 1 ? 3 : 6;
                for (u32 trial = 0; trial < trials; ++trial) {
                    Shader::archive_trial = trial;
                    compile(pair);
                }
                // Additional mesh layouts, including constant vertex attributes.
                Shader::archive_trial = 6;
                compile(pair);
                Shader::archive_trial = 7;
                compile(pair);
                for (u32 i = 0; i < Shader::archive_extra_trials; ++i) {
                    // The standard seven-target G-buffer already has its color
                    // formats in trial 6. Only vary its vertex streams.
                    constexpr u32 standard_gbuffer_mask = 0x01331111;
                    if (pair.mode >= 2 || (pair.mode == 0 && pair.ps.regs[9]) ||
                        (pair.mode == 1 && pair.ps.regs[9] != standard_gbuffer_mask)) {
                        Shader::archive_trial = 8 + i;
                        compile(pair);
                    }
                    if (pair.mode != 3 && pair.mode != 4) {
                        Shader::archive_trial = 6;
                        compile(pair, 8 + i);
                        if (pair.mode == 1 && (pair.ps.regs[10] & 255) <= 4) {
                            Shader::archive_trial = 2;
                            compile(pair, 8 + i);
                        }
                    }
                }
                const auto done = ++SotcStats::warmup_done;
                if (done % 512 == 0) {
                    std::fprintf(stderr, "SOTC graphics progress %u/%u\n", done, count);
                }
            }
        });
    }
    workers.clear();
    SotcStats::warmup_total.store(0);
    std::fprintf(stderr, "SOTC archive graphics: %u pairs, %u translated, %u built\n", count,
                 translated.load(), built.load());
}
} // namespace Vulkan
