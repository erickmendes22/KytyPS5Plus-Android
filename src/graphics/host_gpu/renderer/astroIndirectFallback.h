#pragma once

namespace Libs::Graphics::AstroIndirect {
// A speculative native mesh variant must not consume the guest packet while
// its shader is pending. No draw was emitted on this branch; let the original
// CPU path decide and execute the draw using its authoritative arguments.
constexpr bool PendingNeedsCpuFallback(bool astro, bool attempted_native_mesh,
                                       bool mesh_stage, bool programs_ready) {
    return astro && attempted_native_mesh && mesh_stage && !programs_ready;
}
} // namespace Libs::Graphics::AstroIndirect
