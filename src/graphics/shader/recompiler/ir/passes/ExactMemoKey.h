#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {

// A view of the exact-memo inputs. A plan may exclude user words proven absent
// from every retained CPU expression; every other field remains fully exact.
// Stored keys still capture all words before readers run. The dependency mask
// is fixed for one memo's plan, and the hash is only an index, never equality.
struct ExactMemoKey {
    std::span<const uint32_t> user_data;
    uint64_t shader_base;
    uint64_t indirect_args_address;
    std::span<const uint32_t> workgroup_counts;
    uint64_t user_data_mask = UINT64_MAX;

    [[nodiscard]] bool Projected() const {
        if (user_data.size() > 64) return false;
        const uint64_t active = user_data.size() == 64 ? UINT64_MAX
            : (uint64_t{1} << user_data.size()) - 1;
        return (active & user_data_mask) != active;
    }

    template<class Append>
    void AppendUserData(Append&& append) const {
        if (!Projected()) {
            for (const auto word : user_data) append(word);
            return;
        }
        uint64_t bits = user_data_mask & (user_data.size() == 64 ? UINT64_MAX
            : (uint64_t{1} << user_data.size()) - 1);
        while (bits) {
            const auto index = std::countr_zero(bits);
            append(user_data[index]);
            bits &= bits - 1;
        }
    }

    // A projected hit may carry new GPU-only payload. Preserve every relevant
    // word exactly as the prior exact-memo hit did, even if a validation
    // callback changed the caller's live span while reading memory.
    void RefreshExcluded(std::span<uint32_t> snapshot) const {
        if (!Projected() || snapshot.size() != user_data.size()) return;
        uint64_t bits = ~user_data_mask & (user_data.size() == 64 ? UINT64_MAX
            : (uint64_t{1} << user_data.size()) - 1);
        while (bits) {
            const auto index = std::countr_zero(bits);
            snapshot[index] = user_data[index];
            bits &= bits - 1;
        }
    }

    // Used only for an already matched projected key, before any validation
    // callback, to distinguish hits enabled by projection from ordinary hits.
    [[nodiscard]] bool ExcludedDiffer(std::span<const uint32_t> key) const {
        if (!Projected() || key.size() != WordCount()) return false;
        uint64_t bits = ~user_data_mask & (user_data.size() == 64 ? UINT64_MAX
            : (uint64_t{1} << user_data.size()) - 1);
        while (bits) {
            const auto index = std::countr_zero(bits);
            if (user_data[index] != key[index + 1u]) return true;
            bits &= bits - 1;
        }
        return false;
    }

    [[nodiscard]] size_t WordCount() const {
        return user_data.size() + workgroup_counts.size() + 6u;
    }

    [[nodiscard]] uint64_t Hash() const {
        uint64_t hash = 0xcbf29ce484222325ull;
        const auto append = [&](uint32_t word) {
            hash = (hash ^ word) * 0x100000001b3ull;
            hash ^= hash >> 29u;
        };
        append(static_cast<uint32_t>(user_data.size()));
        AppendUserData(append);
        append(static_cast<uint32_t>(shader_base));
        append(static_cast<uint32_t>(shader_base >> 32u));
        append(static_cast<uint32_t>(indirect_args_address));
        append(static_cast<uint32_t>(indirect_args_address >> 32u));
        append(static_cast<uint32_t>(workgroup_counts.size()));
        for (const auto word : workgroup_counts) append(word);
        return hash;
    }

    [[nodiscard]] bool Matches(std::span<const uint32_t> key) const {
        if (key.size() != WordCount() || key[0] != static_cast<uint32_t>(user_data.size())) return false;
        if (!Projected()) {
            if (!std::equal(user_data.begin(), user_data.end(), key.begin() + 1)) return false;
        } else {
            uint64_t bits = user_data_mask & (user_data.size() == 64 ? UINT64_MAX
                : (uint64_t{1} << user_data.size()) - 1);
            while (bits) {
                const auto index = std::countr_zero(bits);
                if (user_data[index] != key[index + 1u]) return false;
                bits &= bits - 1;
            }
        }
        const auto base = user_data.size() + 1u;
        return key[base] == static_cast<uint32_t>(shader_base) &&
               key[base + 1u] == static_cast<uint32_t>(shader_base >> 32u) &&
               key[base + 2u] == static_cast<uint32_t>(indirect_args_address) &&
               key[base + 3u] == static_cast<uint32_t>(indirect_args_address >> 32u) &&
               key[base + 4u] == static_cast<uint32_t>(workgroup_counts.size()) &&
               std::equal(workgroup_counts.begin(), workgroup_counts.end(), key.begin() + base + 5u);
    }

    // Call before any reader: callbacks may change the input spans. An
    // existing matching entry already owns the same pre-reader snapshot.
    void Assign(std::vector<uint32_t>& key) const {
        key.resize(WordCount());
        key[0] = static_cast<uint32_t>(user_data.size());
        std::copy(user_data.begin(), user_data.end(), key.begin() + 1);
        const auto base = user_data.size() + 1u;
        key[base] = static_cast<uint32_t>(shader_base);
        key[base + 1u] = static_cast<uint32_t>(shader_base >> 32u);
        key[base + 2u] = static_cast<uint32_t>(indirect_args_address);
        key[base + 3u] = static_cast<uint32_t>(indirect_args_address >> 32u);
        key[base + 4u] = static_cast<uint32_t>(workgroup_counts.size());
        std::copy(workgroup_counts.begin(), workgroup_counts.end(), key.begin() + base + 5u);
    }
};

} // namespace Libs::Graphics::ShaderRecompiler::IR
