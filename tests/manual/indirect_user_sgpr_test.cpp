#include "graphics/guest_gpu/indirectUserSgpr.h"
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>
using namespace Libs::Graphics::HW;
struct Info { uint32_t value[32]{}; uint32_t type[32]{}; uint32_t count=0; };
struct Bank { uint32_t first, size; };
constexpr std::array<Bank,4> banks{{{0xc,32},{0x8c,32},{0x10c,32},{0x240,16}}};
constexpr uint32_t Mask=0x70000000u;
static int Which(uint32_t x) {
    for (unsigned i=0;i<banks.size();++i) if (x-banks[i].first<banks[i].size) return i;
    return -1;
}
int main(){
    std::mt19937 rng(1003); uint64_t cases=0, grouped=0, singles=0;
    for (unsigned round=0;round<60000;++round){
        std::array<Info,4> a{},b{};
        for (unsigned k=0;k<4;++k){a[k].count=b[k].count=rng()%33;
            for(unsigned j=0;j<32;++j){a[k].value[j]=b[k].value[j]=rng(); a[k].type[j]=b[k].type[j]=rng()%4;}}
        std::vector<uint32_t> pairs;
        const auto append=[&](uint32_t offset){pairs.push_back(offset | ((rng()%8)<<28));pairs.push_back(rng());};
        for(unsigned seq=0;seq<12;++seq){
            const auto bank=banks[rng()%banks.size()];const uint32_t start=rng()%bank.size;
            uint32_t n=1+rng()%(bank.size-start);
            for(uint32_t j=0;j<n;++j)append(bank.first+start+j);
            if(rng()%2)append(0xffffffffu);
            if(rng()%2)append(0x280u);
            if(rng()%2)append(0x3f0u);
        }
        uint32_t marker_a=rng()%4,marker_b=marker_a;
        std::vector<uint32_t> other_a,other_b;
        const uint32_t n=pairs.size()/2;
        for(uint32_t i=0;i<n;++i){auto offset=pairs[2*i]&~Mask;int k=Which(offset);
            if(k<0){other_a.push_back(pairs[2*i]); continue;}
            uint32_t slot=offset-banks[k].first;
            a[k].value[slot]=pairs[2*i+1];a[k].type[slot]=marker_a;
            a[k].count=std::max(a[k].count,slot+1);marker_a=0;++singles;
        }
        for(uint32_t i=0;i<n;){auto offset=pairs[2*i]&~Mask;int k=Which(offset);
            if(k<0){other_b.push_back(pairs[2*i]);++i;continue;}
            auto bank=banks[k];uint32_t run=IndirectUserSgprRunLength(pairs.data()+2*i,n-i,offset,bank.first+bank.size-1,Mask);
            assert(run>=1&&run<=n-i);
            WriteIndirectUserSgprRun(b[k],offset-bank.first,run,pairs[2*i+1],pairs.data()+2*i,marker_b,0u);
            marker_b=0;i+=run;++grouped;
        }
        assert(marker_a==marker_b&&other_a==other_b);
        for(unsigned k=0;k<4;++k){assert(a[k].count==b[k].count);for(unsigned j=0;j<32;++j){assert(a[k].value[j]==b[k].value[j]);assert(a[k].type[j]==b[k].type[j]);}}
        ++cases;
    }
    assert(IndirectUserSgprRunLength(nullptr,0,0,0,Mask)==0);
    std::printf("%llu packets; %llu individual SGPR writes -> %llu runs; all values, types, counts and non-SGPR order match\n",(unsigned long long)cases,(unsigned long long)singles,(unsigned long long)grouped);
}
