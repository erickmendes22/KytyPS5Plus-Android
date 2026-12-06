#include "graphics/host_gpu/renderer/meshNativeWorkgroup.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <vector>
using namespace Libs::Graphics::MeshNativeWorkgroup;
int main(){
    uint64_t cases=0,lanes=0;
    for(uint32_t wave:{32u,64u})for(uint32_t host:{32u,64u})
    for(uint32_t waves=1;waves<=16;++waves)for(uint32_t inv:{16u,32u,64u,128u,256u,512u})
    for(uint32_t x:{16u,32u,64u,128u,256u,512u})for(bool cap:{false,true}){
        const auto logical=uint64_t(waves)*wave;
        const auto p=SelectPasses(logical,wave,host,inv,x,cap);
        ++cases;
        if(!p.passes)continue;
        assert(waves%p.passes==0 && p.passes<=8);
        assert(p.host==host||(cap&&host==64&&p.host==32));
        const uint32_t halves=wave/p.host;
        const uint32_t physical=waves/p.passes*p.host;
        assert(physical<=inv&&physical<=x);
        std::vector<uint8_t> seen(logical);
        for(uint32_t pass=0;pass<p.passes;++pass)
        for(uint32_t i=0;i<physical;++i)for(uint32_t half=0;half<halves;++half){
            const uint32_t guest=pass*(logical/p.passes)+(i/p.host)*wave+i%p.host+half*p.host;
            assert(guest<seen.size());assert(seen[guest]++==0);++lanes;
        }
        for(auto n:seen)assert(n==1);
        for(uint32_t n=1;n<p.passes;++n)if(waves%n==0)assert(uint64_t(waves/n)*p.host>inv||uint64_t(waves/n)*p.host>x);
    }
    assert(SelectPasses(256,32,32,128,128,false).passes==2);
    assert(SelectPasses(256,64,64,128,128,true).passes==1);
    assert(SelectPasses(224,32,32,128,128,false).passes==7);
    assert(SelectPasses(256,64,32,16,16,false).passes==0);
    std::printf("mesh multipass: %llu configurations, %llu guest lane visits\n",(unsigned long long)cases,(unsigned long long)lanes);
}
