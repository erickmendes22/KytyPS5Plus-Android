#ifndef KYTY_KERNEL_YOTEI_HOST_BANK_POLICY_H_
#define KYTY_KERNEL_YOTEI_HOST_BANK_POLICY_H_
#include <algorithm>
#include <array>
#include <cstdint>
namespace Kernel::YoteiHostBank {
inline constexpr uint64_t GiB = 1ull << 30u;
inline constexpr uint64_t GuestBase = 0x8000000000ull;
inline constexpr uint64_t GuestEnd = 0x10000000000ull;
inline constexpr uint64_t HostBegin = 0x1000000000ull;
inline constexpr uint64_t HostEnd = 0x5f00000000ull;
// Keep the demonstrated startup contract: both early direct-map batches
// fit in 65 GiB. The later streaming domain is sparse, not a 209-GiB
// contiguous allocation. Requiring the latter caused cc0e0e3 to fail at
// batch entry zero, before any shaders were registered.
inline constexpr uint64_t WitnessSpan = 65 * GiB;
inline constexpr uint64_t StreamingHigh = 0xb426a16000ull;
struct StreamBand { uint64_t begin,end; uint32_t witnesses; };
// Aggregated address extents by GiB, from the 4c22fcd streaming failures.
// A band is a placement preference, never a prerequisite for boot.
inline constexpr std::array StreamBands {
    StreamBand{0x9021560000ull,0x9022978000ull,11u},
    StreamBand{0x95e4bc0000ull,0x95e4bc8000ull,1u},
    StreamBand{0x9f20500000ull,0x9f205ac000ull,1u},
    StreamBand{0x9f8e700000ull,0x9f9f1e0000ull,3u},
    StreamBand{0x9fcaa20000ull,0x9fcaacc000ull,1u},
    StreamBand{0xa195b60000ull,0xa195ba0000ull,1u},
    StreamBand{0xa28bea0000ull,0xa28bee0000ull,2u},
    StreamBand{0xa38e6c0000ull,0xa38e7c0000ull,2u},
    StreamBand{0xa552260000ull,0xa553138000ull,3u},
    StreamBand{0xa597600000ull,0xa59f420000ull,63u},
    StreamBand{0xa5c05e0000ull,0xa5da4ec000ull,6u},
    StreamBand{0xa617340000ull,0xa634fe0000ull,14u},
    StreamBand{0xa677160000ull,0xa67d080000ull,5u},
    StreamBand{0xa686240000ull,0xa6862a0000ull,1u},
    StreamBand{0xa7d5280000ull,0xa7e03d0000ull,2u},
    StreamBand{0xa828060000ull,0xa83d158000ull,2u},
    StreamBand{0xa870180000ull,0xa87db00000ull,7u},
    StreamBand{0xa8a0ea0000ull,0xa8a0f00000ull,1u},
    StreamBand{0xaa313a0000ull,0xaa3e4e0000ull,4u},
    StreamBand{0xaa475c0000ull,0xaa626a0000ull,7u},
    StreamBand{0xaa841c0000ull,0xaa87560000ull,5u},
    StreamBand{0xaac8380000ull,0xaaf9280000ull,272u},
    StreamBand{0xab01620000ull,0xab01678000ull,1u},
    StreamBand{0xab4ada0000ull,0xab673e0000ull,6u},
    StreamBand{0xab91220000ull,0xabbce80000ull,175u},
    StreamBand{0xabee1c0000ull,0xabf25ac000ull,2u},
    StreamBand{0xac01b80000ull,0xac3cc60000ull,42u},
    StreamBand{0xacf6de0000ull,0xacf6e20000ull,1u},
    StreamBand{0xad096e0000ull,0xad3f7e0000ull,29u},
    StreamBand{0xad40160000ull,0xad79a00000ull,61u},
    StreamBand{0xadc5940000ull,0xadc97a0000ull,2u},
    StreamBand{0xae0cdc0000ull,0xae282ec000ull,13u},
    StreamBand{0xae8d840000ull,0xae8e84c000ull,2u},
    StreamBand{0xaeec8e0000ull,0xaeecbcc000ull,4u},
    StreamBand{0xaf0f0a0000ull,0xaf1726c000ull,23u},
    StreamBand{0xaff39e0000ull,0xaffa9c0000ull,13u},
    StreamBand{0xb01afe0000ull,0xb035fe0000ull,13u},
    StreamBand{0xb049080000ull,0xb06daac000ull,17u},
    StreamBand{0xb0bd5c0000ull,0xb0bd66c000ull,1u},
    StreamBand{0xb0c8f80000ull,0xb0de3c8000ull,46u},
    StreamBand{0xb111760000ull,0xb119bd8000ull,5u},
    StreamBand{0xb16aa20000ull,0xb16ac4c000ull,10u},
    StreamBand{0xb202700000ull,0xb202d20000ull,2u},
    StreamBand{0xb244e00000ull,0xb25c070000ull,7u},
    StreamBand{0xb292440000ull,0xb292598000ull,1u},
    StreamBand{0xb2cc780000ull,0xb2e13a0000ull,6u},
    StreamBand{0xb3057c0000ull,0xb330318000ull,91u},
    StreamBand{0xb342ee0000ull,0xb37fb40000ull,6u},
    StreamBand{0xb3816a0000ull,0xb39e958000ull,44u},
    StreamBand{0xb3cc5e0000ull,0xb3ce10c000ull,11u},
    StreamBand{0xb419ea0000ull,0xb426a18000ull,9u},
};
static_assert(StreamBands.size()<=64);
[[nodiscard]] constexpr uint64_t RequiredSpan(uint64_t guest, uint64_t size) {
    if (guest < GuestBase || guest >= GuestEnd || size == 0 || size > GuestEnd - guest) return 0;
    const uint64_t end=guest-GuestBase+size;
    const uint64_t rounded=(end+GiB-1)&~(GiB-1);
    return std::max(WitnessSpan,rounded);
}
[[nodiscard]] constexpr bool FitsHost(uint64_t shift,uint64_t guest,uint64_t size) {
    return shift>=HostBegin && shift<HostEnd && guest>=GuestBase && guest<GuestEnd &&
           size!=0 && size<=GuestEnd-guest && guest-GuestBase<HostEnd-shift &&
           size<=HostEnd-shift-(guest-GuestBase);
}
template <typename FreeMargin>
[[nodiscard]] uint64_t Select(uint64_t span,FreeMargin free_margin) {
    if(span<WitnessSpan || span>HostEnd-HostBegin) return 0;
    uint64_t best=0,margin=0;
    for(uint64_t start=HostBegin;start<=HostEnd-span;start+=GiB) {
        const auto available=free_margin(start,span);
        if(available>margin) {best=start;margin=available;}
    }
    return best;
}
struct Selection {
    uint64_t shift=0,span=0,stream_mask=0,margin=0;
    uint32_t bands=0,witnesses=0;
};
template <typename FreeMargin>
[[nodiscard]] Selection SelectStreaming(uint64_t boot_span,FreeMargin free_margin) {
    if(boot_span<WitnessSpan || boot_span>HostEnd-HostBegin) return {};
    Selection best;
    // Never reject an otherwise bootable candidate because a later interval
    // is unavailable. Among boot-safe placements, maximize real stream coverage.
    for(uint64_t shift=HostBegin;shift<=HostEnd-boot_span;shift+=GiB) {
        const auto margin=free_margin(shift,boot_span);
        if(!margin) continue;
        Selection candidate{shift,boot_span,0,margin,0,0};
        for(uint32_t i=0;i<StreamBands.size();++i) {
            const auto& b=StreamBands[i];
            const auto size=b.end-b.begin;
            if(!FitsHost(shift,b.begin,size) || !free_margin(shift+b.begin-GuestBase,size)) continue;
            candidate.stream_mask|=1ull<<i;
            ++candidate.bands;
            candidate.witnesses+=b.witnesses;
        }
        if(!best.shift || candidate.bands>best.bands ||
           (candidate.bands==best.bands && candidate.witnesses>best.witnesses) ||
           (candidate.bands==best.bands && candidate.witnesses==best.witnesses &&
            candidate.margin>best.margin)) best=candidate;
    }
    return best;
}
[[nodiscard]] constexpr uint64_t LowAllocatorSkipEnd(uint64_t guest,uint64_t size,
                                                    uint64_t shift,uint64_t span,
                                                    uint64_t stream_mask=0) {
    if(!shift || !span || guest>=GuestBase || !size || size>GuestBase-guest ||
        shift>=HostEnd || span>HostEnd-shift) return 0;
    const uint64_t end=shift+span;
    uint64_t skip=guest<end && guest+size>shift?end:0;
    // Protect only the verified free stream bands, not their intervening
    // gaps. The host ledger separately excludes all committed high mappings.
    for(uint32_t i=0;i<StreamBands.size();++i) {
        if(!(stream_mask&(1ull<<i))) continue;
        const auto& b=StreamBands[i];
        if(!FitsHost(shift,b.begin,b.end-b.begin)) continue;
        const uint64_t start=shift+b.begin-GuestBase,stop=shift+b.end-GuestBase;
        if(guest<stop && guest+size>start) skip=std::max(skip,stop);
    }
    return skip;
}
} // namespace Kernel::YoteiHostBank
#endif
