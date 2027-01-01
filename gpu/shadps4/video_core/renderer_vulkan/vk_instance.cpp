// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <set>
#include <boost/container/static_vector.hpp>
#include <fmt/format.h>
#include <fmt/ranges.h>

#include "common/assert.h"
#include "common/debug.h"
#include "common/thread.h"
#include "common/types.h"
#include "core/emulator_settings.h"
#include "imgui/renderer/imgui_core.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_dlssg.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/sotc_crumbs.h"
#include "video_core/sotc_gpu_markers.h"
#include "video_core/sotc_stats.h"

#include <vk_mem_alloc.h>

namespace Vulkan {

namespace {

std::vector<vk::PhysicalDevice> EnumeratePhysicalDevices(vk::UniqueInstance& instance) {
    auto [devices_result, devices] = instance->enumeratePhysicalDevices();
    ASSERT_MSG(devices_result == vk::Result::eSuccess, "Failed to enumerate physical devices: {}",
               vk::to_string(devices_result));
    return std::move(devices);
}

std::vector<std::string> GetSupportedExtensions(vk::PhysicalDevice physical) {
    const auto [extensions_result, extensions] = physical.enumerateDeviceExtensionProperties();
    if (extensions_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Could not query supported extensions: {}",
                  vk::to_string(extensions_result));
        return {};
    }
    std::vector<std::string> supported_extensions;
    supported_extensions.reserve(extensions.size());
    for (const auto& extension : extensions) {
        supported_extensions.emplace_back(extension.extensionName.data());
    }
    return supported_extensions;
}

vk::FormatProperties3 GetFormatProperties(vk::PhysicalDevice physical, vk::Format format) {
    vk::FormatProperties3 properties3{};
    vk::FormatProperties2 properties2 = {
        .pNext = &properties3,
    };
    physical.getFormatProperties2(format, &properties2);
    return properties3;
}

std::unordered_map<vk::Format, vk::FormatProperties3> GetFormatProperties(
    vk::PhysicalDevice physical) {
    std::unordered_map<vk::Format, vk::FormatProperties3> format_properties;
    for (const auto& format_info : LiverpoolToVK::SurfaceFormats()) {
        const auto format = format_info.vk_format;
        if (!format_properties.contains(format)) {
            format_properties.emplace(format, GetFormatProperties(physical, format));
        }
    }
    for (const auto& format_info : LiverpoolToVK::DepthFormats()) {
        const auto format = format_info.vk_format;
        if (!format_properties.contains(format)) {
            format_properties.emplace(format, GetFormatProperties(physical, format));
        }
    }
    // Other miscellaneous formats, e.g. for color buffers, swizzles, or compatibility
    static constexpr std::array misc_formats = {
        vk::Format::eA2R10G10B10UnormPack32,
        vk::Format::eB8G8R8A8Unorm,
        vk::Format::eB8G8R8A8Srgb,
        vk::Format::eD24UnormS8Uint,
    };
    for (const auto& format : misc_formats) {
        if (!format_properties.contains(format)) {
            format_properties.emplace(format, GetFormatProperties(physical, format));
        }
    }
    return format_properties;
}

std::string GetReadableVersion(u32 version) {
    return fmt::format("{}.{}.{}", VK_VERSION_MAJOR(version), VK_VERSION_MINOR(version),
                       VK_VERSION_PATCH(version));
}

} // Anonymous namespace

Instance::Instance(bool enable_validation, bool enable_crash_diagnostic)
    : instance{CreateInstance(Frontend::WindowSystemType::Headless, enable_validation,
                              enable_crash_diagnostic)},
      physical_devices{EnumeratePhysicalDevices(instance)} {}

Instance::Instance(Frontend::WindowSDL& window, s32 physical_device_index,
                   bool enable_validation /*= false*/, bool enable_crash_diagnostic /*= false*/)
    : instance{CreateInstance(window.GetWindowInfo().type, enable_validation,
                              enable_crash_diagnostic)},
      physical_devices{EnumeratePhysicalDevices(instance)} {
    if (enable_validation) {
        debug_callback = CreateDebugCallback(*instance);
    }
    {
        // sotc: see object_names_enabled (vk_platform.h); an attached tool turns it on again in
        // CollectToolingInfo.
        const char* names = std::getenv("SOTC_VK_NAMES");
        object_names_enabled = enable_validation || enable_crash_diagnostic ||
                               EmulatorSettings.IsVkHostMarkersEnabled() ||
                               EmulatorSettings.IsVkGuestMarkersEnabled() ||
                               (names && names[0] == '1');
    }
    const std::size_t num_physical_devices = static_cast<u16>(physical_devices.size());
    ASSERT_MSG(num_physical_devices > 0, "No physical devices found");
    LOG_INFO(Render_Vulkan, "Found {} physical devices", num_physical_devices);

    // sotc: SOTC_GPU_VENDOR=<PCI vendor id, hex> picks the first device of that vendor
    // (8086 Intel, 10de NVIDIA, 1002 AMD); laptops enumerate their GPUs in no fixed order.
    if (const char* vendor = std::getenv("SOTC_GPU_VENDOR"); vendor && physical_device_index < 0) {
        const u32 id = static_cast<u32>(std::strtoul(vendor, nullptr, 16));
        for (size_t i = 0; i < num_physical_devices; ++i) {
            if (physical_devices[i].getProperties().vendorID == id) {
                physical_device_index = static_cast<s32>(i);
                break;
            }
        }
    }

    if (physical_device_index < 0) {
        std::vector<
            std::tuple<size_t, vk::PhysicalDeviceProperties2, vk::PhysicalDeviceMemoryProperties>>
            properties2{};
        for (auto const& physical : physical_devices) {
            properties2.emplace_back(properties2.size(), physical.getProperties2(),
                                     physical.getMemoryProperties());
        }
        std::sort(properties2.begin(), properties2.end(), [](const auto& left, const auto& right) {
            const vk::PhysicalDeviceProperties& left_prop = std::get<1>(left).properties;
            const vk::PhysicalDeviceProperties& right_prop = std::get<1>(right).properties;
            const bool left_supports_api = left_prop.apiVersion >= TargetVulkanApiVersion;
            const bool right_supports_api = right_prop.apiVersion >= TargetVulkanApiVersion;
            if (left_supports_api != right_supports_api) {
                return left_supports_api;
            }

            const bool left_is_discrete =
                left_prop.deviceType == vk::PhysicalDeviceType::eDiscreteGpu;
            const bool right_is_discrete =
                right_prop.deviceType == vk::PhysicalDeviceType::eDiscreteGpu;
            if (left_is_discrete != right_is_discrete) {
                return left_is_discrete;
            }

            // Software renderers advertise system memory as device local, so they
            // would win the memory comparison below against real hardware.
            const bool left_is_cpu = left_prop.deviceType == vk::PhysicalDeviceType::eCpu;
            const bool right_is_cpu = right_prop.deviceType == vk::PhysicalDeviceType::eCpu;
            if (left_is_cpu != right_is_cpu) {
                return right_is_cpu;
            }

            constexpr auto get_mem = [](const vk::PhysicalDeviceMemoryProperties& mem) -> size_t {
                size_t max = 0;
                for (u32 i = 0; i < mem.memoryHeapCount; i++) {
                    const vk::MemoryHeap& heap = mem.memoryHeaps[i];
                    if (heap.flags & vk::MemoryHeapFlagBits::eDeviceLocal && heap.size > max) {
                        max = heap.size;
                    }
                }
                return max;
            };
            size_t left_mem_size = get_mem(std::get<2>(left));
            size_t right_mem_size = get_mem(std::get<2>(right));
            return left_mem_size > right_mem_size;
        });
        physical_device = physical_devices[std::get<0>(properties2[0])];
    } else {
        ASSERT_MSG(physical_device_index < num_physical_devices,
                   "Invalid physical device index {} provided when only {} devices exist",
                   physical_device_index, num_physical_devices);

        physical_device = physical_devices[physical_device_index];
    }

    available_extensions = GetSupportedExtensions(physical_device);
    format_properties = GetFormatProperties(physical_device);
    properties = physical_device.getProperties();
    memory_properties = physical_device.getMemoryProperties();
    // sotc: direct memory access (the launcher's "full water reflections") drew stripes over
    // shadows and water on AMD (issues #57, #28; the players confirmed that turning it off fixes
    // them): off there unless BB_DIRECT_MEMORY_ACCESS asks for it. The same stripes on Intel Arc
    // (B580, issue #59: turning it off fixes them), so off there too.
    constexpr u32 VendorAmd = 0x1002;
    constexpr u32 VendorIntel = 0x8086;
    if (properties.vendorID == VendorAmd || properties.vendorID == VendorIntel) {
        EmulatorSettings.SetDirectMemoryAccessDefault(false);
    }
    // sotc: without shaderInt64 (Intel Iris Xe) the shaders avoid 64-bit integers where they can,
    // and direct memory access (64-bit page table lookups in every access) is off by default.
    if (!physical_device.getFeatures().shaderInt64) {
        EmulatorSettings.SetNoInt64(true);
        EmulatorSettings.SetDirectMemoryAccessDefault(false);
    }
    CollectDeviceParameters();
    // sotc: in the session log, so that issue reports show the GPU and driver (after
    // CollectDeviceParameters: the driver version decoding needs the driver id).
    std::fprintf(stderr, "GPU sparse: binding %d, residency buffer %d, non-resident strict %d\n",
                 int(physical_device.getFeatures().sparseBinding),
                 int(physical_device.getFeatures().sparseResidencyBuffer),
                 int(properties.sparseProperties.residencyNonResidentStrict));
    std::fprintf(stderr, "GPU: %s (vendor %04x, driver %s, Vulkan %u.%u)\n",
                 properties.deviceName.data(), properties.vendorID,
                 GetDriverVersionName().c_str(), VK_VERSION_MAJOR(properties.apiVersion),
                 VK_VERSION_MINOR(properties.apiVersion));
    ASSERT_MSG(properties.apiVersion >= TargetVulkanApiVersion,
               "Vulkan {}.{} is required, but only {}.{} is supported by device!",
               VK_VERSION_MAJOR(TargetVulkanApiVersion), VK_VERSION_MINOR(TargetVulkanApiVersion),
               VK_VERSION_MAJOR(properties.apiVersion), VK_VERSION_MINOR(properties.apiVersion));

    CreateDevice();
    CollectPhysicalMemoryInfo();
    CollectImageFormatInfo();
    CollectToolingInfo();
}

Instance::~Instance() {
    ImGui::Core::Shutdown(GetDevice());
    vmaDestroyAllocator(allocator);
}

std::string Instance::GetDriverVersionName() {
    // Extracted from
    // https://github.com/SaschaWillems/vulkan.gpuinfo.org/blob/5dddea46ea1120b0df14eef8f15ff8e318e35462/functions.php#L308-L314
    const u32 version = properties.driverVersion;
    if (driver_id == vk::DriverId::eNvidiaProprietary) {
        const u32 major = (version >> 22) & 0x3ff;
        const u32 minor = (version >> 14) & 0x0ff;
        const u32 secondary = (version >> 6) & 0x0ff;
        const u32 tertiary = version & 0x003f;
        return fmt::format("{}.{}.{}.{}", major, minor, secondary, tertiary);
    }
    if (driver_id == vk::DriverId::eIntelProprietaryWindows) {
        const u32 major = version >> 14;
        const u32 minor = version & 0x3fff;
        return fmt::format("{}.{}", major, minor);
    }
    return GetReadableVersion(version);
}

// sotc: what the user's log needs to explain a device lost without another run: video memory
// (the gauges behind the "SOTC VRAM" line of videoout/driver.cpp, refreshed by the texture cache
// collector at most 20 ms before), how long ago the game loaded an area, the last queue submits
// (sotc_crumbs.h). Nothing here calls the driver: what the driver reports per heap is
// SotcDeviceLostHeaps, after the device fault report.
static void SotcDeviceLostCrumbs() {
    const auto mib = [](u64 bytes) { return static_cast<unsigned long long>(bytes >> 20); };
    const auto get = [](const std::atomic<uint64_t>& v) {
        return static_cast<u64>(v.load(std::memory_order_relaxed));
    };
    const u64 now_ms = SotcCrumbs::NowMs();
    const u64 load_ms = SotcCrumbs::last_load_ms.load(std::memory_order_relaxed);
    std::fprintf(stderr, "SOTC device lost: reported by thread %s at %llu ms; ",
                 Common::GetCurrentThreadName().c_str(), static_cast<unsigned long long>(now_ms));
    if (load_ms != 0) {
        std::fprintf(stderr, "last save/area load %.1f s before\n",
                     static_cast<double>(now_ms - std::min(now_ms, load_ms)) / 1000.0);
    } else {
        std::fprintf(stderr, "no save/area load seen in this session\n");
    }
    std::fprintf(stderr,
                 "SOTC device lost: VRAM %llu/%llu MiB (VMA blocks %llu MiB holding %llu MiB, "
                 "buffer arenas %llu MiB in %llu allocations, images %llu MiB in %llu), host heaps "
                 "%llu MiB (VMA blocks %llu MiB), emergency collections %llu\n",
                 mib(get(SotcStats::vram_used)), mib(get(SotcStats::vram_budget)),
                 mib(get(SotcStats::vma_block_bytes)), mib(get(SotcStats::vma_allocation_bytes)),
                 mib(get(SotcStats::arena_bytes)),
                 static_cast<unsigned long long>(get(SotcStats::arena_allocs)),
                 mib(get(SotcStats::image_bytes)),
                 static_cast<unsigned long long>(get(SotcStats::image_count)),
                 mib(get(SotcStats::host_heap_usage)), mib(get(SotcStats::host_vma_block_bytes)),
                 static_cast<unsigned long long>(get(SotcStats::vram_emergency)));
    SotcCrumbs::submits.Dump("graphics queue");
    if (SotcCrumbs::cull_submits.count.load(std::memory_order_relaxed) != 0) {
        SotcCrumbs::cull_submits.Dump("cull queue");
    }
    std::fflush(stderr);
}

// sotc: what the driver reports per heap now. It must run after the "Vulkan device lost" line and
// the VK_EXT_device_fault report, on every return path of ReportDeviceFault: the query calls the
// driver (VMA refreshes its budgets with vkGetPhysicalDeviceMemoryProperties2), and a stall or a
// fault in it on a lost device must not keep that report out of the log.
static void SotcDeviceLostHeaps(const Instance& instance) {
    const auto mib = [](u64 bytes) { return static_cast<unsigned long long>(bytes >> 20); };
    std::fflush(nullptr); // everything before it is written, whatever the query does
    if (const VmaAllocator allocator = instance.GetAllocator()) {
        VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
        vmaGetHeapBudgets(allocator, budgets);
        const auto& properties = instance.GetMemoryProperties();
        for (u32 heap = 0; heap < properties.memoryHeapCount; ++heap) {
            const bool local = static_cast<bool>(properties.memoryHeaps[heap].flags &
                                                 vk::MemoryHeapFlagBits::eDeviceLocal);
            std::fprintf(stderr,
                         "SOTC device lost: heap %u (%s, %llu MiB): usage %llu / budget %llu MiB; "
                         "VMA blocks %llu MiB in %u, holding %llu MiB in %u allocations\n",
                         heap, local ? "device-local" : "host",
                         mib(properties.memoryHeaps[heap].size), mib(budgets[heap].usage),
                         mib(budgets[heap].budget), mib(budgets[heap].statistics.blockBytes),
                         static_cast<unsigned>(budgets[heap].statistics.blockCount),
                         mib(budgets[heap].statistics.allocationBytes),
                         static_cast<unsigned>(budgets[heap].statistics.allocationCount));
        }
        std::fflush(stderr);
    }
}

void Instance::ReportDeviceFault() const {
    // sotc: several threads see the loss at once (submit, wait, present), and each caller stops
    // the process right after this returns: the first one reports, the others (and a re-entry of
    // the same thread) wait for it, at most 5 s, so its lines are not cut short, and add nothing.
    // SOTC_CRUMBS=0: as before (no guard, no block).
    static std::atomic<int> report_state{0}; // 0: none, 1: reporting, 2: done
    // sotc: the heap lines are printed here, when the first reporter leaves by any return below
    // (after the device fault report, see SotcDeviceLostHeaps), and before the waiting threads
    // are let go.
    struct ReportDone {
        bool armed;
        const Instance* instance;
        ~ReportDone() {
            if (armed) {
                SotcDeviceLostHeaps(*instance);
                report_state.store(2, std::memory_order_release);
            }
        }
    } report_done{SotcCrumbs::kOn, this};
    if (SotcCrumbs::kOn) {
        int expected = 0;
        if (!report_state.compare_exchange_strong(expected, 1)) {
            report_done.armed = false;
            for (int i = 0; i < 500 && report_state.load(std::memory_order_acquire) != 2; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds{10});
            }
            return;
        }
        SotcDeviceLostCrumbs();
    }
    SotcGpuMarkers::Dump(); // sotc: the draw the GPU hung in (SOTC_GPU_MARKERS)
    if (!SotcGpuMarkers::On()) {
        SotcIndirectArgs::Dump(0, 0); // sotc: SOTC_INDIRECT_ARGS without markers
    }
    LOG_CRITICAL(Render_Vulkan, "Vulkan device lost");
    if (!device_fault) {
        LOG_CRITICAL(Render_Vulkan, "VK_EXT_device_fault unavailable, no fault details");
        return;
    }
    const auto get_fault_info = reinterpret_cast<PFN_vkGetDeviceFaultInfoEXT>(
        VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr(*device, "vkGetDeviceFaultInfoEXT"));
    if (!get_fault_info) {
        return;
    }
    VkDeviceFaultCountsEXT counts{.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
    if (get_fault_info(*device, &counts, nullptr) != VK_SUCCESS) {
        LOG_CRITICAL(Render_Vulkan, "vkGetDeviceFaultInfoEXT (counts) failed");
        return;
    }
    std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
    std::vector<VkDeviceFaultVendorInfoEXT> vendor(counts.vendorInfoCount);
    std::vector<u8> vendor_binary(counts.vendorBinarySize);
    VkDeviceFaultInfoEXT info{
        .sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT,
        .pAddressInfos = addresses.data(),
        .pVendorInfos = vendor.data(),
        .pVendorBinaryData = vendor_binary.empty() ? nullptr : vendor_binary.data(),
    };
    if (get_fault_info(*device, &counts, &info) != VK_SUCCESS) {
        LOG_CRITICAL(Render_Vulkan, "vkGetDeviceFaultInfoEXT failed");
        return;
    }
    LOG_CRITICAL(Render_Vulkan, "Device fault: {}", info.description);
    for (const auto& a : addresses) {
        LOG_CRITICAL(Render_Vulkan, "  address type={} address={:#x} precision={:#x}",
                     vk::to_string(static_cast<vk::DeviceFaultAddressTypeEXT>(a.addressType)),
                     a.reportedAddress, a.addressPrecision);
    }
    for (const auto& v : vendor) {
        LOG_CRITICAL(Render_Vulkan, "  vendor: {} code={:#x} data={:#x}", v.description,
                     v.vendorFaultCode, v.vendorFaultData);
    }
}

bool Instance::CreateDevice() {
    const vk::StructureChain feature_chain = physical_device.getFeatures2<
        vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceVulkan11Features,
        vk::PhysicalDeviceVulkan12Features, vk::PhysicalDeviceVulkan13Features,
        vk::PhysicalDeviceRobustness2FeaturesEXT,
        vk::PhysicalDeviceExtendedDynamicState3FeaturesEXT,
        vk::PhysicalDevicePrimitiveTopologyListRestartFeaturesEXT,
        vk::PhysicalDeviceShaderAtomicFloat2FeaturesEXT,
        vk::PhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR,
        vk::PhysicalDeviceImage2DViewOf3DFeaturesEXT, vk::PhysicalDeviceShaderClockFeaturesKHR,
        vk::PhysicalDeviceFaultFeaturesEXT>();
    features = feature_chain.get().features;

    const vk::StructureChain properties_chain = physical_device.getProperties2<
        vk::PhysicalDeviceProperties2, vk::PhysicalDeviceVulkan11Properties,
        vk::PhysicalDeviceVulkan12Properties, vk::PhysicalDeviceVulkan13Properties,
        vk::PhysicalDevicePushDescriptorPropertiesKHR>();
    vk11_props = properties_chain.get<vk::PhysicalDeviceVulkan11Properties>();
    vk12_props = properties_chain.get<vk::PhysicalDeviceVulkan12Properties>();
    vk13_props = properties_chain.get<vk::PhysicalDeviceVulkan13Properties>();
    push_descriptor_props = properties_chain.get<vk::PhysicalDevicePushDescriptorPropertiesKHR>();
    LOG_INFO(Render_Vulkan, "Physical device subgroup size {}", vk11_props.subgroupSize);
    // sotc: in the session log; the wave64 lowering depends on it.
    std::fprintf(stderr, "GPU subgroups: size %u, min %u, max %u, required stages %#x\n",
                 vk11_props.subgroupSize, vk13_props.minSubgroupSize, vk13_props.maxSubgroupSize,
                 u32(vk13_props.requiredSubgroupSizeStages));

    if (available_extensions.empty()) {
        LOG_CRITICAL(Render_Vulkan, "No extensions supported by device.");
        return false;
    }

    boost::container::static_vector<const char*, 48> enabled_extensions;
    const auto add_extension = [&](std::string_view extension) -> bool {
        const auto result =
            std::find_if(available_extensions.begin(), available_extensions.end(),
                         [&](const std::string& name) { return name == extension; });

        if (result != available_extensions.end()) {
            LOG_INFO(Render_Vulkan, "Enabling extension: {}", extension);
            enabled_extensions.push_back(extension.data());
            return true;
        }

        LOG_WARNING(Render_Vulkan, "Extension {} unavailable.", extension);
        return false;
    };

    // Required
    ASSERT_MSG(add_extension(VK_KHR_SWAPCHAIN_EXTENSION_NAME),
               "Required Vulkan extension unavailable: {}", VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    ASSERT_MSG(add_extension(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME),
               "Required Vulkan extension unavailable: {}", VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
    ASSERT_MSG(add_extension(VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME),
               "Required Vulkan extension unavailable: {}",
               VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
    ASSERT_MSG(add_extension(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME),
               "Required Vulkan extension unavailable: {}", VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);

    const auto robustness2_features = feature_chain.get<vk::PhysicalDeviceRobustness2FeaturesEXT>();
    ASSERT_MSG(robustness2_features.robustBufferAccess2,
               "Required Vulkan feature unavailable: robustBufferAccess2");
    ASSERT_MSG(robustness2_features.robustImageAccess2,
               "Required Vulkan feature unavailable: robustImageAccess2");
    ASSERT_MSG(robustness2_features.nullDescriptor,
               "Required Vulkan feature unavailable: nullDescriptor");

    // Optional
    maintenance_5 = add_extension(VK_KHR_MAINTENANCE_5_EXTENSION_NAME);
    maintenance_8 = add_extension(VK_KHR_MAINTENANCE_8_EXTENSION_NAME);
    // sotc: the game's memory imported for the GPU in place (SOTC_PC_MEMORY=1,
    // docs/sotc/MODELO-MEMORIA-PC.md); asked for only then.
    if (const char* v = std::getenv("SOTC_PC_MEMORY"); v && v[0] == '1') {
        external_memory_host = add_extension(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
    }
    attachment_feedback_loop = add_extension(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME);
    if (attachment_feedback_loop) {
        attachment_feedback_loop =
            add_extension(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_EXTENSION_NAME);
        if (!attachment_feedback_loop) {
            // We want both extensions so remove the first if the second isn't available
            enabled_extensions.pop_back();
        }
    }
    depth_range_unrestricted = add_extension(VK_EXT_DEPTH_RANGE_UNRESTRICTED_EXTENSION_NAME);
    dynamic_state_3 = add_extension(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
    if (dynamic_state_3) {
        dynamic_state_3_features =
            feature_chain.get<vk::PhysicalDeviceExtendedDynamicState3FeaturesEXT>();
        LOG_INFO(Render_Vulkan, "- extendedDynamicState3ColorWriteMask: {}",
                 dynamic_state_3_features.extendedDynamicState3ColorWriteMask);
    }
    custom_border_color = add_extension(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
    depth_clip_control = add_extension(VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME);
    depth_clip_enable = add_extension(VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME);
    // sotc: SOTC_NO_VIDS=1 (test switch) acts as if the GPU had no
    // VK_EXT_vertex_input_dynamic_state, as older AMD drivers (RX 570 on 2.0.279): the vertex
    // inputs are then baked into each pipeline and their formats are part of the pipeline key.
    // The extension is not enabled on the device either. The shader cache of such a run goes to
    // a folder of its own (cache_storage.cpp, ShaderTestTag).
    static const bool no_vids = [] {
        const char* v = std::getenv("SOTC_NO_VIDS");
        return v && v[0] == '1';
    }();
    if (no_vids) {
        std::fprintf(stderr, "GPU: VK_EXT_vertex_input_dynamic_state not used (SOTC_NO_VIDS=1)\n");
    }
    vertex_input_dynamic_state =
        !no_vids && add_extension(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME);
    if (!vertex_input_dynamic_state) {
        // sotc: in the session log (the "Extension ... unavailable" line above is in the
        // emulator log only): pipeline building and the pipeline key depend on it.
        std::fprintf(stderr, "GPU: no dynamic vertex input: vertex layouts are part of the "
                             "pipelines\n");
    }
    // Games excessively leave restart enabled with lists when it isn't actually needed, and it
    // slows down KosmicKrisp due to unrolling. Revisit if KosmicKrisp moves this to mesh shaders.
    list_restart = driver_id != kDriverIdKosmicKrisp &&
                   add_extension(VK_EXT_PRIMITIVE_TOPOLOGY_LIST_RESTART_EXTENSION_NAME);
    if (list_restart) {
        list_restart_features =
            feature_chain.get<vk::PhysicalDevicePrimitiveTopologyListRestartFeaturesEXT>();
        LOG_INFO(Render_Vulkan, "- primitiveTopologyListRestart: {}",
                 list_restart_features.primitiveTopologyListRestart);
        LOG_INFO(Render_Vulkan, "- primitiveTopologyPatchListRestart: {}",
                 list_restart_features.primitiveTopologyPatchListRestart);
    }
    amd_shader_explicit_vertex_parameter =
        add_extension(VK_AMD_SHADER_EXPLICIT_VERTEX_PARAMETER_EXTENSION_NAME);
    if (!amd_shader_explicit_vertex_parameter) {
        fragment_shader_barycentric =
            add_extension(VK_KHR_FRAGMENT_SHADER_BARYCENTRIC_EXTENSION_NAME);
    }
    provoking_vertex = add_extension(VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME);
    shader_stencil_export = add_extension(VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME);
    image_load_store_lod = add_extension(VK_AMD_SHADER_IMAGE_LOAD_STORE_LOD_EXTENSION_NAME);
    amd_gcn_shader = add_extension(VK_AMD_GCN_SHADER_EXTENSION_NAME);
    amd_shader_trinary_minmax = add_extension(VK_AMD_SHADER_TRINARY_MINMAX_EXTENSION_NAME);
    nv_framebuffer_mixed_samples = add_extension(VK_NV_FRAMEBUFFER_MIXED_SAMPLES_EXTENSION_NAME);
    amd_mixed_attachment_samples = add_extension(VK_AMD_MIXED_ATTACHMENT_SAMPLES_EXTENSION_NAME);
    shader_atomic_float = add_extension(VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME);
    shader_atomic_float2 = add_extension(VK_EXT_SHADER_ATOMIC_FLOAT_2_EXTENSION_NAME);
    if (shader_atomic_float2) {
        shader_atomic_float2_features =
            feature_chain.get<vk::PhysicalDeviceShaderAtomicFloat2FeaturesEXT>();
        LOG_INFO(Render_Vulkan, "- shaderBufferFloat32AtomicMinMax: {}",
                 shader_atomic_float2_features.shaderBufferFloat32AtomicMinMax);
        LOG_INFO(Render_Vulkan, "- shaderImageFloat32AtomicMinMax: {}",
                 shader_atomic_float2_features.shaderImageFloat32AtomicMinMax);
    }
    workgroup_memory_explicit_layout =
        add_extension(VK_KHR_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_EXTENSION_NAME);
    if (workgroup_memory_explicit_layout) {
        workgroup_memory_explicit_layout_features =
            feature_chain.get<vk::PhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR>();
        LOG_INFO(Render_Vulkan, "- workgroupMemoryExplicitLayout: {}",
                 workgroup_memory_explicit_layout_features.workgroupMemoryExplicitLayout);
        LOG_INFO(Render_Vulkan, "- workgroupMemoryExplicitLayoutScalarBlockLayout: {}",
                 workgroup_memory_explicit_layout_features
                     .workgroupMemoryExplicitLayoutScalarBlockLayout);
        LOG_INFO(
            Render_Vulkan, "- workgroupMemoryExplicitLayout16BitAccess: {}",
            workgroup_memory_explicit_layout_features.workgroupMemoryExplicitLayout16BitAccess);
    }
    image_2d_view_of_3d = add_extension(VK_EXT_IMAGE_2D_VIEW_OF_3D_EXTENSION_NAME);
    if (image_2d_view_of_3d) {
        image_2d_view_of_3d_features =
            feature_chain.get<vk::PhysicalDeviceImage2DViewOf3DFeaturesEXT>();
        LOG_INFO(Render_Vulkan, "- image2DViewOf3D: {}",
                 image_2d_view_of_3d_features.image2DViewOf3D);
        LOG_INFO(Render_Vulkan, "- sampler2DViewOf3D: {}",
                 image_2d_view_of_3d_features.sampler2DViewOf3D);
    }
    image_view_min_lod = add_extension(VK_EXT_IMAGE_VIEW_MIN_LOD_EXTENSION_NAME);
    supports_memory_budget = add_extension(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    shader_clock = add_extension(VK_KHR_SHADER_CLOCK_EXTENSION_NAME);
    if (shader_clock) {
        shader_clock_features = feature_chain.get<vk::PhysicalDeviceShaderClockFeaturesKHR>();
        LOG_INFO(Render_Vulkan, "- shaderSubgroupClock: {}",
                 shader_clock_features.shaderSubgroupClock);
    }
    const bool calibrated_timestamps =
        TRACY_GPU_ENABLED ? add_extension(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) : false;
    // Device fault reporting: lets us print the faulting address/type after a device loss.
    device_fault = add_extension(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
    if (device_fault) {
        const auto fault_features = feature_chain.get<vk::PhysicalDeviceFaultFeaturesEXT>();
        device_fault = fault_features.deviceFault;
        device_fault_vendor_binary = fault_features.deviceFaultVendorBinary;
    }
    // sotc: GPU markers per draw for the device-lost report (sotc_gpu_markers.h): AMD GCN
    // or AMD without VK_EXT_device_fault, or SOTC_GPU_MARKERS=1 on any card with the extension.
    amd_buffer_marker = SotcGpuMarkers::Wanted(GetVendorID(), device_fault,
                                               vk13_props.minSubgroupSize) &&
                        add_extension(VK_AMD_BUFFER_MARKER_EXTENSION_NAME);

    const auto family_properties = physical_device.getQueueFamilyProperties();
    if (family_properties.empty()) {
        LOG_CRITICAL(Render_Vulkan, "Physical device reported no queues.");
        return false;
    }

    bool graphics_queue_found = false;
    for (std::size_t i = 0; i < family_properties.size(); i++) {
        const u32 index = static_cast<u32>(i);
        if (family_properties[i].queueFlags & vk::QueueFlagBits::eGraphics) {
            queue_family_index = index;
            graphics_queue_found = true;
        }
    }

    if (!graphics_queue_found) {
        LOG_CRITICAL(Render_Vulkan, "Unable to find graphics and/or present queues.");
        return false;
    }

    // sotc: present from the shared graphics queue, like nearly every game: RTSS and friends hook
    // vkQueuePresentKHR and draw their overlay assuming exactly that (a second queue makes RTSS
    // flicker). The ~11 s cadence hitch (NVIDIA blocking present up to ~140 ms) is bridged by the
    // deeper swapchain alone (vk_swapchain.cpp), verified with RTSS on the shared queue.
    // SOTC_PRESENT_QUEUE: default/0 = shared, 1 = same-family second queue (blocks nobody, but
    // external overlays flicker), 2 = present from a non-graphics family (own HW engine) — NVIDIA
    // advertises its compute family but loses the device within seconds under load (driver 617.42,
    // RTX 5090), so never the default.
    const u32 family_queue_count = family_properties[queue_family_index].queueCount;
    const char* pq = std::getenv("SOTC_PRESENT_QUEUE");
    present_queue_family = queue_family_index;
    dedicated_present_queue = false;
    if (pq && (pq[0] == '1' || pq[0] == '2')) {
        if (pq[0] == '2') {
            for (std::size_t i = 0; i < family_properties.size(); i++) {
                const u32 index = static_cast<u32>(i);
                if (index != queue_family_index &&
                    QueueFamilyCanPresent(physical_device, index, queue_family_index)) {
                    present_queue_family = index;
                    dedicated_present_queue = true;
                    break;
                }
            }
        }
        if (!dedicated_present_queue && family_queue_count >= 2) {
            dedicated_present_queue = true; // second queue in the graphics family
        }
    }
    const bool cross_family = present_queue_family != queue_family_index;
    // sotc: SOTC_CULL_QUEUE=1: one more queue of the graphics family for the visibility (cull)
    // dispatches (sotc_cull_queue.h). Off: the queues are created exactly as before.
    // SOTC_CULL_QUEUE_PRIORITY=1 gives it a higher priority than the others (they drop to 0.5).
    const u32 graphics_family_queues = !cross_family && dedicated_present_queue ? 2u : 1u;
    {
        const char* cq = std::getenv("SOTC_CULL_QUEUE");
        cull_queue_index = 0;
        if (cq && cq[0] != '0') {
            if (family_queue_count > graphics_family_queues) {
                cull_queue_index = graphics_family_queues;
            } else {
                std::fprintf(stderr, "SOTC CULL QUEUE: the graphics family has %u queues, none "
                                     "left: off\n", family_queue_count);
            }
        }
    }
    const bool cull_priority = [] {
        const char* v = std::getenv("SOTC_CULL_QUEUE_PRIORITY");
        return v && v[0] != '0';
    }();
    const std::array<float, 3> queue_priorities = {
        cull_queue_index && cull_priority ? 0.5f : 1.0f,
        cull_queue_index && cull_priority ? 0.5f : 1.0f, 1.0f};
    const std::array<float, 3> cull_family_priorities = [&] {
        std::array<float, 3> p = queue_priorities;
        if (cull_queue_index) {
            p[cull_queue_index] = 1.0f;
        }
        return p;
    }();
    const std::array queue_infos = {
        vk::DeviceQueueCreateInfo{
            .queueFamilyIndex = queue_family_index,
            .queueCount = graphics_family_queues + (cull_queue_index ? 1u : 0u),
            .pQueuePriorities = cull_family_priorities.data(),
        },
        vk::DeviceQueueCreateInfo{
            .queueFamilyIndex = present_queue_family,
            .queueCount = 1u,
            .pQueuePriorities = queue_priorities.data(),
        },
    };

    const auto vk11_features = feature_chain.get<vk::PhysicalDeviceVulkan11Features>();
    vk12_features = feature_chain.get<vk::PhysicalDeviceVulkan12Features>();
    vk13_features = feature_chain.get<vk::PhysicalDeviceVulkan13Features>();
    vk::StructureChain device_chain = {
        vk::DeviceCreateInfo{
            .queueCreateInfoCount = cross_family ? 2u : 1u,
            .pQueueCreateInfos = queue_infos.data(),
            .enabledExtensionCount = static_cast<u32>(enabled_extensions.size()),
            .ppEnabledExtensionNames = enabled_extensions.data(),
        },
        vk::PhysicalDeviceFeatures2{
            .features{
                .robustBufferAccess = features.robustBufferAccess,
                .imageCubeArray = features.imageCubeArray,
                .independentBlend = features.independentBlend,
                .geometryShader = features.geometryShader,
                .tessellationShader = features.tessellationShader,
                .sampleRateShading = features.sampleRateShading,
                .dualSrcBlend = features.dualSrcBlend,
                .logicOp = features.logicOp,
                .multiDrawIndirect = features.multiDrawIndirect,
                .depthClamp = features.depthClamp,
                .depthBiasClamp = features.depthBiasClamp,
                .fillModeNonSolid = features.fillModeNonSolid,
                .depthBounds = features.depthBounds,
                .wideLines = features.wideLines,
                .multiViewport = features.multiViewport,
                .samplerAnisotropy = features.samplerAnisotropy,
                .vertexPipelineStoresAndAtomics = features.vertexPipelineStoresAndAtomics,
                .fragmentStoresAndAtomics = features.fragmentStoresAndAtomics,
                .shaderImageGatherExtended = features.shaderImageGatherExtended,
                .shaderStorageImageExtendedFormats = features.shaderStorageImageExtendedFormats,
                .shaderStorageImageMultisample = features.shaderStorageImageMultisample,
                // sotc: FSR 3 frame generation (vk_fsrfg.cpp) writes untyped storage images.
                .shaderStorageImageReadWithoutFormat = features.shaderStorageImageReadWithoutFormat,
                .shaderStorageImageWriteWithoutFormat = features.shaderStorageImageWriteWithoutFormat,
                // Descriptor arrays of dynamic_tsharp_array_size (shader_recompiler/info.cpp)
                .shaderSampledImageArrayDynamicIndexing =
                    features.shaderSampledImageArrayDynamicIndexing,
                .shaderClipDistance = features.shaderClipDistance,
                .shaderFloat64 = features.shaderFloat64,
                .shaderInt64 = features.shaderInt64,
                .shaderInt16 = features.shaderInt16,
                .sparseBinding = features.sparseBinding,
                .sparseResidencyBuffer = features.sparseResidencyBuffer,
            },
        },
        vk::PhysicalDeviceVulkan11Features{
            .storageBuffer16BitAccess = vk11_features.storageBuffer16BitAccess,
            .shaderDrawParameters = vk11_features.shaderDrawParameters,
        },
        vk::PhysicalDeviceVulkan12Features{
            .samplerMirrorClampToEdge = vk12_features.samplerMirrorClampToEdge,
            .drawIndirectCount = vk12_features.drawIndirectCount,
            .storageBuffer8BitAccess = vk12_features.storageBuffer8BitAccess,
            .shaderBufferInt64Atomics = vk12_features.shaderBufferInt64Atomics,
            .shaderSharedInt64Atomics = vk12_features.shaderSharedInt64Atomics,
            .shaderFloat16 = vk12_features.shaderFloat16,
            .shaderInt8 = vk12_features.shaderInt8,
            .scalarBlockLayout = vk12_features.scalarBlockLayout,
            .uniformBufferStandardLayout = vk12_features.uniformBufferStandardLayout,
            .separateDepthStencilLayouts = vk12_features.separateDepthStencilLayouts,
            .hostQueryReset = vk12_features.hostQueryReset,
            .timelineSemaphore = vk12_features.timelineSemaphore,
            .bufferDeviceAddress = vk12_features.bufferDeviceAddress,
            .shaderOutputLayer = vk12_features.shaderOutputLayer,
        },
        vk::PhysicalDeviceVulkan13Features{
            .robustImageAccess = vk13_features.robustImageAccess,
            .shaderDemoteToHelperInvocation = vk13_features.shaderDemoteToHelperInvocation,
            .subgroupSizeControl = vk13_features.subgroupSizeControl,
            .synchronization2 = vk13_features.synchronization2,
            .dynamicRendering = vk13_features.dynamicRendering,
            .maintenance4 = vk13_features.maintenance4,
        },
        // Extensions
        vk::PhysicalDeviceCustomBorderColorFeaturesEXT{
            .customBorderColors = true,
            .customBorderColorWithoutFormat = true,
        },
        vk::PhysicalDeviceExtendedDynamicState3FeaturesEXT{
            .extendedDynamicState3ColorWriteMask =
                dynamic_state_3_features.extendedDynamicState3ColorWriteMask,
        },
        vk::PhysicalDeviceDepthClipControlFeaturesEXT{
            .depthClipControl = true,
        },
        vk::PhysicalDeviceDepthClipEnableFeaturesEXT{
            .depthClipEnable = true,
        },
        vk::PhysicalDeviceRobustness2FeaturesEXT{
            .robustBufferAccess2 = true,
            .robustImageAccess2 = true,
            .nullDescriptor = true,
        },
        vk::PhysicalDeviceVertexInputDynamicStateFeaturesEXT{
            .vertexInputDynamicState = true,
        },
        vk::PhysicalDevicePrimitiveTopologyListRestartFeaturesEXT{
            .primitiveTopologyListRestart = list_restart_features.primitiveTopologyListRestart,
            .primitiveTopologyPatchListRestart =
                list_restart_features.primitiveTopologyPatchListRestart,
        },
        vk::PhysicalDeviceFragmentShaderBarycentricFeaturesKHR{
            .fragmentShaderBarycentric = true,
        },
        vk::PhysicalDeviceProvokingVertexFeaturesEXT{
            .provokingVertexLast = true,
        },
        vk::PhysicalDeviceVertexAttributeDivisorFeatures{
            .vertexAttributeInstanceRateDivisor = true,
        },
        vk::PhysicalDeviceMaintenance5FeaturesKHR{
            .maintenance5 = true,
        },
        vk::PhysicalDeviceMaintenance8FeaturesKHR{
            .maintenance8 = true,
        },
        vk::PhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT{
            .attachmentFeedbackLoopLayout = true,
        },
        vk::PhysicalDeviceAttachmentFeedbackLoopDynamicStateFeaturesEXT{
            .attachmentFeedbackLoopDynamicState = true,
        },
        vk::PhysicalDeviceShaderAtomicFloat2FeaturesEXT{
            .shaderBufferFloat32AtomicMinMax =
                shader_atomic_float2_features.shaderBufferFloat32AtomicMinMax,
            .shaderImageFloat32AtomicMinMax =
                shader_atomic_float2_features.shaderImageFloat32AtomicMinMax,
        },
        vk::PhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR{
            .workgroupMemoryExplicitLayout =
                workgroup_memory_explicit_layout_features.workgroupMemoryExplicitLayout,
            .workgroupMemoryExplicitLayoutScalarBlockLayout =
                workgroup_memory_explicit_layout_features
                    .workgroupMemoryExplicitLayoutScalarBlockLayout,
            .workgroupMemoryExplicitLayout16BitAccess =
                workgroup_memory_explicit_layout_features.workgroupMemoryExplicitLayout16BitAccess,
        },
        vk::PhysicalDeviceImage2DViewOf3DFeaturesEXT{
            .image2DViewOf3D = image_2d_view_of_3d_features.image2DViewOf3D,
            .sampler2DViewOf3D = image_2d_view_of_3d_features.sampler2DViewOf3D,
        },
        vk::PhysicalDeviceImageViewMinLodFeaturesEXT{
            .minLod = true,
        },
        vk::PhysicalDeviceShaderClockFeaturesKHR{
            .shaderSubgroupClock = shader_clock_features.shaderSubgroupClock,
        },
    };

    if (!custom_border_color) {
        device_chain.unlink<vk::PhysicalDeviceCustomBorderColorFeaturesEXT>();
    }
    if (!dynamic_state_3) {
        device_chain.unlink<vk::PhysicalDeviceExtendedDynamicState3FeaturesEXT>();
    }
    if (!depth_clip_control) {
        device_chain.unlink<vk::PhysicalDeviceDepthClipControlFeaturesEXT>();
    }
    if (!depth_clip_enable) {
        device_chain.unlink<vk::PhysicalDeviceDepthClipEnableFeaturesEXT>();
    }
    if (!vertex_input_dynamic_state) {
        device_chain.unlink<vk::PhysicalDeviceVertexInputDynamicStateFeaturesEXT>();
    }
    if (!list_restart) {
        device_chain.unlink<vk::PhysicalDevicePrimitiveTopologyListRestartFeaturesEXT>();
    }
    if (!fragment_shader_barycentric) {
        device_chain.unlink<vk::PhysicalDeviceFragmentShaderBarycentricFeaturesKHR>();
    }
    if (!provoking_vertex) {
        device_chain.unlink<vk::PhysicalDeviceProvokingVertexFeaturesEXT>();
    }
    if (!maintenance_5) {
        device_chain.unlink<vk::PhysicalDeviceMaintenance5FeaturesKHR>();
    }
    if (!maintenance_8) {
        device_chain.unlink<vk::PhysicalDeviceMaintenance8FeaturesKHR>();
    }
    if (!attachment_feedback_loop) {
        device_chain.unlink<vk::PhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT>();
        device_chain.unlink<vk::PhysicalDeviceAttachmentFeedbackLoopDynamicStateFeaturesEXT>();
    }
    if (!shader_atomic_float2) {
        device_chain.unlink<vk::PhysicalDeviceShaderAtomicFloat2FeaturesEXT>();
    }
    if (!workgroup_memory_explicit_layout) {
        device_chain.unlink<vk::PhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR>();
    }
    if (!image_2d_view_of_3d) {
        device_chain.unlink<vk::PhysicalDeviceImage2DViewOf3DFeaturesEXT>();
    }
    if (!image_view_min_lod) {
        device_chain.unlink<vk::PhysicalDeviceImageViewMinLodFeaturesEXT>();
    }
    if (!shader_clock) {
        device_chain.unlink<vk::PhysicalDeviceShaderClockFeaturesKHR>();
    }

    // Chained by hand to keep the large StructureChain above untouched.
    vk::PhysicalDeviceFaultFeaturesEXT fault_features{
        .deviceFault = vk::True,
        .deviceFaultVendorBinary = device_fault_vendor_binary ? vk::True : vk::False,
    };
    if (device_fault) {
        auto& features2 = device_chain.get<vk::PhysicalDeviceFeatures2>();
        fault_features.pNext = features2.pNext;
        features2.pNext = &fault_features;
    }

    auto [device_result, dev] = physical_device.createDeviceUnique(device_chain.get());
    if (device_result != vk::Result::eSuccess) {
        LOG_CRITICAL(Render_Vulkan, "Failed to create device: {}", vk::to_string(device_result));
        return false;
    }
    device = std::move(dev);

    VULKAN_HPP_DEFAULT_DISPATCHER.init(*device);

    graphics_queue = device->getQueue(queue_family_index, 0);
    present_queue = device->getQueue(
        present_queue_family,
        dedicated_present_queue && present_queue_family == queue_family_index ? 1 : 0);
    std::fprintf(stderr, "GPU present queue: %s (family %u, graphics family %u)\n",
                 present_queue_family != queue_family_index ? "own family"
                 : dedicated_present_queue                  ? "second graphics-family queue"
                                                            : "shared with graphics",
                 present_queue_family, queue_family_index);
    if (cull_queue_index) {
        cull_queue = device->getQueue(queue_family_index, cull_queue_index);
        std::fprintf(stderr, "SOTC CULL QUEUE: queue %u of graphics family %u%s\n",
                     cull_queue_index, queue_family_index,
                     cull_priority ? ", higher priority" : "");
    }

    if (calibrated_timestamps) {
        const auto [time_domains_result, time_domains] =
            physical_device.getCalibrateableTimeDomainsEXT();
        if (time_domains_result == vk::Result::eSuccess) {
#if _WIN64
            const bool has_host_time_domain =
                std::find(time_domains.cbegin(), time_domains.cend(),
                          vk::TimeDomainEXT::eQueryPerformanceCounter) != time_domains.cend();
#elif __linux__
            const bool has_host_time_domain =
                std::find(time_domains.cbegin(), time_domains.cend(),
                          vk::TimeDomainEXT::eClockMonotonicRaw) != time_domains.cend();
#else
            // Tracy limitation means only Windows and Linux can use host time domain.
            // https://github.com/shadps4-emu/tracy/blob/c6d779d78508514102fbe1b8eb28bda10d95bb2a/public/tracy/TracyVulkan.hpp#L384-L389
            const bool has_host_time_domain = false;
#endif
            if (has_host_time_domain) {
                static constexpr std::string_view context_name{"vk_rasterizer"};
                profiler_context = TracyVkContextHostCalibrated(
                    *instance, physical_device, *device,
                    VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr,
                    VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr);
                TracyVkContextName(profiler_context, context_name.data(), context_name.size());
            }
        } else {
            LOG_WARNING(Render_Vulkan, "Could not query calibrated time domains for profiling: {}",
                        vk::to_string(time_domains_result));
        }
    }

    CreateAllocator();
    CreateGpuMarkers(); // sotc: SOTC_GPU_MARKERS
    Dlssg::OnDeviceCreated(*this); // sotc: DLSS Frame Generation (SOTC_DLSSG=1)
    return true;
}

// sotc: the buffer the GPU writes its markers to (sotc_gpu_markers.h): 8 bytes of host-visible,
// coherent memory, mapped for good, so the report reads it after a device loss without calling
// the driver.
void Instance::CreateGpuMarkers() {
    if (!amd_buffer_marker) {
        return;
    }
    const VkBufferCreateInfo buffer_info = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = 256,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    const VmaAllocationCreateInfo alloc_info = {
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
                 VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
        .requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
    };
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(allocator, &buffer_info, &alloc_info, &buffer, &allocation, &info) !=
            VK_SUCCESS ||
        !info.pMappedData) {
        std::fprintf(stderr, "GPU: markers per draw unavailable (no host-visible buffer)\n");
        amd_buffer_marker = false;
        return;
    }
    gpu_marker_buffer = buffer;
    gpu_marker_allocation = allocation;
    auto* words = static_cast<volatile u32*>(info.pMappedData);
    words[0] = 0;
    words[1] = 0;
    SotcGpuMarkers::mapped = words;
    SotcGpuMarkers::on.store(true, std::memory_order_release);
    std::fprintf(stderr, "GPU: markers per draw on for the device-lost report "
                         "(VK_AMD_buffer_marker; SOTC_GPU_MARKERS=0: off)\n");
}

void Instance::CreateAllocator() {
    const VmaVulkanFunctions functions = {
        .vkGetInstanceProcAddr = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr,
        .vkGetDeviceProcAddr = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr,
    };

    // sotc: on cards with 8 GB or less, smaller blocks (default 256 MiB). VMA returns a block to
    // the driver only once it is empty, and the free space inside its blocks is unusable for the
    // buffer arenas (their own vkAllocateMemory calls): on a 6 GB card ~1 GB sat free in VMA
    // blocks while arena allocations failed. The real budget (VK_EXT_memory_budget, which counts
    // other processes) also replaces VMA's 80%-of-heap estimate for WITHIN_BUDGET allocations.
    u64 device_local_heap = 0;
    const auto memory_properties = physical_device.getMemoryProperties();
    for (u32 i = 0; i < memory_properties.memoryHeapCount; ++i) {
        if (memory_properties.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal) {
            device_local_heap = std::max<u64>(device_local_heap, memory_properties.memoryHeaps[i].size);
        }
    }
    // SOTC_VMA_BLOCK_MB=<n> overrides the block size (0: VMA's default), for A/B measurements.
    u64 block_size = device_local_heap <= 8_GB ? 64_MB : 0;
    if (const char* env = std::getenv("SOTC_VMA_BLOCK_MB")) {
        block_size = static_cast<u64>(std::strtoull(env, nullptr, 10)) << 20;
    }
    SotcCrumbs::cfg_vma_block.store(block_size, std::memory_order_relaxed); // sotc: start line
    // sotc: SOTC_CMD_STATS counts device memory allocations (SOTC sys line).
    static const VmaDeviceMemoryCallbacks memory_callbacks = {
        .pfnAllocate = [](VmaAllocator, uint32_t, VkDeviceMemory, VkDeviceSize, void*) {
            SotcStats::sys_vk_allocs.fetch_add(1, std::memory_order_relaxed);
        },
        .pfnFree = [](VmaAllocator, uint32_t, VkDeviceMemory, VkDeviceSize, void*) {
            SotcStats::sys_vk_frees.fetch_add(1, std::memory_order_relaxed);
        },
    };
    const VmaAllocatorCreateInfo allocator_info = {
        .flags = static_cast<VmaAllocatorCreateFlags>(
            VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT |
            (supports_memory_budget ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0)),
        .physicalDevice = physical_device,
        .device = *device,
        .preferredLargeHeapBlockSize = block_size,
        .pDeviceMemoryCallbacks = SotcStats::kCmdStats ? &memory_callbacks : nullptr,
        .pVulkanFunctions = &functions,
        .instance = *instance,
        .vulkanApiVersion = TargetVulkanApiVersion,
    };

    const VkResult result = vmaCreateAllocator(&allocator_info, &allocator);
    if (result != VK_SUCCESS) {
        UNREACHABLE_MSG("Failed to initialize VMA with error {}",
                        vk::to_string(vk::Result{result}));
    }
}

void Instance::CollectDeviceParameters() {
    const vk::StructureChain property_chain =
        physical_device
            .getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceDriverProperties>();
    const vk::PhysicalDeviceDriverProperties driver =
        property_chain.get<vk::PhysicalDeviceDriverProperties>();

    driver_id = driver.driverID;
    vendor_name = driver.driverName.data();

    const std::string model_name{GetModelName()};
    const std::string driver_version = GetDriverVersionName();
    const std::string driver_name = fmt::format("{} {}", vendor_name, driver_version);
    const std::string api_version = GetReadableVersion(properties.apiVersion);
    const std::string extensions = fmt::format("{}", fmt::join(available_extensions, ", "));

    LOG_INFO(Render_Vulkan, "GPU_Vendor: {}", vendor_name);
    LOG_INFO(Render_Vulkan, "GPU_Model: {}", model_name);
    LOG_INFO(Render_Vulkan, "GPU_Integrated: {}", IsIntegrated() ? "Yes" : "No");
    LOG_INFO(Render_Vulkan, "GPU_Vulkan_Driver: {}", driver_name);
    LOG_INFO(Render_Vulkan, "GPU_Vulkan_Version: {}", api_version);
    LOG_INFO(Render_Vulkan, "GPU_Vulkan_Extensions: {}", extensions);
}

void Instance::CollectPhysicalMemoryInfo() {
    vk::PhysicalDeviceMemoryBudgetPropertiesEXT budget{};
    vk::PhysicalDeviceMemoryProperties2 props = {
        .pNext = supports_memory_budget ? &budget : nullptr,
    };
    physical_device.getMemoryProperties2(&props);
    const auto& memory_props = props.memoryProperties;
    const size_t num_props = memory_props.memoryHeapCount;
    total_memory_budget = 0;
    u64 device_initial_usage = 0;
    u64 local_memory = 0;
    u64 local_budget = 0; // sotc: the device-local heaps' own budget (integrated GPUs below)
    for (size_t i = 0; i < num_props; ++i) {
        const bool is_device_local =
            (memory_props.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal) !=
            vk::MemoryHeapFlags{};
        if (!IsIntegrated() && !is_device_local) {
            // Ignore non-device local memory on discrete GPUs.
            continue;
        }
        valid_heaps.push_back(i);
        if (is_device_local) {
            local_memory += memory_props.memoryHeaps[i].size;
        }
        if (supports_memory_budget) {
            device_initial_usage += budget.heapUsage[i];
            total_memory_budget += budget.heapBudget[i];
            if (is_device_local) {
                local_budget += budget.heapBudget[i];
            }
            continue;
        }
        if (is_device_local) {
            local_budget += memory_props.memoryHeaps[i].size;
        }
        // If memory budget is not supported, use the size of the heap as the budget.
        total_memory_budget += memory_props.memoryHeaps[i].size;
    }
    if (!IsIntegrated()) {
        // We reserve some memory for the system.
        const u64 system_memory = std::min<u64>(total_memory_budget / 8, 1_GB);
        total_memory_budget -= system_memory;
        return;
    }
    // Leave at least 8 GB for the system on integrated GPUs.
    const s64 available_memory = static_cast<s64>(total_memory_budget - device_initial_usage);
    total_memory_budget =
        static_cast<u64>(std::max<s64>(available_memory - 8_GB, static_cast<s64>(2_GB)));
    // sotc: but never below the memory the BIOS set aside for the GPU (the device-local heap): it is
    // the GPU's anyway, Windows does not get it. A Ryzen 7 5700U (16 GB, 4 GB for the GPU) got the
    // 2 GB floor while the game holds 3.4-3.6 GB of textures: emergency collections all the time,
    // 12-16 FPS, textures dropped and loaded again. SOTC_IGPU_BUDGET_MB=<n> sets it by hand.
    const u64 reserved = local_budget > device_initial_usage ? local_budget - device_initial_usage : 0;
    total_memory_budget = std::max<u64>(total_memory_budget, reserved);
    if (const char* v = std::getenv("SOTC_IGPU_BUDGET_MB"); v && std::atoll(v) > 0) {
        total_memory_budget = static_cast<u64>(std::atoll(v)) << 20;
    }
    std::fprintf(stderr, "GPU: integrated, video memory budget %llu MiB (GPU's own heap %llu MiB)\n",
                 static_cast<unsigned long long>(total_memory_budget >> 20),
                 static_cast<unsigned long long>(local_budget >> 20));
}

void Instance::CollectImageFormatInfo() {
    // Check for block texel view support using basic image format info.
    const vk::PhysicalDeviceImageFormatInfo2 block_texel_view_info{
        .format = vk::Format::eBc1RgbaUnormBlock,
        .type = vk::ImageType::e2D,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = vk::ImageUsageFlagBits::eSampled,
        .flags = vk::ImageCreateFlagBits::eBlockTexelViewCompatible,
    };
    const auto block_texel_view_props =
        physical_device.getImageFormatProperties2(block_texel_view_info);
    supports_block_texel_view = block_texel_view_props.result == vk::Result::eSuccess;
    LOG_INFO(Render_Vulkan, "Block Texel View support: {}",
             supports_block_texel_view ? "Yes" : "No");

    // Check and log format support details.
    for (const auto& format : LiverpoolToVK::SurfaceFormats()) {
        if (!IsFormatSupported(format.vk_format, format.flags)) {
            LOG_WARNING(Render_Vulkan,
                        "Surface format data_format={}, number_format={} is not fully supported "
                        "(vk_format={}, missing features={})",
                        static_cast<u32>(format.data_format),
                        static_cast<u32>(format.number_format), vk::to_string(format.vk_format),
                        vk::to_string(format.flags & ~GetFormatFeatureFlags(format.vk_format)));
        }
    }
    for (const auto& format : LiverpoolToVK::DepthFormats()) {
        if (!IsFormatSupported(format.vk_format, format.flags)) {
            LOG_WARNING(Render_Vulkan,
                        "Depth format z_format={}, stencil_format={} is not fully supported "
                        "(vk_format={}, missing features={})",
                        static_cast<u32>(format.z_format), static_cast<u32>(format.stencil_format),
                        vk::to_string(format.vk_format),
                        vk::to_string(format.flags & ~GetFormatFeatureFlags(format.vk_format)));
        }
    }
}

void Instance::CollectToolingInfo() const {
    if (driver_id == vk::DriverId::eAmdProprietary ||
        driver_id == vk::DriverId::eIntelProprietaryWindows) {
        // AMD: Causes issues with Reshade.
        // Intel: Causes crash on start.
        return;
    }
    const auto [tools_result, tools] = physical_device.getToolProperties();
    if (tools_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Could not get Vulkan tool properties: {}",
                  vk::to_string(tools_result));
        return;
    }
    for (const vk::PhysicalDeviceToolProperties& tool : tools) {
        const std::string_view name = tool.name;
        LOG_INFO(Render_Vulkan, "Attached debugging tool: {}", name);
        object_names_enabled = true;
    }
}

u64 Instance::GetDeviceMemoryUsage() const {
    vk::PhysicalDeviceMemoryBudgetPropertiesEXT memory_budget_props{};
    vk::PhysicalDeviceMemoryProperties2 props = {
        .pNext = &memory_budget_props,
    };
    physical_device.getMemoryProperties2(&props);

    u64 total_usage = 0;
    for (const size_t heap : valid_heaps) {
        total_usage += memory_budget_props.heapUsage[heap];
    }
    return total_usage;
}

vk::FormatFeatureFlags2 Instance::GetFormatFeatureFlags(vk::Format format) const {
    const auto it = format_properties.find(format);
    if (it == format_properties.end()) {
        UNIMPLEMENTED_MSG("Properties of format {} have not been queried.", vk::to_string(format));
    }

    return it->second.optimalTilingFeatures | it->second.bufferFeatures;
}

bool Instance::IsFormatSupported(const vk::Format format,
                                 const vk::FormatFeatureFlags2 flags) const {
    if (format == vk::Format::eUndefined) [[unlikely]] {
        return true;
    }
    return (GetFormatFeatureFlags(format) & flags) == flags;
}

vk::Format Instance::GetSupportedFormat(const vk::Format format,
                                        const vk::FormatFeatureFlags2 flags) const {
    if (!IsFormatSupported(format, flags)) [[unlikely]] {
        switch (format) {
        case vk::Format::eD16UnormS8Uint:
            if (IsFormatSupported(vk::Format::eD24UnormS8Uint, flags)) {
                return vk::Format::eD24UnormS8Uint;
            }
            if (IsFormatSupported(vk::Format::eD32SfloatS8Uint, flags)) {
                return vk::Format::eD32SfloatS8Uint;
            }
            break;
        case vk::Format::eR8Srgb:
            if (IsFormatSupported(vk::Format::eR8Unorm, flags)) {
                return vk::Format::eR8Unorm;
            }
            break;
        case vk::Format::eR8G8Srgb:
            if (IsFormatSupported(vk::Format::eR8G8Unorm, flags)) {
                return vk::Format::eR8G8Unorm;
            }
            break;
        // sotc: SOTC_FORMAT_FALLBACK=1 (experimental, AMD GCN on the legacy driver 2.0.279: Wander
        // white, Agro black): the 10:10:10:2 signed formats it cannot sample nor render to, as
        // 16 bits per channel. Right for images the GPU writes and reads; an image filled from
        // guest memory would need its texels converted (4 -> 8 bytes), which is not done.
        case vk::Format::eA2B10G10R10SnormPack32:
        case vk::Format::eA2B10G10R10SintPack32: {
            static const bool fallback = [] {
                const char* v = std::getenv("SOTC_FORMAT_FALLBACK");
                return v && v[0] == '1';
            }();
            const auto wide = format == vk::Format::eA2B10G10R10SnormPack32 ? vk::Format::eR16G16B16A16Snorm
                                                                          : vk::Format::eR16G16B16A16Sint;
            if (fallback && IsFormatSupported(wide, flags)) {
                return wide;
            }
            break;
        }
        default:
            break;
        }
        // sotc: SOTC_FORMAT_LOG=1: each unsupported format the game uses, once per feature set
        static const bool log = [] {
            const char* v = std::getenv("SOTC_FORMAT_LOG");
            return v && v[0] == '1';
        }();
        if (log) {
            static std::mutex mutex;
            static std::set<std::pair<u32, u64>> seen;
            std::scoped_lock lock{mutex};
            if (seen.emplace(u32(format), u64(flags)).second) {
                std::fprintf(stderr, "SOTC FORMAT unsupported: %s for %s (missing %s)\n",
                             vk::to_string(format).c_str(), vk::to_string(flags).c_str(),
                             vk::to_string(flags & ~GetFormatFeatureFlags(format)).c_str());
            }
        }
    }
    return format;
}

} // namespace Vulkan
