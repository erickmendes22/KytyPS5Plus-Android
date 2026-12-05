#include "graphics/host_gpu/renderer/pipeline/sampledDepthMetadataPolicy.h"
#include "graphics/host_gpu/renderer/cache/ColorMetadataFillProof.h"
#include "graphics/host_gpu/renderer/cache/GpuColorMetadataPolicy.h"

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
        assert(t.Find(0x10000,0x1000,1,2,3));
        assert(t.Find(0x13000,0x1000,1,2,3));
        assert(!t.Find(0x12000,0x1000,1,2,3));
        assert(!t.Find(0x10000,0x4000,1,2,3));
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
    for(unsigned i=0;i<Table::Capacity;++i)t.RecordFill(0x10000+0x1000*i,0x1000,0xffffffff,1+i,1,2,3);
    assert(t.Find(0x10000,0x1000,1,2,3));
    t.RecordFill(0x10000+0x1000*Table::Capacity,0x1000,0xffffffff,100,1,2,3);
    assert(!t.Find(0x10000,0x1000,1,2,3));
    assert(t.Find(0x10000+0x1000*Table::Capacity,0x1000,1,2,3));
    using namespace Libs::Graphics::ColorMetadataFillProof;
    static_assert(CandidateRange(0x10000,0x6000));
    static_assert(!CandidateRange(0x10001,0x6000));
    static_assert(!CandidateRange(0x10000,0x11000));
    static_assert(!CandidateRange(UINT64_MAX-4095,4096));
    static_assert(Disjoint(0x10000,0x14000,0x4000));
    static_assert(!Disjoint(0x10000,0x13000,0x4000));
    static_assert(!Disjoint(UINT64_MAX-1,0x10000,4));
    // Exact-copy propagation retains the original byte and new writer tick.
    for (unsigned code=0;code<256;++code) {
        Table p;
        p.RecordFill(0x10000,0x2000,code*0x01010101u,7,1,2,3);
        const auto* s=p.Find(0x10000,0x2000,1,2,3);
        assert(s);
        const auto word=uint32_t(s->code)*0x01010101u;
        p.RecordFill(0x20000,0x2000,word,8,1,2,3);
        const auto* d=p.Find(0x20000,0x2000,1,2,3);
        assert(d && d->code==code && d->tick==8);
        assert(!p.Find(0x20000,0x2000,1,3,3));
        p.Invalidate(0x21000,4);
        assert(p.Find(0x20000,0x1000,1,2,3));
        assert(!p.Find(0x21000,1,1,2,3));
        assert(!p.Find(0x20000,0x2000,1,2,3));
    }
}

static void CheckMetadataFragmentModel() {
    using Libs::Graphics::ColorMetadataFillProof::Table;
    for(unsigned code=0;code<256;++code) {
        for(unsigned first=0;first<8;++first)for(unsigned last=first;last<8;++last) {
            Table table;
            constexpr uint64_t base=0x10000;
            table.RecordFill(base,8*4096,code*0x01010101u,9,1,2,3);
            const auto begin=base+first*4096+17, end=base+last*4096+23;
            table.Invalidate(begin,end-begin);
            for(unsigned page=0;page<8;++page) {
                auto* proof=table.Find(base+page*4096,4096,1,2,3);
                assert(bool(proof)==(page<first||page>last));
                if(proof)assert(proof->code==code && proof->tick==9);
            }
            assert(!table.Find(begin,1,1,2,3));
        }
    }
}
static void CheckAliasAndScan() {
    using namespace Libs::Graphics::GpuColorMetadataPolicy;
    assert(AliasAllows(true,false,20,true,false,false,true,19));
    assert(!AliasAllows(true,false,20,true,false,false,true,21));
    assert(!AliasAllows(true,false,20,true,false,false,false,19));
    assert(!AliasAllows(true,false,20,true,true,false,true,19));
    assert(!AliasAllows(true,false,20,false,false,true,true,0));
    assert(AliasAllows(false,true,0,false,true,false,true,0));
    assert(!AliasAllows(false,true,0,false,true,false,false,0));
    assert(!AliasAllows(false,true,0,true,false,false,true,19));
    assert(AliasAllows(true,false,20,false,false,false,false,0));
    for(unsigned flags=0;flags<64;++flags)
        for(uint64_t order=0;order<4;++order)
            for(uint64_t alias_order=0;alias_order<4;++alias_order) {
                const bool c=flags&1,d=flags&2,g=flags&4,ad=flags&8,p=flags&16,s=flags&32;
                const bool need=NeedsAliasLayout(c,d,order,g,ad,p,alias_order);
                assert(AliasAllows(c,d,order,g,ad,p,s,alias_order)==
                       AliasAllows(c,d,order,g,ad,p,need&&s,alias_order));
            }
    std::array<uint32_t,1024> words{};
    for(unsigned code=0;code<256;++code)for(unsigned mask=0;mask<64;++mask) {
        words.fill(code*0x01010101u);
        unsigned expected=6;
        for(unsigned i=0;i<Codes.size();++i)if(Codes[i]==code && (mask&(1u<<i)))expected=i;
        assert(Scan(words,mask)==expected);
    }
    for(unsigned byte=0;byte<4096;++byte) {
        words.fill(0x40404040u);words[byte/4]^=1u<<((byte%4)*8u);
        assert(Scan(words,63)==6);
    }
}
int main() {
    CheckAliasAndScan();
    CheckMetadataFragmentModel();
    CheckColorMetadataFillProof();
    assert(IsSupportedDepthMetadataControl(3u, false, false));
    assert(!IsSupportedDepthMetadataControl(3u, true, false));
    return 0;
}
