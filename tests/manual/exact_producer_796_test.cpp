#include "graphics/host_gpu/renderer/ExactSmallProducerRead.h"
#include <cassert>
#include <cstdio>

using namespace Libs::Graphics::ExactSmallProducer;
constexpr uint64_t Base = 0x208880010ull;
int main() {
    constexpr std::array<uint32_t,12> sgprs{
        0x3005e0,0x40002,796,0x14004, uint32_t(Base),0x40002,796,0x14004,
        0x16ffe810,0x100002,1,0x4dfac};
    const auto shape = Describe(sgprs,13);
    assert(shape.Valid() && !Describe(sgprs,12).Valid());
    std::array<uint32_t,796> source{};
    for (unsigned i=0;i<source.size();++i) source[i]=0xd5710000u+i;
    struct Case { uint64_t shader; unsigned index; };
    constexpr Case cases[] = {{0x87f8e2aba008556dull,170},{0xacae9f33e95dd9c9ull,180},
        {0x1114dd977f3d0adbull,48}};
    ReadTable table;
    for (auto c:cases) {
        unsigned accepted=0;
        uint64_t seed_pairs=0;
        for (unsigned period=2;period<=796;++period) {
            assert(table.Arm(shape,source,std::array{796u,period,0u,0u},{1,2},5,1));
            const auto address=Base+4*c.index;
            auto* record=table.Find(address,4);
            assert(record);
            std::array out{0xffffffffu};
            assert(!table.Read(*record,c.shader,address+4,out));
            assert(!table.Read(*record,Lighting,address,out));
            if (table.Read(*record,c.shader,address,out)) {
                assert(out[0]==source[c.index%period]);
                // Replay independent lane and readfirstlane seeds against the
                // captured ISA's multiply-high and two unsigned corrections.
                const auto seeds=Libs::Graphics::ExactModuloCertificate::BoundSeeds(period);
                for (uint64_t first=seeds.low;first<=seeds.high;++first) {
                    const uint32_t product=uint32_t(0u-period)*uint32_t(first);
                    const uint32_t correction=uint32_t((first*product)>>32);
                    for (uint64_t lane=seeds.low;lane<=seeds.high;++lane) {
                        const uint32_t adjusted=uint32_t(lane+correction);
                        const uint32_t quotient=uint32_t((uint64_t(adjusted)*c.index)>>32);
                        uint32_t index=c.index-quotient*period;
                        if (index>=period) index-=period;
                        if (index>=period) index-=period;
                        assert(index<source.size() && source[index]==out[0]);
                        ++seed_pairs;
                    }
                }
                ++accepted;
            } else assert(out[0]==0xffffffffu);
            table.Invalidate(address,4);
            assert(!table.Find(address,4));
        }
        std::printf("index=%u accepted=%u refused=%u seed_pairs=%llu\n",c.index,accepted,795-accepted,
                    static_cast<unsigned long long>(seed_pairs));
        assert(accepted==(c.index==170?456u:c.index==180?436u:700u));
    }
}
