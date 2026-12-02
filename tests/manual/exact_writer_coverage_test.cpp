#include "graphics/host_gpu/renderer/ExactWriterTickMap.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <random>
#include <vector>

using Libs::Graphics::HasExactWriterCoverage;
using Libs::Graphics::OverlayExactWriterTick;

struct Writer {
    uint64_t end;
    uint64_t tick;
};

int main() {
    constexpr uint64_t current = 11;
    std::map<uint64_t, Writer> ranges;
    std::vector<std::pair<uint64_t, uint64_t>> pending;
    for (const uint64_t words : {180, 796}) {
        const auto end = words * 4;
        ranges.clear();
        OverlayExactWriterTick(ranges, 0, end, current - 1);
        pending = {{0, 1}};
        // One new byte used to make WriterTick(0,4) return the new tick.
        assert(!HasExactWriterCoverage(ranges, pending, current, 0, 4, current));
        assert(!HasExactWriterCoverage(ranges, pending, current, 0, 4, current - 1));
        assert(HasExactWriterCoverage(ranges, pending, current, 1, end, current - 1));
        pending = {{end / 2, end}, {0, end / 2}};
        assert(HasExactWriterCoverage(ranges, pending, current, 0, end, current));
        assert(!HasExactWriterCoverage(ranges, pending, current, 0, end + 1, current));
        pending.clear();
        OverlayExactWriterTick(ranges, 0, end / 2, current);
        OverlayExactWriterTick(ranges, end / 2, end, current);
        assert(HasExactWriterCoverage(ranges, pending, current, 0, end, current));
    }

    // Independent reference records the last writer of every byte.
    std::mt19937 rng(69);
    uint64_t comparisons = 0;
    for (unsigned trial = 0; trial < 2000; ++trial) {
        std::array<uint64_t, 64> expected{};
        ranges.clear();
        pending.clear();
        for (unsigned i = 0; i < 18; ++i) {
            const auto begin = rng() % expected.size();
            const auto end = begin + 1 + rng() % (expected.size() - begin);
            const auto tick = i < 14 ? 1 + rng() % current : current;
            std::fill(expected.begin() + begin, expected.begin() + end, tick);
            if (i < 14) OverlayExactWriterTick(ranges, begin, end, tick);
            else pending.emplace_back(begin, end);
        }
        for (unsigned i = 0; i < 40; ++i) {
            const auto begin = rng() % expected.size();
            const auto end = begin + 1 + rng() % (expected.size() - begin);
            for (uint64_t tick = 1; tick <= current; ++tick) {
                const bool complete = std::all_of(expected.begin() + begin, expected.begin() + end,
                                                   [tick](auto value) { return value == tick; });
                assert(HasExactWriterCoverage(ranges, pending, current, begin, end, tick) == complete);
                ++comparisons;
            }
        }
    }
    std::printf("Exact writer coverage: %llu byte-oracle comparisons\n",
                static_cast<unsigned long long>(comparisons));
}
