#include "common/PerformanceAdmission.h"
#include "graphics/guest_gpu/command_processor/demons038Policy.h"
#include <cassert>
#include <cstdio>
#include <array>
#include "graphics/host_gpu/renderer/MeasuredProducerWords.h"
#include "graphics/guest_gpu/command_processor/indirectShRegReadPolicy.h"
#include "graphics/host_gpu/renderer/MeasuredIndirectRead.h"
#include <cstring>
#include "graphics/guest_gpu/command_processor/directSgprPacket.h"
#include "graphics/shader/recompiler/ir/passes/SrtOperandReplay.h"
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
        using namespace Libs::Graphics::HW::DirectSgprPacket;
        uint64_t cases=0,admitted=0;
        for(uint32_t off=0;off<0x300;++off)for(uint32_t count=0;count<65;++count)
        for(uint32_t remaining=0;remaining<70;++remaining)for(uint32_t flag:{0u,1u,2u,0x100u}) {
            constexpr uint32_t bases[]={0xc,0x8c,0x10c,0x240},lengths[]={32,32,32,16};
            Bank expected=Bank::None;uint32_t slot=0;
            for(unsigned b=0;b<4;++b)if(!flag&&count&&off>=bases[b]&&off<bases[b]+lengths[b]&&count<=bases[b]+lengths[b]-off&&remaining>=count+2){expected=static_cast<Bank>(b+1);slot=off-bases[b];}
            const auto actual=Decode(0xc0007600u|(count<<16)|flag,off,remaining);
            assert(actual.bank==expected);
            if(expected!=Bank::None){assert(actual.slot==slot&&actual.count==count);++admitted;}
            else assert(actual.count==0);
            ++cases;
        }
        std::printf("SET_SH_REG decoder: %llu cases, %llu admitted\n",(unsigned long long)cases,(unsigned long long)admitted);
        using R=Libs::Graphics::ShaderRecompiler::IR::SrtOperandReplay;
        R recipes;recipes.recipes.resize(2);assert(recipes.Find(2)==nullptr);
        auto& op=recipes.recipes[0].operands[0];uint64_t value=99;unsigned calls=0;
        auto slow=[&](uint64_t& out){++calls;out=17;return true;};
        auto eval=[&](const Libs::Graphics::ShaderRecompiler::IR::Inst* inst,uint32_t slot,uint64_t& out){++calls;assert(inst&&slot==1);out=27;return true;};
        assert(R::Read(op,value,eval,slow)&&value==17&&calls==1);
        op.slot=R::Immediate;op.bits=UINT64_MAX;
        assert(R::Read(op,value,eval,slow)&&value==UINT64_MAX&&calls==1);
        op.slot=1;op.inst=reinterpret_cast<const Libs::Graphics::ShaderRecompiler::IR::Inst*>(&recipes);
        assert(R::Read(op,value,eval,slow)&&value==27&&calls==2);
        auto fail=[&](const Libs::Graphics::ShaderRecompiler::IR::Inst*,uint32_t,uint64_t&){++calls;return false;};
        assert(!R::Read(op,value,fail,slow)&&calls==3);
        for(uint64_t n=0;n<100000;++n){
            op.slot=R::Immediate;op.bits=n*0x9e3779b97f4a7c15ull;
            assert(R::Read(op,value,eval,slow)&&value==op.bits);
        }
        std::puts("SRT decoded operand: 100000 changing values and failure/reader order passed");
    }
    {
        using namespace Common::PerformanceAdmission;
        using namespace Libs::Graphics::MeasuredProducerWords;
        unsigned cases=0;
        constexpr unsigned size=4;
        for(unsigned a=0;a<32;++a)
        for(unsigned b=0;b<40;++b)for(unsigned e=0;e<40;++e)
        for(unsigned spans=0;spans<3;++spans)for(unsigned w=0;w<5;++w)
        for(unsigned k=0;k<5;++k) {
            const bool expected=a%size==0 && a+size<=32 && spans==1 &&
                b>=a && e>b && e<=a+size && w>0 && w<=k && w<4;
            assert(CompletedFlipOverwrite(0x1000+a,0x1000,32,spans,
                0x1000+b,0x1000+e,w,k,4)==expected);
            ++cases;
        }
        Hints hints;Table table;
        for(size_t i=0;i<Consumers.size();i+=2){
            const uint64_t base=0x200000000ull+i*0x10000,bytes=uint64_t{Shapes[i]}*4;
            assert(!hints.Observe(Consumers[i],base+16,Producer+1,base,bytes));
            assert(!hints.Observe(Consumers[i],base+16,Producer,base,4194304));
            assert(!hints.Observe(Consumers[i],base+bytes,Producer,base,bytes));
            assert(hints.Observe(Consumers[i],base+16,Producer,base,bytes));
            assert(hints.Observe(Consumers[i],base+20,Producer,base,bytes));
            for(unsigned n=0;n<4096;++n)assert(hints.Observe(Consumers[i],base+16+(n&1)*4,Producer,base,bytes));
            for(size_t j=i;j<i+2;++j){
                auto t=hints.targets[j];assert(t.base==base&&t.index==4+j-i);
                assert(!DirectIndex(t,t.words,t.words-1));
                assert(table.Arm(j,t,100+j,1+j,1,2));
                assert(table.Find(t.shader,t.Address(),4)->value==100+j);
            }
            table.Invalidate(base+16,4);
            assert(!table.Find(Consumers[i],base+16,4));
            assert(table.Find(Consumers[i],base+20,4));
            assert(hints.Observe(Consumers[i],base+0x100000000ull+16,Producer,base+0x100000000ull,bytes));
            assert(hints.ShapeKnown(base+0x100000000ull,Shapes[i]));
            assert(!table.Find(Consumers[i],base+0x100000000ull+16,4));
            table.Invalidate(0,0);assert(!table.Active());
        }
        namespace Packet=Libs::Graphics::IndirectShRegReadPolicy;
        for(unsigned offset=0;offset<4096;++offset)for(unsigned n=0;n<=513;++n) {
            assert(Packet::Eligible(0x10000+offset,n)==(!(offset&3)&&n&&n<=512&&uint64_t(n)*8<=4096-offset));
        }
        alignas(4096) std::array<uint32_t,1024> raw{},scratch{};
        for(size_t i=0;i<raw.size();++i)raw[i]=uint32_t(i*3);
        const uint32_t* ptr=raw.data();
        assert(!Packet::Snapshot(ptr,16,scratch,[](auto,auto*,auto){return false;}));
        assert(ptr==raw.data());
        assert(Packet::Snapshot(ptr,16,scratch,[](auto address,auto* data,auto bytes){
            std::memcpy(data,reinterpret_cast<const void*>(address),bytes);return true;
        }));
        assert(ptr==scratch.data());
        for(size_t i=0;i<32;++i)assert(ptr[i]==raw[i]);
        std::printf("Baseline four-byte flip overwrite and measured producer: %u overwrite cases; three two-slot consumers passed\n",cases);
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
