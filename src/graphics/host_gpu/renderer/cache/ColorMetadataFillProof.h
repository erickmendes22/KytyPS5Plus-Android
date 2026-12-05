#pragma once
#include <array>
#include <cstdint>

namespace Libs::Graphics::ColorMetadataFillProof {
struct Record {
    uint64_t begin = 0, bytes = 0, tick = 0, backing = 0, mapping = 0, owner = 0;
    uint8_t code = 0;
    uint8_t resolved_mask = 0;
    uint64_t resolved_slice_bytes = 0;
    constexpr bool Contains(uint64_t address, uint64_t size) const {
        return bytes && size && address >= begin && size <= bytes && address - begin <= bytes - size;
    }
};
struct Table {
    std::array<Record, 8> records{};
    unsigned next = 0, active = 0;
    constexpr void Invalidate(uint64_t address, uint64_t size) {
        if (!active) return;
        if (!size || size > UINT64_MAX - address) {
            active=0; return;
        }
        for (unsigned i=0; i<records.size(); ++i) {
            const auto& r=records[i];
            if ((active & (1u<<i)) && address < r.begin+r.bytes && r.begin < address+size)
                active &= ~(1u<<i);
        }
    }
    constexpr void RecordFill(uint64_t address, uint64_t size, uint32_t word, uint64_t tick,
                              uint64_t backing, uint64_t mapping, uint64_t owner) {
        Invalidate(address,size);
        const auto code=static_cast<uint8_t>(word);
        if (!size || size > UINT64_MAX-address || !tick || !backing || !mapping ||
            word != uint32_t(code)*0x01010101u) return;
        const auto i=next++ % records.size();
        records[i]={address,size,tick,backing,mapping,owner,code};
        active |= 1u<<i;
    }
    constexpr void RecordResolved(uint64_t address,uint64_t size,uint64_t slice_bytes,uint8_t mask,uint64_t tick,
                                  uint64_t backing,uint64_t mapping,uint64_t owner) {
        Invalidate(address,size);
        if(!mask || !size || !slice_bytes || size%slice_bytes || size>UINT64_MAX-address || !tick || !backing || !mapping)return;
        const auto i=next++%records.size();
        records[i]={address,size,tick,backing,mapping,owner,0,mask,slice_bytes};
        active|=1u<<i;
    }
    constexpr const Record* FindResolved(uint64_t address,uint64_t size,uint64_t slice_bytes,uint8_t mask,
                                        uint64_t backing,uint64_t mapping,uint64_t owner) const {
        if(!mask)return nullptr;
        for(unsigned i=0;i<records.size();++i) {
            const auto& r=records[i];
            if((active&(1u<<i)) && r.resolved_mask && (r.resolved_mask&mask)==mask &&
               r.begin==address && r.bytes==size && r.resolved_slice_bytes==slice_bytes &&
               r.backing==backing && r.mapping==mapping && r.owner==owner)
                return &r;
        }
        return nullptr;
    }
    constexpr const Record* Find(uint64_t address, uint64_t size, uint64_t backing,
                                 uint64_t mapping, uint64_t owner) const {
        if (!active) return nullptr;
        for (unsigned i=0; i<records.size(); ++i) {
            const auto& r=records[i];
            if ((active & (1u<<i)) && !r.resolved_mask && r.Contains(address,size) &&
                r.backing==backing && r.mapping==mapping && r.owner==owner) return &r;
        }
        return nullptr;
    }
};
}
