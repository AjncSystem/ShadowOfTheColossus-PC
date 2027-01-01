// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/interval_set.h"
#include "common/types.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/types.h"

namespace VideoCore {
class BlitHelper;
} // namespace VideoCore

namespace Vulkan {

class Instance;
class Scheduler;

class Runtime {
public:
    explicit Runtime(const Instance& instance, Scheduler& scheduler);
    ~Runtime() = default;

    const Instance& GetInstance() const {
        return instance;
    }

    StagingBufferPool& GetStagingPool() {
        return staging_pool;
    }

    void TickFrame();

    void CopyBuffer(const VideoCore::Buffer* src, const VideoCore::Buffer* dst,
                    std::span<const vk::BufferCopy> copies);

    void FillBuffer(const VideoCore::Buffer* dst, u64 offset, u64 size, u32 value);

    void InlineData(VideoCore::Buffer* dst, u64 offset, u32 value);

    bool Transit(VideoCore::Image* image, vk::ImageLayout dst_layout,
                 vk::PipelineStageFlags2 dst_stage, vk::AccessFlags2 dst_access,
                 std::optional<VideoCore::SubresourceRange> subres_range = {});

    void UploadImage(VideoCore::Image* dst, const VideoCore::Buffer* src,
                     std::span<const vk::BufferImageCopy> upload_copies);
    /// sotc: SOTC_UPLOAD_PREPASS=1: set right before UploadImage when its source bytes are already
    /// on the host (staging written by the CPU, or the game's memory read directly). A never-used
    /// image is then uploaded in the submission's upload command buffer, which runs before the
    /// primary one, instead of ending the render pass in the middle of the frame.
    bool upload_source_host_ready = false;
    void DownloadImage(VideoCore::Image* src, const VideoCore::Buffer* dst,
                       std::span<const vk::BufferImageCopy> download_copies);

    void CopyImage(VideoCore::Image* src, VideoCore::Image* dst);
    void CopyImageWithBuffer(VideoCore::Image* src, VideoCore::Image* dst,
                             const VideoCore::Buffer* buffer, u64 offset);
    void CopyMip(VideoCore::Image* src, VideoCore::Image* dst, u32 mip, u32 slice);

    void CopyColorAndDepth(VideoCore::Image* src, VideoCore::Image* dst);

    void CopyDepthStencil(VideoCore::Image* src, VideoCore::Image* dst,
                          const VideoCore::SubresourceRange& sub_range);

    void ResolveImage(VideoCore::Image* src, VideoCore::Image* dst,
                      const VideoCore::SubresourceRange& src_range,
                      const VideoCore::SubresourceRange& dst_range);
    void ClearImage(VideoCore::Image* dst, const VideoCore::SubresourceRange& range,
                    const vk::ClearValue& clear_value);

    void SetBackingSamples(VideoCore::Image* image, u32 num_samples, bool copy_backing = true);

    void AccessBuffer(const VideoCore::Buffer* handle, u64 offset, u64 size,
                      vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src_access);

    bool IsBufferAccessed(const VideoCore::Buffer* handle, u64 offset, u64 size,
                          bool check_read_access = false);

    void FlushBarriers();

    /// sotc: moves on whenever the recorded accesses are forgotten (a barrier was written).
    [[nodiscard]] u64 AccessEpoch() const noexcept {
        return access_epoch;
    }

    /// sotc: image barriers waiting for FlushBarriers (SOTC_DEPTHFAST_VERIFY compares it).
    [[nodiscard]] size_t PendingImageBarriers() const {
        return static_cast<size_t>(image_barriers.size());
    }

private:
    void MakeCurrent(const VideoCore::Buffer* handle);

private:
    const Instance& instance;
    Scheduler& scheduler;
    std::unique_ptr<VideoCore::BlitHelper> blit_helper;
    StagingBufferPool staging_pool;
    struct BufferBarriers {
        const VideoCore::Buffer* handle;
        using AccessList = IntervalList<Interval>;
        AccessList read_ranges;
        AccessList write_ranges;
    };
public:
    /// sotc: SOTC_CULL_QUEUE: the barrier tracking of another command stream (the cull queue's);
    /// swapped in while its commands are recorded so the graphics tracking stays untouched.
    struct BarrierState {
        std::vector<BufferBarriers> resources;
        std::size_t active_resources{};
        BufferBarriers* resource{};
        vk::MemoryBarrier2 memory_barrier{};
        VideoCore::Image::Barriers image_barriers;
    };
    void SwapBarrierState(BarrierState& state);
    /// sotc: forgets the pending accesses without recording a barrier (a new command buffer
    /// that starts with a full barrier of its own).
    void ResetBarrierState();
    [[nodiscard]] bool HasPendingImageBarriers() const {
        return !image_barriers.empty();
    }

private:
    BufferBarriers* resource{};
    std::vector<BufferBarriers> resources;
    // sotc: entries [0, active_resources) are live. With access_reuse the rest keep their list
    // capacity across barriers (no malloc for the first ranges after every FlushBarriers);
    // SOTC_ACCESS_REUSE=0 clears the vector as before. access_union: IntervalList::AddUnion
    // (SOTC_ACCESS_UNION=0: Add).
    std::size_t active_resources{};
    bool access_reuse{true};
    bool access_union{true};
    // sotc: BbToggle::DrawBindMemo. The accesses applied since the last FlushBarriers (the epoch),
    // direct mapped: applying the same one again changes neither range list nor barrier masks, so
    // a draw that binds what the previous one bound skips them (AccessBuffer).
    struct AccessMemo {
        const VideoCore::Buffer* handle{};
        u64 offset{};
        u64 size{};
        u64 stage{};
        u64 access{};
        u64 epoch{};
    };
    static constexpr std::size_t NumAccessMemos = 64;
    std::array<AccessMemo, NumAccessMemos> access_memos{};
    u64 access_epoch{1};
    VideoCore::Image::Barriers image_barriers;
    vk::MemoryBarrier2 memory_barrier{};
};

} // namespace Vulkan
