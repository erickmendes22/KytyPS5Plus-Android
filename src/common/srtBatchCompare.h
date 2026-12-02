#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace Common::SrtBatchCompare {
enum class Result : uint8_t { Refused, Different, Equal };
struct Part { uint64_t address=0; uint32_t bytes=0, value_offset=0; uint16_t stride=0, words=1; };
struct Group { uint64_t address=0; uint32_t bytes=0, first=0, count=0; };
struct Plan {
    static constexpr size_t MaxParts=1024;
    std::vector<Part> parts;
    std::vector<Group> groups;
    size_t source_parts=0;
    bool valid=false;
    void Clear(){parts.clear();groups.clear();source_parts=0;valid=false;}
    template<class Log> void Compile(const Log& log){
        using Kind=typename Log::Kind;
        Clear();
        if(!log.complete||log.merge_adjacent||log.entries.empty()||(log.entries.size()&1u)||
           log.entries.size()/2>MaxParts)return;
        for(size_t i=0;i<log.entries.size();i+=2){
            const auto& map=log.entries[i];const auto& e=log.entries[i+1];
            if(map.kind!=Kind::Mapped||!map.ok||!e.ok||
               (e.kind!=Kind::Ordinary&&e.kind!=Kind::Spec&&e.kind!=Kind::Branch)||
               e.bytes==0||e.bytes>64||(e.bytes&3u)||e.address>UINT64_MAX-e.bytes||
               map.address!=e.address||map.bytes!=e.bytes||e.value_offset>log.values.size()||
               e.bytes>log.values.size()-e.value_offset||
               (e.address>>12)!=((e.address+e.bytes-1)>>12)){Clear();return;}
            // Preserve the original read order. Only combine consecutive reads
            // on a single page; no cached bytes, and no sorting across pointers.
            if(!groups.empty()&&(groups.back().address>>12)==(e.address>>12)){
                auto& g=groups.back();const auto begin=std::min(g.address,e.address);
                const auto end=std::max(g.address+g.bytes,e.address+e.bytes);
                g.address=begin;g.bytes=static_cast<uint32_t>(end-begin);
                // Two adjacent guest reads with adjacent expected bytes can
                // share one comparison. Do not bridge a gap or an overlap.
                auto& last=parts.back();
                if(last.words==1 && last.address+last.bytes==e.address &&
                   uint64_t{last.value_offset}+last.bytes==e.value_offset){
                    last.bytes+=e.bytes;
                    ++source_parts;
                    continue;
                }
                // A regular sequence of sparse DWORDs can share bounds checks.
                // Keep every expected word and compare only the recorded bytes.
                if (last.bytes == 4 && e.bytes == 4 && e.address > last.address &&
                    uint64_t{last.value_offset} + 4u * last.words == e.value_offset) {
                    const auto distance = e.address - last.address;
                    if ((last.words == 1 && distance > 4) ||
                        (last.words > 1 && distance == uint64_t{last.stride} * last.words)) {
                        if (last.words == 1) last.stride = static_cast<uint16_t>(distance);
                        ++last.words;
                        ++source_parts;
                        continue;
                    }
                }
                ++g.count;
            }else groups.push_back({e.address,e.bytes,static_cast<uint32_t>(parts.size()),1});
            ++source_parts;
            parts.push_back({e.address,e.bytes,e.value_offset});
        }
        // Small/singleton logs already have cheap paths; don't double-probe them.
        valid=source_parts>=8&&groups.size()<=source_parts/2;
    }
};
// Most exact SRT parts are DWORDs. Avoid a dynamically sized libc memcmp
// for those fields; memcpy keeps unaligned addresses and strict aliasing safe.
inline bool EqualPart(const uint8_t* a,const uint8_t* b,uint32_t bytes){
    switch(bytes){
        case 4: { uint32_t x,y; std::memcpy(&x,a,4); std::memcpy(&y,b,4); return x==y; }
        case 8: { uint64_t x,y; std::memcpy(&x,a,8); std::memcpy(&y,b,8); return x==y; }
        case 16: { uint64_t x[2],y[2]; std::memcpy(x,a,16); std::memcpy(y,b,16);
                   return ((x[0]^y[0])|(x[1]^y[1]))==0; }
        default: return std::memcmp(a,b,bytes)==0;
    }
}
// Called with the backing-map lock held for the whole batch. resolve returns
// a current byte pointer to a fully mapped group, never a persistent pointer.
// Ownership and virtual mapping proofs are performed by the caller first.
template<class Resolve>
Result Compare(const Plan& plan,std::span<const uint8_t> expected,Resolve&& resolve){
    if(!plan.valid||plan.groups.empty()||plan.parts.size()>Plan::MaxParts)return Result::Refused;
    size_t next=0;
    for(const auto& g:plan.groups){
        if(g.first!=next||!g.count||g.first>plan.parts.size()||g.count>plan.parts.size()-g.first||
           !g.bytes||g.bytes>4096||g.address>UINT64_MAX-g.bytes||
           (g.address>>12)!=((g.address+g.bytes-1)>>12))return Result::Refused;
        const auto* current=resolve(g.address,g.bytes);
        if(!current)return Result::Refused;
        for(size_t i=g.first;i<g.first+g.count;++i){
            const auto& p=plan.parts[i];
            if(!p.bytes||p.address<g.address||p.address-g.address>=g.bytes||
               p.bytes>g.bytes-(p.address-g.address)||p.value_offset>expected.size()||
               p.bytes>expected.size()-p.value_offset)return Result::Refused;
            if (p.bytes == 4 && p.words > 1) {
                const auto offset = p.address - g.address;
                const auto last = uint64_t{p.stride} * (p.words - 1);
                if (p.stride <= 4 || last + 4 > g.bytes - offset ||
                    4u * p.words > expected.size() - p.value_offset) return Result::Refused;
                const auto* actual = current + offset;
                const auto* wanted = expected.data() + p.value_offset;
                for (unsigned j = 0; j < p.words; ++j)
                    if (!EqualPart(actual + j * p.stride, wanted + 4u * j, 4))
                        return Result::Different;
                continue;
            }
            if(!EqualPart(current+(p.address-g.address),expected.data()+p.value_offset,p.bytes))
                return Result::Different;
        }
        next+=g.count;
    }
    return next==plan.parts.size()?Result::Equal:Result::Refused;
}
}
