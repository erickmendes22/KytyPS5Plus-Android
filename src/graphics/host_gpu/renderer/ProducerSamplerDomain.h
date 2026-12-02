#pragma once
#include "ExactModuloCertificate.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace Libs::Graphics::ProducerSamplerDomain {
// A descriptor is four *complete* DWORDs. No filter/clamp masks, guessed
// values, or default sampler are permitted in this mapping.
using Descriptor = std::array<uint32_t, 4>;
using IndexTuple = std::array<uint32_t, 4>;
using Domain = std::vector<IndexTuple>;
using Samplers = std::vector<Descriptor>;
inline constexpr uint32_t Zero = UINT32_MAX;
inline constexpr uint32_t Words = 180;
inline constexpr std::array<uint32_t, 2> SamplerOffsets{40, 48};

// The proven source V# is stride four, 32-bit identity X, with no swizzle or
// added lane ID. Native formatted loads use wrapped byte addressing, check
// the entire payload, and return zero outside the descriptor range.
// The host binding prefix cannot wrap an out-of-range address into a valid
// prefix: ByteAddress explicitly detects that overflow.
constexpr uint32_t SourceIndex(uint32_t index, uint32_t period, uint32_t quotient,
                               uint32_t source_words) {
    uint32_t x = index - period * quotient;
    if (x >= period) x -= period;
    if (x >= period) x -= period;
    const auto word = (x * 4u) / 4u;
    return word < source_words ? word : Zero;
}

// The four destination DWORDs share the scalar correction from READFIRSTLANE
// (they lie in the same aligned 64-lane workgroup), but the lane reciprocals
// need not be bitwise equal. Preserve that correlation instead of expanding
// the scalar correction into one large independent interval for each word.
// Split a wrapped interval rather than replacing it by [0, UINT32_MAX].
inline Domain BuildIndexDomain(uint32_t period, uint32_t first, uint32_t source_words) {
    using namespace ExactModuloCertificate;
    if (period < 2 || period > source_words || source_words > MaxPeriod ||
        first > source_words || source_words - first < 4 || first / 64 != (first + 3) / 64)
        return {};
    const auto seeds = BoundSeeds(period);
    if (!seeds.valid) return {};
    std::vector<uint32_t> corrections;
    corrections.reserve(uint64_t{seeds.high} - seeds.low + 1);
    for (uint64_t seed = seeds.low; seed <= seeds.high; ++seed)
        corrections.push_back(High(uint32_t(0u - period) * uint32_t(seed), uint32_t(seed)));
    std::ranges::sort(corrections);
    corrections.erase(std::unique(corrections.begin(), corrections.end()), corrections.end());
    Domain domain;
    for (const auto correction : corrections) {
        std::array<std::vector<uint32_t>, 4> choices;
        const uint64_t begin = uint64_t{seeds.low} + correction;
        const uint64_t end = uint64_t{seeds.high} + correction;
        const auto collect = [&](uint32_t lo, uint32_t hi) {
            for (uint32_t w = 0; w < 4; ++w) {
                const uint32_t index = first + w;
                const auto qlo = High(lo, index), qhi = High(hi, index);
                for (uint64_t q = qlo; q <= qhi; ++q) {
                    const auto value = SourceIndex(index, period, uint32_t(q), source_words);
                    auto& list = choices[w];
                    if (std::ranges::find(list, value) == list.end()) list.push_back(value);
                }
            }
        };
        if (begin >> 32 == end >> 32) collect(uint32_t(begin), uint32_t(end));
        else {
            collect(uint32_t(begin), UINT32_MAX);
            collect(0, uint32_t(end));
        }
        for (auto a : choices[0]) for (auto b : choices[1])
        for (auto c : choices[2]) for (auto d : choices[3]) {
            const IndexTuple tuple{a,b,c,d};
            if (std::ranges::find(domain, tuple) == domain.end()) domain.push_back(tuple);
        }
    }
    std::ranges::sort(domain);
    return domain;
}

// Immutable structure: a domain is computed once per real producer period,
// never once per draw or once per descriptor word. Values are *always* from
// the current bound source snapshot. No stale descriptor values are cached.
inline const Domain& Get(uint32_t period, uint32_t first) {
    static const Domain empty;
    if (period < 2 || period > Words) return empty;
    const auto offset = std::ranges::find(SamplerOffsets, first);
    if (offset == SamplerOffsets.end()) return empty;
    static const auto domains = [] {
        std::array<std::array<Domain, Words + 1>, SamplerOffsets.size()> table;
        for (size_t i = 0; i < SamplerOffsets.size(); ++i)
            for (uint32_t p = 2; p <= Words; ++p)
                table[i][p] = BuildIndexDomain(p, SamplerOffsets[i], Words);
        return table;
    }();
    return domains[static_cast<size_t>(offset - SamplerOffsets.begin())][period];
}

inline Samplers Mirror(std::span<const uint32_t> source, const Domain& domain) {
    Samplers result;
    result.reserve(domain.size());
    for (const auto& tuple : domain) {
        Descriptor raw{};
        for (uint32_t i = 0; i < 4; ++i) {
            if (tuple[i] == Zero) continue;
            if (tuple[i] >= source.size()) return {};
            raw[i] = source[tuple[i]];
        }
        if (std::ranges::find(result, raw) == result.end()) result.push_back(raw);
    }
    // Stable ordinal assignment allows an unchanged pipeline permutation to
    // consume a new table. Raw values, not a lossy hash, define identity.
    std::ranges::sort(result);
    return result;
}

inline uint32_t Find(std::span<const Descriptor> table, const Descriptor& raw) {
    const auto it = std::ranges::find(table, raw);
    return it == table.end() ? UINT32_MAX : static_cast<uint32_t>(it - table.begin());
}
} // namespace Libs::Graphics::ProducerSamplerDomain
