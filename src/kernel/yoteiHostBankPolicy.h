#ifndef KYTY_KERNEL_YOTEI_HOST_BANK_POLICY_H_
#define KYTY_KERNEL_YOTEI_HOST_BANK_POLICY_H_
#include <cstdint>
namespace Kernel::YoteiHostBank {
inline constexpr uint64_t GiB = 1ull << 30u;
inline constexpr uint64_t GuestBase = 0x8000000000ull;
inline constexpr uint64_t GuestEnd = 0x10000000000ull;
inline constexpr uint64_t HostBegin = 0x1000000000ull;
inline constexpr uint64_t HostEnd = 0x5f00000000ull;
// The intro/streaming trace of 4c22fcd reaches guest 0xb426a00000.
// Plan the entire observed window before FEX compiles its frozen shift;
// the earlier 65 GiB witness permitted a placement too far up the user VA.
inline constexpr uint64_t StreamingHigh = 0xb426a00000ull;
inline constexpr uint64_t WitnessSpan = 209 * GiB;
inline constexpr uint64_t PreferredSpan = 224 * GiB;
static_assert(StreamingHigh - GuestBase < WitnessSpan);
[[nodiscard]] constexpr uint64_t RequiredSpan(uint64_t guest, uint64_t size) {
	if (guest < GuestBase || guest >= GuestEnd || size == 0 ||
	    size > GuestEnd - guest) return 0;
	const uint64_t end = guest - GuestBase + size;
	const uint64_t rounded = (end + GiB - 1) & ~(GiB - 1);
	return rounded < WitnessSpan ? WitnessSpan : rounded;
}
template <typename FreeMargin>
[[nodiscard]] uint64_t Select(uint64_t span, FreeMargin free_margin) {
	if (span < WitnessSpan || span > HostEnd - HostBegin) return 0;
	uint64_t best = 0, margin = 0;
	for (uint64_t start = HostBegin; start <= HostEnd - span; start += GiB) {
		const uint64_t available = free_margin(start, span);
		if (available > margin) { best = start; margin = available; }
	}
	return best;
}
struct Selection { uint64_t shift=0, span=0; };
template <typename FreeMargin>
[[nodiscard]] Selection SelectStreaming(uint64_t minimum, FreeMargin free_margin) {
    if (!minimum || minimum > HostEnd - HostBegin) return {};
    const auto preferred=minimum>PreferredSpan?minimum:PreferredSpan;
    if (const auto shift=Select(preferred,free_margin); shift!=0) return {shift,preferred};
    // Do not fall back to the old 65 GiB aperture. A successful selection
    // must cover every address witnessed by the streaming trace.
    if (const auto shift=Select(minimum,free_margin); shift!=0) return {shift,minimum};
    return {};
}
// Exclude high backing from future low allocations, without committing RAM.
[[nodiscard]] constexpr uint64_t LowAllocatorSkipEnd(uint64_t guest, uint64_t size,
                                                    uint64_t shift, uint64_t span) {
	if (shift == 0 || span == 0 || guest >= GuestBase || size == 0 ||
	    size > GuestBase - guest || shift > HostEnd || span > HostEnd - shift)
		return 0;
	const uint64_t end = shift + span;
	return guest < end && guest + size > shift ? end : 0;
}
} // namespace Kernel::YoteiHostBank
#endif
