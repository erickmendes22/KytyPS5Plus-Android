#include "graphics/host_gpu/gpuMemoryBudget.h"
#include "graphics/host_gpu/renderer/cache/GpuColorMetadataPolicy.h"
#include <cassert>
#include <cstdio>
#include <array>
#include <optional>
using namespace Libs::Graphics;
int main() {
    unsigned policy=0,versions=0,words=0;
    for(unsigned flags=0;flags<128;++flags){
        const bool want=flags==1;
        assert(GpuBudget::AstroAlternateEligible(flags&1,flags&2,flags&4,flags&8,flags&16,flags&32,flags&64)==want);
        ++policy;
    }
    for(uint64_t live=0;live<=6144;live+=64)
    for(uint64_t head=0;head<=4096;head+=64){
        const auto want=live>=3686 && head<2048;
        assert(GpuBudget::AstroTrimAlternates(live<<20,3686ull<<20,head<<20)==want);
        assert(!GpuBudget::AstroTrimAlternates(live<<20,3686ull<<20,std::nullopt));++policy;
    }
    for(uint64_t writer=0;writer<18;++writer)
    for(uint64_t current=0;current<18;++current)
    for(uint64_t known=0;known<18;++known)
    for(unsigned flags=0;flags<4;++flags){
        bool want=writer!=0&&writer<=known&&writer<current&&flags==3;
        assert(GpuColorMetadataPolicy::CompletedWord(writer,known,current,flags&1,flags&2)==want);++versions;
    }
    // Reference covers partial authority and nonuniform content independently.
    for(unsigned mask=0;mask<64;++mask)
    for(unsigned pattern=0;pattern<256;++pattern)
    for(unsigned valid=0;valid<8;++valid){
        std::array<uint32_t,3> data{0,0,0};
        data[pattern%3]=uint32_t(pattern)*0x01010101u;
        if(pattern&1)data[(pattern+1)%3]^=0x01000000u;
        auto reject=[&](uint32_t word){
            auto code=word&255u;
            if(word!=code*0x01010101u)return true;
            switch(code){case 0:return !(mask&1);case 16:return !(mask&2);case 32:return !(mask&4);
            case 64:return !(mask&8);case 128:return !(mask&16);case 192:return !(mask&32);default:return true;}
        };
        bool expected=false;
        for(unsigned i=0;i<3;++i)if((valid&(1u<<i))&&reject(data[i]))expected=true;
        const bool actual=GpuColorMetadataPolicy::ProbeNoClear(12,mask,[&](uint64_t off,uint32_t& out){
            const auto i=unsigned(off/4);out=data[i];return bool(valid&(1u<<i));
        });
        assert(actual==expected);++words;
    }
    // Concrete #988 no-clear witnesses: 0xff first word and differing last byte.
    assert(GpuColorMetadataPolicy::ProbeNoClear(8192,1,[](uint64_t o,uint32_t& w){w=0xffffffffu;return o==0;}));
    assert(GpuColorMetadataPolicy::ProbeNoClear(4096,1,[](uint64_t o,uint32_t& w){w=0x04000000u;return o==4092;}));
    assert(!GpuColorMetadataPolicy::ProbeNoClear(4096,1,[](uint64_t,uint32_t& w){w=0;return true;}));
    std::printf("Astro alternate policy: %u cases; UFC completed-version: %u cases; no-clear proof: %u cases\n",policy,versions,words);
}
