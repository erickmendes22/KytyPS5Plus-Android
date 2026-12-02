#pragma once
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>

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
// If the completion watermark did not advance, there is nothing new to
// remove. Explicitly invalidate on insertion of a completed tick so callers
// need not rely on the monotonicity of their writer inputs.
class CompletedWriterPrune {
public:
    void NoteWrite(uint64_t tick) {
        if (m_pruned_through && tick <= *m_pruned_through) m_pruned_through.reset();
    }
    template<class Map>
    bool Prune(Map& ranges, uint64_t completed) {
        if (m_pruned_through && completed <= *m_pruned_through) return false;
        std::erase_if(ranges, [completed](const auto& entry) { return entry.second.tick <= completed; });
        m_pruned_through = completed;
        return true;
    }
private:
    std::optional<uint64_t> m_pruned_through;
};
} // namespace Libs::Graphics
