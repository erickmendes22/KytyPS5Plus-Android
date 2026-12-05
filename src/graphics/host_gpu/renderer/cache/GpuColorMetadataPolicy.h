#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
#include <span>

namespace Libs::Graphics::GpuColorMetadataPolicy {
inline constexpr std::array<uint8_t,6> Codes{0,0x10,0x20,0x40,0x80,0xc0};
// CPU reference for gpu_metadata_scan.comp: the real GPU output is conditional
// on every word matching its first byte and the host decoder accepting that code.
inline uint32_t Scan(std::span<const uint32_t> words,uint32_t mask) {
    if(words.empty())return 6;
    const auto first=words.front();
    const auto code=first&255u;
    if(first!=code*0x01010101u)return 6;
    uint32_t selected=6;
    for(uint32_t i=0;i<Codes.size();++i)if(Codes[i]==code)selected=i;
    if(selected==6 || !(mask&(1u<<selected)))return 6;
    for(std::size_t lane=0;lane<64;++lane)
        for(std::size_t i=lane;i<words.size();i+=64)
            if(words[i]!=first)return 6;
    return selected;
}
}
