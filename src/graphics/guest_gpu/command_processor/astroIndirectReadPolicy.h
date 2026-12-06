#pragma once
#include <cstdint>

namespace Libs::Graphics::AstroIndirectReadPolicy {
// Only the actual 32-bit count or the 4/5-dword indirect argument records.
constexpr bool Range(uint64_t address, uint64_t size) {
    return (size == 4 || size == 16 || size == 20) && !(address & 3u) &&
           address <= UINT64_MAX - size && size <= 4096u - (address & 4095u);
}
constexpr bool CanCopy(bool page_dirty, bool exact_dirty, bool pending,
                       bool image_overlap, bool priority_write) {
    return page_dirty && !exact_dirty && !pending && !image_overlap && !priority_write;
}
constexpr bool Stable(uint64_t dirty_before, uint64_t dirty_after,
                      uint64_t image_before, uint64_t image_after,
                      uint64_t backing_before, uint64_t backing_after,
                      uint64_t virtual_before, uint64_t virtual_after) {
    return dirty_before == dirty_after && image_before == image_after &&
           backing_before != 0 && backing_before == backing_after &&
           virtual_before != 0 && virtual_before == virtual_after;
}
}
