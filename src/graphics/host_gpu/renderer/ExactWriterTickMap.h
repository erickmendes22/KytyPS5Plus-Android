#pragma once
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <utility>

namespace Libs::Graphics {
// Replace precisely [begin,end). Merge only overlapping equal-tick intervals.
// No range is broadened over an unrecorded byte or a different writer tick.
// The map is recorder-owned, as in BufferCache::SetWriteTick.
template<class Map>
void OverlayExactWriterTick(Map& ranges, uint64_t begin, uint64_t end, uint64_t tick) {
    if (begin >= end) return;
    auto pos = ranges.lower_bound(begin);
    if (pos != ranges.end() && pos->first == begin && pos->second.end == end) {
        pos->second.tick = tick;
        return;
    }
    if (pos != ranges.begin()) {
        auto prev = std::prev(pos);
        if (prev->second.end > begin && prev->second.tick == tick) {
            if (prev->second.end >= end) return;
            begin = prev->first;
            pos = prev;
        } else if (prev->second.end > begin) {
            const auto old = prev->second;
            prev->second.end = begin;
            if (old.end > end) {
                ranges.emplace_hint(pos, begin, typename Map::mapped_type{end, tick});
                ranges.emplace_hint(pos, end, old);
                return;
            }
        }
    }
    auto anchor = ranges.end();
    if (pos != ranges.end() && pos->first == begin) {
        const auto old = pos->second;
        if (old.tick == tick && old.end >= end) return;
        anchor = pos++;
        anchor->second = {end, tick};
        if (old.end > end) {
            ranges.emplace_hint(pos, end, old);
            return;
        }
    }
    while (pos != ranges.end() && pos->first < end) {
        const auto old = pos->second;
        pos = ranges.erase(pos);
        if (old.tick == tick) {
            end = std::max(end, old.end);
        } else if (old.end > end) {
            pos = ranges.emplace_hint(pos, end, old);
            break;
        }
    }
    if (anchor != ranges.end()) anchor->second.end = end;
    else ranges.emplace_hint(pos, begin, typename Map::mapped_type{end, tick});
}
// Prove coverage of every byte. The newest overlapping tick is sufficient
// for a semaphore wait, but cannot certify which producer supplied the range.
template<class Map>
bool HasExactWriterCoverage(const Map& ranges,
                            std::span<const std::pair<uint64_t, uint64_t>> pending,
                            uint64_t current, uint64_t begin, uint64_t end, uint64_t writer) {
    if (begin >= end || writer == 0 || writer > current) return false;
    if (writer != current && std::ranges::any_of(pending, [&](const auto& range) {
            return range.first < end && begin < range.second;
        })) return false;

    auto interval = ranges.upper_bound(begin);
    if (interval != ranges.begin()) --interval;
    while (begin < end) {
        while (interval != ranges.end() && interval->second.end <= begin) ++interval;
        if (interval != ranges.end() && interval->first <= begin && interval->second.tick == writer) {
            begin = interval->second.end;
            continue;
        }
        if (writer != current) return false;
        // The open command buffer supersedes an older tick only on bytes it wrote.
        auto covered = begin;
        for (const auto& [lo, hi] : pending) {
            if (lo <= begin) covered = std::max(covered, hi);
            if (covered >= end) return true;
        }
        if (covered == begin) return false;
        begin = covered;
    }
    return true;
}

// The first surviving tick is a lower bound on every retained entry.
// Overwrites may raise the true minimum, but cannot lower it except through
// NoteWrite. Skip pruning even on advancing GPU completion until a live
// entry could actually have completed. An empty scan has no candidate.
class CompletedWriterPrune {
public:
    void NoteWrite(uint64_t tick) {
        if (m_scanned && (!m_next_candidate || tick < *m_next_candidate))
            m_next_candidate = tick;
    }
    template<class Map>
    bool Prune(Map& ranges, uint64_t completed) {
        if (m_scanned && (!m_next_candidate || completed < *m_next_candidate)) return false;
        m_next_candidate.reset();
        std::erase_if(ranges, [&](const auto& entry) {
            const auto tick = entry.second.tick;
            if (tick <= completed) return true;
            if (!m_next_candidate || tick < *m_next_candidate) m_next_candidate = tick;
            return false;
        });
        m_scanned = true;
        return true;
    }
private:
    std::optional<uint64_t> m_next_candidate;
    bool m_scanned = false;
};
} // namespace Libs::Graphics
