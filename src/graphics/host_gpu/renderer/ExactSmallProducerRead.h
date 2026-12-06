#pragma once
#include "ExactModuloCertificate.h"
#include "MeasuredProducerWords.h"
#include "ExactProducerMirror.h"
#include "ExactProducerSourceMask.h"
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
inline constexpr size_t MaxOrdinaryRunWords = 16;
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
inline constexpr uint64_t HotBranchAddress=0x20ec7ff70ull;
struct Shape {
    // SGPR order: source V#, destination V#, scalar parameter V#.
    Range source, destination, params;
    uint32_t words = 0, groups = 0;
    [[nodiscard]] bool BranchShape() const {return words==4 && destination.address==HotBranchAddress;}
    [[nodiscard]] bool Measured() const {return MeasuredProducerWords::ShapeKnown(destination.address,words);}
    [[nodiscard]] bool Valid() const {
        return (words == 4 || words == 180 || words == 796 || Measured()) && groups == (words + 63u) / 64u &&
               source.bytes == uint64_t{words} * 4 && destination.bytes == source.bytes &&
               params.bytes == 16 && Disjoint(source, destination) &&
               Disjoint(params, destination) && Disjoint(source, params);
    }
};
inline Shape Describe(std::span<const uint32_t> sgprs, uint32_t groups,bool allow_measured=false) {
    if (sgprs.size() != 12 || (sgprs[1] >> 16u) != 4 || (sgprs[5] >> 16u) != 4 ||
        (sgprs[9] >> 16u) != 16 || sgprs[3] != 0x00014004u || sgprs[7] != 0x00014004u ||
        sgprs[11] != 0x0004dfacu || sgprs[2] != sgprs[6] || sgprs[10] != 1) return {};
    const auto addr = [&](size_t i) { return (uint64_t{sgprs[i+1] & 0xffffu} << 32u) | sgprs[i]; };
    Shape shape {{addr(0), uint64_t{sgprs[2]}*4}, {addr(4), uint64_t{sgprs[6]}*4},
                 {addr(8), 16}, sgprs[2], groups};
    return shape.Valid() && (allow_measured || !shape.Measured()) ? shape : Shape{};
}
// One serial recorder only. Records contain actual committed input bytes, not
// guest pointers. No backing publication or page ownership change is allowed.
// The caller must recheck the native owner, exact writer and mapping epochs.
struct MappingStamp {
    uint64_t backing=0, virtual_mapping=0;
    [[nodiscard]] bool Valid() const {return backing!=0 && virtual_mapping!=0;}
    bool operator==(const MappingStamp&) const = default;
};
inline constexpr uint64_t HotStructuralAddress=0x208880c10ull;
inline constexpr uint32_t HotStructuralIndex=768;
struct ReadRecord {
    Range destination{};
    MappingStamp mapping{};
    uint64_t writer=0, unregister_epoch=0;
    ExactModuloCertificate::Proof proof{};
    std::array<uint32_t,MaxWords> source{};
    SourceAvailability source_availability{};
    uint32_t successful_reads=0;
    bool canonical_identity=false;
    ExactProducerMirror::Authority mirror;
    // Keyed by the descriptor's actual first DWORD. No fixed 180-word/offset restriction.
    std::map<uint32_t, ProducerSamplerDomain::Samplers> sampler_mirrors;
    [[nodiscard]] bool CoversSampler(uint64_t address) const {
        return writer && destination.address!=HotBranchAddress && proof.Valid() && !(address & 3u) &&
            destination.bytes >= 16 && address >= destination.address &&
            address - destination.address <= destination.bytes - 16;
    }
    [[nodiscard]] std::span<const ProducerSamplerDomain::Descriptor> SamplerMirror(uint64_t address) {
        if(!CoversSampler(address))return {};
        const auto first=uint32_t((address-destination.address)/4);
        if(auto found=sampler_mirrors.find(first);found!=sampler_mirrors.end())return found->second;
        const auto words=uint32_t(destination.bytes/4);
        if(proof.low==proof.high) {
            ProducerSamplerDomain::Descriptor raw{};
            bool exact=true;
            for(size_t i=0;i<raw.size();++i)
                if(!Word(address+i*4,raw[i])){exact=false;break;}
            if(exact)return sampler_mirrors.emplace(first,ProducerSamplerDomain::Samplers{raw}).first->second;
        }
        const auto& domain=ProducerSamplerDomain::Get(proof.period,first,words);
        if(!source_availability.CoversDomain(domain,ProducerSamplerDomain::Zero))return {};
        auto values=ProducerSamplerDomain::Mirror(std::span(source).first(words),domain);
        return sampler_mirrors.emplace(first,std::move(values)).first->second;
    }
    [[nodiscard]] bool Covers(uint64_t address, uint64_t bytes) const {
        return writer && bytes==4 && !(address&3u) && address>=destination.address &&
            destination.bytes>=4 && address-destination.address<=destination.bytes-4;
    }
    // Scope: the captured 796-word exact producer (descriptor X, R32,
    // formatted loads). The SPIR-V formatted bounds path explicitly returns
    // zero for memory components outside the descriptor. Keep every possible
    // quotient in the original conservative envelope; accept only unanimous
    // actual source / formatted-zero results, never assume a modulo identity.
    [[nodiscard]] bool HotStructuralWord(uint64_t address,uint32_t& value) const {
        if(address!=HotStructuralAddress || destination.address!=0x208880010ull ||
           destination.bytes!=MaxWords*4u || proof.period!=MaxWords ||
           !proof.Valid() || !Covers(address,4))return false;
        const auto lo=ExactModuloCertificate::High(proof.low,HotStructuralIndex);
        const auto hi=ExactModuloCertificate::High(proof.high,HotStructuralIndex);
        if(hi<lo || hi-lo>4)return false;
        bool first=true;uint32_t result=0;
        for(uint64_t q=lo;q<=hi;++q) {
            const auto i=ProducerSamplerDomain::SourceIndex(HotStructuralIndex,proof.period,
                static_cast<uint32_t>(q),MaxWords);
            uint32_t word=0;
            if(i!=ProducerSamplerDomain::Zero) {
                if(!source_availability.Has(i))return false;
                word=source[i];
            }
            if(!first && word!=result)return false;
            result=word;first=false;
        }
        if(first)return false;
        value=result;return true;
    }
    [[nodiscard]] bool Word(uint64_t address,uint32_t& value) const {
        if(!Covers(address,4))return false;
        const auto index=uint32_t((address-destination.address)/4);
        // With a positive period, mulhi(any seed, 0) is exactly zero.
        // The unsigned remainder sequence and both corrections leave zero.
        // This is independent of reciprocal rounding, including period one.
        if(destination.address==HotBranchAddress && destination.bytes==16) {
            if(index!=0 || !source_availability.Has(0))return false;
            value=source[0];return true;
        }
        if(proof.Certifies(index)) {
            const auto input=index%proof.period;
            if(!source_availability.Has(input))return false;
            value=source[input];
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
            if(i>=count || !source_availability.Has(i))return false;
            if(!first && source[i]!=result)return false;
            result=source[i];first=false;
        }
        value=result;
        return !first;
    }
};
class ReadTable {
public:
    [[nodiscard]] bool Active() const {return m_active!=0 || (Common::Post1010::Ds16() && m_measured.Active());}
    [[nodiscard]] const MeasuredProducerWords::Record* FindMeasured(uint64_t shader,uint64_t address,uint64_t bytes) const {
        return m_measured.Find(shader,address,bytes);
    }
    void Invalidate(uint64_t address,uint64_t bytes) {
        if(!Active())return;
        if(Common::Post1010::Ds16())m_measured.Invalidate(address,bytes);
        for(auto& r:m_entries)if(r.writer &&
            (!bytes || bytes>UINT64_MAX-address ||
             (address<r.destination.address+r.destination.bytes && r.destination.address<address+bytes))){
            r.writer=0;--m_active;
        }
    }
    void RetireMirrors(uint64_t address,uint64_t bytes) {
        if(!Active())return;
        if(Common::Post1010::Ds16())m_measured.Invalidate(address,bytes);
        for(auto& r:m_entries)if(r.writer &&
            (!bytes || bytes>UINT64_MAX-address ||
             (address<r.destination.address+r.destination.bytes && r.destination.address<address+bytes)))
            r.mirror.Retire();
    }
    bool Arm(const Shape& shape,std::span<const uint32_t> source,
             std::span<const uint32_t> params,MappingStamp mapping,uint64_t writer,uint64_t unregister_epoch,
             const SourceAvailability& availability = {}, bool canonical_period796 = false) {
        if(shape.Measured()) {
            using namespace MeasuredProducerWords;
            if(!shape.Valid() || source.size()!=Consumers.size() || params.size()!=4 ||
               !mapping.Valid() || !writer || availability.complete)return false;
            Invalidate(shape.destination.address,shape.destination.bytes);
            bool admitted=false;
            for(size_t i=0;i<Targets().size();++i) {
                const auto& t=Targets()[i];
                if(t.base==shape.destination.address && t.words==shape.words &&
                   availability.Has(i) && DirectIndex(t,params[0],params[1]))
                    admitted|=m_measured.Arm(i,t,source[i],writer,mapping.backing,mapping.virtual_mapping);
            }
            return admitted;
        }
        const bool branch=shape.BranchShape();
        if(!shape.Valid() || (shape.words==4 && !branch) || source.size()!=shape.words || params.size()!=4 || !availability.Any() ||
           params[0]!=shape.words || params[1]<(branch?1u:2u) || params[1]>shape.words || !mapping.Valid() || !writer)return false;
        // The existing compiled-variant flag now certifies both explicitly
        // rounded operands (180 and 796) of this full guest instruction stream.
        auto proof=canonical_period796 && shape.words==796 && params[1]==796
            ? ExactModuloCertificate::Canonical796()
            : canonical_period796 && shape.words==180 && params[1]==180
                ? ExactModuloCertificate::Canonical180() : ExactModuloCertificate::Lookup(params[1]);
        if(branch)proof={0,UINT32_MAX,params[1]};
        else if(!proof.Valid())return false;
        Invalidate(shape.destination.address,shape.destination.bytes);
        // Reclaim only records already invalidated by a write or mapping change.
        for (auto& entry : m_entries) {
            if (entry.writer && entry.mapping != mapping) {
                entry.writer = 0;
                --m_active;
            }
        }
        // Reserve the fifth record for the proven four-word branch producer;
        // it must not evict any of the four pre-existing sampler/matrix records.
        auto candidates=branch?std::span<ReadRecord>(m_entries).last(1):std::span<ReadRecord>(m_entries).first(4);
        auto slot = std::ranges::find(candidates, uint64_t{0}, &ReadRecord::writer);
        if (slot == candidates.end()) return false;
        auto& r = *slot;
        ++m_active;
        r.destination=shape.destination;r.mapping=mapping;r.writer=writer;r.unregister_epoch=unregister_epoch;
        r.proof=proof;r.successful_reads=0;r.source_availability=availability;
        r.canonical_identity=ExactProducerMirror::Identity(shape.destination.address,shape.destination.bytes,
            params[1],canonical_period796);
        r.mirror.Reset(r.canonical_identity&&availability.complete);
        std::copy(source.begin(),source.end(),r.source.begin());
        // Only materialize mirrors for actually consumed S# descriptors.
        r.sampler_mirrors.clear();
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
        if(output.empty() || output.size()>MaxOrdinaryRunWords || !record.Covers(address,4) ||
           output.size_bytes()>record.destination.bytes-(address-record.destination.address))return false;
        // One ownership proof for a consecutive run, but exactly the same
        // per-DWORD arithmetic certificate. No partial result on refusal.
        std::array<uint32_t,MaxOrdinaryRunWords> values{};
        for(size_t i=0;i<output.size();++i)
            if(!record.Word(address+4*i,values[i]))return false;
        std::copy_n(values.begin(),output.size(),output.begin());
        if(record.successful_reads!=UINT32_MAX)++record.successful_reads;
        return true;
    }
    [[nodiscard]] ReadRecord* FindSamplerMirror(uint64_t address) {
        if(!Active())return nullptr;
        for(auto& r:m_entries)if(r.CoversSampler(address))return &r;
        return nullptr;
    }
    // Scalar Find deliberately accepts only a DWORD. Mirror lookups must
    // validate the entire contiguous span, including the last DWORD.
    [[nodiscard]] ReadRecord* FindMirrorSpan(uint64_t address,uint64_t bytes) {
        if(!Active() || !bytes || ((address|bytes)&3u))return nullptr;
        for(auto& r:m_entries)if(r.writer && r.mirror.Available() &&
            address>=r.destination.address && bytes<=r.destination.bytes &&
            address-r.destination.address<=r.destination.bytes-bytes)return &r;
        return nullptr;
    }
    [[nodiscard]] ReadRecord* Find(uint64_t address,uint64_t bytes) {
        if(!Active())return nullptr;
        for(auto& r:m_entries)if(r.Covers(address,bytes))return &r;
        return nullptr;
    }
private:
    std::array<ReadRecord,5> m_entries{};
    size_t m_active=0;
    MeasuredProducerWords::Table m_measured;
};
} // namespace Libs::Graphics::ExactSmallProducer
