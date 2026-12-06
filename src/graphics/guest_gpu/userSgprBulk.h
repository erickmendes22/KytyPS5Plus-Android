#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace Libs::Graphics::HW {
// The packet supplies a single marker for every written SGPR. Preserve the
// original max-written-count semantics, including an empty clipped write.
template <typename Info, typename Marker>
inline void WriteUserSgprRun(Info& info, uint32_t slot, uint32_t count,
                             const uint32_t* values, Marker marker) {
    if (count == 0) return;
    if (count == 1) {
        info.value[slot] = values[0];
        info.type[slot] = marker;
    } else {
        std::memmove(info.value + slot, values, count * sizeof(uint32_t));
        std::fill_n(info.type + slot, count, marker);
    }
    info.count = std::max(info.count, slot + count);
}
} // namespace Libs::Graphics::HW
