#include "graphics/host_gpu/renderer/MeasuredIndirectRead.h"
#include <array>
#include <cassert>
#include <cstdio>
using namespace Libs::Graphics;
int main(){
    uint64_t reads=0;
    constexpr std::array<uint64_t,7> hashes{0x503037057cade3dfull,0x873eb8affbd8bf12ull,0x8d81d528da05dbb3ull,0xc81ea83ba9cf3225ull,0x2c94b316cd9a2ecaull,0x6b9fe9e6f4494251ull,0x357f975113c02969ull};
    for(unsigned i=0;i<hashes.size();++i){
        auto op=i==4||i==5?0x15u:0x16u;bool ordinary=i<4;
        assert(MeasuredIndirectRead::TargetIndex(op,hashes[i],0x207b25f40,4,ordinary)==i);
        assert(!MeasuredIndirectRead::Target(op,hashes[i],0x207b25f40,4,!ordinary));
        assert(!MeasuredIndirectRead::Target(op,hashes[i],0x207b25f41,4,ordinary));
        assert(!MeasuredIndirectRead::Target(op,hashes[i],0x207b25f40,8,ordinary));
        for(uint64_t writer=0;writer<16;++writer)for(uint64_t known=0;known<16;++known)for(uint64_t current=1;current<16;++current)for(bool probe:{false,true})for(bool read:{false,true}){
            uint32_t out=0xdeadbeef;unsigned waits=0;
            const bool ok=MeasuredIndirectRead::ClosedWord(writer,known,current,out,[&]{return probe;},[&](uint64_t tick){assert(tick==writer);++waits;},[&](uint32_t& v){v=0x10203040;return read;});
            const bool expected=writer && writer<current && (writer<=known||probe) && read;
            assert(ok==expected);assert(out==(expected?0x10203040u:0xdeadbeefu));
            assert(waits==unsigned(writer&&writer<current&&writer>known&&probe));++reads;
        }
    }
    std::printf("exact read=%llu failures=0\n",(unsigned long long)reads);
}
