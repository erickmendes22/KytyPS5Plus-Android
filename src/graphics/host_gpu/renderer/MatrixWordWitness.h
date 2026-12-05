#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace Libs::Graphics::MatrixWordWitness {
inline constexpr uint64_t Table=0x208880010ull;
inline constexpr uint64_t Reader=0xb358b44018ddbcafull;
inline constexpr uint32_t Words=796, Index=760;
inline constexpr uint64_t Address=Table+Index*4ull;
inline constexpr unsigned Budget=96;
// Independent enumeration of the full 796/796 seed envelope. This is
// evidence only: out-of-range GPU results are not assumed to be zero.
constexpr unsigned CandidateKinds() {
    constexpr uint32_t floor=uint32_t(((uint64_t{1}<<32)-512)/Words);
    unsigned kinds=0;
    for(uint32_t first=floor-8;first<=floor+9;++first){
        const auto correction=uint32_t((uint64_t(uint32_t(0u-Words*first))*first)>>32);
        for(uint32_t seed=floor-8;seed<=floor+9;++seed){
            const auto quotient=uint32_t((uint64_t(uint32_t(seed+correction))*Index)>>32);
            auto v=uint32_t(Index-Words*quotient);
            if(v>=Words)v-=Words;
            if(v>=Words)v-=Words;
            const auto word=uint32_t(v*4u)/4u;
            kinds|=word==Index?1u:word>=Words?2u:4u;
        }
    }
    return kinds;
}
static_assert(CandidateKinds()==3);
struct Sample {
    uint64_t writer=0,backing=0,virt=0,epoch=0;
    uint32_t source=0;
    explicit operator bool()const{return writer&&backing&&virt;}
    bool Matches(uint64_t w,uint64_t b,uint64_t v,uint64_t e,uint32_t s)const{
        return bool(*this)&&writer==w&&backing==b&&virt==v&&epoch==e&&source==s;
    }
};
inline bool PublishedWord(uint64_t begin,std::span<const uint8_t> bytes,uint32_t& value){
    if(begin>Address||bytes.size()<4||Address-begin>bytes.size()-4)return false;
    std::memcpy(&value,bytes.data()+Address-begin,4);return true;
}
inline const char* Classify(uint32_t source,uint32_t observed){
    if(source==observed)return source?"source":"source_or_zero";
    return observed==0?"distinct_zero":"other";
}
}
