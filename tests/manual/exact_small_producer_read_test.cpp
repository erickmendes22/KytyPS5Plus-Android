#include "graphics/host_gpu/renderer/ExactSmallProducerRead.h"
#include "graphics/host_gpu/renderer/LiveProducerProbe.h"
#include "kernel/addressFold.h"
#include <cassert>
#include <cstdio>
#include <limits>
using namespace Libs::Graphics::ExactSmallProducer;
namespace M=Libs::Graphics::ExactModuloCertificate;

void CheckInterleavedProducers(std::array<uint32_t,12> sgprs) {
    ReadTable table;
    std::array<uint32_t, MaxWords> input;
    input.fill(9);
    std::array<Shape, 5> shapes;
    for (size_t i = 0; i < shapes.size(); ++i) {
        const auto words = i % 2 == 0 ? 180u : 796u;
        sgprs[4] += 0x1000;
        sgprs[2] = sgprs[6] = words;
        shapes[i] = Describe(sgprs, (words + 63) / 64);
        assert(shapes[i].Valid());
        assert(table.Arm(shapes[i], std::span(input).first(words), std::array{words, words, 0u, 0u},
                         {1, 2}, 10 + i, 1) == (i < 4));
    }
    for (size_t i = 0; i < 4; ++i) {
        const auto address = shapes[i].destination.address + 192;
        const auto* record = table.FindSamplerMirror(address);
        assert(record && record->writer == 10 + i);
    }
    const auto& new_shape = shapes.back();
    const auto params = std::array{new_shape.words, new_shape.words, 0u, 0u};
    const auto source = std::span(input).first(new_shape.words);
    table.Invalidate(shapes[1].destination.address, 4);
    assert(table.Arm(new_shape, source, params, {1, 2}, 14, 1));
    assert(!table.FindSamplerMirror(shapes[1].destination.address + 192));
    assert(table.FindSamplerMirror(new_shape.destination.address + 192)->writer == 14);
    assert(table.Arm(new_shape, source, params, {1, 3}, 15, 1));
    assert(!table.FindSamplerMirror(shapes[0].destination.address + 192));
}

void CheckLiveProbe(std::array<uint32_t,12> sgprs) {
    namespace D = Libs::Graphics::ProducerSamplerDomain;
    using Probe = D::LiveProducerProbe<D::LiveTable, 4>;
    ReadTable table;
    sgprs[2] = sgprs[6] = MaxWords;
    const auto shape = Describe(sgprs, 13);
    std::array<uint32_t, MaxWords> input{};
    assert(shape.Valid());
    assert(table.Arm(shape, input, std::array{uint32_t(MaxWords), uint32_t(MaxWords), 0u, 0u}, {1, 2}, 10, 1));
    const auto base = shape.destination.address;
    const auto ranges = table.WholeTableRanges({1, 2});
    assert(ranges[0].address == base && ranges[0].writer == 10 && ranges[0].words == MaxWords);
    for (const auto stale : {MappingStamp{1, 3}, MappingStamp{2, 2}, MappingStamp{}}) {
        assert(std::ranges::none_of(table.WholeTableRanges(stale), [](const auto& r) { return r.writer != 0; }));
        assert(table.Find(base, 4)->writer == 10);
    }
    struct Fixture {
        static unsigned& Calls() { static unsigned n=0; return n; }
        static bool& Accept() { static bool value=false; return value; }
        static uint64_t& Base() { static uint64_t value=0; return value; }
        static bool Get(uint64_t address,uint64_t bytes,D::LiveTable& t) {
            ++Calls();
            uint64_t folded=0;
            if (!Accept() || !Kernel::AddressFold::FoldSpan(address,bytes,&folded) || folded!=Base()) return false;
            t={address,10,MaxWords};
            return true;
        }
    };
    Fixture::Base()=base;
    Fixture::Calls()=0; Fixture::Accept()=false;
    Probe p{.ranges=ranges,.indexed=true};
    D::LiveTable out{};
    for (unsigned i=0;i<100000;++i)
        assert(!p.Lookup(base+0x2000+4*(i%256),4,out,Kernel::AddressFold::FoldSpan,Fixture::Get));
    assert(Fixture::Calls()==0);
    for (unsigned i=0;i<MaxWords;++i)
        assert(!p.Lookup(base+4*i,4,out,Kernel::AddressFold::FoldSpan,Fixture::Get));
    assert(Fixture::Calls()==1);
    for (unsigned i=0;i<MaxWords;++i)
        assert(!p.Lookup(base+Kernel::AddressFold::kFoldSize+4*i,4,out,Kernel::AddressFold::FoldSpan,Fixture::Get));
    assert(Fixture::Calls()==2);
    assert(Probe::Intersects(ranges,base-4,8,Kernel::AddressFold::FoldSpan));
    assert(!Probe::Intersects(ranges,base-4,4,Kernel::AddressFold::FoldSpan));
    assert(!Probe::Intersects(ranges,base+4*MaxWords,4,Kernel::AddressFold::FoldSpan));
    Fixture::Accept()=true;
    p={.ranges=ranges,.indexed=true};
    assert(p.Lookup(base+4*(MaxWords-1),4,out,Kernel::AddressFold::FoldSpan,Fixture::Get));
    assert(out.address==base && out.writer==10 && Fixture::Calls()==3);
    table.Invalidate(base+4,4);
    const auto empty=table.WholeTableRanges({1, 2});
    assert(std::ranges::none_of(empty,[](const auto& r){return r.writer!=0;}));
    std::printf("live producer range routing: unrelated=0, rejected 796-word table=1, two aliases=2, new walk revalidates\n");
}

void CheckRawScalarTable(std::array<uint32_t,12> sgprs) {
    sgprs[2] = sgprs[6] = MaxWords;
    const auto shape = Describe(sgprs,13);
    assert(shape.Valid());
    LiveScalarTableRegistry registry;
    const MappingStamp mapping{1,2};
    ReadTable descriptors;
    // A producer with GPU-only inputs cannot reconstruct S#/T# on the
    // host. Its actual native destination still has a valid identity.
    assert(!descriptors.Arm(shape, {}, {}, mapping, 10, 1));
    assert(registry.Arm(shape,mapping,10));
    assert(!descriptors.HasWholeTable() && registry.Active());
    assert(registry.Ranges(mapping)[0].writer == 10);
    for (const auto stale : {MappingStamp{1, 3}, MappingStamp{2, 2}, MappingStamp{}}) {
        assert(std::ranges::none_of(registry.Ranges(stale), [](const auto& r) { return r.writer != 0; }));
        assert(registry.Find(shape.destination.address, 4)->table.writer == 10);
    }
    for (size_t i = 0; i < MaxWords; ++i) {
        auto* r = registry.Find(shape.destination.address + i*4, 4);
        assert(r && r->table.writer == 10 && r->mapping == mapping);
    }
    assert(!registry.Find(shape.destination.address - 4, 4));
    assert(!registry.Find(shape.destination.address + shape.destination.bytes, 4));
    assert(!registry.Find(shape.destination.address + shape.destination.bytes - 4, 8));
    registry.Invalidate(shape.source.address,shape.source.bytes);
    assert(registry.Active());
    registry.Invalidate(shape.destination.address+4,4);
    assert(!registry.Active());
    assert(registry.Arm(shape,mapping,11));
    assert(registry.Find(shape.destination.address,4)->table.writer == 11);
    auto next=shape; next.destination.address+=0x4000;
    assert(next.Valid() && registry.Arm(next,{1,3},12));
    assert(!registry.Find(shape.destination.address,4));
    assert(registry.Find(next.destination.address,4)->table.writer == 12);
    assert(registry.Ranges({1, 3})[0].writer == 12);
    auto small_sgprs = sgprs;
    small_sgprs[2] = small_sgprs[6] = 180;
    small_sgprs[4] += 0x8000;
    const auto small = Describe(small_sgprs,3);
    assert(small.Valid() && registry.Arm(small,{1,3},13));
    for (size_t i = 0; i < 180; ++i)
        assert(registry.Find(small.destination.address+4*i,4)->table.writer == 13);
    assert(registry.Find(next.destination.address,4)->table.writer == 12);
    std::printf("raw table owner registry: all 796 and 180 words, independent of host descriptor proof, overlap and epoch invalidation\n");
}

int main() {
    for (const auto opcode : {0x15u, 0x25u, 0x2du, 0x35u, 0x38u}) {
        assert(!MayReadOrdinary(opcode, 4, false));
        assert(MayReadOrdinary(opcode, 4, true));
        assert(MayReadOrdinary(opcode, 16, false));
    }
    assert(!MayReadOrdinary(0x16u, 16, true));
    assert(!MayReadOrdinary(0x76u, 4, true));
    // Shape and identity copied from the #869 diagnostic, no assumed inputs.
    constexpr std::array<uint32_t,12> sgprs{
        0x003005e0,0x00040002,0xb4,0x00014004,
        0x0ed7fcb0,0x00040002,0xb4,0x00014004,
        0x16ffe810,0x00100002,1,0x0004dfac};
    const auto shape=Describe(sgprs,3);
    CheckInterleavedProducers(sgprs);
    CheckLiveProbe(sgprs);
    CheckRawScalarTable(sgprs);
    assert(shape.Valid() && shape.destination.address==0x20ed7fcb0ull && shape.destination.bytes==720);
    assert(!Describe(sgprs,2).Valid());
    auto alias=sgprs;alias[0]=alias[4];assert(!Describe(alias,3).Valid());
    auto bad=sgprs;bad[3]^=1;assert(!Describe(bad,3).Valid());
    assert(MatchesCode(Shader,Code));
    assert(!MatchesCode(Lighting,Code));
    auto code=Code;code[23]^=1;assert(!MatchesCode(Shader,code));
    assert(MatchesCode(Shader,std::span(Code).first(38)));
    assert(!MatchesCode(Shader,std::span(Code).first(37)));
    assert(SamplerSpan(Lighting,192,16));
    assert(!SamplerSpan(Lighting,160,4));
    assert(SamplerSpan(Composite,160,16));
    assert(SamplerSpan(Composite,192,16));
    assert(!SamplerSpan(Composite,172,8));
    assert(!SamplerSpan(Composite,160,0));
    assert(!SamplerSpan(Composite,161,4));
    assert(!SamplerSpan(Shader,192,4));
    std::array<uint32_t,180> src{};
    std::array<uint32_t,4> params{180,2,0,0};
    ReadTable table;
    assert(!table.Active());
    assert(!table.Arm(shape,src,params,{0,2},5,1));
    assert(!table.Arm(shape,src,params,{1,2},0,1));
    params[1]=0;assert(!table.Arm(shape,src,params,{1,2},5,1));
    params[1]=181;assert(!table.Arm(shape,src,params,{1,2},5,1));
    uint64_t checked=0,accepted=0,refused=0,unique=0,uniform=0,seed_checks=0;
    // Exhaust all possible corrected-quotient values, independent of the
    // implementation of Word. Distinct and replicated source patterns.
    for(uint32_t p=2;p<=180;++p){
        params[1]=p;
        const auto proof=M::Lookup(p);
        const auto seeds=M::BoundSeeds(p);
        assert(proof.Valid()&&seeds.valid);
        for(uint64_t seed=seeds.low;seed<=seeds.high;++seed){
            const uint64_t corr=M::High(uint32_t(0u-p)*uint32_t(seed),uint32_t(seed));
            if(proof.low!=0 || proof.high!=UINT32_MAX){
                assert(uint64_t(seeds.low)+corr>=proof.low);
                assert(uint64_t(seeds.high)+corr<=proof.high);
            }
            ++seed_checks;
        }
        for(unsigned pattern=0;pattern<3;++pattern){
            for(size_t i=0;i<src.size();++i)src[i]=pattern==0?uint32_t(i*17+1):pattern==1?0x12345678u:uint32_t(i%4);
            assert(table.Arm(shape,src,params,{1,2},5,1));
            auto* rec=table.Find(shape.destination.address+160,4);assert(rec);
            for(uint32_t index:{40u,41u,42u,43u,48u,49u,50u,51u}){
                const auto qlo=M::High(proof.low,index),qhi=M::High(proof.high,index);
                bool agree=true,first=true;uint32_t expected=0;
                for(uint64_t q=qlo;q<=qhi;++q){
                    auto r=uint32_t(index-p*uint32_t(q));
                    if(r>=p)r-=p;
                    if(r>=p)r-=p;
                    if(r>=src.size()){agree=false;break;}
                    if(first){expected=src[r];first=false;}else if(src[r]!=expected){agree=false;break;}
                }
                uint32_t got=0xdeadbeefu;
                const bool ok=rec->Word(shape.destination.address+index*4,got);
                ++checked;
                if(ok){assert(agree&&!first&&got==expected);++accepted;if(pattern==0)++unique;if(pattern==1)++uniform;}
                else {assert(got==0xdeadbeefu);++refused;}
            }
            std::array<uint32_t,4> out{11,22,33,44};
            const auto before=out;
            if(!table.Read(*rec,Composite,shape.destination.address+160,out))assert(out==before);
            assert(!table.Read(*rec,Lighting,shape.destination.address+160,out));
            table.Invalidate(shape.destination.address+160,4);
            assert(!table.Active()&&!table.Find(shape.destination.address+160,4));
        }
    }
    params[1]=180;src.fill(7);
    assert(table.Arm(shape,src,params,{1,2},5,1));
    auto* rec=table.Find(shape.destination.address+192,4);assert(rec);
    const uint64_t dest=shape.destination.address;
    table.Invalidate(dest-16,16);assert(table.Active());
    table.Invalidate(dest+720,4);assert(table.Active());
    std::array<uint32_t,1> out{};
    for(unsigned i=0;i<64;++i)assert(table.Read(*rec,Lighting,dest+192,out)&&out[0]==7);
    assert(table.Find(dest+192,4)==rec);
    for(unsigned i=0;i<1024;++i)assert(table.ReadRange(*rec,dest+40*4,out)&&out[0]==7);
    // Real #883 0x15 word 168: for the 180-DWORD dispatch and period 180,
    // the independent domain permits both the source and a zero OOB load.
    // Never turn this genuine ambiguity into a guessed CPU modulo result.
    out[0]=0xfeedfaceu;
    assert(!table.ReadRange(*rec,dest+168*4,out)&&out[0]==0xfeedfaceu);
    const auto ambiguous=rec->SamplerMirror(dest+168*4);
    assert(ambiguous.size()==2 && ambiguous[0][0]==0 && ambiguous[1][0]==7);
    auto mirror=rec->SamplerMirror(dest+160);assert(mirror.size()==1);
    assert(mirror[0]==Libs::Graphics::ProducerSamplerDomain::Descriptor({7,7,7,7}));
    table.Invalidate(dest+720,4);assert(table.FindSamplerMirror(dest+160)==rec);
    table.Invalidate(dest+160,4);assert(!table.FindSamplerMirror(dest+160));
    src.fill(9);assert(table.Arm(shape,src,params,{1,2},6,2));
    rec=table.FindSamplerMirror(dest+160);assert(rec&&rec->SamplerMirror(dest+160)[0][0]==9);
    table.Invalidate(dest,720);assert(!table.Active());
    std::printf("periods=179 word_cases=%llu accepted=%llu refused=%llu distinct=%llu uniform=%llu seed_checks=%llu\n",
        (unsigned long long)checked,(unsigned long long)accepted,(unsigned long long)refused,
        (unsigned long long)unique,(unsigned long long)uniform,(unsigned long long)seed_checks);
}
