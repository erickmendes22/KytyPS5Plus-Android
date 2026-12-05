#include "graphics/host_gpu/renderer/cache/GpuColorMetadataPolicy.h"
#include "graphics/host_gpu/renderer/cache/ColorMetadataFillProof.h"
#include <cassert>
#include <cstdio>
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
    assert(!t.Find(0x11000,1,1,1,11));
    assert(t.Find(0x12000,0x1000,1,1,11));
    // Repeated churn in an unrelated buffer must not evict a live proof.
    for(unsigned i=0;i<128;++i) {
        t.RecordFill(0x20000,0x1000,0,9+i,1,1,22);
        t.Invalidate(0x20000,0x1000);
    }
    assert(t.Find(0x10000,0x1000,1,1,11));
    std::puts("UFC metadata slice: authoritative first byte, full clear, owner reuse and unrelated churn passed");
}
