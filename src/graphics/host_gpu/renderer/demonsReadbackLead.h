#pragma once
#include <array>
#include <cstdint>
#include <limits>

namespace Libs::Graphics {
// Scheduling hints only: never cache contents or grant read access.
class DemonsReadbackLead {
public:
    static constexpr uint64_t MinWaitNs = 2'000'000, MaxAge = 8192, MinSubmitGap = 16;
    void Observe(uint64_t address, uint64_t size, uint64_t tick, uint64_t wait_ns) {
        ObserveRange(address,size,tick,wait_ns,false);
    }
    void ObserveWriteFault(uint64_t address,uint64_t size,uint64_t tick,uint64_t wait_ns) {
        ObserveRange(address,size,tick,wait_ns,true);
    }
    [[nodiscard]] bool HasFaultTraining() const { return fault_trained; }
private:
    void ObserveRange(uint64_t address,uint64_t size,uint64_t tick,uint64_t wait_ns,bool fault) {
        if (!Valid(address,size) || size>(fault?4096u:64u) || !tick || wait_ns<MinWaitNs ||
            (fault && (address&4095u)+size>4096u))return;
        for (auto& entry : entries) {
            if (entry.begin != address || entry.end != address + size || !entry.last || entry.fault!=fault) continue;
            if (tick <= entry.last) return;
            entry.hits = tick - entry.last > MaxAge ? 1 : 2;
            trained |= entry.hits >= 2;
            if(fault && entry.hits>=2)fault_trained=true;
            entry.last = tick;
            return;
        }
        entries[next++ % entries.size()] = {address, address + size, tick, 1, fault};
    }
public:
    void NoteWrite(uint64_t address, uint64_t size, uint64_t tick,bool dispatch=true) {
        if (!trained || !Valid(address, size) || !tick || pending == tick || !CanSubmit(tick)) return;
        for (const auto& entry : entries) {
            if ((entry.fault || dispatch) && entry.hits >= 2 && tick > entry.last && tick - entry.last <= MaxAge &&
                address < entry.end && entry.begin < address + size) {
                pending = tick;
                return;
            }
        }
    }
    [[nodiscard]] bool HasPending() const { return pending != 0; }
    // Only at a safe serial packet boundary. Stale or blocked candidates expire.
    bool Consume(uint64_t tick, bool safe) {
        const bool ready = safe && pending && pending == tick && CanSubmit(tick);
        pending = 0;
        if (ready) last_submit = tick;
        return ready;
    }
private:
    struct Entry { uint64_t begin = 0, end = 0, last = 0; uint8_t hits = 0; bool fault=false; };
    static bool Valid(uint64_t address, uint64_t size) {
        return size && size <= std::numeric_limits<uint64_t>::max() - address;
    }
    bool CanSubmit(uint64_t tick) const {
        return !last_submit || (tick > last_submit && tick - last_submit >= MinSubmitGap);
    }
    std::array<Entry, 16> entries {};
    unsigned next = 0;
    uint64_t pending = 0, last_submit = 0;
    bool trained = false, fault_trained=false;
};
} // namespace Libs::Graphics
