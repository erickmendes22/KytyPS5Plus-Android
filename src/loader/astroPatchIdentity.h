#pragma once
#include <cstdint>

namespace Loader::AstroPatchIdentity {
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
