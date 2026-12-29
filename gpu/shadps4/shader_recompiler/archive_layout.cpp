// SPDX-License-Identifier: GPL-2.0-or-later
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include "shader_recompiler/archive_layout.h"
#include "shader_recompiler/info.h"

namespace Shader {
// During archive preflight, the engine has not populated the material tables.
// Infer stream roles from their relative positions. All addresses are placeholders,
// used only for shader specialization. No draw or dispatch uses these descriptors.
static void EstimateMaterialBuffers(Info& info) {
    static const int variant = [] {
        const auto* s = std::getenv("SOTC_ARCHIVE_LAYOUT");
        return s ? std::atoi(s) : 0;
    }();
    const bool alt = (variant & 2) != 0;
    auto& flat = info.FlatBuf();
    const bool vertex = info.sw_stage == SwStage::Vertex;
    u32 first = UINT32_MAX;
    u32 last = 0;
    for (const auto& desc : info.buffers) {
        const u32 slot = desc.sharp_fetch.offsets[0];
        if (!desc.IsSpecial() && slot >= 16 && slot + 4 <= flat.size()) {
            first = std::min(first, slot);
            last = std::max(last, slot);
        }
    }
    // Deferred lighting reads depth first, then packed unsigned G-buffer targets.
    // A light list adds a normalized texture between the packed targets.
    const bool light_list = !vertex && first >= 100 && last - first == 5;
    const bool lighting = !vertex && (first == 68 || first == 78) && last == first;
    const auto count = info.images.size();
    if (!vertex && archive_trial) {
        for (size_t i = 0; i < count; ++i) {
            const auto& desc = info.images[i];
            const u32 slot = desc.sharp_fetch.offsets[0];
            if (slot + 8 > flat.size()) {
                continue;
            }
            auto image = AmdGpu::Image::Null(desc.is_depth);
            if (light_list && archive_trial >= 6 && count == 8 && first == 118 && i == 3) {
                image.type = u64(AmdGpu::ImageType::Cube);
            } else if (light_list && archive_trial >= 6 && first == 111 && i == 2) {
                image.type = u64(AmdGpu::ImageType::Color3D);
            } else if (desc.is_array) {
                image.type = u64(AmdGpu::ImageType::Color2DArray);
                image.depth = 3;
            } else if ((archive_trial == 2 && i < 3 && (first == 29 || first == 33)) ||
                       (archive_trial >= 4 && desc.is_written)) {
                image.data_format = u64(AmdGpu::DataFormat::Format32);
                image.num_format = u64(AmdGpu::NumberFormat::Uint);
                if (archive_trial >= 4) {
                    image.dst_sel_y = image.dst_sel_z = 0;
                    image.dst_sel_w = 1;
                }
            }
            std::memcpy(flat.data() + slot, &image, sizeof(image));
        }
    }
    if ((light_list || lighting) && count >= 5) {
        for (size_t i = 1; i < count; ++i) {
            // Some lights also have a byte-wide classification mask before
            // the normalized input and a fourth integer target after it.
            const bool classified =
                archive_trial >= 4 && light_list && (count == 7 || (count == 9 && alt));
            const bool packed =
                lighting
                    ? i <= (count == 5 || (count == 6 && alt) ? 2 : 3) || (first == 78 && i == 5)
                : first == 118 && count == 8 && archive_trial >= 6 ? i == 1 || i >= 4
                : first == 111 && count == 8 && archive_trial >= 6 ? i == 1 || i == 4 || i >= 6
                : classified ? i == count - 6 || i >= count - 4
                : count == 6 ? i != 4
                             : i >= count - 3 || i == count - 5;
            const u32 slot = info.images[i].sharp_fetch.offsets[0];
            if (packed && (slot >= 16 || archive_trial) && slot + 8 <= flat.size()) {
                auto image = AmdGpu::Image::Null(false);
                image.data_format = u64(AmdGpu::DataFormat::Format32);
                image.num_format = u64(AmdGpu::NumberFormat::Uint);
                if (archive_trial >= 4) {
                    image.dst_sel_y = image.dst_sel_z = 0;
                    image.dst_sel_w = 1;
                }
                std::memcpy(flat.data() + slot, &image, sizeof(image));
            }
        }
    }
    // Skinned meshes carry integer joint indices in the first RG16 image.
    const bool skinned =
        ((first == 26 || first == 28) && info.images.size() == 2) ||
        (archive_trial >= 6 && first == 24 && last == 90 && info.images.size() == 1);
    if (vertex && skinned) {
        const u32 image_slot = info.images[0].sharp_fetch.offsets[0];
        if (image_slot >= 16 && image_slot + 8 <= flat.size()) {
            auto image = AmdGpu::Image::Null(false);
            image.data_format = u64(AmdGpu::DataFormat::Format16_16);
            image.num_format = u64(AmdGpu::NumberFormat::Uint);
            std::memcpy(flat.data() + image_slot, &image, sizeof(image));
        }
    }
    for (const auto& desc : info.buffers) {
        const u32 slot = desc.sharp_fetch.offsets[0];
        if (desc.IsSpecial() || slot < 16 || slot + 4 > flat.size()) {
            continue;
        }
        auto b = AmdGpu::Buffer::Placeholder(4096);
        auto set = [&](u32 stride, u32 format, u32 number, u32 swizzle, u32 memory) {
            b.stride = stride;
            b.data_format = format;
            b.num_format = number;
            b.dst_sel_x = swizzle & 7;
            b.dst_sel_y = (swizzle >> 3) & 7;
            b.dst_sel_z = (swizzle >> 6) & 7;
            b.dst_sel_w = (swizzle >> 9) & 7;
            b.mtype = memory;
        };
        set(128, 4, 7, 0x204, 3);
        if (vertex) {
            const u32 delta = slot - first;
            if (archive_trial >= 6 && first == 24 && last == 90) {
                if (!delta)
                    set(12, 13, 7, 0x3ac, 4);
                else if (delta == 4)
                    set(8, 12, 7, 0xfac, 4);
                else if (delta == 8)
                    set(4, 10, 0, 0xfac, 4);
                else if (delta == 12)
                    set(4, 5, 7, 0x22c, 4);
                else if (delta == 16)
                    set(4, 9, 0, 0xfac, 4);
                else if (slot + 4 == last)
                    set(32, 4, 7, 0x204, 3);
            } else if (archive_trial >= 6 && first == 22 && last == 79 && delta == 20) {
                set(12, 13, 7, 0x3ac, 3);
            } else if (archive_trial >= 6 && first == 22 && last == 79 && delta == 12) {
                set(4, 9, 0, 0xfac, 3);
            } else if (archive_trial >= 6 && first == 26 && last == 90 && delta == 8) {
                set(4, 5, 7, 0x22c, 4);
            } else if (archive_trial >= 6 && first == 26 && last == 90 && delta == 12) {
                set(4, 9, 0, 0xfac, 4);
            } else if (archive_trial == 7 && first == 26 && last == 115 && delta == 8) {
                set(0, 10, 0, 0xfac, 4);
            } else if (first == 28) {
                // Skinned instances have a trailing integer instance stream.
                if (delta == 0 || delta == 24)
                    set(12, 13, 7, 0x3ac, 4);
                else if (delta == 4 && !alt)
                    set(8, 12, 7, 0xfac, 4);
                else if (delta == 4 || delta == 8)
                    set(4, 10, 0, 0xfac, 4);
                else if (delta == 12)
                    set(4, 5, 7, 0x22c, 4);
                else if (delta < 24)
                    set(4, 9, 0, 0xfac, 4);
                else if (slot == last)
                    set(12, 13, 4, 0x1ac, 4);
                else if (info.images.size() == 2 && slot + 29 == last)
                    set(32, 4, 7, 0x204, 3);
            } else if (first == 32) {
                if (!delta)
                    set(2, 2, 4, 4, 4);
                else if (delta == 4)
                    set(12, 13, 7, 0x3ac, 4);
                else if (delta == 8)
                    set(4, 10, 0, 0xfac, 4);
                else if (delta == 12)
                    set(4, 5, 7, 0x22c, 4);
                else if (delta <= 20)
                    set(4, 9, 0, 0xfac, 4);
                else if (slot + 4 == last)
                    set(12, 13, 4, 0x1ac, 4);
                else if (slot == last)
                    set(4, 4, 4, 4, 4);
            } else if (archive_trial >= 6 && first == 24 && last == 60 && slot == last) {
                set(128, 4, 7, 0x204, 3);
            } else if (archive_trial >= 6 && first == 24 && delta == 4) {
                if (last == 60 || last == 67 || (last == 76 && alt))
                    set(8, 12, 7, 0xfac, 4);
                else
                    set(alt ? 0 : 4, 10, 0, 0xfac, 4);
            } else if (archive_trial == 7 && first == 24 && last == 76 && delta == 12) {
                set(4, 9, 0, 0xfac, 4);
            } else if (archive_trial >= 6 && first == 24 && last == 85 && delta == 20) {
                set(12, 13, 7, 0x3ac, 4);
            } else if (archive_trial >= 6 && first == 24 && last == 85 && delta == 12) {
                set(4, 9, 0, 0xfac, 4);
            } else if (archive_trial >= 6 && first == 26 && (last == 92 || last == 89) &&
                       delta == 20) {
                set(12, 13, 7, 0x3ac, 4);
            } else if (archive_trial >= 6 && first == 26 &&
                       (last == 92 || last == 89 || last == 75) && delta == 12) {
                set(4, 9, 0, 0xfac, 4);
            } else if (archive_trial >= 6 && first == 26 && last == 83 && delta == 16) {
                set(0, 10, 0, 0xfac, 4);
            } else if (archive_trial == 7 && first == 26 && delta == 8 && last == 94) {
                set(0, 10, 0, 0xfac, 4);
            } else if (archive_trial == 7 && first == 26 && slot == last &&
                       (last == 94 || last == 115)) {
                set(128, 4, 7, 0x204, 3);
            } else if (archive_trial >= 6 && first == 26 && slot == last &&
                       (last == 86 || last == 94 || last == 115)) {
                set(80, 4, 7, 0x204, 3);
            } else if (archive_trial >= 6 && first == 22 && last == 52 && delta == 8) {
                set(4, 9, 0, 0xfac, 4);
            } else if (archive_trial && first == 26 && last == 100 && delta == 16) {
                set(0, 10, 0, 0xfac, 4);
            } else if (archive_trial && first == 26 && last == 100 && delta == 24) {
                set(4, 9, 0, 0xfac, 4);
            } else if (archive_trial && first == 26 && last == 100 && delta == 28) {
                set(12, 13, 7, 0x3ac, 4);
            } else if (archive_trial && first == 22 && last == 52 && delta == 4 && alt) {
                set(0, 10, 0, 0xfac, 4);
            } else if (archive_trial && first == 22 && last == 59 && alt && delta == 8) {
                set(4, 9, 0, 0xfac, 4);
            } else if (archive_trial >= 4 && first == 24 && last == 67 && delta == 4 && alt) {
                set(8, 12, 7, 0xfac, 4);
            } else if (archive_trial && first == 26 && last == 111 && delta == 20) {
                set(12, 13, 7, 0x3ac, 4);
            } else if (archive_trial && first == 26 && last == 111 && delta == 8) {
                set(4, 5, 7, 0x22c, 4);
            } else if (archive_trial && first == 26 && last == 111 && delta == 12) {
                set(4, 9, 0, 0xfac, 4);
            } else if (archive_trial && first == 26 && last == 83 && delta >= 8 && delta <= 24) {
                if (delta == 8) {
                    set(4, 10, 0, 0xfac, 4);
                } else if (delta <= 16) {
                    set(4, 5, 7, 0x22c, 4);
                } else {
                    set(4, 9, 0, 0xfac, 4);
                }
            } else if (archive_trial && first == 24 && last == 88 && delta == 20) {
                set(12, 13, 7, 0x3ac, 4);
            } else if (archive_trial && first == 24 && last == 88 && delta == 12) {
                set(4, 9, 0, 0xfac, 4);
            } else if (archive_trial == 2 && slot == last && first != 24 && delta >= 22) {
                set(80, 4, 7, 0x204, 3);
            } else if (delta == 0) {
                set(12, 13, 7, 0x3ac, 4); // float3 position
            } else if (first == 26 && delta == 4) {
                if (alt) {
                    set(4, 10, 0, 0xfac, 4);
                } else {
                    set(8, 12, 7, 0xfac, 4);
                }
            } else if (first == 26 && slot + 4 == last && delta >= 22) {
                set(32, 4, 7, 0x204, 3);
            } else if (first == 26 && delta == 24) {
                set(12, 13, 7, 0x3ac, 4);
            } else if (first == 26 && delta == 8 && last - first >= 64) {
                set(4, 10, 0, 0xfac, 4);
            } else if (delta == 4 && !alt && last - first >= 30 &&
                       !(first == 24 && last - first == 41)) {
                set(4, 10, 0, 0xfac, 4); // packed normal
            } else if (first == 22 && last == 56 && alt && (delta == 8 || delta == 12)) {
                set(4, 9, 0, 0xfac, 4);
            } else if (delta == 12 && (first == 26 || (first == 22 && last == 56))) {
                set(4, 5, 7, 0x22c, 4);
            } else if (delta == 4 || (delta == 8 && !(first == 24 && last - first == 41)) ||
                       (delta == 12 &&
                        (last - first >= 49 || (first == 22 && last - first == 45)))) {
                set(4, 5, 7, 0x22c, 4); // half2 UV
            } else if (delta < 22) {
                set(4, 9, 0, 0xfac, 4); // packed vertex color
            } else if (slot == last && first == 24) {
                set(12, 13, 4, 0x1ac, 4);
            } else if (slot == last && variant == 3 && (!archive_trial || last == 44)) {
                set(176, 4, 7, 0x204, 4);
            }
        } else if (archive_trial >= 6 && first == last && first == 22) {
            set(80, 4, 7, 0x204, 3);
        } else if (archive_trial && first == last && first == 25) {
            set(32, 4, 7, 0x204, 3);
        } else if (archive_trial == 2 && first == last && !lighting && first != 29) {
            set(80, 4, 7, 0x204, 3);
        } else if (light_list) {
            set(slot == first ? 80 : 288, 4, 7, 0x204, 4);
        } else if (lighting || (first == last && variant == 3 && !archive_trial)) {
            set(176, 4, 7, 0x204, 4);
        } else if (last - first == 8 && slot == first) {
            set(4, 4, 7, 0x204, 4);
        } else if (slot == last && slot != first) {
            set(32, 4, 7, 0x204, 3);
        }
        std::memcpy(flat.data() + slot, &b, sizeof(b));
    }
}

void EstimateArchiveLayout(Info& info) {
    // The archive lacks the runtime SRT. Estimate the two common particle layouts
    // only in the standalone driver-cache process. Never submit these pipelines.
    if (info.sw_stage != SwStage::Compute) {
        EstimateMaterialBuffers(info);
    } else if (archive_particle.role && info.buffers.size() >= 5) {
        const bool update = archive_particle.role != 1;
        const u32 base = info.buffers[update ? 0 : 1].sharp_fetch.offsets[0];
        // Additional passes can cover other vertex and particle record widths.
        static const int variant = [] {
            const char* s = std::getenv("SOTC_ARCHIVE_LAYOUT");
            return s ? std::clamp(std::atoi(s), 0, 3) : 0;
        }();
        // Test aligned trailing fields, partially read records and alternate
        // spawn outputs. Each column is one of the four archive passes.
        constexpr u32 padding[][4] = {{0, 0, 4, 12}, {8, 16, 24, 28}, {0, 0, 0, 0},
                                      {0, 0, 0, 0},  {0, 0, 0, 0},    {4, 8, 12, 24}};
        constexpr int sizes[][4] = {{0, 0, 0, 0},        {0, 0, 0, 0},     {100, 112, 52, 68},
                                    {-4, -16, -20, -28}, {64, 56, 84, 88}, {-4, 68, -4, 112}};
        const u32 emitter = archive_particle.emitter + padding[archive_trial][variant];
        const int size = sizes[archive_trial][variant];
        const u32 particle = size > 0 ? size : std::max(4, int(archive_particle.particle) + size);
        const u32 emit_stride[] = {emitter, 4, 12,
                                   archive_trial == 2                     ? 16u
                                   : (variant == 1 || archive_trial == 5) ? 12u
                                                                          : 8u,
                                   4};
        const bool compact = std::ranges::none_of(info.buffers, [&](const auto& d) {
            return !d.IsSpecial() && d.sharp_fetch.offsets[0] == base + 36;
        });
        const bool extended =
            archive_trial >= 3 && update && std::ranges::any_of(info.buffers, [&](const auto& d) {
                return !d.IsSpecial() && d.sharp_fetch.offsets[0] == base + 40;
            });
        const bool ribbon =
            archive_trial >= 4 && compact && update && archive_particle.particle >= 104;
        const u32 update_stride[] = {4,
                                     emitter,
                                     archive_particle.role == 2 ? 12u : particle,
                                     4,
                                     4,
                                     100,
                                     8,
                                     compact ? particle : 68u,
                                     compact ? 4u : particle,
                                     4};
        const std::span<const u32> strides =
            update ? std::span<const u32>{update_stride} : std::span<const u32>{emit_stride};
        auto& flat = info.FlatBuf();
        if (archive_trial >= 4 && info.images.size() >= 2 &&
            !(archive_trial == 5 && variant == 2 && !compact)) {
            const u32 slot = info.images[1].sharp_fetch.offsets[0];
            if (slot >= 16 && slot + 8 <= flat.size()) {
                auto image = AmdGpu::Image::Null(false);
                image.data_format = 11;
                image.num_format = 4;
                image.dst_sel_z = image.dst_sel_w = 0;
                std::memcpy(flat.data() + slot, &image, sizeof(image));
            }
        }
        for (const auto& desc : info.buffers) {
            const u32 offset = desc.sharp_fetch.offsets[0];
            if (desc.IsSpecial() || offset < 16 || offset + 4 > flat.size()) {
                continue;
            }
            const bool in_table =
                offset >= base && (offset - base) % 4 == 0 && (offset - base) / 4 < strides.size();
            const bool byte_buffer = offset == 16 && offset < base;
            if (!in_table && !byte_buffer && !update) {
                continue;
            }
            AmdGpu::Buffer b = AmdGpu::Buffer::Placeholder(4096);
            b.mtype = 3; // coherent storage for inter-invocation particle writes
            b.stride = in_table ? strides[(offset - base) / 4] : byte_buffer ? 16 : 60;
            // Extended spawners carry a second input stream. Ribbon effects
            // have separate source and destination particle records.
            if (extended && in_table) {
                const u32 width = archive_particle.particle;
                const u32 input = variant == 0   ? width
                                  : variant == 1 ? std::max(width, 16u) - 12
                                  : variant == 2 ? 84
                                                 : 48;
                const u32 extra[] = {4,   archive_particle.emitter,
                                     12,  input,
                                     4,   4,
                                     100, 8,
                                     68,  archive_trial == 3 ? width : input + 12};
                b.stride = extra[(offset - base) / 4];
            } else if (extended && offset == base + 40) {
                b.stride = 4;
            } else if (ribbon && in_table) {
                const u32 source = variant == 0   ? archive_particle.particle
                                   : variant == 1 ? 84
                                                  : 104;
                const u32 ribbon_stride[] = {4,
                                             archive_particle.emitter + (variant == 3 ? 24u : 0u),
                                             archive_particle.role == 2 ? 12u : source,
                                             4,
                                             4,
                                             source,
                                             4,
                                             112,
                                             4,
                                             4};
                b.stride = ribbon_stride[(offset - base) / 4];
            } else if (ribbon && !byte_buffer) {
                b.stride = 32;
            }
            if (update && !archive_trial && variant == 1 && offset == base + (compact ? 28 : 32)) {
                b.stride = particle + 4;
            }
            const bool integer = byte_buffer || (update && offset == base);
            b.data_format = byte_buffer ? 1 : 4;
            b.num_format = integer ? 4 : 7;
            b.dst_sel_x = 4;
            b.dst_sel_w = integer ? 0 : 1;
            std::memcpy(flat.data() + offset, &b, sizeof(b));
        }
    }

    if (info.sw_stage == SwStage::Compute && !archive_particle.role && archive_trial) {
        auto& flat = info.FlatBuf();
        static const int group = [] {
            const char* value = std::getenv("SOTC_ARCHIVE_LAYOUT");
            return value ? std::clamp(std::atoi(value), 0, 3) : 0;
        }();
        // Mesh compute passes have a material block followed by a compact
        // stream table. Try both index widths and both normal encodings.
        u32 first_slot = UINT32_MAX;
        u32 last_slot = 0;
        for (const auto& desc : info.buffers) {
            if (!desc.IsSpecial()) {
                first_slot = std::min(first_slot, u32(desc.sharp_fetch.offsets[0]));
                last_slot = std::max(last_slot, u32(desc.sharp_fetch.offsets[0]));
            }
        }
        const u32 base = info.buffers.empty() ? 0 : info.buffers.front().sharp_fetch.offsets[0];
        const bool mesh = (first_slot == 20 || first_slot == 25) && base > first_slot &&
                          last_slot >= base + 16 && last_slot <= base + 28;
        for (const auto& desc : info.buffers) {
            const u32 slot = desc.sharp_fetch.offsets[0];
            if (desc.IsSpecial() || slot + 4 > flat.size() || (!mesh && slot > 40)) {
                continue;
            }
            auto b = AmdGpu::Buffer::Placeholder(4096);
            const bool constant = slot == last_slot && group != 2;
            const bool integer = !constant && archive_trial == 1 &&
                                 (group == 0 ? slot != 0 : group == 3 && slot == 0);
            b.stride = constant                  ? 16
                       : archive_trial == 1      ? 4
                       : group == 0              ? 8
                       : group == 1 && slot == 4 ? 16
                       : group == 3              ? 12
                                                 : 4;
            b.data_format = constant ? 14 : 4;
            b.num_format = integer ? 4 : 7;
            b.mtype = constant ? 4 : 3;
            b.dst_sel_x = 4;
            b.dst_sel_y = constant ? 5 : 0;
            b.dst_sel_z = constant ? 6 : 0;
            b.dst_sel_w = constant ? 7 : integer ? 0 : 1;
            if (mesh || ((group >= 2 || archive_trial >= 3) && last_slot >= 20)) {
                auto stream = [&](u32 stride, u32 format, u32 number, u32 swizzle, u32 memory) {
                    b.stride = stride;
                    b.data_format = format;
                    b.num_format = number;
                    b.mtype = memory;
                    b.dst_sel_x = swizzle & 7;
                    b.dst_sel_y = (swizzle >> 3) & 7;
                    b.dst_sel_z = (swizzle >> 6) & 7;
                    b.dst_sel_w = (swizzle >> 9) & 7;
                };
                if (archive_trial >= 3 && (last_slot == 20 || last_slot == 24 || last_slot == 40)) {
                    const bool wide = group & 1;
                    const bool packed = group & 2;
                    if (slot == last_slot || slot == 36)
                        stream(16, 14, 7, 0xfac, 4);
                    else if (last_slot == 40) {
                        if (slot == 0 || slot == 24)
                            stream(12, 13, 7, 0x3ac, slot ? 3 : 4);
                        else if (slot == 16)
                            stream(wide ? 8 : 4, wide ? 12 : 10, 4, 0xfac, 4);
                        else if (slot == 20)
                            stream(4, 10, 0, 0xfac, 4);
                        else if (slot < 16 && packed)
                            stream(0, 10, 0, 0xfac, 4);
                        else
                            stream(4, 9, 0, 0xfac, slot >= 24 ? 3 : 4);
                    } else if (slot == (last_slot == 20 ? 4 : 0) || slot == 20) {
                        stream(wide ? 4 : 2, wide ? 4 : 2, 4, 4, slot == 20 ? 3 : 4);
                    } else if (slot == (last_slot == 20 ? 0 : 8)) {
                        stream(packed ? 4 : 8, packed ? 10 : 12, packed ? 0 : 7, 0xfac, 4);
                    } else if (slot == 4)
                        stream(12, 13, 7, 0x3ac, 4);
                    else if (slot == 8)
                        stream(4, 4, 4, 4, 3);
                    else
                        stream(last_slot == 24 ? 16 : 4, 4, 7, 0x204, 3);
                } else if (mesh) {
                    const u32 delta = slot - base;
                    const bool output_position =
                        first_slot == 25 && last_slot - base >= 24 && first_slot + 80 > base;
                    const bool wide = (group & 1) != 0;
                    const bool packed = archive_trial == 1;
                    if (archive_trial >= 3 && output_position && delta == 0)
                        stream(4, 4, 7, 0x204, 3);
                    else if (archive_trial >= 3 && !output_position && delta == 16)
                        stream(8, 4, 7, 0x204, 4);
                    else if (archive_trial >= 3 && !output_position && delta == 20)
                        stream(16, 4, 7, 0x204, 3);
                    else if (slot == first_slot)
                        stream(128, 4, 7, 0x204, 3);
                    else if (!delta)
                        stream(16, 4, 7, 0x204, 3);
                    else if (delta == 4)
                        stream(wide ? 4 : 2, wide ? 4 : 2, 4, 4, 3);
                    else if (delta == 8)
                        stream(12, 13, 7, 0x3ac, 4);
                    else if (delta == 12 && output_position)
                        stream(12, 13, 7, 0x3ac, 3);
                    else if (delta == (output_position ? 16 : 12) && last_slot - base > 16)
                        stream(packed ? 4 : 8, packed ? 10 : 12, packed ? 0 : 7, 0xfac, 4);
                    else if (output_position && slot + 4 == last_slot)
                        stream(8, 11, 4, 0x02c, 3);
                    else if (delta == 12 || delta == 16)
                        stream(16, 4, 7, 0x204, 3);
                    else if (delta == 20 && !output_position)
                        stream(8, 4, 7, 0x204, 4);
                    else
                        stream(4, 4, 7, 0x204, 3);
                } else if (last_slot == 40) {
                    if (slot >= 36)
                        stream(16, 14, 7, 0xfac, 4);
                    else if (slot == 0 || slot == 24)
                        stream(12, 13, 7, 0x3ac, slot ? 3 : 4);
                    else if (slot == 16 || slot == 20)
                        stream(4, 10, slot == 16 ? 4 : 0, 0xfac, 4);
                    else
                        stream(4, 9, 0, 0xfac, slot >= 24 ? 3 : 4);
                } else if (last_slot == 24) {
                    if (slot == 0 || slot == 20)
                        stream(2, 2, 4, 4, slot ? 3 : 4);
                    if (slot == 4)
                        stream(12, 13, 7, 0x3ac, 4);
                    if (slot == 8)
                        stream(4, 10, 0, 0xfac, 4);
                    if (slot == 16)
                        stream(16, 4, 7, 0x204, 3);
                } else if (last_slot == 20 && group == 3) {
                    if (slot == 0)
                        stream(4, 10, 0, 0xfac, 4);
                    if (slot == 4)
                        stream(2, 2, 4, 4, 4);
                    if (slot == 8)
                        stream(4, 4, 4, 4, 3);
                    if (slot == 16)
                        stream(4, 4, 7, 0x204, 3);
                }
            }
            std::memcpy(flat.data() + slot, &b, sizeof(b));
        }
        for (size_t i = 0; i < info.images.size(); ++i) {
            const u32 slot = info.images[i].sharp_fetch.offsets[0];
            if (slot + 8 > flat.size()) {
                continue;
            }
            auto image = AmdGpu::Image::Null(false);
            if (archive_trial >= 3) {
                if (i == 0 || (i == 4 && info.images.size() > 5)) {
                    image.data_format = 11;
                    image.num_format = 4;
                    image.dst_sel_z = image.dst_sel_w = 0;
                } else if (i == (group & 1 ? 1 : 2)) {
                    image.data_format = 1;
                    image.dst_sel_y = image.dst_sel_z = 0;
                    image.dst_sel_w = group >= 2 ? 1 : 0;
                }
            } else if (archive_trial == 1) {
                image.data_format = group == 2 ? 5 : 2;
                image.num_format = 7;
                if (group != 0) {
                    image.dst_sel_y = group == 2 ? 5 : 0;
                    image.dst_sel_z = 0;
                    image.dst_sel_w = group == 3 ? 0 : 1;
                }
            } else if (i == 0 || i == 4) {
                image.data_format = 11;
                image.num_format = 4;
                if (group != 0) {
                    image.dst_sel_z = 0;
                    image.dst_sel_w = group == 1 ? 1 : 0;
                }
            }
            std::memcpy(flat.data() + slot, &image, sizeof(image));
        }
    }
}
} // namespace Shader
