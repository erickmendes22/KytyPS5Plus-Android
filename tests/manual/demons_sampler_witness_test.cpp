#include "demonsSamplerWitness.h"
#include <cassert>
#include <cstdio>
using namespace Libs::Graphics::DemonsSamplerWitness;
int main(){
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
