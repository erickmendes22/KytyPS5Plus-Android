#pragma once
#include <array>
#include <cstdint>

namespace Libs::Graphics::ShaderRecompiler::IR {

// A bounded admission filter, NOT an equivalence key. A hash collision can
// admit an extra walk but can never permit reuse of an incorrect snapshot.
// Once the exact memo is full, do not evict a useful entry for a key seen once.
class ExactMemoAdmission {
public:
    bool Observe(uint64_t hash, bool* evicted_reuse = nullptr) {
        const auto i = static_cast<unsigned>((hash ^ (hash >> 32u)) & 15u);
        const uint32_t bit = uint32_t{1} << i;
        const bool seen = (m_valid & bit) != 0 && m_recent[i] == hash;
        if (evicted_reuse) *evicted_reuse = seen && (m_evicted & bit) != 0;
        m_recent[i] = hash;
        m_valid |= bit;
        m_evicted &= ~bit;
        return seen;
    }
    void RememberEvicted(uint64_t hash) {
        const auto i = static_cast<unsigned>((hash ^ (hash >> 32u)) & 15u);
        const uint32_t bit = uint32_t{1} << i;
        m_recent[i] = hash; m_valid |= bit; m_evicted |= bit;
    }
    void Reset() { m_valid = m_evicted = 0; }
private:
    std::array<uint64_t, 16> m_recent{};
    uint32_t m_valid = 0, m_evicted = 0;
};

} // namespace Libs::Graphics::ShaderRecompiler::IR
