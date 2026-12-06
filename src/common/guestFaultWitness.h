#pragma once
#include <array>
#include <atomic>
#include <cstdint>

namespace Common::GuestFaultWitness {
struct Evidence {
    uint64_t rip;
    uint64_t fs_base;
    std::array<uint64_t,16> gpr;
    std::array<uint8_t,16> code;
    uint32_t code_bytes;
};
using CaptureFn = bool (*)(void*, Evidence&);
struct Context {uint64_t address; void* signal; CaptureFn capture;};
inline thread_local const Context* current=nullptr;
class Scope {
    Context context;
    const Context* previous;
public:
    Scope(uint64_t address,void* signal,CaptureFn capture):
        context{address,signal,capture},previous(current){current=&context;}
    ~Scope(){current=previous;}
    Scope(const Scope&)=delete;
    Scope& operator=(const Scope&)=delete;
};
// Caller supplies the actual folded fault address, not a page or range.
// Do not invoke the callback on PM4 or after the fault handler has returned.
inline bool Capture(uint64_t address,Evidence& out){
    out={};
    if(!current || current->address!=address || !current->capture)return false;
    Evidence candidate{};
    if(!current->capture(current->signal,candidate) || !candidate.rip ||
       !candidate.code_bytes || candidate.code_bytes>candidate.code.size())return false;
    out=candidate;
    return true;
}
inline std::atomic<uint64_t> serial{};
inline uint64_t NextId(){return serial.fetch_add(1,std::memory_order_relaxed)+1;}
} // namespace Common::GuestFaultWitness
