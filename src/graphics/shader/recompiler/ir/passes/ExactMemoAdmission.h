#pragma once
#include <array>
#include <cstdint>

namespace Libs::Graphics::ShaderRecompiler::IR {

// A bounded admission filter, NOT an equivalence key. A hash collision can
// admit an extra walk but can never permit reuse of an incorrect snapshot.
// Once the exact memo is full, do not evict a useful entry for a key seen once.
// Only a measured native-snapshot source with no reusable entries may
// avoid logging another known-uncacheable walk. Periodically retry admission.
class NativeMemoBackoff {
public:
    bool Skip(bool scoped,bool empty) {
        if(!scoped || !empty) {Reset();return false;}
        if(!remaining)return false;
        --remaining;return true;
    }
    void Observe(bool scoped,bool empty,bool native) {
        if(!scoped || !empty || !native) {Reset();return;}
        if(++streak==4){remaining=128;streak=0;}
    }
    void Reset(){streak=remaining=0;}
private:
    uint32_t streak=0,remaining=0;
};
class ExactMemoAdmission {
public:
    bool Observe(uint64_t hash) {
        const auto i = static_cast<unsigned>((hash ^ (hash >> 32u)) & 15u);
        const uint32_t bit = uint32_t{1} << i;
        const bool seen = (m_valid & bit) != 0 && m_recent[i] == hash;
        m_recent[i] = hash;
        m_valid |= bit;
        return seen;
    }
    // UFC's local exact memo can also avoid collecting one-off keys before
    // filling eight slots, but only after a complete zero-hit active window.
    // Existing hits, comparisons and direct materialization remain unchanged.
    void FinishWindow(bool local_exact, uint32_t hits) {
        if (!local_exact || hits >= 16) m_cold_local = false;
        else if (hits == 0) m_cold_local = true;
    }
    bool RequireRepeat(bool local_exact, bool full) const {
        return full || (local_exact && m_cold_local);
    }
    void Reset() { m_valid = 0; }
    void ResetPolicy() { Reset(); m_cold_local = false; }
private:
    std::array<uint64_t, 16> m_recent{};
    uint32_t m_valid = 0;
    bool m_cold_local = false;
};

} // namespace Libs::Graphics::ShaderRecompiler::IR
