#pragma once
#include <bit>
#include <cstdint>
#include <span>

namespace Libs::Graphics::TextureDescriptorPolicy {
// Shared with direct SRT materialization. The high half is not part of an R128 T#.
[[nodiscard]] constexpr bool ReservedBitsClear(std::span<const uint32_t, 8> words, bool r128) {
    return (words[1] & 0x20000000u) == 0u &&
           (words[2] & 0x70003000u) == 0u &&
           (r128 || ((words[4] & 0xe000e000u) == 0u &&
                     (words[5] & 0xf9000000u) == 0u &&
                     (words[6] & 0x00007b00u) == 0u));
}
// T# base units are 256 bytes. Standard4KB's 2D swizzle is base-relative;
// the actual block size remains 4096 for all layout/mip calculations.
// Keep the old strict contract for compressed metadata, storage and other tilers.
[[nodiscard]] constexpr bool Standard4ReadBase(uint64_t address, uint64_t bytes,
    uint32_t block_alignment, bool title, bool sampled_2d_standard4,
    bool storage, bool metadata, uint32_t samples) {
    return title && sampled_2d_standard4 && !storage && !metadata && samples == 1u &&
           block_alignment == 4096u && address != 0u && bytes != 0u &&
           bytes <= UINT64_MAX - address && (address & 255u) == 0u;
}
// DCC is not defined on SW_4KB_S in this tiler. BC and R128 do not carry
// applicable DCC metadata; callers pass the effective compression flag.
[[nodiscard]] constexpr bool Standard4MetadataValid(bool standard4, bool effective_dcc) {
    return !standard4 || !effective_dcc;
}
} // namespace Libs::Graphics::TextureDescriptorPolicy
