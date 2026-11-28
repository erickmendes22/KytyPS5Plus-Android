#include "kernel/demonsRayAssetWitness.h"
#include <cassert>
#include <fstream>
#include <vector>
using namespace Libs::LibKernel::DemonsRayAssetWitness;
int main(int argc,char** argv){
    std::vector<uint8_t> data(4200,0x79);
    auto* a=data.data()+13;
    for(const auto& anchor:Anchors)std::memcpy(a+anchor.offset,anchor.bytes.data(),8);
    unsigned count=0;
    assert(Scan(data,[&](size_t p,unsigned m,const Row&){++count;assert(p==13&&m==3);return true;}));
    assert(count==1);
    a[Anchors[0].offset]^=1; count=0;
    assert(Scan(data,[&](size_t p,unsigned m,const Row&){++count;assert(p==13&&m==2);return true;}));
    assert(count==1);
    assert(Scan(std::span(data).first(2047),[](size_t,unsigned,const Row&){assert(false);return true;}));
    assert(!Scan(data,[](size_t,unsigned,const Row&){return false;}));
    if(argc==2){
        std::ifstream f(argv[1],std::ios::binary);Row want{};f.read(reinterpret_cast<char*>(want.data()),RowBytes);
        assert(f.gcount()==RowBytes&&Hash(want)==ReferenceHash);
        std::memcpy(a,want.data(),RowBytes);count=0;
        assert(Scan(data,[&](size_t p,unsigned m,const Row& got){++count;assert(p==13&&m==3&&got==want&&Hash(got)==ReferenceHash);return true;}));
        assert(count==1);
        a[1888]^=1;count=0;
        assert(Scan(data,[&](size_t p,unsigned m,const Row& got){++count;assert(p==13&&m==3&&got!=want&&Hash(got)!=ReferenceHash);return true;}));
        assert(count==1);
    }
}
