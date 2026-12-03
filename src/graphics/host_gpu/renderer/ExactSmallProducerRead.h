#pragma once
#include "ExactModuloCertificate.h"
#include "ProducerSamplerDomain.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <cstring>
#include <map>
#include <limits>

namespace Libs::Graphics::ExactSmallProducer {
inline constexpr uint64_t Shader = 0x22e0328668b00aa3ull;
inline constexpr size_t MaxWords = 796;
inline constexpr uint64_t Lighting = 0xd9a54cb7b549b1b9ull;
inline constexpr uint64_t Composite = 0x3265b01ed00a5c01ull;
constexpr bool Consumer(uint64_t hash) { return hash == Lighting || hash == Composite; }
constexpr bool MayReadOrdinary(uint32_t opcode, uint64_t bytes, bool slow_scalar) {
    // Revalidation of a complete, certified sampler uses one 16-byte read.
    // A short speculative probe is only useful for measured scalar consumers.
    return (bytes == 16 || slow_scalar) &&
        (opcode == 0x15u || opcode == 0x25u || opcode == 0x2du || opcode == 0x35u || opcode == 0x38u);
}
// Guest ISA: lighting loads a sampler at +0xc0; compositor loads samplers
// at +0xa0 and +0xc0. They are NOT ordinary native SRT leaves.
constexpr bool SamplerSpan(uint64_t hash, uint64_t offset, uint64_t bytes) {
    if (!Consumer(hash) || !bytes || bytes > 16 || ((offset | bytes) & 3u)) return false;
    const auto inside = [&](uint64_t base) {
        return offset >= base && offset - base < 16 && bytes <= 16 - (offset - base);
    };
    return inside(192) || (hash == Composite && inside(160));
}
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
// Native ownership of the destination is independent of the ability to
// reconstruct its contents from host-visible producer inputs. Keep only
// identity metadata here; no CPU table values or descriptor candidates.
struct LiveScalarTableRegistry {
    struct Entry {
        ProducerSamplerDomain::LiveTable table{};
        MappingStamp mapping{};
    };
    std::array<Entry, 4> entries{};
    size_t active = 0;
    [[nodiscard]] bool Active() const { return active != 0; }
    void Invalidate(uint64_t address, uint64_t bytes) {
        if (!Active()) return;
        for (auto& entry : entries) {
            const auto& t = entry.table;
            const auto size = uint64_t{t.words} * sizeof(uint32_t);
            if (!t.writer) continue;
            if (!bytes || bytes > UINT64_MAX - address ||
                (address < t.address + size && t.address < address + bytes)) {
                entry = {};
                --active;
            }
        }
    }
    bool Arm(const Shape& shape, MappingStamp mapping, uint64_t writer) {
        if (!shape.Valid() || !mapping.Valid() || !writer)
            return false;
        Invalidate(shape.destination.address, shape.destination.bytes);
        for (auto& entry : entries) {
            if (entry.table.writer && entry.mapping != mapping) {
                entry = {};
                --active;
            }
        }
        for (auto& entry : entries) {
            if (entry.table.writer) continue;
            entry = {{shape.destination.address, writer, shape.words}, mapping};
            ++active;
            return true;
        }
        return false;
    }
    [[nodiscard]] const Entry* Find(uint64_t address, uint64_t bytes) const {
        if (!Active()) return nullptr;
        for (const auto& entry : entries)
            if (entry.table.Contains(address, bytes)) return &entry;
        return nullptr;
    }
    [[nodiscard]] ProducerSamplerDomain::LiveTableRanges Ranges() const {
        ProducerSamplerDomain::LiveTableRanges ranges{};
        for (size_t i = 0; i < entries.size(); ++i) ranges[i] = entries[i].table;
        return ranges;
    }
};
struct ReadRecord {
    Range destination{};
    MappingStamp mapping{};
    uint64_t writer=0, unregister_epoch=0;
    ExactModuloCertificate::Proof proof{};
    std::array<uint32_t,MaxWords> source{};
    uint32_t successful_reads=0;
    // Keyed by the descriptor's actual first DWORD. No fixed 180-word/offset restriction.
    std::map<uint32_t, ProducerSamplerDomain::Samplers> sampler_mirrors;
    std::map<uint32_t, ProducerSamplerDomain::RecordDomain<8>> image_mirrors;
    [[nodiscard]] bool CoversDescriptor(uint64_t address, uint64_t bytes) const {
        return writer && proof.Valid() && bytes && !((address | bytes) & 3u) &&
            destination.bytes >= bytes && address >= destination.address &&
            address - destination.address <= destination.bytes - bytes;
    }
    template<std::size_t Width>
    [[nodiscard]] ProducerSamplerDomain::RecordDomain<Width>
    DescriptorMirror(uint64_t address) const {
        if (!CoversDescriptor(address, Width * sizeof(uint32_t))) return {};
        const auto first = uint32_t((address - destination.address) / sizeof(uint32_t));
        const auto words = uint32_t(destination.bytes / sizeof(uint32_t));
        const auto input = std::span(source).first(words);
        if constexpr (Width == 4) {
            return ProducerSamplerDomain::Mirror(input, ProducerSamplerDomain::Get(proof.period, first, words));
        } else {
            return ProducerSamplerDomain::Mirror(
                input, ProducerSamplerDomain::BuildIndexDomain<Width>(proof.period, first, words));
        }
    }
    [[nodiscard]] bool CoversSampler(uint64_t address) const {
        return CoversDescriptor(address, sizeof(ProducerSamplerDomain::Descriptor));
    }
    [[nodiscard]] const ProducerSamplerDomain::RecordDomain<8>& ImageMirror(uint64_t address) {
        static const ProducerSamplerDomain::RecordDomain<8> empty;
        if (!CoversDescriptor(address, 32)) return empty;
        const auto first = static_cast<uint32_t>((address - destination.address) / 4);
        if (auto it = image_mirrors.find(first); it != image_mirrors.end()) return it->second;
        return image_mirrors.emplace(first, DescriptorMirror<8>(address)).first->second;
    }
    [[nodiscard]] std::span<const ProducerSamplerDomain::Descriptor> SamplerMirror(uint64_t address) {
        if(!CoversSampler(address))return {};
        const auto first=uint32_t((address-destination.address)/4);
        if(auto found=sampler_mirrors.find(first);found!=sampler_mirrors.end())return found->second;
        auto values = DescriptorMirror<4>(address);
        return sampler_mirrors.emplace(first,std::move(values)).first->second;
    }
    [[nodiscard]] bool Covers(uint64_t address, uint64_t bytes) const {
        return writer && bytes==4 && !(address&3u) && address>=destination.address &&
            destination.bytes>=4 && address-destination.address<=destination.bytes-4;
    }
    [[nodiscard]] bool Word(uint64_t address,uint32_t& value) const {
        if(!Covers(address,4))return false;
        const auto index=uint32_t((address-destination.address)/4);
        if(proof.Certifies(index)) {
            value=source[index%proof.period];
            return true;
        }
        // Even when the modulo identity is not certified, the actual
        // source can prove a unique result across every possible quotient.
        // Never guess the value of an out-of-bounds formatted load.
        if (!proof.Valid()) return false;
        const auto lo = ExactModuloCertificate::High(proof.low,index);
        const auto hi = ExactModuloCertificate::High(proof.high,index);
        if (hi < lo || hi-lo > 4) return false;
        const auto count = destination.bytes/4;
        bool first = true;
        uint32_t result = 0;
        for (uint64_t q = lo; q <= hi; ++q) {
            auto i = index - proof.period*static_cast<uint32_t>(q);
            if(i>=proof.period)i-=proof.period;
            if(i>=proof.period)i-=proof.period;
            if(i>=count)return false;
            if(!first && source[i]!=result)return false;
            result=source[i];first=false;
        }
        value=result;
        return !first;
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
        auto proof=ExactModuloCertificate::Lookup(params[1]);
        if(!proof.Valid())return false;
        Invalidate(shape.destination.address,shape.destination.bytes);
        // Reclaim only records already invalidated by a write or mapping change.
        for (auto& entry : m_entries) {
            if (entry.writer && entry.mapping != mapping) {
                entry.writer = 0;
                --m_active;
            }
        }
        auto slot = std::ranges::find(m_entries, uint64_t{0}, &ReadRecord::writer);
        if (slot == m_entries.end()) return false;
        auto& r = *slot;
        ++m_active;
        r.destination=shape.destination;r.mapping=mapping;r.writer=writer;r.unregister_epoch=unregister_epoch;
        r.proof=proof;r.successful_reads=0;
        std::copy(source.begin(),source.end(),r.source.begin());
        // Only materialize mirrors for actually consumed S# descriptors.
        r.sampler_mirrors.clear();
        r.image_mirrors.clear();
        return true;
    }
    // Atomic result: a refused lane cannot leak a partial descriptor.
    [[nodiscard]] bool Read(ReadRecord& record,uint64_t hash,uint64_t address,
                            std::span<uint32_t> output) {
        if(output.empty() || output.size()>4 || address<record.destination.address ||
           !SamplerSpan(hash,address-record.destination.address,output.size_bytes()))return false;
        return ReadRange(record,address,output);
    }
    // Producer identity and ownership are checked by BufferCache. Here every
    // requested DWORD must have one value for the complete reciprocal envelope.
    [[nodiscard]] bool ReadRange(ReadRecord& record,uint64_t address,std::span<uint32_t> output) {
        if(output.empty() || output.size()>4 || !record.Covers(address,4) ||
           output.size_bytes()>record.destination.bytes-(address-record.destination.address))return false;
        std::array<uint32_t,4> values{};
        for(size_t i=0;i<output.size();++i)
            if(!record.Word(address+4*i,values[i]))return false;
        std::copy_n(values.begin(),output.size(),output.begin());
        if(record.successful_reads!=UINT32_MAX)++record.successful_reads;
        return true;
    }
    [[nodiscard]] ReadRecord* FindSamplerMirror(uint64_t address) {
        return FindDescriptor(address, sizeof(ProducerSamplerDomain::Descriptor));
    }
    [[nodiscard]] ReadRecord* FindDescriptor(uint64_t address, uint64_t bytes) {
        if(!Active())return nullptr;
        for (auto& record : m_entries) {
            if (record.CoversDescriptor(address, bytes)) return &record;
        }
        return nullptr;
    }
    [[nodiscard]] ProducerSamplerDomain::LiveTableRanges WholeTableRanges() const {
        ProducerSamplerDomain::LiveTableRanges ranges{};
        for (size_t i = 0; i < m_entries.size(); ++i) {
            const auto& entry = m_entries[i];
            if (entry.writer && entry.destination.bytes == MaxWords * sizeof(uint32_t))
                ranges[i] = {entry.destination.address, entry.writer, MaxWords};
        }
        return ranges;
    }
    [[nodiscard]] bool HasWholeTable() const {
        return Active() && std::ranges::any_of(m_entries, [](const auto& entry) {
            return entry.writer && entry.destination.bytes == MaxWords * sizeof(uint32_t);
        });
    }
    [[nodiscard]] ReadRecord* Find(uint64_t address,uint64_t bytes) {
        if(!Active())return nullptr;
        for(auto& r:m_entries)if(r.Covers(address,bytes))return &r;
        return nullptr;
    }
private:
    std::array<ReadRecord,4> m_entries{};
    size_t m_active=0;
};
} // namespace Libs::Graphics::ExactSmallProducer
