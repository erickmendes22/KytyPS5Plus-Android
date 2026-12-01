#pragma once
#include <cstdint>

namespace Libs::Graphics::ShaderRecompiler::IndirectFormattedPolicy {
constexpr bool Shape(uint32_t bits,uint32_t channels,uint32_t dwords) {
    return channels>=1u && channels<=4u &&
           ((bits==32u && dwords==channels) ||
            (bits==16u && dwords==(channels+1u)/2u));
}
constexpr uint32_t Selector(uint32_t word3,uint32_t output) {
    return (word3>>(output*3u))&7u;
}
constexpr uint32_t WidthId(uint32_t bits) {
    switch(bits) {case 8:return 1;case 10:return 2;case 11:return 3;
                  case 16:return 4;case 32:return 5;default:return 0;}
}
inline constexpr uint32_t Widths[]{2,8,10,11,16,32};
// Byte alignment and component placement exactly match the existing direct
// formatted path. Masked DWORD stores preserve neighboring subword data.
constexpr uint32_t BitPosition(uint32_t base_low,uint32_t stride,uint32_t packed_offset,
                               uint32_t component) {
    return base_low*8u+(stride?component*stride*8u:packed_offset);
}
constexpr uint32_t Mask(uint32_t bits,uint32_t offset) {
    return bits==0u?0u:bits==32u?UINT32_MAX:((1u<<bits)-1u)<<offset;
}
constexpr uint32_t Merge(uint32_t old,uint32_t data,uint32_t mask) {
    return (old&~mask)|(data&mask);
}
}
