#pragma once
#include "ExactModuloCertificate.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <span>
#include <tuple>
#include <utility>
#include <vector>
namespace Libs::Graphics::ProducerSamplerDomain {
using Descriptor=std::array<uint32_t,4>;
using IndexTuple=std::array<uint32_t,4>;
using Domain=std::vector<IndexTuple>;
using Samplers=std::vector<Descriptor>;
inline constexpr uint32_t Zero=UINT32_MAX;
inline constexpr uint32_t MaxWords=ExactModuloCertificate::MaxPeriod;
constexpr uint32_t SourceIndex(uint32_t i,uint32_t p,uint32_t q,uint32_t words){
 uint32_t x=i-p*q;if(x>=p)x-=p;if(x>=p)x-=p;
 const uint32_t word=(x*4u)/4u;return word<words?word:Zero;
}
template<std::size_t Width>
using RecordDomain = std::vector<std::array<uint32_t, Width>>;

struct LiveTable {
    uint64_t address = 0;
    uint64_t writer = 0;
    uint32_t words = 0;

    [[nodiscard]] bool Contains(uint64_t from, uint64_t bytes) const {
        const uint64_t size = uint64_t{words} * sizeof(uint32_t);
        return address && writer && bytes && from >= address && bytes <= size &&
               from - address <= size - bytes;
    }
    bool operator==(const LiveTable&) const = default;
};
using LiveTableRanges = std::array<LiveTable, 4>;

// Partition at 32 lanes, conservatively covering wave32 and wave64.
// Within a partition the correction is shared, while the reciprocal seeds
// of individual lanes may differ. Keep each S# or T# as one joint record.
template<std::size_t Width = 4>
RecordDomain<Width> BuildIndexDomain(uint32_t period, uint32_t first, uint32_t words) {
    static_assert(Width == 4 || Width == 8);
    using namespace ExactModuloCertificate;
    if (period < 2 || period > words || words > MaxWords || first > words ||
        words - first < Width) return {};
    const auto seeds = BoundSeeds(period);
    if (!seeds.valid) return {};

    std::vector<uint32_t> corrections;
    for (uint64_t seed = seeds.low; seed <= seeds.high; ++seed) {
        corrections.push_back(High(uint32_t(0u - period) * uint32_t(seed), uint32_t(seed)));
    }
    const auto unique = [](auto& values) {
        std::ranges::sort(values);
        values.erase(std::unique(values.begin(), values.end()), values.end());
    };
    unique(corrections);
    RecordDomain<Width> combined(1);
    combined.front().fill(Zero);
    for (uint32_t start = 0; start < Width;) {
        const auto end = std::min(uint32_t(Width), start + 32u - (first + start) % 32u);
        RecordDomain<Width> group;
        for (auto correction: corrections) {
            std::array<std::vector<uint32_t>, Width> choices;
            const uint64_t low = uint64_t{seeds.low} + correction;
            const uint64_t high = uint64_t{seeds.high} + correction;
            const auto collect = [&](uint32_t begin, uint32_t finish) {
                for (uint32_t lane = start; lane < end; ++lane) {
                    const auto last = High(finish, first + lane);
                    for (uint64_t quotient = High(begin, first + lane); quotient <= last; ++quotient)
                        choices[lane].push_back(SourceIndex(first + lane, period, uint32_t(quotient), words));
                }
            };
            collect(uint32_t(low), (low >> 32) == (high >> 32) ? uint32_t(high) : UINT32_MAX);
            if ((low >> 32) != (high >> 32)) collect(0, uint32_t(high));
            RecordDomain<Width> partial(1);
            partial.front().fill(Zero);
            for (uint32_t lane = start; lane < end; ++lane) {
                unique(choices[lane]);
                RecordDomain<Width> next;
                for (auto tuple: partial) {
                    for (auto index: choices[lane]) {
                        tuple[lane] = index;
                        next.push_back(tuple);
                    }
                }
                partial = std::move(next);
            }
            group.insert(group.end(), partial.begin(), partial.end());
        }
        unique(group);
        RecordDomain<Width> next;
        for (auto prefix: combined) {
            for (const auto& suffix: group) {
                std::copy(suffix.begin() + start, suffix.begin() + end, prefix.begin() + start);
                next.push_back(prefix);
            }
        }
        combined = std::move(next);
        start = end;
    }
    unique(combined);
    return combined;
}
// Lazily cache immutable index domains, not guest descriptor values.
inline const Domain& Get(uint32_t p,uint32_t first,uint32_t words){
 static const Domain empty;if(p<2||p>words||words>MaxWords||first>words||words-first<4)return empty;
 static std::map<std::tuple<uint32_t,uint32_t,uint32_t>,Domain> domains;static std::mutex mutex;
 const auto key=std::tuple{words,p,first};std::lock_guard lock(mutex);
 if(const auto it=domains.find(key);it!=domains.end())return it->second;
 return domains.emplace(key,BuildIndexDomain(p,first,words)).first->second;
}
template<std::size_t Width>
RecordDomain<Width> Mirror(std::span<const uint32_t> source, const RecordDomain<Width>& domain) {
    RecordDomain<Width> result;
    result.reserve(domain.size());
    for (const auto& tuple: domain) {
        std::array<uint32_t, Width> raw {};
        for (std::size_t word = 0; word < Width; ++word) {
            if (tuple[word] == Zero) continue;
            if (tuple[word] >= source.size()) return {};
            raw[word] = source[tuple[word]];
        }
        result.push_back(raw);
    }
    std::ranges::sort(result);
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

inline bool NullOrUnique(std::span<const uint32_t> source, const Domain& domain, Descriptor& result) {
 Descriptor non_null{};
 bool has_null = false;
 for (const auto& tuple: domain) {
  Descriptor raw{};
  for (size_t i = 0; i < raw.size(); ++i) {
   if (tuple[i] == Zero) continue;
   if (tuple[i] >= source.size()) return false;
   raw[i] = source[tuple[i]];
  }
  if (raw == Descriptor{}) {
   has_null = true;
  } else if (non_null == Descriptor{} || non_null == raw) {
   non_null = raw;
  } else {
   return false;
  }
 }
 if (!has_null || non_null == Descriptor{}) return false;
 result = non_null;
 return true;
}
inline uint32_t Find(std::span<const Descriptor> table,const Descriptor& raw){const auto it=std::ranges::lower_bound(table,raw);return it!=table.end()&&*it==raw?static_cast<uint32_t>(it-table.begin()):UINT32_MAX;}
}
