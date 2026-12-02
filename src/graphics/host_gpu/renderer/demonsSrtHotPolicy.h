#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unordered_set>
namespace Libs::Graphics::DemonsSrtHot {
inline constexpr std::array<uint64_t,5> Consumers {
    0xdbdf1d552109bd9dull,0xd9a54cb7b549b1b9ull,0x1114dd977f3d0adbull,
    0xaff9c7ef505c6253ull,0x3265b01ed00a5c01ull
};
// Full hash recovered from the measured shader, not a prefix match.
inline constexpr bool LateScalarConsumer(uint64_t h){return h==0x87f8e2aba008556dull;}
// A measured slow scalar is a performance hint, not proof of a resource value.
// Each eligible resource plan and each native owner are independently verified.
inline thread_local std::unordered_set<uint64_t> slow_scalar_consumers;
inline void ObserveSlowScalar(uint64_t shader,uint64_t bytes) {
    if(shader && bytes==4)slow_scalar_consumers.insert(shader);
}
inline bool ObservedSlowScalar(uint64_t shader) {
    return slow_scalar_consumers.contains(shader);
}
inline constexpr bool Consumer(uint64_t h){for(auto v:Consumers)if(v==h)return true;return LateScalarConsumer(h);}
inline constexpr bool ScalarConsumer(uint64_t h){return Consumer(h)&&h!=Consumers[0];}
inline bool Enabled(){static const bool enabled=[] {const char* v=std::getenv("KYTY_DS_PERF");return v&&std::strcmp(v,"1")==0;}();return enabled;}
struct Reader {
    uint64_t address=0,writer=0,begin=0,size=0,tick=0;
    unsigned reports=0;bool measured=false,ambiguous=false;
};
// Seed observed addresses only for diagnostic provenance, never correctness.
inline thread_local std::array<Reader,6> readers=[]{
    std::array<Reader,6> a{};
    a[0].address=0x20ec7ff44ull;a[1].address=0x20ed7fd70ull;
    a[2].address=a[3].address=0x2088800d0ull;a[4].address=0x20ed7fd50ull;
    return a;
}();
inline Reader* Lookup(uint64_t h){for(size_t i=0;i<Consumers.size();++i)if(Consumers[i]==h)return &readers[i];return LateScalarConsumer(h)?&readers.back():nullptr;}
inline uint64_t Hint(uint64_t h){const auto* r=Lookup(h);return r&&r->measured?r->address:0;}
inline void Claim(uint64_t shader,uint64_t address,uint64_t size,uint64_t tick){
    if(!shader||!size||size>UINT64_MAX-address)return;
    for(auto& r:readers){
        if(!r.address||r.address<address||r.address-address>=size)continue;
        r.ambiguous=r.tick==tick&&(r.ambiguous||(r.writer&&r.writer!=shader));
        r.writer=shader;r.begin=address;r.size=size;r.tick=tick;
    }
}
inline Reader* Observe(uint64_t shader,uint64_t address,uint64_t bytes){
    auto* r=Lookup(shader);if(!r||bytes!=4)return nullptr;
    if(r->address!=address){*r=Reader{};r->address=address;}
    r->measured=true;if(r->reports>=8192)return nullptr;const auto n=++r->reports;return n<=8||(n&(n-1u))==0?r:nullptr;
}
inline constexpr bool Producer(uint64_t shader){return shader==0x1cb7de463e98c8d1ull||shader==0x22e0328668b00aa3ull;}
inline bool WantCode(uint64_t shader){if(Consumer(shader)||Producer(shader))return true;for(const auto& r:readers)if(shader&&r.writer==shader)return true;return false;}
}
