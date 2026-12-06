#include "graphics/host_gpu/renderer/astroIndirectFallback.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

int main() {
    using namespace Libs::Graphics::AstroIndirect;
    unsigned cases = 0;
    for (unsigned mask=0; mask<16; ++mask) {
        const bool astro=mask&1, native=mask&2, mesh=mask&4, ready=mask&8;
        assert(PendingNeedsCpuFallback(astro,native,mesh,ready) == (mask==7));
        ++cases;
    }
    for (unsigned mask=0; mask<64; ++mask) {
        assert(SkipRejectedPreparation(mask&1, mask&2, mask&4, mask&8,
                    mask&16 ? WitnessMesh : 0, mask&32 ? WitnessPixel : 0) == (mask==61));
        ++cases;
    }
    for (unsigned slot=0; slot<8; ++slot) {
        for (uint64_t bytes : {0ull, 19ull, 20ull, 21ull, 24ull, 2097152ull, 2097156ull}) {
            assert(CaptureAllowed(true,true,WitnessMesh,bytes,slot) ==
                (slot<4 && (bytes==20 || bytes==24 || bytes==2097152)));
            assert(!CaptureAllowed(false,true,WitnessMesh,bytes,slot));
            assert(!CaptureAllowed(true,false,WitnessMesh,bytes,slot));
            assert(!CaptureAllowed(true,true,0,bytes,slot));
            cases+=4;
        }
    }
    std::printf("Astro native indirect fallback and bounded capture policy: %u cases\n", cases);
}
