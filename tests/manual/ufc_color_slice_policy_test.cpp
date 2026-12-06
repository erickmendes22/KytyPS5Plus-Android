#include "graphics/host_gpu/renderer/CompletedMetadataSlice.h"
#include "graphics/host_gpu/renderer/cache/GpuColorMetadataPolicy.h"
#include "graphics/host_gpu/renderer/MeasuredIndirectRead.h"
#include "graphics/host_gpu/renderer/ProvenPublication.h"
#include "graphics/host_gpu/renderer/cache/ColorMetadataFillProof.h"
#include <cassert>
#include <cstdio>
#include <algorithm>
#include <array>
#include <random>
#include "graphics/host_gpu/renderer/UntouchedSrtRegions.h"
#include "graphics/host_gpu/renderer/srtCleanPageProof.h"
#include <vector>
using namespace Libs::Graphics;
static void TestMeasuredReadbackPolicies() {
    namespace D=MeasuredIndirectRead;
    namespace G=GpuColorMetadataPolicy;
    assert(D::Target(0x16,0x503037057cade3dfull,0x20fa6b890ull,4));
    assert(D::Target(0x16,0x873eb8affbd8bf12ull,0x207b22960ull,4));
    assert(!D::Target(0x15,0x503037057cade3dfull,0x20fa6b890ull,4));
    assert(D::Target(0x16,0x503037057cade3dfull,0x20fa6bc50ull,4));
    assert(D::Target(0x16,0x873eb8affbd8bf12ull,0x207b262d0ull,4));
    assert(!D::Target(0x16,0x1234ull,0x207b22960ull,4));
    assert(!D::Target(0x16,0x503037057cade3dfull,0,4));
    assert(!D::Target(0x16,0x503037057cade3dfull,0x207b22961ull,4));
    assert(!D::Target(0x16,0x503037057cade3dfull,UINT64_MAX-3,4));
    assert(!D::Target(0x16,0x503037057cade3dfull,0x20fa6b890ull,12));
    unsigned scenarios=0, accepted=0;
    for(uint64_t current=1;current<=20;++current)
    for(uint64_t writer=0;writer<=21;++writer)
    for(uint64_t known=0;known<=current;++known)
    for(unsigned flags=0;flags<8;++flags) {
        const bool pre=flags&1, post=flags&2, mutation=flags&4;
        unsigned waits=0,probes=0,reads=0;
        uint32_t output=0xdeadbeefu;
        const uint32_t observed=0x12345678u+uint32_t(writer);
        const auto actual=D::ClosedWord(writer,known,current,output,
            [&]{++probes;return pre;},
            [&](uint64_t t){assert(t==writer && t<current);++waits;},
            [&](uint32_t& word){++reads;word=observed;return post&&!mutation;});
        const bool valid=writer!=0&&writer<current;
        const bool should_wait=valid&&writer>known&&pre;
        const bool should_read=valid&&(writer<=known||pre);
        const bool expected=should_read&&post&&!mutation;
        assert(actual==expected);
        assert(waits==unsigned(should_wait));
        assert(probes==unsigned(valid&&writer>known));
        assert(reads==unsigned(should_read));
        assert(output==(expected?observed:0xdeadbeefu));
        ++scenarios;accepted+=actual;
    }
    // Reference is independent of the production mask lookup and word test.
    const auto accepts=[](uint8_t b,uint32_t mask){
        switch(b){case 0:return bool(mask&1);case 0x10:return bool(mask&2);
        case 0x20:return bool(mask&4);case 0x40:return bool(mask&8);
        case 0x80:return bool(mask&16);case 0xc0:return bool(mask&32);default:return false;}
    };
    unsigned word_cases=0;
    for(uint32_t mask=0;mask<64;++mask)
    for(uint32_t a=0;a<256;++a) {
        assert(G::NoClearWord(a*0x01010101u,mask)==!accepts(uint8_t(a),mask));
        ++word_cases;
        for(uint32_t b=0;b<256;++b){
            const uint32_t w=(a*0x00010101u)|(b<<24);
            assert(G::NoClearWord(w,mask)==(a!=b||!accepts(uint8_t(a),mask)));
            ++word_cases;
        }
    }
    std::mt19937 random(981);
    unsigned resolved=0;
    for(unsigned i=0;i<200000;++i){
        std::array<uint32_t,1024> words{};
        const uint32_t mask=random()%64;
        const uint8_t code=i%3?G::Codes[random()%6]:uint8_t(random());
        words.fill(uint32_t(code)*0x01010101u);
        if(i%2)words[random()%words.size()]^=1u<<(random()%32);
        if(i%7==0)words.back()^=1u<<(random()%32);
        const bool clear=accepts(uint8_t(words.front()),mask)&&
            std::all_of(words.begin(),words.end(),[&](auto w){return w==uint32_t(uint8_t(words.front()))*0x01010101u;});
        bool noclear=false;
        for(auto offset:G::NoClearWordOffsets(sizeof(words))){
            assert(offset%4==0&&offset+4<=sizeof(words));
            const bool authoritative=random()%2;
            if(authoritative&&G::NoClearWord(words[offset/4],mask))noclear=true;
        }
        assert(!noclear||!clear);resolved+=noclear;
    }
    assert(G::NoClearWordOffsets(3)[0]==UINT64_MAX);
    assert(G::NoClearWordOffsets(5)[0]==UINT64_MAX);
    std::printf("DS closed read: %u cases, %u accepted; UFC: %u word cases, 200000 slices, %u resolved, zero false no-clear\n",scenarios,accepted,word_cases,resolved);
}
static void TestProvenPublication() {
    using namespace ProvenPublication;
    uint64_t cases=0;
    for(uint64_t p:{4096ull,16384ull,65536ull})
    for(uint64_t a=0;a<20;++a)
    for(uint64_t b=0;b<20;++b)
    for(uint64_t delta:{0ull,1ull,4ull}) {
        auto address=a*p+delta, bytes=b*p+delta;
        assert(WholePages(address,bytes,p,65536)==(a>0&&b>0&&delta==0&&bytes<=65536));++cases;
    }
    assert(!WholePages(UINT64_MAX-4095,4096,4096,65536));
    assert(!WholePages(4096,4096,0,65536));
    std::mt19937 rng(983);
    unsigned accepted=0;
    for(unsigned n=0;n<100000;++n){
        PageBatch<8> batch{{},0x100000,4096};
        std::array<uint8_t,4096> expected{}, actual{};
        unsigned count=rng()%13;
        bool valid=count>0&&count<=8;
        uint64_t last=0;
        for(unsigned i=0;i<count;++i){
            uint64_t start=last+rng()%96, end=start+1+rng()%512;
            if(n%17==0&&i==1)start=last-1;
            if(n%23==0&&i==0)end=0;
            if(n%31==0&&i==1)end=4097;
            if(end<=start||start<last||end>4096)valid=false;
            if(valid)std::fill(expected.begin()+start,expected.begin()+end,uint8_t{1});
            batch.Add(0x100000+start,0x100000+end);
            last=end;
        }
        assert(batch.Complete()==valid);
        if(valid){
            ++accepted;uint64_t offset=0;
            for(size_t i=0;i<batch.count;++i){auto s=batch.spans[i];assert(s.offset==offset);offset+=s.bytes;
                std::fill_n(actual.begin()+s.address-batch.begin,s.bytes,uint8_t{1});}
            assert(actual==expected&&offset==batch.used);
        }
    }
    std::printf("%llu page geometry cases, 100000 dirty interval sets, %u admitted, zero mismatches\n",
                (unsigned long long)cases,accepted);
}
static void TestUntouchedSrtRegions() {
    std::mt19937_64 rng(984);
    UntouchedSrtRegions a;
    std::vector<bool> ref(UntouchedSrtRegions::Bits);
    unsigned comparisons=0;
    for(unsigned i=0;i<100000;i++) {
        const uint64_t address=rng()&((1ull<<43)-1);
        const uint64_t bytes=i<10000?1+rng()%262144:1+rng()%1024;
        if(i%3==0) {
            a.Mark(address,bytes);
            for(auto k=address>>16;k<=(address+bytes-1)>>16;++k)
                ref[k&(UntouchedSrtRegions::Bits-1)]=true;
        }
        for(unsigned j=0;j<4;j++){
            uint64_t p=j==0?address:(rng()&((1ull<<43)-1));p&=~4095ull;
            assert(a.NeverTouched(p,4096)==!ref[(p>>16)&(UntouchedSrtRegions::Bits-1)]);
            ++comparisons;
        }
    }
    UntouchedSrtRegions wrap;
    constexpr auto edge=UntouchedSrtRegions::Bits<<16;
    wrap.Mark(edge-4,8);
    assert(!wrap.NeverTouched(edge-4096,4096));
    assert(!wrap.NeverTouched(0,4096));
    assert(wrap.NeverTouched(65536,4096));
    assert(!wrap.NeverTouched(65535,2));assert(!wrap.NeverTouched(0,0));
    wrap.Mark(UINT64_MAX-1,3);assert(!wrap.NeverTouched(65536,4096));
    UntouchedSrtRegions wide;wide.Mark(0,edge);
    assert(!wide.NeverTouched(17ull<<20,4096));
    std::printf("%u randomized negative ownership checks passed\n",comparisons);
    UntouchedSrtRegions buffers,images;
    SrtCleanPageProof current,legacy;
    constexpr uint64_t base=0x200000000ull;
    uint64_t oldProbes=0,newProbes=0,checks=0;
    for(uint64_t epoch=1;epoch<=10000;++epoch){
        buffers.Mark(base+0x1000000+epoch*65536,4);
        if(epoch%100==0)images.Mark(base+(epoch/100-1)*65536,4096);
        for(uint64_t region=0;region<128;++region){
            auto page=base+region*65536;
            const bool clean=region>=epoch/100;
            for(unsigned repeat=0;repeat<2;++repeat){
                const auto o=legacy.Prove(page,epoch,epoch,[&]{++oldProbes;return clean;});
                const auto n=current.ProveCold(page,epoch,epoch,[&]{
                    return buffers.NeverTouched(page,4096)&&images.NeverTouched(page,4096);
                },[&]{++newProbes;return clean;});
                assert(!o||clean);assert(!n||clean);assert(!o||n);++checks;
            }
        }
    }
    assert(newProbes<oldProbes);
    std::printf("%llu ownership proof checks; legacy probes %llu, new %llu; no false clean\n",
        (unsigned long long)checks,(unsigned long long)oldProbes,(unsigned long long)newProbes);
}

int main() {
    {
        using namespace Libs::Graphics::CompletedMetadataSlice;
        unsigned cases=0;
        for(unsigned bytes=0;bytes<8196;++bytes)for(unsigned writer=0;writer<5;++writer)
        for(unsigned known=0;known<5;++known)for(unsigned flags=0;flags<4;++flags) {
            assert(Eligible(bytes,writer,known,4,flags&1,flags&2)==
                (bytes>=4 && bytes<=8192 && !(bytes&3) && writer>0 && writer<4 && writer<=known && flags==3));
            ++cases;
        }
        std::array<uint32_t,2048> words{};
        for(unsigned i=0;i<words.size();++i) {
            words[i]=0xffffffffu;
            unsigned calls=0;
            const auto read=[&](uint64_t offset,uint32_t& word){++calls;word=words[offset/4];return true;};
            const auto reject=[](uint32_t word){return Libs::Graphics::GpuColorMetadataPolicy::NoClearWord(word,1);};
            assert(Prove(words.size()*4,1,1,2,true,true,read,reject));
            assert(calls==i+1);
            calls=0;
            assert(!Prove(words.size()*4,2,1,3,true,true,read,reject)&&calls==0);
            words[i]=0;
        }
        assert(!Prove(words.size()*4,1,1,2,true,true,[&](uint64_t offset,uint32_t& word){
            word=words[offset/4];return true;
        },[](uint32_t word){return Libs::Graphics::GpuColorMetadataPolicy::NoClearWord(word,1);}));
        std::printf("Completed metadata gates: %u; 2048 mismatch positions\n",cases);
    }

    // Validate fallback side effects and the exact legacy ordering. The
    // production helper is called only after the actual buffer proof.
    for(unsigned bits=0;bits<4;++bits) {
        unsigned phase=0,publishes=0,clears=0,expands=0;
        const bool decodes=bits&1,proof=bits&2;
        const auto admitted=GpuColorMetadataPolicy::MaterializeCertifiedZeroSlice(decodes,
            [&]{assert(phase==0);++publishes;phase=1;return proof;},
            [&]{assert(phase==1);++clears;phase=2;},
            [&]{assert(phase==2);++expands;phase=3;});
        assert(admitted==(decodes&&proof));
        assert(publishes==unsigned(decodes));
        assert(clears==unsigned(admitted)&&expands==unsigned(admitted));
        assert(phase==(admitted?3u:decodes?1u:0u));
    }
    TestUntouchedSrtRegions();
    TestProvenPublication();
    TestMeasuredReadbackPolicies();
    using G=GpuColorMetadataPolicy::SliceDecision;
    using GpuColorMetadataPolicy::ClassifySlice;
    assert(ClassifySlice(false,false,false)==G::Unresolved);
    assert(ClassifySlice(false,false,true)==G::Unresolved);
    assert(ClassifySlice(false,true,false)==G::NoClear);
    assert(ClassifySlice(false,true,true)==G::Unresolved);
    assert(ClassifySlice(true,true,true)==G::Clear);
    assert(ClassifySlice(true,true,false)==G::NoClear);
    ColorMetadataFillProof::Table t;
    t.RecordFill(0x10000,0x3000,0xffffffffu,7,1,1,11);
    t.RecordFill(0x20000,0x1000,0,8,1,1,22);
    t.Invalidate(0x20000,0x1000);
    assert(t.Find(0x10000,0x1000,1,1,11));
    assert(!t.Find(0x10000,0x1000,1,1,22));
    assert(!t.Find(0x10000,0x1000,1,2,11));
    t.Invalidate(0x11004,4);
    assert(t.Find(0x10000,0x1000,1,1,11));
    assert(t.Find(0x11000,1,1,1,11));
    assert(!t.Find(0x11004,4,1,1,11));
    assert(t.Find(0x11008,1,1,1,11));
    assert(!t.Find(0x11000,0x1000,1,1,11));
    assert(t.Find(0x12000,0x1000,1,1,11));
    // Repeated churn in an unrelated buffer must not evict a live proof.
    for(unsigned i=0;i<128;++i) {
        t.RecordFill(0x20000,0x1000,0,9+i,1,1,22);
        t.Invalidate(0x20000,0x1000);
    }
    assert(t.Find(0x10000,0x1000,1,1,11));
    assert(ClassifySlice(false,true,true,true)==G::NoClear);
    assert(ClassifySlice(false,false,true,true)==G::Unresolved);
    assert(ClassifySlice(true,true,true,true)==G::Unresolved);
    ColorMetadataFillProof::Table joined;
    joined.RecordFill(0x10000,0x1000,0,10,1,2,3);
    joined.RecordFill(0x11000,0x1000,0,11,1,2,3);
    uint8_t value=42;
    const auto exact=[](uint64_t p,uint64_t n,uint64_t writer){
        return n==0x1000 && ((p==0x10000 && writer==10)||(p==0x11000 && writer==11));
    };
    assert(joined.Prove(0x10000,0x2000,1,2,3,value,exact) && value==0);
    assert(!joined.Prove(0x10000,0x2000,1,2,4,value,exact));
    assert(!joined.Prove(0x10000,0x2000,1,3,3,value,exact));
    assert(!joined.Prove(0x10000,0x2000,1,2,3,value,
        [](uint64_t,uint64_t,uint64_t w){return w==10;}));
    joined.RecordFill(0x11000,0x1000,0xffffffffu,12,1,2,3);
    assert(!joined.Prove(0x10000,0x2000,1,2,3,value,[](auto,auto,auto){return true;}));
    joined.Invalidate(0x10004,4);
    assert(!joined.Prove(0x10000,0x1000,1,2,3,value,[](auto,auto,auto){return true;}));
    // Independent byte-level memory model; a certificate is never the oracle.
    struct Byte { uint64_t tick=0; uint8_t code=0; };
    constexpr uint64_t base=0x10000;
    constexpr unsigned B=4096,N=16*B;
    std::array<Byte,N> mem{};
    ColorMetadataFillProof::Table proof;
    std::mt19937 rng(977);
    unsigned admitted=0;
    for(unsigned tick=1;tick<=40000;++tick) {
        unsigned block=rng()%16, n=1+rng()%std::min(5u,16-block), off=block*B, len=n*B;
        const auto code=std::array<uint8_t,7>{0,0x10,0x20,0x40,0x80,0xc0,0xff}[rng()%7];
        if(rng()%4==0) {
            unsigned skip=rng()%len;off+=skip;len=1+rng()%std::min(128u,len-skip);
            proof.Invalidate(base+off,len);
            for(unsigned i=off;i<off+len;++i)mem[i]={};
        } else {
            const bool uniform=rng()%8!=0;
            proof.RecordFill(base+off,len,uint32_t(code)*0x01010101u^(uniform?0u:0x100u),tick,1,2,3);
            for(unsigned i=off;i<off+len;++i)mem[i]=uniform?Byte{tick,code}:Byte{};
        }
        for(unsigned q=0;q<10;++q) {
            unsigned x=q<4?off:(rng()%16)*B;
            unsigned size=q%3==0?1:q%3==1?std::min(B,N-x):1+rng()%std::min(4*B,N-x);
            const auto expected=mem[x].code;
            bool correct=q<8;
            for(unsigned i=x;i<x+size;++i)correct=correct&&mem[i].tick&&mem[i].code==expected;
            const auto verified=[&](uint64_t p,uint64_t count,uint64_t writer){
                if(q>=8 || p<base || p-base+count>N || !writer)return false;
                for(uint64_t i=p-base;i<p-base+count;++i)if(mem[i].tick!=writer)return false;
                return true;
            };
            uint8_t result=0x5a;
            const bool accepted=proof.Prove(base+x,size,1,2+(q==8),3+(q==9),result,verified);
            if(accepted){assert(correct&&result==expected);++admitted;}
            else assert(result==0x5a);
        }
    }
    assert(admitted==212769);
    unsigned resolved=0;
    for(unsigned i=0;i<200000;++i) {
        std::array<uint8_t,257> bytes;
        const uint8_t code=i%2==0?0:0xff;
        bytes.fill(code);
        if(rng()%2){bytes[1+rng()%256]^=1u;if(rng()%2)bytes.back()^=2u;}
        const bool uniform=std::all_of(bytes.begin(),bytes.end(),[&](auto b){return b==code;});
        const bool known=rng()%4!=0, full=known&&uniform&&rng()%2, last=rng()%3!=0;
        const bool different=known&&last&&bytes.back()!=code;
        const auto observed=ClassifySlice(full,known,code==0,different);
        if(observed!=G::Unresolved){assert((observed==G::Clear)==(code==0&&uniform));++resolved;}
    }
    assert(resolved>80000);
    // The expanded proof may use any authoritative fragment, including
    // neither endpoint. Check against a completely independent byte scan.
    unsigned old_noops=0,new_noops=0;
    for(unsigned j=0;j<20000;++j) {
        ColorMetadataFillProof::Table fragments;
        constexpr unsigned N=64;
        std::array<uint8_t,N> data{},known{};
        std::array<uint64_t,N> version{};
        const auto mask=uint32_t(rng()%64);
        const auto accepts=[&](uint8_t c) {
            for(unsigned i=0;i<GpuColorMetadataPolicy::Codes.size();++i)
                if(GpuColorMetadataPolicy::Codes[i]==c)return bool(mask&(1u<<i));
            return false;
        };
        data.fill(GpuColorMetadataPolicy::Codes[rng()%6]);
        if(j%3==0)data[1+rng()%(N-1)]=0xff;
        else if(j%3==1)data[rng()%N]=GpuColorMetadataPolicy::Codes[rng()%6];
        for(unsigned k=0;k<8;++k) {
            unsigned x=rng()%N,len=1;
            while(x+len<N&&len<8&&data[x+len]==data[x])++len;
            fragments.RecordFill(base+x,len,uint32_t(data[x])*0x01010101u,k+1,1,2,3);
            for(unsigned i=x;i<x+len;++i){known[i]=1;version[i]=k+1;}
        }
        if(j%7==0){unsigned x=rng()%N;data[x]^=1;known[x]=0;version[x]=0;}
        if(j%13==0){known.fill(0);version.fill(0);}
        const auto certify=[&](uint64_t p,uint8_t c) {
            const auto x=p-base;
            if(x>=N||!known[x])return false;
            const auto* record=fragments.Find(p,1,1,2,3);
            return record&&record->tick==version[x]&&record->code==c&&data[x]==c;
        };
        const bool prior=(certify(base,data[0])&&!accepts(data[0])) ||
            (certify(base,data[0])&&certify(base+N-1,data.back())&&data[0]!=data.back());
        const bool expanded=prior || fragments.ProveNoClear(base,N,accepts,certify);
        const bool clear=accepts(data.front())&&std::all_of(data.begin(),data.end(),
            [&](uint8_t c){return c==data.front();});
        assert(!expanded||!clear);
        assert(!fragments.ProveNoClear(base,N,accepts,[](auto,auto){return false;}));
        old_noops+=prior;new_noops+=expanded;
    }
    assert(new_noops>old_noops);
    std::printf("UFC fragment proofs: 20000 cases, endpoint=%u any_fragment=%u, zero false no-clears\n",old_noops,new_noops);
    std::printf("UFC proof: 400000 byte queries (%u accepted), 200000 slice controls (%u resolved) passed\n",admitted,resolved);
}
