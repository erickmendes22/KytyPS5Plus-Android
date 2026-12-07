#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <string_view>

namespace Loader::AstroPatchIdentity {
// Publish only a successfully byte-checked non-tiled write, not a preset name.
inline std::atomic_bool non_tiled_applied{false};
inline bool NonTiledApplied() noexcept {
    return non_tiled_applied.load(std::memory_order_acquire);
}
inline void ResetNonTiled() noexcept {
    non_tiled_applied.store(false, std::memory_order_release);
}
template<class Writes>
bool ContainsNonTiled(std::string_view title, std::string_view version, const Writes& writes) {
    constexpr std::array<uint8_t,21> off{0x45,0x84,0xf6,0x0f,0x84,0xed,0x08,0x00,0x00,0x45,0x31,0xf6,0x4c,0x8d,0x3d,0xea,0x78,0xa4,0x01,0x41,0xb4};
    constexpr std::array<uint8_t,21> on {0x45,0x84,0xf6,0xe9,0xee,0x08,0x00,0x00,0x90,0x45,0x31,0xf6,0x4c,0x8d,0x3d,0xea,0x78,0xa4,0x01,0x41,0xb4};
    // The final immediate byte (0x30) is part of the checked write too.
    if (title != "PPSA21564" || version != "01.007.000") return false;
    for (const auto& w : writes) {
        if (w.source_address == 0x73eb993 && w.off.size() == off.size()+1 && w.on.size() == on.size()+1 &&
            std::equal(off.begin(),off.end(),w.off.begin()) && std::equal(on.begin(),on.end(),w.on.begin()) &&
            w.off.back() == 0x30 && w.on.back() == 0x30) return true;
    }
    return false;
}
// Identity of the enabled, byte-checked writes. Do not include relocated
// host addresses or the mutable combined-game-patch.json pathname.
template<class Writes>
uint64_t Fingerprint(const Writes& writes) {
    uint64_t hash = 14695981039346656037ull;
    const auto byte = [&](uint8_t v) { hash = (hash ^ v) * 1099511628211ull; };
    const auto word = [&](uint64_t v) {
        for (unsigned i = 0; i < 8; ++i) byte(static_cast<uint8_t>(v >> (8u * i)));
    };
    word(writes.size());
    for (const auto& write : writes) {
        word(write.source_address);
        word(write.off.size());
        for (const auto v : write.off) byte(v);
        word(write.on.size());
        for (const auto v : write.on) byte(v);
    }
    return hash;
}
} // namespace Loader::AstroPatchIdentity
