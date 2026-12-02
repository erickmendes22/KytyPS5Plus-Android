#pragma once
#include <cstdint>

namespace Libs::Graphics::DemonsPixelWarmup {
inline constexpr uint64_t Target = 0xd9a54cb7b549b1b9ull;
// Session-local state, exclusively owned by the serial PM4 recorder.
class Gate {
public:
    bool Record(uint64_t hash, uint64_t tick) {
        if (hash != Target || m_recorded) return false;
        m_tick = tick;
        m_recorded = true;
        return true;
    }
    template<typename IsComplete>
    bool CanOmit(uint64_t hash, IsComplete&& complete) {
        if (hash != Target || !m_recorded) return false;
        if (!m_complete) m_complete = complete(m_tick);
        return m_complete;
    }
private:
    uint64_t m_tick = 0;
    bool m_recorded = false;
    bool m_complete = false;
};
} // namespace Libs::Graphics::DemonsPixelWarmup
