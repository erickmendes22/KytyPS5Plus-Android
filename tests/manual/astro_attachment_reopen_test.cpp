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
struct State { unsigned attachment; unsigned astro_reopen_access; bool operator==(const State&) const = default; };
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
    State a{1,0}, b{1,color}, c{2,color};
    Reopen::IgnoreScope(a); Reopen::IgnoreScope(b); Reopen::IgnoreScope(c);
    assert(a==b && !(a==c));
    assert(cases==1048560 && old_mismatches==524152);
    std::printf("PASS: %u coverage cases, %u old predicate mismatches, exact three-layer counterexample, byte gate and same-pass identity\n",cases,old_mismatches);
}
