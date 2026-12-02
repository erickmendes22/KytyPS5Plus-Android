#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

namespace Libs::Graphics {
// Negative ownership proofs only. All additions to the dirty-byte ledger
// publish a globally unique, increasing epoch under its exclusive lock.
// Subtractions cannot invalidate a proof of absence. Hash collisions and
// wide expansions only cause extra refusals, never false clean proofs.
class LocalDirtyProofEpoch {
public:
    static constexpr uint64_t RegionShift = 16, Buckets = 1024, MaxRegions = 16;
    explicit LocalDirtyProofEpoch(uint64_t initial): m_wide(initial) {}
    uint64_t ForPage(uint64_t address) const {
        const auto local = m_regions[Bucket(address >> RegionShift)].load(std::memory_order_acquire);
        return std::max(local, m_wide.load(std::memory_order_acquire));
    }
    void Expand(uint64_t address, uint64_t bytes, uint64_t epoch) {
        if (!bytes) return;
        if (bytes - 1 > UINT64_MAX - address) {
            m_wide.store(epoch, std::memory_order_release);
            return;
        }
        const auto first = address >> RegionShift;
        const auto last = (address + bytes - 1) >> RegionShift;
        if (last - first >= MaxRegions) {
            m_wide.store(epoch, std::memory_order_release);
            return;
        }
        for (auto region = first; region <= last; ++region)
            m_regions[Bucket(region)].store(epoch, std::memory_order_release);
    }
private:
    static constexpr uint64_t Bucket(uint64_t region) {
        return (region ^ (region >> 10) ^ (region >> 20)) & (Buckets - 1);
    }
    std::array<std::atomic<uint64_t>, Buckets> m_regions{};
    std::atomic<uint64_t> m_wide;
};
} // namespace Libs::Graphics
