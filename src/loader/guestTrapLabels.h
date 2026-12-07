#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <memory>

namespace Loader::GuestHost {
// Slots are published once and never replaced. The owning registry lives
// until process termination, including while guest threads are shutting down.
template<size_t N>
class TrapLabels {
public:
    bool Publish(uint32_t id, std::string_view label) {
        if (id>=N) return false;
        auto entry=std::make_unique<const std::string>(label);
        const std::string* expected=nullptr;
        if (!m_labels[id].compare_exchange_strong(expected,entry.get(),std::memory_order_release,std::memory_order_relaxed)) return false;
        entry.release();
        return true;
    }
    std::string_view Find(uint32_t id) const noexcept {
        if (id>=N) return {};
        const auto* entry=m_labels[id].load(std::memory_order_acquire);
        return entry ? std::string_view(*entry) : std::string_view{};
    }
    ~TrapLabels() { for(auto& slot:m_labels) delete slot.load(std::memory_order_relaxed); }
private:
    std::array<std::atomic<const std::string*>,N> m_labels{};
};
}
