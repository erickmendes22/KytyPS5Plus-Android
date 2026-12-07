#include "graphics/guest_gpu/command_processor/astroIndirectReadPolicy.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
using namespace Libs::Graphics::AstroIndirectReadPolicy;
int main() {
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
