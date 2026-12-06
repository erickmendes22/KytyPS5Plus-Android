#pragma once
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace Libs::Graphics::MeasuredProducerWords {
struct Target {
    uint64_t base, shader;
    uint32_t words, index;
    constexpr uint64_t Address() const { return base+uint64_t{index}*4; }
};
inline constexpr std::array<Target,5> Targets{{
    {0x207b00000ull,0x873eb8affbd8bf12ull,1048576,31932},
    {0x207b00000ull,0x8d81d528da05dbb3ull,1048576,35312},
    {0x20fa6bb20ull,0x503037057cade3dfull,24,4},
    {0x20fa7f500ull,0xc81ea83ba9cf3225ull,24,4},
    {0x2092e0010ull,0x357f975113c02969ull,392,5},
}};
constexpr bool ShapeKnown(uint64_t base,uint32_t words) {
    for(const auto& t:Targets)if(t.base==base && t.words==words)return true;
    return false;
}
// Same conservative FP32 division/product envelope as ExactModuloCertificate,
// extended only to measured periods (all exactly representable in binary32).
// The correction mulhi is <= the seed of the first active lane. Bounding both
// seeds independently proves that the final mulhi quotient is zero. Neither
// of the two unsigned remainder corrections can then change this index.
constexpr bool DirectIndex(const Target& t,uint32_t total,uint32_t period) {
    if(total!=t.words || period!=total || t.index>=total ||
       (total!=24 && total!=392 && total!=1048576))return false;
    const auto shift=std::bit_width(period-1u);
    const uint64_t power=uint64_t{1}<<shift;
    const uint64_t upper=((uint64_t{1}<<32)-512)/period+(4096+power-1)/power+5;
    return uint64_t{t.index}*2*upper<(uint64_t{1}<<32);
}
struct Record {uint64_t writer=0, backing=0, mapping=0; uint32_t value=0;};
struct Table {
    std::array<Record,Targets.size()> entries{};
    size_t active=0;
    bool Active()const{return active!=0;}
    bool Arm(size_t i,uint32_t value,uint64_t writer,uint64_t backing,uint64_t mapping) {
        if(i>=entries.size() || !writer || !backing || !mapping)return false;
        auto& r=entries[i]; if(!r.writer)++active;
        r={writer,backing,mapping,value}; return true;
    }
    void Invalidate(uint64_t address,uint64_t bytes) {
        if(!Active())return;
        for(size_t i=0;i<entries.size();++i)if(entries[i].writer &&
           (!bytes || bytes>UINT64_MAX-address ||
            (address<Targets[i].Address()+4 && Targets[i].Address()<address+bytes))) {
            entries[i]={};--active;
        }
    }
    const Record* Find(uint64_t shader,uint64_t address,uint64_t bytes)const {
        if(!Active() || bytes!=4)return nullptr;
        for(size_t i=0;i<entries.size();++i)if(entries[i].writer &&
            Targets[i].shader==shader && Targets[i].Address()==address)return &entries[i];
        return nullptr;
    }
};
}
