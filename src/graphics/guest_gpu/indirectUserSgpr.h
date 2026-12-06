#pragma once
#include <algorithm>
#include <cstdint>

namespace Libs::Graphics::HW {
// Only an uninterrupted run within a known SGPR bank can use the bulk path.
// The next different register/sentinel is left to the original dispatcher.
inline uint32_t IndirectUserSgprRunLength(const uint32_t* pairs, uint32_t remaining,
                                          uint32_t offset, uint32_t bank_end,
                                          uint32_t selector_mask) {
    if (!remaining || offset > bank_end) return 0;
    uint32_t n = 1;
    const uint32_t limit = std::min(remaining, bank_end - offset + 1u);
    while (n < limit && (pairs[2u*n] & ~selector_mask) == offset+n) ++n;
    return n;
}

// Unlike SET_SH_REG, SET_SH_REG_INDIRECT consumes the marker after the FIRST
// individual register. Subsequent values must have Unknown, not first_marker.
// The caller already read pair[1]; avoid reading it again.
template<typename Info, typename Marker>
inline void WriteIndirectUserSgprRun(Info& info, uint32_t slot, uint32_t count,
                                     uint32_t first_value, const uint32_t* pairs,
                                     Marker first_marker, Marker unknown) {
    if (!count) return;
    info.value[slot] = first_value;
    info.type[slot] = first_marker;
    for (uint32_t i=1; i<count; ++i) info.value[slot+i] = pairs[2u*i+1u];
    std::fill_n(info.type+slot+1u, count-1u, unknown);
    info.count = std::max(info.count, slot+count);
}
} // namespace Libs::Graphics::HW
