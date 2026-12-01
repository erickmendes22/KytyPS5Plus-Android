#pragma once
#include <cstdint>

namespace Libs::Graphics::ShaderRecompiler::Spirv::IndirectLoadPolicy {
// Count the scalar reads replicated when a driver inlines the raw vector
// helpers. The already-working 73b6a2fc shader had 1368, the new witness
// a893be6e has 1872. Keep small and previously working shaders unchanged.
inline constexpr uint64_t CompactThreshold = 1536;
constexpr bool Eligible(uint32_t bits,uint32_t components,bool coherent) {
    return bits==32u && (components==3u || components==4u) && !coherent;
}
constexpr bool Compact(bool yotei,bool compute,uint64_t expanded_reads) {
    return yotei && compute && expanded_reads>=CompactThreshold;
}
constexpr uint32_t Displacement(uint32_t component) { return component*4u; }
constexpr uint64_t Address(uint64_t address,uint32_t component) {
    return (address & ~uint64_t{3}) + Displacement(component);
}
constexpr uint32_t Offset(uint32_t offset,uint32_t component) {
    return offset+Displacement(component);
}
} // namespace Libs::Graphics::ShaderRecompiler::Spirv::IndirectLoadPolicy
