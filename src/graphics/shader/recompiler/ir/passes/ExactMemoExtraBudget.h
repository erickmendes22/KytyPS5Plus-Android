#pragma once

#include <atomic>
#include <cstddef>

namespace Libs::Graphics::ShaderRecompiler::IR {

// Global quota for storage ADDED beyond the original eight exact entries.
// Only growth/reset/destruction touch the atomic; lookups and hits do not.
// A slot is charged 16 KiB and only accepts <=8 KiB of measured vector/object
// storage, leaving conservative space for allocation and index overhead.
class ExactMemoExtraBudget {
public:
    static constexpr size_t MaxSlots = 1024;
    static constexpr size_t SlotChargeBytes = 16 * 1024;
    static constexpr size_t MaxEntryStorageBytes = 8 * 1024;

    ExactMemoExtraBudget() = default;
    ExactMemoExtraBudget(const ExactMemoExtraBudget&) = delete;
    ExactMemoExtraBudget& operator=(const ExactMemoExtraBudget&) = delete;
    ExactMemoExtraBudget(ExactMemoExtraBudget&&) = delete;
    ExactMemoExtraBudget& operator=(ExactMemoExtraBudget&&) = delete;
    ~ExactMemoExtraBudget() { Reset(); }

    bool TryGrow(size_t slots) {
        if (slots <= m_slots) return true;
        if (slots > MaxSlots) return false;
        const size_t extra = slots - m_slots;
        size_t used = s_used.load(std::memory_order_relaxed);
        do {
            if (used > MaxSlots - extra) return false;
        } while (!s_used.compare_exchange_weak(used, used + extra,
                    std::memory_order_relaxed, std::memory_order_relaxed));
        m_slots = slots;
        return true;
    }

    void Reset() {
        if (m_slots != 0) {
            s_used.fetch_sub(m_slots, std::memory_order_relaxed);
            m_slots = 0;
        }
    }
    [[nodiscard]] size_t Slots() const { return m_slots; }
    [[nodiscard]] static size_t UsedSlots() { return s_used.load(std::memory_order_relaxed); }

private:
    inline static std::atomic<size_t> s_used {0};
    size_t m_slots = 0;
};

} // namespace Libs::Graphics::ShaderRecompiler::IR
