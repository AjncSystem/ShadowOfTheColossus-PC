// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <chrono>
#include <shared_mutex>

#include "common/types.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/renderer_vulkan/vk_common.h"

#include <boost/container/small_vector.hpp>

namespace Shader {
struct Info;
struct PushData;
} // namespace Shader

namespace Vulkan {

static constexpr auto AllGraphicsStageBits =
    vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eTessellationControl |
    vk::ShaderStageFlagBits::eTessellationEvaluation | vk::ShaderStageFlagBits::eGeometry |
    vk::ShaderStageFlagBits::eFragment;

class Instance;
class Scheduler;
class DescriptorHeap;

/// sotc: Intel's Windows driver (igvk64.dll, Arc A580, issue #191 / AjncSystem #491, #505)
/// crashed inside vkGetPipelineCacheData on the driver cache saver thread while pipeline workers
/// were inside the driver creating pipelines with the same VkPipelineCache. Vulkan asks for no
/// external synchronization there, so every create call that uses the saved VkPipelineCache
/// (graphics, compute: pipeline workers, command processor, recorder) holds a Use, and
/// PipelineCache::SaveDriverCacheQuiet reads the cache only with the gate held exclusively and
/// after no pipeline was created for a while. One uncontended shared lock per pipeline created.
struct DriverCacheGate {
    static inline std::shared_timed_mutex mutex;
    static inline std::atomic<u64> creations{0};        ///< create calls that returned
    static inline std::atomic<s64> last_creation_ns{0}; ///< NowNs() when the last one returned

    static s64 NowNs() {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    struct Use {
        Use() {
            mutex.lock_shared();
        }
        ~Use() {
            last_creation_ns.store(NowNs(), std::memory_order_relaxed);
            creations.fetch_add(1, std::memory_order_relaxed);
            mutex.unlock_shared();
        }
        Use(const Use&) = delete;
        Use& operator=(const Use&) = delete;
    };
};

class Pipeline {
public:
    Pipeline(const Instance& instance, Scheduler& scheduler, DescriptorHeap& desc_heap,
             const Shader::Profile& profile, vk::PipelineCache pipeline_cache,
             bool is_compute = false);
    virtual ~Pipeline();

    vk::Pipeline Handle() const noexcept {
        return *pipeline;
    }

    vk::PipelineLayout GetLayout() const noexcept {
        return *pipeline_layout;
    }

    auto GetStages() const {
        static_assert(static_cast<u32>(Shader::SwStage::Compute) == Shader::MaxStageTypes - 1);
        if (is_compute) {
            return std::span{stages.cend() - 1, stages.cend()};
        } else {
            return std::span{stages.cbegin(), stages.cend() - 1};
        }
    }

    const Shader::Info& GetStage(Shader::SwStage stage) const noexcept {
        return *stages[u32(stage)];
    }

    bool IsCompute() const {
        return is_compute;
    }

    /// sotc: BbToggle::DrawReplay. Rasterizer::FastBindEligible's part that only depends on the
    /// stage infos (immutable once the pipeline exists): -1 not computed, 0 / 1 the answer. Draw
    /// thread only.
    mutable s8 fast_bind_static{-1};

    using DescriptorWrites = std::vector<vk::WriteDescriptorSet>;
    void BindResources(DescriptorWrites& set_writes, const Shader::PushData& push_data) const;

protected:
    [[nodiscard]] std::string GetDebugString() const;

    const Instance& instance;
    Scheduler& scheduler;
    DescriptorHeap& desc_heap;
    const Shader::Profile& profile;
    vk::UniquePipeline pipeline;
    vk::UniquePipelineLayout pipeline_layout;
    vk::UniqueDescriptorSetLayout desc_layout;
    std::array<const Shader::Info*, Shader::MaxStageTypes> stages{};
    bool uses_push_descriptors{};
    bool is_compute;
};

} // namespace Vulkan
