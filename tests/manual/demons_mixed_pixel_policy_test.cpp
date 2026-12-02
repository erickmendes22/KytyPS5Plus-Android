#include "graphics/host_gpu/renderer/demonsMixedPixelPolicy.h"
#include "graphics/host_gpu/renderer/demonsSrtHotPolicy.h"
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
    namespace Hot = Libs::Graphics::DemonsSrtHot;
    constexpr auto late = uint64_t{0x87f8e2aba008556dull};
    static_assert(!Hot::LateScalarConsumer(0x87f8e2ab12345678ull));
    assert(!Hot::ObservedSlowScalar(late));
    Hot::ObserveSlowScalar(late,16);assert(!Hot::ObservedSlowScalar(late));
    Hot::ObserveSlowScalar(late,4);assert(Hot::ObservedSlowScalar(late));
    assert(!Hot::ObservedSlowScalar(late^1u));
    static_assert(Hot::LateScalarConsumer(late));
    static_assert(Hot::ScalarConsumer(late));
    static_assert(!Hot::LateScalarConsumer(late ^ (uint64_t{1} << 32)));
    static_assert(!Hot::ScalarConsumer(Hot::Consumers[0]));
    assert(Hot::Hint(late) == 0); // never trust a guessed address
    assert(Hot::Observe(late,0x2080002a8ull,16) == nullptr);
    assert(Hot::Hint(late) == 0);
    assert(Hot::Observe(late,0x2080002a8ull,4) != nullptr);
    assert(Hot::Hint(late) == 0x2080002a8ull);
    Hot::Claim(0x22e0328668b00aa3ull,0x208000000ull,4096,100);
    assert(Hot::Lookup(late)->writer == 0x22e0328668b00aa3ull);
    assert(Hot::Lookup(late)->tick == 100);
    assert(Hot::WantCode(late));
    assert(Hot::Observe(late,0x2080012a8ull,4) != nullptr);
    assert(Hot::Hint(late) == 0x2080012a8ull);
    assert(Hot::Lookup(late)->writer == 0); // address changes invalidate provenance
    assert(!OrderedWriter(late,99,100)); // legacy predicate unchanged
    assert(OrderedObservedNativeWord(true,99,100));
    assert(OrderedObservedNativeWord(true,100,100));
    assert(!OrderedObservedNativeWord(true,0,100));
    assert(!OrderedObservedNativeWord(true,101,100));
    assert(!OrderedObservedNativeWord(false,99,100));
}
