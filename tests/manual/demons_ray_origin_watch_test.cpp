#include "kernel/demonsRayOriginWatch.h"
#include <cassert>
#include <cstring>
#include <fstream>
#include <sys/mman.h>
#include <unistd.h>
#include <sys/wait.h>
using namespace Libs::LibKernel::DemonsRayOriginWatch;
int main(int argc,char** argv){
    constexpr uint64_t row=0x3a8473800ull,page=0x3a8473000ull,base=0x3a8000000ull;
    static_assert(CandidateRow(row)&&CandidatePage(page)&&!CandidatePage(page-1)&&!CandidatePage(page+Page));
    W::Row want{};
    if(argc==2){std::ifstream f(argv[1],std::ios::binary);f.read(reinterpret_cast<char*>(want.data()),W::RowBytes);assert(f.gcount()==W::RowBytes&&W::Hash(want)==W::ReferenceHash);}
    else {for(const auto& a:W::Anchors)std::memcpy(reinterpret_cast<uint8_t*>(want.data())+a.offset,a.bytes.data(),8);}
    Mapping m;m.physical=0x12373800;m.base=base;m.size=0x1800000;m.writable=true;m.protection=3;
    auto* real=static_cast<uint8_t*>(mmap(nullptr,Page,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0));
    assert(real!=MAP_FAILED);
    unsigned arm=0,disarm=0;
    auto describe=[&](uint64_t a,Mapping& out){if(a!=row)return false;out=m;return true;};
    auto read=[&](uint64_t a,void* out,size_t n){if(a!=row||n!=W::RowBytes)return false;std::memcpy(out,real+0x800,n);return true;};
    auto on=[&](uint64_t a,uint64_t n){assert(a==page&&n==Page);assert(mprotect(real,Page,PROT_READ)==0);++arm;};
    auto off=[&](uint64_t a,uint64_t n){assert(a==page&&n==Page);assert(mprotect(real,Page,PROT_READ|PROT_WRITE)==0);++disarm;};
    History h;
    h.Map(base,0x1800000,describe,on);
    auto s=h.At(row);assert(s.record&&s.record->armed&&arm==1&&s.stats.armed==1);
    const auto pid=fork();assert(pid>=0);
    if(pid==0){*static_cast<volatile uint8_t*>(real+0x800)=1;_exit(0);}
    int status=0;assert(waitpid(pid,&status,0)==pid&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGSEGV);
    h.Map(base,0x1800000,describe,on);assert(arm==1);
    FaultContext f;f.guest_instruction=true;f.rip=0x910012345;f.source=0x201000000;f.source_bytes=W::RowBytes;f.source_words=want;
    assert(!h.Fault(page-1,&f,read,off));
    assert(h.Fault(row,&f,read,off)&&disarm==1);
    std::memcpy(real+0x800,want.data(),W::RowBytes);
    Mapping current=m;current.words=want;
    s=h.At(row);assert(s.record&&s.record->reason==Reason::WriteFault&&s.record->fault.rip==f.rip&&s.record->pre_ok&&!s.record->armed);
    auto c=Compare(s,&current,want);assert(c.same_mapping&&!c.initial_equal&&!c.pre_equal&&c.current_equal&&c.source_equal&&c.source_differences==0);
    auto changed=want;changed[20]^=1;c=Compare(s,&current,changed);assert(c.same_mapping&&!c.source_equal&&c.source_differences==1&&!c.current_equal);
    current.physical+=4096;assert(!Compare(s,&current,want).same_mapping);
    h.Cancel(page,Page,Reason::Unmap,read,off);assert(!h.At(row).record->mapped&&disarm==1);
    h.Map(base,0x1800000,describe,on);assert(arm==2&&h.At(row).record->generation>s.record->generation);
    h.Cancel(row+4,1,Reason::KernelWrite,read,off);assert(disarm==2&&h.At(row).record->reason==Reason::KernelWrite);
    h.Cancel(page,Page,Reason::Unmap,read,off);h.Map(base,0x1800000,describe,on);
    h.Cancel(page,Page,Reason::ProtectionChange,read,off);assert(arm==3&&disarm==3);
    h.Cancel(page,Page,Reason::Unmap,read,off);m.writable=false;h.Map(base,0x1800000,describe,on);assert(arm==3&&!h.At(row).record->armed);
    h.Cancel(page,Page,Reason::Unmap,read,off);m.writable=true;
    if(argc==2){m.words=want;h.Map(base,0x1800000,describe,on);assert(arm==3&&h.At(row).record->reason==Reason::InitialReference);}
    assert(munmap(real,Page)==0);
    unsigned n=0;ForPages(row,1,[&](uint64_t p,bool full){++n;assert(p==page&&!full);});assert(n==1);
    n=0;ForPages(UINT64_MAX-3,8,[&](uint64_t,bool){++n;});assert(n==0);
}
