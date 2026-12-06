#include "graphics/host_gpu/renderer/astroIndirectFallback.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

int main() {
    using namespace Libs::Graphics::AstroIndirect;
    unsigned cases = 0;
    // Reproduce the actual pre-install state: an allocated module has
    // ID zero until the cache installs it, so operator bool is false.
    for (unsigned mask=0; mask<64; ++mask) {
        const bool astro=mask&1, mesh=mask&2, indirect=mask&4, witness=mask&8;
        const bool module=mask&16, assigned=mask&32;
        const bool measured=MeasuredNativeInstall(astro,mesh,indirect,witness?WitnessMesh:0);
        const bool installed_ready=module && assigned;
        assert(measured==((mask&15)==15));
        assert(RefuseBeforeInstall(measured,module,installed_ready)==
            (measured?!module:!installed_ready));
        ++cases;
    }
    assert(!RefuseBeforeInstall(true,true,false));
    assert(RefuseBeforeInstall(true,false,false));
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
