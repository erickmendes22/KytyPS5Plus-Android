#ifndef KYTY_KERNEL_YOTEI_HOST_BANK_POLICY_H_
#define KYTY_KERNEL_YOTEI_HOST_BANK_POLICY_H_
#include <cstdint>
namespace Kernel::YoteiHostBank {
inline constexpr uint64_t GiB = 1ull << 30u;
inline constexpr uint64_t GuestBase = 0x8000000000ull;
inline constexpr uint64_t GuestEnd = 0x10000000000ull;
inline constexpr uint64_t HostBegin = 0x1000000000ull;
inline constexpr uint64_t HostEnd = 0x5f00000000ull;
// Both witnessed mappings must fit before publishing either one.
inline constexpr uint64_t WitnessSpan = 65 * GiB;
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
