#pragma once
#include <algorithm>
#include <cstdint>
namespace Libs::Graphics {
// Feedback belongs to the recorded region and the descriptor counts that
// actually existed when the GPU copy was recorded, not padded capacity.
struct BindlessFeedbackWindow {
    uint32_t pending_keys=0, snapshot_keys=0, snapshot_region=0;
    constexpr void Observe(uint32_t count) { pending_keys=std::max(pending_keys,count); }
    constexpr void Moved() { pending_keys=0; }
    constexpr void Record(uint32_t region) {
        snapshot_region=region; snapshot_keys=pending_keys; pending_keys=0;
    }
    [[nodiscard]] constexpr uint32_t SnapshotLimit(uint32_t region,uint32_t capacity) const {
        return region==snapshot_region ? std::min(snapshot_keys,capacity) : 0;
    }
    [[nodiscard]] constexpr uint32_t LiveLimit(uint32_t region,uint32_t capacity) const {
        return std::max(std::min(pending_keys,capacity),SnapshotLimit(region,capacity));
    }
};
// Partition a newly allocated region into disjoint same-value runs. The
// queue recorder uses one fill per run and never overwrites an earlier run.
template<class ValueAt,class Emit>
constexpr void ForEachBindlessRun(uint32_t count,ValueAt value_at,Emit emit) {
    for(uint32_t first=0;first<count;) {
        const uint32_t value=value_at(first);
        uint32_t end=first+1u;
        while(end<count && value_at(end)==value) ++end;
        emit(first,end-first,value);
        first=end;
    }
}
[[nodiscard]] constexpr uint32_t BindlessInitialEntries(uint32_t count,bool compact) {
    return std::max(count,compact ? 16u : (1u<<14u));
}
}
