#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
namespace Libs::Graphics::IndirectShRegReadPolicy {
// A complete packet snapshot is necessary: bulk SGPR decoding peeks ahead.
// A refused snapshot must leave the original pointer and packet intact.
inline constexpr size_t MaxPairs=512;
constexpr bool Eligible(uint64_t address,uint32_t pairs) {
    const uint64_t bytes=uint64_t{pairs}*8;
    return address && !(address&3u) && pairs && pairs<=MaxPairs &&
           address<=UINT64_MAX-bytes && bytes<=4096u-(address&4095u);
}
template<class Read>
bool Snapshot(const uint32_t*& source,uint32_t pairs,
              std::array<uint32_t,MaxPairs*2>& storage,Read&& read) {
    const uint64_t address=reinterpret_cast<uint64_t>(source);
    if(!Eligible(address,pairs) || !read(address,storage.data(),uint64_t{pairs}*8))return false;
    source=storage.data();
    return true;
}
}
