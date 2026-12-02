#include "common/srtBatchCompare.h"
#include "graphics/host_gpu/renderer/demonsSrtRetry.h"
#include <array>
#include <cassert>
#include <chrono>
#include <iostream>
#include <random>
using namespace Common::SrtBatchCompare;
struct Log{enum class Kind{Mapped,Ordinary,Spec,Branch,Host};struct Entry{uint64_t address;uint32_t bytes,value_offset;Kind kind;bool ok;};bool complete=true,merge_adjacent=false;std::vector<Entry> entries;std::vector<uint8_t> values;};
static void AdjacentBytes(){
    Log log;
    std::array<uint8_t,64> memory{};
    for(unsigned i=0;i<16;++i){
        log.entries.push_back({4*i,4,0,Log::Kind::Mapped,true});
        log.entries.push_back({4*i,4,4*i,Log::Kind::Ordinary,true});
    }
    log.values.resize(64);
    Plan plan;plan.Compile(log);
    assert(plan.valid && plan.source_parts==16 && plan.parts.size()==1);
    auto read=[&](uint64_t a,uint32_t){return memory.data()+a;};
    for(auto& byte:memory){
        assert(Compare(plan,log.values,read)==Result::Equal);
        byte=1;assert(Compare(plan,log.values,read)==Result::Different);byte=0;
    }
}
static void SparseWords(){
    Log log;
    std::array<uint8_t,4096> memory{};
    for(unsigned i=0;i<64;++i){
        log.entries.push_back({64*i,4,0,Log::Kind::Mapped,true});
        log.entries.push_back({64*i,4,4*i,Log::Kind::Ordinary,true});
    }
    log.values.resize(256);
    Plan plan; plan.Compile(log);
    assert(plan.valid && plan.parts.size()==1 && plan.parts.front().words==64);
    auto read=[&](uint64_t a,uint32_t){return memory.data()+a;};
    for(unsigned i=0;i<4096;++i){
        memory[i]=1;
        assert(Compare(plan,log.values,read)==(i%64<4?Result::Different:Result::Equal));
        memory[i]=0;
    }
}
int main(){SparseWords();AdjacentBytes();std::mt19937 rng(820);std::array<uint8_t,8192> mem{};for(auto& x:mem)x=rng();size_t reads=0,groups=0,cases=0;
for(unsigned t=0;t<100000;++t){Log l;unsigned n=8+rng()%94;for(unsigned i=0;i<n;++i){uint32_t bytes=4*(1+rng()%16),page=(i/16)%2,addr=page*4096+(rng()%(4096-bytes+1));uint32_t offset=l.values.size();l.entries.push_back({addr,bytes,0,Log::Kind::Mapped,true});l.entries.push_back({addr,bytes,offset,static_cast<Log::Kind>(1+rng()%3),true});l.values.insert(l.values.end(),mem.begin()+addr,mem.begin()+addr+bytes);}Plan p;p.Compile(l);assert(p.valid);size_t calls=0;auto read=[&](uint64_t a,uint32_t b)->const uint8_t*{++calls;return a+b<=mem.size()?mem.data()+a:nullptr;};assert(Compare(p,l.values,read)==Result::Equal);assert(calls==p.groups.size());reads+=n;groups+=calls;auto bad=l.values;bad[rng()%bad.size()]^=1;assert(Compare(p,bad,read)==Result::Different);auto deny=[](uint64_t,uint32_t)->const uint8_t*{return nullptr;};assert(Compare(p,l.values,deny)==Result::Refused);l.entries[1].ok=false;p.Compile(l);assert(!p.valid);cases+=3;}
Libs::Graphics::DemonsSrtRetry r;for(unsigned i=1;i<=8;++i){assert(r.Ready());r.Failure();for(unsigned j=0;j<(1u<<i);++j)assert(!r.Ready());}assert(r.Ready());r.Failure();r.Success();assert(r.Ready());std::cout<<cases<<" replay outcomes, "<<reads<<" original reads, "<<groups<<" grouped mapping/ownership probes; retry controls passed\n";
}
