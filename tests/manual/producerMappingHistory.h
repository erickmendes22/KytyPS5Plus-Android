#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace Kernel::ProducerMappingHistory {
// The journal is read and written under the map's existing lock. An empty
// span represents no mutation in that address domain, not an unknown range.
struct Span {
    uint64_t begin = 0, end = 0;
    bool unknown = false;
    static constexpr Span From(uint64_t start, uint64_t bytes) {
        if (bytes > UINT64_MAX - start) return {0, 0, true};
        return {start, start + bytes, false};
    }
    constexpr bool Empty() const { return !unknown && begin == end; }
    constexpr bool Intersects(Span other) const {
        if (Empty() || other.Empty()) return false;
        return unknown || other.unknown || (begin < other.end && other.begin < end);
    }
    constexpr void Include(Span other) {
        if (other.Empty()) return;
        if (Empty()) { *this = other; return; }
        if (unknown || other.unknown) { unknown = true; return; }
        begin = std::min(begin, other.begin);
        end = std::max(end, other.end);
    }
};
// Epochs can be globally unique and skip numbers. Every entry carries the
// preceding epoch explicitly; a dropped entry or a different store refuses.
// Never retain a proof across an unknown, overlapping, or exhausted history.
template<std::size_t Capacity = 64>
class Journal {
    static_assert(Capacity > 0);
    struct Event { uint64_t before = 0, after = 0; Span guest, physical; };
    std::array<Event, Capacity> events{};
    std::size_t next = 0, count = 0;
public:
    void Record(uint64_t before, uint64_t after, Span guest, Span physical = {}) {
        events[next] = {before, after, guest, physical};
        next = (next + 1) % Capacity;
        if (count < Capacity) ++count;
    }
    [[nodiscard]] bool Unchanged(uint64_t old, uint64_t current,
                                  Span guest, Span physical = {}) const {
        if (!old || !current || old > current || guest.unknown || physical.unknown) return false;
        if (old == current) return true;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& e = events[(next + Capacity - 1 - i) % Capacity];
            if (e.after != current || !e.before || e.before >= e.after ||
                e.guest.Intersects(guest) || e.physical.Intersects(physical)) return false;
            if (e.before == old) return true;
            if (e.before < old) return false;
            current = e.before;
        }
        return false;
    }
};
} // namespace Kernel::ProducerMappingHistory
