#include "common/PerformanceAdmission.h"
#include "graphics/guest_gpu/command_processor/demons038Policy.h"
#include <cassert>
#include <cstdio>
#include <array>
#include "graphics/host_gpu/renderer/MeasuredProducerWords.h"
using namespace Libs::Graphics::Demons038;
static void TestPerformanceAdmission() {
    using namespace Common::PerformanceAdmission;
    unsigned cases=0, admitted=0;
    for(unsigned m=0;m<32;++m) {
        assert(IdleFront(m&1,m&2,m&4,m&8,m&16)==bool((m&1)&&!(m&6)&&(!(m&8)||(m&16))));
        assert(CleanPageOwner(m&1,m&8,m&16)==bool(!(m&8)||((m&1)&&(m&16))));
        ++cases;
    }
    for(uint64_t page_size:{4096ull,16384ull})
    for(uint64_t offset:std::array<uint64_t,6>{0,1,4,page_size-4,page_size-3,page_size})
    for(int begin=-5;begin<=5;++begin) for(int end=-4;end<=8;++end)
    for(unsigned spans=0;spans<=2;++spans)
    for(uint64_t writer=0;writer<=4;++writer) for(uint64_t known=0;known<=4;++known) {
        constexpr uint64_t page=0x100000;
        const auto address=page+offset;
        const auto lo=uint64_t(int64_t(address)+begin),hi=uint64_t(int64_t(address)+end);
        bool expected=offset+4<=page_size && offset%4==0 && spans==1 &&
            end>begin && begin>=0 && end<=4 && writer!=0 && writer<4 && writer<=known;
        const auto got=CompletedFlipOverwrite(address,page,page_size,spans,lo,hi,writer,known,4);
        assert(got==expected);
        if(got) {
            // The old publication copies exactly the dirty bytes before the CPU store.
            // The new one leaves those obsolete bytes uncopied, then stores the same word.
            std::array<unsigned char,24> old{}, candidate{};
            for(unsigned i=0;i<old.size();++i) old[i]=candidate[i]=static_cast<unsigned char>(i*13+17);
            for(int i=begin;i<end;++i) old[8+i]=0xff;
            for(unsigned i=0;i<4;++i) old[8+i]=candidate[8+i]=static_cast<unsigned char>(i*31);
            assert(old==candidate);++admitted;
        }
        ++cases;
    }
    assert(!CompletedFlipOverwrite(UINT64_MAX-3,UINT64_MAX-4095,4096,1,UINT64_MAX-3,UINT64_MAX,1,1,2));
    InstanceProbe p;
    unsigned attempts=0, skipped=0;
    for(unsigned i=0;i<288*100;++i) {
        if(p.Attempt()){++attempts;p.Result(false);}else ++skipped;
    }
    assert(attempts==3200&&skipped==25600);
    assert(p.Attempt());p.Result(true);
    for(unsigned i=0;i<31;++i){assert(p.Attempt());p.Result(false);}
    assert(p.Attempt());p.Result(true);assert(p.Attempt());
    std::printf("admission cases=%u safe overwrites=%u, DS failed probes=%u skipped=%u\n",cases,admitted,attempts,skipped);
}
int main() {
    TestPerformanceAdmission();
    {
        using namespace Common::PerformanceAdmission;
        using namespace Libs::Graphics::MeasuredProducerWords;
        unsigned cases=0;
        for(unsigned size:{4u,8u})for(unsigned a=0;a<32;++a)
        for(unsigned b=0;b<40;++b)for(unsigned e=0;e<40;++e)
        for(unsigned spans=0;spans<3;++spans)for(unsigned w=0;w<5;++w)
        for(unsigned k=0;k<5;++k) {
            const bool expected=a%size==0 && a+size<=32 && spans==1 &&
                b>=a && e>b && e<=a+size && w>0 && w<=k && w<4;
            assert(CompletedFlipOverwrite(0x1000+a,0x1000,32,spans,
                0x1000+b,0x1000+e,w,k,4,size)==expected);
            ++cases;
        }
        Table table;
        for(size_t i=0;i<Targets.size();++i) {
            const auto& t=Targets[i];
            assert(ShapeKnown(t.base,t.words) && DirectIndex(t,t.words,t.words));
            assert(!DirectIndex(t,t.words,t.words-1) && !DirectIndex(t,t.words-1,t.words));
            assert(table.Arm(i,uint32_t(i+42),i+1,1,2));
            assert(table.Find(t.shader,t.Address(),4)->value==i+42);
            assert(!table.Find(t.shader,t.Address(),8));
            table.Invalidate(t.Address()+4,1);
            assert(table.Find(t.shader,t.Address(),4));
        }
        for(const auto& t:Targets) {
            table.Invalidate(t.Address()+3,1);
            assert(!table.Find(t.shader,t.Address(),4));
        }
        assert(!table.Active());
        std::printf("ReleaseMem and measured producer: %u overwrite cases; five targets passed\n",cases);
    }
    unsigned cases = 0;
    for (unsigned flags = 0; flags < 64; ++flags)
        for (uint32_t count = 0; count <= 12; ++count)
            for (uint32_t stride : {0u, 16u, 20u, 24u, 32u})
                for (uint32_t offset : {0u, 20u, 0xffffff80u, 0xffffffecu, 0xffffffffu}) {
                    const bool got = SplitEligible(flags & 1, flags & 2, flags & 4,
                        count, stride, offset, flags & 8, flags & 16, flags & 32);
                    const bool expected = flags == 63 && count >= 1 && count <= 8 && stride == 20 &&
                        (0xffffffffull - offset) / 20 >= count - 1;
                    assert(got == expected);
                    if (got) {
                        for (uint32_t i = 0; i < count; ++i) {
                            const uint32_t child = offset + i * stride;
                            assert(uint64_t{child} == uint64_t{offset} + uint64_t{i} * 20);
                        }
                    }
                    ++cases;
                }
    for (unsigned flags = 0; flags < 8; ++flags)
        for (uint32_t cap : {0u, 16777216u, HistoricalIndexCapacity, HistoricalIndexCapacity + 1})
            for (uint64_t bytes : {uint64_t{0}, uint64_t{64} * 1024 * 1024, HistoricalIndexBytes, HistoricalIndexBytes + 4}) {
                assert(LargeIndexEligible(flags & 1, cap, bytes, flags & 2, flags & 4) ==
                       (flags == 7 && cap == HistoricalIndexCapacity && bytes == HistoricalIndexBytes));
                ++cases;
            }
    for (unsigned flags = 0; flags < 32; ++flags) {
        const bool expected = !(flags & 28) && ((flags & 1) || !(flags & 2));
        assert(LargeIndexBackingEligible(flags & 1, flags & 2, flags & 4,
                                         flags & 8, flags & 16) == expected);
        ++cases;
    }
    unsigned shape_cases=0, child_cases=0, value_cases=0;
    for(unsigned mask=0;mask<1024;++mask) {
        const bool got=ObservedInstanceShape(!(mask&1),!(mask&2),(mask&4)?2:3,
            (mask&8)?24:20,(mask&16)?HistoricalIndexCapacity+1:HistoricalIndexCapacity,
            (mask&32)?0:1,(mask&64)?0x8c:NoRegister,(mask&128)?0x8f:ObservedInstanceRegister,
            (mask&256)?0x90:NoRegister,(mask&512)?0x91:NoRegister);
        assert(got==(mask==0));++shape_cases;
    }
    for(unsigned mask=0;mask<32;++mask) {
        const bool expected=(mask&3)==3 && !(mask&4) && (!(mask&8)||(mask&16));
        assert(ChildMayUseGpu(mask&1,mask&2,mask&4,mask&8,mask&16)==expected);++child_cases;
    }
    for(uint32_t i=0;i<65536;++i) {
        const uint32_t value=i*2654435761u;
        assert(InitialOffset(ObservedInstanceRegister,ObservedInstanceRegister,&value)==value);
        assert(InitialOffset(0x8c,ObservedInstanceRegister,&value)==0);
        assert(InitialOffset(ObservedInstanceRegister,ObservedInstanceRegister,nullptr)==0);
        value_cases+=3;
    }
    std::printf("DS 0x38 split and range policy: %u cases; exact instance shape=%u child=%u offset=%u\n",
        cases,shape_cases,child_cases,value_cases);
}
