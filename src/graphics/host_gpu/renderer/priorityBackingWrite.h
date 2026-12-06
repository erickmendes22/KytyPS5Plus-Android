#pragma once
#include <cstdint>
namespace Libs::Graphics::PriorityBackingWrite {
// Half-open, folded ranges. Empty ranges are notifications. Unknown
// publications are represented by [0, UINT64_MAX), never by an empty range.
constexpr bool Overlaps(uint64_t begin, uint64_t end, uint64_t write_begin, uint64_t write_end) {
    return write_begin < write_end && write_begin < end && begin < write_end;
}
} // namespace Libs::Graphics::PriorityBackingWrite
