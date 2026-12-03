#pragma once
#include "common/srtBatchCompare.h"
#include "graphics/host_gpu/renderer/demonsSrtRetry.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {

// Replay only successful exact accesses, using a non-mutating reader that
// refuses native ownership. Combine contiguous words without reading gaps.
template <class Log, class Read, class Mapped>
bool MatchCleanSrtLog(const Log& log, Read&& read, Mapped&& mapped) {
    using Kind = typename Log::Kind;
    if (!log.complete || log.merge_adjacent) return false;
    const auto valid_read = [&](const auto& e) {
        return e.ok && (e.kind == Kind::Ordinary || e.kind == Kind::Spec || e.kind == Kind::Branch) &&
            e.bytes != 0 && e.bytes <= 64 && (e.bytes & 3u) == 0 &&
            e.address <= UINT64_MAX - e.bytes &&
            e.value_offset <= log.values.size() &&
            e.bytes <= log.values.size() - e.value_offset;
    };
    const auto valid_map = [&](const auto& e) {
        return e.bytes != 0 && e.address <= UINT64_MAX - e.bytes &&
            mapped(e.address, e.bytes) == e.ok;
    };
    std::array<uint32_t, 16> words {};
    for (size_t i = 0; i < log.entries.size();) {
        const auto& first = log.entries[i];
        if (first.kind == Kind::Mapped) {
            // The common scalar-table shape alternates a successful mapping
            // probe and read of exactly the same bytes. Prove the contiguous
            // union once (a mapped union implies every subrange is mapped).
            size_t last = i;
            uint64_t end = first.address;
            while (last + 1 < log.entries.size()) {
                const auto& map = log.entries[last];
                const auto& e = log.entries[last + 1];
                if (map.kind != Kind::Mapped || !map.ok || !valid_read(e) ||
                    map.address != end || map.address != e.address || map.bytes != e.bytes ||
                    (last != i && e.kind != log.entries[i + 1].kind) ||
                    e.address + e.bytes - first.address > 64 ||
                    first.address / 4096 != (e.address + e.bytes - 1) / 4096) break;
                end = e.address + e.bytes;
                last += 2;
            }
            if (last > i + 2 && mapped(first.address, end - first.address)) {
                if (!read(first.address, std::span(words).first((end - first.address) / 4))) return false;
                const auto* actual = reinterpret_cast<const uint8_t*>(words.data());
                for (size_t k = i + 1; k < last; k += 2) {
                    const auto& e = log.entries[k];
                    if (std::memcmp(actual + (e.address - first.address),
                                    log.values.data() + e.value_offset, e.bytes) != 0) return false;
                }
                i = last;
                continue;
            }
            if (!valid_map(first)) return false;
            ++i;
            continue;
        }
        if (!valid_read(first)) return false;
        uint64_t end = first.address + first.bytes;
        size_t last = i + 1;
        while (last < log.entries.size()) {
            size_t next = last;
            while (next < log.entries.size() && log.entries[next].kind == Kind::Mapped) ++next;
            if (next == log.entries.size()) break;
            const auto& e = log.entries[next];
            if (!valid_read(e) || e.kind != first.kind || e.address != end ||
                e.address + e.bytes - first.address > 64 ||
                first.address / 4096 != (e.address + e.bytes - 1) / 4096) break;
            for (size_t m = last; m < next; ++m) {
                if (!valid_map(log.entries[m])) return false;
            }
            end = e.address + e.bytes;
            last = next + 1;
        }
        if (!read(first.address, std::span(words).first((end - first.address) / 4))) return false;
        const auto* actual = reinterpret_cast<const uint8_t*>(words.data());
        for (size_t k = i; k < last; ++k) {
            const auto& e = log.entries[k];
            if (e.kind == Kind::Mapped) continue;
            if (std::memcmp(actual + (e.address - first.address),
                            log.values.data() + e.value_offset, e.bytes) != 0) return false;
        }
        i = last;
    }
    return true;
}

// Immutable read-log structure, compiled only at the first matching
// key of an admitted exact memo entry. It contains addresses/offsets, never retained current guest bytes.
// The wide reader must be non-mutating: reject a union with native ownership
// or missing mappings before copying anything. Refused unions run the original
// 64-byte matcher, so unrelated dirty bytes in a gap cannot lose a valid hit.
struct CleanSrtReplayPlan {
    static constexpr uint32_t PageBytes = 4096;
    // Bound copy amplification: two isolated DWORDs must not cause a whole
    // page copy merely because both ends are mapped and clean. A stride64
    // table remains eligible (its four-byte reads have 60-byte gaps).
    static constexpr uint32_t MaxGapBytes = 64;
    struct Run {
        uint64_t address = 0;
        uint32_t bytes = 0;
        uint32_t first = 0, count = 0; // alternating successful map/read entries
    };
    std::vector<Run> runs;
    bool valid = false, compiled = false;
    ::Common::SrtBatchCompare::Plan batch;
    mutable ::Libs::Graphics::DemonsSrtRetry batch_retry;

    void Clear() { runs.clear(); batch.Clear(); batch_retry.Success(); valid = false; compiled = false; }

    template<class Log>
    [[nodiscard]] bool SameShape(const Log& old_log, const Log& next) const {
        if (!compiled || old_log.complete != next.complete ||
            old_log.merge_adjacent != next.merge_adjacent ||
            old_log.values.size() != next.values.size() || old_log.entries.size() != next.entries.size())
            return false;
        for (size_t i = 0; i < old_log.entries.size(); ++i) {
            const auto& a = old_log.entries[i];
            const auto& b = next.entries[i];
            if (a.address != b.address || a.bytes != b.bytes || a.value_offset != b.value_offset ||
                a.kind != b.kind || a.ok != b.ok) return false;
        }
        return true;
    }

    template<class Log>
    void Compile(const Log& log) {
        using Kind = typename Log::Kind;
        Clear();
        compiled = true;
        batch.Compile(log);
        if (!log.complete || log.merge_adjacent || (log.entries.size() & 1u) != 0u) return;
        bool grouped = false;
        // Reject an uncommon shape as a whole; the existing matcher remains
        // the authority for map-only, host, failed and non-paired accesses.
        for (size_t i = 0; i < log.entries.size(); i += 2) {
            const auto& map = log.entries[i];
            const auto& read = log.entries[i + 1];
            if (map.kind != Kind::Mapped || !map.ok || !read.ok ||
                (read.kind != Kind::Ordinary && read.kind != Kind::Spec && read.kind != Kind::Branch) ||
                read.bytes == 0 || read.bytes > 64 || (read.bytes & 3u) != 0u ||
                read.address > UINT64_MAX - read.bytes ||
                map.address != read.address || map.bytes != read.bytes ||
                read.value_offset > log.values.size() ||
                read.bytes > log.values.size() - read.value_offset) {
                runs.clear();
                return;
            }
            if (!runs.empty()) {
                auto& run = runs.back();
                const auto& previous = log.entries[i - 1];
                const auto end = read.address + read.bytes;
                // Preserve address and callback-kind order. In particular do
                // not sort repeated reads, dependent pointers or branch reads.
                if (read.kind == previous.kind && read.address >= run.address + run.bytes &&
                    read.address - (run.address + run.bytes) <= MaxGapBytes &&
                    run.address / PageBytes == (end - 1) / PageBytes &&
                    ((end - run.address) & 3u) == 0u) {
                    run.bytes = static_cast<uint32_t>(end - run.address);
                    run.count += 2;
                    grouped = true;
                    continue;
                }
            }
            runs.push_back({read.address, read.bytes, static_cast<uint32_t>(i), 2});
        }
        // No merged reads: keep the original matcher, without its 4KiB
        // scratch buffer. compiled stays true to avoid rebuilding this plan.
        valid = grouped;
    }
};

template<class Log, class Read, class Mapped, class WideRead>
bool MatchCompiledCleanSrtLog(const Log& log, const CleanSrtReplayPlan& plan,
                             Read&& read, Mapped&& mapped, WideRead&& wide_read) {
    if (!log.complete || log.merge_adjacent) return false;
    if (!plan.valid) return MatchCleanSrtLog(log, read, mapped);
    struct View {
        using Kind [[maybe_unused]] = typename Log::Kind;
        bool complete = true, merge_adjacent = false;
        std::span<const typename Log::Entry> entries;
        std::span<const uint8_t> values;
    };
    // No initialization: successful readers must fill every requested word.
    std::array<uint32_t, CleanSrtReplayPlan::PageBytes / sizeof(uint32_t)> words;
    for (const auto& run : plan.runs) {
        const auto target = std::span(words).first(run.bytes / sizeof(uint32_t));
        bool copied = false;
        if (run.count == 2) {
            if (!mapped(run.address, run.bytes) || !read(run.address, target)) return false;
            copied = true;
        } else if (mapped(run.address, run.bytes)) {
            copied = wide_read(run.address, target);
        }
        if (!copied) {
            const View view{true, false,
                std::span(log.entries).subspan(run.first, run.count), log.values};
            if (!MatchCleanSrtLog(view, read, mapped)) return false;
            continue;
        }
        const auto* actual = reinterpret_cast<const uint8_t*>(words.data());
        for (size_t i = run.first + 1, end = run.first + run.count; i < end; i += 2) {
            const auto& entry = log.entries[i];
            if (std::memcmp(actual + (entry.address - run.address),
                            log.values.data() + entry.value_offset, entry.bytes) != 0) return false;
        }
    }
    return true;
}

} // namespace Libs::Graphics::ShaderRecompiler::IR
