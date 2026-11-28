#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <algorithm>

namespace Libs::LibKernel::DemonsRayAssetWitness {
constexpr size_t RowBytes=2048, RowWords=512;
using Row=std::array<uint32_t,RowWords>;
struct Anchor { size_t offset; std::array<uint8_t,8> bytes; };
// Two disjoint fingerprints from the fixed V4 witness. Either anchor is
// sufficient to retain a candidate; the full 512 words decide equality.
constexpr std::array<Anchor,2> Anchors{{
    {1028,{0xf3,0x8b,0xa4,0x5f,0x22,0x22,0x22,0x00}},
    {4,{0x80,0xf5,0xa3,0x50,0x00,0x00,0x00,0x00}}
}};
constexpr uint64_t ReferenceHash=0xa7b7333162e801bdull;
inline uint64_t Hash(std::span<const uint32_t> words){
    uint64_t h=14695981039346656037ull;
    for(auto w:words)h=(h^w)*1099511628211ull;
    return h;
}
inline unsigned AnchorMask(const uint8_t* row){
    unsigned mask=0;
    for(size_t i=0;i<Anchors.size();++i)
        if(std::memcmp(row+Anchors[i].offset,Anchors[i].bytes.data(),8)==0)mask|=1u<<i;
    return mask;
}
// Does not assume file or buffer alignment; incomplete rows are not returned.
// A hit is a content candidate, not by itself proof of address lineage.
template<class F> bool Scan(std::span<const uint8_t> bytes,F&& emit){
    if(bytes.size()<RowBytes)return true;
    const size_t last=bytes.size()-RowBytes;
    for(size_t i=0;i<Anchors.size();++i){
        const auto& a=Anchors[i];
        size_t start=0;
        while(start<=last){
            const auto* p=static_cast<const uint8_t*>(std::memchr(bytes.data()+a.offset+start,a.bytes[0],last-start+1));
            if(!p)break;
            const size_t pos=static_cast<size_t>(p-bytes.data())-a.offset;
            start=pos+1;
            if(std::memcmp(p,a.bytes.data(),8)!=0)continue;
            const auto mask=AnchorMask(bytes.data()+pos);
            if(i && (mask&1u))continue;
            Row row{};
            std::memcpy(row.data(),bytes.data()+pos,RowBytes);
            if(!emit(pos,mask,row))return false;
        }
    }
    return true;
}
} // namespace Libs::LibKernel::DemonsRayAssetWitness
