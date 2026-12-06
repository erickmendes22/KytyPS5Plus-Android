#include "graphics/host_gpu/renderer/astroIndirectFallback.h"
#include <cassert>
#include <cstdio>

int main() {
    using Libs::Graphics::AstroIndirect::PendingNeedsCpuFallback;
    unsigned cases = 0;
    for (unsigned mask=0; mask<16; ++mask) {
        const bool astro=mask&1, native=mask&2, mesh=mask&4, ready=mask&8;
        assert(PendingNeedsCpuFallback(astro,native,mesh,ready) == (mask==7));
        ++cases;
    }
    std::printf("Astro native indirect pending policy: %u cases\n", cases);
}
