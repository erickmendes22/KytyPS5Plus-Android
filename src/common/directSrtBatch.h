#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace Common::DirectSrtBatch {
// Consecutive semantic reads only. A union can include gaps, but the caller
// must prove the complete union clean and mapped; refusal changes no result.
constexpr size_t MaxWords = 256;
struct Group { uint64_t address; uint32_t bytes; uint16_t first, count; };
struct Plan {
    std::array<uint64_t, MaxWords> addresses;
    std::array<Group, MaxWords> groups;
    size_t words = 0, group_count = 0;
    bool Add(uint64_t address) {
        if (words == MaxWords || (address & 3u) || address > UINT64_MAX - 4u) return false;
        if (group_count && (groups[group_count-1].address >> 12u) == (address >> 12u)) {
            auto& g = groups[group_count-1];
            const auto end = std::max(g.address + g.bytes, address + 4u);
            g.address = std::min(g.address, address);
            g.bytes = static_cast<uint32_t>(end - g.address);
            ++g.count;
        } else {
            groups[group_count++] = {address, 4u, static_cast<uint16_t>(words), 1u};
        }
        addresses[words++] = address;
        return true;
    }
    bool Worthwhile() const { return words >= 8 && group_count <= words / 3; }
};
// The old walker already batches long monotone runs. Count an optimistic
// lower bound on its calls (ignore page splits and refusals) and only attempt
// the new path for fragmented reads. This is admission, not a coherence proof.
template<class Read>
bool HasFragmentedRuns(std::span<const Read> reads) {
    if (reads.size() < 8 || reads.size() > MaxWords) return false;
    size_t calls = 0;
    for (size_t i = 0; i < reads.size();) {
        const auto n = std::max<size_t>({1, reads[i].run_length, reads[i].clean_run_length});
        i += std::min(n, reads.size()-i);
        ++calls;
    }
    return calls >= (reads.size()+1)/2;
}
// Resolver is called under the backing-map lock. The result is scratch, so a
// later refusal cannot expose partial output or change the evaluator's memo.
template<class Resolve>
bool Copy(const Plan& plan, std::span<uint32_t> output, Resolve&& resolve) {
    if (!plan.Worthwhile() || plan.words > MaxWords || plan.group_count > plan.words || output.size() != plan.words) return false;
    size_t next = 0;
    for (size_t g = 0; g < plan.group_count; ++g) {
        const auto& group = plan.groups[g];
        if (group.first != next || !group.count || group.count > plan.words-next ||
            !group.bytes || group.bytes > 4096u - (group.address & 4095u) || group.address > UINT64_MAX-group.bytes) return false;
        const auto* ptr = resolve(group.address, group.bytes);
        if (!ptr) return false;
        for (size_t i = next; i < next + group.count; ++i) {
            const auto a = plan.addresses[i];
            if (a < group.address || a-group.address > group.bytes || group.bytes-(a-group.address) < 4u) return false;
            std::memcpy(&output[i], ptr + (a-group.address), 4);
        }
        next += group.count;
    }
    return next == plan.words;
}
}
