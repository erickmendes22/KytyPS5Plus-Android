#include "graphics/host_gpu/renderer/pipeline/sampledDepthMetadataPolicy.h"
#include "graphics/host_gpu/renderer/cache/ColorMetadataFillProof.h"

#include <cassert>
#include <cstdint>

using Libs::Graphics::IsSupportedDepthMetadataControl;

// The actual offending Demon descriptor has WORD6 == 0x00000003:
// the low byte is a mip-stats counter and compression is disabled.
// Canonical guest T# format matches the PC KytyPS5 reference, including
// MIP_STATS_CNT_EN in WORD5 and the narrower reserved-bit mask in WORD1.
static_assert(Libs::Graphics::CanonicalTextureField1ReservedMask == 0x20000000u);
static_assert(Libs::Graphics::CanonicalTextureField5(0u, 0u, false) == 0u);
static_assert(Libs::Graphics::CanonicalTextureField5(2u, 4u, false) == 0x00200040u);
static_assert(Libs::Graphics::CanonicalTextureField5(2u, 4u, true) == 0x02200040u);

static_assert(IsSupportedDepthMetadataControl(0x00000003u, false, false));
static_assert(IsSupportedDepthMetadataControl(0x00000000u, false, false));
static_assert(IsSupportedDepthMetadataControl(0x00080003u, false, false));

// Compressed depth still requires properly encoded HTILE controls; the low
// eight counter bits are ignored and the rest remain strictly validated.
static_assert(IsSupportedDepthMetadataControl(0x00280003u, true, false));
static_assert(IsSupportedDepthMetadataControl(0x002804ffu, true, true));
static_assert(!IsSupportedDepthMetadataControl(0x00000003u, true, false));
static_assert(!IsSupportedDepthMetadataControl(0x00200003u, true, false));
static_assert(!IsSupportedDepthMetadataControl(0x002804ffu, true, false));

static void CheckColorMetadataFillProof() {
    using Libs::Graphics::ColorMetadataFillProof::Table;
    for (unsigned code=0; code<256; ++code) {
        Table t;
        t.RecordFill(0x10000,0x4000,code*0x01010101u,7,1,2,3);
        for(unsigned j=0;j<4;++j) {
            auto* rec=t.Find(0x10000+j*0x1000,0x1000,1,2,3);
            assert(rec && rec->code==code && rec->tick==7);
        }
        assert(!t.Find(0x10000,0x4001,1,2,3));
        assert(!t.Find(0x10000,0x1000,2,2,3));
        assert(!t.Find(0x10000,0x1000,1,3,3));
        assert(!t.Find(0x10000,0x1000,1,2,4));
        t.Invalidate(0x14000,4);
        assert(t.Find(0x10000,0x4000,1,2,3));
        t.Invalidate(0x12004,4);
        assert(!t.Find(0x10000,0x1000,1,2,3));
        t.RecordFill(0x10000,0x4000,code*0x01010101u,7,1,2,3);
        t.RecordFill(0x11000,0x1000,0x01020304,7,1,2,3);
        assert(!t.Find(0x11000,0x1000,1,2,3));
        t.RecordFill(0x10000,0x4000,code*0x01010101u,7,1,2,3);
        t.Invalidate(0,0);
        assert(!t.Find(0x10000,0x4000,1,2,3));
    }
    Table t;
    t.RecordFill(UINT64_MAX-1,4,0xffffffff,1,1,2,3);
    assert(!t.Find(UINT64_MAX-1,4,1,2,3));
    for(unsigned i=0;i<9;++i)t.RecordFill(0x10000+0x1000*i,0x1000,0xffffffff,1+i,1,2,3);
    assert(!t.Find(0x10000,0x1000,1,2,3));
    assert(t.Find(0x18000,0x1000,1,2,3));
}

int main() {
    CheckColorMetadataFillProof();
    assert(IsSupportedDepthMetadataControl(3u, false, false));
    assert(!IsSupportedDepthMetadataControl(3u, true, false));
    return 0;
}
