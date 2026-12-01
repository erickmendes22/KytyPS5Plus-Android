#ifndef KYTY_SHADER_SRT_GPU_WORD_RUNTIME_H_
#define KYTY_SHADER_SRT_GPU_WORD_RUNTIME_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {

// Performance admission only: no bytes, ownership or addresses survive a draw.
// The serial GPU thread shares this hint between materialization and binding.
class SrtGpuWordAdmission {
    struct Entry {
        uint64_t shader = 0;
        uint32_t stage = 0, zero_streak = 0, cooldown = 0;
        bool valid = false;
    };
    static Entry& Slot(uint64_t shader, uint32_t stage) {
        thread_local std::array<Entry, 128> entries {};
        auto& entry = entries[(shader ^ (shader >> 32u) ^ stage) & 127u];
        if (!entry.valid || entry.shader != shader || entry.stage != stage)
            entry = {shader, stage, 0, 0, true};
        return entry;
    }
public:
    static bool MayDefer(uint64_t shader, uint32_t stage) {
        return Slot(shader, stage).cooldown == 0;
    }
    static bool BeginDraw(uint64_t shader, uint32_t stage) {
        auto& entry = Slot(shader, stage);
        if (entry.cooldown == 0) return true;
        --entry.cooldown;
        return false;
    }
    static void Observe(uint64_t shader, uint32_t stage, uint32_t queried, uint32_t resident) {
        if (queried == 0) return;
        auto& entry = Slot(shader, stage);
        if (resident != 0) {
            entry.zero_streak = 0;
        } else if (++entry.zero_streak == 4) {
            entry.zero_streak = 0;
            entry.cooldown = 128;
        }
    }
};

// Per-preparation state. CPU fallbacks are sticky through rebinds; GPU choices
// are checked again. The source flat always contains guest addresses, never BDA.
// Word is the shader ABI {slot,address_lo,address_hi}; templating keeps this
// contract independently testable without a Vulkan/renderer dependency.
class SrtGpuWordBindings {
    enum class Mode : uint8_t { Unknown, Gpu, Cpu, Failed };
    struct Entry {
        uint64_t guest = 0;
        uint32_t value = 0;
        Mode mode = Mode::Unknown;
    };
    std::vector<Entry> m_entries;
    std::vector<std::pair<uint64_t, uint32_t>> m_pending;
    const void* m_snapshot = nullptr;
public:
    struct Stats {
        uint32_t resident = 0, fallback_reads = 0, clean_runs = 0, range_probes = 0;
    } stats;
    bool allow_probe = true;
    bool admission_reported = false;
    bool uses_snapshot = false;

    void Reset(const void* snapshot, size_t count, bool has_deferred = true) {
        m_snapshot = snapshot;
        m_entries.assign(has_deferred ? count : 0, {});
        m_pending.clear();
        stats = {};
        allow_probe = true;
        admission_reported = false;
        uses_snapshot = !has_deferred;
    }

    template<class Word, class Mapped, class Resident, class Clean, class Read>
    bool Resolve(const void* snapshot, std::span<const Word> words,
                 std::span<const uint32_t> source, std::vector<uint32_t>& upload,
                 Mapped&& mapped, Resident&& resident, Clean&& clean, Read&& read) {
        if (snapshot != m_snapshot || words.size() != m_entries.size()) return false;
        m_pending.clear();
        bool has_guest = false;
        for (uint32_t i = 0; i < words.size(); ++i) {
            const auto& word = words[i];
            auto& entry = m_entries[i];
            if (word.slot >= source.size() || word.address_lo >= source.size() ||
                word.address_hi >= source.size() || word.address_hi != word.address_lo + 1u)
                return false;
            const uint64_t guest = uint64_t {source[word.address_lo]} |
                                   (uint64_t {source[word.address_hi]} << 32u);
            if (entry.mode == Mode::Failed ||
                (entry.mode != Mode::Unknown && entry.guest != guest)) return false;
            entry.guest = guest;
            has_guest |= guest != 0;
            if (entry.mode == Mode::Cpu) continue;
            if (guest == 0) {
                entry.mode = Mode::Cpu;
                entry.value = source[word.slot];
                continue;
            }
            if ((guest & 3u) != 0 || guest > UINT64_MAX - 4u) return false;
            m_pending.emplace_back(guest, i);
        }
        uses_snapshot = !has_guest;
        if (uses_snapshot) {
            upload.clear();
            stats.resident = 0;
            return true;
        }
        // Group only consecutive guest words in the original slot order.
        // A coherent fallback can publish later ranges: it must finish before
        // a later clean group copies bytes. Recheck every surviving GPU choice
        // after such callbacks; each round consumes at least one CPU fallback.
        bool read_any;
        do {
            read_any = false;
            for (size_t first = 0; first < m_pending.size();) {
                if (m_entries[m_pending[first].second].mode == Mode::Cpu) {
                    ++first;
                    continue;
                }
                size_t last = first;
                const auto begin = m_pending[first].first;
                while (last + 1 < m_pending.size() &&
                       last - first + 1u < 16u &&
                       m_pending[last + 1].first == begin + 4u * (last - first + 1u) &&
                       (m_pending[last + 1].first >> 12u) == (begin >> 12u) &&
                       m_entries[m_pending[last + 1].second].mode != Mode::Cpu) ++last;
                const auto bytes = 4u * (last - first + 1u);
                if (allow_probe) ++stats.range_probes;
                const bool ok = allow_probe && resident(begin, bytes);
                std::array<uint32_t, 16> values {};
                // False never commits a partial output. Coherent callbacks
                // below retain the same per-leaf refusal/zero policy as before.
                const bool copied = !ok && mapped(begin, bytes) &&
                    clean(begin, std::span {values.data(), last - first + 1u});
                if (copied) ++stats.clean_runs;
                for (size_t j = first; j <= last; ++j) {
                    auto& entry = m_entries[m_pending[j].second];
                    if (ok) {
                        entry.mode = Mode::Gpu;
                        continue;
                    }
                    entry.value = copied ? values[j - first] : 0;
                    if (!copied && mapped(entry.guest, sizeof(uint32_t))) {
                        ++stats.fallback_reads;
                        read_any = true;
                        if (!read(entry.guest, entry.value)) {
                            entry.mode = Mode::Failed;
                            return false;
                        }
                    }
                    entry.mode = Mode::Cpu;
                }
                first = last + 1;
            }
        } while (read_any);

        upload.assign(source.begin(), source.end());
        stats.resident = 0;
        for (size_t i = 0; i < words.size(); ++i) {
            const auto& word = words[i];
            const auto& entry = m_entries[i];
            if (entry.mode == Mode::Gpu) {
                ++stats.resident;
                upload[word.slot] = 0;
            } else {
                upload[word.slot] = entry.value;
                upload[word.address_lo] = upload[word.address_hi] = 0;
            }
        }
        return true;
    }
};

} // namespace Libs::Graphics::ShaderRecompiler::IR
#endif
