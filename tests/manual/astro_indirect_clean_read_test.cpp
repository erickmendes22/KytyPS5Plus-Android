#include "graphics/guest_gpu/command_processor/astroIndirectReadPolicy.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>
#include "graphics/host_gpu/renderer/pipeline/astroSrtAuthorityPolicy.h"
using namespace Libs::Graphics::AstroIndirectReadPolicy;
namespace SrtAuthorityTest {
using namespace Libs::Graphics::AstroSrtAuthority;
struct Fixture {
    State state{};
    uint32_t cpu=0x3f000000, gpu=0x3f800000, queued=0x3f400000, value=0;
    bool can_wait=true, can_publish=true, can_read=true, remain_pending=false, remain_dirty=false;
    std::vector<int> calls;
    Result run() {
        return Resolve([&]{return state;}, [&]{
            calls.push_back(1); if(!can_wait)return false;
            cpu=queued; state.pending=remain_pending; return true;
        }, [&]{
            calls.push_back(2); if(!can_publish)return false;
            cpu=gpu; state.dirty=remain_dirty; return true;
        }, [&]{calls.push_back(3); if(!can_read)return false;value=cpu;return true;});
    }
};
void Run(){
    unsigned n=0;
    for(unsigned bits=0;bits<256;++bits){
        Fixture f;
        f.state={bool(bits&1),bool(bits&2),bool(bits&4)};
        f.can_wait=!(bits&8); f.can_publish=!(bits&16); f.can_read=!(bits&32);
        f.remain_pending=bool(bits&64); f.remain_dirty=bool(bits&128);
        const bool d=f.state.dirty,p=f.state.pending,i=f.state.image_owner;
        const bool success=!i&&(!p||(f.can_wait&&!f.remain_pending))&&(!d||(f.can_publish&&!f.remain_dirty))&&f.can_read;
        const Result result=f.run();
        assert((result!=Result::Incomplete)==success);
        if(success){
            assert(f.value==(d?f.gpu:p?f.queued:0x3f000000));
            assert(result==(d||p?Result::Reconciled:Result::Clean));
            assert(f.calls.back()==3);
        }
        if(i)assert(f.calls.empty());
        if(!d)for(auto c:f.calls)assert(c!=2);
        if(!p)for(auto c:f.calls)assert(c!=1);
        if(p&&d&&success)assert((f.calls==std::vector<int>{1,2,3}));
        ++n;
    }
    Fixture dirty;dirty.state={true,false,false};
    const auto old=dirty.cpu;assert(dirty.run()==Result::Reconciled&&dirty.value==dirty.gpu&&old!=dirty.value);
    Fixture pending;pending.state={false,true,false};
    const auto raw=pending.cpu;assert(pending.run()==Result::Reconciled&&pending.value==pending.queued&&raw!=pending.value);
    std::printf("Astro SRT authority: %u state combinations; dirty/pending stale reads; clean and ambiguous control paths\n",n);
}
}
int main() {
    SrtAuthorityTest::Run();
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
