#pragma once
#include <cstdint>
#include <string_view>

namespace Libs::Graphics::AstroDriverRecovery {
// Preserve the measured GameHub startup fallback. On the measured Qualcomm
// binary, bypass the three native mesh variants seen before DEVICE_LOST.
// This is a compatibility candidate, not proof of the failing GPU command.
constexpr bool PreferEmulated(bool astro, bool automatic, std::string_view driver,
                              uint64_t shader, uint64_t threads, uint32_t wave,
                              uint32_t host, uint32_t passes, uint32_t max_vertices,
                              uint32_t max_primitives, bool compute_fits) {
    if (!astro || !automatic || !compute_fits) return false;
    if (driver=="custom-fnv64:1d6856d878bbf55d:d9ce60")
        return shader==0xb03c8ebafcaca8b9ull && threads==256 && wave==64 && host==64 &&
               passes==1 && max_vertices==216 && max_primitives==210;
    if (driver=="custom-fnv64:077db5d9fc02ac2f:66b870")
        return shader==0xb03c8ebafcaca8b9ull || shader==0x70a39b35346a6a4cull ||
               shader==0x813fb24fd0290127ull;
    return false;
}
}
