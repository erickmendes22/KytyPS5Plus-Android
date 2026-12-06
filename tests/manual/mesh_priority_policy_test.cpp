#include "graphics/host_gpu/renderer/meshNativeWorkgroup.h"
#include "graphics/host_gpu/renderer/priorityBackingWrite.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
using namespace Libs::Graphics;
int main() {
    uint64_t checked=0;
    for (uint32_t w : {32u,64u}) for (uint32_t h : {32u,64u})
    for (uint32_t inv : {32u,64u,128u,256u,512u})
    for (uint32_t x : {32u,64u,128u,256u,512u})
    for (bool cap : {false,true}) for (uint32_t n=1;n<=512;n++) {
        const auto s=MeshNativeWorkgroup::Select(n,w,h,inv,x,cap);
        const auto t=MeshNativeWorkgroup::Threads(n,w,s);
        const auto old=MeshNativeWorkgroup::Threads(n,w,h);
        assert(s==h || (cap && h==64 && s==32));
        if (s!=h) { assert(t<=inv && t<=x); assert(t<=old); }
        if (cap && w==32 && h==64 && old<=inv && old<=x) assert(s==32);
        if (w==64 && old<=inv && old<=x) assert(s==h);
        const auto waves=(n+w-1)/w;
        // With the emitter's existing two lane-halves, all guest lanes survive.
        assert(t*(w==64 && s==32 ? 2 : 1)==uint64_t(waves)*w);
        checked++;
    }
    assert(MeshNativeWorkgroup::Select(256,64,64,128,128,true)==32);
    assert(MeshNativeWorkgroup::Select(224,32,64,128,128,true)==64);
    assert(MeshNativeWorkgroup::Select(256,64,64,128,128,false)==64);
    uint64_t range_checks=0;
    for(uint64_t a=0;a<64;a++) for(uint64_t n=1;n<=16;n++)
    for(uint64_t b=0;b<64;b++) for(uint64_t m=0;m<=16;m++) {
        bool expected=false;
        for(uint64_t i=a;i<a+n;i++) if(i>=b && i<b+m) expected=true;
        assert(PriorityBackingWrite::Overlaps(a,a+n,b,b+m)==expected);
        range_checks++;
    }
    assert(PriorityBackingWrite::Overlaps(0x207b25f40,0x207b25f44,0,UINT64_MAX));
    assert(!PriorityBackingWrite::Overlaps(0x207b25f40,0x207b25f44,0,0));
    assert(!PriorityBackingWrite::Overlaps(0x207b25f40,0x207b25f44,0x207b25f44,0x207b25f48));
    std::printf("mesh policy: %llu; publication interval: %llu cases, zero failures\n",(unsigned long long)checked,(unsigned long long)range_checks);
}
