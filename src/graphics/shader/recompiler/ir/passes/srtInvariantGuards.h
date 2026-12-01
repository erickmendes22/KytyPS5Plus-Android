#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {
// A resource-free region may be skipped only when every exit reaches the
// same next resource-bearing (or non-equivalent) block, or terminates.
// Unresolved cycles, malformed graphs and oversized plans retain the old walk.
template<class Blocks>
std::vector<uint8_t> CompileInvariantSrtGuards(const Blocks& blocks) {
    const auto n = static_cast<uint32_t>(blocks.size());
    if (blocks.empty() || blocks.size() > 4096) return {};
    constexpr uint32_t Unknown = UINT32_MAX, Terminal = UINT32_MAX - 1;
    std::vector<uint8_t> skip(n, 0);
    std::vector<uint32_t> frontier(n, Unknown), remaining(n), queue;
    std::vector<std::vector<uint32_t>> predecessors(n);
    size_t edges = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const auto& b = blocks[i];
        if ((!b.condition.IsEmpty() && b.successors.size() != 2) ||
            b.successors.size() > 16384 - edges) return {};
        edges += b.successors.size();
        for (auto next: b.successors) {
            if (next >= n) return {};
            predecessors[next].push_back(i);
        }
        remaining[i] = static_cast<uint32_t>(b.successors.size());
        if (!b.sources.empty() || !b.srt_reads.empty()) frontier[i] = i;
        else if (b.successors.empty()) frontier[i] = Terminal;
        if (frontier[i] != Unknown) queue.push_back(i);
    }
    for (size_t k = 0; k < queue.size(); ++k) {
        for (auto pred: predecessors[queue[k]]) {
            if (frontier[pred] != Unknown || --remaining[pred] != 0) continue;
            const auto& next = blocks[pred].successors;
            const auto first = frontier[next.front()];
            frontier[pred] = first;
            for (auto child: next) if (frontier[child] != first) { frontier[pred] = pred; break; }
            queue.push_back(pred);
        }
    }
    for (uint32_t i = 0; i < n; ++i) {
        const auto& b = blocks[i];
        if (!b.condition.IsEmpty()) {
            const auto left = frontier[b.successors[0]], right = frontier[b.successors[1]];
            skip[i] = left != Unknown && left == right;
        }
    }
    return skip;
}
} // namespace Libs::Graphics::ShaderRecompiler::IR
