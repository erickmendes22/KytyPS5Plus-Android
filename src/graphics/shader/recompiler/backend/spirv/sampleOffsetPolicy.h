#pragma once
#include <cstdint>
namespace Libs::Graphics::ShaderRecompiler::Spirv::SampleOffsetPolicy {
constexpr int32_t Decode(uint32_t packed, uint32_t axis) {
    return static_cast<int32_t>(((packed >> (8u * axis)) & 63u) ^ 32u) - 32;
}
constexpr bool FitsPortableConstant(uint32_t packed, uint32_t axes) {
    for (uint32_t i=0; i<axes; ++i) {
        const auto offset=Decode(packed,i);
        if (offset < -8 || offset > 7) return false;
    }
    return true;
}
constexpr bool CoordinateFallback(bool maintenance8, bool constant, uint32_t packed, uint32_t axes) {
    return constant ? !FitsPortableConstant(packed,axes) : !maintenance8;
}
}
