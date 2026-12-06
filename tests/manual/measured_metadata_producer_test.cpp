#include "graphics/host_gpu/renderer/measuredMetadataProducer.h"
#include <cassert>
#include <cstdio>
using namespace Libs::Graphics;
int main(){
    uint64_t dimensions=0;
    for(uint32_t local:{1u,2u,16u,32u,64u,128u})
    for(uint32_t threads=1;threads<=4096;++threads){
        const uint32_t groups=threads/local+(threads%local!=0);
        const auto guest=MeasuredMetadataProducer::GuestDimensions(true,{groups,1,1},{threads,1,1},{local,1,1});
        assert((guest[0]==threads)==(threads%local==0));
        assert(MeasuredMetadataProducer::GuestDimensions(false,{groups,1,1},{threads,1,1},{local,1,1})[0]==groups);
        assert(MeasuredMetadataProducer::GuestDimensions(true,{groups+1,1,1},{threads,1,1},{local,1,1})[0]==0);
        ++dimensions;
    }
    std::printf("dimensions=%llu failures=0\n",(unsigned long long)dimensions);
}
