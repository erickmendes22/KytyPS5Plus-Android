#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace Libs::Graphics {

// An immutable stream slice remains protected by the ring's allocation tick.
// A hit never extends the life of a slice into a later command buffer.
class MetadataUploadReuse {
public:
    [[nodiscard]] bool Find(uint64_t tick, std::span<const uint32_t> words,
                            uint64_t& offset) const {
        if (tick != m_tick || words.size() != m_size || words.empty() ||
            !std::equal(words.begin(), words.end(), m_words.begin())) {
            return false;
        }
        offset = m_offset;
        return true;
    }

    void Remember(uint64_t tick, std::span<const uint32_t> words, uint64_t offset) {
        if (words.empty() || words.size() > m_words.size()) return;
        std::copy(words.begin(), words.end(), m_words.begin());
        m_size = words.size();
        m_tick = tick;
        m_offset = offset;
    }

private:
    std::array<uint32_t, 256> m_words {};
    std::size_t m_size = 0;
    uint64_t m_tick = 0;
    uint64_t m_offset = 0;
};

} // namespace Libs::Graphics
