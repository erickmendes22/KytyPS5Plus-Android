#include "graphics/host_gpu/renderer/ProducerSamplerDomain.h"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <set>
using namespace Libs::Graphics::ProducerSamplerDomain;
namespace Cert = Libs::Graphics::ExactModuloCertificate;

// Independent per-seed interpretation of the captured producer's integer
// sequence, followed by the native 32-bit formatted load address checks.
// The implementation uses quotient intervals; the oracle enumerates actual
// lane seeds. All four words keep the same scalar correction.
static uint32_t Reference(uint32_t index, uint32_t period, uint32_t first_seed,
                          uint32_t lane_seed, uint32_t prefix) {
    const uint32_t neg_mul = uint32_t(uint64_t{uint32_t(0u-period)} * first_seed);
    const uint32_t high = uint32_t((uint64_t{neg_mul} * first_seed) / 4294967296ull);
    const uint32_t corrected = lane_seed + high;
    const uint32_t quotient = uint32_t((uint64_t{corrected} * index) / 4294967296ull);
    auto i = uint32_t(index - uint32_t(uint64_t{quotient} * period));
    for (int c=0;c<2;++c) if (i>=period) i-=period;
    const uint32_t address = uint32_t(uint64_t{i}*4u) + prefix;
    if (address < prefix || address > UINT32_MAX-3u || address+3u >= prefix+Words*4u)
        return Zero;
    return (address-prefix)/4u;
}
int main() {
    uint64_t scalar_cases=0, tuple_cases=0, domains=0;
    size_t max_domain=0;
    std::array<uint32_t,Words> source{};
    for (uint32_t i=0;i<Words;++i) source[i]=0xa5a50000u+i; // injective, not sampled descriptors
    for (auto first : SamplerOffsets) for (uint32_t p=2;p<=Words;++p) {
        const auto seeds=Cert::BoundSeeds(p);
        const auto& actual=Get(p,first);
        std::set<IndexTuple> oracle;
        for(uint64_t scalar=seeds.low;scalar<=seeds.high;++scalar) {
            std::array<std::set<uint32_t>,4> choices;
            for(uint64_t lane=seeds.low;lane<=seeds.high;++lane) for(uint32_t w=0;w<4;++w) {
                const auto a=Reference(first+w,p,uint32_t(scalar),uint32_t(lane),0);
                assert(a==Reference(first+w,p,uint32_t(scalar),uint32_t(lane),252));
                choices[w].insert(a);++scalar_cases;
            }
            for(auto a:choices[0])for(auto b:choices[1])for(auto c:choices[2])for(auto d:choices[3])
                oracle.insert({a,b,c,d});
        }
        assert(std::ranges::equal(actual,oracle));
        const auto table=Mirror(source,actual);
        for(const auto& t:oracle){
            Descriptor value{};for(uint32_t w=0;w<4;++w)if(t[w]!=Zero)value[w]=source[t[w]];
            const auto ordinal=Find(table,value);assert(ordinal!=UINT32_MAX && table[ordinal]==value);
            ++tuple_cases;
        }
        max_domain=std::max(max_domain,actual.size());++domains;
        // No mask on any of the four fields; the entire 128-bit key matters.
        for(uint32_t w=0;w<4;++w){auto absent=table.front();absent[w]^=0x01000000u;
            assert(Find(table,absent)==UINT32_MAX);}
    }
    assert(domains==358 && max_domain==17);
    assert(Get(0,40).empty() && Get(181,48).empty());
    auto all_same=source;all_same.fill(0);assert(Mirror(all_same,Get(2,40)).size()==1);
    std::printf("domains=%llu scalar_seed_pairs=%llu complete_tuples=%llu max_candidates=%zu\n",
        (unsigned long long)domains,(unsigned long long)scalar_cases,
        (unsigned long long)tuple_cases,max_domain);
}
