#include "graphics/host_gpu/renderer/DsResetFaultHandoff.h"
#include <cassert>
#include <cstdio>
using namespace Libs::Graphics;
struct Row { unsigned seq,offset,current,known,writer; };
static constexpr Row rows[]={
{2,0xa0,71,70,71},{4,0x50,126,104,105},{6,0xf0,140,136,140},{8,0xa0,176,171,176},
{10,0x50,234,212,213},{18,0x50,337,315,316},{22,0xf0,350,347,350},{45,0x50,728,708,709},
{52,0x50,832,831,810},{56,0xa0,882,878,882},{60,0x50,939,938,923},{63,0xf0,958,957,958},
{66,0xa0,996,995,996},{69,0x50,1054,1053,1035},{74,0xa0,1108,1105,1108},{76,0x50,1169,1168,1147},
{80,0xf0,1183,1179,1183},{84,0x50,1279,1257,1258},{88,0xf0,1293,1289,1293},{91,0xa0,1330,1325,1330},
{93,0x50,1388,1366,1367},{100,0x50,1499,1498,1477},{109,0xa0,1657,1652,1657},
{111,0x50,1716,1694,1695},{113,0xf0,1730,1725,1730},{115,0xa0,1767,1762,1767},
{118,0x50,1826,1804,1805},{124,0x50,1935,1913,1914}
};
int main(){
    using namespace DsResetFaultHandoff;
    constexpr uint64_t Address=0x23b2e9000ull;
    Common::GuestFaultWitness::Evidence guest{};
    guest.rip=ResetRip;guest.gpr[0]=Address;guest.code_bytes=7;
    for(std::size_t i=0;i<ResetStore.size();++i)guest.code[i]=ResetStore[i];
    unsigned admitted=0,open=0,closed=0,done=0,negative=0;
    for(auto row:rows){
        const bool expect=row.writer>row.known;
        const auto a=Address+row.offset;
        const bool actual=Admit(Address,1,guest,1,a,80,row.writer,row.known,row.current,true);
        assert(actual==expect);
        admitted+=actual;open+=actual&&row.writer==row.current;closed+=actual&&row.writer<row.current;done+=!actual;
        assert(!Admit(Address+1,1,guest,1,a,80,row.writer,row.known,row.current,true));++negative;
        assert(!Admit(Address,2,guest,1,a,80,row.writer,row.known,row.current,true));++negative;
        assert(!Admit(Address,1,guest,2,a,80,row.writer,row.known,row.current,true));++negative;
        assert(!Admit(Address,1,guest,1,a,80,row.writer,row.known,row.current,false));++negative;
        assert(!Admit(Address,1,guest,1,a+1,80,row.writer,row.known,row.current,true));++negative;
        assert(!Admit(Address,1,guest,1,a,79,row.writer,row.known,row.current,true));++negative;
        assert(!Admit(Address,1,guest,1,a,80,row.current+1,row.known,row.current,true));++negative;
        assert(!Admit(Address,1,guest,1,a,80,row.writer,row.writer,row.current,true));++negative;
    }
    assert(admitted==23 && open==14 && closed==9 && done==5);
    std::printf("DS #988 reset fault replay: %u/28 pending, %u open, %u closed, %u already complete, %u refusal controls; preservation unchanged\n",
        admitted,open,closed,done,negative);
    // Actual reset witnesses, capture 20261206-010534 (same guest instruction,
    // different allocation). Producer exactness is a live admission condition.
    constexpr uint64_t relocated_address=0x229670800ull;
    constexpr Row observed[]={
        {2,0x50,122,100,101},{5,0xf0,135,132,135},{9,0x50,228,206,207},
        {11,0xf0,241,237,241},{17,0x50,333,311,312},{35,0xf0,622,618,622},
        {44,0xa0,747,743,747},{47,0x50,805,783,784},{55,0x50,911,910,889},
        {59,0xf0,924,922,924},{62,0xa0,960,958,960},{65,0x50,1018,996,997},
        {73,0x50,1123,1101,1102},{81,0x50,1230,1208,1209},
        {88,0x50,1337,1315,1316},{101,0x50,1538,1516,1517}
    };
    auto relocated_guest=guest;
    relocated_guest.gpr[0]=relocated_address;
    relocated_guest.code_bytes=16;
    relocated_guest.code={0x48,0xc7,0,0,0,0,0,0x48,0x8b,0x82,0x18,0x57,0x01,0,0x48,0xc7};
    unsigned eligible=0,relocations=0,refusals=0;
    for(const auto& row:observed) {
        const uint64_t begin=relocated_address+row.offset;
        const auto run=[&](const auto& g,uint64_t fault,uint64_t b,bool exact=true){
            return Admit(fault,1,g,1,b,80,row.writer,row.known,row.current,exact);
        };
        const bool expect=row.writer>row.known;
        assert(run(relocated_guest,relocated_address,begin)==expect);
        if(!expect)continue;
        ++eligible;
        auto wrong=relocated_guest;
        wrong.rip++;assert(!run(wrong,relocated_address,begin));++refusals;
        wrong=relocated_guest;wrong.gpr[0]+=8;assert(!run(wrong,relocated_address,begin));++refusals;
        wrong=relocated_guest;wrong.code[2]^=1;assert(!run(wrong,relocated_address,begin));++refusals;
        wrong=relocated_guest;wrong.code_bytes=6;assert(!run(wrong,relocated_address,begin));++refusals;
        assert(!run(relocated_guest,relocated_address,begin,false));++refusals;
        assert(!run(relocated_guest,relocated_address,begin+1));++refusals;
        for(uint64_t off=0;off<=0xec0;off+=8) {
            const uint64_t fault=0x300000000ull+off;
            auto moved=relocated_guest;moved.gpr[0]=fault;
            assert(run(moved,fault,fault+row.offset));++relocations;
        }
    }
    assert(eligible==15 && relocations==7095 && refusals==90);
    std::printf("DS relocated reset replay: %u/16 conditional pending, %u relocation checks, %u refusals\n",eligible,relocations,refusals);
}
