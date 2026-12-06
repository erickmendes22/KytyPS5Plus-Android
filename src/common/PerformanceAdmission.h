#pragma once
#include <cstdint>

namespace Common::PerformanceAdmission {
constexpr bool IdleFront(bool gpu_thread, bool on_back, bool pipeline,
                         bool back_exists, bool idle) noexcept {
    return gpu_thread && !on_back && !pipeline && (!back_exists || idle);
}
constexpr bool CleanPageOwner(bool ufc_exact, bool back_exists, bool idle) noexcept {
    return !back_exists || (ufc_exact && idle);
}
// #1008's measured instance-only 0x38 shape never admitted a GPU child.
// A bounded retry throttles unsuccessful probes, not the authoritative draw.
struct InstanceProbe {
    unsigned failures=0, cooldown=0;
    constexpr bool Attempt() noexcept {
        if (!cooldown) return true;
        --cooldown;
        return false;
    }
    constexpr void Result(bool success) noexcept {
        if (success) { failures=0; cooldown=0; }
        else if (++failures==32) { failures=0; cooldown=256; }
    }
};
// The caller has enumerated the complete tracker page's dirty intervals.
// Only one exact, completed interval wholly replaced by the four-byte store
// is eligible. An unfinished writer or any neighboring byte retains fallback.
constexpr bool CompletedFlipOverwrite(uint64_t address, uint64_t page, uint64_t page_size,
    unsigned spans, uint64_t begin, uint64_t end, uint64_t writer, uint64_t known,
    uint64_t current) noexcept {
    return address && page_size>=4 && page_size<=UINT64_MAX-page &&
        address>=page && address-page<=page_size-4 && !(address&3) &&
        spans==1 && begin>=address && end>begin && end-address<=4 &&
        writer && writer<current && writer<=known;
}
}
