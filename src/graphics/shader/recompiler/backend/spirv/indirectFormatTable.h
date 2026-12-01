#pragma once

#include "graphics/shader/recompiler/BufferFormat.h"
#include <algorithm>
#include <array>
#include <cstdint>

namespace Libs::Graphics::ShaderRecompiler::Spirv::IndirectFormatTable {
inline constexpr uint32_t FormatCount =
    static_cast<uint32_t>(Prospero::BufferFormat::k32_32_32_32Float) + 1u;
using PackedTable = std::array<uint32_t, (FormatCount + 7u) / 8u>;

struct Layout {
    // byte size (5), component count (3), nonpacked byte stride (3), alignment mask (2).
    uint32_t geometry = 0;
    // One byte per component. Nonpacked formats only need component 0.
    uint32_t widths = 0;
    uint32_t offsets = 0;
    constexpr bool operator==(const Layout&) const = default;
};

constexpr Layout Describe(const Format::BufferFormatInfo& info) {
    const auto count = std::max(1u, info.component_count);
    const auto stride = info.packed_bitfield ? 0u : info.component_bits[0] / 8u;
    const auto align = info.byte_size == 0u ? 0u : std::min(4u, info.byte_size) - 1u;
    Layout result{info.byte_size | (count << 5u) | (stride << 8u) | (align << 11u),
                  0, 0};
    if (info.type == Format::ComponentType::Unknown) {
        result.widths = 32u; // Safe extraction; unknown format returns zero.
        return result;
    }
    for (uint32_t i = 0; i < (info.packed_bitfield ? count : 1u); ++i) {
        result.widths |= info.component_bits[i] << (i * 8u);
        result.offsets |= info.component_bit_offset[i] << (i * 8u);
    }
    return result;
}

struct Tables {
    PackedTable layout_ids{};
    PackedTable types{};
    std::array<Layout, FormatCount> layouts{};
    uint32_t count = 0;
};
constexpr void Put(PackedTable& table, uint32_t index, uint32_t value) {
    table[index / 8u] |= value << ((index % 8u) * 4u);
}
constexpr uint32_t Get(const PackedTable& table, uint32_t index) {
    index = index < FormatCount ? index : 0u;
    return (table[index / 8u] >> ((index % 8u) * 4u)) & 15u;
}
constexpr Tables MakeTables() {
    Tables result{};
    for (uint32_t i = 0; i < FormatCount; ++i) {
        const auto info = Format::GetFormatInfo(static_cast<Prospero::BufferFormat>(i));
        const auto layout = Describe(info);
        uint32_t id = 0;
        while (id < result.count && !(result.layouts[id] == layout)) ++id;
        if (id == result.count) result.layouts[result.count++] = layout;
        Put(result.layout_ids, i, id);
        Put(result.types, i, static_cast<uint32_t>(info.type));
    }
    return result;
}
inline constexpr auto Table = MakeTables();
static_assert(FormatCount == 78u && Table.count <= 16u);
static_assert(static_cast<uint32_t>(Format::ComponentType::Float) == 7u);

struct Field { uint32_t bits; uint32_t offset; };
constexpr Field Component(Layout layout, uint32_t component) {
    const auto shift = (component & 3u) * 8u;
    const auto width = (layout.widths >> shift) & 255u;
    if (component >= 4u || width == 0u) return {layout.widths & 255u, 0u};
    return {width, (layout.offsets >> shift) & 255u};
}
} // namespace Libs::Graphics::ShaderRecompiler::Spirv::IndirectFormatTable
