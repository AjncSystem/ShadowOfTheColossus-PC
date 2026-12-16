// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <unordered_set>
#include <stb_image.h>
#include "common/path_util.h"
#ifdef _WIN32
#include <windows.h>
#endif
#include <xxhash.h>

#include "bbport_toggles.h"
#include "common/assert.h"
#include "common/debug.h"
#include "common/div_ceil.h"
#include "common/hash.h"
#include "common/scope_exit.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/page_manager.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/sotc_stats.h"
#include "video_core/texture_cache/host_compatibility.h"

#include <vk_mem_alloc.h>
#include <vulkan/vulkan_format_traits.hpp>
#include "video_core/texture_cache/texture_cache.h"
#include "video_core/sotc_crumbs.h"
#include "video_core/sotc_event.h"
#include "video_core/sotc_lod_stats.h"
#include "video_core/sotc_ui_lang.h"
#include "video_core/sotc_stats.h"
#include "video_core/texture_cache/tile_manager.h"

// sotc: src/probe.c (SOTC_WRITE_TRACE): the write faults recorded inside a range.
extern "C" void runtime_write_fault_dump(uintptr_t start, uint64_t size) __attribute__((weak));

namespace VideoCore {

void ReentrantMutex::AsymmetricBarrier() {
#ifdef _WIN32
    FlushProcessWriteBuffers();
#else
    std::atomic_thread_fence(std::memory_order_seq_cst);
#endif
}

static constexpr u64 PageShift = 12;
static constexpr u64 NumFramesBeforeRemoval = 32;

/// Writes downloaded image data back to guest memory, leaving out guest stack pages (never
/// protected, the CPU may hold newer data there).
static void WriteBackSkippingStacks(VAddr guest_address, const u8* data, u64 size) {
    ForEachNonStackRange(guest_address, size, [&](VAddr addr, u64 part) {
        Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(addr),
                                                  data + (addr - guest_address), part, 3);
    });
}

TextureCache::TextureCache(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                           Vulkan::Runtime& runtime_, AmdGpu::Liverpool* liverpool_,
                           BufferCache& buffer_cache_, PageManager& tracker_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_}, liverpool{liverpool_},
      buffer_cache{buffer_cache_}, tracker{tracker_}, blit_helper{instance, scheduler},
      tile_manager{instance, scheduler, runtime, buffer_cache.GetStreamBuffer()},
      readback_linear_images{EmulatorSettings.IsReadbackLinearImagesEnabled()} {

    u32 max_samplers = instance.GetMaxSamplerAllocationCount();
    trigger_gc_samplers = max_samplers * 3 / 4;
    pressure_gc_samplers = max_samplers * 7 / 8;
    critical_gc_samplers = max_samplers * 15 / 16;

    // Set up garbage collection parameters.
    if (!instance.CanReportMemoryUsage()) {
        trigger_gc_memory = 0;
        pressure_gc_memory = DEFAULT_PRESSURE_GC_MEMORY;
        critical_gc_memory = DEFAULT_CRITICAL_GC_MEMORY;
        return;
    }

    const s64 device_local_memory = static_cast<s64>(instance.GetTotalMemoryBudget());
    const s64 min_spacing_expected = device_local_memory - 1_GB;
    const s64 min_spacing_critical = device_local_memory - 512_MB;
    const s64 mem_threshold = std::min<s64>(device_local_memory, TARGET_GC_THRESHOLD);
    const s64 min_vacancy_expected = (6 * mem_threshold) / 10;
    const s64 min_vacancy_critical = (2 * mem_threshold) / 10;
    const s64 min_pressure_floor =
        std::clamp<s64>(device_local_memory / 4, 256_MB, DEFAULT_PRESSURE_GC_MEMORY);
    const s64 min_critical_floor =
        std::clamp<s64>(device_local_memory / 2, 512_MB, DEFAULT_CRITICAL_GC_MEMORY);
    pressure_gc_memory = static_cast<u64>(
        std::max<s64>(std::min(device_local_memory - min_vacancy_expected, min_spacing_expected),
                      min_pressure_floor));
    critical_gc_memory = static_cast<u64>(
        std::max<s64>(std::min(device_local_memory - min_vacancy_critical, min_spacing_critical),
                      min_critical_floor));
    trigger_gc_memory = static_cast<u64>((device_local_memory - mem_threshold) / 2);
    // Buffer arena residency is never released and competes for the same budget, so start
    // aggressive collection well before the budget is reached (80% left too little room on
    // 8 GB cards and new allocations failed).
    // sotc: SOTC_VRAM_GC_PERCENT (default 60, 30-95) moves that point: higher keeps more
    // textures resident on 8-16 GB cards (#143), lower helps 4-6 GB ones.
    static const u64 gc_percent = [] {
        const char* v = std::getenv("SOTC_VRAM_GC_PERCENT");
        return std::clamp<u64>(v ? std::strtoull(v, nullptr, 10) : 60ull, 30ull, 95ull);
    }();
    // sotc (#525): on big cards a percentage leaves far more room than needed: 60% of a 16 GB
    // card puts pressure and critical both at 9.6 GB, and after ~50 min of new areas the
    // working set reached it (9.3-9.5 GB): the collector jumped straight to aggressive and
    // evicted textures still in use (16-18 FPS after an area load). SOTC_VRAM_HEADROOM_MB
    // (the launcher's "Normal" passes 4096; 0 = off) keeps that much free instead when it
    // allows more than the percentage, at most 75% ("High"): 12 GB -> 66%, 16 and 24 GB -> 75%;
    // 10 GB and smaller keep the percentage.
    static const u64 headroom = [] {
        const char* v = std::getenv("SOTC_VRAM_HEADROOM_MB");
        return (v ? std::strtoull(v, nullptr, 10) : 0ull) << 20;
    }();
    u64 critical_cap = static_cast<u64>(device_local_memory) * gc_percent / 100;
    if (headroom != 0 && static_cast<u64>(device_local_memory) > headroom) {
        // Never past the launcher's "High" (75%): Normal must not keep more than High.
        critical_cap = std::min<u64>(
            std::max<u64>(critical_cap, static_cast<u64>(device_local_memory) - headroom),
            std::max<u64>(critical_cap, static_cast<u64>(device_local_memory) * 75 / 100));
    }
    critical_gc_memory = std::min<u64>(critical_gc_memory, critical_cap);
    pressure_gc_memory = std::min<u64>(pressure_gc_memory, critical_gc_memory);
    SotcStats::vram_budget = static_cast<u64>(device_local_memory);
    // sotc: for the one "SOTC memory config" line in the user's log (videoout/driver.cpp); the
    // LOG_INFO below does not reach it.
    SotcCrumbs::cfg_gc_percent.store(gc_percent, std::memory_order_relaxed);
    SotcCrumbs::cfg_gc_trigger.store(trigger_gc_memory, std::memory_order_relaxed);
    SotcCrumbs::cfg_gc_pressure.store(pressure_gc_memory, std::memory_order_relaxed);
    SotcCrumbs::cfg_gc_critical.store(critical_gc_memory, std::memory_order_relaxed);
    LOG_INFO(Render, "Video memory budget {} MB: collection from {} MB, pressure {} MB, critical {} MB",
             device_local_memory >> 20, trigger_gc_memory >> 20, pressure_gc_memory >> 20,
             critical_gc_memory >> 20);
    // sotc (#525): in the player's log too, so a report shows where the collector starts.
    SotcEvent::Log("TEXTURE",
                   SotcUi::T("Memória de vídeo %llu MB: limpeza de texturas a partir de %llu MB, forte a partir de %llu MB",
                             "Video memory %llu MB: texture cleanup from %llu MB, aggressive from %llu MB"),
                   static_cast<unsigned long long>(device_local_memory >> 20),
                   static_cast<unsigned long long>(pressure_gc_memory >> 20),
                   static_cast<unsigned long long>(critical_gc_memory >> 20));
}

TextureCache::~TextureCache() = default;

void TextureCache::ProcessDownloadImages() {
    // sotc: download_images is only ever filled (FindTexture/FindRenderTarget) under
    // readback_linear_images, a const member, so without it the set is always empty: skip the
    // mutex the GPU thread took twice per draw/dispatch for nothing.
    if (!readback_linear_images) {
        return;
    }
    std::unique_lock lk{download_images_mutex};
    for (const ImageId image_id : download_images) {
        DownloadImageMemory(image_id, true);
    }
    download_images.clear();
}

void TextureCache::DownloadImageMemory(ImageId image_id, bool sync) {
    Image& image = slot_images[image_id];
    if (False(image.flags & ImageFlagBits::GpuModified)) {
        return;
    }
    // sotc: SOTC_GC_DOWNLOAD=0: images freed by the collector are not written back to guest
    // memory. Asynchronous: the copy lands later, maybe over memory the game reused for a new
    // texture in the meantime (hunting the garbage on the Shrine altar, Maximum + PS4 Pro).
    static const bool gc_download = [] {
        const char* v = std::getenv("SOTC_GC_DOWNLOAD");
        return !v || v[0] != '0';
    }();
    if (!sync && !gc_download) {
        SotcStats::gc_downloads_skipped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const u32 download_size = image.info.pitch * image.info.size.height * image.info.size.depth *
                              image.info.resources.layers * (image.info.num_bits / 8);
    ASSERT(download_size <= image.info.guest_size);
    const auto download =
        runtime.GetStagingPool().Request(download_size, MemoryType::HostCached, 16, !sync);
    const vk::BufferImageCopy image_download = {
        .bufferOffset = download.offset,
        .bufferRowLength = image.info.pitch,
        .bufferImageHeight = image.info.size.height,
        .imageSubresource =
            {
                .aspectMask = image.info.props.is_depth ? vk::ImageAspectFlagBits::eDepth
                                                        : vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = image.info.resources.layers,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {image.info.size.width, image.info.size.height, image.info.size.depth},
    };
    runtime.DownloadImage(&image, download.buffer, std::span{&image_download, 1});
    if (sync) {
        scheduler.Finish();
        download.Invalidate();
        WriteBackSkippingStacks(image.info.guest_address, download.mapped, download_size);
    } else {
        scheduler.DeferPriorityOperation(
            [this, device_addr = image.info.guest_address, download, download_size] {
                download.Invalidate();
                WriteBackSkippingStacks(device_addr, download.mapped, download_size);
                runtime.GetStagingPool().FreeDeferred(download);
            });
    }
}

void TextureCache::DumpImage(ImageId image_id, const std::filesystem::path& path) {
    Image& image = slot_images[image_id];
    const bool is_depth = image.info.props.is_depth;
    const u32 texel = is_depth ? 4 : std::max(1u, image.info.num_bits / 8);
    const u32 width = image.info.size.width;
    const u32 height = image.info.size.height;
    const u32 depth = image.info.size.depth;
    const u32 layers = image.info.resources.layers;
    const u32 size = width * height * depth * layers * texel;
    if (size == 0 || size > 512_MB) {
        return;
    }
    const auto download = runtime.GetStagingPool().Request(size, MemoryType::HostCached, 16, true);
    const vk::BufferImageCopy copy = {
        .bufferOffset = download.offset,
        .bufferRowLength = width,
        .bufferImageHeight = height,
        .imageSubresource =
            {
                .aspectMask = is_depth ? vk::ImageAspectFlagBits::eDepth
                                       : vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = layers,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {width, height, depth},
    };
    runtime.DownloadImage(&image, download.buffer, std::span{&copy, 1});
    const auto name = fmt::format("{}_{:#x}_{}x{}x{}x{}_{}.raw", path.string(),
                                  image.info.guest_address, width, height, depth, layers,
                                  vk::to_string(image.info.pixel_format));
    scheduler.DeferPriorityOperation([this, download, size, name] {
        download.Invalidate();
        if (auto* f = std::fopen(name.c_str(), "wb")) {
            std::fwrite(download.mapped, 1, size, f);
            std::fclose(f);
        }
        runtime.GetStagingPool().FreeDeferred(download);
    });
}

void TextureCache::MarkAsMaybeDirty(ImageId image_id, Image& image) {
    // Do not hash guest memory here: this runs from the CPU fault handler with the cache mutex
    // held, and reading a GPU-modified (read-protected) page faults again, waits for the GPU
    // thread to flush it, while the GPU thread waits for this mutex. RefreshImage hashes the
    // first texels on the GPU thread anyway (an unset hash simply means "re-upload").
    image.flags |= ImageFlagBits::MaybeCpuDirty;
    UntrackImage(image_id);
}

void TextureCache::InvalidateMemory(VAddr addr, size_t size) {
    const auto pages_start = PageManager::GetPageAddr(addr);
    const auto pages_end = PageManager::GetNextPageAddr(addr + size - 1);
    // sotc: most guest write faults hit buffer pages without any image: no lock for them (they
    // made the command processor wait for the lock ~125 times a frame). An image registered
    // right after this check is uploaded from memory and tracked afterwards, as one registered
    // right after a locked invalidation would be. SOTC_TC_SKIP_EMPTY=0: always lock.
    static const bool skip_empty = [] {
        const char* v = std::getenv("SOTC_TC_SKIP_EMPTY");
        return !v || v[0] != '0';
    }();
    if (skip_empty) {
        bool any = false;
        ForEachPage(pages_start, pages_end - pages_start, [&](u64 page) {
            any = page >= NumImagePages || page_images[page].load(std::memory_order_acquire) != 0;
            return any;
        });
        if (!any) {
            return;
        }
    }
    std::scoped_lock lock{mutex};
    // sotc: a reused descriptor bind (SOTC_FAST_BIND) skips BindTextures, so it does not refresh
    // an image marked here, and nothing else told it: Rasterizer::InvalidateMemory marks the
    // buffer side first, whose epoch bump is its last act, and the image marks below came after
    // it; a bulk-write pre-invalidation over memory the buffer tracker holds no clean page of
    // bumped nothing at all. The draws of the same pipeline that followed in the submit kept the
    // old texels. The epoch moves here, after the marks (the order rule of the buffer side),
    // when an image newly became dirty. SOTC_TEX_EPOCH=0: as before.
    static const bool tex_epoch = [] {
        const char* v = std::getenv("SOTC_TEX_EPOCH");
        return !v || v[0] != '0';
    }();
    const auto dirty_bits = ImageFlagBits::CpuDirty | ImageFlagBits::MaybeCpuDirty;
    bool marked = false;
    SCOPE_EXIT {
        if (marked && tex_epoch) {
            SotcStats::mem_epoch.fetch_add(1, std::memory_order_release);
        }
    };
    ForEachImageInRegion(pages_start, pages_end - pages_start, [&](ImageId image_id, Image& image) {
        const auto before = image.flags & dirty_bits;
        SCOPE_EXIT {
            marked |= (image.flags & dirty_bits) != before;
        };
        const auto image_begin = image.info.guest_address;
        const auto image_end = image.info.guest_address + image.info.guest_size;
        if (image.Overlaps(addr, size)) {
            // Modified region overlaps image, so the image was definitely accessed by this fault.
            // Untrack the image, so that the range is unprotected and the guest can write freely.
            image.flags |= ImageFlagBits::CpuDirty;
            UntrackImage(image_id);
        } else if (pages_end < image_end) {
            // This page access may or may not modify the image.
            // We should not mark it as dirty now. If it really was modified
            // it will receive more invalidations on its other pages.
            // Remove tracking from this page only.
            UntrackImageHead(image_id);
        } else if (image_begin < pages_start) {
            // This page access does not modify the image but the page should be untracked.
            // We should not mark this image as dirty now. If it really was modified
            // it will receive more invalidations on its other pages.
            UntrackImageTail(image_id);
        } else {
            // Image begins and ends on this page so it can not receive any more invalidations.
            // We will check it's hash later to see if it really was modified.
            MarkAsMaybeDirty(image_id, image);
        }
    });
}

void TextureCache::InvalidateMemoryFromGPU(VAddr address, size_t max_size, bool any_overlap) {
    std::scoped_lock lock{mutex};
    // sotc: SOTC_IMG_GPU_OVERLAP=1 also reuploads images inside a range a shader wrote as a
    // buffer, not only an image at its exact base (test for the empty 960x540 A2B10G10R10
    // lighting input behind the black shadows; it did not change the image, 2026-10-12).
    static const bool overlap = [] {
        const char* v = std::getenv("SOTC_IMG_GPU_OVERLAP");
        return v && v[0] == '1';
    }();
    // sotc: a DMA copy or fill moves a whole block (the game's texture streaming pool): textures
    // inside it but not at its start kept their old picture (garbage blocks on the Shrine altar
    // with Maximum textures in PS4 Pro mode, after many loads). SOTC_DMA_OVERLAP=0: base only.
    static const bool dma_overlap = [] {
        const char* v = std::getenv("SOTC_DMA_OVERLAP");
        return !v || v[0] != '0';
    }();
    // sotc: a reused descriptor bind (SOTC_FAST_BIND) skips BindTextures, so it would not refresh
    // an image marked here: the epoch moves after the marks when any image was marked.
    bool marked = false;
    if (any_overlap && dma_overlap) {
        ForEachImageInRegion(address, max_size, [&](ImageId, Image& image) {
            if (image.Overlaps(address, max_size)) {
                image.flags |= ImageFlagBits::GpuDirty;
                marked = true;
            }
        });
        if (marked) {
            SotcStats::mem_epoch.fetch_add(1, std::memory_order_release);
        }
        return;
    }
    ForEachImageInRegion(address, max_size, [&](ImageId image_id, Image& image) {
        // Only consider images that match base address.
        // sotc: a mip tail counts as written when its chain's base address is.
        if (image.info.guest_address != address &&
            image.info.guest_address - image.info.sotc_dropped_bytes != address &&
            !(overlap && image.info.guest_address >= address &&
              image.info.guest_address + image.info.guest_size <= address + max_size)) {
            return;
        }
        // Ensure image is reuploaded when accessed again.
        image.flags |= ImageFlagBits::GpuDirty;
        marked = true;
    });
    if (marked) {
        SotcStats::mem_epoch.fetch_add(1, std::memory_order_release);
    }
}

void TextureCache::UnmapMemory(VAddr cpu_addr, size_t size) {
    std::scoped_lock lk{mutex};

    ImageIds deleted_images;
    ForEachImageInRegion(cpu_addr, size, [&](ImageId id, Image&) { deleted_images.push_back(id); });
    for (const ImageId id : deleted_images) {
        // TODO: Download image data back to host.
        FreeImage(id);
    }
}

ImageId TextureCache::ResolveDepthOverlap(const ImageInfo& requested_info, BindingType binding,
                                          ImageId cache_image_id) {
    auto& cache_image = slot_images[cache_image_id];

    if (!cache_image.info.props.is_depth && !requested_info.props.is_depth) {
        return {};
    }

    const bool stencil_match =
        requested_info.props.has_stencil == cache_image.info.props.has_stencil;
    const bool bpp_match = requested_info.num_bits == cache_image.info.num_bits;

    // If an image in the cache has less slices we need to expand it
    bool recreate = cache_image.info.resources < requested_info.resources;

    switch (binding) {
    case BindingType::Texture:
        // The guest requires a depth sampled texture, but cache can offer only Rxf. Need to
        // recreate the image.
        recreate |= requested_info.props.is_depth && !cache_image.info.props.is_depth;
        break;
    case BindingType::Storage:
        // If the guest is going to use previously created depth as storage, the image needs to be
        // recreated. (TODO: Probably a case with linear rgba8 aliasing is legit)
        recreate |= cache_image.info.props.is_depth;
        break;
    case BindingType::RenderTarget:
        // Render target can have only Rxf format. If the cache contains only Dx[S8] we need to
        // re-create the image.
        ASSERT(!requested_info.props.is_depth);
        recreate |= cache_image.info.props.is_depth;
        break;
    case BindingType::DepthTarget:
        // The guest has requested previously allocated texture to be bound as a depth target.
        // In this case we need to convert Rx float to a Dx[S8] as requested
        recreate |= !cache_image.info.props.is_depth;

        // The guest is trying to bind a depth target and cache has it. Need to be sure that aspects
        // and bpp match
        recreate |= cache_image.info.props.is_depth && !(stencil_match && bpp_match);
        break;
    default:
        break;
    }

    if (recreate) {
        auto new_info = requested_info;
        new_info.resources = std::max(requested_info.resources, cache_image.info.resources);
        new_info.UpdateSize();
        // sotc: the game switches some depth buffers between depth and colour use every frame
        // (~100 conversions/s in the open world): each one created an image and freed the old
        // one (~3% of the GPU thread). The old image is parked as the new one's twin instead,
        // and the next conversion back reuses it when it has exactly the requested layout. The
        // copy stays: the contents move every time. On by default since 2026-10-16 (SOTC_DEPTH_TWIN=0
        // off): at the Shrine a 960x540 D32S8/R32F pair was created and freed every frame (two
        // dedicated allocations); with twins none, 31.8/31.1 -> 33.4/32.8 FPS (interleaved pairs),
        // attract demo 50.3 -> 52.2 FPS, 1% low 30.0 -> 37.8, frames over 50 ms 53 -> 26.
        static const bool twins = [] {
            const char* v = std::getenv("SOTC_DEPTH_TWIN");
            return !v || v[0] != '0';
        }();
        ImageId new_image_id{};
        if (const ImageId twin_id = cache_image.parked_twin) {
            cache_image.parked_twin = {};
            const auto& twin = slot_images[twin_id].info;
            const bool same = twin.guest_address == new_info.guest_address &&
                              twin.guest_size == new_info.guest_size &&
                              twin.pixel_format == new_info.pixel_format &&
                              twin.type == new_info.type && twin.size == new_info.size &&
                              twin.pitch == new_info.pitch &&
                              !(twin.resources < new_info.resources) &&
                              !(new_info.resources < twin.resources) &&
                              twin.num_samples == new_info.num_samples &&
                              twin.num_bits == new_info.num_bits &&
                              twin.tile_mode == new_info.tile_mode &&
                              twin.props.is_depth == new_info.props.is_depth &&
                              twin.props.has_stencil == new_info.props.has_stencil &&
                              twin.props.is_tiled == new_info.props.is_tiled;
            const auto& twin_image = slot_images[twin_id];
            const bool idle = !twin_image.binding.is_bound && !twin_image.binding.is_target &&
                              twin_image.backing &&
                              twin_image.backing->num_samples == new_info.num_samples;
            if (twins && same && idle) {
                // Everything that shaped the Vulkan image matched: take the request's metadata
                // (meta areas, layout details) as a new image would.
                slot_images[twin_id].info = new_info;
                UnparkImage(twin_id);
                new_image_id = twin_id;
            } else {
                ReclaimImage(twin_id);
            }
        }
        if (!new_image_id) {
            new_image_id = slot_images.insert(instance, runtime, slot_image_views, new_info);
            RegisterImage(new_image_id);
        }

        // Inherit image usage
        auto& new_image = slot_images[new_image_id];
        auto& old_image = slot_images[cache_image_id];
        new_image.usage = old_image.usage;
        new_image.flags &= ~ImageFlagBits::Dirty;
        // When creating a depth buffer through overlap resolution don't clear it on first use.
        new_image.info.meta_info.htile_clear_mask = 0;
        runtime.CopyColorAndDepth(&old_image, &new_image);

        if (twins) {
            ParkImage(cache_image_id);
            slot_images[new_image_id].parked_twin = cache_image_id;
        } else {
            FreeImage(cache_image_id);
        }
        return new_image_id;
    }

    // Will be handled by view
    return cache_image_id;
}

std::tuple<ImageId, int, int> TextureCache::ResolveOverlap(const ImageInfo& image_info,
                                                           BindingType binding,
                                                           ImageId cache_image_id,
                                                           ImageId merged_image_id) {
    auto& cache_image = slot_images[cache_image_id];
    const bool safe_to_delete = IsSafeToDelete(cache_image);

    // Equal address
    if (image_info.guest_address == cache_image.info.guest_address) {
        const u32 lhs_block_size = image_info.num_bits * image_info.num_samples;
        const u32 rhs_block_size = cache_image.info.num_bits * cache_image.info.num_samples;
        if (image_info.BlockDim() != cache_image.info.BlockDim() ||
            lhs_block_size != rhs_block_size) {
            // Very likely this kind of overlap is caused by allocation from a pool.
            if (safe_to_delete) {
                StashOrFreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        if (const auto depth_image_id = ResolveDepthOverlap(image_info, binding, cache_image_id)) {
            return {depth_image_id, -1, -1};
        }

        // Compressed view of uncompressed image with same block size.
        if (image_info.props.is_block && !cache_image.info.props.is_block) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        if (image_info.guest_size == cache_image.info.guest_size &&
            (image_info.type == AmdGpu::ImageType::Color3D ||
             cache_image.info.type == AmdGpu::ImageType::Color3D)) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        const bool pow2_padding_only =
            image_info.props.is_pow2 != cache_image.info.props.is_pow2 &&
            image_info.tile_mode == cache_image.info.tile_mode &&
            image_info.size == cache_image.info.size &&
            image_info.pitch == cache_image.info.pitch && image_info.resources.levels == 1 &&
            cache_image.info.resources.levels == 1 && image_info.resources.layers == 1 &&
            cache_image.info.resources.layers == 1;

        // sotc: a CPU-written texture of another size at the same address is another texture in a
        // reused slot of the game's texture pool, not a view of the cached one: viewed through the
        // old image, its texels were read with the old size (colour blocks on the Shrine after a
        // save or a battle loaded, Maximum textures in PS4 Pro mode; reloading did not help, the
        // reload used the same old size). SOTC_REUSE_SIZE_CHECK=0: the old view, as before.
        static const bool size_check = [] {
            const char* v = std::getenv("SOTC_REUSE_SIZE_CHECK");
            return !v || v[0] != '0';
        }();
        // A GPU-written image (the IBL probe cubemaps, 512x512 BC6H x 8) is the same case once the
        // CPU wrote its memory again: a material texture that took that memory after a load was
        // drawn from the cubemap's data, viewed as BC3/BC1 (caught by SOTC_POOL_WATCH, 22 Oct).
        // Without a CPU write it stays a view: the grass atlas is drawn by the GPU and sampled
        // in another size and format. The old image is kept (a stale T# may still bind it).
        const bool cpu_rewrote_gpu_image =
            True(cache_image.flags & ImageFlagBits::GpuModified) &&
            True(cache_image.flags & (ImageFlagBits::CpuDirty | ImageFlagBits::MaybeCpuDirty));
        if (size_check && binding == BindingType::Texture &&
            image_info.props.is_block == cache_image.info.props.is_block &&
            (False(cache_image.flags & ImageFlagBits::GpuModified) || cpu_rewrote_gpu_image) &&
            (image_info.size.width != cache_image.info.size.width ||
             image_info.size.height != cache_image.info.size.height)) {
            SotcStats::reuse_size_frees.fetch_add(1, std::memory_order_relaxed);
            static u32 reuse_logged = 0; // sotc: TEMP diagnostic
            if (reuse_logged++ < 60) {
                std::fprintf(stderr,
                             "SOTC REUSE %#llx: cached %ux%u %s L%u M%u flags %#x -> asked %ux%u %s L%u M%u"
                             "%s\n",
                             (unsigned long long)image_info.guest_address,
                             cache_image.info.size.width, cache_image.info.size.height,
                             vk::to_string(cache_image.info.pixel_format).c_str(),
                             cache_image.info.resources.layers, cache_image.info.resources.levels,
                             u32(cache_image.flags), image_info.size.width, image_info.size.height,
                             vk::to_string(image_info.pixel_format).c_str(),
                             image_info.resources.layers, image_info.resources.levels,
                             cpu_rewrote_gpu_image ? " (gpu image rewritten)" : "");
            }
            if (safe_to_delete && !cpu_rewrote_gpu_image) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        // Size and resources are less than or equal, use image view.
        if (image_info.pixel_format != cache_image.info.pixel_format ||
            image_info.guest_size <= cache_image.info.guest_size || pow2_padding_only) {
            auto result_id = merged_image_id ? merged_image_id : cache_image_id;
            const auto& result_image = slot_images[result_id];
            const bool is_compatible =
                IsVulkanFormatCompatible(result_image.info.pixel_format, image_info.pixel_format);
            return {is_compatible ? result_id : ImageId{}, -1, -1};
        }

        // Size and resources are greater, expand the image.
        if (image_info.type == cache_image.info.type &&
            image_info.resources > cache_image.info.resources) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        // Size is greater but resources are not, because the tiling mode is different.
        // Likely the address is reused for a image with a different tiling mode or alternate tiling.
        if (image_info.tile_mode != cache_image.info.tile_mode ||
            image_info.alt_tile != cache_image.info.alt_tile) {
            if (safe_to_delete) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        // Enhanced debug logging for unreachable case
        // Calculate expected size based on format and dimensions
        u64 expected_size =
            (static_cast<u64>(image_info.size.width) * static_cast<u64>(image_info.size.height) *
             static_cast<u64>(image_info.size.depth) * static_cast<u64>(image_info.num_bits) / 8);
        LOG_ERROR(Render_Vulkan,
                  "Unresolvable image overlap with equal memory address:\n"
                  "=== OLD IMAGE (cached) ===\n"
                  "  Address:        {:#x}\n"
                  "  Size:           {:#x} bytes\n"
                  "  Format:         {}\n"
                  "  Type:           {}\n"
                  "  Width:          {}\n"
                  "  Height:         {}\n"
                  "  Depth:          {}\n"
                  "  Pitch:          {}\n"
                  "  Mip levels:     {}\n"
                  "  Array layers:   {}\n"
                  "  Samples:        {}\n"
                  "  Tile mode:      {:#x}\n"
                  "  Block size:     {} bits\n"
                  "  Is block-comp:  {}\n"
                  "  Guest size:     {:#x}\n"
                  "  Last accessed:  tick {}\n"
                  "  Safe to delete: {}\n"
                  "  isPow2:         {}\n"
                  "  Alt tile:       {}\n"
                  "\n"
                  "=== NEW IMAGE (requested) ===\n"
                  "  Address:        {:#x}\n"
                  "  Size:           {:#x} bytes\n"
                  "  Format:         {}\n"
                  "  Type:           {}\n"
                  "  Width:          {}\n"
                  "  Height:         {}\n"
                  "  Depth:          {}\n"
                  "  Pitch:          {}\n"
                  "  Mip levels:     {}\n"
                  "  Array layers:   {}\n"
                  "  Samples:        {}\n"
                  "  Tile mode:      {:#x}\n"
                  "  Block size:     {} bits\n"
                  "  Is block-comp:  {}\n"
                  "  Guest size:     {:#x}\n"
                  "  isPow2:         {}\n"
                  "  Alt tile:       {}\n"
                  "\n"
                  "=== COMPARISON ===\n"
                  "  Same format:           {}\n"
                  "  Same type:             {}\n"
                  "  Same tile mode:        {}\n"
                  "  Same block size:       {}\n"
                  "  Same BlockDim:         {}\n"
                  "  Same pitch:            {}\n"
                  "  Same pow2:             {}\n"
                  "  Same alt tile:         {}\n"
                  "  Old resources <= new:  {} (old: {}, new: {})\n"
                  "  Old size <= new size:  {}\n"
                  "  Expected size (calc):  {} bytes\n"
                  "  Size ratio (new/expected): {:.2f}x\n"
                  "  Size ratio (new/old):  {:.2f}x\n"
                  "  Old vs expected diff:  {} bytes ({:+.2f}%)\n"
                  "  New vs expected diff:  {} bytes ({:+.2f}%)\n"
                  "  Merged image ID:       {}\n"
                  "  Binding type:          {}\n"
                  "  Current tick:          {}\n"
                  "  Age (ticks since last access): {}",

                  // Old image details
                  cache_image.info.guest_address, cache_image.info.guest_size,
                  vk::to_string(cache_image.info.pixel_format),
                  static_cast<int>(cache_image.info.type), cache_image.info.size.width,
                  cache_image.info.size.height, cache_image.info.size.depth, cache_image.info.pitch,
                  cache_image.info.resources.levels, cache_image.info.resources.layers,
                  cache_image.info.num_samples, static_cast<u32>(cache_image.info.tile_mode),
                  cache_image.info.num_bits, +cache_image.info.props.is_block,
                  cache_image.info.guest_size, cache_image.tick_accessed_last, safe_to_delete,
                  bool(cache_image.info.props.is_pow2), cache_image.info.alt_tile,

                  // New image details
                  image_info.guest_address, image_info.guest_size,
                  vk::to_string(image_info.pixel_format), static_cast<int>(image_info.type),
                  image_info.size.width, image_info.size.height, image_info.size.depth,
                  image_info.pitch, image_info.resources.levels, image_info.resources.layers,
                  image_info.num_samples, static_cast<u32>(image_info.tile_mode),
                  image_info.num_bits, image_info.props.is_block, image_info.guest_size,
                  bool(image_info.props.is_pow2), image_info.alt_tile,

                  // Comparison
                  (image_info.pixel_format == cache_image.info.pixel_format),
                  (image_info.type == cache_image.info.type),
                  (image_info.tile_mode == cache_image.info.tile_mode),
                  (image_info.num_bits == cache_image.info.num_bits),
                  (image_info.BlockDim() == cache_image.info.BlockDim()),
                  (image_info.pitch == cache_image.info.pitch),
                  (image_info.props.is_pow2 == cache_image.info.props.is_pow2),
                  (image_info.alt_tile == cache_image.info.alt_tile),
                  (cache_image.info.resources <= image_info.resources),
                  cache_image.info.resources.levels, image_info.resources.levels,
                  (cache_image.info.guest_size <= image_info.guest_size), expected_size,

                  // Size ratios
                  static_cast<double>(image_info.guest_size) / expected_size,
                  static_cast<double>(image_info.guest_size) / cache_image.info.guest_size,

                  // Difference between actual and expected sizes with percentages
                  static_cast<s64>(cache_image.info.guest_size) - static_cast<s64>(expected_size),
                  (static_cast<double>(cache_image.info.guest_size) / expected_size - 1.0) * 100.0,

                  static_cast<s64>(image_info.guest_size) - static_cast<s64>(expected_size),
                  (static_cast<double>(image_info.guest_size) / expected_size - 1.0) * 100.0,

                  merged_image_id.index, static_cast<int>(binding), scheduler.CurrentTick(),
                  scheduler.CurrentTick() - cache_image.tick_accessed_last);

        UNREACHABLE_MSG("Encountered unresolvable image overlap with equal memory address.");
    }

    // Right overlap, the image requested is a possible subresource of the image from cache.
    if (image_info.guest_address > cache_image.info.guest_address) {
        if (auto mip = image_info.MipOf(cache_image.info); mip >= 0) {
            if (auto slice = image_info.SliceOf(cache_image.info, mip); slice >= 0) {
                return {cache_image_id, mip, slice};
            }
        }

        // sotc: a GPU-written mip chain whose small mips run into the next image is not a chance
        // overlap: the game sizes its allocations for fewer mips than some of its T#s describe
        // (the light/ambient pass 0x79704cba writes a ping-pong pair of 8192x128 B10G11R11 images
        // 0x550000 apart, 4 mips' worth, through T#s of 4 to 7 mips, 0x557000). Freeing the lower
        // image whenever the upper one was bound recreated it and lost its contents every second
        // frame, in the boots where IsSafeToDelete (scheduler ticks, so timing) allowed it. Keep
        // it when the overlap starts past its mip 0.
        // SOTC_TAIL_OVERLAP_KEEP=0: free it, as before.
        static const bool tail_keep = [] {
            const char* v = std::getenv("SOTC_TAIL_OVERLAP_KEEP");
            return !v || v[0] != '0';
        }();
        const bool tail_overlap =
            tail_keep && cache_image.info.resources.levels > 1 &&
            True(cache_image.flags & ImageFlagBits::GpuModified) &&
            image_info.guest_address >=
                cache_image.info.guest_address + cache_image.info.mips_layout[1].offset;

        // Image isn't a subresource but a chance overlap.
        if (safe_to_delete && !tail_overlap) {
            StashOrFreeImage(cache_image_id);
        }

        return {{}, -1, -1};
    } else {
        // Left overlap, the image from cache is a possible subresource of the image requested
        if (auto mip = cache_image.info.MipOf(image_info); mip >= 0) {
            if (auto slice = cache_image.info.SliceOf(image_info, mip); slice >= 0) {
                // We have a larger image created and a separate one, representing a subres of it
                // bound as render target. In this case we need to rebind render target.
                if (cache_image.binding.is_target) {
                    cache_image.binding.needs_rebind = 1u;
                    if (merged_image_id) {
                        GetImage(merged_image_id).binding.is_target = 1u;
                    }

                    FreeImage(cache_image_id);
                    return {merged_image_id, -1, -1};
                }

                // We need to have a larger, already allocated image to copy this one into
                if (merged_image_id) {
                    auto& merged_image = slot_images[merged_image_id];
                    runtime.CopyMip(&cache_image, &merged_image, mip, slice);
                    FreeImage(cache_image_id);
                }
            }
        }
    }

    return {merged_image_id, -1, -1};
}

ImageId TextureCache::ExpandImage(const ImageInfo& info, ImageId image_id) {
    auto new_image_id = TakeStashedImage(info);
    if (!new_image_id) {
        new_image_id = slot_images.insert(instance, runtime, slot_image_views, info);
        RegisterImage(new_image_id);
    }

    auto& src_image = slot_images[image_id];
    auto& new_image = slot_images[new_image_id];

    // sotc: from upstream shadPS4 #5444. The old contents are carried over only when they hold
    // GPU-written data guest memory lacks. A CPU-dirty source is stale (a streamed texture
    // rewritten in a reused pool slot): copying it overwrote the fresh upload with the old texture
    // (garbage patches on stone and grass with Maximum textures in PS4 Pro mode, where the game's
    // texture pool is always full and its slots are reused all the time).
    // SOTC_EXPAND_COPY_STALE=1: always copy, as before (A/B tests).
    static const bool copy_stale = std::getenv("SOTC_EXPAND_COPY_STALE") != nullptr;
    const bool src_has_gpu_data = copy_stale || src_image.SafeToDownload();
    RefreshImage(new_image);
    if (src_has_gpu_data) {
        runtime.CopyImage(&src_image, &new_image);
    }

    if (src_image.binding.is_bound || src_image.binding.is_target) {
        src_image.binding.needs_rebind = 1u;
    }

    StashOrFreeImage(image_id);
    TrackImage(new_image_id);
    return new_image_id;
}

// sotc: FindImage's perfect-match test (DecideRebase uses it for mip tails too).
static bool IsPerfectMatch(const ImageInfo& cached, const ImageInfo& info, bool exact_fmt) {
    return cached.guest_address == info.guest_address && cached.guest_size == info.guest_size &&
           cached.size == info.size &&
           IsVulkanFormatCompatible(cached.pixel_format, info.pixel_format) &&
           (cached.type == info.type || info.size == Extent3D{1, 1, 1}) &&
           (!exact_fmt || info.pixel_format == cached.pixel_format);
}

// sotc: the view of a mip-tail candidate, derived from its T# on every lookup (the second-pass
// re-find must not shift it twice). In a tail the T#'s base mip is level 0 and min_lod moves
// down with it; found as mip `view_mip` of a larger image, levels shift by what is left.
static void SetMipTailView(TextureCache::ImageDesc& desc, int view_mip) {
    const u32 b = desc.rebase_mip;
    const u32 base = view_mip > 0 ? u32(view_mip) : desc.rebased_now ? 0u : b;
    const u32 shift = desc.rebased_now && b > base ? b - base : 0u;
    desc.view_info.range.base.level = base;
    desc.view_info.min_lod =
        desc.orig_min_lod > 256 * shift ? desc.orig_min_lod - 256 * shift : 0u;
}

void TextureCache::ImageDesc::InitMipTail(const AmdGpu::Image& image,
                                          const Shader::ImageResource& resource) {
    // sotc: read-only colour T#s with base_level above 0; mode 1 only those with LOD streaming
    // counters. With SOTC_MIP_TAIL=0 the mode 2 candidates are marked for the census only.
    const u32 mode = MipTailMode();
    const auto image_type = image.GetType();
    if (type != BindingType::Texture || resource.is_depth ||
        resource.mip_fallback_mode != Shader::MipStorageFallbackMode::None ||
        image_type == AmdGpu::ImageType::Color3D || image_type == AmdGpu::ImageType::Color2DMsaa ||
        image_type == AmdGpu::ImageType::Color2DMsaaArray || image.base_level == 0 ||
        image.base_level > image.last_level || (mode == 1 && !image.lod_hw_cnt_en)) {
        return;
    }
    rebase_mip = static_cast<u8>(image.base_level);
    orig_min_lod = static_cast<u16>(image.min_lod);
    if (mode != 0) {
        other_info = ImageInfo::CachedRebase(image, resource);
    }
}

ImageId TextureCache::FindImage(ImageDesc& desc, bool exact_fmt) {
    const auto& info = desc.info;
    ASSERT(info.guest_address != 0);

    std::unique_lock lock{mutex, std::defer_lock};
    LockCounted(lock);
    // sotc: SOTC_MIP_TAIL: `info` may become the T#'s mip tail.
    const bool tail_candidate = desc.rebase_mip != 0 && MipTailMode() != 0;
    if (tail_candidate) {
        DecideRebase(desc, exact_fmt);
    }
    // sotc: writers free the mip tails they overlap (below); with mip tails on, a writer only
    // takes a perfect match memoized by a writer lookup, i.e. after that freeing.
    const bool writer = desc.type != BindingType::Texture;
    const bool memo_writer = writer && MipTailMode() != 0;
    // sotc: thousands of lookups per frame find the same images; a perfect match stays one
    // until an image is registered or unregistered (SOTC_FIND_MEMO=0: always search).
    if (const ImageId memo_id = MemoLookup(info, exact_fmt, memo_writer)) {
        Image& image = slot_images[memo_id];
        image.tick_accessed_last = scheduler.CurrentTick();
        TouchImage(image);
        if (PoolWatchEnabled()) {
            PoolWatchLookup(memo_id, image, desc.view_info);
        }
        if (tail_candidate) {
            SetMipTailView(desc, -1);
        }
        return memo_id;
    }
    // sotc: SOTC_IMG_WATCH=<address>: every lookup (texture, storage, render target) that
    // overlaps it, first 200 (diagnostic for the empty AO input behind the black shadows).
    static const VAddr img_watch = [] {
        const char* v = std::getenv("SOTC_IMG_WATCH");
        return v ? static_cast<VAddr>(std::strtoull(v, nullptr, 0)) : VAddr{0};
    }();
    if (img_watch && info.guest_address <= img_watch &&
        img_watch < info.guest_address + info.guest_size) {
        static int shown = 0;
        if (shown++ < 200) {
            std::fprintf(stderr, "SOTC img-watch type %u %#llx+%#x %ux%u fmt %d tile %d\n",
                         static_cast<u32>(desc.type),
                         static_cast<unsigned long long>(info.guest_address), info.guest_size,
                         info.size.width, info.size.height, static_cast<int>(info.pixel_format),
                         static_cast<int>(info.tile_mode));
        }
    }
    ImageIds image_ids;
    ImageIds tails; // sotc: mip tails under a writer: freed (never written, so nothing is lost)
    ForEachImageInRegion(info.guest_address, info.guest_size, [&](ImageId image_id, Image& image) {
        if (writer && image.info.sotc_first_mip &&
            False(image.flags & ImageFlagBits::GpuModified)) {
            tails.push_back(image_id);
        } else {
            image_ids.push_back(image_id);
        }
    });
    for (const ImageId tail_id : tails) {
        FreeRebased(tail_id, SotcStats::rebase_writer_freed);
    }

    ImageId image_id{};

    // Check for a perfect match first
    for (const auto& cache_id : image_ids) {
        if (IsPerfectMatch(slot_images[cache_id].info, info, exact_fmt)) {
            image_id = cache_id;
        }
    }
    if (image_id && !(slot_images[image_id].info.resources < info.resources)) {
        MemoSlot(info, exact_fmt, memo_writer) = FindMemo{
            info.guest_address, info.guest_size, info.size, info.pixel_format, info.type, exact_fmt,
            memo_writer,        MemoGeneration(info.guest_address),
            image_id,           gpu_modified_epoch.load(std::memory_order_relaxed),
            slot_images[image_id].image_uid};
    }

    // Try to resolve overlaps (if any)
    int view_mip{-1};
    int view_slice{-1};
    if (!image_id) {
        for (const auto& cache_id : image_ids) {
            view_mip = -1;
            view_slice = -1;

            const auto& merged_info = image_id ? slot_images[image_id].info : info;
            auto [overlap_image_id, overlap_view_mip, overlap_view_slice] =
                ResolveOverlap(merged_info, desc.type, cache_id, image_id);
            if (overlap_image_id) {
                image_id = overlap_image_id;
                view_mip = overlap_view_mip;
                view_slice = overlap_view_slice;
            }
        }
    }

    if (image_id) {
        Image& image_resolved = slot_images[image_id];
        if (exact_fmt && info.pixel_format != image_resolved.info.pixel_format) {
            // Cannot reuse this image as we need the exact requested format.
            image_id = {};
        } else if (image_resolved.info.resources < info.resources) {
            // The image was clearly picked up wrong.
            FreeImage(image_id);
            image_id = {};
            LOG_WARNING(Render_Vulkan, "Image overlap resolve failed");
        }
    }
    // Create and register a new image
    if (!image_id) {
        const SotcStats::ScopedTimer stall_timer{SotcStats::image_ns};
        if (!desc.rebase_mip) {
            image_id = TakeStashedImage(info);
        }
        if (!image_id) {
            SotcStats::images_new.fetch_add(1, std::memory_order_relaxed);
            image_id = slot_images.insert(instance, runtime, slot_image_views, info);
            RegisterImage(image_id);
        }
        if (desc.rebase_mip) {
            MipTailCreated(image_id, desc);
        }
    }

    Image& image = slot_images[image_id];
    image.tick_accessed_last = scheduler.CurrentTick();
    TouchImage(image);
    if (PoolWatchEnabled()) {
        PoolWatchLookup(image_id, image, desc.view_info);
    }

    // If the image requested is a subresource of the image from cache record its location.
    if (tail_candidate) {
        SetMipTailView(desc, view_mip);
    } else if (view_mip > 0) {
        desc.view_info.range.base.level = view_mip;
    }
    if (view_slice > 0) {
        desc.view_info.range.base.layer = view_slice;
    }

    return image_id;
}

ImageId TextureCache::FindImageFromRange(VAddr address, size_t size, bool ensure_valid) {
    ImageIds image_ids;
    ForEachImageInRegion(address, size, [&](ImageId image_id, Image& image) {
        // sotc: mip tails are never written (the copy and clear fast paths write what this finds).
        if (image.info.guest_address != address || image.info.sotc_first_mip) {
            return;
        }
        if (ensure_valid && !image.SafeToDownload()) {
            return;
        }
        image_ids.push_back(image_id);
    });
    if (image_ids.size() == 1) {
        // Sometimes image size might not exactly match with requested buffer size
        // If we only found 1 candidate image use it without too many questions.
        return image_ids.back();
    }
    if (!image_ids.empty()) {
        for (s32 i = 0; i < image_ids.size(); ++i) {
            Image& image = slot_images[image_ids[i]];
            if (image.info.guest_size == size) {
                return image_ids[i];
            }
        }
        LOG_WARNING(Render_Vulkan,
                    "Failed to find exact image match for copy addr={:#x}, size={:#x}", address,
                    size);
    }
    return {};
}

void TextureCache::NoteFound(Image& image) {
    image.tick_accessed_last = scheduler.CurrentTick();
    TouchImage(image);
}

ImageView& TextureCache::FindTexture(ImageId image_id, const ImageDesc& desc) {
    return FindTexture(image_id, desc.type, desc.view_info);
}

ImageView& TextureCache::FindTexture(ImageId image_id, BindingType type,
                                     const ImageViewInfo& view_info) {
    Image& image = slot_images[image_id];
    if (type == BindingType::Storage) {
        MarkWritten(image);
        if (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8) &&
            image.info.guest_address != 0) {
            std::unique_lock lk{download_images_mutex};
            download_images.emplace(image_id);
        }
    }
    UpdateImage(image_id);
    const SotcStats::SplitTimer make_view_split{SotcStats::SplitTexMakeView};
    return image.FindView(view_info);
}

ImageView& TextureCache::FindRenderTarget(ImageId image_id, const ImageDesc& desc,
                                          bool update) {
    Image& image = slot_images[image_id];
    MarkWritten(image);
    if (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8)) {
        std::unique_lock lk{download_images_mutex};
        download_images.emplace(image_id);
    }
    image.usage.render_target = 1u;
    if (update) {
        UpdateImage(image_id);
    } else if (True(image.flags & ImageFlagBits::Dirty) ||
               (True(image.flags & ImageFlagBits::Registered) &&
                (image.track_addr != image.info.guest_address ||
                 image.track_addr_end != image.info.guest_address + image.info.guest_size))) {
        // sotc: update=false: the caller (BeginRendering) ran UpdateImage just before, so a
        // second one only matters when the image is still Dirty (RefreshImage's MaybeCpuDirty
        // hash match clears only MaybeCpuDirty, a GpuDirty upload must still happen, and a CPU
        // fault may have dirtied it meanwhile) or lost page tracking (TrackImage would re-track).
        // Otherwise TrackImage, TouchImage (same gc_tick, already most recent) and RefreshImage
        // would all be no-ops.
        UpdateImage(image_id);
    }

    // Register meta data for this color buffer
    if (desc.info.meta_info.cmask_addr) {
        if (surface_metas
                .emplace(desc.info.meta_info.cmask_addr, MetaDataInfo{.type = MetaType::CMask})
                .second) {
            meta_epoch.fetch_add(1, std::memory_order_relaxed); // sotc: DepthFastPath
        }
        image.info.meta_info.cmask_addr = desc.info.meta_info.cmask_addr;
    }

    if (desc.info.meta_info.fmask_addr) {
        if (surface_metas
                .emplace(desc.info.meta_info.fmask_addr, MetaDataInfo{.type = MetaType::FMask})
                .second) {
            meta_epoch.fetch_add(1, std::memory_order_relaxed); // sotc: DepthFastPath
        }
        image.info.meta_info.fmask_addr = desc.info.meta_info.fmask_addr;
    }

    return image.FindView(desc.view_info, false);
}

ImageView& TextureCache::FindDepthTarget(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    MarkWritten(image);
    image.usage.depth_target = 1u;
    UpdateImage(image_id);

    // Register meta data for this depth buffer
    if (desc.info.meta_info.htile_addr) {
        if (surface_metas
                .emplace(desc.info.meta_info.htile_addr,
                         MetaDataInfo{.type = MetaType::HTile,
                                      .clear_mask = image.info.meta_info.htile_clear_mask})
                .second) {
            meta_epoch.fetch_add(1, std::memory_order_relaxed); // sotc: DepthFastPath
        }
        image.info.meta_info.htile_addr = desc.info.meta_info.htile_addr;
    }

    // If there is a stencil attachment, link depth and stencil.
    last_depth_stencil_id = {}; // sotc: DepthFastPath replays the touch below
    if (desc.info.stencil_addr != 0) {
        // sotc: the lookup and RegisterImage need `mutex` like FindImage (only depth when the
        // caller's batch hold already has it; SOTC_TC_BATCH=0 has none).
        std::unique_lock lk{mutex, std::defer_lock};
        LockCounted(lk);
        ImageId stencil_id{};
        ForEachImageInRegion(desc.info.stencil_addr, desc.info.stencil_size,
                             [&](ImageId image_id, Image& image) {
                                 if (image.info.guest_address == desc.info.stencil_addr &&
                                     !image.info.sotc_first_mip) {
                                     stencil_id = image_id;
                                 }
                             });
        if (!stencil_id) {
            ImageInfo info{};
            info.guest_address = desc.info.stencil_addr;
            info.guest_size = desc.info.stencil_size;
            info.size = desc.info.size;
            stencil_id = slot_images.insert(instance, runtime, slot_image_views, info);
            RegisterImage(stencil_id);
        }
        Image& stencil_image = slot_images[stencil_id];
        TouchImage(stencil_image);
        stencil_image.AssociateDepth(image_id, image.image_uid);
        last_depth_stencil_id = stencil_id;
    }

    return image.FindView(desc.view_info, false);
}

namespace {
// sotc: T51. At the end of the game the texture streaming gives the page pool back pages under
// textures it goes on drawing for 6-323 ticks (all their mips in ~1 in 5); once another texture
// takes the pages, the CPU-dirty refresh uploads that one's bytes into the image still drawn:
// stretched textures, flicker, and the game's memory spoilt soon after. SOTC_POOL_FREEZE=1 holds
// such a refresh back for SOTC_POOL_FREEZE_TICKS (default 400); the image is refreshed after.
const bool kPoolFreeze = [] {
    const char* v = std::getenv("SOTC_POOL_FREEZE");
    return v && v[0] == '1';
}();
const u64 kPoolFreezeTicks = [] {
    const char* v = std::getenv("SOTC_POOL_FREEZE_TICKS");
    return v ? std::strtoull(v, nullptr, 10) : u64{400};
}();
std::atomic<u64> g_freeze_marked{0}, g_freeze_held{0};
// sotc: a load (save, area, Time Attack arena) brings new textures at the addresses the old ones
// had, and the game writes them at once: a freeze kept the old contents there (mosaic in the
// Time Attack, 9 Nov). A load lifts every freeze and none starts for 90 s after it; the ending
// (T51) has no load in between. The tick of the last load and its time.
std::atomic<u64> g_freeze_load_tick{0};
std::atomic<std::chrono::steady_clock::rep> g_freeze_load_time{0};
} // namespace

void TextureCache::RefreshImage(Image& image) {
    if (False(image.flags & ImageFlagBits::Dirty) || image.info.num_samples > 1) {
        return;
    }
    if (image.sotc_freeze_until && False(image.flags & ImageFlagBits::GpuDirty)) {
        if (scheduler.CurrentTick() < image.sotc_freeze_until &&
            image.sotc_freeze_until - kPoolFreezeTicks >=
                g_freeze_load_tick.load(std::memory_order_relaxed)) {
            g_freeze_held.fetch_add(1, std::memory_order_relaxed);
            return; // stays dirty: refreshed once the freeze ends
        }
        image.sotc_freeze_until = 0;
    }
    const SotcStats::FrameTimer frame_timer{SotcStats::FrameUpload};
    const SotcStats::SplitTimer refresh_split{SotcStats::SplitTexRefresh};
    SotcStats::image_refreshes.fetch_add(1, std::memory_order_relaxed);
    ++SotcStats::thread_data_events;
    // sotc: RefreshImage always runs under `mutex` (UpdateImage, FindImage -> ExpandImage) and can
    // reach EnsureResident through ObtainBufferForImage; see TryEmergencyCollect.
    ++refresh_depth;
    SCOPE_EXIT {
        --refresh_depth;
    };

    RENDERER_TRACE;
    TRACE_HINT(fmt::format("{:x}:{:x}", image.info.guest_address, image.info.guest_size));

    const bool maybe_cpu_dirty = True(image.flags & ImageFlagBits::MaybeCpuDirty) &&
                                 False(image.flags & ImageFlagBits::CpuDirty);
    // sotc: SOTC_MAYBE_DIRTY_HASH=0 re-uploads every "maybe dirty" image instead of trusting a
    // hash of its first 8x8 texels (a CPU write past them would leave stale texels: hunting the
    // rainbow garbage on the Shrine's stones after many loads, 22 Oct).
    static const bool trust_hash = [] {
        const char* v = std::getenv("SOTC_MAYBE_DIRTY_HASH");
        return !v || v[0] != '0';
    }();
    if (maybe_cpu_dirty && !trust_hash) {
        SotcStats::rebase_maybe_dirty.fetch_add(1, std::memory_order_relaxed);
    } else if (maybe_cpu_dirty && image.info.sotc_first_mip) {
        // sotc: mip tails are small enough to land here often, and the hash below only sees the
        // first texels of the first mip: a CPU write to another mip would be missed. Re-upload.
        SotcStats::rebase_maybe_dirty.fetch_add(1, std::memory_order_relaxed);
    } else if (maybe_cpu_dirty && image.info.guest_size > 64_KB) {
        // sotc: defensive. A MaybeCpuDirty image begins and ends inside one page, so this should
        // not happen; if it does, re-upload instead of hashing an unexpectedly large range.
        SotcStats::rebase_maybe_dirty.fetch_add(1, std::memory_order_relaxed);
    } else if (maybe_cpu_dirty) {
        // sotc: hash the whole image, not just its first 8x8 texels. An image inside one page is
        // untracked after the first fault, so a CPU write past the first texels would otherwise
        // never be seen (colored patches on meshes; HiddenUserHere, upstream PR #339).
        const auto addr = std::bit_cast<u8*>(image.info.guest_address);
        const size_t size = image.info.guest_size;
        const u64 hash = [&] {
            const SotcStats::FrameTimer hash_timer{SotcStats::FrameHash};
            const SotcStats::SplitTimer hash_split{SotcStats::SplitTexHash};
            return XXH3_64bits(addr, size);
        }();
        if (image.hash == hash) {
            image.flags &= ~ImageFlagBits::MaybeCpuDirty;
            return;
        }
        image.hash = hash;
    }

    const u32 num_layers = image.info.resources.layers;
    const u32 num_mips = image.info.resources.levels;
    const bool is_gpu_modified = True(image.flags & ImageFlagBits::GpuModified);
    const bool is_gpu_dirty = True(image.flags & ImageFlagBits::GpuDirty);

    boost::container::small_vector<vk::BufferImageCopy, 14> image_copies;
    for (u32 m = 0; m < num_mips; m++) {
        const u32 width = std::max(image.info.size.width >> m, 1u);
        const u32 height = std::max(image.info.size.height >> m, 1u);
        const u32 depth =
            image.info.props.is_volume ? std::max(image.info.size.depth >> m, 1u) : 1u;
        const auto [mip_size, mip_pitch, mip_height, mip_offset] = image.info.mips_layout[m];

        // Protect GPU modified resources from accidental CPU reuploads.
        if (is_gpu_modified && !is_gpu_dirty) {
            const u8* addr = std::bit_cast<u8*>(image.info.guest_address);
            const u64 hash = [&] {
                const SotcStats::FrameTimer hash_timer{SotcStats::FrameHash};
                const SotcStats::SplitTimer hash_split{SotcStats::SplitTexHash};
                return XXH3_64bits(addr + mip_offset, mip_size);
            }();
            if (image.mip_hashes[m] == hash) {
                continue;
            }
            image.mip_hashes[m] = hash;
        }

        const u32 extent_width = mip_pitch ? std::min(mip_pitch, width) : width;
        const u32 extent_height = mip_height ? std::min(mip_height, height) : height;
        image_copies.push_back({
            .bufferOffset = mip_offset,
            .bufferRowLength = mip_pitch,
            .bufferImageHeight = mip_height,
            .imageSubresource{
                .aspectMask = image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
                .mipLevel = m,
                .baseArrayLayer = 0,
                .layerCount = num_layers,
            },
            .imageOffset = {0, 0, 0},
            .imageExtent = {extent_width, extent_height, depth},
        });
    }

    if (image_copies.empty()) {
        image.flags &= ~ImageFlagBits::Dirty;
        return;
    }

    // sotc: a depth buffer whose format the driver does not have lives in a wider one (Z16 with
    // stencil in D24S8 on NVIDIA, Instance::GetSupportedFormat). Its guest bytes are laid out
    // for the guest format: the copy read 4 bytes per texel where the guest has 2, as depth
    // values that mean nothing, and ran past the end of the staging buffer (colossus 8,
    // VUID-vkCmdCopyBufferToImage-pRegions-00171). Not uploaded: the image keeps what the GPU
    // drew into it.
    if (image.info.props.is_depth &&
        instance.GetSupportedFormat(image.info.pixel_format, image.format_features) !=
            image.info.pixel_format) {
        static bool logged = false;
        if (!std::exchange(logged, true)) {
            std::fprintf(stderr, "SOTC: guest bytes of a %s depth buffer (%ux%u) not uploaded, the "
                                 "driver keeps it in another format%c",
                         vk::to_string(image.info.pixel_format).c_str(), image.info.size.width,
                         image.info.size.height, 10);
        }
        image.flags &= ~ImageFlagBits::Dirty;
        return;
    }

    // sotc: SOTC_UPLOAD_BUDGET_MB (default 0 = off, see below). Entering a new area, the game binds about
    // 100 MB of new textures in one frame and that frame took 80-130 ms to upload them. Past the
    // budget, the first upload of a big colour texture waits for a later frame (the first upload
    // of each frame always goes through); meanwhile the image holds zeros, put in on the GPU once,
    // so it shows black, never stale memory, and it stays Dirty for the next use.
    // sotc: an image is deferred for at most kMaxDeferFlips flips from its first deferral, then
    // uploaded whatever the budget: when other uploads used the budget ahead of it in every frame,
    // it stayed black for good (the Bluepoint logo and the autosave notice never showed, 29 Oct).
    // sotc: off by default since 6 Nov. A/B of 32 / 0 / 64 on three boss jumps and the ride: no fewer
    // slow frames with it, on area loads either, while a texture drawn only once into something
    // kept (AjncSystem #380: black textures, gone with 0) stays black for good.
    constexpr u64 kMaxDeferFlips = 2;
    static const u64 upload_budget = [] {
        const char* v = std::getenv("SOTC_UPLOAD_BUDGET_MB");
        return (v ? std::strtoull(v, nullptr, 10) : 0ull) << 20;
    }();
    static u64 budget_flip = ~0ull, budget_used = 0;
    if (upload_budget) {
        const u64 flip = SotcStats::flip_count.load(std::memory_order_relaxed);
        if (flip != budget_flip) {
            budget_flip = flip;
            budget_used = 0;
        }
    }
    // sotc: SOTC_UPLOAD_EXPIRED_MB (default 128, 0 = no cap): images past kMaxDeferFlips went up
    // all in the same frame: at the forest entrance (5 Nov) the deferred textures of one frame
    // expired together and the next-but-one frame copied 1.1 GB (200 ms). Expired images now go
    // up, in the order the draws ask for them, until the frame has uploaded this much; one that
    // has waited kMaxDeferHard flips goes up whatever the cap.
    constexpr u64 kMaxDeferHard = 8;
    static const u64 expired_cap = [] {
        const char* v = std::getenv("SOTC_UPLOAD_EXPIRED_MB");
        return (v ? std::strtoull(v, nullptr, 10) : 128ull) << 20;
    }();
    const bool waiting = image.sotc_deferred_flip != ~0ull;
    const u64 waited = waiting ? budget_flip - image.sotc_deferred_flip : 0;
    const bool expired_held = waiting && waited >= kMaxDeferFlips && waited < kMaxDeferHard &&
                              expired_cap && budget_used + image.info.guest_size > expired_cap;
    if (upload_budget && !image.sotc_has_data && !is_gpu_modified && budget_used &&
        image.info.guest_size >= 256_KB && budget_used + image.info.guest_size > upload_budget &&
        image.aspect_mask == vk::ImageAspectFlagBits::eColor &&
        (!waiting || waited < kMaxDeferFlips || expired_held)) {
        constexpr u64 ZeroBytes = 64_MB;
        bool fits = true;
        auto zero_copies = image_copies;
        for (auto& copy : zero_copies) {
            copy.bufferOffset = 0;
            copy.bufferRowLength = 0;
            copy.bufferImageHeight = 0;
            const auto block = vk::blockExtent(image.info.pixel_format);
            const u64 rows = Common::DivCeil(copy.imageExtent.height, block[1]);
            const u64 row_bytes =
                Common::DivCeil(copy.imageExtent.width, block[0]) * vk::blockSize(image.info.pixel_format);
            fits &= rows * row_bytes * copy.imageExtent.depth * copy.imageSubresource.layerCount <=
                    ZeroBytes;
        }
        if (fits) {
            if (!image.sotc_zero_filled) {
                static std::unique_ptr<Buffer> zeros;
                if (!zeros) {
                    zeros = std::make_unique<Buffer>(instance, 0, ZeroBytes, MemoryType::DeviceLocal,
                                                     "SOTC zero texels");
                    runtime.FillBuffer(zeros.get(), 0, ZeroBytes, 0);
                }
                {
                    const SotcStats::SplitTimer record_split{SotcStats::SplitTexRecord};
                    runtime.UploadImage(&image, zeros.get(), zero_copies);
                }
                image.flags |= ImageFlagBits::Dirty;
                image.sotc_zero_filled = true;
                SotcStats::upload_zero_filled.fetch_add(1, std::memory_order_relaxed);
            }
            if (image.sotc_deferred_flip == ~0ull) {
                image.sotc_deferred_flip = budget_flip; // sotc: see kMaxDeferFlips
            }
            SotcStats::upload_deferred.fetch_add(1, std::memory_order_relaxed);
            SotcStats::upload_deferred_bytes.fetch_add(image.info.guest_size,
                                                       std::memory_order_relaxed);
            return;
        }
    }
    image.sotc_has_data = true;
    budget_used += image.info.guest_size;

    scheduler.EndRendering();

    // sotc: SOTC_POOL_WATCH: a material texture's content never changes once streamed in. An
    // upload whose guest bytes differ from the first one means its memory now holds something
    // else: logged once per image (the colour garbage after loads).
    if (PoolWatchEnabled() && image.info.props.is_block &&
        False(image.flags & ImageFlagBits::GpuModified)) {
        const u64 bytes = std::min<u64>(image.info.guest_size, 64_KB);
        std::vector<u8> head(bytes);
        if (Core::Memory::Instance()->TryReadBacking(image.info.guest_address, head.data(), bytes)) {
            const u64 h = XXH3_64bits(head.data(), bytes);
            if (image.sotc_uploads++ == 0) {
                image.sotc_first_hash = h;
            } else if (h != image.sotc_first_hash) {
                static u32 changed_logged = 0;
                if (changed_logged++ < 300) {
                    std::fprintf(stderr,
                                 "SOTC POOLWATCH CHANGED image %#llx+%#llx %ux%u %s mips %u "
                                 "(first %u): upload %u has other content (dirty %#x)\n",
                                 static_cast<unsigned long long>(image.info.guest_address),
                                 static_cast<unsigned long long>(image.info.guest_size),
                                 image.info.size.width, image.info.size.height,
                                 vk::to_string(image.info.pixel_format).c_str(),
                                 image.info.resources.levels, image.info.sotc_first_mip,
                                 image.sotc_uploads, u32(image.flags));
                    // sotc: SOTC_WRITE_TRACE=1: the CPU writes that reached it (src/probe.c)
                    if (runtime_write_fault_dump) {
                        runtime_write_fault_dump(image.info.guest_address, bytes);
                    }
                }
                image.sotc_first_hash = h; // report each change once
            }
        }
    }
    const bool from_guest = std::exchange(image.sotc_upload_from_guest, false);
    if (from_guest &&
        buffer_cache.IsRegionGpuModified(image.info.guest_address, image.info.guest_size)) {
        SotcStats::f9_gpu_copies.fetch_add(1, std::memory_order_relaxed);
    }
    const auto [in_buffer, in_offset] =
        from_guest
            ? buffer_cache.ObtainGuestCopyForImage(image.info.guest_address, image.info.guest_size)
            : buffer_cache.ObtainBufferForImage(image.info.guest_address, image.info.guest_size);
    const auto [buffer, offset] = [&] {
        const SotcStats::SplitTimer detile_split{SotcStats::SplitTexDetile};
        return tile_manager.DetileImage(in_buffer, in_offset, image.info);
    }();
    for (auto& copy : image_copies) {
        copy.bufferOffset += offset;
    }

    {
        const SotcStats::SplitTimer record_split{SotcStats::SplitTexRecord};
        // sotc: SOTC_UPLOAD_PREPASS: the bytes are on the host only if they came straight from
        // ObtainBufferForImage (staging or the game's memory) and no GPU detile pass ran on them.
        runtime.upload_source_host_ready =
            !from_guest && buffer == in_buffer && buffer_cache.last_image_source_host_ready;
        runtime.UploadImage(&image, buffer, image_copies);
    }
    // sotc: the MaybeCpuDirty check compares against image.hash, which only that branch used to
    // set: after any other upload (CpuDirty, first upload) it described older contents, and a
    // later rewrite of those older bytes was taken for "unchanged" (stale small textures). Keep
    // it equal to what was just uploaded; 0 (never equal) for images the GPU writes or that do
    // not fit in a page, which the MaybeCpuDirty path does not use.
    if (image.info.guest_size <= 4_KB && False(image.flags & ImageFlagBits::GpuModified)) {
        image.hash = XXH3_64bits(std::bit_cast<const u8*>(image.info.guest_address),
                                 image.info.guest_size);
    } else {
        image.hash = 0;
    }
    SotcGlyphHook(image);
}

namespace {
/// sotc: SOTC_TEX_REPLACE=<dir> holds <hash16>.png files (RGBA, the size of mip 0) that replace the
/// RGBA8 game textures whose guest bytes hash to that value: the controller glyphs of the
/// launcher's in-game icon style. Loaded once, with a box-filtered mip chain.
struct GlyphReplacement {
    u32 width{}, height{};
    std::vector<u8> mips; // every level, tightly packed
    std::vector<u64> offsets;
};

const std::unordered_map<u64, std::filesystem::path>& GlyphFiles() {
    static const std::unordered_map<u64, std::filesystem::path> files = [] {
        std::unordered_map<u64, std::filesystem::path> found;
        const char* dir = std::getenv("SOTC_TEX_REPLACE");
        std::error_code ec;
        if (!dir || !*dir || !std::filesystem::is_directory(dir, ec)) {
            return found;
        }
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            const auto stem = entry.path().stem().string();
            if (entry.path().extension() == ".png" && stem.size() == 16) {
                found.emplace(std::strtoull(stem.c_str(), nullptr, 16), entry.path());
            }
        }
        std::fprintf(stderr, "SOTC glyphs: %zu replacement textures from %s\n", found.size(), dir);
        return found;
    }();
    return files;
}

/// True when every page of [addr, addr + size) is committed and readable now: guest memory the
/// port has read-protected (page tracking) or not mapped is never hashed here.
bool GuestReadable(const void* addr, size_t size) {
#ifdef _WIN32
    auto p = static_cast<const u8*>(addr);
    const u8* end = p + size;
    while (p < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || mbi.Protect == 0) {
            return false;
        }
        p = static_cast<const u8*>(mbi.BaseAddress) + mbi.RegionSize;
    }
    return true;
#else
    (void)addr;
    (void)size;
    return true;
#endif
}


const GlyphReplacement* LoadGlyph(u64 hash, u32 levels) {
    static std::unordered_map<u64, std::unique_ptr<GlyphReplacement>> cache;
    if (const auto it = cache.find(hash); it != cache.end()) {
        return it->second.get();
    }
    auto& slot = cache[hash];
    const auto& files = GlyphFiles();
    const auto file = files.find(hash);
    if (file == files.end()) {
        return nullptr;
    }
    int w = 0, h = 0, n = 0;
    u8* pixels = stbi_load(file->second.string().c_str(), &w, &h, &n, 4);
    if (!pixels) {
        std::fprintf(stderr, "SOTC glyphs: cannot read %s\n", file->second.string().c_str());
        return nullptr;
    }
    auto glyph = std::make_unique<GlyphReplacement>();
    glyph->width = u32(w);
    glyph->height = u32(h);
    std::vector<u8> level(pixels, pixels + size_t(w) * h * 4);
    stbi_image_free(pixels);
    u32 lw = u32(w), lh = u32(h);
    for (u32 m = 0; m < std::max(levels, 1u); ++m) {
        glyph->offsets.push_back(glyph->mips.size());
        glyph->mips.insert(glyph->mips.end(), level.begin(), level.end());
        const u32 nw = std::max(lw / 2, 1u), nh = std::max(lh / 2, 1u);
        std::vector<u8> next(size_t(nw) * nh * 4);
        for (u32 y = 0; y < nh; ++y) {
            for (u32 x = 0; x < nw; ++x) {
                for (u32 c = 0; c < 4; ++c) {
                    u32 sum = 0;
                    for (u32 dy = 0; dy < 2; ++dy) {
                        for (u32 dx = 0; dx < 2; ++dx) {
                            const u32 sx = std::min(x * 2 + dx, lw - 1), sy = std::min(y * 2 + dy, lh - 1);
                            sum += level[(size_t(sy) * lw + sx) * 4 + c];
                        }
                    }
                    next[(size_t(y) * nw + x) * 4 + c] = u8((sum + 2) / 4);
                }
            }
        }
        level.swap(next);
        lw = nw;
        lh = nh;
    }
    slot = std::move(glyph);
    return slot.get();
}
const std::unordered_set<u32>& GlyphSizes() {
    static const std::unordered_set<u32> sizes = [] {
        std::unordered_set<u32> found;
        for (const auto& [hash, path] : GlyphFiles()) {
            int w = 0, h = 0, n = 0;
            if (stbi_info(path.string().c_str(), &w, &h, &n)) {
                found.insert(u32(w) << 16 | u32(h));
            }
        }
        return found;
    }();
    return sizes;
}
} // namespace

void TextureCache::SotcGlyphHook(Image& image) {
    static const bool dump = [] {
        const char* v = std::getenv("SOTC_TEX_DUMP");
        return v && v[0] == '1';
    }();
    const bool replace = !GlyphFiles().empty();
    if (!dump && !replace) {
        return;
    }
    const auto& info = image.info;
    if (info.props.is_depth || True(image.flags & ImageFlagBits::GpuModified) ||
        info.size.width < 16 || info.size.height < 16 || info.size.width > 1024 ||
        info.size.height > 1024 || info.size.depth != 1 || info.guest_size == 0) {
        return;
    }
    const bool rgba8 = info.pixel_format == vk::Format::eR8G8B8A8Srgb ||
                       info.pixel_format == vk::Format::eR8G8B8A8Unorm;
    if (!dump && (!rgba8 || !GlyphSizes().contains(info.size.width << 16 | info.size.height))) {
        return;
    }
    const auto* guest = std::bit_cast<const u8*>(info.guest_address);
    bool readable = GuestReadable(guest, info.guest_size);
    // sotc: pages the port read-protects (page tracking) are read from their backing instead, so
    // a glyph uploaded while its page is protected is still recognised (it stayed PlayStation).
    std::vector<u8> backing;
    if (!readable && info.guest_size <= 4_MB) {
        backing.resize(info.guest_size);
        readable = Core::Memory::Instance()->TryReadBacking(info.guest_address, backing.data(),
                                                            info.guest_size);
        if (readable) {
            guest = backing.data();
        }
    }
    const u64 hash = readable ? XXH3_64bits(guest, info.guest_size) : 0;
    // sotc: SOTC_GLYPH_LOG=1 prints each distinct RGBA8 glyph-sized texture the hook sees.
    static const bool glyph_log = std::getenv("SOTC_GLYPH_LOG") != nullptr;
    if (glyph_log && rgba8) {
        static std::unordered_set<u64> logged;
        const u64 key = readable ? hash : (info.guest_address ^ 0xdead);
        if (logged.size() < 64 && logged.insert(key).second) {
            std::fprintf(stderr, "SOTC GLYPH %016llx %ux%u mips %u guest_size %llu readable %d known %d\n",
                         static_cast<unsigned long long>(hash), info.size.width, info.size.height,
                         info.resources.levels, static_cast<unsigned long long>(info.guest_size),
                         readable ? 1 : 0, GlyphFiles().contains(hash) ? 1 : 0);
        }
    }
    if (!readable) {
        return;
    }
    if (replace && rgba8 && info.resources.layers == 1) {
        const GlyphReplacement* glyph = LoadGlyph(hash, info.resources.levels);
        if (glyph && glyph->width == info.size.width && glyph->height == info.size.height) {
            const auto upload =
                runtime.GetStagingPool().Request(glyph->mips.size(), MemoryType::HostUncached, 16);
            std::memcpy(upload.mapped, glyph->mips.data(), glyph->mips.size());
            upload.Flush();
            boost::container::small_vector<vk::BufferImageCopy, 14> copies;
            for (u32 m = 0; m < info.resources.levels && m < glyph->offsets.size(); ++m) {
                copies.push_back({
                    .bufferOffset = upload.offset + glyph->offsets[m],
                    .bufferRowLength = 0,
                    .bufferImageHeight = 0,
                    .imageSubresource{
                        .aspectMask = vk::ImageAspectFlagBits::eColor,
                        .mipLevel = m,
                        .baseArrayLayer = 0,
                        .layerCount = 1,
                    },
                    .imageOffset = {0, 0, 0},
                    .imageExtent = {std::max(glyph->width >> m, 1u), std::max(glyph->height >> m, 1u), 1},
                });
            }
            runtime.UploadImage(&image, upload.buffer, copies);
            return;
        }
    }
    if (!dump) {
        return;
    }
    static std::unordered_set<u64> seen;
    static u32 count = 0;
    if (count >= 6000 || !seen.insert(hash).second) {
        return;
    }
    ++count;
    static const std::filesystem::path dir = [] {
        auto d = Common::FS::GetUserPath(Common::FS::PathType::LogDir).parent_path() / "texdump";
        std::filesystem::create_directories(d);
        return d;
    }();
    const bool is_block = info.props.is_block;
    const u32 w = info.size.width, h = info.size.height;
    const u32 bw = is_block ? (w + 3) / 4 : w, bh = is_block ? (h + 3) / 4 : h;
    const u32 bytes = bw * bh * std::max(1u, info.num_bits / 8);
    if (bytes == 0 || bytes > 16_MB) {
        return;
    }
    const auto download = runtime.GetStagingPool().Request(bytes, MemoryType::HostCached, 16, true);
    const vk::BufferImageCopy copy = {
        .bufferOffset = download.offset,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
        .imageOffset = {0, 0, 0},
        .imageExtent = {w, h, 1},
    };
    runtime.DownloadImage(&image, download.buffer, std::span{&copy, 1});
    const auto name = (dir / fmt::format("{:016x}_{}x{}_m{}_{}.raw", hash, w, h, info.resources.levels,
                                         vk::to_string(info.pixel_format)))
                          .string();
    scheduler.DeferPriorityOperation([this, download, bytes, name] {
        download.Invalidate();
        if (auto* f = std::fopen(name.c_str(), "wb")) {
            std::fwrite(download.mapped, 1, bytes, f);
            std::fclose(f);
        }
        runtime.GetStagingPool().FreeDeferred(download);
    });
}

vk::Sampler TextureCache::GetSampler(const AmdGpu::Sampler& sampler,
                                     AmdGpu::BorderColorBuffer border_color_base,
                                     const bool is_depth) {
    // sotc: per-thread memo of S# -> sampler for the current GC tick: a repeated S# skips the
    // hash, the lock, the map and the LRU touch (already touched at this tick). Samplers are only
    // erased by the garbage collector, which bumps sampler_epoch. SOTC_SAMPLER_MEMO=0 disables.
    static_assert(sizeof(AmdGpu::Sampler) == 16);
    static const bool sampler_memo = [] {
        const char* v = std::getenv("SOTC_SAMPLER_MEMO");
        return !v || v[0] != '0';
    }();
    struct SamplerMemo {
        u64 raw[2];
        u64 tick = ~0ULL;
        u64 epoch;
        bool is_depth;
        vk::Sampler handle;
    };
    thread_local std::array<SamplerMemo, 64> memo{};
    u64 raw[2];
    std::memcpy(raw, &sampler, sizeof(raw));
    const u64 tick = gc_tick;
    const u64 epoch = sampler_epoch.load(std::memory_order_acquire);
    SamplerMemo* slot = nullptr;
    if (sampler_memo) {
        slot = &memo[((raw[0] * 0x9E3779B97F4A7C15ULL) ^ raw[1] ^ (is_depth ? 1 : 0)) >> 58];
        if (slot->tick == tick && slot->epoch == epoch && slot->is_depth == is_depth &&
            slot->raw[0] == raw[0] && slot->raw[1] == raw[1]) {
            return slot->handle;
        }
    }
    // Compare and plain uses of one S# need separate samplers.
    const u64 hash = HashCombine(XXH3_64bits(&sampler, sizeof(sampler)), is_depth);

    std::scoped_lock lock{samplers_mutex};
    const auto [it, new_sampler] =
        samplers.try_emplace(hash, instance, sampler, border_color_base, is_depth);
    if (new_sampler) {
        samplers.at(hash).lru_id = sampler_lru_cache.Insert(hash, tick);
    } else {
        sampler_lru_cache.Touch(it->second.lru_id, tick);
    }
    if (slot) {
        *slot = SamplerMemo{{raw[0], raw[1]}, tick, epoch, is_depth, it->second.Handle()};
    }
    return it->second.Handle();
}

void TextureCache::NoteVideoOutSurface(VAddr address, u32 width, u32 height) {
    std::scoped_lock lock{mutex};
    for (const auto& vo : video_out_surfaces) {
        if (vo.address == address && vo.width == width && vo.height == height) {
            return;
        }
    }
    video_out_surfaces.push_back({address, width, height});
}

void TextureCache::RegisterImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered),
               "Trying to register an already registered image");
    image.flags |= ImageFlagBits::Registered;
    // sotc: the video out mark belonged to the image found at registration only. An image of a
    // video out buffer freed and made again (the cold sweep during a slow first start, with the
    // shader or pipeline cache cold) lost it, and the game's composite into that buffer was no
    // longer captured: every other frame went out without FSR 3.1/DLSS and without the vignette
    // (double vignette flicker, PS4 Pro mode). A new image at a registered buffer is one again.
    // Here that also covers SOTC_RT_STASH: UnparkImage clears `usage` and registers again.
    // Matched by address and size only (the game's view of a buffer may differ in format from
    // the registered one); never a depth image. The mark makes DrawReplay and F9 leave the image
    // alone and lets the composite/hudless capture look at draws into it, nothing else.
    // Every caller holds `mutex`, as NoteVideoOutSurface does. SOTC_VO_KEEP=0: off, as before.
    static const bool vo_keep = [] {
        const char* v = std::getenv("SOTC_VO_KEEP");
        return !v || v[0] != '0';
    }();
    if (vo_keep && !image.usage.vo_surface && !image.info.props.is_depth) {
        for (const auto& vo : video_out_surfaces) {
            if (vo.address == image.info.guest_address && vo.width == image.info.size.width &&
                vo.height == image.info.size.height) {
                image.usage.vo_surface = 1u;
                break;
            }
        }
    }
    ++image_set_generation;
    ++addr_gens[AddrGenSlot(image.info.guest_address)]; // sotc: FindMemo per-address gen
    total_used_memory += Common::AlignUp(image.info.guest_size, 1024);
    SotcStats::cached_images.fetch_add(1, std::memory_order_relaxed);
    SotcStats::cached_image_bytes.fetch_add(Common::AlignUp(image.info.guest_size, 1024), std::memory_order_relaxed);
    image.lru_id = lru_cache.Insert(image_id, gc_tick);
    if (!swept_images.empty()) {
        // sotc: an image the cold sweep freed is needed again (a new one at its address).
        if (const auto swept = swept_images.find(image.info.guest_address);
            swept != swept_images.end()) {
            SotcStats::sweep_recreated.fetch_add(1, std::memory_order_relaxed);
            SotcStats::sweep_recreated_bytes.fetch_add(swept->second.bytes,
                                                       std::memory_order_relaxed);
            if (std::chrono::steady_clock::now() - swept->second.time < std::chrono::seconds{10}) {
                SotcStats::sweep_recreated_fast.fetch_add(1, std::memory_order_relaxed);
            }
            swept_images.erase(swept);
        }
    }
    ForEachPage(image.info.guest_address, image.info.guest_size,
                [this, image_id](u64 page) {
                    // Counted before TrackImage protects the pages (a system call: a barrier).
                    page_images[page].fetch_add(1, std::memory_order_relaxed);
                    page_table[page].push_back(image_id);
                });
}

void TextureCache::UnregisterImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    ASSERT_MSG(True(image.flags & ImageFlagBits::Registered),
               "Trying to unregister an already unregistered image");
    image.flags &= ~ImageFlagBits::Registered;
    ++image_set_generation;
    ++addr_gens[AddrGenSlot(image.info.guest_address)]; // sotc: FindMemo per-address gen
    lru_cache.Free(image.lru_id);
    total_used_memory -= Common::AlignUp(image.info.guest_size, 1024);
    SotcStats::cached_images.fetch_sub(1, std::memory_order_relaxed);
    SotcStats::cached_image_bytes.fetch_sub(Common::AlignUp(image.info.guest_size, 1024), std::memory_order_relaxed);
    ForEachPage(image.info.guest_address, image.info.guest_size, [this, image_id](u64 page) {
        const auto page_it = page_table.find(page);
        if (page_it == nullptr) {
            UNREACHABLE_MSG("Unregistering unregistered page=0x{:x}", page << PageShift);
            return;
        }
        auto& image_ids = *page_it;
        const auto vector_it = std::ranges::find(image_ids, image_id);
        if (vector_it == image_ids.end()) {
            ASSERT_MSG(false, "Unregistering unregistered image in page=0x{:x}", page << PageShift);
            return;
        }
        image_ids.erase(vector_it);
        page_images[page].fetch_sub(1, std::memory_order_relaxed);
    });
}

void TextureCache::TrackImage(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_begin = image.info.guest_address;
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (image_begin == image.track_addr && image_end == image.track_addr_end) {
        return;
    }

    if (!image.IsTracked()) {
        // Re-track the whole image
        image.track_addr = image_begin;
        image.track_addr_end = image_end;
        tracker.UpdatePageWatchers(image_begin, image.info.guest_size, PageOp::Track);
    } else {
        if (image_begin < image.track_addr) {
            TrackImageHead(image_id);
        }
        if (image.track_addr_end < image_end) {
            TrackImageTail(image_id);
        }
    }
}

void TextureCache::TrackImageHead(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_begin = image.info.guest_address;
    if (image_begin == image.track_addr) {
        return;
    }
    ASSERT(image.track_addr != 0 && image_begin < image.track_addr);
    const auto size = image.track_addr - image_begin;
    image.track_addr = image_begin;
    tracker.UpdatePageWatchers(image_begin, size, PageOp::Track);
}

void TextureCache::TrackImageTail(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (image_end == image.track_addr_end) {
        return;
    }
    ASSERT(image.track_addr_end != 0 && image.track_addr_end < image_end);
    const auto addr = image.track_addr_end;
    const auto size = image_end - image.track_addr_end;
    image.track_addr_end = image_end;
    tracker.UpdatePageWatchers(addr, size, PageOp::Track);
}

void TextureCache::UntrackImage(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!image.IsTracked()) {
        return;
    }
    const auto addr = image.track_addr;
    const auto size = image.track_addr_end - image.track_addr;
    image.track_addr = 0;
    image.track_addr_end = 0;
    if (size != 0) {
        tracker.UpdatePageWatchers(addr, size, PageOp::Untrack);
    }
}

void TextureCache::UntrackImageHead(ImageId image_id) {
    auto& image = slot_images[image_id];
    const auto image_begin = image.info.guest_address;
    if (!image.IsTracked() || image_begin < image.track_addr) {
        return;
    }
    const auto addr = tracker.GetNextPageAddr(image_begin);
    const auto size = addr - image_begin;
    image.track_addr = addr;
    if (image.track_addr == image.track_addr_end) {
        // This image spans only 2 pages and both are modified,
        // but the image itself was not directly affected.
        // Cehck its hash later.
        MarkAsMaybeDirty(image_id, image);
    }
    tracker.UpdatePageWatchers(image_begin, size, PageOp::Untrack);
}

void TextureCache::UntrackImageTail(ImageId image_id) {
    auto& image = slot_images[image_id];
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (!image.IsTracked() || image.track_addr_end < image_end) {
        return;
    }
    ASSERT(image.track_addr_end != 0);
    const auto addr = tracker.GetPageAddr(image_end);
    const auto size = image_end - addr;
    image.track_addr_end = addr;
    if (image.track_addr == image.track_addr_end) {
        // This image spans only 2 pages and both are modified,
        // but the image itself was not directly affected.
        // Cehck its hash later.
        MarkAsMaybeDirty(image_id, image);
    }
    tracker.UpdatePageWatchers(addr, size, PageOp::Untrack);
}

bool TextureCache::TryEmergencyCollect(u32 level) {
    // sotc: inside RefreshImage this thread already holds `mutex`; EmergencyCollect would lock it
    // again (self-deadlock), and freeing images there could erase the one being refreshed. Defer
    // the collection to the next RunGarbageCollector (a submit, no lock held) instead.
    if (refresh_depth > 0) {
        // The caller cannot escalate in place, so ask for the deepest level (2, stored as 3)
        // whatever level it asked for.
        constexpr u32 wanted = 3;
        u32 pending = pending_emergency.load(std::memory_order_relaxed);
        while (pending < wanted &&
               !pending_emergency.compare_exchange_weak(pending, wanted, std::memory_order_relaxed)) {
        }
        LOG_WARNING(Render, "Emergency texture collection deferred (texture cache lock held)");
        return false;
    }
    EmergencyCollect(level);
    return true;
}

void TextureCache::EmergencyCollect(u32 level) {
    const SotcStats::FrameTimer frame_timer{SotcStats::FrameGc};
    std::scoped_lock lock{mutex};
    // sotc: parked depth/colour twins are not in the LRU; under pressure they go first.
    ClearImageStash();
    lru_cache.ForEachItemBelow(gc_tick + 1, [&](ImageId image_id) {
        auto& image = slot_images[image_id];
        if (const ImageId twin_id = image.parked_twin) {
            image.parked_twin = {};
            ReclaimImage(twin_id);
        }
        return false;
    });
    size_t num_deletions = level == 0 ? 512 : level == 1 ? 4096 : SIZE_MAX;
    size_t freed = 0;
    const u64 ticks = std::min<u64>(level == 0 ? 4 : level == 1 ? 2 : 1, gc_tick);
    lru_cache.ForEachItemBelow(gc_tick - ticks, [&](ImageId image_id) {
        if (num_deletions == 0) {
            return true;
        }
        auto& image = slot_images[image_id];
        if (image.SafeToDownload()) {
            if (image.info.IsTiled()) {
                return false; // Can't download non-linear images yet
            }
            DownloadImageMemory(image_id);
        }
        FreeImage(image_id);
        --num_deletions;
        ++freed;
        return false;
    });
    LOG_WARNING(Render, "Emergency texture collection (level {}) freed {} images", level, freed);
    SotcEvent::Log("TEXTURE",
                   SotcUi::T("Limpeza de texturas (nível %u de 2): %zu descartadas, memória de vídeo em uso %llu MB",
                             "Texture cleanup (level %u of 2): %zu dropped, video memory in use %llu MB"),
                   level, freed, static_cast<unsigned long long>(total_used_memory >> 20));
    SotcStats::vram_emergency.fetch_add(1, std::memory_order_relaxed);
}

void TextureCache::GarbageCollectImages() {
    // sotc: this runs on every submit (many per frame with periodic flushes), and the usage query
    // is a kernel call (~2% of the GPU command thread): refresh it at most every 20 ms.
    static std::chrono::steady_clock::time_point last_usage_query{};
    const auto now = std::chrono::steady_clock::now();
    if (instance.CanReportMemoryUsage() &&
        (SotcStats::OptOff() || now - last_usage_query >= std::chrono::milliseconds{20})) {
        last_usage_query = now;
        total_used_memory = instance.GetDeviceMemoryUsage();
        // sotc: shown with the frame rate (SOTC_FPS=1).
        SotcStats::vram_used.store(total_used_memory, std::memory_order_relaxed);
        SotcStats::vram_budget.store(instance.GetTotalMemoryBudget(), std::memory_order_relaxed);
        // What VMA holds in device-local heaps: its blocks against the allocations in them
        // (the difference is free space VMA keeps, i.e. fragmentation).
        VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
        vmaGetHeapBudgets(instance.GetAllocator(), budgets);
        const auto& memory_properties = instance.GetMemoryProperties();
        u64 vma_blocks = 0, vma_allocations = 0, host_usage = 0, host_blocks = 0;
        for (u32 heap = 0; heap < memory_properties.memoryHeapCount; ++heap) {
            if (memory_properties.memoryHeaps[heap].flags & vk::MemoryHeapFlagBits::eDeviceLocal) {
                vma_blocks += budgets[heap].statistics.blockBytes;
                vma_allocations += budgets[heap].statistics.allocationBytes;
            } else {
                host_usage += budgets[heap].usage;
                host_blocks += budgets[heap].statistics.blockBytes;
            }
        }
        SotcStats::host_heap_usage.store(host_usage, std::memory_order_relaxed);
        SotcStats::host_vma_block_bytes.store(host_blocks, std::memory_order_relaxed);
        SotcStats::vma_block_bytes.store(vma_blocks, std::memory_order_relaxed);
        SotcStats::vma_allocation_bytes.store(vma_allocations, std::memory_order_relaxed);
    }
    SotcStats::vram_used.store(total_used_memory, std::memory_order_relaxed);
    if (total_used_memory < trigger_gc_memory) {
        return;
    }
    std::scoped_lock lock{mutex};
    bool pressured = false;
    bool aggresive = false;
    u64 ticks_to_destroy = 0;
    size_t num_deletions = 0;

    const auto configure = [&](bool allow_aggressive) {
        pressured = total_used_memory >= pressure_gc_memory;
        if (pressured) {
            ClearImageStash();
        }
        aggresive = allow_aggressive && total_used_memory >= critical_gc_memory;
        ticks_to_destroy = aggresive ? 160 : pressured ? 80 : 16;
        ticks_to_destroy = std::min(ticks_to_destroy, gc_tick);
        num_deletions = aggresive ? 128 : pressured ? 20 : 10;
    };
    const auto clean_up = [&](ImageId image_id) {
        // sotc: kept images (GPU-written tiled ones below) also use up num_deletions, so a pass
        // stops early when they lead the LRU. Charging only freed images was measured worse on
        // a 6 GB card (attract demo 27.5 -> 18.5 FPS, 14 emergency collections instead of 0):
        // the extra frees were images needed again a few frames later, and the churn fragmented
        // VMA. Paging the overflow beats evicting the working set.
        if (num_deletions == 0) {
            return true;
        }
        --num_deletions;
        auto& image = slot_images[image_id];
        const bool download = image.SafeToDownload();
        const bool tiled = image.info.IsTiled();
        // sotc: a kept image goes to the back of the LRU (BbToggle::GcLruAdvance, bit set: old
        // behaviour, it stays in place). Only the order changes, not the budget: num_deletions is
        // still charged above, so the pass frees as much as before, but it goes on with the
        // next-oldest image instead of spending the whole budget on the same head every tick.
        // Touch stamps the item with gc_tick (always >= its tick, so it never moves backwards) and
        // does nothing when the item is already at the tail. ForEachItemBelow saves `next` before
        // calling back, so moving the current item to the tail is safe (common/lru_cache.h); only
        // registered images have a node.
        const auto advance = [&] {
            if (True(image.flags & ImageFlagBits::Registered) &&
                !BbToggle::Disabled(BbToggle::GcLruAdvance)) {
                lru_cache.Touch(image.lru_id, gc_tick);
            }
        };
        if (tiled && download) {
            // This is a workaround for now. We can't handle non-linear image downloads.
            SotcStats::gc_kept_tiled.fetch_add(1, std::memory_order_relaxed);
            advance();
            return false;
        }
        if (download && !pressured) {
            advance();
            return false;
        }
        if (download) {
            DownloadImageMemory(image_id);
            SotcStats::gc_downloads.fetch_add(1, std::memory_order_relaxed);
        }
        FreeImage(image_id);
        SotcStats::gc_freed.fetch_add(1, std::memory_order_relaxed);
        if (total_used_memory < critical_gc_memory) {
            if (aggresive) {
                num_deletions >>= 2;
                aggresive = false;
                return false;
            }
            if (pressured && total_used_memory < pressure_gc_memory) {
                num_deletions >>= 1;
                pressured = false;
            }
        }
        return false;
    };

    // Try to remove anything old enough and not high priority.
    configure(false);
    lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);

    if (total_used_memory >= critical_gc_memory) {
        // If we are still over the critical limit, run an aggressive GC
        configure(true);
        lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);
    }
}

void TextureCache::GarbageCollectSamplers() {
    total_used_samplers = samplers.size();
    if (total_used_samplers < trigger_gc_samplers) {
        return;
    }
    std::scoped_lock lock{samplers_mutex};
    bool pressured = false;
    bool aggresive = false;
    u64 ticks_to_destroy = 0;
    size_t num_deletions = 0;

    const auto configure = [&](bool allow_aggressive) {
        pressured = total_used_samplers >= pressure_gc_samplers;
        aggresive = allow_aggressive && total_used_samplers >= critical_gc_samplers;
        ticks_to_destroy = aggresive ? 160 : pressured ? 80 : 16;
        ticks_to_destroy = std::min(ticks_to_destroy, gc_tick);
        num_deletions = aggresive ? 40 : pressured ? 20 : 10;
    };
    const auto clean_up = [&](u64 hash) {
        if (num_deletions == 0) {
            return true;
        }
        --num_deletions;
        const size_t lru_id = samplers.at(hash).lru_id;
        samplers.erase(hash);
        sampler_epoch.fetch_add(1, std::memory_order_release);
        sampler_lru_cache.Free(lru_id);
        return false;
    };

    // Try to remove anything old enough and not high priority.
    configure(false);
    sampler_lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);

    if (total_used_samplers >= critical_gc_samplers) {
        // If we are still over the critical limit, run an aggressive GC
        configure(true);
        sampler_lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);
    }
}

// sotc: where image memory goes, every 5 s with SOTC_FPS (printed on the "SOTC IMAGES" line):
// GPU-written tiled images (the GC cannot free them), GPU-written linear, streamed and other
// sampled images, the bytes below the first mip their T# can sample (what allocating only the
// reachable mips would save), and the bytes of images used in the last NumFramesBeforeRemoval
// ticks (the live working set). Recomputed from the live images, telemetry only.
// sotc: diagnostic for the colour garbage after loads. The game streams textures into its 64 KiB
// page pool (sotc_lod_stats.h) and frees pages to make room. A page freed while a cached image
// over it was used a moment ago means the game gave away memory a texture on screen still
// reads: that texture shows whatever lands there next. Logged with the image (SOTC_POOL_WATCH=1;
// =2 also counts allocations).
bool TextureCache::ReadbackWatchEnabled() {
    static const bool on = [] {
        const char* v = std::getenv("SOTC_RB_TEX_WATCH");
        return v && v[0] == '1';
    }();
    return on;
}

void TextureCache::NoteReadbackOverTexture(VAddr addr, u64 size, bool hot) {
    static u64 hits = 0, bytes = 0;
    std::scoped_lock lock{mutex};
    const u64 tick = scheduler.CurrentTick();
    ForEachImageInRegion(addr, size, [&](ImageId, Image& image) {
        if (!image.info.props.is_block || True(image.flags & ImageFlagBits::GpuModified)) {
            return;
        }
        const VAddr lo = std::max<VAddr>(addr, image.info.guest_address);
        const VAddr hi = std::min<VAddr>(addr + size, image.info.guest_address + image.info.guest_size);
        if (lo >= hi) {
            return;
        }
        ++hits;
        bytes += hi - lo;
        if (hits <= 300 || hits % 1000 == 0) {
            std::fprintf(stderr,
                         "SOTC RB OVER TEXTURE #%llu: readback %#llx+%#llx%s writes %#llx bytes of "
                         "image %#llx+%#llx %ux%u %s mips %u (flags %#x, used %llu ticks ago); "
                         "%llu KiB in all\n",
                         static_cast<unsigned long long>(hits),
                         static_cast<unsigned long long>(addr), static_cast<unsigned long long>(size),
                         hot ? " (hot)" : "", static_cast<unsigned long long>(hi - lo),
                         static_cast<unsigned long long>(image.info.guest_address),
                         static_cast<unsigned long long>(image.info.guest_size),
                         image.info.size.width, image.info.size.height,
                         vk::to_string(image.info.pixel_format).c_str(), image.info.resources.levels,
                         u32(image.flags),
                         static_cast<unsigned long long>(image.tick_accessed_last
                                                             ? tick - image.tick_accessed_last
                                                             : 0),
                         static_cast<unsigned long long>(bytes >> 10));
        }
    });
}

bool TextureCache::PoolWatchEnabled() {
    static const bool on = [] {
        const char* v = std::getenv("SOTC_POOL_WATCH");
        return v && v[0] != '0';
    }();
    return on;
}

// sotc: src/probe.c (SOTC_POOL_FREE_TRACE): the game's release of a pool page, with its stack.
extern "C" void runtime_pool_release_dump(uintptr_t page_addr, uintptr_t image_addr)
    __attribute__((weak));

namespace {
// sotc: SOTC_POOL_WATCH: images the game freed pages under while in use, by slot: when, and
// their upload count then. A later lookup of the same image means the game still draws it.
struct FreedUnder {
    u64 tick;
    u32 uploads;
    VAddr address;
    bool reused; ///< a page of it was given out again since
    u32 freed_mips; ///< bit m: mip m overlaps a freed page
};
u32 MipsInPage(const Image& image, VAddr page, u64 bytes) {
    u32 mask = 0;
    for (u32 m = 0; m < image.info.resources.levels && m < 16; ++m) {
        const auto& mip = image.info.mips_layout[m];
        const VAddr start = image.info.guest_address + mip.offset;
        if (mip.size && start < page + bytes && page < start + mip.size) {
            mask |= 1u << m;
        }
    }
    return mask;
}
std::mutex g_freed_under_mutex;
std::unordered_map<u32, FreedUnder> g_freed_under;
std::atomic<u64> g_drawn_after_free{0}, g_drawn_after_reuse{0};
} // namespace

void TextureCache::PoolWatchLookup(ImageId image_id, const Image& image,
                                   const ImageViewInfo& view) {
    std::scoped_lock lock{g_freed_under_mutex};
    if (g_freed_under.empty()) {
        return;
    }
    const auto it = g_freed_under.find(image_id.index);
    if (it == g_freed_under.end() || it->second.address != image.info.guest_address) {
        return;
    }
    const u64 tick = scheduler.CurrentTick();
    if (tick <= it->second.tick + 2) {
        return; // the frame that was being built when the game freed it
    }
    g_drawn_after_free.fetch_add(1, std::memory_order_relaxed);
    if (it->second.reused) {
        g_drawn_after_reuse.fetch_add(1, std::memory_order_relaxed);
    }
    static u32 logged = 0;
    if (logged++ < 150) {
        std::fprintf(stderr,
                     "SOTC POOLWATCH DRAWN AFTER FREE image %#llx %ux%u %s: %llu ticks after the "
                     "game freed pages under it, pages given out again %s, uploads since %u; "
                     "mips %u (first %u), freed mips 0x%x, drawn mips %u..%u\n",
                     static_cast<unsigned long long>(image.info.guest_address),
                     image.info.size.width, image.info.size.height,
                     vk::to_string(image.info.pixel_format).c_str(),
                     static_cast<unsigned long long>(tick - it->second.tick),
                     it->second.reused ? "yes" : "no", image.sotc_uploads - it->second.uploads,
                     image.info.resources.levels, image.info.sotc_first_mip,
                     it->second.freed_mips, u32(view.range.base.level),
                     u32(view.range.base.level + view.range.extent.levels - 1));
    }
    g_freed_under.erase(it);
}

void TextureCache::PoolFreeze() {
    if (!kPoolFreeze) {
        return;
    }
    static std::vector<u64> prev;
    std::vector<u64> now = SotcLod::PoolBitmap();
    if (now.empty() || now.size() != prev.size()) {
        prev = std::move(now);
        return;
    }
    // As PoolWatch: bit n is the page at 0x1000300000 + n * 64 KiB.
    constexpr VAddr PoolBase = 0x1000300000;
    constexpr u64 PageBytes = 64_KB;
    const u64 tick = scheduler.CurrentTick();
    const auto since_load =
        std::chrono::steady_clock::now().time_since_epoch() -
        std::chrono::steady_clock::duration{g_freeze_load_time.load(std::memory_order_relaxed)};
    const bool after_load = g_freeze_load_time.load(std::memory_order_relaxed) != 0 &&
                            since_load < std::chrono::seconds{90};
    if (!after_load) {
        std::scoped_lock lock{mutex};
        for (size_t w = 0; w < now.size(); ++w) {
            for (u64 bits = now[w] & ~prev[w]; bits; bits &= bits - 1) {
                const VAddr addr = PoolBase + (w * 64 + std::countr_zero(bits)) * PageBytes;
                ForEachImageInRegion(addr, PageBytes, [&](ImageId, Image& image) {
                    if (image.tick_accessed_last == 0 || tick - image.tick_accessed_last > 16 ||
                        True(image.flags & ImageFlagBits::GpuModified)) {
                        return;
                    }
                    if (image.sotc_freeze_until < tick + kPoolFreezeTicks) {
                        if (image.sotc_freeze_until <= tick) {
                            g_freeze_marked.fetch_add(1, std::memory_order_relaxed);
                        }
                        image.sotc_freeze_until = tick + kPoolFreezeTicks;
                    }
                });
            }
        }
    }
    prev = std::move(now);
    static auto last = std::chrono::steady_clock::now();
    if (std::chrono::steady_clock::now() - last >= std::chrono::seconds{5}) {
        last = std::chrono::steady_clock::now();
        const u64 marked = g_freeze_marked.exchange(0), held = g_freeze_held.exchange(0);
        if (marked || held) {
            std::fprintf(stderr,
                         "SOTC POOL FREEZE 5 s: %llu textures freed under use kept as uploaded, "
                         "%llu refreshes held back\n",
                         static_cast<unsigned long long>(marked),
                         static_cast<unsigned long long>(held));
        }
    }
}

void TextureCache::PoolWatch() {
    if (!PoolWatchEnabled()) {
        return;
    }
    static std::vector<u64> prev;
    std::vector<u64> now = SotcLod::PoolBitmap();
    if (now.empty() || now.size() != prev.size()) {
        prev = std::move(now);
        return;
    }
    // Bit n is physical 0x100000 + n * 64 KiB (eboot 0x1abf0: VirtualQuery offset minus the
    // base at eboot+0x2dfca70); the game maps physical p at 0x1000200000 + p.
    constexpr VAddr PoolBase = 0x1000300000;
    constexpr u64 PageBytes = 64_KB;
    const u64 tick = scheduler.CurrentTick();
    static u64 freed_total = 0, alloc_total = 0, hits_total = 0, logged = 0, reused_total = 0;
    // page -> guest address of the live image it was freed under
    static std::unordered_map<u64, VAddr> suspects;
    u64 freed = 0, alloced = 0, hits = 0, reused = 0;
    std::scoped_lock lock{mutex};
    for (size_t w = 0; w < now.size(); ++w) {
        const u64 became_free = now[w] & ~prev[w];
        const u64 became_used = prev[w] & ~now[w];
        alloced += std::popcount(became_used);
        for (u64 bits = became_used; bits && !suspects.empty(); bits &= bits - 1) {
            const u64 page = w * 64 + std::countr_zero(bits);
            const auto it = suspects.find(page);
            if (it == suspects.end()) {
                continue;
            }
            const VAddr image_addr = it->second;
            suspects.erase(it);
            // Allocated again: harmless if the image is gone or was not drawn lately.
            const VAddr addr = PoolBase + page * PageBytes;
            ForEachImageInRegion(addr, PageBytes, [&](ImageId id, Image& image) {
                if (image.info.guest_address == image_addr) {
                    std::scoped_lock freed_lock{g_freed_under_mutex};
                    if (const auto f = g_freed_under.find(id.index); f != g_freed_under.end()) {
                        f->second.reused = true;
                    }
                }
                if (image.info.guest_address != image_addr || image.tick_accessed_last == 0 ||
                    tick - image.tick_accessed_last > 16) {
                    return;
                }
                ++reused;
                static u64 reused_logged = 0;
                if (reused_logged++ < 100) {
                    std::fprintf(stderr,
                                 "SOTC POOLWATCH REUSED page %llu (%#llx) given out again under "
                                 "live image %#llx %ux%u %s (used %llu ticks ago)\n",
                                 static_cast<unsigned long long>(page),
                                 static_cast<unsigned long long>(addr),
                                 static_cast<unsigned long long>(image_addr),
                                 image.info.size.width, image.info.size.height,
                                 vk::to_string(image.info.pixel_format).c_str(),
                                 static_cast<unsigned long long>(tick - image.tick_accessed_last));
                    // sotc: SOTC_POOL_FREE_TRACE=1: the game's call stack of that page's release
                    if (runtime_pool_release_dump) {
                        runtime_pool_release_dump(addr, image_addr);
                    }
                }
            });
        }
        if (!became_free) {
            continue;
        }
        freed += std::popcount(became_free);
        for (u64 bits = became_free; bits; bits &= bits - 1) {
            const u64 page = w * 64 + std::countr_zero(bits);
            const VAddr addr = PoolBase + page * PageBytes;
            ForEachImageInRegion(addr, PageBytes, [&](ImageId id, Image& image) {
                const u64 age = tick - image.tick_accessed_last;
                if (image.tick_accessed_last == 0 || age > 16 ||
                    True(image.flags & ImageFlagBits::GpuModified)) {
                    return;
                }
                ++hits;
                if (suspects.size() < 100000) {
                    suspects[page] = image.info.guest_address;
                }
                {
                    std::scoped_lock freed_lock{g_freed_under_mutex};
                    if (g_freed_under.size() < 100000) {
                        auto [f, fresh] = g_freed_under.try_emplace(
                            id.index, FreedUnder{tick, image.sotc_uploads,
                                                 image.info.guest_address, false, 0});
                        f->second.freed_mips |= MipsInPage(image, addr, PageBytes);
                    }
                }
                {
                    const VAddr a = image.info.guest_address;
                    const u32 n = std::min<u32>(SotcStats::pool_watch_count.load(), 64);
                    bool known = false;
                    for (u32 k = 0; k < n && !known; ++k) {
                        known = SotcStats::pool_watch_addr[k].load() == a;
                    }
                    if (!known && n < 64) {
                        SotcStats::pool_watch_addr[n].store(a);
                        SotcStats::pool_watch_count.store(n + 1);
                    }
                }
                if (logged++ < 200) {
                    std::fprintf(stderr,
                                 "SOTC POOLWATCH page %llu (%#llx) freed under image %#llx+%#llx "
                                 "%ux%u %s mips %u (first %u) used %llu ticks ago\n",
                                 static_cast<unsigned long long>(page),
                                 static_cast<unsigned long long>(addr),
                                 static_cast<unsigned long long>(image.info.guest_address),
                                 static_cast<unsigned long long>(image.info.guest_size),
                                 image.info.size.width, image.info.size.height,
                                 vk::to_string(image.info.pixel_format).c_str(),
                                 image.info.resources.levels, image.info.sotc_first_mip,
                                 static_cast<unsigned long long>(age));
                }
            });
        }
    }
    prev = std::move(now);
    freed_total += freed;
    alloc_total += alloced;
    hits_total += hits;
    reused_total += reused;
    static auto last = std::chrono::steady_clock::now();
    if (std::chrono::steady_clock::now() - last >= std::chrono::seconds{5}) {
        last = std::chrono::steady_clock::now();
        std::fprintf(stderr,
                     "SOTC POOLWATCH 5 s: %llu pages freed, %llu allocated, %llu freed under "
                     "images in use, %llu of those given out again while the image lives; "
                     "freed images drawn again %llu (%llu after their pages were given out)\n",
                     static_cast<unsigned long long>(freed_total),
                     static_cast<unsigned long long>(alloc_total),
                     static_cast<unsigned long long>(hits_total),
                     static_cast<unsigned long long>(reused_total),
                     static_cast<unsigned long long>(g_drawn_after_free.load()),
                     static_cast<unsigned long long>(g_drawn_after_reuse.load()));
        if (const u64 over = SotcStats::rb_over_cpu.exchange(0)) {
            std::fprintf(stderr, "SOTC POOLWATCH RB: %llu KB of readbacks over CPU-written pages (5 s)\n",
                         static_cast<unsigned long long>(over >> 10));
            SotcEvent::Log("TEXTURE",
                           "Vigia: %llu KB de leituras da GPU sobre páginas que o jogo escreveu depois (5 s)",
                           static_cast<unsigned long long>(over >> 10));
        }
        if (const u64 stale = SotcStats::memo_stale.exchange(0)) {
            std::fprintf(stderr, "SOTC POOLWATCH MEMO: %llu stale image lookups refused (5 s)\n",
                         static_cast<unsigned long long>(stale));
            SotcEvent::Log("TEXTURE", "Vigia: %llu buscas de imagem com atalho velho recusadas (5 s)",
                           static_cast<unsigned long long>(stale));
        }
        std::fprintf(stderr, "SOTC POOLWATCH DMA 5 s: %llu host copies (%llu KB), %llu GPU copies (%llu KB)\n",
                     static_cast<unsigned long long>(SotcStats::dma_cpu_copies.exchange(0)),
                     static_cast<unsigned long long>(SotcStats::dma_cpu_bytes.exchange(0) >> 10),
                     static_cast<unsigned long long>(SotcStats::dma_gpu_copies.exchange(0)),
                     static_cast<unsigned long long>(SotcStats::dma_gpu_bytes.exchange(0) >> 10));
        if (hits_total) {
            SotcEvent::Log("TEXTURE",
                           "Vigia: %llu páginas liberadas pelo jogo sob texturas ainda em uso (5 s)",
                           static_cast<unsigned long long>(hits_total));
        }
        if (reused_total) {
            SotcEvent::Log("TEXTURE",
                           "Vigia: %llu páginas de texturas em uso entregues a outra coisa (5 s)",
                           static_cast<unsigned long long>(reused_total));
        }
        freed_total = alloc_total = hits_total = reused_total = 0;
    }
}

void TextureCache::Census() {
    // sotc: SOTC_CENSUS=1 only. It walks every cached image under the texture cache lock, a
    // 116 ms frame every 5 s on a Radeon RX 6650 XT in the shrine, which skewed SOTC_FPS runs.
    static const bool enabled = std::getenv("SOTC_CENSUS") != nullptr;
    static std::chrono::steady_clock::time_point last{};
    const auto now = std::chrono::steady_clock::now();
    if (!enabled || now - last < std::chrono::seconds{5}) {
        return;
    }
    last = now;
    u64 gpu_tiled = 0, gpu_linear = 0, streamed = 0, other = 0, below_base = 0, below_minlod = 0;
    u64 live = 0, count = 0;
    u64 rebased = 0, rebased_count = 0, dropped = 0, projected = 0, projected_hwcnt = 0;
    const u64 current_tick = scheduler.CurrentTick();
    std::scoped_lock lock{mutex};
    lru_cache.ForEachItemBelow(gc_tick, [&](ImageId image_id) {
        const Image& image = slot_images[image_id];
        if (!image.backing) {
            return;
        }
        const u64 host = image.GetHostImageSize();
        ++count;
        if (current_tick - image.tick_accessed_last <= NumFramesBeforeRemoval) {
            live += host;
        }
        if (True(image.flags & ImageFlagBits::GpuModified)) {
            (image.info.IsTiled() ? gpu_tiled : gpu_linear) += host;
            return;
        }
        (image.info.sotc_streamed ? streamed : other) += host;
        if (image.info.sotc_first_mip) {
            rebased += host;
            ++rebased_count;
            dropped += image.info.sotc_dropped_bytes;
        }
        projected += image.sotc_shadow_saving;
        if (image.info.sotc_streamed) {
            projected_hwcnt += image.sotc_shadow_saving;
        }
        const auto& info = image.info;
        if (info.guest_size != 0) {
            if (info.sotc_reach_mip > 0) {
                below_base += host * info.mips_layout[info.sotc_reach_mip].offset / info.guest_size;
            }
            if (info.sotc_minlod_mip > 0) {
                below_minlod +=
                    host * info.mips_layout[info.sotc_minlod_mip].offset / info.guest_size;
            }
        }
    });
    SotcStats::census_gpu_tiled.store(gpu_tiled, std::memory_order_relaxed);
    SotcStats::census_gpu_linear.store(gpu_linear, std::memory_order_relaxed);
    SotcStats::census_streamed.store(streamed, std::memory_order_relaxed);
    SotcStats::census_other.store(other, std::memory_order_relaxed);
    SotcStats::census_below_base.store(below_base, std::memory_order_relaxed);
    SotcStats::census_below_minlod.store(below_minlod, std::memory_order_relaxed);
    SotcStats::census_live.store(live, std::memory_order_relaxed);
    SotcStats::census_count.store(count, std::memory_order_relaxed);
    SotcStats::census_rebased.store(rebased, std::memory_order_relaxed);
    SotcStats::census_rebased_count.store(rebased_count, std::memory_order_relaxed);
    SotcStats::census_dropped.store(dropped, std::memory_order_relaxed);
    SotcStats::census_projected.store(projected, std::memory_order_relaxed);
    SotcStats::census_projected_hwcnt.store(projected_hwcnt, std::memory_order_relaxed);
}

bool TextureCache::IsSafeToDelete(const Image& image) const {
    return scheduler.CurrentTick() - image.tick_accessed_last > NumFramesBeforeRemoval;
}

TextureCache::FindMemo& TextureCache::MemoSlot(const ImageInfo& info, bool exact_fmt,
                                               bool writer) {
    const u64 memo_hash = (info.guest_address * 0x9E3779B97F4A7C15ULL) ^
                          (u64{info.guest_size} * 0xC2B2AE3D27D4EB4FULL) ^
                          (u64(info.pixel_format) << 7) ^ (u64{info.size.width} << 23) ^
                          (u64{info.size.height} << 41) ^ u64{exact_fmt} ^ (u64{writer} << 1);
    return find_memos[(memo_hash ^ (memo_hash >> 31)) % NumFindMemos];
}

// sotc: a memo is validated against the generation of its guest_address only: perfect matches
// share guest_address (so they share the first page, whose list keeps insertion order on erase),
// hence (un)registering images elsewhere cannot change the result. SOTC_MEMO_ADDR_GEN=0: any
// register/unregister invalidates every memo.
u64 TextureCache::MemoGeneration(VAddr address) const {
    static const bool memo_addr_gen = [] {
        const char* v = std::getenv("SOTC_MEMO_ADDR_GEN");
        return !v || v[0] != '0';
    }();
    return memo_addr_gen ? u64{addr_gens[AddrGenSlot(address)]} : image_set_generation;
}

ImageId TextureCache::MemoLookup(const ImageInfo& info, bool exact_fmt, bool writer) {
    static const bool memo_enabled = [] {
        const char* v = std::getenv("SOTC_FIND_MEMO");
        return !v || v[0] != '0';
    }();
    const FindMemo& memo = MemoSlot(info, exact_fmt, writer);
    if (!memo_enabled || memo.generation != MemoGeneration(info.guest_address) ||
        memo.guest_address != info.guest_address || memo.guest_size != info.guest_size ||
        !(memo.size == info.size) || memo.pixel_format != info.pixel_format ||
        memo.type != info.type || memo.exact_fmt != exact_fmt || memo.writer != writer) {
        return {};
    }
    const Image& image = slot_images[memo.image_id];
    // sotc: the slot must still hold the memoized image, registered. A freed image's slot is
    // given to the next new image; a stale memo would bind that other image to this T# (a
    // texture drawn with another one's data). Counted: SOTC POOLWATCH line.
    if (image.image_uid != memo.image_uid || False(image.flags & ImageFlagBits::Registered)) {
        SotcStats::memo_stale.fetch_add(1, std::memory_order_relaxed);
        return {};
    }
    // A mip tail's decision also depends on which images overlapping it are GPU-written.
    if (image.info.resources < info.resources ||
        (image.info.sotc_first_mip &&
         memo.gpu_epoch != gpu_modified_epoch.load(std::memory_order_relaxed))) {
        return {};
    }
    return memo.image_id;
}

// sotc: mip-tail images (SOTC_MIP_TAIL). A read-only T# with base_level b > 0 never samples mips
// 0..b-1, yet its image held the whole chain (the census counts these bytes as "below base
// mip"). A candidate gets an image of mips b.. only (its tail, ImageInfo::RebaseToMip) unless
// that is unsafe. The rule: a tail image is never written by the GPU. Writer lookups free the
// tails they overlap (FindImage), FindImageFromRange and the stencil search skip them, and a
// tail is refused while an image overlapping it is GPU-written (the data is in that image, not
// in memory). A full chain still in use keeps being used (no duplicate of a live texture); an
// idle one is freed by the overlap resolution as a chance overlap. Decided on every lookup
// from the saved infos (the memo makes it one probe in the steady state). Returns whether
// `desc.info` is the tail.
bool TextureCache::DecideRebase(ImageDesc& desc, bool exact_fmt) {
    if (desc.rebased_now) {
        // A re-find of the same binding (second pass): start from the full chain again.
        std::swap(desc.info, *desc.other_info);
        desc.rebased_now = false;
    }
    if (!desc.other_info) {
        return false;
    }
    const auto use_tail = [&desc] {
        std::swap(desc.info, *desc.other_info);
        desc.rebased_now = true;
        return true;
    };
    const ImageInfo& tail = *desc.other_info;
    if (MemoLookup(tail, exact_fmt, false)) {
        return use_tail();
    }
    if (MemoLookup(desc.info, exact_fmt, false)) {
        SotcStats::rebase_reuse_full.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    ImageIds ids;
    ForEachImageInRegion(tail.guest_address, tail.guest_size,
                         [&](ImageId image_id, Image&) { ids.push_back(image_id); });
    ImageId match{};
    for (const ImageId image_id : ids) {
        if (IsPerfectMatch(slot_images[image_id].info, tail, exact_fmt)) {
            match = image_id;
        }
    }
    bool any_gpu = false;
    for (const ImageId image_id : ids) {
        any_gpu |= image_id != match &&
                   True(slot_images[image_id].flags & ImageFlagBits::GpuModified);
    }
    if (any_gpu) {
        SotcStats::rebase_skip_gpu.fetch_add(1, std::memory_order_relaxed);
        // A tail made before the GPU wrote over it is stale now.
        if (match && slot_images[match].info.sotc_first_mip &&
            False(slot_images[match].flags & ImageFlagBits::GpuModified)) {
            FreeRebased(match, SotcStats::rebase_writer_freed);
        }
        return false;
    }
    if (match) {
        return use_tail();
    }
    const VAddr full_address = desc.info.guest_address;
    bool live_full = false;
    ForEachImageInRegion(full_address, 1, [&](ImageId, Image& image) {
        live_full |= image.info.guest_address == full_address && !IsSafeToDelete(image);
    });
    if (live_full) {
        SotcStats::rebase_skip_live_full.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    return use_tail();
}

void TextureCache::MipTailCreated(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    const ImageInfo& info = image.info;
    if (info.sotc_first_mip) {
        // A new tail: older idle tails of the same chain go (the T#'s base_level moved, and
        // nothing merges multi-level images, so they would pile up).
        SotcStats::rebase_created.fetch_add(1, std::memory_order_relaxed);
        const VAddr chain = info.guest_address - info.sotc_dropped_bytes;
        ImageIds stale;
        ForEachImageInRegion(chain, info.guest_size + info.sotc_dropped_bytes,
                             [&](ImageId other_id, Image& other) {
                                 if (other_id != image_id && other.info.sotc_first_mip &&
                                     other.info.guest_address - other.info.sotc_dropped_bytes ==
                                         chain &&
                                     IsSafeToDelete(other) &&
                                     False(other.flags & ImageFlagBits::GpuModified)) {
                                     stale.push_back(other_id);
                                 }
                             });
        for (const ImageId stale_id : stale) {
            FreeRebased(stale_id, SotcStats::rebase_dedup_freed);
        }
        return;
    }
    // A full chain for a candidate: what its tail would save (census "projected"), unless an
    // image overlapping the tail is GPU-written (the tail would be refused).
    ImageInfo tail = info;
    if (info.guest_size == 0 || !tail.RebaseToMip(desc.rebase_mip)) {
        return;
    }
    bool gpu = false;
    ForEachImageInRegion(tail.guest_address, tail.guest_size, [&](ImageId other_id, Image& other) {
        gpu |= other_id != image_id && True(other.flags & ImageFlagBits::GpuModified);
    });
    if (!gpu) {
        image.sotc_shadow_saving =
            image.GetHostImageSize() * tail.sotc_dropped_bytes / info.guest_size;
    }
}

void TextureCache::FreeRebased(ImageId image_id, std::atomic<std::uint64_t>& counter) {
    Image& image = slot_images[image_id];
    if (image.binding.is_bound || image.binding.is_target) {
        image.binding.needs_rebind = 1u;
    }
    FreeImage(image_id);
    counter.fetch_add(1, std::memory_order_relaxed);
}

void TextureCache::MarkWritten(Image& image) {
    // sotc: the writer's FindImage freed the mip tails it overlapped, but another binding of the
    // same draw can create one after it. On an image's first GPU write over a tail, memoized
    // tail decisions are made again (they refuse GPU-written overlaps). Writes found otherwise
    // (twins converted every frame) leave the epoch alone.
    if (MipTailMode() != 0 && False(image.flags & ImageFlagBits::GpuModified)) {
        std::scoped_lock lk{mutex};
        bool over_tail = false;
        ForEachImageInRegion(image.info.guest_address, image.info.guest_size,
                             [&](ImageId, Image& other) {
                                 over_tail |= &other != &image && other.info.sotc_first_mip != 0;
                             });
        if (over_tail) {
            gpu_modified_epoch.fetch_add(1, std::memory_order_relaxed);
        }
    }
    MarkGpuModified(image, false);
}

void TextureCache::RunGarbageCollector() {
    SCOPE_EXIT {
        ++gc_tick;
        SotcStats::gc_ticks.fetch_add(1, std::memory_order_relaxed);
    };

    if (const u32 pending = pending_emergency.exchange(0, std::memory_order_relaxed)) {
        EmergencyCollect(pending - 1);
    }
    if (SotcStats::load_flush.exchange(false, std::memory_order_relaxed)) {
        EmergencyCollect(2); // sotc: a load began (sotc_stats.h)
        // sotc: SOTC_POOL_FREEZE: freezes end with a load (see g_freeze_load_tick).
        g_freeze_load_tick.store(scheduler.CurrentTick(), std::memory_order_relaxed);
        g_freeze_load_time.store(std::chrono::steady_clock::now().time_since_epoch().count(),
                                 std::memory_order_relaxed);
    }
    if (SotcStats::reload_all.exchange(false, std::memory_order_relaxed)) {
        // Textures marked GPU-written although no draw targets them (copies, ExpandImage) are
        // reloaded too and counted apart: a stale picture that sticks would be one of them.
        u64 marked = 0, gpu_only_copies = 0, targets = 0;
        std::scoped_lock lock{mutex};
        lru_cache.ForEachItemBelow(gc_tick + 1, [&](ImageId image_id) {
            Image& image = slot_images[image_id];
            if (!image.backing) {
                return;
            }
            if (True(image.flags & ImageFlagBits::GpuModified)) {
                if (image.usage.render_target || image.usage.depth_target || image.usage.storage ||
                    image.usage.vo_surface) {
                    ++targets;
                    return;
                }
                image.flags &= ~ImageFlagBits::GpuModified;
                ++gpu_only_copies;
            }
            image.flags |= ImageFlagBits::CpuDirty;
            image.sotc_upload_from_guest = true;
            UntrackImage(image_id);
            ++marked;
        });
        // The images of the previous F9 that were in GPU-written memory: their upload used to
        // come from the buffer cache's copy, which may hold stale data the CPU replaced.
        const u64 gpu_copies = SotcStats::f9_gpu_copies.exchange(0, std::memory_order_relaxed);
        SotcEvent::Log("TEXTURE", "F9 anterior: %llu texturas estavam em memória escrita pela GPU",
                       static_cast<unsigned long long>(gpu_copies));
        SotcEvent::Log("TEXTURE",
                       "F9: %llu texturas recarregadas direto da memória do jogo (%llu marcadas "
                       "como escritas pela GPU sem serem alvo de desenho; %llu alvos mantidos)",
                       static_cast<unsigned long long>(marked),
                       static_cast<unsigned long long>(gpu_only_copies),
                       static_cast<unsigned long long>(targets));
    }
    Census();
    PoolWatch();
    PoolFreeze();
    GarbageCollectImages();
    GarbageCollectSamplers();
}

void TextureCache::TouchImage(const Image& image) {
    // sotc: an unregistered image (parked twin, or deleted this draw) has no LRU node any more.
    if (True(image.flags & ImageFlagBits::Registered)) {
        lru_cache.Touch(image.lru_id, gc_tick);
    }
}

void TextureCache::ParkImage(ImageId image_id) {
    UntrackImage(image_id);
    UnregisterImage(image_id);
    Image& image = slot_images[image_id];
    // As DeleteImage: its meta areas and pending downloads go now.
    const auto& meta_info = image.info.meta_info;
    if (meta_info.cmask_addr) {
        surface_metas.erase(meta_info.cmask_addr);
        meta_epoch.fetch_add(1, std::memory_order_relaxed); // sotc: DepthFastPath
    }
    if (meta_info.fmask_addr) {
        surface_metas.erase(meta_info.fmask_addr);
        meta_epoch.fetch_add(1, std::memory_order_relaxed); // sotc: DepthFastPath
    }
    if (meta_info.htile_addr) {
        surface_metas.erase(meta_info.htile_addr);
        meta_epoch.fetch_add(1, std::memory_order_relaxed); // sotc: DepthFastPath
    }
    std::unique_lock lk{download_images_mutex};
    download_images.erase(image_id);
}

// sotc: on boss 13 and at the save's start point, static scenes at about 41 FPS, 6 targets cost
// about 100 image creations and frees per second, each with its page protection calls and a
// generation bump that drops the cached lookups at that address. SOTC_RT_STASH=0: off.
static bool ImageStashEnabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("SOTC_RT_STASH");
        return !v || v[0] != '0';
    }();
    return enabled;
}

void TextureCache::StashOrFreeImage(ImageId image_id) {
    constexpr size_t kMaxImages = 32;
    constexpr u64 kMaxBytes = 128_MB;
    const Image& image = slot_images[image_id];
    if (!ImageStashEnabled() || False(image.flags & ImageFlagBits::GpuModified) ||
        image.parked_twin || image.binding.is_bound || image.binding.is_target || !image.backing ||
        image.info.sotc_first_mip || image.info.guest_size > kMaxBytes) {
        FreeImage(image_id);
        return;
    }
    ParkImage(image_id);
    image_stash.push_back(image_id);
    image_stash_bytes += image.info.guest_size;
    while (image_stash.size() > kMaxImages || image_stash_bytes > kMaxBytes) {
        const ImageId oldest = image_stash.front();
        image_stash.erase(image_stash.begin());
        image_stash_bytes -= slot_images[oldest].info.guest_size;
        ReclaimImage(oldest);
    }
}

ImageId TextureCache::TakeStashedImage(const ImageInfo& info) {
    for (auto it = image_stash.rbegin(); it != image_stash.rend(); ++it) {
        Image& image = slot_images[*it];
        const ImageInfo& old = image.info;
        // Everything that shaped the Vulkan image, as for the depth twins.
        if (old.guest_address != info.guest_address || old.guest_size != info.guest_size ||
            old.pixel_format != info.pixel_format || old.type != info.type ||
            old.size != info.size || old.pitch != info.pitch ||
            old.resources < info.resources || info.resources < old.resources ||
            old.num_samples != info.num_samples || old.num_bits != info.num_bits ||
            old.tile_mode != info.tile_mode || old.alt_tile != info.alt_tile ||
            old.props.is_depth != info.props.is_depth ||
            old.props.has_stencil != info.props.has_stencil ||
            old.props.is_tiled != info.props.is_tiled ||
            image.backing->num_samples != info.num_samples) {
            continue;
        }
        const ImageId image_id = *it;
        image_stash.erase(std::next(it).base());
        image_stash_bytes -= old.guest_size;
        image.info = info;
        UnparkImage(image_id);
        return image_id;
    }
    return {};
}

void TextureCache::ClearImageStash() {
    for (const ImageId image_id : image_stash) {
        ReclaimImage(image_id);
    }
    image_stash.clear();
    image_stash_bytes = 0;
}

void TextureCache::UnparkImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    // The state of a newly created image (Image::Image), with a new identity.
    image.flags = ImageFlagBits::Dirty;
    image.track_addr = 0;
    image.track_addr_end = 0;
    image.depth_id = {};
    image.depth_uid = 0;
    image.parked_twin = {};
    std::fill(image.mip_hashes.begin(), image.mip_hashes.end(), u64{0});
    image.hash = 0;
    image.tick_accessed_last = 0;
    image.binding = {};
    image.usage = {};
    // sotc: SOTC_UPLOAD_BUDGET_MB: a new image for the budget, and its texels are the old twin's,
    // not zeros, so a deferral zero-fills it again.
    image.sotc_has_data = false;
    image.sotc_zero_filled = false;
    image.sotc_deferred_flip = ~0ull;
    image.sotc_shadow_saving = 0;
    image.sotc_first_hash = 0;
    image.sotc_uploads = 0;
    image.sotc_upload_from_guest = false;
    image.RenewIdentity();
    {
        std::unique_lock lk{download_images_mutex};
        download_images.erase(image_id);
    }
    RegisterImage(image_id);
}

void TextureCache::ReclaimImage(ImageId image_id) {
    // A parked twin: already untracked and unregistered, metas gone.
    {
        std::unique_lock lk{download_images_mutex};
        download_images.erase(image_id);
    }
    scheduler.DeferOperation([this, image_id] {
        Image& image = slot_images[image_id];
        for (auto& backing : image.backing_images) {
            for (const ImageViewId image_view_id : backing.image_view_ids) {
                slot_image_views.erase(image_view_id);
            }
        }
        slot_images.erase(image_id);
    });
}

void TextureCache::DeleteImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    ASSERT_MSG(!image.IsTracked(), "Image was not untracked");
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered), "Image was not unregistered");
    if (const ImageId twin_id = image.parked_twin) {
        image.parked_twin = {};
        ReclaimImage(twin_id);
    }

    // Remove any registered meta areas.
    const auto& meta_info = image.info.meta_info;
    if (meta_info.cmask_addr) {
        surface_metas.erase(meta_info.cmask_addr);
        meta_epoch.fetch_add(1, std::memory_order_relaxed); // sotc: DepthFastPath
    }
    if (meta_info.fmask_addr) {
        surface_metas.erase(meta_info.fmask_addr);
        meta_epoch.fetch_add(1, std::memory_order_relaxed); // sotc: DepthFastPath
    }
    if (meta_info.htile_addr) {
        surface_metas.erase(meta_info.htile_addr);
        meta_epoch.fetch_add(1, std::memory_order_relaxed); // sotc: DepthFastPath
    }

    {
        std::unique_lock lk{download_images_mutex};
        if (download_images.contains(image_id)) {
            download_images.erase(image_id);
        }
    }

    // Reclaim image and any image views it references.
    scheduler.DeferOperation([this, image_id] {
        Image& image = slot_images[image_id];
        for (auto& backing : image.backing_images) {
            for (const ImageViewId image_view_id : backing.image_view_ids) {
                slot_image_views.erase(image_view_id);
            }
        }
        slot_images.erase(image_id);
    });
}

} // namespace VideoCore
