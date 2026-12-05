#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <limits>

namespace Libs::Graphics::ExactModuloCertificate {
// Producer 22e0328668b00aa3 uses the unsigned reciprocal/multiply-high
// remainder sequence. This certificate does not assume a correctly rounded
// reciprocal or replace the GPU dispatch. It bounds all integer seeds from
// a full-precision F32 reciprocal (Vulkan FDiv 2.5 ULP), the multiplication by
// 0x4f7ffffe and conversion to unsigned integer. Require the actual native
// operations to satisfy those precision and conversion rules before use.
inline constexpr uint32_t MaxPeriod = 796;
inline constexpr uint64_t Scale = (uint64_t{1} << 32) - 512;
struct SeedRange { uint32_t low=0,high=0; bool valid=false; };
constexpr SeedRange BoundSeeds(uint32_t period) {
    if (period < 2 || period > MaxPeriod) return {};
    // ceil(log2(period)), so 1/period has exponent -shift, and its
    // largest adjacent binary32 spacing is 2^(-shift-23). At an exact
    // power of two we also include the larger spacing above it.
    const auto shift=std::bit_width(period-1);
    // Multiplying 1/p by Scale magnifies a ULP by less than 2^(9-shift).
    // The division is within 2.5 ULP, product within one adjacent spacing,
    // and truncation adds less than one. Use >8 ULP plus 4 integer units
    // for a deliberately conservative envelope, rounded outwards.
    const uint64_t error=(4096u+((1u<<shift)-1u))/(1u<<shift)+4u;
    const auto floor=Scale/period;
    return {static_cast<uint32_t>(floor>error?floor-error:0),
            static_cast<uint32_t>(std::min<uint64_t>(UINT32_MAX,floor+error+1)),true};
}
constexpr uint32_t High(uint32_t a,uint32_t b) { return uint32_t((uint64_t{a}*b)>>32); }
constexpr uint32_t Corrected(uint32_t seed,uint32_t period) {
    return seed + High(uint32_t(0u-period)*seed,seed);
}
constexpr uint32_t Index(uint32_t i,uint32_t p,uint32_t seed) {
    auto v=i-p*High(Corrected(seed,p),i);
    if(v>=p)v-=p;
    if(v>=p)v-=p;
    return v;
}
struct Proof {uint32_t low=0,high=0,period=0;
    [[nodiscard]] constexpr bool Valid() const {return period>=2&&period<=MaxPeriod&&low<=high;}
    [[nodiscard]] constexpr bool Certifies(uint32_t i) const {
        if(!Valid()||i>=MaxPeriod)return false;
        const auto quotient=i/period;
        // For every corrected seed in the envelope, multiply-high yields
        // a quotient between qmin and qmax. The two unsigned corrections
        // produce the exact remainder if it never overshoots the quotient
        // and undershoots it by no more than two.
        return High(high,i)<=quotient && uint64_t{High(low,i)}+2>=quotient;
    }
};
constexpr Proof Compile(uint32_t period) {
    const auto seeds=BoundSeeds(period);if(!seeds.valid)return {};
    // readfirstlane selects the seed used in the scalar correction, but
    // the add also uses each lane's own seed. Bound these independently:
    // full precision does not promise bitwise agreement across invocations.
    uint32_t cmin=UINT32_MAX,cmax=0;
    for(uint64_t seed=seeds.low;seed<=seeds.high;++seed){
        const auto correction=High(uint32_t(0u-period)*uint32_t(seed),uint32_t(seed));
        cmin=std::min(cmin,correction);cmax=std::max(cmax,correction);
    }
    const uint64_t low=uint64_t{seeds.low}+cmin,high=uint64_t{seeds.high}+cmax;
    if((low>>32)!=(high>>32))return {0,UINT32_MAX,period};
    return {uint32_t(low),uint32_t(high),period};
}
// Correctly rounded binary32 operands for the observed 796-word producer.
// Derive the constants with integer RNE, independently of host FP mode.
// 1/796 is a normal binary32 with exponent -10; its significand is RNE(2^33/796).
constexpr uint64_t RoundEven(uint64_t n,uint64_t d) {
    const auto q=n/d,r=n%d;
    return q+(r>d-r || (r==d-r && (q&1u)));
}
inline constexpr uint32_t CanonicalPeriod=796;
inline constexpr uint32_t CanonicalPeriodBits=0x44470000u;
inline constexpr uint32_t CanonicalScaleBits=0x4f7ffffeu;
inline constexpr uint32_t CanonicalSignificand=uint32_t(RoundEven(uint64_t{1}<<33,CanonicalPeriod));
inline constexpr uint32_t CanonicalReciprocalBits=(117u<<23)|(CanonicalSignificand-(1u<<23));
// Product has exponent 22; units are half-integers. Scale=(2^23-1)*512.
inline constexpr uint32_t CanonicalProductSignificand=uint32_t(RoundEven(
    uint64_t{CanonicalSignificand}*((1u<<23)-1u),1u<<23));
inline constexpr uint32_t CanonicalProductBits=(149u<<23)|(CanonicalProductSignificand-(1u<<23));
inline constexpr uint32_t CanonicalSeed=CanonicalProductSignificand/2u;
static_assert(CanonicalReciprocalBits==0x3aa4a9cfu && CanonicalProductBits==0x4aa4a9ceu);
static_assert(CanonicalSeed==5395687u);
constexpr Proof Canonical796() {
    const auto corrected=Corrected(CanonicalSeed,CanonicalPeriod);
    return {corrected,corrected,CanonicalPeriod};
}
static_assert([] {for(uint32_t i=0;i<CanonicalPeriod;++i)if(!Canonical796().Certifies(i))return false;return true;}());
// The same complete guest producer also writes the shared 180-DWORD table.
// 1/180 has exponent -8; the scaled product has exponent 24 (spacing 2).
// Derive both rounded values independently of the host rounding mode.
inline constexpr uint32_t Canonical180PeriodBits=0x43340000u;
inline constexpr uint32_t Canonical180Significand=uint32_t(RoundEven(uint64_t{1}<<31,180));
inline constexpr uint32_t Canonical180ReciprocalBits=(119u<<23)|(Canonical180Significand-(1u<<23));
inline constexpr uint32_t Canonical180ProductSignificand=uint32_t(RoundEven(
    uint64_t{Canonical180Significand}*((1u<<23)-1u),1u<<23));
inline constexpr uint32_t Canonical180ProductBits=(151u<<23)|(Canonical180ProductSignificand-(1u<<23));
inline constexpr uint32_t Canonical180Seed=Canonical180ProductSignificand*2u;
static_assert(Canonical180ReciprocalBits==0x3bb60b61u && Canonical180ProductBits==0x4bb60b60u);
static_assert(Canonical180Seed==23860928u);
constexpr Proof Canonical180() {
    const auto corrected=Corrected(Canonical180Seed,180);
    return {corrected,corrected,180};
}
static_assert([] {for(uint32_t i=0;i<180;++i)if(!Canonical180().Certifies(i))return false;return true;}());
// Constant across dispatches and independent of guest memory. Splitting the
// constexpr calculation into blocks keeps compiler evaluation limits small.
template<uint32_t First, uint32_t Count>
constexpr auto ProofBlock() {
    std::array<Proof,Count> proofs{};
    for (uint32_t j=0;j<Count;++j) proofs[j]=Compile(First+j);
    return proofs;
}
inline constexpr auto TinyProofs = ProofBlock<0,8>();
inline constexpr auto SmallProofs = ProofBlock<8,24>();
inline constexpr auto MediumProofs = ProofBlock<32,96>();
inline constexpr auto LargeProofs = ProofBlock<128,256>();
inline constexpr auto ExtraProofs = ProofBlock<384,413>();
constexpr Proof Lookup(uint32_t period) {
    if (period>MaxPeriod) return {};
    if (period<8) return TinyProofs[period];
    if (period<32) return SmallProofs[period-8];
    if (period<128) return MediumProofs[period-32];
    if (period<384) return LargeProofs[period-128];
    return ExtraProofs[period-384];
}
} // namespace Libs::Graphics::ExactModuloCertificate
