#include "kernel/threadPlacement.h"
#include <cassert>
#include <cstdint>

using Kernel::ThreadPlacement::PrimeMask;
using Kernel::ThreadPlacement::kModeBits;
using Kernel::ThreadPlacement::kPreferPrime;
static_assert(kPreferPrime == 16);
static_assert(kModeBits >= 17);
// A fast policy-limited cluster does not supplant the silicon's prime cores.
// Hardware maxima select CPU 7 on a heterogeneous 8-core example.
constexpr long max_frequency[8] = {3033000, 3033000, 3033000, 3033000,
                                   3500000, 3500000, 3500000, 4100000};
static_assert(PrimeMask(max_frequency, 8) == (uint64_t{1} << 7));
constexpr long uniform_frequency[4] = {3000000, 3000000, 3000000, 3000000};
static_assert(PrimeMask(uniform_frequency, 4) == 0);
// Mode 17 has no unconditional split. The reservation depends on actual
// PM4 placement, an explicit per-title flag, and a usable secondary set.
static_assert((17 & (4 | 8)) == 0);
using Kernel::ThreadPlacement::ReservePm4Requested;
using Kernel::ThreadPlacement::ShouldReservePm4;
static_assert(!ReservePm4Requested(nullptr, nullptr));
static_assert(ReservePm4Requested("1", nullptr));
static_assert(ReservePm4Requested(nullptr, "1"));
static_assert(!ReservePm4Requested("0", "10"));
constexpr bool CheckReservation() {
    for (unsigned flags=0; flags<16; ++flags) {
        if (ShouldReservePm4(flags&1,flags&2,flags&4,flags&8)!=(flags==15)) return false;
    }
    return true;
}
static_assert(CheckReservation());
int main() {
    assert(PrimeMask(max_frequency, 8) == (uint64_t{1} << 7));
}
