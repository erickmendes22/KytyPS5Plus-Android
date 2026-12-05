#include "graphics/host_gpu/renderer/demonsSamplerWitness.h"
#include "graphics/host_gpu/renderer/demonsHotVolumePolicy.h"
#include "graphics/host_gpu/renderer/ExactSmallProducerRead.h"
#include "graphics/host_gpu/renderer/NativeProducerInputProof.h"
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

static void CheckSparseSource() {
    const Shape shape{{0x2003005e0ull,720},{0x20ed7fcb0ull,720},{0x216ffe810ull,16},180,3};
    std::array<uint32_t,180> values{};
    SourceAvailability mask{};
    ReadTable table;
    constexpr uint64_t dest=0x20ed7fcb0ull;
    for(unsigned unavailable=0;unavailable<180;++unavailable) {
        values.fill(0xdeadbeef);
        unsigned calls=0;
        assert(CaptureSparse180(values,mask,[&](size_t first,std::span<uint32_t> dst){
            ++calls;
            for(size_t i=0;i<dst.size();++i)dst[i]=uint32_t(1000+first+i);
            return unavailable<first || unavailable>=first+dst.size();
        }));
        assert(!mask.complete && !mask.Has(unavailable) && calls<=17);
        for(unsigned i=0;i<180;++i)
            assert(mask.Has(i)?values[i]==1000+i:values[i]==0xdeadbeef);
        assert(table.Arm(shape,values,std::array{180u,180u,0u,0u},{1,2},unavailable+1,1,mask));
        auto* rec=table.Find(dest,4);assert(rec);
        std::array<uint32_t,4> out{11,22,33,44};
        const auto before=out;
        const bool hot=unavailable<80||unavailable>83;
        assert(table.ReadRange(*rec,dest+80*4,out)==hot);
        if(hot)assert((out==std::array<uint32_t,4>{1080,1081,1082,1083}));
        else assert(out==before);
        const auto mirror=rec->SamplerMirror(dest+80*4);
        assert(mirror.size()==(hot?1:0));
        if(hot)assert(mirror.front()==out);
        const auto ambiguous=rec->SamplerMirror(dest+168*4);
        assert(ambiguous.size()==((unavailable<168||unavailable>171)?2:0));
    }
    assert(!CaptureSparse180(values,mask,[](size_t,std::span<uint32_t>){return false;}));
    assert(!mask.Any()&&!mask.Has(80));
    assert(CaptureSparse180(values,mask,[](size_t,std::span<uint32_t> v){std::fill(v.begin(),v.end(),7);return true;}));
    assert(mask.complete&&mask.Has(179));
    assert(!mask.Has(796));
}

static void CheckHotSamplerWitness() {
    using namespace Libs::Graphics::DemonsSamplerWitness;

    unsigned n=0;
    for(uint64_t i=1;i<=10000;++i){
        Tracker t;
        auto v=t.Begin(i);assert(v);assert(t.SetSnapshot(v));assert(t.Arm(v,"source_not_authoritative"));
        std::array<uint32_t,CapturedWords> words{};
        Raw ref{};
        for(unsigned j=0;j<4;++j)words[80+j]=words[Words+4+j]=ref[j]=(i%13)?uint32_t(i*179+j):0;
        words[Words]=words[Words+1]=Words;
        t.Mutate(Address+16,4,"adjacent");
        assert(t.Observe(i,i,true,true)==v);
        assert(!t.Observe(i,i,true,true));
        assert(t.BeginPublication(i,i,true,true));
        std::array<uint8_t,24> bytes{};
        for(unsigned j=0;j<4;++j)for(unsigned b=0;b<4;++b)bytes[4+j*4+b]=uint8_t(ref[j]>>(8*b));
        Raw got{};auto p=t.Publish(Address-4,bytes,got);assert(p==v&&got==ref);
        assert(Compare(words,v,p,true,got)==Result::Match);++n;
        got[i%4]^=1;assert(Compare(words,v,p,true,got)==Result::Divergence);++n;
        got=ref;words[Words+4+i%4]^=1;assert(Compare(words,v,p,true,got)==Result::Divergence);++n;
        words[Words+4+i%4]^=1;assert(Compare(words,v,p,false,got)==Result::Incomplete);++n;
        auto next=t.Begin(i);assert(next&&next!=v);
        assert(Compare(words,next,v,true,got)==Result::Incomplete);++n;
        assert(t.SetSnapshot(next));assert(t.Observe(i,i,true,true)==next);
        t.Mutate(Address+15,1,"same_tick_partial_write");
        assert(!t.BeginPublication(i,i,true,true));assert(!t.Publish(Address-4,bytes,got));++n;
        words[Words+1]=179;assert(Compare(words,v,v,true,ref)==Result::Incomplete);++n;
        words[Words+1]=180;assert(Compare(std::span(words).first(187),v,v,true,ref)==Result::Incomplete);++n;
    }
    Tracker t;for(unsigned i=0;i<Budget;++i)assert(t.Begin(i+1));assert(!t.Begin(Budget+1));
    Tracker no;auto v=no.Begin(5);assert(v);assert(!no.Observe(5,5,true,true));assert(no.SetSnapshot(v));
    assert(!no.Observe(5,4,true,true));assert(!no.Observe(6,6,true,true));assert(!no.Observe(5,5,false,true));
    assert(no.Observe(5,5,true,true));assert(!no.BeginPublication(5,5,false,true));
    assert(Touches(Address-1,2)&&!Touches(Address-1,1)&&Touches(0,0));
    printf("%u differential and identity cases; %u capture budget; 7056 seed/lane cases certified\n",n,Budget);

}

static void CheckNativeUploadProof() {
    using Libs::Graphics::NativeProducerInputProof::Table;
    using Libs::Graphics::NativeProducerInputProof::Mapping;
    unsigned owner1=0,owner2=0;
    constexpr uint64_t base=0x200300500ull;
    for(unsigned n=1;n<=96;++n){
        Table t;const Mapping stamp{n,1};
        std::array<uint32_t,180> input{},out{};out.fill(0xdeadbeefu);
        for(unsigned i=0;i<input.size();++i)input[i]=i*19u+n;
        const auto data=std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(input.data()),sizeof(input));
        t.Watch(base,sizeof(input),stamp);
        assert(!t.Read(&owner1,base+320,stamp,std::span(out).first(4)));
        t.Upload(&owner1,base,data.first(320));
        assert(!t.Read(&owner1,base+320,stamp,std::span(out).first(4)));
        t.Upload(&owner1,base+320,data.subspan(320));
        assert(t.Read(&owner1,base+320,stamp,std::span(out).first(4)));
        assert(std::equal(out.begin(),out.begin()+4,input.begin()+80));
        assert(!t.Read(&owner2,base+320,stamp,std::span(out).first(4)));
        t.Invalidate(base+720,4);
        assert(t.Read(&owner1,base,stamp,out)&&out==input);
        t.Upload(&owner1,base+321,data.subspan(321,1));
        assert(!t.Read(&owner1,base+320,stamp,std::span(out).first(4)));
        t.Upload(&owner2,base,data);
        assert(!t.Read(&owner1,base,stamp,out));
        assert(t.Read(&owner2,base,stamp,out)&&out==input);
        t.Invalidate(base+1,1);assert(!t.Read(&owner2,base,stamp,out));
        t.Upload(&owner2,base,data);t.Watch(base,sizeof(input),{n,2});
        assert(!t.Read(&owner2,base,stamp,out));assert(!t.Read(&owner2,base,{n,2},out));
    }
    std::puts("native upload identity/partial upload/overwrite/remap checks passed");
}
int main() {
    using Libs::Graphics::DemonsHotVolumePolicy::Skip;
    static_assert(Skip(true,true,0xb358b44018ddbcafull,0x15));
    static_assert(!Skip(true,false,0xb358b44018ddbcafull,0x15));
    static_assert(!Skip(false,true,0xb358b44018ddbcafull,0x15));
    static_assert(!Skip(true,true,0xb358b44018ddbcafull,0x16));
    static_assert(!Skip(true,true,0xb358b44018ddbcafull^1u,0x15));
    CheckNativeUploadProof();
    CheckHotSamplerWitness();
    CheckSparseSource();
    {
        // The 974 and 975 captured source words differ. Certify the live
        // source rather than a remembered value. Without the canonical
        // GPU variant, the wide original precision envelope must refuse.
        const Shape matrix{{0x200300a00ull,3184},{0x208880010ull,3184},
                           {0x2174ff4f8ull,16},796,13};
        std::array<uint32_t,MaxWords> source{};
        SourceAvailability known{};known.complete=false;known.known.set(HotStructuralIndex);
        for(uint32_t observed:{0x020b7c00u,0x020b9500u,0xdeadbeefu,0u}) {
            source[HotStructuralIndex]=observed;
            ReadTable t;
            const std::array params{796u,796u,0u,0u};
            assert(t.Arm(matrix,source,params,{1,2},7,1,known,true));
            auto* rec=t.Find(HotStructuralAddress,4);assert(rec);
            uint32_t value=0;
            assert(rec->Word(HotStructuralAddress,value)&&value==observed);
            assert(!rec->Word(HotStructuralAddress-4,value));
            t.Invalidate(HotStructuralAddress,4);assert(!t.Find(HotStructuralAddress,4));
            assert(t.Arm(matrix,source,params,{1,2},8,1,known,false));
            rec=t.Find(HotStructuralAddress,4);assert(rec);
            assert(!rec->Word(HotStructuralAddress,value));
        }
        // Independently rounded reference using host IEEE binary32.
        const volatile float period=796.0f;
        const volatile float reciprocal=1.0f/period;
        const volatile float product=reciprocal*4294966784.0f;
        assert(std::bit_cast<uint32_t>(static_cast<float>(reciprocal))==M::CanonicalReciprocalBits);
        assert(std::bit_cast<uint32_t>(static_cast<float>(product))==M::CanonicalProductBits);
        for(uint32_t i=0;i<796;++i)assert(M::Index(i,796,uint32_t(product))==i);
        std::puts("0x15 canonical GPU rounding: 796 lanes, changing data, missing source and invalidated writer passed");
    }
    {
        // The #972 structural reader consumes word 768, not the six
        // deferred native leaves. The original quotient envelope contains
        // both an in-range load and a formatted zero. Check both, with
        // actual source bytes, and reject absent or divergent operands.
        const Shape matrix{{0x200300a00ull,3184},{0x208880010ull,3184},
                           {0x2174ff4f8ull,16},796,13};
        ReadTable t;
        std::array<uint32_t,MaxWords> source{};
        SourceAvailability availability{};availability.complete=false;
        availability.known.set(HotStructuralIndex);
        assert(t.Arm(matrix,source,std::array{796u,796u,0u,0u},{1,2},7,1,availability));
        auto* rec=t.Find(HotStructuralAddress,4);assert(rec);
        uint32_t value=0xdeadbeefu;
        assert(!rec->Word(HotStructuralAddress,value));
        assert(rec->HotStructuralWord(HotStructuralAddress,value)&&value==0);
        assert(!rec->HotStructuralWord(HotStructuralAddress-4,value));
        rec->source[HotStructuralIndex]=0x3f800000u;value=0xdeadbeefu;
        assert(!rec->HotStructuralWord(HotStructuralAddress,value)&&value==0xdeadbeefu);
        rec->source[HotStructuralIndex]=0;rec->source_availability.known.reset(HotStructuralIndex);
        assert(!rec->HotStructuralWord(HotStructuralAddress,value)&&value==0xdeadbeefu);
        rec->source_availability.known.set(HotStructuralIndex);rec->proof=M::Lookup(795);
        assert(!rec->HotStructuralWord(HotStructuralAddress,value));
        std::puts("hot 0x15 structural word: exact zero, divergent, unavailable and wrong-shape controls passed");
    }
    {
        const Shape branch{{0x20ec7ff60ull,16},{HotBranchAddress,16},{0x23135c9f8ull,16},4,1};
        assert(branch.Valid()&&branch.BranchShape());
        for(uint32_t period=1;period<=4;++period) {
            ReadTable t;SourceAvailability available{};available.complete=false;available.known.set(0);
            std::array<uint32_t,4> src{0xdeadbeefu,2u,3u,4u},params{4u,period,0u,0u};
            assert(t.Arm(branch,src,params,{1,2},11,1,available));
            auto* record=t.Find(HotBranchAddress,4);assert(record);
            uint32_t value=0;assert(record->Word(HotBranchAddress,value)&&value==src[0]);
            assert(!record->Word(HotBranchAddress+4,value));
            assert(!t.FindSamplerMirror(HotBranchAddress));
            t.Invalidate(HotBranchAddress+4,4);assert(!t.Find(HotBranchAddress,4));
            params[1]=0;assert(!t.Arm(branch,src,params,{1,2},12,1,available));
            params[1]=period;available.known.reset(0);assert(!t.Arm(branch,src,params,{1,2},12,1,available));
        }
        std::puts("0x15 branch producer: all four positive periods, unavailable word and writer mutation passed");
    }
    // Replay the 796-word producer shape with diverse input values and
    // reciprocal periods. Each accepted batch must equal the independent
    // scalar Word() path; a single ambiguous lane refuses atomically.
    {
        const Shape matrix {{0x200300a00ull,3184},{0x208880010ull,3184},
                            {0x2174ff4f8ull,16},796,13};
        ReadTable table;
        std::array<uint32_t,MaxWords> source{};
        uint64_t checked=0,admitted=0,refused=0;
        for(uint32_t period : {2u,3u,7u,180u,795u,796u}) {
            for(uint32_t pattern=0;pattern<3;++pattern) {
                for(uint32_t j=0;j<source.size();++j)
                    source[j]=pattern==0?j*0x9e3779b9u:pattern==1?7u:(j%3u);
                assert(table.Arm(matrix,source,std::array{796u,period,0u,0u},{1,2},10,1));
                auto* record=table.Find(matrix.destination.address,4);assert(record);
                for(uint32_t first=0;first<matrix.words;++first) {
                    for(uint32_t n=1;n<=MaxOrdinaryRunWords;++n) {
                        std::array<uint32_t,MaxOrdinaryRunWords> expected{},actual{};
                        actual.fill(0xdeadbeefu);
                        bool all=first+n<=matrix.words;
                        for(uint32_t j=0;all&&j<n;++j)
                            all=record->Word(matrix.destination.address+4ull*(first+j),expected[j]);
                        const auto before=actual;
                        const bool ok=table.ReadRange(*record,matrix.destination.address+4ull*first,
                                                      std::span(actual).first(n));
                        assert(ok==all);
                        if(ok){assert(std::equal(actual.begin(),actual.begin()+n,expected.begin()));++admitted;}
                        else {assert(actual==before);++refused;}
                        ++checked;
                    }
                }
            }
        }
        assert(admitted && refused && checked==6ull*3*796*16);
        std::array<uint32_t,17> too_wide{};
        auto* record=table.Find(matrix.destination.address,4);assert(record);
        assert(!table.ReadRange(*record,matrix.destination.address,too_wide));
        std::printf("matrix run equivalence: %llu accepted=%llu refused=%llu\n",
            static_cast<unsigned long long>(checked),static_cast<unsigned long long>(admitted),
            static_cast<unsigned long long>(refused));
    }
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
