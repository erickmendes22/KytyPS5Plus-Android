#include "graphics/shader/recompiler/backend/spirv/sampleOffsetPolicy.h"
#include "graphics/shader/recompiler/backend/spirv/indirectFormatTable.h"
#include "graphics/host_gpu/renderer/pipeline/bindlessFeedbackPolicy.h"
#include "graphics/shader/recompiler/ir/BindlessRecordLayout.h"
#include "graphics/shader/recompiler/frontend/decode/MemoryD16Policy.h"
#include "graphics/host_gpu/renderer/pipeline/yoteiComputeCompilerPolicy.h"
#include "graphics/host_gpu/renderer/image/textureMipViewPolicy.h"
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
static void CheckStoredMipViews() {
    using namespace TextureMipViewPolicy;
    constexpr auto witness=ClampStoredReadView(0,6,0,false,false);
    static_assert(witness && witness.levels==1 && witness.base==0 && witness.count==1);
    constexpr auto pc=ClampStoredReadView(1,9,2,false,false);
    static_assert(pc && pc.levels==3 && pc.base==1 && pc.count==2);
    static_assert(!ClampStoredReadView(0,6,0,true,false));
    static_assert(!ClampStoredReadView(0,6,0,false,true));
    static_assert(!ClampStoredReadView(1,6,0,false,false));
    static_assert(!ClampStoredReadView(0,6,6,false,false));
    static_assert(!ClampStoredReadView(6,0,0,false,false));
    static_assert(ClampRelativeMinLod(1536,1)==0);
    static_assert(ClampRelativeMinLod(512,2)==256);
    static_assert(ClampRelativeMinLod(128,2)==128);
    for(uint32_t max=0;max<15;++max)for(uint32_t base=0;base<=max;++base)
        for(uint32_t last=max+1;last<16;++last) {
            const auto view=ClampStoredReadView(base,last,max,false,false);
            assert(view && view.base+view.count==view.levels && view.levels==max+1);
        }
}
static void CheckD16MemorySelectors() {
    namespace D=ShaderRecompiler::Decoder::MemoryD16Policy;
    constexpr uint32_t raw=0xdc9480c4u;
    static_assert((raw>>14u&3u)==2u && (raw&0xfffu)==0xc4u);
    static_assert(D::FlatLoadSelector((raw>>18u)&0x7fu)==5u);
    static_assert(D::FlatLoadSelector(0x24u)==4u);
    static_assert(D::FlatLoadSelector(0x0au)==6u);
    static_assert(D::BufferLoadSelector(0x20u)==4u);
    static_assert(D::BufferLoadSelector(0x21u)==5u);
    static_assert(D::BufferLoadSelector(0x22u)==4u);
    static_assert(D::BufferLoadSelector(0x23u)==5u);
    static_assert(D::BufferLoadSelector(0x25u)==5u);
    static_assert(D::BufferLoadSelector(0x26u)==5u);
    static_assert(D::BufferLoadSelector(0x80u)==4u);
    static_assert(D::BufferLoadSelector(0x81u)==6u);
    static_assert(D::BufferLoadSelector(0x82u)==6u);
    static_assert(D::BufferLoadSelector(0x85u)==6u);
    static_assert(D::BufferLoadSelector(0x86u)==6u);
}
static void CheckYoteiCompilerPolicy() {
    using YoteiComputeCompilerPolicy::Conservative;
    constexpr uint32_t device=0x44050a31u,version=0x06863063u;
    constexpr uint64_t binary=0x893be9ac57030913ull;
    static_assert(Conservative(true,true,device,version,binary,true));
    static_assert(!Conservative(false,true,device,version,binary,true));
    static_assert(!Conservative(true,false,device,version,binary,true));
    static_assert(!Conservative(true,true,device,version,binary,false));
    static_assert(!Conservative(true,true,device,0x06802063u,binary,true));
    static_assert(!Conservative(true,true,device,version,binary+1,true));
}
static void CheckCompactIndirectFormats() {
    namespace T = ShaderRecompiler::Spirv::IndirectFormatTable;
    namespace F = ShaderRecompiler::Format;
    using Prospero::BufferFormat;
    assert(T::Table.count == 15u);
    for (uint32_t format = 0; format < 256; ++format) {
        const auto info = F::GetFormatInfo(static_cast<BufferFormat>(
            format < T::FormatCount ? format : 0u));
        const auto id = T::Get(T::Table.layout_ids, format);
        assert(id < T::Table.count);
        const auto layout = T::Table.layouts[id];
        assert(T::Get(T::Table.types, format) == static_cast<uint32_t>(info.type));
        assert((layout.geometry & 31u) == info.byte_size);
        assert(((layout.geometry >> 5u) & 7u) == std::max(1u, info.component_count));
        assert(((layout.geometry >> 8u) & 7u) ==
               (info.packed_bitfield ? 0u : info.component_bits[0] / 8u));
        assert(((layout.geometry >> 11u) & 3u) ==
               (info.byte_size ? std::min(4u, info.byte_size) - 1u : 0u));
        for (uint32_t component = 0; component < 16; ++component) {
            const auto old = info.packed_bitfield && component < info.component_count ? component : 0u;
            const auto field = T::Component(layout, component);
            assert(field.bits == (info.type == F::ComponentType::Unknown ? 32u : info.component_bits[old]));
            assert(field.offset == info.component_bit_offset[old]);
            assert(field.bits >= 1u && field.bits + field.offset <= 32u);
            if (info.type == F::ComponentType::Unorm || info.type == F::ComponentType::Snorm)
                assert(field.bits == 2u || field.bits == 8u || field.bits == 10u ||
                       field.bits == 11u || field.bits == 16u);
            if (info.type == F::ComponentType::Float)
                assert(field.bits == 10u || field.bits == 11u || field.bits == 16u || field.bits == 32u);
        }
    }
}
int main(){
    CheckCompactIndirectFormats();
    CheckYoteiCompilerPolicy();
    CheckD16MemorySelectors();
    CheckStoredMipViews();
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
    std::puts("Yotei offset, bindless, stored mip and D16 memory selector checks passed");
}
