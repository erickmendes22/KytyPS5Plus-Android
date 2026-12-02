#include "graphics/host_gpu/renderer/demonsMixedPixelPolicy.h"
#include <cassert>
#include <initializer_list>
using namespace Libs::Graphics::DemonsMixedPixel;
int main() {
    for (auto shader : {Lighting, Composite, uint64_t{42}}) {
        assert(!OrderedWriter(shader,0,100));
        assert(!OrderedWriter(shader,101,100));
        assert(OrderedWriter(shader,100,100));
        assert(OrderedWriter(shader,99,100) == Consumer(shader));
    }
    assert(MayReadCompletedPage(false,true,0,100));
    assert(MayReadCompletedPage(false,true,100,100));
    assert(!MayReadCompletedPage(true,true,100,100));
    assert(MayReadCompletedPage(true,false,101,100));
    assert(!MayReadCompletedPage(false,false,100,100));
    assert(CanRetryNative(4,true));
    assert(!CanRetryNative(4,false));
    assert(!CanRetryNative(8,true));
    assert(!CanRetryNative(0,true));
}
