#include "graphics/host_gpu/renderer/astroAttachmentReopen.h"
#include "loader/astroPatchIdentity.h"
#include <cassert>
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
    unsigned cases=0;
    for (bool active:{false,true}) for (unsigned before=0;before<4;++before)
    for (unsigned after=before;after<5;++after) for (unsigned access=0;access<32;++access) {
        const auto expected=active && before==after && (access&writes) ? access:0u;
        assert(Reopen::MissingScope(active,before,after,access,writes)==expected);
        ++cases;
    }
    assert(Reopen::MissingScope(true,7,7,color,writes)==color);
    assert(Reopen::MissingScope(true,7,7,depth|shader,writes)==(depth|shader));
    assert(Reopen::MissingScope(true,7,8,color,writes)==0);
    assert(Reopen::MissingScope(true,7,7,shader,writes)==0);
    State a{1,0}, b{1,color}, c{2,color};
    Reopen::IgnoreScope(a); Reopen::IgnoreScope(b); Reopen::IgnoreScope(c);
    assert(a==b && !(a==c));
    std::printf("PASS: %u attachment-scope cases, exact byte-gate rejection, same-pass identity\n",cases);
}
