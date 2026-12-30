// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <tsl/robin_map.h>
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/specialization.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_resource_pool.h"
#include "vulkan/vulkan.hpp"

template <>
struct std::hash<vk::ShaderModule> {
    std::size_t operator()(const vk::ShaderModule& module) const noexcept {
        return std::hash<size_t>{}(reinterpret_cast<size_t>((VkShaderModule)module));
    }
};

namespace AmdGpu {
class Liverpool;
}

namespace Serialization {
struct Archive;
}

namespace Shader {
struct Info;
}

namespace Vulkan {

class Instance;
class Scheduler;
class ShaderCache;

struct Program {
    struct Module {
        vk::ShaderModule module;
        Shader::StageSpecialization spec;
    };
    static constexpr size_t MaxPermutations = 8;
    using ModuleList = boost::container::small_vector<Module, MaxPermutations>;

    Shader::Info info;
    ModuleList modules{};
    /// sotc: permutations being translated by a pipeline worker (SOTC_ASYNC_TRANSLATE).
    std::vector<Shader::StageSpecialization> pending_specs;
    /// sotc: BbToggle::InstanceLists: a translation found that it reads other lanes of its wave (a
    /// program from the cache tells it when its list permutation is translated).
    bool reads_lanes{};
    /// sotc: list permutations dropped because the tables changed before the worker ran.
    u32 list_misses{};
    /// sotc: a worker read other tables than the draw that asked (the game reused them before
    /// the worker ran): this program's later permutations are translated in place.
    bool translate_in_place{};

    Program() = default;
    Program(Shader::HwStage stage, Shader::SwStage l_stage, Shader::ShaderParams params)
        : info{stage, l_stage, params} {}

    void AddPermut(vk::ShaderModule module, Shader::StageSpecialization&& spec) {
        modules.emplace_back(module, std::move(spec));
    }

    void InsertPermut(vk::ShaderModule module, Shader::StageSpecialization&& spec,
                      size_t perm_idx) {
        modules.resize(std::max(modules.size(), perm_idx + 1)); // <-- beware of realloc
        modules[perm_idx] = {module, std::move(spec)};
    }
};

struct DrawIndirectParams {
    u16 vertex_sgpr_offset;
    u32 instance_sgpr_offset;
};

class PipelineCache {
public:
    explicit PipelineCache(const Instance& instance, Scheduler& scheduler,
                           AmdGpu::Liverpool* liverpool, u32 sparse_page_shift);
    ~PipelineCache();

    void WarmUp();

    /// sotc: writes the driver's compiled pipelines to disk (sotc_vk_pipelines.bin), so the next
    /// start, also after an update of the port, does not compile them again.
    void SaveDriverCache();
    /// sotc: the save of the quiet mode (Intel's Windows driver, SOTC_DRIVER_CACHE_PERIODIC=0):
    /// only when pipelines were created since the last one, none for some seconds (while
    /// playing; not asked at exit, the last save there is), and with DriverCacheGate held so
    /// that no thread is inside a create call meanwhile.
    void SaveDriverCacheQuiet(bool at_exit);
    void Sync();

    bool LoadComputePipeline(Serialization::Archive& ar);
    bool LoadGraphicsPipeline(Serialization::Archive& ar);
    bool LoadPipelineStage(Serialization::Archive& ar, size_t stage);

    const GraphicsPipeline* GetGraphicsPipeline(const DrawIndirectParams params = {});

    /// sotc: BbToggle::InstanceLists. The pipeline that draws what `base` does taking the instance
    /// index and base instance of each copy from a list (SwVertexRuntimeInfo::InstanceListFlag).
    /// Asked right after GetGraphicsPipeline(params) returned `base`, with the same registers.
    /// Null: it cannot have one, or it is not built yet (the draws use `base` meanwhile). One that
    /// does not exist yet is only asked for with `create`, and always built by a pipeline worker.
    const GraphicsPipeline* GetInstanceListPipeline(const GraphicsPipeline* base,
                                                    DrawIndirectParams params, bool create);

    const ComputePipeline* GetComputePipeline();

    /// sotc: SOTC_COMPUTE_PREFETCH (Liverpool::PrefetchComputeShaders): a compute shader that a
    /// dispatch further on will need and that is not translated yet goes to a pipeline worker
    /// now; GetProgram waits for that job instead of translating it again (command processor).
    void PrefetchCompute(const AmdGpu::ComputeProgram& cs);

    using Result = std::tuple<const Shader::Info*, vk::ShaderModule, u64>;
    /// sotc: async_ok: a stage that needs translating is queued for a pipeline worker instead
    /// (SOTC_ASYNC_TRANSLATE); it returns a null Info and sets translation_pending meanwhile.
    Result GetProgram(Shader::HwStage hw_stage, Shader::SwStage sw_stage,
                      const Shader::ShaderParams& params, Shader::Backend::Bindings& binding,
                      bool async_ok = false);

    std::optional<vk::ShaderModule> ReplaceShader(vk::ShaderModule module,
                                                  std::span<const u32> spv_code);

    static std::string GetShaderName(Shader::HwStage stage, u64 hash,
                                     std::optional<size_t> perm = {});

    auto& GetProfile() const {
        return profile;
    }

private:
    bool RefreshGraphicsKey();
    bool RefreshGraphicsStages();
    bool RefreshComputeKey();

    void DumpShader(std::span<const u32> code, u64 hash, Shader::HwStage stage, size_t perm_idx,
                    std::string_view ext);
    /// A patch is SPIR-V edited from the module the recompiler generated on one GPU. When a
    /// "<patch>.base" file holds the XXH3 hash of that module, the patch only applies while the
    /// generated module still matches it (other GPUs/drivers can get a different module).
    std::optional<std::vector<u32>> GetShaderPatch(u64 hash, Shader::HwStage stage, size_t perm_idx,
                                                   std::string_view ext,
                                                   std::span<const u32> generated);
    /// sotc: on a pipeline worker, worker_pools replaces the command processor's pools and the
    /// SPIR-V is returned in spv_out instead of being stored (the permutation index is only
    /// known when the command processor installs the module).
    vk::ShaderModule CompileModule(Shader::Info& info, Shader::RuntimeInfo& runtime_info,
                                   const std::span<const u32>& code, size_t perm_idx,
                                   Shader::Backend::Bindings& binding,
                                   Shader::Pools* worker_pools = nullptr,
                                   std::vector<u32>* spv_out = nullptr);
    const Shader::RuntimeInfo& BuildRuntimeInfo(Shader::HwStage stage, Shader::SwStage l_stage);
    /// sotc: BbToggle::InstanceLists: the vertex permutations of two pipelines were compiled for
    /// the same buffers and images.
    bool SameVertexResources(const GraphicsPipeline& a, const GraphicsPipeline& b) const;
    /// sotc: waits for the worker translating the prefetched compute program `hash`, or takes
    /// its job back when no worker has started it (the caller then translates it itself).
    void WaitPrefetchedCompute(u64 hash);

    [[nodiscard]] bool IsPipelineCacheDirty() const {
        return num_new_pipelines > 0;
    }

    /// sotc: SOTC_ASYNC_SHADERS (default on): a new graphics pipeline is built on a worker
    /// thread, and the draws that need it are skipped until it is ready (GetGraphicsPipeline
    /// returns nullptr meanwhile; its map entry stays null while pending). Compute dispatches are
    /// never skipped (the game reads compute results back): with SOTC_ASYNC_COMPUTE (default on)
    /// a new compute pipeline is built by a worker ahead of the graphics jobs, and the recording
    /// thread waits for it when it binds it (ComputePipeline::BindWhenReady).
    struct AsyncPipelineJob {
        ComputePipeline* compute{}; ///< a compute job: only Build() is run
        GraphicsPipelineKey key;
        u64 hash{};
        std::array<const Shader::Info*, MaxShaderStages> infos{};
        std::array<Shader::RuntimeInfo, MaxShaderStages> runtime_infos{};
        std::optional<Shader::Gcn::FetchShaderData> fetch_shader;
        std::array<vk::ShaderModule, MaxShaderStages> modules{};
        GraphicsPipeline::SerializationSupport sdata{};
        std::unique_ptr<GraphicsPipeline> pipeline;
        /// sotc: a pipeline of the boot preload (SOTC_ASYNC_PRELOAD): built from the cached
        /// state, and already in the cache (not registered again).
        bool preloaded{};
        /// sotc: BbToggle::InstanceLists: a list pipeline or its vertex permutation. No draw waits
        /// for it, so it goes after every other job.
        bool list{};

        /// sotc: SOTC_ASYNC_TRANSLATE (default on): a graphics shader stage seen for the first
        /// time (or a new permutation of one) is translated by a worker, queued after the compute
        /// jobs and ahead of the pipeline jobs; the draws that need it are skipped meanwhile, as
        /// for a pipeline being built. The command processor installs the result.
        struct Translate {
            Shader::HwStage hw_stage{};
            Shader::SwStage sw_stage{};
            u64 hash{};
            std::array<u32, Shader::ShaderParams::NumShaderUserData> user_data{};
            std::span<const u32> code;
            Shader::RuntimeInfo runtime_info{};
            Shader::Backend::Bindings start{};
            Program* program{}; ///< set for a new permutation of an existing program
            size_t perm_idx{};  ///< provisional (patch file name only)
            std::optional<Shader::StageSpecialization> spec;
            std::unique_ptr<Program> new_program;
            vk::ShaderModule module{};
            std::vector<u32> spv;
            bool stale{}; ///< the worker's specialization differs from spec (permutation)
            bool failed{}; ///< translation asserted (tables reused by the game meanwhile)
            bool reads_lanes{}; ///< sotc: Program::reads_lanes, of a new permutation
        };
        std::unique_ptr<Translate> translate; ///< a translation job
    };
    bool AsyncPipelineEligible() const;
    void QueueAsyncPipeline(u64 hash,
                            const GraphicsPipeline::SerializationSupport* preloaded = nullptr);
    bool AsyncPreloadEnabled() const;
    void QueueAsyncTranslate(Shader::HwStage hw_stage, Shader::SwStage sw_stage,
                             const Shader::ShaderParams& params, const Shader::RuntimeInfo& rt,
                             const Shader::Backend::Bindings& start, Program* program,
                             const Shader::StageSpecialization* spec, size_t perm_idx);
    void RunAsyncTranslate(AsyncPipelineJob::Translate& job);
    void TranslateOnWorker(AsyncPipelineJob::Translate& job, const Shader::ShaderParams& params,
                           Shader::Backend::Bindings& binding, Shader::RuntimeInfo& runtime_info,
                           Shader::Pools& worker_pools);
    void InstallTranslation(AsyncPipelineJob::Translate& job);
    void CollectAsyncPipelines();
    void AsyncPipelineWorker(std::stop_token token);

private:
    const Instance& instance;
    Scheduler& scheduler;
    AmdGpu::Liverpool* liverpool;
    DescriptorHeap desc_heap;
    vk::UniquePipelineCache pipeline_cache;
    size_t saved_driver_cache_size{};
    /// sotc: quiet mode (SaveDriverCacheQuiet): no periodic save while pipelines are built.
    bool driver_cache_quiet{};
    u64 saved_driver_cache_creations{}; ///< DriverCacheGate::creations at the last quiet save
    s64 driver_cache_save_ns{};         ///< DriverCacheGate::NowNs() of the last quiet save
    /// Reads the driver's cache (empty: failed or the size last saved) / writes it to disk.
    /// Both with driver_cache_save_mutex held.
    std::vector<u8> ReadDriverCache();
    void WriteDriverCache(const std::vector<u8>& data, const char* when);
    std::mutex driver_cache_save_mutex;
    std::jthread driver_cache_saver;
    vk::UniquePipelineLayout pipeline_layout;
    Shader::Profile profile{};
    Shader::Pools pools;
    DrawIndirectParams draw_indirect_params{};
    tsl::robin_map<size_t, std::unique_ptr<Program>> program_cache;
    tsl::robin_map<ComputePipelineKey, std::unique_ptr<ComputePipeline>> compute_pipelines;
    // sotc: any erase or clear must also null last_graphics_pipeline (see GetGraphicsPipeline).
    tsl::robin_map<GraphicsPipelineKey, std::unique_ptr<GraphicsPipeline>> graphics_pipelines;
    GraphicsPipelineKey last_graphics_key{};
    /// sotc: SOTC_CP_VERIFY=1, see GetGraphicsPipeline.
    void VerifyKeyMemo(bool fine, bool chunks_dirty);
    const GraphicsPipeline* last_graphics_pipeline{};
    /// sotc: the indirect parameters last_graphics_pipeline was built for (PipelineKeyMemo).
    DrawIndirectParams last_graphics_params{};
    std::array<Shader::RuntimeInfo, MaxShaderStages> runtime_infos{};
    std::array<const Shader::Info*, MaxShaderStages> infos{};
    std::array<vk::ShaderModule, MaxShaderStages> modules{};
    Shader::Gcn::FetchShaderData* fetch_shader{};
    GraphicsPipelineKey graphics_key{};
    ComputePipelineKey compute_key{};
    u32 num_new_pipelines{}; // new pipelines added to the cache since the game start

    // Only if Config::collectShadersForDebug()
    tsl::robin_map<vk::ShaderModule,
                   std::vector<std::variant<GraphicsPipelineKey, ComputePipelineKey>>>
        module_related_pipelines;

    // sotc: SOTC_ASYNC_SHADERS state (see AsyncPipelineJob). The workers are declared last so
    // they are stopped and joined before anything they use is destroyed.
    std::mutex async_mutex;
    std::condition_variable_any async_cv;
    std::deque<std::unique_ptr<AsyncPipelineJob>> async_queue;
    size_t async_compute_queued{}; ///< compute jobs at the head of async_queue, oldest first
    /// sotc: compute pipelines of the boot preload built by the workers (SOTC_ASYNC_PRELOAD);
    /// WarmUp waits for them and drops the ones the driver refused, as it does when it builds
    /// them itself.
    std::vector<ComputePipelineKey> preload_computes;
    /// sotc: preloaded compute pipelines the driver refused, out of the map but kept alive: their
    /// worker job may still be queued (it returns at once, the pipeline being claimed).
    std::vector<std::unique_ptr<ComputePipeline>> preload_refused;
    size_t async_translate_queued{}; ///< translation jobs right after them, oldest first
    size_t async_list_queued{};      ///< sotc: AsyncPipelineJob::list jobs, at the tail
    bool preload_list{}; ///< sotc: the pipeline LoadGraphicsPipeline is reading is a list one
    std::unordered_set<u64> pending_programs; ///< new programs being translated (CP only)
    std::unordered_set<u64> in_place_programs; ///< failed on a worker: translated here (CP only)
    /// sotc: SOTC_COMPUTE_PREFETCH: compute programs queued ahead (CP only), and the shader
    /// addresses already looked at, with their first code dwords (other code may be loaded
    /// there later).
    std::unordered_set<u64> prefetched_computes;
    std::unordered_map<u64, u64> prefetch_seen;
    const AmdGpu::ComputeProgram* cs_override{}; ///< BuildRuntimeInfo reads these registers
    std::condition_variable_any async_done_cv;   ///< a job was moved to async_done
    bool async_translate_ok{};  ///< this draw may queue its translations (CP only)
    bool translation_pending{}; ///< a stage of this draw is being translated (CP only)
    std::vector<std::unique_ptr<AsyncPipelineJob>> async_done;
    std::atomic<u32> async_done_count{0};
    std::vector<std::jthread> async_workers;
};

/// sotc: called when the window is closed (the process then ends with _Exit: no destructor
/// runs). In the quiet mode it saves the driver cache one last time (SaveDriverCacheQuiet).
void SaveDriverCacheAtExit();

} // namespace Vulkan
