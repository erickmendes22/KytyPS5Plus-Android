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
            // Keep only untouched, complete 4 KiB blocks. A small partial
            // overwrite invalidates its whole metadata block; never certify
            // bytes from that block. Preserve original writer and stamps.
            const auto left_end=address&~uint64_t{4095};
            const auto right_begin=end>UINT64_MAX-4095 ? UINT64_MAX :
                ((end+4095)&~uint64_t{4095});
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
};
}
