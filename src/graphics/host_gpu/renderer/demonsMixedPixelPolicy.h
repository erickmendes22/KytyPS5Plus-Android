#pragma once
#include <cstdint>
namespace Libs::Graphics::DemonsMixedPixel {
inline constexpr uint64_t Lighting = 0xd9a54cb7b549b1b9ull;
inline constexpr uint64_t Composite = 0x3265b01ed00a5c01ull;
constexpr bool Consumer(uint64_t hash) { return hash == Lighting || hash == Composite; }
// A prior submitted writer on the same serial queue is ordered by the GPU
// copy barrier. Missing and future ticks never prove ownership.
constexpr bool OrderedWriter(uint64_t hash, uint64_t writer, uint64_t current) {
    return writer != 0 && (writer == current || (Consumer(hash) && writer < current));
}
// Only called by NativeSrtWordSource after serial-queue, exact owner,
// pending-publication, CPU-dirty and image-overlap checks. Queue ordering
// plus the recorded GPU copy barrier covers prior submitted writer ticks.
constexpr bool OrderedObservedNativeWord(bool observed,uint64_t writer,uint64_t current) {
    return observed && writer!=0 && writer<=current;
}
// Pure trials never wait or publish. Ordinary reads retain their page policy.
constexpr bool MayReadCompletedPage(bool allow_wait, bool mixed_trial, uint64_t page_writer, uint64_t required_tick) {
    return (!allow_wait && mixed_trial) || page_writer > required_tick;
}
constexpr bool CanRetryNative(uint64_t bytes, bool eligible) { return bytes == 4 && eligible; }
}
