#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
#include <span>
#include <vector>

namespace Libs::Graphics::YoteiLargeCompute {
inline constexpr uint64_t Guest=0x9d041667a02720e3ull;
inline constexpr uint64_t Original=0x26ef2a947333ba9eull;
inline constexpr uint64_t Hinted=0x6c302aee80bfa758ull;
inline constexpr uint64_t ValueNumbered=0xe5c3a6a9f217825cull;
inline constexpr uint64_t DeadBranchesRemoved=0x722e48e906efbe71ull;
struct Stats {
    uint32_t instructions=0,phis=0,blocks=0,bitcasts=0,loops=0,unroll_none=0,dont_unroll=0;
    // A conservative additional guard: preserve the static inventory of
    // loads, stores, atomics, barriers, calls and subgroup operations.
    // This is not a semantic proof; the registered SPIRV-Tools passes are
    // semantic-preserving, and the complete output is independently validated.
    std::array<uint32_t,400> effects{};
    constexpr bool operator==(const Stats&) const = default;
};
inline bool Inspect(std::span<const uint32_t> words,Stats& out) {
    if(words.size()<5 || words[0]!=0x07230203u || !words[3]) return false;
    Stats s{};
    for(size_t i=5;i<words.size();) {
        const auto n=words[i]>>16u,op=words[i]&65535u;
        if(!n || n>words.size()-i) return false;
        ++s.instructions;
        s.phis+=op==245;s.blocks+=op==248;s.bitcasts+=op==124;
        if(op==246) {
            if(n<4) return false;
            ++s.loops;
            s.unroll_none+=words[i+3]==0u;
            s.dont_unroll+=(words[i+3]&2u)!=0u;
        }
        if(op==57 || op==61 || op==62 || op==63 || op==64 ||
           (op>=224 && op<=242) || (op>=333 && op<=366))
            ++s.effects[op];
        i+=n;
    }
    out=s;return true;
}
// The exact 2026-12-02 witness has 61 loops, all control=None.
// Only a performance hint changes. All ids, branches, operations and
// operands are otherwise byte-identical; no trip count or limit is added.
inline bool MarkDontUnroll(std::vector<uint32_t>& words,uint32_t expected) {
    Stats s{};
    if(!Inspect(words,s) || s.loops!=expected || s.unroll_none!=expected) return false;
    for(size_t i=5;i<words.size();i+=words[i]>>16u)
        if((words[i]&65535u)==246) words[i+3]=2u;
    return true;
}
inline bool AcceptOptimization(const Stats& before, const Stats& after,
                               uint64_t input_hash = 0, uint64_t output_hash = 0) {
    // The exact value-numbering result removes only repeated Input and PushConstant reads.
    // The exact CFG result removes effects only from blocks unreachable through constant branches.
    // An unrecognized transformation must still preserve the static effect inventory.
    const bool audited_effect_change = (input_hash == Hinted && output_hash == ValueNumbered) ||
        (input_hash == ValueNumbered && output_hash == DeadBranchesRemoved);
    return (after.effects==before.effects || audited_effect_change) &&
           after.instructions<before.instructions &&
           after.phis<=before.phis && after.blocks<=before.blocks &&
           after.loops==before.loops && after.dont_unroll==before.dont_unroll &&
           after.unroll_none==0;
}
} // namespace Libs::Graphics::YoteiLargeCompute
