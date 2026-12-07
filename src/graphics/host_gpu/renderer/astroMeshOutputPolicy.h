#pragma once
#include <array>
#include <cstdint>

namespace Libs::Graphics::AstroMeshOutputPolicy {
inline constexpr uint64_t Witness = 0xb03c8ebafcaca8b9ull;
inline constexpr uint32_t MaxVertices = 216, MaxPrimitives = 210;
inline constexpr uint32_t GuestThreads = 256, GuestWave = 64;
inline constexpr uint32_t NullPrimitive = 0x80000000u;
inline constexpr uint32_t IndexBits = 10, IndexMask = (1u << IndexBits) - 1u;
constexpr bool Measured(uint64_t hash, uint32_t vertices, uint32_t primitives, uint32_t passes) {
    return hash == Witness && vertices == MaxVertices && primitives == MaxPrimitives && passes == 1u;
}
struct Counts { uint32_t vertices, primitives; };
constexpr Counts BoundCounts(uint32_t v, uint32_t p) {
    const auto vertices = v < MaxVertices ? v : MaxVertices;
    return {vertices, vertices == 0 ? 0u : (p < MaxPrimitives ? p : MaxPrimitives)};
}
struct Triangle { std::array<uint32_t, 3> index; bool culled; };
constexpr Triangle Decode(uint32_t packed, uint32_t vertices) {
    Triangle out{{packed & IndexMask, (packed >> IndexBits) & IndexMask,
                  (packed >> (2u * IndexBits)) & IndexMask}, (packed & NullPrimitive) != 0};
    for (auto index : out.index) out.culled |= index >= vertices;
    if (out.culled) out.index = {};
    return out;
}
// The retained V39 module uses 128 invocations / two guest halves. The
// GameHub module that loses its device uses 256 invocations / one half.
// Preserve native execution when the device can explicitly require 32;
// otherwise use the already implemented compute mesh path for this shape.
struct Plan { uint32_t host; bool emulate; };
constexpr Plan Choose(bool astro_turnip_auto, uint64_t hash, uint64_t logical,
                      uint32_t wave, uint32_t vertices, uint32_t primitives,
                      uint32_t passes, uint32_t host, uint32_t inv_limit,
                      uint32_t x_limit, bool require32) {
    if (!astro_turnip_auto || !Measured(hash, vertices, primitives, passes) ||
        logical != GuestThreads || wave != GuestWave || host != 64u)
        return {host, false};
    if (require32 && inv_limit >= GuestThreads / 2 && x_limit >= GuestThreads / 2)
        return {32u, false};
    return {host, true};
}
}
