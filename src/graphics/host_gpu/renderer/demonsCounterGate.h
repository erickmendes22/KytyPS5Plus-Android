#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace Libs::Graphics::DemonsCounterGate {
inline constexpr uint64_t Shader = 0xdbdf1d552109bd9dull;
// #821 guest prefix: load pointer from [s0:s1]+8, fetch the buffer at
// pointer+32, then compare unsigned s2 < buffer[1]. A zero RHS sends
// every workgroup straight to S_ENDPGM, for every possible s2.
template<class BufferDescriptor, class Read>
bool EmptyDispatch(uint64_t hash, std::span<const uint32_t> code,
                   std::span<const uint32_t> sgprs, Read read) {
    constexpr std::array<uint32_t,12> prefix{
        0xbfa00003,0xf4040700,0xfa000008,0xbf8cc07f,0xf408010e,0xfa000020,
        0xbf8cc07f,0xf4201a82,0xfa000004,0xbf8cc07f,0xbf0a6a02,0xbf84020b};
    if (hash != Shader || sgprs.size() < 2 || code.size() != 536 ||
        code.back() != 0xbf810000 || !std::equal(prefix.begin(), prefix.end(), code.begin()))
        return false;
    const auto pointer = [](uint32_t low, uint32_t high) { return (uint64_t{high} << 32) | low; };
    const auto valid = [](uint64_t p) { return p && !(p & 3) && p < (uint64_t{1} << 48); };
    const auto root = pointer(sgprs[0], sgprs[1]);
    std::array<uint32_t,2> table{};
    if (!valid(root) || !read(root+8, table.data(), sizeof(table))) return false;
    const auto base = pointer(table[0],table[1]);
    BufferDescriptor buffer{};
    if (!valid(base) || !read(base+32, buffer.fields, sizeof(buffer.fields)) ||
        buffer.Type() || buffer.SwizzleEnabled() || buffer.GetSize() < 8 ||
        !valid(buffer.Base48())) return false;
    uint32_t counter;
    return read(buffer.Base48()+4, &counter, sizeof(counter)) && counter == 0;
}
// Exact resource graph from #817, including ordered SRT slots. Each block
// encodes conditional, successor count/list, source count/list, slot count/list.
inline constexpr std::array<uint8_t,240> CapturedGraph{
    0,1,1,0,0,
    1,2,2,23,1,0,6,0,1,2,3,4,5,
    1,2,3,20,2,1,2,18,6,7,8,9,52,53,54,55,10,11,12,13,14,15,16,17,18,19,
    1,2,4,9,1,3,40,20,21,22,23,24,25,26,27,56,57,58,59,60,61,62,63,64,65,66,67,68,69,70,71,72,73,74,75,76,77,78,79,80,81,82,83,84,85,86,87,
    1,2,5,8,1,4,8,28,29,30,31,32,33,34,35,
    1,2,6,7,1,4,3,88,89,90,
    0,1,7,0,0,
    0,1,8,0,10,91,92,93,94,95,96,97,98,99,100,
    0,1,9,0,0,
    1,2,10,19,0,0,
    1,2,11,12,0,0,
    0,1,12,1,5,4,36,37,38,39,
    1,2,13,18,0,0,
    1,2,14,15,0,0,
    0,1,15,0,0,
    1,2,16,17,0,0,
    0,1,17,0,0,
    0,1,18,1,6,4,40,41,42,43,
    0,1,19,0,0,
    0,1,20,0,0,
    1,2,21,22,0,0,
    0,1,22,1,7,8,44,45,46,47,48,49,50,51,
    0,1,23,0,0,
    0,0,0,0,
};
template<class Blocks>
bool MatchesPlan(const Blocks& blocks,size_t sources,size_t slots) {
    if(blocks.size()!=24 || sources!=8 || slots!=101) return false;
    size_t i=0;
    const auto one=[&](size_t n){return i<CapturedGraph.size() && CapturedGraph[i++]==n;};
    const auto list=[&](const auto& v){if(!one(v.size()))return false;for(auto n:v)if(!one(n))return false;return true;};
    for(const auto& b:blocks)if(!one(!b.condition.IsEmpty()) || !list(b.successors) || !list(b.sources) || !list(b.srt_reads))return false;
    return i==CapturedGraph.size();
}
struct Range {
    uint64_t address=0,bytes=0;
    bool Valid()const{return address!=0 && bytes!=0 && bytes<=UINT64_MAX-address;}
    bool Contains(uint64_t a,uint64_t n)const{return Valid() && n && a>=address && a-address<bytes && n<=bytes-(a-address);}
};
inline bool Overlaps(Range a,Range b){return !a.Valid()||!b.Valid()||(a.address<b.address+b.bytes&&b.address<a.address+a.bytes);}
// The CPU can refuse the gate read, never invent its value. All other reads
// must succeed; the live GPU binding and resource-preservation proof are
// required before the candidate may replace the ordinary snapshot.
struct Trial {
    uint64_t address=0;
    bool deferred=false,refused=false;
    bool Defer(bool branch,uint64_t a,size_t bytes,bool current_owner) {
        if(branch && address && a==address && bytes==4 && current_owner){deferred=true;return true;}
        return false;
    }
    bool Finish(bool walked,bool same_descriptors,bool same_specialization,bool owner,bool preserve)const {
        return deferred && !refused && walked && same_descriptors && same_specialization && owner && preserve;
    }
};
}
