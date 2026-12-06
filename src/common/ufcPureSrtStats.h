#pragma once
#include <atomic>
#include <cstdint>
#include <utility>

// Independent header-only counters shared by the resource walker and the
// UFC perf reporter. Standalone wait-attribution tests need not link the IR.
namespace Common::UfcPureSrtStats {
inline std::atomic<uint64_t> hits {0}, walks {0};
inline std::atomic<uint64_t> exact_hits{0}, exact_attempts{0}, cold_skips{0};
inline void ColdSkip() { cold_skips.fetch_add(1, std::memory_order_relaxed); }
inline uint64_t TakeColdSkips() { return cold_skips.exchange(0, std::memory_order_relaxed); }
inline void ExactAttempt() { exact_attempts.fetch_add(1, std::memory_order_relaxed); }
inline void ExactHit() { exact_hits.fetch_add(1, std::memory_order_relaxed); }
inline std::pair<uint64_t,uint64_t> TakeExact() {
    return {exact_hits.exchange(0,std::memory_order_relaxed),exact_attempts.exchange(0,std::memory_order_relaxed)};
}
inline void Hit() { hits.fetch_add(1, std::memory_order_relaxed); }
inline void Walk() { walks.fetch_add(1, std::memory_order_relaxed); }
inline std::pair<uint64_t,uint64_t> Take() {
    return {hits.exchange(0,std::memory_order_relaxed), walks.exchange(0,std::memory_order_relaxed)};
}
}
