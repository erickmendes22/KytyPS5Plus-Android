#pragma once
#include <cstdint>

namespace Libs::Graphics::AstroIndirect {
inline constexpr uint64_t WitnessMesh = 0xb03c8ebafcaca8b9ull;
inline constexpr uint64_t WitnessPixel = 0xa8f5e4f2e9a28cdbull;
inline constexpr uint32_t CaptureSlots = 4;
inline constexpr uint32_t MaxCaptureBytes = 2u * 1024u * 1024u;
// A VkShaderModule exists before the cache assigns its public shader ID.
// The measured native indirect witness must not use the installed-handle
// predicate in that phase. Preserve the existing scope for other variants.
constexpr bool MeasuredNativeInstall(bool astro, bool mesh, bool indirect, uint64_t hash) {
    return astro && mesh && indirect && hash == WitnessMesh;
}
constexpr bool RefuseBeforeInstall(bool measured, bool module_present, bool installed_ready) {
    return measured ? !module_present : !installed_ready;
}
constexpr bool CaptureAllowed(bool astro, bool native_mesh_stage, uint64_t mesh,
                              uint64_t bytes, uint32_t slot) {
    return astro && native_mesh_stage && mesh == WitnessMesh && bytes >= 20 &&
           bytes <= MaxCaptureBytes && bytes % 4 == 0 && slot < CaptureSlots;
}
} // namespace Libs::Graphics::AstroIndirect
