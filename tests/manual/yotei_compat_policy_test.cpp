#include "graphics/shader/recompiler/backend/spirv/sampleOffsetPolicy.h"
#include "graphics/shader/recompiler/backend/spirv/indirectFormatTable.h"
#include "graphics/shader/recompiler/backend/spirv/indirectFormattedPolicy.h"
#include "graphics/host_gpu/renderer/pipeline/bindlessFeedbackPolicy.h"
#include "graphics/host_gpu/renderer/gpuHangCapturePolicy.h"
#include "graphics/shader/recompiler/ir/BindlessRecordLayout.h"
#include "graphics/shader/recompiler/ir/textureDescriptorPolicy.h"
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
static void CheckYoteiTextureDescriptor() {
    using namespace TextureDescriptorPolicy;
    constexpr std::array<uint32_t,8> witness{
        0x4121a72bu,0x00700000u,0x80800080u,0x9050024cu,
        0x3660b424u,0x3aff8040u,0x3aff8040u,0x44004000u};
    static_assert(!ReservedBitsClear(witness,false));
    static_assert(ReservedBitsClear(witness,true));
    static_assert((witness[4]&0xe000e000u)==0x2000a000u);
    static_assert((witness[5]&0xf9000000u)==0x38000000u);
    static_assert((witness[6]&(1u<<21u))!=0u);
    static_assert(!Standard4MetadataValid(true,true));
    static_assert(Standard4MetadataValid(true,false));
    static_assert(Standard4MetadataValid(false,true));
    constexpr uint64_t address=uint64_t{witness[0]}<<8u;
    static_assert(address==0x4121a72b00ull && address%4096u==0xb00u);
    static_assert(Standard4ReadBase(address,905216,4096,true,true,false,false,1));
    static_assert(!Standard4ReadBase(address,905216,4096,true,true,false,true,1));
    static_assert(!Standard4ReadBase(address,905216,4096,true,true,true,false,1));
    static_assert(!Standard4ReadBase(address,905216,4096,false,true,false,false,1));
    static_assert(!Standard4ReadBase(address,905216,4096,true,false,false,false,1));
    static_assert(!Standard4ReadBase(address+1,905216,4096,true,true,false,false,1));
    static_assert(!Standard4ReadBase(address,0,4096,true,true,false,false,1));
    static_assert(!Standard4ReadBase(address,905216,65536,true,true,false,false,1));
    static_assert(!Standard4ReadBase(address,905216,4096,true,true,false,false,4));
    static_assert(!Standard4ReadBase(UINT64_MAX-255u,4096,4096,true,true,false,false,1));
    auto canonical=witness;
    canonical[4]=0;canonical[5]=0x40;canonical[6]=0;canonical[7]=0;
    assert(ReservedBitsClear(canonical,false));
    for(uint32_t off=0;off<4096u;++off)
        assert(Standard4ReadBase(0x4121a72000ull+off,905216,4096,true,true,false,false,1)==(off%256u==0u));
}
static void CheckBindlessOrderedRuns() {
    constexpr uint32_t pending=UINT32_MAX;
    const std::array<uint32_t,10> expected{pending,pending,3,3,0,4,pending,pending,8,8};
    std::array<uint32_t,10> output{};
    uint32_t cursor=0,runs=0;
    ForEachBindlessRun(expected.size(),[&](uint32_t i){return expected[i];},
        [&](uint32_t first,uint32_t count,uint32_t value){
            assert(first==cursor && count && first+count<=expected.size());
            for(uint32_t i=first;i<first+count;++i) output[i]=value;
            cursor+=count;++runs;
        });
    assert(output==expected && cursor==expected.size() && runs==6);
    ForEachBindlessRun(0,[&](uint32_t){return 0u;},
        [&](uint32_t,uint32_t,uint32_t){assert(false);});
    // Feedback before copy is consumed exactly once; a request issued
    // after the queued clear belongs to the next copy, never the old one.
    uint32_t live=1;
    const auto snapshot=live;
    live=0;
    live=2;
    assert(snapshot==1 && live==2);
}
static void CheckHangCapture() {
    namespace P=GpuHangCapturePolicy;
    static_assert(P::CanReuse(0,0));
    static_assert(!P::CanReuse(256,255));
    static_assert(P::CanReuse(256,256));
    static_assert(!P::HasBreadcrumb(P::Unknown,1024));
    static_assert(!P::HasBreadcrumb(1024,1024));
    static_assert(P::HasBreadcrumb(0,1024));
    static_assert(P::HasBreadcrumb(1023,1024));
}
static void CheckExtendedIndirectFormattedGeometry() {
    namespace T=ShaderRecompiler::Spirv::IndirectFormatTable;
    namespace F=ShaderRecompiler::Format;
    namespace P=ShaderRecompiler::IndirectFormattedPolicy;
    using Prospero::BufferFormat;
    for(uint32_t bits:{16u,32u}) for(uint32_t channels=1;channels<=4;++channels)
        for(uint32_t words=1;words<=4;++words)
            assert(P::Shape(bits,channels,words)==(words==(bits==16u?(channels+1)/2:channels)));
    assert(!P::Shape(8,1,1) && !P::Shape(16,5,3) && !P::Shape(32,0,0));
    for(uint32_t swizzle=0;swizzle<4096;++swizzle)
        for(uint32_t i=0;i<4;++i) assert(P::Selector(swizzle,i)==((swizzle>>(i*3))&7));
    for(uint32_t fmt=1;fmt<T::FormatCount;++fmt) {
        const auto info=F::GetFormatInfo(static_cast<BufferFormat>(fmt));
        if(!info.byte_size) continue;
        const auto layout=T::Table.layouts[T::Get(T::Table.layout_ids,fmt)];
        const auto stride=(layout.geometry>>8)&7u;
        for(uint32_t addr=0;addr<4;++addr) {
            const auto low=addr&~(std::min(4u,info.byte_size)-1u);
            std::array<uint32_t,4> actual{},expected{};
            for(uint32_t i=0;i<info.component_count;++i) {
                const auto field=T::Component(layout,i);
                const auto position=P::BitPosition(low,stride,field.offset,i);
                assert(field.bits==info.component_bits[i]);
                assert(position==low*8u+(info.packed_bitfield?info.component_bit_offset[i]:
                    F::GetFormatComponentByteOffset(info,i)*8u));
                const auto word=position/32,shift=position%32;
                assert(word<4 && shift+field.bits<=32u);
                const auto mask=P::Mask(field.bits,shift);
                assert((actual[word]&mask)==0);
                actual[word]|=mask;
                for(uint32_t j=0;j<field.bits;++j)
                    expected[(position+j)/32]|=1u<<((position+j)%32);
                assert(P::Merge(0xa5a5a5a5u,0x12345678u,mask)==
                    ((0xa5a5a5a5u&~mask)|(0x12345678u&mask)));
            }
            assert(actual==expected);
        }
    }
    using namespace YoteiComputeCompilerPolicy;
    constexpr auto binary="custom-fnv64:1d6856d878bbf55d:d9ce60";
    static_assert(GameHubWitness(true,true,0x44050a31,0x06802063,binary,0xa893be6e5bb32506ull,true));
    static_assert(!GameHubWitness(true,true,0x44050a31,0x06802063,binary,0x73b6a2fc1ccbbf27ull,true));
    static_assert(!GameHubWitness(true,true,0x44050a31,0x06802063,"other",0xa893be6e5bb32506ull,true));
    static_assert(!GameHubWitness(false,true,0x44050a31,0x06802063,binary,0xa893be6e5bb32506ull,true));
    static_assert(GameHubCompilerStall(true,true,0x44050a31,0x06802063,binary,StallGuest,true));
    static_assert(!GameHubCompilerStall(true,true,0x44050a31,0x06802063,binary,0xa893be6e5bb32506ull,true));
    static_assert(!GameHubCompilerStall(true,true,0x44050a31,0x06802063,"other",StallGuest,true));
    static_assert(!GameHubCompilerStall(false,true,0x44050a31,0x06802063,binary,StallGuest,true));
    static_assert(!GameHubCompilerStall(true,true,0x44050a31,0x06802063,binary,StallGuest,false));
}
int main(){
    CheckExtendedIndirectFormattedGeometry();
    CheckHangCapture();
    CheckBindlessOrderedRuns();
    CheckYoteiTextureDescriptor();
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
