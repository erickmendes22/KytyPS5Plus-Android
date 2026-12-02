#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace Common {

// Cache only an absence of registered image owners, never a clean image.
// The caller must use the topology epoch which changes on every registration,
// unregistration or geometry change. Remember only under the image lock.
class EmptyOwnerRangeMemo {
public:
    [[nodiscard]] bool Contains(uint64_t epoch, uint64_t address, uint64_t size) const {
        const auto& entry = m_entries[Index(address, size)];
        return epoch != 0 && size != 0 && entry.epoch == epoch &&
               entry.address == address && entry.size == size;
    }
    void Remember(uint64_t epoch, uint64_t address, uint64_t size) {
        if (epoch != 0 && size != 0) m_entries[Index(address, size)] = {epoch, address, size};
    }
private:
    struct Entry { uint64_t epoch = 0, address = 0, size = 0; };
    static constexpr std::size_t Index(uint64_t address, uint64_t size) {
        uint64_t hash = (address >> 2) ^ (address >> 17) ^ (size << 1) ^ (size >> 8);
        return static_cast<std::size_t>((hash ^ (hash >> 7)) & 127);
    }
    std::array<Entry, 128> m_entries {};
};

} // namespace Common
