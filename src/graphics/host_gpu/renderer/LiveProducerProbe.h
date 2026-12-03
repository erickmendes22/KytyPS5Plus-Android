#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace Libs::Graphics::ProducerSamplerDomain {
// Metadata only. A rejected owner proof is cached only within a pure walk.
template<class Table, std::size_t N>
struct LiveProducerProbe {
    std::array<Table, N> ranges{};
    std::array<std::array<uint64_t, 2>, N> refused_guest_bases{};
    bool indexed = false;

    template<class Fold>
    static bool Intersects(const std::array<Table, N>& ranges, uint64_t address,
                           uint64_t bytes, Fold fold) {
        uint64_t folded = 0;
        if (!bytes || !fold(address, bytes, &folded)) return false;
        for (const auto& range : ranges) {
            if (!range.address || !range.writer || !range.words) continue;
            const uint64_t size = uint64_t{range.words} * sizeof(uint32_t);
            if (folded >= range.address ? folded - range.address < size
                                        : range.address - folded < bytes) return true;
        }
        return false;
    }

    template<class Fold, class Get>
    bool Lookup(uint64_t address, uint64_t bytes, Table& out, Fold fold, Get get) {
        if (!get || !bytes || ((address | bytes) & 3u)) return false;
        if (!indexed) return get(address, bytes, out);
        uint64_t folded = 0;
        if (!fold(address, bytes, &folded)) return false;
        for (std::size_t i = 0; i < N; ++i) {
            const auto& range = ranges[i];
            if (!range.Contains(folded, bytes)) continue;
            const auto offset = folded - range.address;
            if (offset > address) return false;
            const auto guest_base = address - offset;
            auto& rejected = refused_guest_bases[i];
            if (guest_base && (rejected[0] == guest_base || rejected[1] == guest_base)) return false;
            // The callback certifies the entire range, even for a single word.
            if (!get(guest_base, sizeof(uint32_t), out) || !out.Contains(address, bytes) ||
                out.address != guest_base || out.writer != range.writer || out.words != range.words) {
                if (guest_base) {
                    if (!rejected[0]) rejected[0] = guest_base;
                    else if (!rejected[1]) rejected[1] = guest_base;
                }
                return false;
            }
            return true;
        }
        return false;
    }
};
} // namespace Libs::Graphics::ProducerSamplerDomain
