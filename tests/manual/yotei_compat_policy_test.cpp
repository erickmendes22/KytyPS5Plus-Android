#include "graphics/shader/recompiler/backend/spirv/sampleOffsetPolicy.h"
#include "graphics/host_gpu/renderer/pipeline/bindlessFeedbackPolicy.h"
#include "graphics/shader/recompiler/ir/BindlessRecordLayout.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <initializer_list>
using namespace Libs::Graphics;
namespace Offset=ShaderRecompiler::Spirv::SampleOffsetPolicy;
static void CheckMaterialRecordGeometry() {
    using ShaderRecompiler::IR::BindlessRecordLayout;
    uint64_t addr=0;
    constexpr uint64_t base=0xa5c44e0000ull;
    constexpr BindlessRecordLayout simple{.stride=32,.descriptor_bytes=32};
    static_assert(simple.KeyCount(2638ull*32u,0)==2638);
    static_assert(simple.KeyCount(2638ull*32u-1,0)==2637);
    assert(simple.ParentAddress(base,0,2637,&addr)&&addr==base+2637ull*32u);
    constexpr BindlessRecordLayout material{.stride=96,.descriptor_bytes=32};
    static_assert(material.KeyCount(2638ull*96u,48)==2638);
    static_assert(material.KeyCount(2638ull*96u,48,8)==8);
    assert(material.ParentAddress(base,48,2637,&addr)&&addr==base+2637ull*96u+48u);
    constexpr BindlessRecordLayout short_tsharp{.stride=64,.descriptor_bytes=16};
    static_assert(short_tsharp.KeyCount(64ull*8u,48)==8);
    constexpr BindlessRecordLayout pointers{.stride=80,.descriptor_bytes=32,
        .child_count=4,.child_stride=64,.child_offset=32,.pointer=true};
    static_assert(pointers.KeyCount(80ull*660u,16)==2640);
    assert(pointers.ParentAddress(base,16,2637,&addr)&&addr==base+659ull*80u+16u);
    assert(pointers.ChildAddress(0xb426a00000ull,2637,&addr)&&addr==0xb426a00000ull+96u);
    assert(!pointers.ChildAddress(0,0,&addr));
    assert(!pointers.ParentAddress(UINT64_MAX-10,16,0,&addr));
    assert(simple.KeyCount(1ull<<40,0)==0);
    constexpr BindlessRecordLayout invalid{.stride=4,.descriptor_bytes=32};
    static_assert(!invalid.Valid());
}
int main(){
    CheckMaterialRecordGeometry();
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
    std::puts("Yotei signed sample offsets, bindless snapshot bounds and material record geometry passed");
}
