#include "graphics/host_gpu/renderer/pipeline/sampledDepthMetadataPolicy.h"
#include "graphics/host_gpu/renderer/cache/ColorMetadataFillProof.h"
#include "graphics/host_gpu/renderer/cache/GpuColorMetadataPolicy.h"
#include <vector>
#include <algorithm>

#include <cassert>
#include <cstdint>
#include <cstdio>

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
    t.RecordResolved(0x20000,0x4000,0x1000,0x3f,11,1,2,3);
    assert(!t.Find(0x20000,0x1000,1,2,3));
    assert(t.FindResolved(0x20000,0x4000,0x1000,0x09,1,2,3));
    assert(!t.FindResolved(0x21000,0x1000,0x1000,0x09,1,2,3));
    assert(!t.FindResolved(0x20000,0x4000,0x2000,0x09,1,2,3));
    assert(!t.FindResolved(0x20000,0x4000,0x1000,0x40,1,2,3));
    assert(!t.FindResolved(0x20000,0x4000,0x1000,0x09,1,2,4));
    t.Invalidate(0x23004,4);assert(!t.FindResolved(0x20000,0x4000,0x1000,0x09,1,2,3));
    t.RecordResolved(0x20000,0x4000,0x1000,1,11,1,2,3);
    assert(!t.FindResolved(0x20000,0x4000,0x1000,2,1,2,3));
}

static void CheckGpuMetadataScan() {
    using namespace Libs::Graphics::GpuColorMetadataPolicy;
    for(unsigned flags=0;flags<16;++flags) {
        const bool gpu=flags&1,on_back=flags&2,created=flags&4,idle=flags&8;
        assert(SerialOwner(gpu,on_back,created,idle)==(gpu&&!on_back&&(!created||idle)));
    }
    assert(SerialOwner(true,false,true,true)); // #962 drained, existing back thread
    // Shader's word/64-lane scan vs original byte-wise reference. Cover every
    // code, supported mask, and a mismatch in every byte of a 4KiB block.
    std::vector<uint32_t> words(1024);
    uint64_t cases=0;
    for(unsigned code=0;code<256;++code)for(unsigned mask=0;mask<64;++mask) {
        std::fill(words.begin(),words.end(),code*0x01010101u);
        const bool expected=std::find(Codes.begin(),Codes.end(),code)!=Codes.end() &&
            (mask & (1u<<std::distance(Codes.begin(),std::find(Codes.begin(),Codes.end(),code))));
        auto result=Scan(words,mask);
        assert((result<6)==expected);
        const auto draw=ClearDraw(result);
        assert(draw[0]==(expected?3u:0u) && draw[1]==(expected?1u:0u) && !draw[2] && !draw[3]);++cases;
    }
    for(unsigned i=0;i<4096;++i) {
        std::fill(words.begin(),words.end(),0x40404040u);
        words[i/4]^=1u<<((i%4)*8u);
        assert(Scan(words,63)==6);++cases;
    }
    for(unsigned code:Codes) {
        std::fill(words.begin(),words.end(),code*0x01010101u);
        assert(Scan(words,63)<6);
        std::fill(words.begin(),words.end(),0xffffffffu);
        assert(Scan(words,63)==6);
    }
    assert(Scan({},63)==6);
    std::printf("GPU metadata policy: %llu differential code/mask/mismatch cases\n",static_cast<unsigned long long>(cases));
}
int main() {
    CheckColorMetadataFillProof();
    CheckGpuMetadataScan();
    assert(IsSupportedDepthMetadataControl(3u, false, false));
    assert(!IsSupportedDepthMetadataControl(3u, true, false));
    return 0;
}
