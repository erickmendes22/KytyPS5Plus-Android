#include "common/platform/posixProtectedFileRead.h"
#include <cassert>
#include <csignal>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace {
unsigned char* watched = nullptr;
size_t page_size = 0;
volatile sig_atomic_t faults = 0;
void Fault(int, siginfo_t* info, void*) {
    const auto p = reinterpret_cast<uintptr_t>(info->si_addr);
    const auto b = reinterpret_cast<uintptr_t>(watched);
    if (!watched || p < b || p - b >= page_size || mprotect(watched, page_size, PROT_READ | PROT_WRITE)) _exit(91);
    faults = 1;
}
}
int main() {
    page_size = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    assert(page_size >= 4096);
    const size_t length = page_size * 3;
    auto* file = std::tmpfile();
    assert(file && !std::setvbuf(file, nullptr, _IONBF, 0));
    std::vector<uint8_t> source(length);
    for(size_t i=0;i<length;++i) source[i]=static_cast<uint8_t>(i*17u+i/251u);
    assert(std::fwrite(source.data(),1,length,file)==length);
    auto* dest=static_cast<unsigned char*>(mmap(nullptr,length,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0));
    assert(dest!=MAP_FAILED);
    struct sigaction act{},old{};act.sa_sigaction=Fault;act.sa_flags=SA_SIGINFO;sigemptyset(&act.sa_mask);
    assert(!sigaction(SIGSEGV,&act,&old));
    for(size_t i=0;i<3;++i) {
        assert(!std::fseek(file,0,SEEK_SET));
        std::memset(dest,0,length);watched=dest+i*page_size;faults=0;
        assert(!mprotect(watched,page_size,PROT_READ));
        bool bounced=false;
        assert(Common::ProtectedFileRead::Read(file,dest,length,bounced)==length);
        assert(bounced && faults && !std::memcmp(dest,source.data(),length));
        assert(std::ftell(file)==static_cast<long>(length));
    }
    watched=nullptr;
    assert(!std::fseek(file,0,SEEK_SET));bool bounced=true;
    assert(Common::ProtectedFileRead::Read(file,dest,length,bounced)==length && !bounced);
    assert(!std::fseek(file,static_cast<long>(length-7),SEEK_SET));
    assert(Common::ProtectedFileRead::Read(file,dest,64,bounced)==7 && !bounced);
    assert(!std::memcmp(dest,source.data()+length-7,7));
    assert(Common::ProtectedFileRead::Read(file,dest,0,bounced)==0 && !bounced);
    assert(!sigaction(SIGSEGV,&old,nullptr));assert(!munmap(dest,length));std::fclose(file);
    std::puts("protected file read: first/middle/last page, bytes, cursor, clean read, EOF passed");
}
