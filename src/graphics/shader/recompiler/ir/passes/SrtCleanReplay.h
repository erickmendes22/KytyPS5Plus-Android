#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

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
        return e.ok && e.bytes != 0 && e.address <= UINT64_MAX - e.bytes &&
            mapped(e.address, e.bytes);
    };
    std::array<uint32_t, 16> words {};
    for (size_t i = 0; i < log.entries.size();) {
        const auto& first = log.entries[i];
        if (first.kind == Kind::Mapped) {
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

} // namespace Libs::Graphics::ShaderRecompiler::IR
