#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
#include <limits>
#include <span>

// Diagnostics only. No result from this namespace grants resource authority.
namespace Libs::Graphics::DemonsSamplerWitness {
inline constexpr uint64_t Table=0x20ed7fcb0ull;
inline constexpr uint64_t Address=Table+320;
inline constexpr uint64_t Reader=0xced3513fca739c65ull;
inline constexpr uint64_t Writer=0x22e0328668b00aa3ull;
inline constexpr uint32_t Words=180;
inline constexpr unsigned Budget=96;
inline constexpr size_t CapturedWords=Words+4+4;
using Raw=std::array<uint32_t,4>;
struct Ticket {
    uint64_t serial=0,tick=0;
    constexpr explicit operator bool() const {return serial&&tick;}
    constexpr bool operator==(const Ticket&) const = default;
};
constexpr bool Touches(uint64_t address,uint64_t bytes) {
    if (!bytes || bytes>UINT64_MAX-address) return true;
    return address<Address+16 && Address<address+bytes;
}
struct Tracker {
    Ticket active{}, pending{};
    uint64_t serial=0, reader_tick=0;
    unsigned attempts=0;
    const char* reason="unseen";
    bool snapshot=false, observed=false, publication=false;
    void Mutate(uint64_t address,uint64_t bytes,const char* why) {
        if(!Touches(address,bytes))return;
        active={};pending={};reason=why;snapshot=false;observed=false;publication=false;
    }
    Ticket Begin(uint64_t tick) {
        active={};pending={};snapshot=false;observed=false;publication=false;
        if(!tick || attempts>=Budget || serial==UINT64_MAX){reason="budget_or_tick";return {};}
        ++attempts;active={++serial,tick};reason="producer_begin";return active;
    }
    bool Same(Ticket ticket,uint64_t writer) const {
        return ticket && ticket==active && writer==ticket.tick;
    }
    bool SetSnapshot(Ticket ticket) {
        if(!Same(ticket,ticket.tick))return false;
        snapshot=true;return true;
    }
    bool Arm(Ticket ticket,const char* why) {
        if(!Same(ticket,ticket.tick))return false;
        reason=why;return true;
    }
    // One observation per producer version. A missing ticket is a missing
    // reference, not a fabricated zero and not an arithmetic divergence.
    Ticket Observe(uint64_t writer,uint64_t consumer,bool exact,bool refused) {
        if(!snapshot||observed||!exact||!Same(active,writer)||consumer<writer)return {};
        observed=true;reader_tick=consumer;
        pending=refused?active:Ticket{};publication=false;
        return active;
    }
    bool BeginPublication(uint64_t writer,uint64_t consumer,bool copied,bool exact) {
        if(!Same(pending,writer)||consumer<reader_tick||!copied||!exact){pending={};return false;}
        publication=true;return true;
    }
    Ticket Publish(uint64_t address,std::span<const uint8_t> bytes,Raw& output) {
        if(!publication||!Same(pending,pending.tick)||address>Address||
           Address-address>bytes.size()||16>bytes.size()-(Address-address))return {};
        const auto start=Address-address;
        for(unsigned i=0;i<4;++i){
            output[i]=0;
            for(unsigned b=0;b<4;++b)output[i]|=uint32_t(bytes[start+i*4+b])<<(8*b);
        }
        auto result=pending;pending={};publication=false;return result;
    }
};
// Independent reference for the measured 180/180 dispatch. Enumerate all
// bounded reciprocal seeds and the independent first-lane correction.
// Other periods deliberately remain incomplete; the production domain code
// is not used as its own reference.
constexpr uint32_t High(uint32_t a,uint32_t b){return uint32_t((uint64_t(a)*b)>>32);}
constexpr uint32_t Index(uint32_t lane,uint32_t seed,uint32_t correction){
    uint32_t v=lane-180u*High(seed+correction,lane);
    if(v>=180u)v-=180u;
    if(v>=180u)v-=180u;
    return v;
}
constexpr bool UniqueMeasuredIndices(){
    // 180: ceil(log2)=8. Reciprocal scale=2^32-512. Conservative +/-20
    // integer seed bound covers FDiv 2.5 ULP, multiplication and truncation.
    constexpr uint32_t floor=uint32_t(((uint64_t(1)<<32)-512)/180);
    for(uint32_t first=floor-20;first<=floor+21;++first){
        const auto correction=High(uint32_t(0u-180u)*first,first);
        for(uint32_t seed=floor-20;seed<=floor+21;++seed)
            for(uint32_t lane=80;lane<84;++lane)
                if(Index(lane,seed,correction)!=lane)return false;
    }
    return true;
}
static_assert(UniqueMeasuredIndices());
enum class Result {Incomplete,Match,Divergence};
inline Result Compare(std::span<const uint32_t> words,Ticket producer,Ticket consumer,
                      bool exact,const Raw& observed){
    if(!producer||producer!=consumer||!exact||words.size()!=CapturedWords||
       words[Words]!=Words||words[Words+1]!=Words)return Result::Incomplete;
    for(size_t i=0;i<4;++i)if(words[80+i]!=words[Words+4+i]||
                             observed[i]!=words[Words+4+i])return Result::Divergence;
    return Result::Match;
}
} // namespace Libs::Graphics::DemonsSamplerWitness
