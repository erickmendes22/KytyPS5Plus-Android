#include "graphics/guest_gpu/command_processor/demons038Policy.h"
#include <cassert>
#include <cstdio>
#include <array>
using namespace Libs::Graphics::Demons038;
int main() {
    unsigned cases = 0;
    for (unsigned flags = 0; flags < 64; ++flags)
        for (uint32_t count = 0; count <= 12; ++count)
            for (uint32_t stride : {0u, 16u, 20u, 24u, 32u})
                for (uint32_t offset : {0u, 20u, 0xffffff80u, 0xffffffecu, 0xffffffffu}) {
                    const bool got = SplitEligible(flags & 1, flags & 2, flags & 4,
                        count, stride, offset, flags & 8, flags & 16, flags & 32);
                    const bool expected = flags == 63 && count >= 1 && count <= 8 && stride == 20 &&
                        (0xffffffffull - offset) / 20 >= count - 1;
                    assert(got == expected);
                    if (got) {
                        for (uint32_t i = 0; i < count; ++i) {
                            const uint32_t child = offset + i * stride;
                            assert(uint64_t{child} == uint64_t{offset} + uint64_t{i} * 20);
                        }
                    }
                    ++cases;
                }
    for (unsigned flags = 0; flags < 8; ++flags)
        for (uint32_t cap : {0u, 16777216u, HistoricalIndexCapacity, HistoricalIndexCapacity + 1})
            for (uint64_t bytes : {uint64_t{0}, uint64_t{64} * 1024 * 1024, HistoricalIndexBytes, HistoricalIndexBytes + 4}) {
                assert(LargeIndexEligible(flags & 1, cap, bytes, flags & 2, flags & 4) ==
                       (flags == 7 && cap == HistoricalIndexCapacity && bytes == HistoricalIndexBytes));
                ++cases;
            }
    for (unsigned flags = 0; flags < 32; ++flags) {
        const bool expected = !(flags & 28) && ((flags & 1) || !(flags & 2));
        assert(LargeIndexBackingEligible(flags & 1, flags & 2, flags & 4,
                                         flags & 8, flags & 16) == expected);
        ++cases;
    }
    std::printf("DS 0x38 split and range policy: %u cases\n", cases);
}
