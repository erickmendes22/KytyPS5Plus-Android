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
// Preserve the established 180-word recovery, and extend to all lanes of
// both observed tables. No callback may wait or publish. Bound the work on
// a failed whole-span copy; never claim a word from a failed callback.
template<class Read>
bool CaptureSparseTable(std::span<uint32_t> source, SourceAvailability& availability, Read&& read) {
    if(source.size()!=180 && source.size()!=796)return false;
    constexpr unsigned Budget=64;
    unsigned attempts=0;
    if(source.size()==180) {
        CaptureSparse180(source,availability,[&](size_t first,std::span<uint32_t> out) {
            ++attempts;return read(first,out);
        });
        if(availability.complete)return true;
    } else {
        availability={};availability.complete=false;
    }
    const auto capture=[&](size_t first,size_t count) {
        if(attempts>=Budget || !count || count>32 || first+count>source.size())return false;
        std::array<uint32_t,32> scratch{};
        ++attempts;
        if(!read(first,std::span(scratch).first(count)))return false;
        std::copy_n(scratch.begin(),count,source.begin()+first);
        for(size_t i=first;i<first+count;++i)availability.known.set(i);
        return true;
    };
    const auto covered=[&](size_t first,size_t count) {
        for(size_t i=first;i<first+count;++i)if(!availability.Has(i))return false;
        return true;
    };
    // Measured output indices, plus existing sampler/descriptor words.
    // Capture all chunks as well; these indices only determine priority.
    if(source.size()==796) {
        for(size_t i:{768u,608u,180u,24u})capture(i,1);
    } else {
        for(size_t i:{156u,72u,80u,168u})
            if(!availability.Has(i))capture(i,1);
    }
    // The 180-word pass has already tried every 16-word block.
    // Do not repeat broader reads of those failed blocks.
    if(source.size()==796) {
        for(size_t first=0;first<source.size();first+=32) {
            const auto count=std::min(size_t{32},source.size()-first);
            if(!covered(first,count))capture(first,count);
        }
    }
    // Refine isolated holes without walking every word of an entirely
    // inaccessible input. A partial version can still serve any proven lane.
    if(availability.Any()) {
        for(size_t chunk:{16u,8u,4u,2u,1u}) {
            if(source.size()==180 && chunk==16)continue;
            for(size_t first=0;first<source.size() && attempts<Budget;first+=chunk) {
                const auto count=std::min(chunk,source.size()-first);
                if(!covered(first,count))capture(first,count);
            }
        }
    }
    availability.complete=availability.known.count()==source.size();
    return availability.Any();
}
} // namespace Libs::Graphics::ExactSmallProducer
