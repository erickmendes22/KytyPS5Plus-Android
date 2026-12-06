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
    unsigned admitted=0,open=0,closed=0,done=0,negative=0;
    for(auto row:rows){
        const bool expect=row.writer>row.known;
        const auto a=Address+row.offset;
        const bool actual=Admit(Address,1,1,a,80,row.writer,row.known,row.current,true);
        assert(actual==expect);
        admitted+=actual;open+=actual&&row.writer==row.current;closed+=actual&&row.writer<row.current;done+=!actual;
        assert(!Admit(Address+1,1,1,a,80,row.writer,row.known,row.current,true));++negative;
        assert(!Admit(Address,2,1,a,80,row.writer,row.known,row.current,true));++negative;
        assert(!Admit(Address,1,2,a,80,row.writer,row.known,row.current,true));++negative;
        assert(!Admit(Address,1,1,a,80,row.writer,row.known,row.current,false));++negative;
        assert(!Admit(Address,1,1,a+1,80,row.writer,row.known,row.current,true));++negative;
        assert(!Admit(Address,1,1,a,79,row.writer,row.known,row.current,true));++negative;
        assert(!Admit(Address,1,1,a,80,row.current+1,row.known,row.current,true));++negative;
        assert(!Admit(Address,1,1,a,80,row.writer,row.writer,row.current,true));++negative;
    }
    assert(admitted==23 && open==14 && closed==9 && done==5);
    std::printf("DS #988 reset fault replay: %u/28 pending, %u open, %u closed, %u already complete, %u refusal controls; preservation unchanged\n",
        admitted,open,closed,done,negative);
}
