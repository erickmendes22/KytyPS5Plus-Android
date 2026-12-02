#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace Common::BoundedBitRange {
// Query only words intersecting [start,end). No temporary bitmap, no search
// for the end of a run outside the requested interval.
constexpr uint64_t LowMask(size_t bits) {
    return bits == 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1;
}
template<size_t Words>
[[nodiscard]] constexpr bool Any(const std::array<uint64_t,Words>& data, size_t start, size_t end) {
    if (start >= end || end > Words*64) return false;
    const auto first = start/64, last = (end-1)/64;
    const auto lo = ~uint64_t{0} << (start%64), hi = LowMask((end-1)%64+1);
    if (first == last) return (data[first] & lo & hi) != 0;
    if (data[first] & lo) return true;
    for (auto i = first+1; i < last; ++i) if (data[i]) return true;
    return (data[last] & hi) != 0;
}
// Update the bits and report a real transition in one pass. The caller holds
// the existing region lock; skipping protection work on no-op transitions
// preserves the page watch counts and protection invariant.
template<bool Set, size_t Words>
[[nodiscard]] constexpr bool Assign(std::array<uint64_t,Words>& data, size_t start, size_t end) {
    if (start >= end || end > Words*64) return false;
    const auto first = start/64, last = (end-1)/64;
    const auto lo = ~uint64_t{0} << (start%64), hi = LowMask((end-1)%64+1);
    const auto change = [&](size_t i, uint64_t mask) {
        const auto old = data[i];
        const auto next = Set ? old|mask : old&~mask;
        data[i] = next;
        return old ^ next;
    };
    if (first == last) return change(first, lo&hi) != 0;
    auto changed = change(first,lo);
    for (auto i=first+1;i<last;++i) changed |= change(i,~uint64_t{0});
    return (changed | change(last,hi)) != 0;
}
} // namespace Common::BoundedBitRange
