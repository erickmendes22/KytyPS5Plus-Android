#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
#include <span>

namespace Libs::Graphics::GpuColorMetadataPolicy {
// A previously-created back thread is not an active recorder. The inline
// front owns renderer state after drain, even with the automatic pipeline on.
inline constexpr bool SerialOwner(bool gpu_thread,bool on_back,bool back_created,bool back_idle) {
    return gpu_thread && !on_back && (!back_created || back_idle);
}
// Existing authoritative selected image can retain ownership on a conditional
// no-op. A dirty selected image needs a full refresh and only same-layout
// non-writers. Never replace a live different-layout or newer GPU owner.
constexpr bool AliasAllows(bool selected_current,bool selected_dirty,uint64_t selected_order,
                           bool alias_gpu,bool alias_dirty,bool alias_partial,
                           bool same_layout,uint64_t alias_order) {
    if(alias_partial)return false;
    if(alias_gpu) {
        return selected_current && !selected_dirty && !alias_dirty && same_layout &&
            selected_order && alias_order && selected_order>alias_order;
    }
    return selected_current || same_layout;
}
// Avoid comparing full image layout when the ownership flags and order
// alone determine the result. Passing false for an unneeded layout is exact.
constexpr bool NeedsAliasLayout(bool current,bool dirty,uint64_t order,
                                bool gpu,bool alias_dirty,bool partial,uint64_t alias_order) {
    if(partial)return false;
    if(!gpu)return !current;
    return current && !dirty && !alias_dirty && order && alias_order && order>alias_order;
}
// Only a complete, live, exact zero certificate may replace the backing
// read. The legacy order is observable for a partial image: publish the
// original zero keys, clear the selected image, then expand its keys.
template<class Publish,class Clear,class Expand>
constexpr bool MaterializeCertifiedZeroSlice(bool decodes,Publish&& publish,Clear&& clear,Expand&& expand) {
    if(!decodes || !publish())return false;
    clear();
    expand();
    return true;
}
enum class SliceDecision:uint8_t { Unresolved, NoClear, Clear };
constexpr SliceDecision ClassifySlice(bool full_uniform,bool first_known,bool decodes,bool different=false) {
    if(full_uniform && different)return SliceDecision::Unresolved;
    if(!full_uniform && !first_known)return SliceDecision::Unresolved;
    if(!decodes || different)return SliceDecision::NoClear;
    return full_uniform?SliceDecision::Clear:SliceDecision::Unresolved;
}
inline constexpr std::array<uint8_t,6> Codes{0,0x10,0x20,0x40,0x80,0xc0};
// One authoritative word anywhere in the slice can disprove a uniform
// decodable clear. Never join independent, potentially changing CPU reads.
constexpr bool NoClearWord(uint32_t word,uint32_t mask) {
    const auto code=word&255u;
    if(word!=code*0x01010101u)return true;
    for(uint32_t i=0;i<Codes.size();++i)
        if(Codes[i]==code)return !(mask&(1u<<i));
    return true;
}
// Bounded probes. Every word must be independently read from clean backing.
constexpr std::array<uint64_t,3> NoClearWordOffsets(uint64_t bytes) {
    if(bytes<4 || (bytes&3u))return {UINT64_MAX,UINT64_MAX,UINT64_MAX};
    return {0,bytes-4,(bytes/2)&~uint64_t{3}};
}
// A single authoritative word can disprove a uniform decodable slice.
template<class Read>
constexpr bool ProbeNoClear(uint64_t bytes,uint32_t mask,Read&& read) {
    for(auto offset:NoClearWordOffsets(bytes)) {
        if(offset==UINT64_MAX)continue;
        uint32_t word=0;
        if(read(offset,word) && NoClearWord(word,mask))return true;
    }
    return false;
}
constexpr bool CompletedWord(uint64_t writer,uint64_t known,uint64_t current,bool coherent,bool exact) {
    return writer && writer<=known && writer<current && coherent && exact;
}
// CPU reference for gpu_metadata_scan.comp: the real GPU output is conditional
// on every word matching its first byte and the host decoder accepting that code.
inline constexpr std::array<uint32_t,4> ClearDraw(uint32_t index) {
    return index<Codes.size()?std::array<uint32_t,4>{3,1,0,0}:std::array<uint32_t,4>{};
}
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
