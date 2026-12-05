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
// Correctly rounded binary32: float(1/796) = 0x3aa4a9cf,
// then float(recip * float(2^32 - 512)) = 0x4aa4a9ce = 5395687.
// Only usable when the GPU IR emitted this deterministic seed.
inline constexpr uint32_t MatrixPeriod = 796;
inline constexpr uint32_t MatrixPeriodBits = 0x44470000u;
inline constexpr uint32_t MatrixSeedBits = 0x4aa4a9ceu;
inline constexpr uint32_t MatrixSeed = 5395687;
static_assert(std::bit_cast<float>(MatrixPeriodBits) == float(MatrixPeriod));
static_assert(std::bit_cast<float>(MatrixSeedBits) == float(MatrixSeed));
constexpr Proof MatrixProof() {
    const auto corrected = Corrected(MatrixSeed, MatrixPeriod);
    return {corrected, corrected, MatrixPeriod};
}
static_assert([] {
    for (uint32_t i = 0; i < MatrixPeriod; ++i) {
        if (Index(i, MatrixPeriod, MatrixSeed) != i || !MatrixProof().Certifies(i)) {
            return false;
        }
    }
    return true;
}());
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
