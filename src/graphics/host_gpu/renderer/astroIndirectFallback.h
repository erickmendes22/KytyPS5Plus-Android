#pragma once
#include <cstdint>

namespace Libs::Graphics::AstroIndirect {
inline constexpr uint64_t WitnessMesh = 0xb03c8ebafcaca8b9ull;
inline constexpr uint64_t WitnessPixel = 0xa8f5e4f2e9a28cdbull;
inline constexpr uint32_t CaptureSlots = 4;
inline constexpr uint32_t MaxCaptureBytes = 2u * 1024u * 1024u;
// A speculative native mesh variant must not consume the guest packet while
// its shader is pending. No draw was emitted on this branch; let the original
// CPU path decide and execute the draw using its authoritative arguments.
constexpr bool PendingNeedsCpuFallback(bool astro, bool attempted_native_mesh,
                                       bool mesh_stage, bool programs_ready) {
    return astro && attempted_native_mesh && mesh_stage && !programs_ready;
}
// Only the observed native-direct pair, on an exact negative ABI key. Other
// pixel shaders may need barycentric emulation; keep their existing path.
constexpr bool SkipRejectedPreparation(bool astro, bool prewalk, bool pixel_active,
                                       bool rejected, uint64_t mesh, uint64_t pixel) {
    return astro && !prewalk && pixel_active && rejected &&
           mesh == WitnessMesh && pixel == WitnessPixel;
}
constexpr bool CaptureAllowed(bool astro, bool native_mesh_stage, uint64_t mesh,
                              uint64_t bytes, uint32_t slot) {
    return astro && native_mesh_stage && mesh == WitnessMesh && bytes >= 20 &&
           bytes <= MaxCaptureBytes && bytes % 4 == 0 && slot < CaptureSlots;
}
} // namespace Libs::Graphics::AstroIndirect
