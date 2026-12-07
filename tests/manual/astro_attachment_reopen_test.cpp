#include "graphics/host_gpu/renderer/astroAttachmentReopen.h"
#include "loader/astroPatchIdentity.h"
#include <cassert>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <vector>

namespace Reopen = Libs::Graphics::AstroAttachmentReopen;
namespace Patch = Loader::AstroPatchIdentity;
struct Write { uint64_t source_address; std::vector<uint8_t> off,on; };
struct State { unsigned attachment; unsigned astro_reopen_access; Reopen::PassEvidence astro_reopen_evidence {}; bool operator==(const State&) const = default; };
int main() {
    const Write patch{0x73eb993,
        {0x45,0x84,0xf6,0x0f,0x84,0xed,0x08,0,0,0x45,0x31,0xf6,0x4c,0x8d,0x3d,0xea,0x78,0xa4,1,0x41,0xb4,0x30},
        {0x45,0x84,0xf6,0xe9,0xee,0x08,0,0,0x90,0x45,0x31,0xf6,0x4c,0x8d,0x3d,0xea,0x78,0xa4,1,0x41,0xb4,0x30}};
    assert(!Patch::NonTiledApplied());
    assert(Patch::ContainsNonTiled("PPSA21564","01.007.000",std::vector{patch}));
    assert(!Patch::ContainsNonTiled("PPSA21567","01.007.000",std::vector{patch}));
    assert(!Patch::ContainsNonTiled("PPSA21564","01.008.000",std::vector{patch}));
    auto corrupt=patch;
    for (size_t i=0;i<patch.on.size();++i) {
        corrupt=patch; corrupt.on[i]^=1;
        assert(!Patch::ContainsNonTiled("PPSA21564","01.007.000",std::vector{corrupt}));
        corrupt=patch; corrupt.off[i]^=1;
        assert(!Patch::ContainsNonTiled("PPSA21564","01.007.000",std::vector{corrupt}));
    }
    corrupt=patch; corrupt.source_address++;
    assert(!Patch::ContainsNonTiled("PPSA21564","01.007.000",std::vector{corrupt}));
    assert(!Patch::ContainsNonTiled("PPSA21564","01.007.000",std::vector<Write>{}));
    Patch::non_tiled_applied.store(true); assert(Patch::NonTiledApplied());
    Patch::ResetNonTiled(); assert(!Patch::NonTiledApplied());
    constexpr unsigned writes=2|8, color=1|2, depth=4|8, shader=16;
    unsigned cases=0, old_mismatches=0;
    for (unsigned n=1;n<=16;++n) {
        for (unsigned mask=0;mask<(1u<<n);++mask) {
            const unsigned covered=std::popcount(mask);
            for (unsigned access:{0u,1u,4u,shader,color,depth,depth|shader,color|depth}) {
                Reopen::Coverage<unsigned> c {};
                for (unsigned layer=0;layer<n;++layer) {
                    c.Observe((mask & (1u<<layer))!=0, access, writes);
                }
                const unsigned expected=covered<n && (access&writes) ? access : 0u;
                const unsigned old=covered==0 && (access&writes) ? access : 0u;
                assert(c.selected==n && c.barriered==covered && c.missing==expected);
                assert(c.Mixed()==(covered>0 && covered<n && expected!=0));
                Reopen::PassEvidence evidence {};
                evidence.Observe(c, {.address=0x528c30000,.version=17,.tick=11137,.frame=22,.shader=9,
                    .base_level=0,.levels=1,.base_layer=0,.layers=n});
                assert(evidence.old_access==old && evidence.Added(expected)==(expected&~old));
                assert(evidence.ranges==1 && evidence.multi==(n>1) && evidence.mixed==unsigned(c.Mixed()));
                assert(evidence.sample.selected==n && evidence.sample.barriered==covered);
                old_mismatches += old!=expected;
                ++cases;
            }
        }
    }
    Reopen::Coverage<unsigned> mixed {};
    mixed.Observe(false,depth,writes);
    mixed.Observe(false,depth,writes);
    mixed.Observe(true,depth,writes);
    assert(mixed.Mixed() && mixed.missing==depth);
    Reopen::Coverage<unsigned> inactive {};
    assert(!inactive.Mixed() && inactive.missing==0);
    unsigned aggregate_cases=0;
    for (unsigned a:{0u,color,depth,depth|shader,color|depth})
    for (unsigned b:{0u,color,depth,depth|shader,color|depth})
    for (unsigned ma=0;ma<8;++ma) for (unsigned mb=0;mb<8;++mb) {
        Reopen::Coverage<unsigned> x {}, y {};
        for (unsigned i=0;i<3;++i) {
            x.Observe((ma & (1u<<i))!=0,a,writes);
            y.Observe((mb & (1u<<i))!=0,b,writes);
        }
        Reopen::PassEvidence e {};
        e.Observe(x,{.address=1}); e.Observe(y,{.address=2});
        const unsigned actual=(ma==7?0:a)|(mb==7?0:b);
        const unsigned old=(ma==0?a:0)|(mb==0?b:0);
        assert((x.missing|y.missing)==actual && e.old_access==old && e.Added(actual)==(actual&~old));
        assert(e.ranges==2 && e.multi==2 && e.mixed==unsigned(x.Mixed())+unsigned(y.Mixed()));
        assert(e.sample.address==(!x.Mixed()&&y.Mixed()?2u:1u));
        ++aggregate_cases;
    }
    Reopen::Coverage<unsigned> full {}, skipped {};
    full.Observe(true,depth,writes); skipped.Observe(false,depth,writes);
    Reopen::PassEvidence e {};
    e.Observe(full,{.address=1}); e.Observe(mixed,{.address=2});
    assert(e.sample.address==2 && e.Added(depth)==depth);
    e.Observe(skipped,{.address=3});
    assert(e.Added(depth)==0 && e.mixed==1 && e.sample.address==2);
    Reopen::PassEvidence disabled {};
    disabled.Observe(inactive,{.address=999});
    assert(disabled.ranges==0 && disabled.sample.address==0);
    State a{1,0}, b{1,color,e}, c{2,color,e};
    Reopen::IgnoreScope(a); Reopen::IgnoreScope(b); Reopen::IgnoreScope(c);
    assert(a==b && !(a==c));
    assert(cases==1048560 && old_mismatches==524152 && aggregate_cases==1600);
    std::printf("PASS: %u coverage cases, %u old predicate mismatches, %u aggregate scope controls, exact three-layer counterexample, byte gate and same-pass identity\n",cases,old_mismatches,aggregate_cases);
}
