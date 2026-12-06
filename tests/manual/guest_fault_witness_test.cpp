#include "common/guestFaultWitness.h"
#include <cassert>
#include <cstdio>
#include <thread>
using namespace Common::GuestFaultWitness;
struct Input {unsigned calls; bool ok; uint64_t rip; uint32_t bytes;};
bool Read(void* arg,Evidence& e){auto& v=*static_cast<Input*>(arg);++v.calls;e.rip=v.rip;e.code_bytes=v.bytes;e.gpr[7]=0x1234;e.code[0]=0x89;return v.ok;}
int main(){
    Evidence e{};unsigned cases=0;
    assert(!Capture(0x1000,e));
    for(bool success:{false,true})for(uint64_t rip:{0ull,0x900000000ull})
    for(unsigned bytes=0;bytes<19;++bytes){
        Input a{0,success,rip,bytes};
        {Scope outer(0x1000,&a,Read);
         assert(!Capture(0x1001,e)&&a.calls==0);
         const bool ok=success&&rip&&bytes>0&&bytes<=16;
         assert(Capture(0x1000,e)==ok);assert(a.calls==1);
         assert(e.rip==(ok?rip:0));assert(e.gpr[7]==(ok?0x1234u:0));
         {Scope inner(0x2000,nullptr,nullptr);assert(!Capture(0x1000,e));}
         assert(Capture(0x1000,e)==ok);assert(a.calls==2);
         std::thread t([&]{Evidence other{};assert(!Capture(0x1000,other));});t.join();}
        assert(!Capture(0x1000,e));++cases;
    }
    auto first=NextId();assert(NextId()==first+1);
    std::printf("fault witness: %u combinations, zero failures\n",cases);
}
