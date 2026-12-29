// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdlib>
#include <cstring>
#include <ranges>
#include <xxhash.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <unordered_set>
#include "bbport_toggles.h"
#include "common/elf_info.h"
#include "common/assert_scope.h"
#include "common/hash.h"
#include "common/io_file.h"
#include "common/path_util.h"
#include "common/thread.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/archive_layout.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/cache_storage.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_serialization.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/sotc_stats.h"

namespace Vulkan {

// sotc: the saved driver pipeline cache (PipelineCache::SaveDriverCache).
static bool DriverCacheEnabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("SOTC_DRIVER_CACHE");
        return !v || v[0] != '0';
    }();
    return enabled;
}

// sotc: the quiet mode's save while playing (SaveDriverCacheQuiet): the seconds without any
// pipeline creation it waits for. SOTC_DRIVER_CACHE_IDLE_SAVE=0 turns it off (the cache is then
// only saved when the window is closed), another number changes the seconds.
static constexpr s64 DriverCacheDefaultQuietSeconds = 10;
static std::filesystem::path DriverCacheSavingMarkerPath();

/// sotc: the reads while playing that did not return, in a row: the marker file holds one byte
/// per attempt and is removed by a read that returns. An empty marker (written before the count
/// existed) is one.
static u64 DriverCacheUnfinishedReads() {
    std::error_code ec;
    const auto path = DriverCacheSavingMarkerPath();
    if (!std::filesystem::exists(path, ec) || ec) {
        return 0;
    }
    const auto size = std::filesystem::file_size(path, ec);
    return ec ? 1 : std::max<u64>(size, 1);
}

static s64 DriverCacheIdleSaveSeconds() {
    static const s64 seconds = [] {
        const char* v = std::getenv("SOTC_DRIVER_CACHE_IDLE_SAVE");
        if (v) {
            return s64{std::clamp(std::atoi(v), 0, 3600)};
        }
        // sotc: that the crash came from reading the cache while pipelines were being created is
        // not proven (the community build with a lock still crashed). SaveDriverCacheQuiet leaves
        // a marker file around its read while playing: one that is still there means the process
        // ended inside it. Two in a row are taken for the driver, and this install then saves
        // only when the window is closed, instead of crashing 10 s after the preload at every
        // start. Setting the variable tries again (a read that returns removes the marker).
        // sotc: one alone must not do that: the process also ends inside the read when it is
        // killed (launcher stop, Task Manager), when another thread crashes, or when the window
        // is closed during a read of more than 2 s, and nothing but the idle save itself removes
        // the marker (it would stay off for good).
        const u64 unfinished = DriverCacheUnfinishedReads();
        if (unfinished >= 2) {
            std::fprintf(stderr,
                         "SOTC driver cache: the last %llu saves while playing did not finish "
                         "(sotc_vk_pipelines.saving): saving only when the window is closed. "
                         "SOTC_DRIVER_CACHE_IDLE_SAVE=%lld tries it again\n",
                         static_cast<unsigned long long>(unfinished),
                         static_cast<long long>(DriverCacheDefaultQuietSeconds));
            return s64{0};
        }
        if (unfinished == 1) {
            std::fprintf(stderr,
                         "SOTC driver cache: the last save while playing did not finish "
                         "(sotc_vk_pipelines.saving): trying once more, a second one in a row "
                         "turns the save while playing off\n");
        }
        return DriverCacheDefaultQuietSeconds;
    }();
    return seconds;
}

/// sotc: the PipelineCache SaveDriverCacheAtExit saves (quiet mode only).
static std::atomic<PipelineCache*> driver_cache_at_exit{nullptr};

void SaveDriverCacheAtExit() {
    if (PipelineCache* cache = driver_cache_at_exit.load(std::memory_order_acquire)) {
        cache->SaveDriverCacheQuiet(true);
    }
}

static std::filesystem::path DriverCachePath() {
    const auto dir = Common::FS::GetUserPath(Common::FS::PathType::CacheDir);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir / "sotc_vk_pipelines.bin";
}

/// sotc: exists while SaveDriverCacheQuiet reads the driver's cache during play, one byte per
/// read in a row that did not return (see DriverCacheIdleSaveSeconds).
static std::filesystem::path DriverCacheSavingMarkerPath() {
    auto path = DriverCachePath();
    path.replace_extension(".saving");
    return path;
}

using Shader::HwStage;
using Shader::Output;
using Shader::SwStage;

constexpr static auto SpirvVersion1_6 = 0x00010600U;

constexpr static std::array DescriptorHeapSizes = {
    vk::DescriptorPoolSize{vk::DescriptorType::eUniformBuffer, 512},
    vk::DescriptorPoolSize{vk::DescriptorType::eStorageBuffer, 8192},
    vk::DescriptorPoolSize{vk::DescriptorType::eSampledImage, 8192},
    vk::DescriptorPoolSize{vk::DescriptorType::eStorageImage, 1024},
    vk::DescriptorPoolSize{vk::DescriptorType::eSampler, 1024},
};

static u32 MapOutputs(std::span<Shader::OutputMap, 3> outputs, const AmdGpu::VsOutputControl& ctl) {
    u32 num_outputs = 0;

    if (ctl.vs_out_misc_enable) {
        auto& misc_vec = outputs[num_outputs++];
        misc_vec[0] = ctl.use_vtx_point_size ? Output::PointSize : Output::None;
        misc_vec[1] = ctl.use_vtx_edge_flag
                          ? Output::EdgeFlag
                          : (ctl.use_vtx_gs_cut_flag ? Output::GsCutFlag : Output::None);
        misc_vec[2] =
            ctl.use_vtx_kill_flag
                ? Output::KillFlag
                : (ctl.use_vtx_render_target_idx ? Output::RenderTargetIndex : Output::None);
        misc_vec[3] = ctl.use_vtx_viewport_idx ? Output::ViewportIndex : Output::None;
    }

    if (ctl.vs_out_ccdist0_enable) {
        auto& ccdist0 = outputs[num_outputs++];
        ccdist0[0] = ctl.IsClipDistEnabled(0)
                         ? Output::ClipDist0
                         : (ctl.IsCullDistEnabled(0) ? Output::CullDist0 : Output::None);
        ccdist0[1] = ctl.IsClipDistEnabled(1)
                         ? Output::ClipDist1
                         : (ctl.IsCullDistEnabled(1) ? Output::CullDist1 : Output::None);
        ccdist0[2] = ctl.IsClipDistEnabled(2)
                         ? Output::ClipDist2
                         : (ctl.IsCullDistEnabled(2) ? Output::CullDist2 : Output::None);
        ccdist0[3] = ctl.IsClipDistEnabled(3)
                         ? Output::ClipDist3
                         : (ctl.IsCullDistEnabled(3) ? Output::CullDist3 : Output::None);
    }

    if (ctl.vs_out_ccdist1_enable) {
        auto& ccdist1 = outputs[num_outputs++];
        ccdist1[0] = ctl.IsClipDistEnabled(4)
                         ? Output::ClipDist4
                         : (ctl.IsCullDistEnabled(4) ? Output::CullDist4 : Output::None);
        ccdist1[1] = ctl.IsClipDistEnabled(5)
                         ? Output::ClipDist5
                         : (ctl.IsCullDistEnabled(5) ? Output::CullDist5 : Output::None);
        ccdist1[2] = ctl.IsClipDistEnabled(6)
                         ? Output::ClipDist6
                         : (ctl.IsCullDistEnabled(6) ? Output::CullDist6 : Output::None);
        ccdist1[3] = ctl.IsClipDistEnabled(7)
                         ? Output::ClipDist7
                         : (ctl.IsCullDistEnabled(7) ? Output::CullDist7 : Output::None);
    }

    return num_outputs;
}

const Shader::RuntimeInfo& PipelineCache::BuildRuntimeInfo(HwStage stage, SwStage l_stage) {
    auto& info = runtime_infos[u32(l_stage)];
    const auto& regs = liverpool->regs;
    const auto BuildCommon = [&](const auto& program) {
        info.props.num_user_data = program.settings.num_user_regs;
        info.props.num_input_vgprs = program.settings.vgpr_comp_cnt;
        info.props.num_allocated_vgprs = program.NumVgprs();
        info.props.fp_denorm_mode32 = program.settings.fp_denorm_mode32;
        info.props.fp_denorm_mode16_64 = program.settings.fp_denorm_mode64;
        info.props.fp_round_mode32 = program.settings.fp_round_mode32;
        info.props.fp_round_mode16_64 = program.settings.fp_round_mode64;
    };
    info.Initialize(stage, l_stage);
    switch (stage) {
    case HwStage::Local: {
        BuildCommon(regs.ls_program);
        Shader::TessellationDataConstantBuffer tess_constants{};
        const auto* hull_info = infos[u32(SwStage::TessellationControl)];
        hull_info->ReadTessConstantBuffer(tess_constants);
        info.hw.ls.ls_stride = tess_constants.ls_stride;
        break;
    }
    case HwStage::Hull:
        BuildCommon(regs.hs_program);
        break;
    case HwStage::Export:
        BuildCommon(regs.es_program);
        info.hw.es.vertex_data_size = regs.vgt_esgs_ring_itemsize;
        break;
    case HwStage::Geometry: {
        BuildCommon(regs.gs_program);
        info.hw.gs.num_outputs = MapOutputs(info.hw.gs.outputs, regs.vs_output_control);
        info.hw.gs.output_vertices = regs.vgt_gs_max_vert_out;
        info.hw.gs.num_invocations =
            regs.vgt_gs_instance_cnt.IsEnabled() ? regs.vgt_gs_instance_cnt.count : 1;
        if (regs.stage_enable.raw == AmdGpu::ShaderStageEnable::LsHsEsGs) {
            info.hw.gs.in_primitive = [&]() {
                switch (regs.tess_config.topology) {
                case AmdGpu::TessellationTopology::Point:
                    return AmdGpu::PrimitiveType::PointList;
                case AmdGpu::TessellationTopology::Line:
                    return AmdGpu::PrimitiveType::LineList;
                case AmdGpu::TessellationTopology::TriangleCw:
                case AmdGpu::TessellationTopology::TriangleCcw:
                    return AmdGpu::PrimitiveType::TriangleList;
                default:
                    UNREACHABLE();
                }
            }();
        } else {
            info.hw.gs.in_primitive = regs.primitive_type;
        }
        for (u32 stream_id = 0; stream_id < Shader::GsMaxOutputStreams; ++stream_id) {
            info.hw.gs.out_primitive[stream_id] =
                regs.vgt_gs_out_prim_type.GetPrimitiveType(stream_id);
        }
        info.hw.gs.in_vertex_data_size = regs.vgt_esgs_ring_itemsize;
        info.hw.gs.out_vertex_data_size = regs.vgt_gs_vert_itemsize[0];
        info.hw.gs.mode = regs.vgt_gs_mode.mode;
        const auto params_vc = AmdGpu::GetParams(regs.vs_program);
        info.hw.gs.vs_copy = params_vc.code;
        info.hw.gs.vs_copy_hash = params_vc.hash;
        DumpShader(info.hw.gs.vs_copy, info.hw.gs.vs_copy_hash, Shader::HwStage::Vertex, 0,
                   "copy.bin");
        break;
    }
    case HwStage::Vertex: {
        BuildCommon(regs.vs_program);
        info.hw.vs.user_clip_plane_mask = regs.clipper_control.user_clip_plane_enable;
        info.hw.vs.num_outputs = MapOutputs(info.hw.vs.outputs, regs.vs_output_control);
        info.hw.vs.emulate_depth_negative_one_to_one =
            !instance.IsDepthClipControlSupported() &&
            regs.clipper_control.clip_space == AmdGpu::ClipSpace::MinusWToW;
        info.hw.vs.clip_disable = regs.IsClipDisabled();
        break;
    }
    case HwStage::Fragment: {
        BuildCommon(regs.ps_program);
        info.hw.fs.en_flags = regs.ps_input_ena;
        info.hw.fs.addr_flags = regs.ps_input_addr;
        info.hw.fs.num_inputs = regs.num_interp;
        info.hw.fs.front_face_all_bits = regs.barycentric_control.front_face_all_bits;
        info.hw.fs.num_samples =
            regs.ps_input_addr.sample_coverage_ena && regs.ps_input_ena.sample_coverage_ena
                ? regs.aa_config.NumSamples()
                : 1;
        info.hw.fs.z_export_format = regs.z_export_format;
        u8 stencil_ref_export_enable = regs.depth_shader_control.stencil_op_val_export_enable |
                                       regs.depth_shader_control.stencil_test_val_export_enable;
        info.hw.fs.mrtz_mask = regs.depth_shader_control.z_export_enable |
                               (stencil_ref_export_enable << 1) |
                               (regs.depth_shader_control.mask_export_enable << 2) |
                               (regs.depth_shader_control.coverage_to_mask_enable << 3);
        // GCN tests depth/stencil before the pixel shader when Z_ORDER asks for it, so fragments
        // that fail never run. A Vulkan shader with storage writes needs EarlyFragmentTests for
        // that; without it the writes of failing fragments land too (SotC deferred decals paint
        // their whole box footprint into the G-buffer: rectangles on the ground). Not with a
        // depth, stencil ref or sample mask export (mrtz_mask bits 0-2), the tests need them.
        // From Pink-shadPS4 (luizgustavs). SotC only (EU and US); SOTC_EARLY_Z=0/1 overrides.
        static const bool early_z_enabled = [] {
            const char* v = std::getenv("SOTC_EARLY_Z");
            const bool on = v ? std::atoi(v) != 0 : Common::ElfInfo::Instance().IsSotc();
            std::fprintf(stderr, "SOTC early fragment tests: %s\n", on ? "on" : "off");
            return on;
        }();
        const auto z_order = regs.depth_shader_control.z_order;
        info.hw.fs.early_fragment_tests =
            early_z_enabled &&
            (z_order == AmdGpu::ZOrder::EarlyZLateZ || z_order == AmdGpu::ZOrder::EarlyZReZ) &&
            (info.hw.fs.mrtz_mask & 0b111) == 0;
        const auto& cb0_blend = regs.blend_control[0];
        if (cb0_blend.enable) {
            info.hw.fs.dual_source_blending =
                LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.color_dst_factor) ||
                LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.color_src_factor);
            if (cb0_blend.separate_alpha_blend) {
                info.hw.fs.dual_source_blending |=
                    LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.alpha_dst_factor) ||
                    LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.alpha_src_factor);
            }
        } else {
            info.hw.fs.dual_source_blending = false;
        }
        const auto& ps_inputs = regs.ps_inputs;
        for (u32 i = 0; i < regs.num_interp; i++) {
            info.hw.fs.inputs[i] = {
                .param_index = u8(ps_inputs[i].input_offset),
                .is_default = bool(ps_inputs[i].use_default),
                .is_flat = bool(ps_inputs[i].flat_shade),
                .default_value = u8(ps_inputs[i].default_value),
            };
        }
        for (u32 i = 0; i < Shader::MaxColorBuffers; i++) {
            info.hw.fs.color_buffers[i] = graphics_key.color_buffers[i];
        }
        // Lowered user clip planes ride the same emulation path as guest-exported distances, so
        // the fragment side arms whenever the hardware vertex stage lowers them, keeping its input
        // locations in sync with the shifted vertex outputs.
        const bool lowers_user_clip_planes =
            regs.clipper_control.user_clip_plane_enable &&
            !regs.stage_enable.IsStageEnabled(static_cast<u32>(HwStage::Geometry));
        info.hw.fs.clip_distance_emulation =
            ((regs.vs_output_control.clip_distance_enable &&
              !regs.stage_enable.IsStageEnabled(static_cast<u32>(HwStage::Local))) ||
             lowers_user_clip_planes) &&
            profile.needs_clip_distance_emulation;
        break;
    }
    case HwStage::Compute: {
        const auto& cs_pgm = cs_override ? *cs_override : liverpool->GetCsRegs();
        info.props.num_user_data = cs_pgm.settings.num_user_regs;
        info.props.num_allocated_vgprs = cs_pgm.settings.num_vgprs * 4;
        info.props.fp_denorm_mode32 = cs_pgm.settings.fp_denorm_mode32;
        info.props.fp_denorm_mode16_64 = cs_pgm.settings.fp_denorm_mode64;
        info.props.fp_round_mode32 = cs_pgm.settings.fp_round_mode32;
        info.props.fp_round_mode16_64 = cs_pgm.settings.fp_round_mode64;
        info.hw.cs.workgroup_size = {cs_pgm.num_thread_x.full, cs_pgm.num_thread_y.full,
                                     cs_pgm.num_thread_z.full};
        info.hw.cs.tgid_enable = {cs_pgm.IsTgidEnabled(0), cs_pgm.IsTgidEnabled(1),
                                  cs_pgm.IsTgidEnabled(2)};
        info.hw.cs.shared_memory_size = cs_pgm.SharedMemSize();
        break;
    }
    default:
        break;
    }
    switch (l_stage) {
    case SwStage::Vertex:
        info.sw.vs.step_rate_0 = regs.vgt_instance_step_rate_0;
        info.sw.vs.step_rate_1 = regs.vgt_instance_step_rate_1;
        info.sw.vs.vertex_sgpr_offset = draw_indirect_params.vertex_sgpr_offset;
        info.sw.vs.instance_sgpr_offset = draw_indirect_params.instance_sgpr_offset;
        info.sw.vs.tess_emulated_primitive =
            regs.primitive_type == AmdGpu::PrimitiveType::RectList ||
            regs.primitive_type == AmdGpu::PrimitiveType::QuadList;
        break;
    case SwStage::TessellationControl: {
        info.sw.tcs.num_input_control_points = regs.ls_hs_config.hs_input_control_points;
        info.sw.tcs.num_threads = regs.ls_hs_config.hs_output_control_points;
        info.sw.tcs.tess_type = regs.tess_config.type;
        info.sw.tcs.offchip_lds_enable = regs.hs_program.settings.oc_lds_en;
        break;
    }
    case SwStage::TessellationEval: {
        info.sw.tes.tess_type = regs.tess_config.type;
        info.sw.tes.tess_topology = regs.tess_config.topology;
        info.sw.tes.tess_partitioning = regs.tess_config.partitioning;
        break;
    }
    default:
        break;
    }
    return info;
}

// sotc: SOTC_ASYNC_SHADERS=0 builds every graphics pipeline on the command processor, as
// before (draws are never skipped for a pipeline being built).
static bool AsyncShadersEnabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("SOTC_ASYNC_SHADERS");
        return !v || v[0] != '0';
    }();
    return enabled;
}

// sotc: SOTC_ASYNC_TRANSLATE=0 translates every graphics shader on the command processor (see
// AsyncPipelineJob::Translate).
static bool AsyncTranslateEnabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("SOTC_ASYNC_TRANSLATE");
        return !v || v[0] != '0';
    }();
    return enabled;
}

// sotc: SOTC_ASYNC_COMPUTE=0 builds compute pipelines on the command processor (see
// AsyncPipelineJob).
static bool AsyncComputeEnabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("SOTC_ASYNC_COMPUTE");
        return !v || v[0] != '0';
    }();
    return enabled;
}

// sotc: SOTC_ASYNC_NO_VIDS=0: without VK_EXT_vertex_input_dynamic_state (older AMD drivers)
// every graphics pipeline is built on the command processor, as before. The vertex inputs are
// part of the pipeline there and are read from the draw's vertex buffer sharps, so no pipeline
// was eligible for the workers: 882 builds of 30-350 ms in 12 minutes in a user's log (RX 570).
// It also keeps shader translation on the command processor there (see async_translate_ok).
static bool AsyncNoVidsEnabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("SOTC_ASYNC_NO_VIDS");
        return !v || v[0] != '0';
    }();
    return enabled;
}

PipelineCache::PipelineCache(const Instance& instance_, Scheduler& scheduler_,
                             AmdGpu::Liverpool* liverpool_, u32 sparse_page_shift)
    : instance{instance_}, scheduler{scheduler_}, liverpool{liverpool_},
      desc_heap{instance, scheduler.GetWorkSemaphore(), DescriptorHeapSizes} {
    const auto& vk12_props = instance.GetVk12Properties();
    // NVIDIA's shader compiler (seen on 617.14) hits a breakpoint on any OpFDiv in a shader
    // with RoundingModeRTZ for that width, killing the process. Prefer default rounding there.
    // sotc: test switches for the AMD GCN dust flashes: translate the shaders as for NVIDIA, all at
    // once (SOTC_AMD_AS_NV=1) or one by one (SOTC_NO_RTZ, SOTC_MANUAL_INTERP, SOTC_NO_EXPLICIT_VERTEX,
    // SOTC_CLIP_EMU). Their cache goes to a folder of its own (cache_storage.cpp, ShaderTestTag).
    const auto test_on = [](const char* name) {
        const char* all = std::getenv("SOTC_AMD_AS_NV");
        const char* v = std::getenv(name);
        return (all && all[0] == '1') || (v && v[0] == '1');
    };
    const bool rtz_usable = instance.GetDriverID() != vk::DriverId::eNvidiaProprietary && !test_on("SOTC_NO_RTZ");
    // sotc: the LDS barriers are also needed on AMD running the shaders 64 wide. GCN (RX 470-590,
    // Vega) has no 32-wide waves, so the 32-wide path never engages there, and its compiler may
    // move LDS reads before other lanes' writes just the same: white, flickering characters and
    // smoke, fog colours that changed every run (issues #152, #187, #201). The unofficial
    // SotC-AMD-Fix layer (raulbezerro-dev) fixed it there by reporting the NVIDIA driver, which
    // turns these barriers on. SOTC_AMD64_LDS=0 turns it off.
    const bool amd64_lds = [&] {
        const char* v = std::getenv("SOTC_AMD64_LDS");
        return (!v || std::atoi(v) != 0) && instance.GetVendorID() == 0x1002 &&
               instance.SubgroupSize() >= 64;
    }();
    if (amd64_lds) {
        std::fprintf(stderr, "GPU: LDS barriers on for 64-wide AMD (SOTC_AMD64_LDS=0: off)\n");
    }
    if (instance.IsAmdWave32Forced()) {
        std::fprintf(stderr, "GPU: AMD wave32 on: shaders lowered for 32 lanes, LDS barriers on "
                             "(SOTC_AMD_WAVE32)\n");
    }
    // Wave64 uniform branches on every driver. Tested on a Radeon RX 6650 XT (32-wide path):
    // off, the shadows next to the Wander and Agro on grass get horizontal stripes; on, the
    // image is right and the characters are not black in the shade (save with 5 colossi).
    Shader::Optimization::SetWave64UniformBranchesDefault(true);
    // sotc: SotC interpolates most pixel shader inputs by hand from their three vertex values.
    // Without fragment shader barycentrics (NVIDIA GTX 10xx: no textures, black geometry, issues
    // #57/#68/#102) an auxiliary geometry shader provides them (SOTC_BARYCENTRIC_GS=0 turns it
    // off). SOTC_NO_BARYCENTRIC=1 acts as if the GPU had neither extension, to test that path.
    const auto env_is = [](const char* name, const char* value) {
        const char* v = std::getenv(name);
        return v && std::strcmp(v, value) == 0;
    };
    const bool no_barycentric = env_is("SOTC_NO_BARYCENTRIC", "1");
    const bool khr_barycentric = instance_.IsFragmentShaderBarycentricSupported() && !no_barycentric;
    const bool amd_explicit_vertex = instance_.IsAmdShaderExplicitVertexParameterSupported() && !no_barycentric &&
                                     !test_on("SOTC_NO_EXPLICIT_VERTEX");
    // sotc: Intel Arc A-series (Alchemist) has no fragment shader barycentrics either on Intel's
    // Windows driver: geometry black and ~9 FPS (issue #491). Mesa's ANV (Linux) is included too:
    // where it exposes the extension, khr_barycentric is true and the emulation stays off.
    // SOTC_BARYCENTRIC_GS=1 forces the emulation on any other driver, for tests.
    const auto driver = instance.GetDriverID();
    const bool barycentric_gs_driver = driver == vk::DriverId::eNvidiaProprietary ||
                                       driver == vk::DriverId::eIntelProprietaryWindows ||
                                       driver == vk::DriverId::eIntelOpenSourceMESA ||
                                       env_is("SOTC_BARYCENTRIC_GS", "1");
    const bool barycentric_via_gs = !khr_barycentric && !amd_explicit_vertex &&
                                    instance.IsGeometryStageSupported() && barycentric_gs_driver &&
                                    !env_is("SOTC_BARYCENTRIC_GS", "0");
    if (barycentric_via_gs) {
        LOG_WARNING(Render_Vulkan, "No fragment shader barycentrics: emulated by a geometry shader");
    }
    GraphicsPipeline::SerializationSupport::with_gs = barycentric_via_gs;
    profile = Shader::Profile{
        .max_viewport_width = instance.GetMaxViewportWidth(),
        .max_viewport_height = instance.GetMaxViewportHeight(),
        .max_shared_memory_size = instance.MaxComputeSharedMemorySize(),
        .supported_spirv = SpirvVersion1_6,
        .subgroup_size = instance.SubgroupSize(),
        .sparse_page_shift = sparse_page_shift,
        .support_int8 = instance.IsShaderInt8Supported(),
        .support_int16 = instance.IsShaderInt16Supported(),
        .support_int64 = instance.IsShaderInt64Supported(),
        .support_float16 = instance.IsShaderFloat16Supported(),
        .support_float64 = instance.IsShaderFloat64Supported(),
        .supports_denorm_behavior_independence =
            vk12_props.denormBehaviorIndependence != vk::ShaderFloatControlsIndependence::eNone,
        .supports_rounding_mode_independence =
            vk12_props.roundingModeIndependence != vk::ShaderFloatControlsIndependence::eNone,
        .support_fp16_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat16),
        .support_fp16_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat16),
        .support_fp16_round_to_zero = rtz_usable && bool(vk12_props.shaderRoundingModeRTZFloat16),
        .support_fp32_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat32),
        .support_fp32_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat32),
        .support_fp32_round_to_zero = rtz_usable && bool(vk12_props.shaderRoundingModeRTZFloat32),
        .support_fp64_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat64),
        .support_fp64_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat64),
        .support_fp64_round_to_zero = rtz_usable && bool(vk12_props.shaderRoundingModeRTZFloat64),
        .support_fp16_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat16),
        .support_fp32_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat32),
        .support_fp64_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat64),
        .supports_image_load_store_lod = instance_.IsImageLoadStoreLodSupported(),
        .supports_native_cube_calc = instance_.IsAmdGcnShaderSupported(),
        .supports_trinary_minmax = instance_.IsAmdShaderTrinaryMinMaxSupported(),
        .supports_buffer_fp32_atomic_min_max =
            instance_.IsShaderAtomicFloatBuffer32MinMaxSupported(),
        .supports_image_fp32_atomic_min_max = instance_.IsShaderAtomicFloatImage32MinMaxSupported(),
        .supports_buffer_int64_atomics = instance_.IsBufferInt64AtomicsSupported(),
        .supports_shared_int64_atomics = instance_.IsSharedInt64AtomicsSupported(),
        .supports_workgroup_explicit_memory_layout =
            instance_.IsWorkgroupMemoryExplicitLayoutSupported(),
        .supports_amd_shader_explicit_vertex_parameter = amd_explicit_vertex,
        .supports_fragment_shader_barycentric = khr_barycentric || barycentric_via_gs,
        .supports_shader_subgroup_clock = instance_.IsShaderSubgroupClockSupported(),
        .needs_manual_interpolation = khr_barycentric &&
                                      (instance.GetDriverID() == vk::DriverId::eNvidiaProprietary ||
                                       test_on("SOTC_MANUAL_INTERP")),
        // sotc: also whenever the shaders are lowered for fewer than 64 lanes (AMD on the 32-wide
        // path): without the barriers the GPU hung ~2 min into the intro (issue #7).
        .needs_lds_barriers = instance.GetDriverID() == vk::DriverId::eNvidiaProprietary ||
                              instance.GetDriverID() == kDriverIdKosmicKrisp ||
                              instance.SubgroupSize() < 64 || amd64_lds,
        .needs_buffer_offsets = instance.StorageMinAlignment() > 4,
        .needs_unorm_fixup = instance.GetDriverID() == kDriverIdKosmicKrisp,
        .needs_clip_distance_emulation = instance.GetDriverID() == vk::DriverId::eNvidiaProprietary ||
                                         test_on("SOTC_CLIP_EMU"),
        .supports_shader_stencil_export = instance_.IsShaderStencilExportSupported(),
        .barycentric_via_gs = barycentric_via_gs,
    };
    std::fprintf(stderr,
                 "GPU: shader profile: round to zero %d, AMD explicit vertex %d, barycentrics %d, manual "
                 "interpolation %d, clip distance emulation %d\n",
                 int(profile.support_fp32_round_to_zero), int(profile.supports_amd_shader_explicit_vertex_parameter),
                 int(profile.supports_fragment_shader_barycentric), int(profile.needs_manual_interpolation),
                 int(profile.needs_clip_distance_emulation));
    // sotc: the cache is read by the Presenter once it can draw (Presenter::Presenter), with
    // the loading screen on meanwhile.

    // sotc: the VkPipelineCache starts from the copy saved on disk (SaveDriverCache). Without it
    // every start after an update of the port recompiled all ~3000 pipelines in the driver: about
    // 2 minutes of loading screen, since the driver's own cache is tied to the executable. The
    // driver checks the header (vendor, device, driver version) and ignores a stale copy.
    // SOTC_DRIVER_CACHE=0 turns it off.
    std::vector<u8> driver_cache_data;
    if (DriverCacheEnabled()) {
        const auto path = DriverCachePath();
        if (std::FILE* f = Common::FS::OpenCFile(path, Common::FS::FileAccessMode::Read)) {
            // Windows long is 32 bits. Archive warmups can exceed 2 GiB.
#ifdef _WIN32
            const auto size = _fseeki64(f, 0, SEEK_END) == 0 ? _ftelli64(f) : -1;
            _fseeki64(f, 0, SEEK_SET);
#else
            const auto size = std::fseek(f, 0, SEEK_END) == 0 ? std::ftell(f) : -1L;
            std::fseek(f, 0, SEEK_SET);
#endif
            if (size > 0) {
                driver_cache_data.resize(static_cast<size_t>(size));
                if (std::fread(driver_cache_data.data(), 1, driver_cache_data.size(), f) !=
                    driver_cache_data.size()) {
                    driver_cache_data.clear();
                }
            }
            std::fclose(f);
        }
    }
    vk::PipelineCacheCreateInfo cache_ci{
        .initialDataSize = driver_cache_data.size(),
        .pInitialData = driver_cache_data.empty() ? nullptr : driver_cache_data.data(),
    };
    auto [cache_result, cache] = instance.GetDevice().createPipelineCacheUnique(cache_ci);
    if (cache_result != vk::Result::eSuccess && !driver_cache_data.empty()) {
        std::fprintf(stderr, "SOTC driver cache: saved copy rejected (%s), starting empty\n",
                     vk::to_string(cache_result).c_str());
        driver_cache_data.clear();
        auto retry = instance.GetDevice().createPipelineCacheUnique({});
        cache_result = retry.result;
        cache = std::move(retry.value);
    }
    ASSERT_MSG(cache_result == vk::Result::eSuccess, "Failed to create pipeline cache: {}",
               vk::to_string(cache_result));
    pipeline_cache = std::move(cache);
    saved_driver_cache_size = driver_cache_data.size();
    if (!driver_cache_data.empty()) {
        std::fprintf(stderr, "SOTC driver cache: %zu KB loaded\n", driver_cache_data.size() >> 10);
    }
    // sotc: Intel's Windows driver crashed (read of 0x190 inside igvk64.dll) in the periodic save
    // below, on the saver thread, while pipeline workers were compiling in the driver (Arc A580,
    // issue #191, AjncSystem #491 / #505). A community build with a lock around creation and
    // vkGetPipelineCacheData still crashed at its first periodic save, so on that driver there is
    // no periodic save at all (quiet mode): the cache is read only after DriverCacheIdleSaveSeconds
    // without a pipeline created and with DriverCacheGate held, and once more when the window is
    // closed. SOTC_DRIVER_CACHE_PERIODIC=1 / 0 forces the periodic / the quiet mode on any driver.
    driver_cache_quiet = [&] {
        const char* v = std::getenv("SOTC_DRIVER_CACHE_PERIODIC");
        if (v && (v[0] == '0' || v[0] == '1')) {
            return v[0] == '0';
        }
        return instance.GetDriverID() == vk::DriverId::eIntelProprietaryWindows;
    }();
    if (DriverCacheEnabled() && driver_cache_quiet) {
        std::fprintf(stderr,
                     "SOTC driver cache: quiet mode (no periodic save; saved after %lld s without "
                     "new pipelines%s and when the window is closed)\n",
                     static_cast<long long>(DriverCacheIdleSaveSeconds()
                                                ? DriverCacheIdleSaveSeconds()
                                                : DriverCacheDefaultQuietSeconds),
                     DriverCacheIdleSaveSeconds() ? "" : ", not while playing");
        driver_cache_at_exit.store(this, std::memory_order_release);
    }
    if (DriverCacheEnabled() && (!driver_cache_quiet || DriverCacheIdleSaveSeconds() != 0)) {
        // New pipelines (first visits) are saved every minute while playing: the game is often
        // closed by killing the process, which skips the destructor.
        driver_cache_saver = std::jthread([this](std::stop_token stop) {
            // sotc: it had no name in the crash reports' thread lists.
            Common::SetCurrentThreadName("shadPS4:DriverCacheSaver");
            std::mutex m;
            std::condition_variable_any cv;
            // The quiet mode looks every second whether the pipeline creation has gone quiet.
            const auto period = std::chrono::seconds{driver_cache_quiet ? 1 : 60};
            while (!stop.stop_requested()) {
                std::unique_lock lk{m};
                cv.wait_for(lk, stop, period, [] { return false; });
                if (stop.stop_requested()) {
                    break;
                }
                if (driver_cache_quiet) {
                    SaveDriverCacheQuiet(false);
                } else {
                    SaveDriverCache();
                }
            }
        });
    }

    // sotc: pipeline workers for SOTC_ASYNC_SHADERS (see AsyncPipelineJob).
    if (AsyncShadersEnabled()) {
        // SOTC_PIPELINE_WORKERS=<n> sets the number of workers. Default: the hardware threads
        // less four, 2 to 12. They are busy only on a first visit, while the game's own threads
        // mostly wait for them (cold caches, attract demo, 16 threads: worst frame 4.8 s with 6
        // workers, 3.4 s with 12; one worker, the old default on 4 threads: 18 s).
        const char* workers = std::getenv("SOTC_PIPELINE_WORKERS");
        const int threads = static_cast<int>(std::thread::hardware_concurrency());
        const unsigned count = static_cast<unsigned>(
            workers ? std::clamp(std::atoi(workers), 1, 16) : std::clamp(threads - 4, 2, 12));
        for (unsigned i = 0; i < count; ++i) {
            async_workers.emplace_back([this](std::stop_token token) { AsyncPipelineWorker(token); });
        }
        if (!instance.IsVertexInputDynamicState()) {
            std::fprintf(stderr,
                         "GPU: no dynamic vertex input: graphics pipelines on the workers %s "
                         "(SOTC_ASYNC_NO_VIDS)\n",
                         AsyncNoVidsEnabled() ? "on" : "off");
        }
    }
}

PipelineCache::~PipelineCache() {
    PipelineCache* self = this;
    driver_cache_at_exit.compare_exchange_strong(self, nullptr);
    const bool had_saver = driver_cache_saver.joinable();
    if (had_saver) {
        driver_cache_saver.request_stop();
        driver_cache_saver.join();
    }
    // sotc: the pipeline workers are stopped and joined before the last save, not after it by
    // the members' destructors: nothing may be inside a create call while the driver's cache is
    // read (see the constructor). They were the first members destroyed anyway.
    for (auto& worker : async_workers) {
        worker.request_stop();
    }
    async_workers.clear();
    if (had_saver || driver_cache_quiet) {
        std::scoped_lock lk{driver_cache_save_mutex};
        std::unique_lock gate{DriverCacheGate::mutex};
        const std::vector<u8> data = ReadDriverCache();
        gate.unlock();
        WriteDriverCache(data, "at shutdown");
    }
}

void PipelineCache::SaveDriverCache() {
    // sotc: in the quiet mode only SaveDriverCacheQuiet reads the driver's cache (this is also
    // called right after the warm-up, with the pipeline workers still building the preload).
    if (!DriverCacheEnabled() || !pipeline_cache || driver_cache_quiet) {
        return;
    }
    std::scoped_lock lk{driver_cache_save_mutex};
    WriteDriverCache(ReadDriverCache(), nullptr);
}

void PipelineCache::SaveDriverCacheQuiet(bool at_exit) {
    if (!DriverCacheEnabled() || !pipeline_cache || !driver_cache_quiet) {
        return;
    }
    std::unique_lock lk{driver_cache_save_mutex, std::defer_lock};
    if (at_exit) {
        // The window thread must not hang on a save the saver thread is in, but it gives it two
        // seconds: leaving in the middle of its read would keep the marker file, which the next
        // start counts as one read that did not finish (DriverCacheIdleSaveSeconds).
        for (int tries = 0; !lk.try_lock(); ++tries) {
            if (tries == 200) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{10});
        }
    } else {
        lk.lock();
    }
    const s64 idle = DriverCacheIdleSaveSeconds();
    const s64 quiet_ns = (idle ? idle : DriverCacheDefaultQuietSeconds) * 1'000'000'000;
    // At most one read a minute while playing: the driver serializes ~90 MB each time.
    static constexpr s64 MinIntervalNs = 60ll * 1'000'000'000;
    const auto still_busy = [&] {
        return DriverCacheGate::NowNs() -
                   DriverCacheGate::last_creation_ns.load(std::memory_order_relaxed) <
               quiet_ns;
    };
    if (DriverCacheGate::creations.load(std::memory_order_relaxed) ==
        saved_driver_cache_creations) {
        return; // no pipeline was created since the last save
    }
    // sotc: the quiet time is asked only while playing. At exit the exclusive gate below (2 s) is
    // what keeps every create call out of the read, and this is the last save there is (the
    // process leaves with _Exit, no destructor): skipping it for a pipeline built in the last
    // seconds lost the session's cache, all of it with the idle save off.
    if (!at_exit && still_busy()) {
        return;
    }
    if (!at_exit && driver_cache_save_ns != 0 &&
        DriverCacheGate::NowNs() - driver_cache_save_ns < MinIntervalNs) {
        return;
    }
    if (!at_exit) {
        // Quiet also means nothing waiting for a pipeline worker (a job being translated is not
        // in a create call yet). Not nested with the gate: no lock order with async_mutex.
        std::scoped_lock queue_lock{async_mutex};
        if (!async_queue.empty()) {
            return;
        }
    }
    // No create call may start while the cache is read; one already in the driver ends the try
    // (while playing the next second tries again).
    std::unique_lock gate{DriverCacheGate::mutex, std::defer_lock};
    if (at_exit ? !gate.try_lock_for(std::chrono::seconds{2}) : !gate.try_lock()) {
        if (at_exit) {
            std::fprintf(stderr, "SOTC driver cache: not saved at exit (a pipeline is being "
                                 "built)\n");
        }
        return;
    }
    if (!at_exit && still_busy()) {
        return; // one finished between the check and the gate (sotc: at exit the gate is enough)
    }
    const u64 creations = DriverCacheGate::creations.load(std::memory_order_relaxed);
    // Every pipeline creation (command processor included) waits while the gate is held: the
    // time is in the log line, so that a hitch from it can be told from the reports.
    const s64 gate_start = DriverCacheGate::NowNs();
    // The marker of DriverCacheIdleSaveSeconds. Not at exit: a fault there costs nothing.
    const auto marker = at_exit ? std::filesystem::path{} : DriverCacheSavingMarkerPath();
    if (!at_exit) {
        // sotc: one byte more per attempt, never truncated: the marker's size is the count of
        // reads in a row that did not return (the remove below resets it), and only two of them
        // turn the idle save off. An empty marker from before the count stands for one.
        std::error_code ec;
        const bool legacy_empty = std::filesystem::exists(marker, ec) &&
                                  std::filesystem::file_size(marker, ec) == 0 && !ec;
        if (std::FILE* f = Common::FS::OpenCFile(marker, Common::FS::FileAccessMode::Append)) {
            if (legacy_empty) {
                std::fputc('x', f);
            }
            std::fputc('x', f);
            std::fclose(f);
        }
    }
    const std::vector<u8> data = ReadDriverCache();
    gate.unlock();
    const s64 gate_ms = (DriverCacheGate::NowNs() - gate_start) / 1'000'000;
    if (!at_exit) {
        std::error_code ec;
        std::filesystem::remove(marker, ec);
    }
    saved_driver_cache_creations = creations;
    driver_cache_save_ns = DriverCacheGate::NowNs();
    char when[64];
    std::snprintf(when, sizeof(when), "%s, read in %lld ms", at_exit ? "at exit" : "pipelines quiet",
                  static_cast<long long>(gate_ms));
    WriteDriverCache(data, when);
}

std::vector<u8> PipelineCache::ReadDriverCache() {
    if (!DriverCacheEnabled() || !pipeline_cache) {
        return {};
    }
    size_t size = 0;
    const vk::Device device = instance.GetDevice();
    if (device.getPipelineCacheData(*pipeline_cache, &size, nullptr) != vk::Result::eSuccess ||
        size == 0 || size == saved_driver_cache_size) {
        return {};
    }
    std::vector<u8> data(size);
    if (device.getPipelineCacheData(*pipeline_cache, &size, data.data()) !=
        vk::Result::eSuccess) {
        return {};
    }
    data.resize(size);
    return data;
}

void PipelineCache::WriteDriverCache(const std::vector<u8>& data, const char* when) {
    if (data.empty()) {
        return;
    }
    const size_t size = data.size();
    // Written next to it and renamed: a crash while writing keeps the old copy.
    const auto path = DriverCachePath();
    auto tmp = path;
    tmp += L".tmp";
    std::FILE* f = Common::FS::OpenCFile(tmp, Common::FS::FileAccessMode::Create);
    if (!f) {
        return;
    }
    const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    std::fclose(f);
    std::error_code ec;
    if (ok) {
        std::filesystem::rename(tmp, path, ec);
    }
    if (ok && !ec) {
        saved_driver_cache_size = size;
        std::fprintf(stderr, "SOTC driver cache: %zu KB saved%s%s%s\n", size >> 10,
                     when ? " (" : "", when ? when : "", when ? ")" : "");
    } else {
        std::filesystem::remove(tmp, ec);
    }
}

// sotc: a pipeline built on the command processor that took longer than 30 ms is logged with
// the reason it was not built on a pipeline worker (SOTC_SYNC_PIPELINE_MS changes the limit).
static void LogSyncPipeline(const char* kind, const char* reason,
                            std::chrono::steady_clock::time_point start, u64 hash_a, u64 hash_b) {
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
            .count();
    static const double min_ms = [] {
        const char* v = std::getenv("SOTC_SYNC_PIPELINE_MS");
        return v ? std::atof(v) : 30.0;
    }();
    static const auto t0 = start;
    static std::atomic<int> logged{0};
    if (ms < min_ms || logged.fetch_add(1, std::memory_order_relaxed) >= 2000) {
        return;
    }
    const double at = std::chrono::duration<double, std::milli>(start - t0).count();
    std::fprintf(stderr, "SOTC SYNC PIPELINE %s (%s) %.0f ms, shaders %016llx %016llx, at %.1f\n",
                 kind, reason, ms, static_cast<unsigned long long>(hash_a),
                 static_cast<unsigned long long>(hash_b), at);
}

// sotc: a pipeline built on a pipeline worker that took SOTC_SLOW_BUILD_MS (default 500) or longer
// is logged: the recorder waits for compute pipelines at their dispatch, so on drivers that compile
// slowly (Intel Arc users saw 13 s freezes on first visits) these are the freezes.
void LogSlowBuild(const char* kind, std::chrono::steady_clock::time_point start) {
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
            .count();
    static const double min_ms = [] {
        const char* v = std::getenv("SOTC_SLOW_BUILD_MS");
        return v ? std::atof(v) : 500.0;
    }();
    static std::atomic<int> logged{0};
    if (ms >= min_ms && logged.fetch_add(1, std::memory_order_relaxed) < 500) {
        std::fprintf(stderr, "SOTC SLOW BUILD %s %.0f ms\n", kind, ms);
    }
}

bool PipelineCache::AsyncPipelineEligible() const {
    // Off the command processor the guest registers belong to later draws: only pipelines whose
    // construction reads nothing from them. Vertex inputs are dynamic state (otherwise they are
    // read from the vertex buffer sharps), and no image needs its sharp for its binding count.
    // sotc: without the extension the command processor captures the vertex inputs when it
    // queues the job (QueueAsyncPipeline), so the worker still reads nothing: see
    // AsyncNoVidsEnabled.
    if ((!instance.IsVertexInputDynamicState() && !AsyncNoVidsEnabled()) ||
        EmulatorSettings.IsShaderCollect()) {
        return false;
    }
    for (const auto* info : infos) {
        if (!info) {
            continue;
        }
        for (const auto& image : info->images) {
            if (image.array_size == 0 &&
                image.mip_fallback_mode == Shader::MipStorageFallbackMode::DynamicIndex) {
                return false;
            }
        }
    }
    return true;
}

// sotc: SOTC_ASYNC_PRELOAD=0 builds the cached pipelines at boot on the command processor, one
// after the other, as before. With an empty driver cache (a driver update) that took ~100 s of
// black window. Workers run in parallel. SOTC_WAIT_PRELOAD=1 waits for graphics at boot.
bool PipelineCache::AsyncPreloadEnabled() const {
    static const bool enabled = [] {
        const char* v = std::getenv("SOTC_ASYNC_PRELOAD");
        return !v || v[0] != '0';
    }();
    return enabled && !async_workers.empty() && !EmulatorSettings.IsShaderCollect();
}

void PipelineCache::QueueAsyncPipeline(u64 hash,
                                       const GraphicsPipeline::SerializationSupport* preloaded) {
    auto job = std::make_unique<AsyncPipelineJob>();
    job->key = graphics_key;
    job->hash = hash;
    if (preloaded) {
        preload_graphics_pending.fetch_add(1, std::memory_order_relaxed);
        job->preloaded = true;
        job->sdata = *preloaded; // the cached vertex layout the pipeline is built from
    } else if (!instance.IsVertexInputDynamicState()) {
        // sotc: the vertex inputs a build on the command processor would read right now, from
        // this draw's user data and vertex buffer tables (the constructor does not read them
        // for an async build). What they hold is all in the key: the formats in
        // vertex_buffer_formats, the attribute count, input rates and divisors in the vertex
        // stage's permutation (fetch shader, VsAttribSpecialization); the offset is always 0 and
        // the stride is dynamic state. So every later draw with this key wants this pipeline.
        VertexInputs<AmdGpu::Buffer> guest_buffers;
        const auto& vs_info = runtime_infos[u32(Shader::SwStage::Vertex)].sw.vs;
        if (fetch_shader && infos[u32(Shader::SwStage::Vertex)]) {
            GraphicsPipeline::BuildVertexInputs(instance, *fetch_shader,
                                                infos[u32(Shader::SwStage::Vertex)],
                                                job->sdata.vertex_attributes,
                                                job->sdata.vertex_bindings, job->sdata.divisors,
                                                guest_buffers, vs_info.step_rate_0,
                                                vs_info.step_rate_1);
        }
    }
    job->infos = infos;
    job->runtime_infos = runtime_infos;
    if (fetch_shader) {
        job->fetch_shader = *fetch_shader;
    }
    job->modules = modules;
    {
        std::scoped_lock lock{async_mutex};
        async_queue.push_back(std::move(job));
    }
    async_cv.notify_one();
}

void PipelineCache::AsyncPipelineWorker(std::stop_token token) {
    Common::SetCurrentThreadName("shadPS4:PipelineWorker");
    for (;;) {
        std::unique_ptr<AsyncPipelineJob> job;
        {
            std::unique_lock lock{async_mutex};
            async_cv.wait(lock, token, [this] { return !async_queue.empty(); });
            if (token.stop_requested()) {
                // A queued compute pipeline may be waited for by the recording thread: build
                // those before leaving.
                while (!async_queue.empty()) {
                    job = std::move(async_queue.front());
                    async_queue.pop_front();
                    if (job->compute) {
                        job->compute->Build();
                    }
                }
                return;
            }
            job = std::move(async_queue.front());
            async_queue.pop_front();
            if (job->compute) {
                --async_compute_queued;
            } else if (job->translate) {
                --async_translate_queued;
            }
        }
        if (job->translate) {
            RunAsyncTranslate(*job->translate);
            {
                std::scoped_lock lock{async_mutex};
                async_done.push_back(std::move(job));
                async_done_count.fetch_add(1, std::memory_order_release);
            }
            async_done_cv.notify_all(); // a dispatch may wait for it (WaitPrefetchedCompute)
            continue;
        }
        if (job->compute) {
            const auto start = std::chrono::steady_clock::now();
            job->compute->Build();
            LogSlowBuild("compute", start);
            SotcStats::async_compute_built.fetch_add(1, std::memory_order_relaxed);
            SotcStats::async_compute_build_ns.fetch_add(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - start)
                    .count(),
                std::memory_order_relaxed);
            continue;
        }
        const auto graphics_start = std::chrono::steady_clock::now();
        job->pipeline = std::make_unique<GraphicsPipeline>(
            instance, scheduler, desc_heap, profile, job->key, *pipeline_cache, job->infos,
            job->runtime_infos, job->fetch_shader ? &*job->fetch_shader : nullptr, job->modules,
            job->sdata, job->preloaded, true);
        LogSlowBuild("graphics", graphics_start);
        SotcStats::frame_compiles.fetch_add(1, std::memory_order_relaxed);
        std::scoped_lock lock{async_mutex};
        const bool preloaded = job->preloaded;
        async_done.push_back(std::move(job));
        async_done_count.fetch_add(1, std::memory_order_release);
        if (preloaded) {
            preload_graphics_pending.fetch_sub(1, std::memory_order_release);
            preload_graphics_pending.notify_one();
        }
    }
}

void PipelineCache::CollectAsyncPipelines() {
    std::vector<std::unique_ptr<AsyncPipelineJob>> done;
    {
        std::scoped_lock lock{async_mutex};
        done.swap(async_done);
        async_done_count.store(0, std::memory_order_relaxed);
    }
    for (auto& job : done) {
        if (job->translate) {
            InstallTranslation(*job->translate);
            continue;
        }
        const auto it = graphics_pipelines.find(job->key);
        if (it == graphics_pipelines.end()) {
            continue;
        }
        if (it.value()) {
            // A full-screen pass built it on the command processor meanwhile (that one may be
            // in use): the worker's copy is dropped.
            if (!job->preloaded) {
                RegisterPipelineData(job->key, job->hash, job->sdata);
                ++num_new_pipelines;
            }
            continue;
        }
        if (job->preloaded) {
            // Already in the cache. One the driver refused is dropped: the next draw that needs
            // it compiles it, as when WarmUp builds it itself and it fails.
            if (job->pipeline->Handle()) {
                it.value() = std::move(job->pipeline);
            } else {
                graphics_pipelines.erase(it);
            }
            continue;
        }
        // sotc: one the driver refused stays in the map without a handle (its draws are
        // skipped, nothing builds it again) and is not saved in the cache.
        const bool built = static_cast<bool>(job->pipeline->Handle());
        it.value() = std::move(job->pipeline);
        if (built) {
            RegisterPipelineData(job->key, job->hash, job->sdata);
            ++num_new_pipelines;
        }
    }
}

void PipelineCache::QueueAsyncTranslate(HwStage hw_stage, SwStage sw_stage,
                                        const Shader::ShaderParams& params,
                                        const Shader::RuntimeInfo& rt,
                                        const Shader::Backend::Bindings& start, Program* program,
                                        const Shader::StageSpecialization* spec, size_t perm_idx) {
    auto job = std::make_unique<AsyncPipelineJob>();
    auto& t = *(job->translate = std::make_unique<AsyncPipelineJob::Translate>());
    t.hw_stage = hw_stage;
    t.sw_stage = sw_stage;
    t.hash = params.hash;
    // The user data registers change with the next draws: the worker reads a copy. The code
    // stays in guest memory (inline constants are addressed from it).
    std::ranges::copy(params.user_data, t.user_data.begin());
    t.code = params.code;
    t.runtime_info = rt;
    t.start = start;
    t.program = program;
    t.perm_idx = perm_idx;
    if (spec) {
        t.spec = *spec;
    }
    {
        std::scoped_lock lock{async_mutex};
        async_queue.insert(async_queue.begin() + async_compute_queued + async_translate_queued++,
                           std::move(job));
    }
    async_cv.notify_one();
}

void PipelineCache::RunAsyncTranslate(AsyncPipelineJob::Translate& t) {
    static thread_local Shader::Pools worker_pools;
    const auto start_time = std::chrono::steady_clock::now();
    const Shader::ShaderParams params{
        .user_data = std::span<const u32, Shader::ShaderParams::NumShaderUserData>{t.user_data},
        .code = t.code,
        .hash = t.hash,
    };
    auto binding = t.start;
    auto runtime_info = t.runtime_info;
    // The tables the user data points to may already hold the game's next data: a translation
    // that asserts on what it read gives the shader back to the command processor.
    Common::g_assert_throws = true;
    try {
        TranslateOnWorker(t, params, binding, runtime_info, worker_pools);
    } catch (const Common::AssertFailure&) {
        t.failed = true;
        t.new_program.reset();
        if (t.module) {
            instance.GetDevice().destroyShaderModule(t.module);
            t.module = vk::ShaderModule{};
        }
    }
    Common::g_assert_throws = false;
    SotcStats::async_translate_built.fetch_add(1, std::memory_order_relaxed);
    SotcStats::async_translate_ns.fetch_add(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                             start_time)
            .count(),
        std::memory_order_relaxed);
}

// sotc: the pipeline layout and the descriptor writes of every permutation come from the
// program's first Info. A permutation whose module declares other resources is reported
// (SOTC PERMUTATION lines): its pipeline is created against a layout that does not match it
// (VUID-VkGraphicsPipelineCreateInfo-layout-07988/07990).
static bool SameResourceShape(const Shader::Info& first, const Shader::Info& now, u64 hash,
                              size_t perm_idx) {
    bool same = first.buffers.size() == now.buffers.size() &&
                first.images.size() == now.images.size() &&
                first.samplers.size() == now.samplers.size() && first.fmasks.size() == now.fmasks.size();
    for (size_t i = 0; same && i < now.images.size(); ++i) {
        same = first.images[i].is_written == now.images[i].is_written &&
               first.images[i].array_size == now.images[i].array_size;
    }
    if (!same) {
        std::fprintf(stderr,
                     "SOTC PERMUTATION %#llx #%zu declares other resources than the first: buffers "
                     "%zu/%zu images %zu/%zu samplers %zu/%zu fmasks %zu/%zu\n",
                     static_cast<unsigned long long>(hash), perm_idx, now.buffers.size(),
                     first.buffers.size(), now.images.size(), first.images.size(),
                     now.samplers.size(), first.samplers.size(), now.fmasks.size(),
                     first.fmasks.size());
        std::string line;
        for (const auto* i : {&now, &first}) {
            line += " |";
            for (const auto& b : i->buffers) {
                line += fmt::format(" {}", u32(b.buffer_type));
            }
            line += fmt::format(" lod {} dma {}", i->uses_lod_feedback, i->uses_dma);
        }
        std::fputs(("SOTC PERMUTATION buffer types" + line + "!").c_str(), stderr);
        std::fputc(10, stderr);
    }
    return same;
}

void PipelineCache::TranslateOnWorker(AsyncPipelineJob::Translate& t,
                                      const Shader::ShaderParams& params,
                                      Shader::Backend::Bindings& binding,
                                      Shader::RuntimeInfo& runtime_info,
                                      Shader::Pools& worker_pools) {
    if (!t.program) {
        t.new_program = std::make_unique<Program>(t.hw_stage, t.sw_stage, params);
        t.new_program->info.archive_candidate = t.archive_candidate;
        t.module = CompileModule(t.new_program->info, runtime_info, params.code, 0, binding,
                                 &worker_pools, &t.spv);
        t.spec.emplace(t.new_program->info, runtime_info, profile, t.start);
    } else {
        auto new_info = Shader::Info(t.hw_stage, t.sw_stage, params);
        t.module = CompileModule(new_info, runtime_info, params.code, t.perm_idx, binding,
                                 &worker_pools, &t.spv);
        // The command processor made spec from the tables of its draw; the module was made from
        // what the tables hold now. Different: installing it under spec would bind wrong code.
        const Shader::StageSpecialization worker_spec{new_info, t.runtime_info, profile,
                                                      t.start};
        t.stale = !(worker_spec == *t.spec);
        SameResourceShape(t.program->info, new_info, params.hash, t.perm_idx);
    }
}

void PipelineCache::InstallTranslation(AsyncPipelineJob::Translate& t) {
    if (!t.program) {
        pending_programs.erase(t.hash);
        if (t.failed) {
            SotcStats::async_translate_stale.fetch_add(1, std::memory_order_relaxed);
            in_place_programs.insert(t.hash);
            return;
        }
        auto [it, is_new] = program_cache.try_emplace(t.hash);
        if (!is_new) {
            // Translated meanwhile on the command processor (by a draw that may not wait).
            instance.GetDevice().destroyShaderModule(t.module);
            return;
        }
        it.value() = std::move(t.new_program);
        auto& program = it.value();
        RegisterShaderBinary(std::move(t.spv), t.hash, 0);
        RegisterShaderMeta(program->info, t.spec->fetch_shader_data, *t.spec,
                           HashCombine(t.hash, 0), 0);
        program->AddPermut(t.module, std::move(*t.spec));
        // The user data seen by the worker goes away with the job; every lookup sets its own.
        program->info.UserData() = {};
        return;
    }
    auto& program = *t.program;
    if (const auto pending = std::ranges::find(program.pending_specs, *t.spec);
        pending != program.pending_specs.end()) {
        program.pending_specs.erase(pending);
    }
    if (t.stale || t.failed) {
        SotcStats::async_translate_stale.fetch_add(1, std::memory_order_relaxed);
        program.translate_in_place = true;
        instance.GetDevice().destroyShaderModule(t.module);
        return;
    }
    if (std::ranges::find(program.modules, *t.spec, &Program::Module::spec) !=
        program.modules.end()) {
        instance.GetDevice().destroyShaderModule(t.module);
        return;
    }
    const size_t perm_idx = program.modules.size();
    RegisterShaderBinary(std::move(t.spv), t.hash, perm_idx);
    RegisterShaderMeta(program.info, t.spec->fetch_shader_data, *t.spec,
                       HashCombine(t.hash, perm_idx), perm_idx);
    program.AddPermut(t.module, std::move(*t.spec));
}

const GraphicsPipeline* PipelineCache::GetGraphicsPipeline(const DrawIndirectParams params) {
    draw_indirect_params = params;
    // sotc: finished translations must be installed before the stages are looked up.
    if (async_done_count.load(std::memory_order_acquire) != 0) {
        CollectAsyncPipelines();
    }
    // sotc: full-screen passes (tiny draws, see below) are never skipped, so their shaders are
    // translated here.
    // sotc: without dynamic vertex input the key needs the vertex shader's sharps, which is why
    // translation on the workers waited for the extension. It never depended on it: the key's
    // vertex formats are read (RefreshGraphicsStages, the vertex_buffer_formats loop) only once
    // no stage is pending, on this thread, from the draw's own user data; the translation job
    // and the SPIR-V are the same with and without the extension. SOTC_ASYNC_NO_VIDS=0 keeps
    // translation on this thread there, as before.
    async_translate_ok = !async_workers.empty() && AsyncTranslateEnabled() &&
                         liverpool->regs.num_indices > 6 &&
                         (instance.IsVertexInputDynamicState() || AsyncNoVidsEnabled()) &&
                         !EmulatorSettings.IsShaderCollect();
    translation_pending = false;
    // sotc: PipelineKeyMemo (BbToggle::PipelineKeyMemo disables it, SOTC_PIPE_KEY_MEMO=0 too):
    // RefreshGraphicsKey only reads the registers and the draw's indirect parameters, so a draw
    // that wrote no register chunk and passes the same parameters would rebuild exactly the key
    // of the previous draw and then hit the pipe memo below anyway. Return its pipeline without
    // walking the shader stages (GetProgram, specializations, flat buffers: ~15% of the command
    // processor at the Shrine). Without the draw thread MarkRegs does not track chunks.
    static const bool key_memo_env = [] {
        const char* v = std::getenv("SOTC_PIPE_KEY_MEMO");
        return !v || v[0] != '0';
    }();
    // sotc: BbToggle::CpFastPaths. Clear: "no register the pipeline key reads was written since the
    // key was last built" (Liverpool::KeyDirty: the draw parameters a draw packet writes do not
    // count, and a dispatch between two draws does not hide a write). Set: no register chunk at all
    // was written since the last captured operation (the old condition).
    static const bool cp_verify = std::getenv("SOTC_CP_VERIFY") != nullptr;
    if (key_memo_env && !BbToggle::Disabled(BbToggle::PipelineKeyMemo) &&
        last_graphics_pipeline && liverpool->IsBackThreaded() &&
        params.vertex_sgpr_offset == last_graphics_params.vertex_sgpr_offset &&
        params.instance_sgpr_offset == last_graphics_params.instance_sgpr_offset) {
        const bool fine = !BbToggle::Disabled(BbToggle::CpFastPaths);
        const bool chunks_dirty = liverpool->HasDirtyRegChunks();
        if (fine ? !liverpool->KeyDirty() : !chunks_dirty) {
            if (SotcStats::kFpsLog) {
                SotcStats::pipe_key_memo_hits.fetch_add(1, std::memory_order_relaxed);
                if (chunks_dirty) {
                    SotcStats::pipe_key_memo_fine_hits.fetch_add(1, std::memory_order_relaxed);
                }
            }
            if (cp_verify) [[unlikely]] {
                VerifyKeyMemo(fine, chunks_dirty);
            }
            return last_graphics_pipeline;
        }
    }
    if (SotcStats::kFpsLog) {
        SotcStats::pipe_key_memo_misses.fetch_add(1, std::memory_order_relaxed);
    }
    const u64 key_start = SotcStats::kFpsLog ? SotcStats::NowNs() : 0;
    if (!RefreshGraphicsKey()) {
        if (translation_pending) {
            SotcStats::async_translate_skips.fetch_add(1, std::memory_order_relaxed);
        }
        last_graphics_pipeline = nullptr; // sotc: the key is not usable for the next draw
        return nullptr;
    }
    liverpool->ClearKeyDirty(); // sotc: the key now reflects every register written so far
    if (key_start) {
        SotcStats::pipe_key_ns.fetch_add(SotcStats::NowNs() - key_start,
                                         std::memory_order_relaxed);
        SotcStats::pipe_key_draws.fetch_add(1, std::memory_order_relaxed);
    }
    // sotc: consecutive draws mostly use the same pipeline: when the freshly built key equals the
    // previous draw's byte for byte, skip the map's hash and probe. The stage state (infos,
    // modules, fetch shader) was refreshed by RefreshGraphicsKey either way. SOTC_PIPE_MEMO=0.
    static const bool pipe_memo = [] {
        const char* v = std::getenv("SOTC_PIPE_MEMO");
        return !v || v[0] != '0';
    }();
    if (pipe_memo && last_graphics_pipeline &&
        std::memcmp(&graphics_key, &last_graphics_key, sizeof(graphics_key)) == 0) {
        if (SotcStats::kFpsLog) {
            SotcStats::pipe_same_key_hits.fetch_add(1, std::memory_order_relaxed);
        }
        last_graphics_params = params;
        return last_graphics_pipeline;
    }
    if (SotcStats::kFpsLog) {
        SotcStats::pipe_same_key_misses.fetch_add(1, std::memory_order_relaxed);
    }
    const auto [it, is_new] = graphics_pipelines.try_emplace(graphics_key);
    // sotc: still being built by a pipeline worker (SOTC_ASYNC_SHADERS, SOTC_ASYNC_PRELOAD). A
    // full-screen pass is not skipped: it builds the pipeline here, and the worker's copy is
    // dropped when collected.
    const bool queued = !is_new && !it->second;
    if (queued && liverpool->regs.num_indices > 6) {
        last_graphics_pipeline = nullptr; // sotc: key memo off until one is installed
        return nullptr;
    }
    if (is_new || queued) {
        const auto pipeline_hash = std::hash<GraphicsPipelineKey>{}(graphics_key);
        LOG_INFO(Render_Vulkan, "Compiling graphics pipeline {:#x}", pipeline_hash);
        // Full-screen passes (post-processing, composition) are tiny draws: skipping one leaves
        // a black or stale frame, so they still build here. Geometry draws are skipped while
        // their pipeline is built (a brief pop-in instead of a freeze on first sight).
        const bool tiny_draw = liverpool->regs.num_indices <= 6;
        const bool eligible = AsyncPipelineEligible();
        if (!async_workers.empty() && !tiny_draw && eligible && !queued) {
            QueueAsyncPipeline(pipeline_hash);
            last_graphics_pipeline = nullptr; // sotc: key memo off until it is installed
            return nullptr; // the draws that need it are skipped until it is ready
        }
        const SotcStats::ScopedTimer stall_timer{SotcStats::pipeline_ns};
        SotcStats::pipelines_new.fetch_add(1, std::memory_order_relaxed);
        const auto sync_start = std::chrono::steady_clock::now();

        const SotcStats::FrameTimer frame_timer{SotcStats::FramePipeline};
        SotcStats::frame_compiles.fetch_add(1, std::memory_order_relaxed);
        GraphicsPipeline::SerializationSupport sdata{};
        it.value() = std::make_unique<GraphicsPipeline>(
            instance, scheduler, desc_heap, profile, graphics_key, *pipeline_cache, infos,
            runtime_infos, fetch_shader, modules, sdata, false);
        LogSyncPipeline("graphics",
                        async_workers.empty() ? "async off"
                        : tiny_draw           ? "tiny draw"
                                              : "not eligible",
                        sync_start, infos[3] ? infos[3]->pgm_hash : 0, // vertex
                        infos[0] ? infos[0]->pgm_hash : 0);              // fragment

        // A queued one registers when collected (or was preloaded); a refused one never.
        if (!queued && it.value()->Handle()) {
            RegisterPipelineData(graphics_key, pipeline_hash, sdata);
            ++num_new_pipelines;
        }

        if (EmulatorSettings.IsShaderCollect()) {
            for (auto stage = 0; stage < MaxShaderStages; ++stage) {
                if (infos[stage]) {
                    auto& m = modules[stage];
                    module_related_pipelines[m].emplace_back(graphics_key);
                }
            }
        }
    }
    // sotc: a pipeline the driver refused has no handle: the draws that need it are skipped.
    if (!it->second->Handle()) {
        // sotc: the key memo must not hand the next draw the previous key's pipeline (the key
        // was just rebuilt and KeyDirty cleared, so the memo would hit without these registers).
        last_graphics_pipeline = nullptr;
        return nullptr;
    }
    std::memcpy(&last_graphics_key, &graphics_key, sizeof(graphics_key));
    last_graphics_pipeline = it->second.get();
    last_graphics_params = params;
    return it->second.get();
}

// Standalone run only. Archive shaders have no live descriptor tables. Warm the
// Vulkan driver, never publish their speculative layouts to the game's maps.
void PipelineCache::WarmUpArchiveComputes() {
    const char* path = std::getenv("SOTC_ARCHIVE_COMPUTES");
    const char* only = std::getenv("SOTC_WARMUP_ONLY");
    if (!only || std::strcmp(only, "1") != 0) {
        return;
    }
    if (!path) {
        if (const auto* graphics = std::getenv("SOTC_ARCHIVE_GRAPHICS")) {
            WarmUpArchiveGraphics(graphics);
        }
        return;
    }
    std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
    u32 magic{}, count{};
    auto read = [&](auto& value) {
        return bool(file.read(reinterpret_cast<char*>(&value), sizeof(value)));
    };
    if (!read(magic) || magic != 0x32574353 || !read(count) || !count || count > 65536) {
        std::fprintf(stderr, "SOTC invalid compute manifest\n");
        std::_Exit(2);
    }
    struct Entry {
        u64 hash;
        Shader::RuntimeInfo runtime;
        std::vector<u32> code;
        Shader::ArchiveParticleLayout particle;
    };
    std::vector<Entry> entries;
    const auto saved = runtime_infos[u32(SwStage::Compute)];
    for (u32 i = 0; i < count; ++i) {
        u64 hash{};
        std::array<u32, 6> fields{};
        Shader::ArchiveParticleLayout particle{};
        if (!read(hash) || !read(fields) || !read(particle) || particle.emitter > 512 ||
            particle.particle > 512 || particle.role > 3) {
            std::_Exit(2);
        }
        const auto [rsrc1, rsrc2, x, y, z, bytes] = fields;
        if (!hash || !x || !y || !z || x > 1024 || y > 1024 || z > 1024 || x * y * z > 1024 ||
            bytes < 8 || bytes > 262144 || bytes % 4 || file.tellg() > 256 * 1024 * 1024) {
            std::_Exit(2);
        }
        std::vector<u32> code(bytes / 4);
        if (!file.read(reinterpret_cast<char*>(code.data()), bytes) || code[0] != 0xbeeb03ff) {
            std::_Exit(2);
        }
        if (program_cache.contains(hash)) {
            continue;
        }
        AmdGpu::ComputeProgram cs{};
        const u32 regs[]{rsrc1, rsrc2};
        static_assert(sizeof(cs.settings) == sizeof(regs));
        std::memcpy(&cs.settings, regs, sizeof(regs));
        cs.num_thread_x.full = x;
        cs.num_thread_y.full = y;
        cs.num_thread_z.full = z;
        cs_override = &cs;
        entries.push_back({hash, BuildRuntimeInfo(HwStage::Compute, SwStage::Compute),
                           std::move(code), particle});
        cs_override = nullptr;
    }
    runtime_infos[u32(SwStage::Compute)] = saved;
    std::atomic<u32> next{}, built{}, translated{};
    SotcStats::warmup_done.store(0);
    SotcStats::warmup_total.store(static_cast<u32>(entries.size()));
    std::vector<std::jthread> workers;
    for (size_t n = 0; n < std::max<size_t>(1, async_workers.size()); ++n) {
        workers.emplace_back([&] {
            for (;;) {
                const auto index = next.fetch_add(1);
                if (index >= entries.size()) {
                    return;
                }
                const auto& entry = entries[index];
                const auto compile = [&](u32 trial) {
                    Shader::archive_trial = trial;
                    AsyncPipelineJob::Translate t{};
                    t.archive_candidate = true;
                    t.hw_stage = HwStage::Compute;
                    t.sw_stage = SwStage::Compute;
                    t.hash = entry.hash;
                    t.runtime_info = entry.runtime;
                    t.code = entry.code;
                    Shader::archive_particle = entry.particle;
                    RunAsyncTranslate(t);
                    if (!t.failed && t.module) {
                        ++translated;
                        if (std::getenv("SOTC_ARCHIVE_REPORT")) {
                            std::fprintf(stderr, "SOTC compute stage %016llx %016llx\n",
                                         static_cast<unsigned long long>(t.hash),
                                         static_cast<unsigned long long>(
                                             XXH3_64bits(t.spv.data(), t.spv.size() * 4)));
                        }
                        ComputePipeline::SerializationSupport data{};
                        const ComputePipelineKey key{HashCombine(t.hash, 0)};
                        {
                            ComputePipeline candidate(instance, scheduler, desc_heap, profile,
                                                      *pipeline_cache, key, t.new_program->info,
                                                      t.module, data, true);
                            if (candidate.Handle()) {
                                ++built;
                            }
                        }
                        instance.GetDevice().destroyShaderModule(t.module);
                    }
                };
                const u32 trials = entry.particle.role ? 6 : 5;
                Shader::archive_extra_trials = 0;
                for (u32 trial = 0; trial < trials; ++trial) {
                    compile(trial);
                }
                for (u32 i = 0; i < Shader::archive_extra_trials; ++i) {
                    compile(8 + i);
                }
                const auto done = ++SotcStats::warmup_done;
                if (done % 256 == 0) {
                    std::fprintf(stderr, "SOTC archive progress %u/%zu\n", done, entries.size());
                }
            }
        });
    }
    workers.clear();
    SotcStats::warmup_total.store(0);
    std::fprintf(stderr, "SOTC archive compute: %u unique, %zu cached, %u translated, %u built\n",
                 count, count - entries.size(), translated.load(), built.load());
    if (!entries.empty() && !built.load()) {
        std::_Exit(2);
    }
    if (const char* graphics = std::getenv("SOTC_ARCHIVE_GRAPHICS")) {
        WarmUpArchiveGraphics(graphics);
    }
}

void PipelineCache::PrefetchCompute(const AmdGpu::ComputeProgram& cs) {
    if (async_workers.empty() || EmulatorSettings.IsShaderCollect()) {
        return;
    }
    const VAddr address = cs.Address<VAddr>();
    if (address == 0) {
        return;
    }
    const u8* backing = Core::Memory::Instance()->GetBackingPointer(address);
    if (!backing) {
        return;
    }
    u64 head;
    std::memcpy(&head, backing, sizeof(head));
    const auto [seen, is_new] = prefetch_seen.try_emplace(address, head);
    if (!is_new) {
        if (seen->second == head) {
            return;
        }
        seen->second = head;
    }
    const auto params = AmdGpu::GetParams(cs);
    if (params.code.empty() || program_cache.contains(params.hash) ||
        pending_programs.contains(params.hash) || in_place_programs.contains(params.hash)) {
        return;
    }
    // The runtime info of the dispatch further on, from the walk's registers. The command
    // processor's own copy of the compute slot is put back (a dispatch may be being bound).
    auto& slot = runtime_infos[static_cast<u32>(SwStage::Compute)];
    const Shader::RuntimeInfo saved = slot;
    cs_override = &cs;
    const Shader::RuntimeInfo rt = BuildRuntimeInfo(HwStage::Compute, SwStage::Compute);
    cs_override = nullptr;
    slot = saved;
    pending_programs.insert(params.hash);
    prefetched_computes.insert(params.hash);
    QueueAsyncTranslate(HwStage::Compute, SwStage::Compute, params, rt, Shader::Backend::Bindings{},
                        nullptr, nullptr, 0);
    SotcStats::prefetch_queued.fetch_add(1, std::memory_order_relaxed);
}

void PipelineCache::WaitPrefetchedCompute(u64 hash) {
    prefetched_computes.erase(hash);
    if (async_done_count.load(std::memory_order_acquire) != 0) {
        CollectAsyncPipelines();
        last_graphics_pipeline = nullptr; // sotc: as after any change of graphics_pipelines
    }
    if (!pending_programs.contains(hash)) {
        SotcStats::prefetch_ready.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    // Counted as shader time of the frame, as the translation it replaces.
    const SotcStats::FrameTimer frame_timer{SotcStats::FrameCompile};
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        {
            std::unique_lock lock{async_mutex};
            const auto queued = std::ranges::find_if(async_queue, [hash](const auto& job) {
                return job->translate && !job->translate->program && job->translate->hash == hash;
            });
            if (queued != async_queue.end()) {
                // No worker has started it: translating it here is faster than waiting for
                // the jobs in front of it.
                async_queue.erase(queued);
                --async_translate_queued;
                lock.unlock();
                pending_programs.erase(hash);
                SotcStats::prefetch_taken_back.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            // Running on a worker: wait until it (or another job) is done. Bounded, so a job
            // dropped by stopping workers cannot hold the command processor.
            async_done_cv.wait_for(lock, std::chrono::milliseconds(50), [this] {
                return async_done_count.load(std::memory_order_relaxed) != 0;
            });
        }
        if (async_done_count.load(std::memory_order_acquire) != 0) {
            CollectAsyncPipelines();
            last_graphics_pipeline = nullptr;
        }
        if (!pending_programs.contains(hash)) {
            break;
        }
        if (std::chrono::steady_clock::now() - start > std::chrono::seconds(2)) {
            // The worker's result, when it comes, finds the program built and is dropped.
            pending_programs.erase(hash);
            break;
        }
    }
    SotcStats::prefetch_waited.fetch_add(1, std::memory_order_relaxed);
    SotcStats::prefetch_wait_ns.fetch_add(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                             start)
            .count(),
        std::memory_order_relaxed);
}

// sotc: SOTC_CP_VERIFY=1. A pipeline key memo hit is about to return last_graphics_pipeline: build the
// key from the registers as they are now, compare it with the key of that pipeline, and put the
// state the build touches back (the key, the stage tables and the command processor's per-draw
// shader data), so a verified run behaves as an unverified one. fine: which rule hit.
void PipelineCache::VerifyKeyMemo(bool fine, bool chunks_dirty) {
    static std::atomic<u64> checked{0}, bad{0}, bad_fine_only{0};
    const GraphicsPipelineKey saved_key = graphics_key;
    const auto saved_infos = infos;
    const auto saved_modules = modules;
    const auto saved_runtime_infos = runtime_infos;
    auto* const saved_fetch = fetch_shader;
    const bool saved_pending = translation_pending;
    std::array<Shader::InfoRuntime, MaxShaderStages> saved_runtime{};
    for (u32 i = 0; i < MaxShaderStages; ++i) {
        if (infos[i]) {
            saved_runtime[i] = const_cast<Shader::Info*>(infos[i])->runtime[0];
        }
    }
    const bool ok = RefreshGraphicsKey();
    const bool same = ok && std::memcmp(&graphics_key, &last_graphics_key, sizeof(graphics_key)) == 0;
    const u64 n = checked.fetch_add(1, std::memory_order_relaxed) + 1;
    if (!same) {
        const u64 b = bad.fetch_add(1, std::memory_order_relaxed) + 1;
        if (fine && chunks_dirty) {
            bad_fine_only.fetch_add(1, std::memory_order_relaxed);
        }
        if (b <= 20) {
            std::fprintf(stderr,
                         "SOTC CP VERIFY: pipeline key memo hit (%s rule, chunks dirty %d) but the "
                         "key differs (build %s)\n",
                         fine ? "fine" : "old", chunks_dirty ? 1 : 0, ok ? "ok" : "failed");
        }
    }
    if ((n & 0xFFFFF) == 0) {
        std::fprintf(stderr, "SOTC CP VERIFY: key memo hits checked %llu, bad %llu (fine rule only %llu)\n",
                     static_cast<unsigned long long>(n),
                     static_cast<unsigned long long>(bad.load()),
                     static_cast<unsigned long long>(bad_fine_only.load()));
    }
    graphics_key = saved_key;
    infos = saved_infos;
    modules = saved_modules;
    runtime_infos = saved_runtime_infos;
    fetch_shader = saved_fetch;
    translation_pending = saved_pending;
    for (u32 i = 0; i < MaxShaderStages; ++i) {
        if (saved_infos[i]) {
            const_cast<Shader::Info*>(saved_infos[i])->runtime[0] = std::move(saved_runtime[i]);
        }
    }
}

const ComputePipeline* PipelineCache::GetComputePipeline() {
    if (!RefreshComputeKey()) {
        return nullptr;
    }
    const auto [it, is_new] = compute_pipelines.try_emplace(compute_key);
    if (is_new) {
        const auto pipeline_hash = std::hash<ComputePipelineKey>{}(compute_key);
        LOG_INFO(Render_Vulkan, "Compiling compute pipeline {:#x}", pipeline_hash);
        const SotcStats::ScopedTimer stall_timer{SotcStats::pipeline_ns};
        SotcStats::pipelines_new.fetch_add(1, std::memory_order_relaxed);

        const SotcStats::FrameTimer frame_timer{SotcStats::FramePipeline};
        SotcStats::frame_compiles.fetch_add(1, std::memory_order_relaxed);
        ComputePipeline::SerializationSupport sdata{};
        // Shader collection replaces modules and erases their pipelines: built here then.
        // Without a recording thread the command processor itself would wait for the worker.
        // The presenter's Finish at shutdown runs every deferred bind before the workers stop.
        const bool deferred = !async_workers.empty() && AsyncComputeEnabled() &&
                              scheduler.HasRecordThread() && !EmulatorSettings.IsShaderCollect();
        const auto sync_start = std::chrono::steady_clock::now();
        it.value() = std::make_unique<ComputePipeline>(instance, scheduler, desc_heap, profile,
                                                       *pipeline_cache, compute_key, *infos[0],
                                                       modules[0], sdata, false, deferred);
        if (deferred) {
            auto job = std::make_unique<AsyncPipelineJob>();
            job->compute = it.value().get();
            {
                std::scoped_lock lock{async_mutex};
                // Ahead of the graphics jobs, after the older compute ones: the recording
                // thread binds them in this order.
                async_queue.insert(async_queue.begin() + async_compute_queued++, std::move(job));
            }
            async_cv.notify_one();
        } else {
            LogSyncPipeline("compute", async_workers.empty() ? "async off" : "not deferred",
                            sync_start, infos[0]->pgm_hash, 0);
        }
        RegisterPipelineData(compute_key, sdata);
        ++num_new_pipelines;

        if (EmulatorSettings.IsShaderCollect()) {
            auto& m = modules[0];
            module_related_pipelines[m].emplace_back(compute_key);
        }
    }
    return it->second.get();
}

bool PipelineCache::RefreshGraphicsKey() {
    std::memset(&graphics_key, 0, sizeof(GraphicsPipelineKey));
    const auto& regs = liverpool->regs;
    auto& key = graphics_key;

    const bool db_enabled = regs.depth_buffer.DepthValid() || regs.depth_buffer.StencilValid();

    key.z_format = regs.depth_buffer.DepthValid() ? regs.depth_buffer.z_info.format
                                                  : AmdGpu::DepthBuffer::ZFormat::Invalid;
    key.stencil_format = regs.depth_buffer.StencilValid()
                             ? regs.depth_buffer.stencil_info.format
                             : AmdGpu::DepthBuffer::StencilFormat::Invalid;
    key.depth_clamp_enable = !regs.depth_render_override.disable_viewport_clamp;
    key.depth_clip_enable = regs.clipper_control.ZclipEnable();
    key.clip_space = regs.clipper_control.clip_space;
    key.provoking_vtx_last = regs.polygon_control.provoking_vtx_last;
    key.prim_type = regs.primitive_type;
    key.polygon_mode = regs.polygon_control.PolyMode();
    key.patch_control_points =
        regs.stage_enable.hs_en ? regs.ls_hs_config.hs_input_control_points : 0;
    key.logic_op = regs.color_control.rop3;
    key.depth_samples = db_enabled ? regs.depth_buffer.NumSamples() : 1;
    key.num_samples = key.depth_samples;
    key.cb_shader_mask = regs.color_shader_mask;

    const bool skip_cb_binding =
        regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;

    // First pass to fill render target information needed by shader recompiler
    for (s32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS && !skip_cb_binding; ++cb) {
        const auto& col_buf = regs.color_buffers[cb];
        if (!col_buf || !regs.color_target_mask.GetMask(cb)) {
            // No attachment bound or writing to it is disabled.
            continue;
        }

        // Fill color target information
        auto& color_buffer = key.color_buffers[cb];
        color_buffer.data_format = col_buf.GetDataFmt();
        color_buffer.num_format = col_buf.GetNumberFmt();
        color_buffer.num_conversion = col_buf.GetNumberConversion();
        color_buffer.export_format = regs.color_export_format.GetFormat(cb);
        color_buffer.swizzle = col_buf.Swizzle();

        const auto& bc = regs.blend_control[cb];
        color_buffer.blend_self_scale =
            bc.enable && !col_buf.info.blend_bypass &&
            (bc.color_func == AmdGpu::BlendControl::BlendFunc::Min ||
             bc.color_func == AmdGpu::BlendControl::BlendFunc::Max) &&
            bc.color_src_factor == AmdGpu::BlendControl::BlendFactor::SrcColor &&
            bc.color_dst_factor == AmdGpu::BlendControl::BlendFactor::DstColor;
    }

    // Compile and bind shader stages
    if (!RefreshGraphicsStages()) {
        return false;
    }

    // Second pass to mask out render targets not written by shader and fill remaining info
    u8 color_samples = 0;
    bool all_color_samples_same = true;
    for (s32 cb = 0; cb < key.num_color_attachments && !skip_cb_binding; ++cb) {
        const auto& col_buf = regs.color_buffers[cb];
        const u32 target_mask = regs.color_target_mask.GetMask(cb);
        if (!col_buf || !target_mask) {
            continue;
        }
        if ((key.mrt_mask & (1u << cb)) == 0) {
            std::memset(&key.color_buffers[cb], 0, sizeof(Shader::PsColorBuffer));
            continue;
        }

        // Fill color blending information
        if (regs.blend_control[cb].enable && !col_buf.info.blend_bypass) {
            key.blend_controls[cb] = regs.blend_control[cb];
        }

        // Apply swizzle to target mask
        key.write_masks[cb] =
            vk::ColorComponentFlags{key.color_buffers[cb].swizzle.ApplyMask(target_mask)};

        // Fill color samples
        const u8 prev_color_samples = std::exchange(color_samples, col_buf.NumSamples());
        all_color_samples_same &= color_samples == prev_color_samples || prev_color_samples == 0;
        key.color_samples[cb] = color_samples;
        key.num_samples = std::max(key.num_samples, color_samples);
    }

    // Force all color samples to match depth samples to avoid unsupported MSAA configuration
    if (color_samples != 0) {
        const bool depth_mismatch = db_enabled && color_samples != key.depth_samples;
        if (!all_color_samples_same && !instance.IsMixedAnySamplesSupported() ||
            all_color_samples_same && depth_mismatch && !instance.IsMixedDepthSamplesSupported()) {
            key.color_samples.fill(key.depth_samples);
            key.num_samples = key.depth_samples;
        }
    }

    return true;
}

bool PipelineCache::RefreshGraphicsStages() {
    const auto& regs = liverpool->regs;
    auto& key = graphics_key;
    fetch_shader = nullptr;

    Shader::Backend::Bindings binding{};
    const auto bind_stage = [&](HwStage stage_in, SwStage stage_out) -> bool {
        const auto stage_in_idx = static_cast<u32>(stage_in);
        const auto stage_out_idx = static_cast<u32>(stage_out);
        // sotc: the bindings of the later stages follow from this one's: they wait for it.
        if (translation_pending || !regs.stage_enable.IsStageEnabled(stage_in_idx)) {
            key.stage_hashes[stage_out_idx] = 0;
            infos[stage_out_idx] = nullptr;
            return false;
        }

        const auto* pgm = regs.ProgramForStage(stage_in_idx);
        if (!pgm || !pgm->Address<u32*>()) {
            key.stage_hashes[stage_out_idx] = 0;
            infos[stage_out_idx] = nullptr;
            return false;
        }

        const auto params = AmdGpu::GetParams(*pgm);
        std::tie(infos[stage_out_idx], modules[stage_out_idx], key.stage_hashes[stage_out_idx]) =
            GetProgram(stage_in, stage_out, params, binding, async_translate_ok);
        return !translation_pending;
    };

    infos.fill(nullptr);
    modules.fill(nullptr);

    bind_stage(HwStage::Fragment, SwStage::Fragment);

    const auto* fs_info = infos[static_cast<u32>(SwStage::Fragment)];
    key.mrt_mask = fs_info ? fs_info->mrt_mask : 0u;
    key.num_color_attachments = std::bit_width(key.mrt_mask);

    switch (regs.stage_enable.raw) {
    case AmdGpu::ShaderStageEnable::VgtStages::EsGs:
        if (!instance.IsGeometryStageSupported()) {
            LOG_WARNING(Render_Vulkan, "Geometry shader stage unsupported, skipping");
            return false;
        }
        if (regs.vgt_gs_mode.onchip || regs.vgt_strmout_config.raw) {
            LOG_WARNING(Render_Vulkan, "Geometry shader features unsupported, skipping");
            return false;
        }
        if (!bind_stage(HwStage::Export, SwStage::Vertex)) {
            return false;
        }
        if (!bind_stage(HwStage::Geometry, SwStage::Geometry)) {
            return false;
        }
        break;
    case AmdGpu::ShaderStageEnable::VgtStages::LsHs:
        if (!instance.IsTessellationSupported()) {
            return false;
        }
        if (!bind_stage(HwStage::Hull, SwStage::TessellationControl)) {
            return false;
        }
        if (!bind_stage(HwStage::Vertex, SwStage::TessellationEval)) {
            return false;
        }
        if (!bind_stage(HwStage::Local, SwStage::Vertex)) {
            return false;
        }
        break;
    case AmdGpu::ShaderStageEnable::VgtStages::LsHsEsGs:
        if (!instance.IsTessellationSupported()) {
            return false;
        }
        if (!instance.IsGeometryStageSupported()) {
            LOG_WARNING(Render_Vulkan, "Geometry shader stage unsupported, skipping");
            return false;
        }
        if (regs.vgt_gs_mode.onchip || regs.vgt_strmout_config.raw) {
            LOG_WARNING(Render_Vulkan, "Geometry shader features unsupported, skipping");
            return false;
        }
        if (!bind_stage(HwStage::Hull, SwStage::TessellationControl)) {
            return false;
        }
        if (!bind_stage(HwStage::Export, SwStage::TessellationEval)) {
            return false;
        }
        if (!bind_stage(HwStage::Local, SwStage::Vertex)) {
            return false;
        }
        if (!bind_stage(HwStage::Geometry, SwStage::Geometry)) {
            return false;
        }
        break;
    case AmdGpu::ShaderStageEnable::VgtStages::Vs:
        bind_stage(HwStage::Vertex, SwStage::Vertex);
        break;
    default:
        LOG_WARNING(Render_Vulkan, "unimplemented shader stage {}", (u32)regs.stage_enable.raw);
        return false;
    }

    if (translation_pending) {
        return false;
    }

    const auto* vs_info = infos[static_cast<u32>(SwStage::Vertex)];
    if (vs_info && fetch_shader && !instance.IsVertexInputDynamicState()) {
        // Without vertex input dynamic state, the pipeline needs to specialize on format.
        // Stride will still be handled outside the pipeline using dynamic state.
        u32 vertex_binding = 0;
        for (const auto& attrib : fetch_shader->attributes) {
            const auto& buffer = attrib.GetSharp(*vs_info);
            ASSERT_MSG(vertex_binding < MaxVertexBufferCount,
                       "Vertex attribute binding count exceeded limit: {} >= {}", vertex_binding,
                       MaxVertexBufferCount);
            key.vertex_buffer_formats[vertex_binding++] =
                Vulkan::LiverpoolToVK::SurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt());
        }
    }

    return true;
}

bool PipelineCache::RefreshComputeKey() {
    Shader::Backend::Bindings binding{};
    const auto& cs_pgm = liverpool->GetCsRegs();
    const auto cs_params = AmdGpu::GetParams(cs_pgm);
    std::tie(infos[0], modules[0], compute_key.value) =
        GetProgram(HwStage::Compute, SwStage::Compute, cs_params, binding);
    return true;
}

vk::ShaderModule PipelineCache::CompileModule(Shader::Info& info, Shader::RuntimeInfo& runtime_info,
                                              const std::span<const u32>& code, size_t perm_idx,
                                              Shader::Backend::Bindings& binding,
                                              Shader::Pools* worker_pools,
                                              std::vector<u32>* spv_out) {
    LOG_INFO(Render_Vulkan, "Compiling {} shader {:#x} {}", info.hw_stage, info.pgm_hash,
             perm_idx != 0 ? "(permutation)" : "");
    // sotc: the frame columns are command-processor time; worker time is counted apart.
    std::optional<SotcStats::FrameTimer> frame_timer;
    if (!worker_pools) {
        frame_timer.emplace(SotcStats::FrameCompile);
        SotcStats::frame_compiles.fetch_add(1, std::memory_order_relaxed);
    }
    DumpShader(code, info.pgm_hash, info.hw_stage, perm_idx, "bin");
    const SotcStats::ScopedTimer stall_timer{SotcStats::shader_ns};
    SotcStats::shaders_compiled.fetch_add(1, std::memory_order_relaxed);

    auto phase_start = std::chrono::steady_clock::now();
    const auto sync_start = phase_start;
    const auto phase = [&](int i) {
        if (SotcStats::kFpsLog) {
            const auto now = std::chrono::steady_clock::now();
            SotcStats::compile_phase_ns[i].fetch_add(
                std::chrono::duration_cast<std::chrono::nanoseconds>(now - phase_start).count(),
                std::memory_order_relaxed);
            phase_start = now;
        }
    };
    const auto ir_program = Shader::TranslateProgram(code, worker_pools ? *worker_pools : pools,
                                                     info, runtime_info, profile);
    phase(0);
    auto spv = Shader::Backend::SPIRV::EmitSPIRV(profile, runtime_info, ir_program, binding);
    DumpShader(spv, info.pgm_hash, info.hw_stage, perm_idx, "spv");
    phase(1);
    // sotc: SOTC_PIPE_TRACE=1: the resources each module declares (see GraphicsPipeline).
    static const bool pipe_trace = std::getenv("SOTC_PIPE_TRACE") != nullptr;
    if (pipe_trace) {
        std::fprintf(stderr, "SOTC PIPE TRACE module %#llx #%zu stage %u: buffers %zu images %zu samplers %zu\n",
                     static_cast<unsigned long long>(info.pgm_hash), perm_idx, u32(info.sw_stage),
                     info.buffers.size(), info.images.size(), info.samplers.size());
    }

    vk::ShaderModule module;

    auto patch = GetShaderPatch(info.pgm_hash, info.hw_stage, perm_idx, "spv", spv);
    phase(2);
    const bool is_patched = patch && EmulatorSettings.IsPatchShaders();
    if (is_patched) {
        LOG_INFO(Loader, "Loaded patch for {} shader {:#x}", info.hw_stage, info.pgm_hash);
        module = CompileSPV(*patch, instance.GetDevice());
    } else {
        module = CompileSPV(spv, instance.GetDevice());
    }
    phase(3);

    if (spv_out) {
        *spv_out = std::move(spv);
    } else {
        RegisterShaderBinary(std::move(spv), info.pgm_hash, perm_idx);
    }
    phase(4);

    // sotc: SOTC_SYNC_COMPILE_LOG=1: translations done on the command processor itself (they hold
    // the frame), with their stage and time, first 200.
    static const bool sync_log = std::getenv("SOTC_SYNC_COMPILE_LOG") != nullptr;
    if (sync_log && !worker_pools) {
        static std::atomic<u32> shown{0};
        if (shown.fetch_add(1, std::memory_order_relaxed) < 200) {
            const double ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                          sync_start)
                    .count();
            std::fprintf(stderr,
                         "SOTC SYNC COMPILE stage %u/%u %#llx perm %zu %.1f ms (indices %u, in "
                         "place %d)\n",
                         u32(info.hw_stage), u32(info.sw_stage),
                         static_cast<unsigned long long>(info.pgm_hash), perm_idx, ms,
                         liverpool ? u32(liverpool->regs.num_indices) : 0u,
                         in_place_programs.contains(info.pgm_hash) ? 1 : 0);
        }
    }
    const auto name = GetShaderName(info.hw_stage, info.pgm_hash, perm_idx);
    Vulkan::SetObjectName(instance.GetDevice(), module, name);
    if (EmulatorSettings.IsShaderCollect()) {
        DebugState.CollectShader(name, info.sw_stage, module, spv, code,
                                 patch ? *patch : std::span<const u32>{}, is_patched);
    }
    return module;
}

PipelineCache::Result PipelineCache::GetProgram(HwStage hw_stage, SwStage sw_stage,
                                                const Shader::ShaderParams& params,
                                                Shader::Backend::Bindings& binding,
                                                bool async_ok) {
    // sotc: copied only where CompileModule needs a mutable one (it was copied on every call).
    const auto& rt = BuildRuntimeInfo(hw_stage, sw_stage);
    if (!async_ok && hw_stage == HwStage::Compute && !prefetched_computes.empty() &&
        prefetched_computes.contains(params.hash)) {
        WaitPrefetchedCompute(params.hash);
    }
    if (async_ok && !program_cache.contains(params.hash) &&
        !in_place_programs.contains(params.hash)) {
        if (pending_programs.insert(params.hash).second) {
            QueueAsyncTranslate(hw_stage, sw_stage, params, rt, binding, nullptr, nullptr, 0);
        }
        translation_pending = true;
        return {nullptr, vk::ShaderModule{}, 0};
    }
    auto [it_pgm, new_program] = program_cache.try_emplace(params.hash);
    if (new_program) {
        it_pgm.value() = std::make_unique<Program>(hw_stage, sw_stage, params);
        auto& program = it_pgm.value();
        auto start = binding;
        auto runtime_info = rt;
        const auto module = CompileModule(program->info, runtime_info, params.code, 0, binding);
        auto spec = Shader::StageSpecialization(program->info, runtime_info, profile, start);
        const auto perm_hash = HashCombine(params.hash, 0);

        RegisterShaderMeta(program->info, spec.fetch_shader_data, spec, perm_hash, 0);
        program->AddPermut(module, std::move(spec));
        if (auto& fetch = program->modules[0].spec.fetch_shader_data; !fetch.Empty()) {
            fetch_shader = &fetch;
        }
        return std::make_tuple(&program->info, module, perm_hash);
    }

    auto& program = it_pgm.value();
    auto& info = program->info;
    info.PgmBase() = params.Base(); // Needs to be actualized for inline cbuffer address fixup
    info.UserData() = params.user_data;
    info.RefreshFlatBuf();
    auto spec = Shader::StageSpecialization(info, rt, profile, binding);

    size_t perm_idx = program->modules.size();
    u64 perm_hash = HashCombine(params.hash, perm_idx);

    vk::ShaderModule module{};

    const auto it = std::ranges::find(program->modules, spec, &Program::Module::spec);
    if (it == program->modules.end() && async_ok && !program->translate_in_place) {
        if (std::ranges::find(program->pending_specs, spec) == program->pending_specs.end()) {
            QueueAsyncTranslate(hw_stage, sw_stage, params, rt, binding, program.get(), &spec,
                                perm_idx);
            program->pending_specs.push_back(spec);
        }
        translation_pending = true;
        return {nullptr, vk::ShaderModule{}, 0};
    }
    if (it == program->modules.end()) {
        auto new_info = Shader::Info(hw_stage, sw_stage, params);
        auto runtime_info = rt;
        module = CompileModule(new_info, runtime_info, params.code, perm_idx, binding);
        SameResourceShape(info, new_info, params.hash, perm_idx);

        RegisterShaderMeta(info, spec.fetch_shader_data, spec, perm_hash, perm_idx);
        program->AddPermut(module, std::move(spec));
    } else {
        info.AddBindings(binding);
        module = it->module;
        perm_idx = std::distance(program->modules.begin(), it);
        perm_hash = HashCombine(params.hash, perm_idx);
    }
    if (auto& fetch = program->modules[perm_idx].spec.fetch_shader_data; !fetch.Empty()) {
        fetch_shader = &fetch;
    }
    return std::make_tuple(&program->info, module, perm_hash);
}

std::optional<vk::ShaderModule> PipelineCache::ReplaceShader(vk::ShaderModule module,
                                                             std::span<const u32> spv_code) {
    last_graphics_pipeline = nullptr; // sotc: pipelines may be erased below
    std::optional<vk::ShaderModule> new_module{};
    for (const auto& [_, program] : program_cache) {
        for (auto& m : program->modules) {
            if (m.module == module) {
                const auto& d = instance.GetDevice();
                d.destroyShaderModule(m.module);
                m.module = CompileSPV(spv_code, d);
                new_module = m.module;
            }
        }
    }
    if (module_related_pipelines.contains(module)) {
        auto& pipeline_keys = module_related_pipelines[module];
        for (auto& key : pipeline_keys) {
            if (std::holds_alternative<GraphicsPipelineKey>(key)) {
                auto& graphics_key = std::get<GraphicsPipelineKey>(key);
                graphics_pipelines.erase(graphics_key);
            } else if (std::holds_alternative<ComputePipelineKey>(key)) {
                auto& compute_key = std::get<ComputePipelineKey>(key);
                compute_pipelines.erase(compute_key);
            }
        }
    }
    return new_module;
}

std::string PipelineCache::GetShaderName(Shader::HwStage stage, u64 hash,
                                         std::optional<size_t> perm) {
    if (perm) {
        return fmt::format("{}_{:#018x}_{}", stage, hash, *perm);
    }
    return fmt::format("{}_{:#018x}", stage, hash);
}

void PipelineCache::DumpShader(std::span<const u32> code, u64 hash, Shader::HwStage stage,
                               size_t perm_idx, std::string_view ext) {
    if (!EmulatorSettings.IsDumpShaders()) {
        return;
    }

    using namespace Common::FS;
    const auto dump_dir = GetUserPath(PathType::ShaderDir) / "dumps";
    if (!std::filesystem::exists(dump_dir)) {
        std::filesystem::create_directories(dump_dir);
    }
    const auto filename = fmt::format("{}.{}", GetShaderName(stage, hash, perm_idx), ext);
    const auto file = IOFile{dump_dir / filename, FileAccessMode::Create};
    file.WriteSpan(code);
}

std::optional<std::vector<u32>> PipelineCache::GetShaderPatch(u64 hash, Shader::HwStage stage,
                                                              size_t perm_idx, std::string_view ext,
                                                              std::span<const u32> generated) {

    using namespace Common::FS;
    const auto patch_dir = GetUserPath(PathType::ShaderDir) / "patch";
    // sotc: the patch folder is listed once; two filesystem checks per compiled shader cost
    // ~0.34 s over a 200 s attract run with an empty shader cache (7% of the compile time).
    static const std::unordered_set<std::string> patch_files = [&] {
        std::unordered_set<std::string> names;
        std::error_code ec;
        if (!std::filesystem::exists(patch_dir, ec)) {
            std::filesystem::create_directories(patch_dir, ec);
        }
        for (const auto& entry : std::filesystem::directory_iterator(patch_dir, ec)) {
            names.insert(entry.path().filename().string());
        }
        return names;
    }();
    const auto filename = fmt::format("{}.{}", GetShaderName(stage, hash, perm_idx), ext);
    if (!patch_files.contains(filename)) {
        return {};
    }
    const auto filepath = patch_dir / filename;
    const u64 generated_hash = XXH3_64bits(generated.data(), generated.size_bytes());
    auto base_path = filepath;
    base_path += ".base";
    if (std::filesystem::exists(base_path)) {
        const auto base_file = IOFile{base_path, FileAccessMode::Read};
        std::string text(base_file.GetSize(), '\0');
        base_file.ReadSpan(std::span<char>{text});
        const u64 base_hash = std::strtoull(text.c_str(), nullptr, 16);
        if (base_hash != generated_hash) {
            LOG_WARNING(Loader,
                        "Not applying patch {}: made for a different module ({:#018x}, this GPU "
                        "generated {:#018x})",
                        filename, base_hash, generated_hash);
            return {};
        }
    } else {
        LOG_INFO(Loader, "Patch {} has no .base file; generated module hash {:#018x}", filename,
                 generated_hash);
    }
    const auto file = IOFile{patch_dir / filename, FileAccessMode::Read};
    std::vector<u32> code(file.GetSize() / sizeof(u32));
    file.Read(code);
    return code;
}
} // namespace Vulkan
