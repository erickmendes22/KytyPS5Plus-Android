#pragma once
#include "ExactMemoKey.h"

namespace Libs::Graphics::ShaderRecompiler::IR {
// A second exact key for one successful, fully logged materialization.
// Only words not consumed by that actual execution are omitted. The caller
// MUST validate the entire read log before using the old snapshot. Construct
// from the pre-reader static key, never from possibly changed live inputs.
class ExactObservedUserData {
public:
    void Clear() { m_key.clear(); m_mask = 0; }
    [[nodiscard]] bool Valid() const { return !m_key.empty(); }
    void Compile(const ExactMemoKey& shape, std::span<const uint32_t> original,
                 uint64_t observed) {
        Clear();
        if (shape.user_data.size() >= 64 || original.empty() ||
            original.size() != shape.WordCount() || original[0] != shape.user_data.size()) return;
        const uint64_t present = (uint64_t{1} << shape.user_data.size()) - 1u;
        const uint64_t all = shape.IsProjected() ? shape.user_data_mask : present;
        if ((all & ~present) || (observed & ~all) || observed == all) return;
        // Keep every non-user-data input, including the policy and dispatch.
        m_key.push_back(original[0]);
        size_t i=1;
        for (auto bits=all; bits; bits&=bits-1u) {
            if ((observed >> std::countr_zero(bits)) & 1u) m_key.push_back(original[i]);
            ++i;
        }
        m_key.insert(m_key.end(), original.begin()+i, original.end());
        m_mask = observed;
    }
    [[nodiscard]] bool Matches(const ExactMemoKey& current) const {
        if (!Valid() || current.user_data.size() >= 64) return false;
        const uint64_t present=(uint64_t{1}<<current.user_data.size())-1u;
        const uint64_t all=current.IsProjected()?current.user_data_mask:present;
        if ((all&~present)||(m_mask&~all)) return false;
        auto key=current; key.user_data_mask=m_mask;
        return key.Matches(m_key);
    }
private:
    std::vector<uint32_t> m_key;
    uint64_t m_mask=0;
};
}
