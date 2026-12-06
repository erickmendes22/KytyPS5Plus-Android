#include "graphics/host_gpu/renderer/cache/ColorMetadataFillProof.h"
#include "graphics/host_gpu/renderer/cache/GpuColorMetadataPolicy.h"
#include "graphics/host_gpu/renderer/ProvenPublication.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <vector>
using namespace Libs::Graphics;
struct Row {uint64_t batch,address,bytes,writer,tick,backing,mapping,owner,wait_us; unsigned code; uint64_t run; int64_t mismatch; bool clear,exact;};
static constexpr Row rows[]={
#include "ufc984_rows.inc"
};
int main() {
    unsigned positives=0,negatives=0,missing=0,conditional=0,refusals=0;
    uint64_t conditional_us=0,total_us=0,open_us=0,closed_us=0;
    for(const auto& r:rows) {
        const bool legacy=r.code==0 && r.run==r.bytes && r.mismatch==-1;
        assert(legacy==r.clear);
        assert(ProvenPublication::WholePages(r.address,r.bytes,4096,65536));
        ColorMetadataFillProof::Table table;
        auto proof=[&](uint64_t backing,uint64_t mapping,uint64_t owner,uint64_t writer){
            uint8_t code=255;
            return r.exact && table.Prove(r.address,r.bytes,backing,mapping,owner,code,
                [&](uint64_t,uint64_t,uint64_t tick){return tick==writer;}) && code==0;
        };
        assert(!proof(r.backing,r.mapping,r.owner,r.writer));++missing;
        total_us+=r.wait_us;
        if(!legacy) {++negatives;continue;}
        ++positives;
        // This controlled complete producer is injected explicitly. The old
        // capture has no such producer certificate: do NOT label it observed.
        std::vector<uint8_t> native(r.bytes+8192,0xff);
        std::fill(native.begin(),native.end(),uint8_t{0});
        auto independently_uniform=std::all_of(native.begin()+4096,native.begin()+4096+r.bytes,
                                                [](uint8_t b){return b==0;});
        assert(independently_uniform);
        assert(ColorMetadataFillProof::ProducerRange(r.address-4096,r.bytes+8192));
        table.RecordFill(r.address-4096,r.bytes+8192,0,r.writer,r.backing,r.mapping,r.owner);
        unsigned phase=0;
        const bool ok=GpuColorMetadataPolicy::MaterializeCertifiedZeroSlice(true,
            [&]{assert(phase==0);phase=1;return proof(r.backing,r.mapping,r.owner,r.writer);},
            [&]{assert(phase==1);phase=2;},[&]{assert(phase==2);phase=3;});
        assert(ok && phase==3);++conditional;conditional_us+=r.wait_us;
        if(r.tick==r.writer)open_us+=r.wait_us;else closed_us+=r.wait_us;
        assert(!proof(r.backing+1,r.mapping,r.owner,r.writer));++refusals;
        assert(!proof(r.backing,r.mapping+1,r.owner,r.writer));++refusals;
        assert(!proof(r.backing,r.mapping,r.owner+1,r.writer));++refusals;
        assert(!proof(r.backing,r.mapping,r.owner,r.writer+1));++refusals;
        table.Invalidate(r.address+r.bytes/2,4);
        assert(!proof(r.backing,r.mapping,r.owner,r.writer));++refusals;
        table.RecordFill(r.address+r.bytes/2,4,0xffffffffu,r.writer+1,r.backing,r.mapping,r.owner);
        assert(!proof(r.backing,r.mapping,r.owner,r.writer));++refusals;
    }
    uint64_t geometry=0;
    for(uint64_t address=4096;address<8192;address+=4)
        for(uint64_t bytes=4;bytes<=12288;bytes+=4){
            const bool reference=((address+4095)/4096+1)*4096<=address+bytes;
            assert(ColorMetadataFillProof::ProducerRange(address,bytes)==reference);++geometry;
        }
    assert(!ColorMetadataFillProof::ProducerRange(0,4096));
    assert(!ColorMetadataFillProof::ProducerRange(4097,8192));
    assert(!ColorMetadataFillProof::ProducerRange(4096,(1u<<20)+4));
    assert(!ColorMetadataFillProof::ProducerRange(UINT64_MAX-3,4096));
    assert(ColorMetadataFillProof::ProducerRange(4100,131072));
    assert(positives==43 && negatives==11 && missing==54 && conditional==43);
    assert(conditional_us==146588 && total_us==146657 && open_us==145941 && closed_us==647);
    std::printf("observed: 43 zero clears / 11 no-clear; actual certificates present: 0/43\n");
    std::printf("controlled producer: %u/43 admitted, %u mutation/version refusals, %llu geometry cases\n",conditional,refusals,(unsigned long long)geometry);
    std::printf("conditional recoverable sample wait: %llu/%llu us (open %llu, closed %llu); not measured FPS\n",(unsigned long long)conditional_us,(unsigned long long)total_us,(unsigned long long)open_us,(unsigned long long)closed_us);
}
