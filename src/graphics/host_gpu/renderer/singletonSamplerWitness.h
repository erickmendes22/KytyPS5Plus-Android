#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace Libs::Graphics::ProducerSamplerDomain {
// A unique complete S# has no dynamic choice to make. Validate the current
// authoritative candidate, rather than re-reading its GPU-owned output.
// A missing certificate can only reuse the old descriptor via a clean read.
struct SingletonWitness {
    uint64_t address = 0;
    std::array<uint32_t, 4> expected{};

    template<class Mapped, class Mirror, class Clean>
    bool Matches(Mapped&& mapped, Mirror&& mirror, Clean&& clean,
                 std::vector<std::array<uint32_t, 4>>& scratch) const {
        if (!address || (address & 3u) || address > UINT64_MAX - sizeof(expected) ||
            !mapped(address, sizeof(expected))) return false;
        scratch.clear();
        if (mirror(address, scratch))
            return scratch.size() == 1 && scratch.front() == expected;
        std::array<uint32_t, 4> actual{};
        return clean(address, actual) && actual == expected;
    }
};
} // namespace Libs::Graphics::ProducerSamplerDomain
