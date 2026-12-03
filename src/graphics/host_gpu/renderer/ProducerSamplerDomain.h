#pragma once
#include "ExactModuloCertificate.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <mutex>
#include <span>
#include <tuple>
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
// If a descriptor crosses that boundary, combine independent domains.
inline Domain BuildIndexDomain(uint32_t p,uint32_t first,uint32_t words){
 using namespace ExactModuloCertificate;
 if(p<2||p>words||words>MaxWords||first>words||words-first<4)return {};
 const auto seeds=BoundSeeds(p);if(!seeds.valid)return {};
 std::vector<uint32_t> corrections;
 for(uint64_t s=seeds.low;s<=seeds.high;++s)corrections.push_back(High(uint32_t(0u-p)*uint32_t(s),uint32_t(s)));
 std::ranges::sort(corrections);corrections.erase(std::unique(corrections.begin(),corrections.end()),corrections.end());
 Domain combined(1);combined.front().fill(Zero);
 for(uint32_t start=0;start<4;){
  const uint32_t end=std::min(4u,start+32u-(first+start)%32u);Domain group;
  for(auto correction:corrections){
   std::array<std::vector<uint32_t>,4> choices;
   const uint64_t begin=uint64_t{seeds.low}+correction,finish=uint64_t{seeds.high}+correction;
   const auto collect=[&](uint32_t lo,uint32_t hi){for(uint32_t w=start;w<end;++w){const auto qlo=High(lo,first+w),qhi=High(hi,first+w);for(uint64_t q=qlo;q<=qhi;++q)choices[w].push_back(SourceIndex(first+w,p,uint32_t(q),words));}};
   if((begin>>32)==(finish>>32))collect(uint32_t(begin),uint32_t(finish));else{collect(uint32_t(begin),UINT32_MAX);collect(0,uint32_t(finish));}
   Domain partial(1);partial.front().fill(Zero);
   for(uint32_t w=start;w<end;++w){auto& c=choices[w];std::ranges::sort(c);c.erase(std::unique(c.begin(),c.end()),c.end());Domain next;for(auto t:partial)for(auto idx:c){t[w]=idx;next.push_back(t);}partial=std::move(next);}
   group.insert(group.end(),partial.begin(),partial.end());
  }
  std::ranges::sort(group);group.erase(std::unique(group.begin(),group.end()),group.end());
  Domain next;for(auto prefix:combined)for(const auto& suffix:group){for(uint32_t w=start;w<end;++w)prefix[w]=suffix[w];next.push_back(prefix);}combined=std::move(next);start=end;
 }
 std::ranges::sort(combined);combined.erase(std::unique(combined.begin(),combined.end()),combined.end());return combined;
}
// Lazily cache immutable index domains, not guest descriptor values.
inline const Domain& Get(uint32_t p,uint32_t first,uint32_t words){
 static const Domain empty;if(p<2||p>words||words>MaxWords||first>words||words-first<4)return empty;
 static std::map<std::tuple<uint32_t,uint32_t,uint32_t>,Domain> domains;static std::mutex mutex;
 const auto key=std::tuple{words,p,first};std::lock_guard lock(mutex);
 if(const auto it=domains.find(key);it!=domains.end())return it->second;
 return domains.emplace(key,BuildIndexDomain(p,first,words)).first->second;
}
inline Samplers Mirror(std::span<const uint32_t> source,const Domain& domain){
 Samplers result;result.reserve(domain.size());for(const auto& t:domain){Descriptor raw{};for(uint32_t w=0;w<4;++w){if(t[w]==Zero)continue;if(t[w]>=source.size())return {};raw[w]=source[t[w]];}result.push_back(raw);}std::ranges::sort(result);result.erase(std::unique(result.begin(),result.end()),result.end());return result;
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
