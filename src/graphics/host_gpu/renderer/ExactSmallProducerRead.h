#pragma once
#include "ExactModuloCertificate.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <cstring>

namespace Libs::Graphics::ExactSmallProducer {
inline constexpr uint64_t Shader = 0x22e0328668b00aa3ull;
inline constexpr size_t MaxWords = 796;
inline constexpr std::array<uint32_t, 44> Code {
    0xbfa00002u,0xd7460000u,0x04010c0cu,0xf4201a84u,0xfa000000u,0xbf8cc07fu,
    0x7da8006au,0xbf88001du,0xf4200204u,0xfa000004u,0xbf8cc07fu,0x7e020c08u,
    0x81ea0880u,0x7e025701u,0x100202ffu,0x4f7ffffeu,0x7e020f01u,0x7ed60501u,
    0x936a6b6au,0x9aea6b6au,0x4a02026au,0xd56a0001u,0x00020101u,0xd5690001u,
    0x00020208u,0x4c020300u,0x7d860208u,0x4e040208u,0x02020501u,0x7d860208u,
    0x4e040208u,0x02020501u,0xe0002000u,0x80000101u,0xbf8c3f70u,0xe0102000u,
    0x80010100u,0xbf810000u,0xbf9f0000u,0xbf9f0000u,0xbf9f0000u,0xbf9f0000u,0,0
};
inline bool MatchesCode(uint64_t hash, std::span<const uint32_t> code) {
    return hash == Shader && (code.size() == Code.size() || code.size() == 38) &&
           std::equal(code.begin(), code.end(), Code.begin());
}
struct Range {
    uint64_t address = 0, bytes = 0;
    [[nodiscard]] bool Valid() const {
        return address && bytes && !((address | bytes) & 3u) &&
               address < (uint64_t{1} << 48u) && bytes <= (uint64_t{1} << 48u) - address;
    }
};
inline bool Disjoint(Range a, Range b) {
    return a.Valid() && b.Valid() && (a.address + a.bytes <= b.address || b.address + b.bytes <= a.address);
}
struct Shape {
    // SGPR order: source V#, destination V#, scalar parameter V#.
    Range source, destination, params;
    uint32_t words = 0, groups = 0;
    [[nodiscard]] bool Valid() const {
        return (words == 180 || words == 796) && groups == (words + 63u) / 64u &&
               source.bytes == uint64_t{words} * 4 && destination.bytes == source.bytes &&
               params.bytes == 16 && Disjoint(source, destination) &&
               Disjoint(params, destination) && Disjoint(source, params);
    }
};
inline Shape Describe(std::span<const uint32_t> sgprs, uint32_t groups) {
    if (sgprs.size() != 12 || (sgprs[1] >> 16u) != 4 || (sgprs[5] >> 16u) != 4 ||
        (sgprs[9] >> 16u) != 16 || sgprs[3] != 0x00014004u || sgprs[7] != 0x00014004u ||
        sgprs[11] != 0x0004dfacu || sgprs[2] != sgprs[6] || sgprs[10] != 1) return {};
    const auto addr = [&](size_t i) { return (uint64_t{sgprs[i+1] & 0xffffu} << 32u) | sgprs[i]; };
    Shape shape {{addr(0), uint64_t{sgprs[2]}*4}, {addr(4), uint64_t{sgprs[6]}*4},
                 {addr(8), 16}, sgprs[2], groups};
    return shape.Valid() ? shape : Shape{};
}
// One serial recorder only. Records contain actual committed input bytes, not
// guest pointers. No backing publication or page ownership change is allowed.
// The caller must recheck the native owner, exact writer and mapping epochs.
struct MappingStamp {
    uint64_t backing=0, virtual_mapping=0;
    [[nodiscard]] bool Valid() const {return backing!=0 && virtual_mapping!=0;}
    bool operator==(const MappingStamp&) const = default;
};
struct ReadRecord {
    Range destination{};
    MappingStamp mapping{};
    uint64_t writer=0, unregister_epoch=0;
    ExactModuloCertificate::Proof proof{};
    std::array<uint32_t,MaxWords> source{};
    uint32_t successful_reads=0;
    [[nodiscard]] bool Covers(uint64_t address, uint64_t bytes) const {
        return writer && bytes==4 && !(address&3u) && address>=destination.address &&
            address-destination.address<=destination.bytes-4 && successful_reads<64;
    }
    [[nodiscard]] bool Word(uint64_t address,uint32_t& value) const {
        if(!Covers(address,4))return false;
        const auto index=uint32_t((address-destination.address)/4);
        if(!proof.Certifies(index))return false;
        value=source[index%proof.period];
        return true;
    }
};
class ReadTable {
public:
    [[nodiscard]] bool Active() const {return m_active!=0;}
    void Invalidate(uint64_t address,uint64_t bytes) {
        if(!Active())return;
        for(auto& r:m_entries)if(r.writer &&
            (!bytes || bytes>UINT64_MAX-address ||
             (address<r.destination.address+r.destination.bytes && r.destination.address<address+bytes))){
            r.writer=0;--m_active;
        }
    }
    bool Arm(const Shape& shape,std::span<const uint32_t> source,
             std::span<const uint32_t> params,MappingStamp mapping,uint64_t writer,uint64_t unregister_epoch) {
        if(!shape.Valid() || source.size()!=shape.words || params.size()!=4 ||
           params[0]!=shape.words || params[1]<2 || params[1]>shape.words || !mapping.Valid() || !writer)return false;
        auto proof=ExactModuloCertificate::Compile(params[1]);
        if(!proof.Valid())return false;
        Invalidate(shape.destination.address,shape.destination.bytes);
        auto& r=m_entries[m_next++%m_entries.size()];
        if(!r.writer)++m_active;
        r.destination=shape.destination;r.mapping=mapping;r.writer=writer;r.unregister_epoch=unregister_epoch;
        r.proof=proof;r.successful_reads=0;
        std::copy(source.begin(),source.end(),r.source.begin());
        return true;
    }
    [[nodiscard]] ReadRecord* Find(uint64_t address,uint64_t bytes) {
        if(!Active())return nullptr;
        for(auto& r:m_entries)if(r.Covers(address,bytes))return &r;
        return nullptr;
    }
private:
    std::array<ReadRecord,4> m_entries{};
    size_t m_next=0,m_active=0;
};
} // namespace Libs::Graphics::ExactSmallProducer
