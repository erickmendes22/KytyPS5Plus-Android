#include "graphics/host_gpu/renderer/cache/GpuColorMetadataPolicy.h"
#include "graphics/host_gpu/renderer/cache/ColorMetadataFillProof.h"
#include <cassert>
#include <cstdio>
#include <algorithm>
#include <array>
#include <random>
using namespace Libs::Graphics;
int main() {
    using G=GpuColorMetadataPolicy::SliceDecision;
    using GpuColorMetadataPolicy::ClassifySlice;
    assert(ClassifySlice(false,false,false)==G::Unresolved);
    assert(ClassifySlice(false,false,true)==G::Unresolved);
    assert(ClassifySlice(false,true,false)==G::NoClear);
    assert(ClassifySlice(false,true,true)==G::Unresolved);
    assert(ClassifySlice(true,true,true)==G::Clear);
    assert(ClassifySlice(true,true,false)==G::NoClear);
    ColorMetadataFillProof::Table t;
    t.RecordFill(0x10000,0x3000,0xffffffffu,7,1,1,11);
    t.RecordFill(0x20000,0x1000,0,8,1,1,22);
    t.Invalidate(0x20000,0x1000);
    assert(t.Find(0x10000,0x1000,1,1,11));
    assert(!t.Find(0x10000,0x1000,1,1,22));
    assert(!t.Find(0x10000,0x1000,1,2,11));
    t.Invalidate(0x11004,4);
    assert(t.Find(0x10000,0x1000,1,1,11));
    assert(t.Find(0x11000,1,1,1,11));
    assert(!t.Find(0x11004,4,1,1,11));
    assert(t.Find(0x11008,1,1,1,11));
    assert(!t.Find(0x11000,0x1000,1,1,11));
    assert(t.Find(0x12000,0x1000,1,1,11));
    // Repeated churn in an unrelated buffer must not evict a live proof.
    for(unsigned i=0;i<128;++i) {
        t.RecordFill(0x20000,0x1000,0,9+i,1,1,22);
        t.Invalidate(0x20000,0x1000);
    }
    assert(t.Find(0x10000,0x1000,1,1,11));
    assert(ClassifySlice(false,true,true,true)==G::NoClear);
    assert(ClassifySlice(false,false,true,true)==G::Unresolved);
    assert(ClassifySlice(true,true,true,true)==G::Unresolved);
    ColorMetadataFillProof::Table joined;
    joined.RecordFill(0x10000,0x1000,0,10,1,2,3);
    joined.RecordFill(0x11000,0x1000,0,11,1,2,3);
    uint8_t value=42;
    const auto exact=[](uint64_t p,uint64_t n,uint64_t writer){
        return n==0x1000 && ((p==0x10000 && writer==10)||(p==0x11000 && writer==11));
    };
    assert(joined.Prove(0x10000,0x2000,1,2,3,value,exact) && value==0);
    assert(!joined.Prove(0x10000,0x2000,1,2,4,value,exact));
    assert(!joined.Prove(0x10000,0x2000,1,3,3,value,exact));
    assert(!joined.Prove(0x10000,0x2000,1,2,3,value,
        [](uint64_t,uint64_t,uint64_t w){return w==10;}));
    joined.RecordFill(0x11000,0x1000,0xffffffffu,12,1,2,3);
    assert(!joined.Prove(0x10000,0x2000,1,2,3,value,[](auto,auto,auto){return true;}));
    joined.Invalidate(0x10004,4);
    assert(!joined.Prove(0x10000,0x1000,1,2,3,value,[](auto,auto,auto){return true;}));
    // Independent byte-level memory model; a certificate is never the oracle.
    struct Byte { uint64_t tick=0; uint8_t code=0; };
    constexpr uint64_t base=0x10000;
    constexpr unsigned B=4096,N=16*B;
    std::array<Byte,N> mem{};
    ColorMetadataFillProof::Table proof;
    std::mt19937 rng(977);
    unsigned admitted=0;
    for(unsigned tick=1;tick<=40000;++tick) {
        unsigned block=rng()%16, n=1+rng()%std::min(5u,16-block), off=block*B, len=n*B;
        const auto code=std::array<uint8_t,7>{0,0x10,0x20,0x40,0x80,0xc0,0xff}[rng()%7];
        if(rng()%4==0) {
            unsigned skip=rng()%len;off+=skip;len=1+rng()%std::min(128u,len-skip);
            proof.Invalidate(base+off,len);
            for(unsigned i=off;i<off+len;++i)mem[i]={};
        } else {
            const bool uniform=rng()%8!=0;
            proof.RecordFill(base+off,len,uint32_t(code)*0x01010101u^(uniform?0u:0x100u),tick,1,2,3);
            for(unsigned i=off;i<off+len;++i)mem[i]=uniform?Byte{tick,code}:Byte{};
        }
        for(unsigned q=0;q<10;++q) {
            unsigned x=q<4?off:(rng()%16)*B;
            unsigned size=q%3==0?1:q%3==1?std::min(B,N-x):1+rng()%std::min(4*B,N-x);
            const auto expected=mem[x].code;
            bool correct=q<8;
            for(unsigned i=x;i<x+size;++i)correct=correct&&mem[i].tick&&mem[i].code==expected;
            const auto verified=[&](uint64_t p,uint64_t count,uint64_t writer){
                if(q>=8 || p<base || p-base+count>N || !writer)return false;
                for(uint64_t i=p-base;i<p-base+count;++i)if(mem[i].tick!=writer)return false;
                return true;
            };
            uint8_t result=0x5a;
            const bool accepted=proof.Prove(base+x,size,1,2+(q==8),3+(q==9),result,verified);
            if(accepted){assert(correct&&result==expected);++admitted;}
            else assert(result==0x5a);
        }
    }
    assert(admitted==212769);
    unsigned resolved=0;
    for(unsigned i=0;i<200000;++i) {
        std::array<uint8_t,257> bytes;
        const uint8_t code=i%2==0?0:0xff;
        bytes.fill(code);
        if(rng()%2){bytes[1+rng()%256]^=1u;if(rng()%2)bytes.back()^=2u;}
        const bool uniform=std::all_of(bytes.begin(),bytes.end(),[&](auto b){return b==code;});
        const bool known=rng()%4!=0, full=known&&uniform&&rng()%2, last=rng()%3!=0;
        const bool different=known&&last&&bytes.back()!=code;
        const auto observed=ClassifySlice(full,known,code==0,different);
        if(observed!=G::Unresolved){assert((observed==G::Clear)==(code==0&&uniform));++resolved;}
    }
    assert(resolved>80000);
    // The expanded proof may use any authoritative fragment, including
    // neither endpoint. Check against a completely independent byte scan.
    unsigned old_noops=0,new_noops=0;
    for(unsigned j=0;j<20000;++j) {
        ColorMetadataFillProof::Table fragments;
        constexpr unsigned N=64;
        std::array<uint8_t,N> data{},known{};
        std::array<uint64_t,N> version{};
        const auto mask=uint32_t(rng()%64);
        const auto accepts=[&](uint8_t c) {
            for(unsigned i=0;i<GpuColorMetadataPolicy::Codes.size();++i)
                if(GpuColorMetadataPolicy::Codes[i]==c)return bool(mask&(1u<<i));
            return false;
        };
        data.fill(GpuColorMetadataPolicy::Codes[rng()%6]);
        if(j%3==0)data[1+rng()%(N-1)]=0xff;
        else if(j%3==1)data[rng()%N]=GpuColorMetadataPolicy::Codes[rng()%6];
        for(unsigned k=0;k<8;++k) {
            unsigned x=rng()%N,len=1;
            while(x+len<N&&len<8&&data[x+len]==data[x])++len;
            fragments.RecordFill(base+x,len,uint32_t(data[x])*0x01010101u,k+1,1,2,3);
            for(unsigned i=x;i<x+len;++i){known[i]=1;version[i]=k+1;}
        }
        if(j%7==0){unsigned x=rng()%N;data[x]^=1;known[x]=0;version[x]=0;}
        if(j%13==0){known.fill(0);version.fill(0);}
        const auto certify=[&](uint64_t p,uint8_t c) {
            const auto x=p-base;
            if(x>=N||!known[x])return false;
            const auto* record=fragments.Find(p,1,1,2,3);
            return record&&record->tick==version[x]&&record->code==c&&data[x]==c;
        };
        const bool prior=(certify(base,data[0])&&!accepts(data[0])) ||
            (certify(base,data[0])&&certify(base+N-1,data.back())&&data[0]!=data.back());
        const bool expanded=prior || fragments.ProveNoClear(base,N,accepts,certify);
        const bool clear=accepts(data.front())&&std::all_of(data.begin(),data.end(),
            [&](uint8_t c){return c==data.front();});
        assert(!expanded||!clear);
        assert(!fragments.ProveNoClear(base,N,accepts,[](auto,auto){return false;}));
        old_noops+=prior;new_noops+=expanded;
    }
    assert(new_noops>old_noops);
    std::printf("UFC fragment proofs: 20000 cases, endpoint=%u any_fragment=%u, zero false no-clears\n",old_noops,new_noops);
    std::printf("UFC proof: 400000 byte queries (%u accepted), 200000 slice controls (%u resolved) passed\n",admitted,resolved);
}
