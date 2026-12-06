#pragma once
#include "common/post1010Patches.h"
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace Libs::Graphics::MeasuredProducerWords {
struct Target {
    uint64_t base=0, shader=0;
    uint32_t words=0, index=0;
    constexpr uint64_t Address() const { return base+uint64_t{index}*4; }
};
inline constexpr uint64_t Producer = 0x22e0328668b00aa3ull;
// Only the three readers with actual accepted small-word certificates in
// #1012. The 4 MiB attempts did not establish useful admissions; do not
// repeat expensive producer probes on those shapes. Two live slots per
// consumer preserve the alternating measured addresses.
inline constexpr std::array<uint64_t,6> Consumers{{
    0x503037057cade3dfull,0x503037057cade3dfull,
    0xc81ea83ba9cf3225ull,0xc81ea83ba9cf3225ull,
    0x357f975113c02969ull,0x357f975113c02969ull
}};
inline constexpr std::array<uint32_t,6> Shapes{{24,24,24,24,392,392}};
constexpr bool CandidateSize(uint64_t bytes) {
    return bytes==24u*4 || bytes==392u*4;
}
constexpr bool DirectIndex(const Target& t,uint32_t total,uint32_t period) {
    if(total!=t.words || period!=total || t.index>=total || !CandidateSize(uint64_t{total}*4))return false;
    const auto shift=std::bit_width(period-1u);
    const uint64_t power=uint64_t{1}<<shift;
    const uint64_t upper=((uint64_t{1}<<32)-512)/period+(4096+power-1)/power+5;
    return uint64_t{t.index}*2*upper<(uint64_t{1}<<32);
}
// Observation is only a performance hint. Each subsequent dispatch still
// validates the full ISA, descriptors, bound inputs, output owner and writer.
struct Hints {
    std::array<Target,Consumers.size()> targets{};
    std::array<uint8_t,3> next{};
    bool Observe(uint64_t reader,uint64_t address,uint64_t producer,uint64_t base,uint64_t bytes) {
        if(producer!=Producer || !base || (base&3u) || (address&3u) ||
           !CandidateSize(bytes) || base>UINT64_MAX-bytes || address<base || address-base>bytes-4)return false;
        for(size_t i=0;i<Consumers.size();i+=2) {
            if(reader!=Consumers[i] || bytes!=uint64_t{Shapes[i]}*4)continue;
            Target t{base,reader,Shapes[i],uint32_t((address-base)/4)};
            if(!DirectIndex(t,t.words,t.words))return false;
            for(size_t j=i;j<i+2;++j)if(targets[j].base==t.base && targets[j].index==t.index &&
                                       targets[j].words==t.words)return true;
            for(size_t j=i;j<i+2;++j)if(!targets[j].base){targets[j]=t;return true;}
            targets[i+(next[i/2]++&1u)]=t;
            return true;
        }
        return false;
    }
    bool ShapeKnown(uint64_t base,uint32_t words) const {
        if(!base || !CandidateSize(uint64_t{words}*4))return false;
        for(const auto& t:targets)if(t.base==base && t.words==words)return true;
        return false;
    }
};
inline thread_local Hints live;
inline auto& Targets() { return live.targets; }
inline bool ShapeKnown(uint64_t base,uint32_t words) { return Common::Post1010::Ds16() && live.ShapeKnown(base,words); }
struct Record {uint64_t writer=0, backing=0, mapping=0,address=0; uint32_t value=0;};
struct Table {
    std::array<Record,Consumers.size()> entries{};
    size_t active=0;
    bool Active()const{return active!=0;}
    bool Arm(size_t i,const Target& t,uint32_t value,uint64_t writer,uint64_t backing,uint64_t mapping) {
        if(i>=entries.size() || t.shader!=Consumers[i] || t.words!=Shapes[i] ||
           !t.base || (t.base&3u) || t.base>UINT64_MAX-uint64_t{t.words}*4 ||
           !DirectIndex(t,t.words,t.words) || !writer || !backing || !mapping)return false;
        auto& r=entries[i]; if(!r.writer)++active;
        r={writer,backing,mapping,t.Address(),value}; return true;
    }
    void Invalidate(uint64_t address,uint64_t bytes) {
        if(!Active())return;
        for(auto& r:entries)if(r.writer &&
           (!bytes || bytes>UINT64_MAX-address ||
            (address<r.address+4 && r.address<address+bytes))) {
            r={};--active;
        }
    }
    const Record* Find(uint64_t shader,uint64_t address,uint64_t bytes)const {
        if(!Active() || bytes!=4)return nullptr;
        for(size_t i=0;i<entries.size();++i)if(entries[i].writer &&
            Consumers[i]==shader && entries[i].address==address)return &entries[i];
        return nullptr;
    }
};
}
