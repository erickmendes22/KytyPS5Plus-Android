#include "graphics/host_gpu/renderer/astroCrashEvidence.h"
#include "graphics/guest_gpu/command_processor/astroIndirectReadPolicy.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
using namespace Libs::Graphics::AstroIndirectReadPolicy;
static void CrashEvidenceTest() {
    using namespace Libs::Graphics::AstroCrashEvidence;
    constexpr std::string_view drivers[] = {"custom-fnv64:1d6856d878bbf55d:d9ce60", "custom-fnv64:077db5d9fc02ac2f:66b870", "custom-fnv64:e6e22942d9b9836c:8119b8", "system", ""};
    for (unsigned d=0; d<5; ++d) for (unsigned astro=0; astro<2; ++astro)
        assert(EnabledFor(astro, drivers[d]) == (astro && d<2));
    History history;
    assert(history.Size()==0 && !MissingAfter(history,0));
    Ops ops;
    for (uint32_t i=0;i<40;++i) ops.Push({9,i,0x1234,0,Kind::Draw,3,1,0,2});
    assert(ops.Size()==16 && ops.Total()==40 && ops.Truncated());
    for (unsigned i=0;i<16;++i) assert(ops.At(i).shader==24+i);
    for (uint64_t tick=1;tick<=100;++tick) {
        SubmissionStamp stamp{};stamp.tick=tick;stamp.submit=tick*3;
        stamp.result=tick==100?-4:0;
        stamp.ops=ops;
        stamp.ops.Push({stamp.submit,0x4567,0,0x8000,Kind::DispatchIndirect,0,0,0,0});
        history.Push(stamp);
        assert(history.At(history.Size()-1).tick==tick);
    }
    assert(history.Size()==64 && history.Total()==100 && history.At(0).tick==37);
    assert(MissingAfter(history,35) && !MissingAfter(history,36) && !MissingAfter(history,100));
    for(unsigned i=0;i<64;++i){auto& s=history.At(i);assert(s.tick==37+i && s.ops.At(15).submit==s.submit);
        assert(s.ops.At(15).kind==Kind::DispatchIndirect && s.ops.At(15).args_address==0x8000);
        assert(s.ops.Total()==41 && s.ops.Truncated() && s.result==(i==63?-4:0));}
    ops.Clear();assert(!ops.Size()&&!ops.Total()&&!ops.Truncated());
    ops.Push({1,2,3,0,Kind::Dispatch,4,5,6,0});assert(ops.At(0).shader==2 && ops.Size()==1);
    SubmissionStamp empty{};empty.tick=101;history.Push(empty);
    assert(history.At(63).ops.Size()==0 && history.At(63).tick==101);
    std::puts("Astro crash evidence: 10 driver/profile combinations, 100 submits, 40/41 op wrap, ordering, empty and truncation cases");
}
int main() {
    CrashEvidenceTest();
    unsigned ranges=0, gates=0, stamps=0;
    for(uint64_t a=0;a<8192;++a) for(uint64_t n=0;n<=32;++n) {
        bool expected=(n==4 || n==16 || n==20) && a%4==0 && a/4096==(a+n-1)/4096;
        assert(Range(a,n)==expected);++ranges;
    }
    assert(!Range(UINT64_MAX-3,4));
    assert(!Range(UINT64_MAX-19,20));
    for(unsigned mask=0;mask<32;++mask) {
        assert(CanCopy(mask&1,mask&2,mask&4,mask&8,mask&16)==(mask==1));++gates;
    }
    for(unsigned mask=0;mask<64;++mask) {
        assert(Stable(1,1+(mask&1),2,2+(mask&2),3*(bool(!(mask&16))),3+(mask&4),
                      4*(bool(!(mask&32))),4+(mask&8))==(mask==0));++stamps;
    }
    std::printf("Astro indirect clean read: %u ranges, %u ownership combinations, %u version combinations\n",ranges,gates,stamps);
}
