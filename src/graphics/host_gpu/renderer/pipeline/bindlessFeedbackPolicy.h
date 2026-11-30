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
[[nodiscard]] constexpr uint32_t BindlessInitialEntries(uint32_t count,bool compact) {
    return std::max(count,compact ? 16u : (1u<<14u));
}
}
