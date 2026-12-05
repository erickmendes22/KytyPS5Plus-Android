#pragma once
#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <span>

namespace Libs::Graphics::ExactSmallProducer {
// A missing source word is not a guest zero. Only a successful copy of
// the actual bound producer input may set its availability bit.
struct SourceAvailability {
    static constexpr size_t Capacity = 796;
    bool complete = true;
    std::bitset<Capacity> known{};
    [[nodiscard]] bool Has(size_t i) const {
        return i < Capacity && (complete || known[i]);
    }
    [[nodiscard]] bool Any() const { return complete || known.any(); }
    template<class Domain>
    [[nodiscard]] bool CoversDomain(const Domain& domain, uint32_t zero) const {
        if (domain.empty()) return false;
        if (complete) return true;
        for (const auto& tuple : domain)
            for (auto i : tuple)
                if (i != zero && !Has(i)) return false;
        return true;
    }
};

// Bounded salvage of the measured 180-word table. Each chunk uses the
// original non-waiting, bound-input proof. If a chunk fails, the measured
// sampler blocks can still be certified individually. Capture no stale
// bytes from refused chunks and do not publish or submit GPU work here.
template<class Read>
bool CaptureSparse180(std::span<uint32_t> source, SourceAvailability& availability, Read&& read) {
    if (source.size() != 180) return false;
    availability = {};
    availability.complete = false;
    const auto capture = [&](size_t first, size_t count) {
        std::array<uint32_t, 16> scratch{};
        if (!read(first, std::span(scratch).first(count))) return;
        std::copy_n(scratch.begin(), count, source.begin() + first);
        for (size_t i = first; i < first + count; ++i) availability.known.set(i);
    };
    for (size_t first = 0; first < source.size(); first += 16)
        capture(first, std::min(size_t{16}, source.size() - first));
    // Current and previously measured 0x15/0x2D descriptor offsets.
    for (size_t first : {40u, 48u, 80u, 84u, 168u}) {
        bool covered = true;
        for (size_t i = first; i < first + 4; ++i) covered &= availability.Has(i);
        if (!covered) capture(first, 4);
    }
    availability.complete = availability.known.count() == source.size();
    return availability.Any();
}
// The whole input is tried first by the caller. If it is not authoritative,
// keep the measured scalar readers and established 180-word recovery only.
// Never scan hundreds of failed subranges on the critical PM4 thread.
template<class Read>
bool CaptureSparseTable(std::span<uint32_t> source, SourceAvailability& availability, Read&& read) {
    if(source.size()!=180 && source.size()!=796)return false;
    if(source.size()==180) {
        CaptureSparse180(source,availability,read);
        if(availability.complete)return true;
    } else {
        availability={};availability.complete=false;
    }
    const auto capture=[&](size_t first) {
        if(availability.Has(first))return;
        uint32_t word=0;
        if(!read(first,std::span(&word,1)))return;
        source[first]=word;availability.known.set(first);
    };
    if(source.size()==796) {
        // Structural 0x15 readers and the newly measured 0x16 scalar.
        for(size_t i:{768u,608u,48u,180u,24u})capture(i);
    } else {
        for(size_t i:{48u,156u,72u,80u,168u})capture(i);
    }
    availability.complete=availability.known.count()==source.size();
    return availability.Any();
}
} // namespace Libs::Graphics::ExactSmallProducer
