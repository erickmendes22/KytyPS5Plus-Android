#include "graphics/host_gpu/renderer/meshNativeWorkgroup.h"
#include "graphics/host_gpu/renderer/astroMeshOutputPolicy.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <vector>
using namespace Libs::Graphics::MeshNativeWorkgroup;
namespace {
void TestAstroOutput() {
    using namespace Libs::Graphics::AstroMeshOutputPolicy;
    uint64_t counts = 0, triangles = 0, plans = 0;
    for (uint32_t v = 0; v < 1024; ++v) for (uint32_t p = 0; p < 2048; ++p) {
        auto c = BoundCounts(v,p);
        assert(c.vertices == (v <= 216 ? v : 216));
        assert(c.primitives == (!c.vertices ? 0u : p <= 210 ? p : 210)); ++counts;
    }
    for (uint32_t vertices : {0u, 1u, 215u, 216u}) for (uint32_t a = 0; a < 1024; ++a)
      for (uint32_t corner = 0; corner < 3; ++corner) for (bool null : {false,true}) {
        const uint32_t raw = (a << (10u * corner)) | (null ? NullPrimitive : 0u);
        auto t = Decode(raw,vertices);
        const bool culled = null || a >= vertices || vertices == 0;
        assert(t.culled == culled);
        for (uint32_t j=0; j<3; ++j) assert(t.index[j] == (culled ? 0u : j==corner ? a : 0u));
        ++triangles;
    }
    for (unsigned m=0;m<256;++m) {
        const bool scope = m&1, hash = m&2, logical = m&4, wave=m&8, passes=m&16, host=m&32, cap=m&64, fit=m&128;
        auto r=Choose(scope,hash?Witness:0,logical?256:128,wave?64:32,216,210,passes?1:2,host?64:32,fit?256:64,fit?256:64,cap);
        const bool applies=scope&&hash&&logical&&wave&&passes&&host;
        assert(r.emulate==(applies&&!(cap&&fit)));
        assert(r.host==(applies&&cap&&fit?32u:host?64u:32u)); ++plans;
    }
    assert(Decode(0x200u,216).culled);
    assert(Decode(0x80000000u,216).culled);
    assert(Decode(215u | (214u<<10) | (213u<<20),216).index[0]==215u);
    std::printf("Astro mesh output: %llu allocation, %llu triangle, %llu driver policy cases\n",(unsigned long long)counts,(unsigned long long)triangles,(unsigned long long)plans);
}
}
int main(){
    TestAstroOutput();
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
