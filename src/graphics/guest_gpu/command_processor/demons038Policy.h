#pragma once
#include <cstdint>
#include <limits>

namespace Libs::Graphics::Demons038 {
constexpr uint32_t HistoricalIndexCapacity = 22020096u;
constexpr uint64_t HistoricalIndexBytes = uint64_t{HistoricalIndexCapacity} * 4;
constexpr uint32_t MaxChildren = 8;
constexpr uint32_t NoRegister = 0x280u;
constexpr uint32_t ObservedInstanceRegister = 0x8eu;
// Exact packet shape from #1003; other dynamic destinations stay on CPU.
constexpr bool ObservedInstanceShape(bool indexed, bool fixed_count, uint32_t count,
    uint32_t stride, uint32_t capacity, uint32_t index_type, uint32_t vertex_reg,
    uint32_t instance_reg, uint32_t first_reg, uint32_t subdraw_reg) {
    return indexed && fixed_count && count == 3 && stride == 20 &&
           capacity == HistoricalIndexCapacity && index_type == 1 &&
           vertex_reg == NoRegister && instance_reg == ObservedInstanceRegister &&
           first_reg == NoRegister && subdraw_reg == NoRegister;
}
constexpr bool ChildMayUseGpu(bool preserved, bool dirty_count, bool priority,
                              bool instance_required, bool exact_instance) {
    return preserved && dirty_count && !priority && (!instance_required || exact_instance);
}
// Only a successful exact read can replace the old staging zero. The native
// indirect prologue still receives the original instance SGPR destination.
constexpr uint32_t InitialOffset(uint32_t location, uint32_t instance_reg,
                                 const uint32_t* proven_instance) {
    return proven_instance && location == instance_reg ? *proven_instance : 0u;
}

// Only a fixed-size indexed batch with no CPU-visible dynamic SGPR output,
// or the observed instance-only shape with a separate per-child exact proof.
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
