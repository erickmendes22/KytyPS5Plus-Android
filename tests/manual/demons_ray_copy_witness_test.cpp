#include "kernel/demonsRayCopyWitness.h"
#include <cassert>
#include <cstring>
#include <fstream>
using namespace Libs::LibKernel::DemonsRayCopyWitness;
int main(int argc,char** argv){
    W::Row src{},dst{};
    if(argc==2){std::ifstream f(argv[1],std::ios::binary);f.read(reinterpret_cast<char*>(src.data()),W::RowBytes);assert(f.gcount()==W::RowBytes&&W::Hash(src)==W::ReferenceHash);}
    else {for(const auto& a:W::Anchors)std::memcpy(reinterpret_cast<uint8_t*>(src.data())+a.offset,a.bytes.data(),8);}
    constexpr uint64_t d=0x37ee73800ull,s=0x100000000ull;
    static_assert(CandidateAddress(d)&&CandidateWindow(d-0x3800)&&!CandidateWindow(d+0x10000));
    auto read=[&](uint64_t a,void* out,size_t n){if(n!=W::RowBytes)return false;if(a==s)std::memcpy(out,src.data(),n);else if(a==d)std::memcpy(out,dst.data(),n);else return false;return true;};
    History h;
    auto p=h.Before(d,s,W::RowBytes,0x9012345,false,read);assert(h.At(d).in_flight);dst=src;h.After(std::move(p),read);
    auto a=h.At(d);assert(a.entry&&a.entry->before==a.entry->after&&a.entry->stable&&a.entry->caller==0x9012345);
    p=h.Before(d,s,W::RowBytes,1,false,read);dst=src;dst[20]^=1;h.After(std::move(p),read);
    a=h.At(d);assert(a.entry&&a.entry->before!=a.entry->after&&a.entry->stable);
    p=h.Before(d+4,s,4,1,false,read);h.After(std::move(p),read);assert(!h.At(d).entry&&h.At(d).stats.partial==1);
    p=h.Before(d,s,W::RowBytes,1,false,read);auto p2=h.Before(d,s,W::RowBytes,2,false,read);dst=src;h.After(std::move(p2),read);h.After(std::move(p),read);assert(!h.At(d).entry);
    p=h.Before(d,s,W::RowBytes,1,false,read);p2=h.Before(d,s,W::RowBytes,2,false,read);h.After(std::move(p),read);h.After(std::move(p2),read);assert(!h.At(d).entry);
    p=h.Before(d,s,W::RowBytes,1,false,read);h.After(std::move(p),read);assert(h.At(d).entry);h.Invalidate(d+10,8);assert(!h.At(d).entry);
    auto fail=[](uint64_t,void*,size_t){return false;};p=h.Before(d,s,W::RowBytes,1,false,fail);h.After(std::move(p),fail);assert(h.At(d).stats.read_failed==1&&!h.At(d).entry);
    unsigned n=0;ForEach(d-10,s-10,2058,[&](Range r){++n;assert(r.full&&r.row==d&&r.source==s);});assert(n==1);
    n=0;ForEach(d+100,s,20,[&](Range r){++n;assert(!r.full&&r.row==d);});assert(n==1);
    n=0;ForEach(UINT64_MAX-3,s,8,[&](Range){++n;});assert(n==0);
}
