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
// Equal batches of whole guest waves. Native execution is refused when even
// one wave cannot fit; a non-divisor would leave an incomplete final batch.
constexpr uint32_t Passes(uint64_t logical,uint32_t wave,uint32_t host,uint32_t invocation_limit,uint32_t x_limit) {
    if(!logical || (wave!=32u && wave!=64u) || (host!=wave && !(wave==64u&&host==32u)) ||
       logical%wave || logical/wave>UINT32_MAX) return 0;
    const uint32_t waves=static_cast<uint32_t>(logical/wave);
    const uint32_t limit=invocation_limit<x_limit?invocation_limit:x_limit;
    if(limit<host)return 0;
    for(uint32_t passes=1;passes<=waves && passes<=8u;++passes)
        if(waves%passes==0 && uint64_t(waves/passes)*host<=limit)return passes;
    return 0;
}
struct Plan { uint32_t host=0,passes=0; };
constexpr Plan SelectPasses(uint64_t logical,uint32_t wave,uint32_t host,
    uint32_t inv,uint32_t x,bool can_require32) {
    Plan result{host,Passes(logical,wave,host,inv,x)};
    if(can_require32 && host==64u) {
        const auto p=Passes(logical,wave,32u,inv,x);
        if(p && (!result.passes || p<result.passes || wave==32u))result={32u,p};
    }
    return result;
}
} // namespace Libs::Graphics::MeshNativeWorkgroup
