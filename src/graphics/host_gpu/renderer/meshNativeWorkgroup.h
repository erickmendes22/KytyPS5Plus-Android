#pragma once
#include <cstdint>

namespace Libs::Graphics::MeshNativeWorkgroup {
// Only sizes already handled by the mesh SPIR-V emitter. A wave64 on a
// subgroup32 runs both guest lane halves in the same physical invocation.
constexpr uint64_t Threads(uint64_t logical, uint32_t wave, uint32_t host) {
    if (!wave || !host || !logical) return UINT64_MAX;
    const uint64_t waves = logical / wave + (logical % wave != 0);
    const uint32_t lanes = host < wave ? host : wave;
    return waves > UINT64_MAX / lanes ? UINT64_MAX : waves * lanes;
}
constexpr uint32_t Select(uint64_t logical, uint32_t wave, uint32_t host,
                          uint32_t invocation_limit, uint32_t x_limit, bool can_require32) {
    // Keep the existing width unless the device can explicitly require 32
    // for the MESH stage. Never change the guest wave or output dimensions.
    if (!can_require32 || host != 64 || (wave != 32 && wave != 64)) return host;
    const auto limit = invocation_limit < x_limit ? invocation_limit : x_limit;
    if (Threads(logical, wave, 32) > limit) return host;
    if (wave == 32 || Threads(logical, wave, host) > limit) return 32;
    return host;
}
} // namespace Libs::Graphics::MeshNativeWorkgroup
