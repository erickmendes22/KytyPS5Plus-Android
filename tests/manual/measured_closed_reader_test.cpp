#include "graphics/host_gpu/renderer/MeasuredIndirectRead.h"
#include <array>
#include <cassert>
#include <cstdio>
using namespace Libs::Graphics;
int main(){
    uint64_t reads=0;
    constexpr std::array<uint64_t,MeasuredIndirectRead::TargetCount> hashes{0x503037057cade3dfull,0x873eb8affbd8bf12ull,0x8d81d528da05dbb3ull,0xc81ea83ba9cf3225ull,0x2c94b316cd9a2ecaull,0x6b9fe9e6f4494251ull,0x357f975113c02969ull,0xb213157ad251f2c7ull,0x9f9677a03f555ffcull};
    for(unsigned i=0;i<hashes.size();++i){
        auto op=i==4||i==5?0x15u:0x16u;bool ordinary=i<4||i==7;
        assert(MeasuredIndirectRead::TargetIndex(op,hashes[i],0x207b25f40,4,ordinary)==i);
        assert(!MeasuredIndirectRead::Target(op,hashes[i],0x207b25f40,4,!ordinary));
        assert(!MeasuredIndirectRead::Target(op,hashes[i],0x207b25f41,4,ordinary));
        assert(!MeasuredIndirectRead::Target(op,hashes[i],0x207b25f40,8,ordinary));
        for(uint64_t writer=0;writer<16;++writer)for(uint64_t known=0;known<16;++known)for(uint64_t current=1;current<16;++current)for(bool probe:{false,true})for(bool read:{false,true}){
            uint32_t out=0xdeadbeef;unsigned waits=0;
            const bool ok=MeasuredIndirectRead::ClosedWord(writer,known,current,out,[&]{return probe;},[&](uint64_t tick){assert(tick==writer);++waits;},[&](uint32_t& v){v=0x10203040;return read;});
            const bool expected=writer && writer<current && (writer<=known||probe) && read;
            assert(ok==expected);assert(out==(expected?0x10203040u:0xdeadbeefu));
            assert(waits==unsigned(writer&&writer<current&&writer>known&&probe));++reads;
        }
    }
    unsigned native_cases=0;
    for(unsigned i=0;i<hashes.size();++i)for(uint32_t op=0;op<256;++op) {
        const bool scoped=MeasuredIndirectRead::NativeLeafConsumer(op,hashes[i]);
        assert(scoped==((i<4||i==7)&&op==0x16));
        for(uint64_t w=0;w<16;++w)for(uint64_t c=1;c<16;++c)for(bool exact:{false,true}) {
            assert(MeasuredIndirectRead::NativeLeafWriter(scoped,w,c,exact)==((i<4||i==7)&&op==0x16&&w!=0&&w<=c&&exact));
            ++native_cases;
        }
    }
    uint64_t run_cases=0;
    for(unsigned i=0;i<hashes.size();++i)for(unsigned op:{0x15u,0x16u,0x38u})
        for(uint64_t offset=0;offset<4096;offset+=4)for(uint64_t bytes=4;bytes<=68;bytes+=4) {
            const bool expected=op==0x16u&&(i<4||i==7)&&bytes>=8&&bytes<=64&&offset+bytes<=4096;
            assert((MeasuredIndirectRead::CompletedRunTarget(op,hashes[i],0x207b25000+offset,bytes)!=UINT32_MAX)==expected);
            ++run_cases;
        }
    for(uint64_t w=0;w<16;++w)for(uint64_t k=0;k<16;++k)for(uint64_t c=1;c<16;++c)
        for(unsigned n=1;n<=17;++n)for(bool accept:{false,true}){
            std::array<uint32_t,17> output;output.fill(0xdeadbeefu);unsigned calls=0;
            const bool got=MeasuredIndirectRead::CompletedRun(w,k,c,std::span(output).first(n),[&](uint32_t* dest){
                ++calls;for(unsigned j=0;j<n;++j)dest[j]=0x34567890u+j;return accept;});
            const bool eligible=w&&w<c&&w<=k&&n>=2&&n<=16;
            assert(got==(eligible&&accept)&&calls==unsigned(eligible));
            for(unsigned j=0;j<output.size();++j)assert(output[j]==(got&&j<n?0x34567890u+j:0xdeadbeefu));
            ++run_cases;
        }
    uint64_t records=0;
    for(uint64_t w=0;w<16;++w)for(uint64_t k=0;k<16;++k)for(uint64_t c=1;c<16;++c)
        for(bool probe:{false,true})for(bool read:{false,true}){
            std::array<uint32_t,5> out{};out.fill(0xdeadbeefu);unsigned waits=0;
            const bool got=MeasuredIndirectRead::ClosedRecord(w,k,c,std::span<uint32_t,5>(out),
                [&]{return probe;},[&](uint64_t tick){assert(tick==w);++waits;},
                [&](uint32_t* data){for(unsigned j=0;j<5;++j)data[j]=0x10203040u+j;return read;});
            const bool expected=w&&w<c&&(w<=k||probe)&&read;
            assert(got==expected&&waits==unsigned(w&&w<c&&w>k&&probe));
            for(unsigned j=0;j<5;++j)assert(out[j]==(expected?0x10203040u+j:0xdeadbeefu));
            ++records;
        }
    for(uint64_t a=0;a<4096;++a)for(unsigned bytes=0;bytes<24;++bytes) {
        assert(MeasuredIndirectRead::RecordSpan(0x38u,0x21de00000ull+a,bytes)==
            (a%4==0&&bytes==20&&a+bytes<=4096));
        ++records;
    }
    assert(!MeasuredIndirectRead::RecordSpan(0x16u,0x21de00000ull,20));
    MeasuredIndirectRead::CandidateLedger ledger;
    ledger.Remember(0x207b10000ull,128,4,7);
    assert(ledger.Find(0x207b10004ull,4,4).shader==7);
    assert(!ledger.Find(0x207b10004ull,4,5).shader);
    assert(!ledger.Find(0x207b1007cull,8,4).shader);
    ledger.Watch(7);assert(ledger.Watched(7));assert(!ledger.Watched(8));
    ledger.Remember(0x207b10004ull,4,4,8);
    assert(!ledger.Find(0x207b10004ull,4,4).shader);
    for(unsigned i=0;i<128;++i)ledger.Remember(0x207b20000ull,64,5+i,10);
    assert(!ledger.Find(0x207b10004ull,4,4).shader);
    std::printf("closed 0x38 record and writer candidate policy: %llu cases\n",(unsigned long long)records);
    std::printf("exact read=%llu native_leaf=%u completed_run=%llu failures=0\n",
        (unsigned long long)reads,native_cases,(unsigned long long)run_cases);
}
