#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

namespace Libs::Graphics::DemonsMixedSrt {
// 64 covers the measured 49-leaf plan; 384 covers a 256-DWORD base
// plus four comparison DWORDs for each of the 32 supported sampler slots.
inline constexpr size_t MaxWords = 64;
inline constexpr size_t MaxFlatWords = 384;
template<class Source> struct Word {
    Source* source = nullptr;
    uint64_t offset = 0;
    uint32_t slot = 0;
};
template<class Source> struct Range {
    Source* source = nullptr;
    uint64_t offset = 0;
    uint32_t slot = 0, words = 0;
};
template<class Source> struct Plan {
    std::array<Range<Source>, MaxWords> ranges{};
    size_t count = 0;
};
// All destinations must be unique. Source reads can alias each other, but
// the caller supplies a distinct snapshot buffer. Sorting and coalescing
// do not move any scalar to a different flat slot.
template<class Source>
bool Build(std::span<const Word<Source>> input, size_t flat_words, Plan<Source>& plan) {
    plan.count = 0;
    if (input.empty() || input.size() > MaxWords || !flat_words || flat_words > MaxFlatWords) return false;
    std::array<bool, MaxFlatWords> used{};
    std::array<Word<Source>, MaxWords> sorted{};
    for (size_t i = 0; i < input.size(); ++i) {
        const auto& w = input[i];
        if (!w.source || (w.offset & 3u) || w.offset > UINT64_MAX - 4u ||
            w.slot >= flat_words || used[w.slot]) return false;
        used[w.slot] = true;
        sorted[i] = w;
    }
    std::sort(sorted.begin(), sorted.begin() + input.size(), [](const auto& a, const auto& b) {
        if (a.source != b.source) return std::less<Source*>{}(a.source, b.source);
        return a.slot < b.slot;
    });
    for (size_t i = 0; i < input.size(); ++i) {
        const auto& w = sorted[i];
        if (plan.count) {
            auto& r = plan.ranges[plan.count - 1];
            if (r.source == w.source && r.slot + r.words == w.slot && r.offset + uint64_t(r.words) * 4u == w.offset) {
                ++r.words;
                continue;
            }
        }
        plan.ranges[plan.count++] = {w.source, w.offset, w.slot, 1};
    }
    return true;
}
}
