#include "graphics/shader/recompiler/backend/spirv/sampleOffsetPolicy.h"
#include "graphics/host_gpu/renderer/pipeline/bindlessFeedbackPolicy.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <initializer_list>
using namespace Libs::Graphics;
namespace Offset=ShaderRecompiler::Spirv::SampleOffsetPolicy;
int main(){
    for(unsigned axis=0;axis<3;++axis)for(int offset=-32;offset<32;++offset) {
        const uint32_t bits=(static_cast<uint32_t>(offset)&63u)<<(8u*axis);
        assert(Offset::Decode(bits,axis)==offset);
        assert(Offset::FitsPortableConstant(bits,3)==(offset>=-8&&offset<=7));
        assert(Offset::CoordinateFallback(false,true,bits,3)==(offset<-8||offset>7));
        for(int extent:{1,7,16,128,257,2048}) {
            const double coord=0.3125;
            const double shifted=coord+static_cast<double>(Offset::Decode(bits,axis))/extent;
            assert(std::abs(shifted*extent-(coord*extent+offset))<1e-10);
        }
    }
    assert(Offset::CoordinateFallback(false,false,0,2));
    assert(!Offset::CoordinateFallback(true,false,0,2));
    BindlessFeedbackWindow w;
    w.Observe(8);w.Observe(12);w.Record(64);
    assert(w.SnapshotLimit(64,32768)==12);
    assert(w.SnapshotLimit(128,32768)==0);
    w.Moved();w.Observe(20);
    assert(w.LiveLimit(128,32768)==20);
    assert(w.SnapshotLimit(128,32768)==0);
    w.Record(128);
    assert(w.SnapshotLimit(128,32768)==20);
    w.Record(128);
    assert(w.SnapshotLimit(128,32768)==0);
    assert(BindlessInitialEntries(8,true)==16);
    assert(BindlessInitialEntries(8192,true)==8192);
    assert(BindlessInitialEntries(8,false)==16384);
    std::puts("Yotei signed sample offsets and bindless snapshot bounds passed");
}
