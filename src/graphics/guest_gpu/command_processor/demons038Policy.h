#pragma once
#include <cstdint>
#include <limits>

namespace Libs::Graphics::Demons038 {
constexpr uint32_t HistoricalIndexCapacity = 22020096u;
constexpr uint64_t HistoricalIndexBytes = uint64_t{HistoricalIndexCapacity} * 4;
constexpr uint32_t MaxChildren = 8;

// Only a fixed-size indexed batch with no CPU-visible dynamic SGPR output.
// The subdraw number itself is known exactly from packet order.
constexpr bool SplitEligible(bool serial, bool indexed, bool fixed_count,
                             uint32_t count, uint32_t stride, uint32_t offset,
                             bool no_dynamic_registers, bool static_subdraw_valid,
                             bool marker_unknown) {
    return serial && indexed && fixed_count && count > 0 && count <= MaxChildren &&
           stride == 20 && no_dynamic_registers && static_subdraw_valid && marker_unknown &&
           uint64_t{offset} + uint64_t{count - 1} * stride <= std::numeric_limits<uint32_t>::max();
}
constexpr bool LargeIndexEligible(bool scoped, uint32_t index_capacity, uint64_t bytes,
                                  bool fully_mapped, bool already_preserved) {
    return scoped && index_capacity == HistoricalIndexCapacity && bytes == HistoricalIndexBytes &&
           fully_mapped && already_preserved;
}
// A bounded historical index range can also use authoritative CPU backing.
constexpr bool LargeIndexBackingEligible(bool preserved, bool dirty, bool pending,
                                         bool priority, bool image) {
    return !pending && !priority && !image && (preserved || !dirty);
}
} // namespace Libs::Graphics::Demons038
