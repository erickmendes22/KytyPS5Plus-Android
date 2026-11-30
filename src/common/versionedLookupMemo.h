#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace Common {
// Cache lookup metadata only, never the guest bytes or GPU dirty state.
// The caller must synchronize the source and supply its current generation.
template <class Value, size_t N = 8>
class VersionedLookupMemo {
    struct Entry { uint64_t key = 0; uint64_t extent = 0; Value value{}; bool valid = false; };
    std::array<Entry, N> entries{};
    uint64_t generation = 0;
    size_t next = 0;
    void Sync(uint64_t epoch) noexcept {
        if (generation != epoch) { entries = {}; next = 0; generation = epoch; }
    }
public:
    const Value* Find(uint64_t epoch, uint64_t key, uint64_t extent = 0) noexcept {
        Sync(epoch);
        for (const auto& e : entries)
            if (e.valid && e.key == key && e.extent == extent) return &e.value;
        return nullptr;
    }
    template<class Predicate>
    const Value* FindIf(uint64_t epoch, Predicate pred) noexcept {
        Sync(epoch);
        for (const auto& e : entries) if (e.valid && pred(e.value)) return &e.value;
        return nullptr;
    }
    void Put(uint64_t epoch, uint64_t key, uint64_t extent, const Value& value) noexcept {
        Sync(epoch);
        for (auto& e : entries) {
            if (e.valid && e.key == key && e.extent == extent) { e.value = value; return; }
        }
        entries[next] = {key, extent, value, true}; next = (next + 1) % N;
    }
};
constexpr bool RangeContains(uint64_t base, uint64_t length, uint64_t addr, uint64_t size) noexcept {
    return size != 0 && addr >= base && addr - base <= length && size <= length - (addr - base);
}
} // namespace Common
