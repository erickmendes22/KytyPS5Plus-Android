#pragma once
#include <array>
#include <bit>
#include <cstdint>

namespace Libs::Graphics::ColorMetadataFillProof {
struct Record {
    uint64_t begin = 0, bytes = 0, tick = 0, backing = 0, mapping = 0, owner = 0;
    uint8_t code = 0;
    constexpr bool Contains(uint64_t address, uint64_t size) const {
        return bytes && size && address >= begin && size <= bytes && address - begin <= bytes - size;
    }
};
// Metadata ranges are often filled before the first image descriptor discovers
// them. Track only bounded, page-aligned uniform producers; admission still
// requires current mapping, ownership, pending operations and exact writer.
constexpr bool CandidateRange(uint64_t address, uint64_t bytes) {
    return address && bytes && bytes <= 65536 && !(address & 4095u) &&
           !(bytes & 4095u) && bytes <= UINT64_MAX-address;
}
// A proven complete producer can enclose a smaller, page-aligned metadata
// slice. Its descriptor need not itself match the slice geometry.
constexpr bool ProducerRange(uint64_t address,uint64_t bytes) {
    if(!address || !bytes || (address|bytes)&3u || bytes>(1u<<20) || bytes>UINT64_MAX-address)return false;
    const auto prefix=(4096u-(address&4095u))&4095u;
    return bytes>=prefix+4096u;
}
constexpr bool Disjoint(uint64_t a,uint64_t b,uint64_t bytes) {
    return bytes && bytes <= UINT64_MAX-a && bytes <= UINT64_MAX-b &&
           (a+bytes <= b || b+bytes <= a);
}
struct Table {
    static constexpr unsigned Capacity = 32;
    std::array<Record, Capacity> records{};
    unsigned next = 0;
    uint32_t active = 0;
    constexpr void Invalidate(uint64_t address, uint64_t size) {
        if (!active) return;
        if (!size || size > UINT64_MAX - address) {
            active=0; return;
        }
        for (uint32_t bits=active; bits; bits &= bits-1) {
            const auto i=std::countr_zero(bits);
            const auto r=records[i];
            const auto end=address+size, old_end=r.begin+r.bytes;
            if(address>=old_end || r.begin>=end)continue;
            // Preserve exact untouched intervals. Admission still verifies
            // native owner, mapping, CPU-page state and exact writer.
            const auto left_end=address;
            const auto right_begin=end;
            const bool left=r.begin<left_end && left_end<=old_end;
            const bool right=right_begin<old_end && right_begin>=r.begin;
            if(left)records[i].bytes=left_end-r.begin;
            else if(right){records[i].begin=right_begin;records[i].bytes=old_end-right_begin;}
            else active&=~(uint32_t{1}<<i);
            if(left && right && active!=UINT32_MAX) {
                const auto free=std::countr_zero(~active);
                records[free]=r;records[free].begin=right_begin;records[free].bytes=old_end-right_begin;
                active|=uint32_t{1}<<free;
            }
        }
    }
    constexpr void RecordFill(uint64_t address, uint64_t size, uint32_t word, uint64_t tick,
                              uint64_t backing, uint64_t mapping, uint64_t owner) {
        Invalidate(address,size);
        const auto code=static_cast<uint8_t>(word);
        if (!size || size > UINT64_MAX-address || !tick || !backing || !mapping ||
            word != uint32_t(code)*0x01010101u) return;
        // Reuse an empty slot before evicting a still-live certificate.
        const auto i=active!=UINT32_MAX ? std::countr_zero(~active) : next++ % records.size();
        records[i]={address,size,tick,backing,mapping,owner,code};
        active |= 1u<<i;
    }
    constexpr const Record* Find(uint64_t address, uint64_t size, uint64_t backing,
                                 uint64_t mapping, uint64_t owner) const {
        if (!active) return nullptr;
        for (uint32_t bits=active; bits; bits &= bits-1) {
            const auto& r=records[std::countr_zero(bits)];
            if (r.Contains(address,size) &&
                r.backing==backing && r.mapping==mapping && r.owner==owner) return &r;
        }
        return nullptr;
    }
    // One certified byte outside the decoder's domain, or two certified
    // unequal bytes anywhere in the slice, proves the original CPU path
    // cannot clear it. The verifier checks each byte against current authority.
    template<class Accept,class Verify>
    constexpr bool ProveNoClear(uint64_t address,uint64_t size,Accept&& accepts,Verify&& verify) const {
        if(!size || size>UINT64_MAX-address)return false;
        bool known=false;uint8_t first=0;
        const auto end=address+size;
        // A single accepted code cannot decide no-clear. Avoid expensive
        // authority lookups when no recorded fragment can distinguish it.
        bool possible=false;
        for(uint32_t bits=active;bits;bits&=bits-1) {
            const auto& r=records[std::countr_zero(bits)];
            if(r.begin>=end || address>=r.begin+r.bytes)continue;
            if(!accepts(r.code) || (known && first!=r.code)){possible=true;break;}
            known=true;first=r.code;
        }
        if(!possible)return false;
        known=false;
        for(uint32_t bits=active;bits;bits&=bits-1) {
            const auto& r=records[std::countr_zero(bits)];
            if(r.begin>=end || address>=r.begin+r.bytes)continue;
            if(known && first==r.code)continue;
            const auto sample=r.begin>address?r.begin:address;
            if(!verify(sample,r.code))continue;
            if(!accepts(r.code) || (known && first!=r.code))return true;
            known=true;first=r.code;
        }
        return false;
    }
    // A uniform slice can have multiple writers. Revalidate each
    // contiguous interval independently; never bridge a hole or mixed code.
    template<class Verify>
    constexpr bool Prove(uint64_t address,uint64_t size,uint64_t backing,uint64_t mapping,
                         uint64_t owner,uint8_t& code,Verify&& verify) const {
        if(!size || size>UINT64_MAX-address)return false;
        const auto end=address+size;
        auto* record=Find(address,1,backing,mapping,owner);
        if(!record)return false;
        const auto value=record->code;
        auto cursor=address;
        for(unsigned i=0;i<Capacity;++i) {
            if(!record || record->code!=value)return false;
            const auto stop=record->begin+record->bytes<end?record->begin+record->bytes:end;
            if(stop<=cursor || !verify(cursor,stop-cursor,record->tick))return false;
            if(stop==end){code=value;return true;}
            cursor=stop;
            record=Find(cursor,1,backing,mapping,owner);
        }
        return false;
    }
};
}
