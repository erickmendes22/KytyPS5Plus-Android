#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {

// A view of the complete exact-memo key. Hashing and lookup need not first
// copy the input words into a temporary vector. Equality checks every contributing
// word; the hash is only an index, never a proof that two inputs are equal.
struct ExactMemoKey {
    std::span<const uint32_t> user_data;
    uint64_t shader_base;
    uint64_t indirect_args_address;
    std::span<const uint32_t> workgroup_counts;
    uint64_t user_data_mask = UINT64_MAX; // full key or a plan-certified subset
    uint32_t materialize_policy = 0; // optional plan/dispatch-local host-only work

    [[nodiscard]] bool IsProjected() const { return user_data_mask != UINT64_MAX; }

    template<class Visit>
    bool VisitUserData(Visit&& visit) const {
        if (!IsProjected()) {
            for (const auto word : user_data) if (!visit(word)) return false;
        } else {
            for (auto bits = user_data_mask; bits != 0; bits &= bits - 1u)
                if (!visit(user_data[std::countr_zero(bits)])) return false;
        }
        return true;
    }

    [[nodiscard]] size_t WordCount() const {
        const auto count = IsProjected() ? size_t(std::popcount(user_data_mask)) : user_data.size();
        return count + workgroup_counts.size() + 6u + (materialize_policy != 0);
    }

    [[nodiscard]] uint64_t Hash() const {
        uint64_t hash = 0xcbf29ce484222325ull;
        const auto append = [&](uint32_t word) {
            hash = (hash ^ word) * 0x100000001b3ull;
            hash ^= hash >> 29u;
        };
        append(static_cast<uint32_t>(user_data.size()));
        VisitUserData([&](uint32_t word) { append(word); return true; });
        append(static_cast<uint32_t>(shader_base));
        append(static_cast<uint32_t>(shader_base >> 32u));
        append(static_cast<uint32_t>(indirect_args_address));
        append(static_cast<uint32_t>(indirect_args_address >> 32u));
        append(static_cast<uint32_t>(workgroup_counts.size()));
        for (const auto word : workgroup_counts) append(word);
        if (materialize_policy) append(materialize_policy);
        return hash;
    }

    [[nodiscard]] bool Matches(std::span<const uint32_t> key) const {
        if (key.size() != WordCount() || key[0] != static_cast<uint32_t>(user_data.size())) return false;
        size_t base = 1;
        if (!VisitUserData([&](uint32_t word) { return word == key[base++]; })) return false;
        return key[base] == static_cast<uint32_t>(shader_base) &&
               key[base + 1u] == static_cast<uint32_t>(shader_base >> 32u) &&
               key[base + 2u] == static_cast<uint32_t>(indirect_args_address) &&
               key[base + 3u] == static_cast<uint32_t>(indirect_args_address >> 32u) &&
               key[base + 4u] == static_cast<uint32_t>(workgroup_counts.size()) &&
               std::equal(workgroup_counts.begin(), workgroup_counts.end(), key.begin() + base + 5u) &&
               (!materialize_policy || key.back() == materialize_policy);
    }

    // Call before any reader: callbacks may change the input spans. An
    // existing matching entry already owns the same pre-reader snapshot.
    void Assign(std::vector<uint32_t>& key) const {
        key.resize(WordCount());
        key[0] = static_cast<uint32_t>(user_data.size());
        size_t base = 1;
        VisitUserData([&](uint32_t word) { key[base++] = word; return true; });
        key[base] = static_cast<uint32_t>(shader_base);
        key[base + 1u] = static_cast<uint32_t>(shader_base >> 32u);
        key[base + 2u] = static_cast<uint32_t>(indirect_args_address);
        key[base + 3u] = static_cast<uint32_t>(indirect_args_address >> 32u);
        key[base + 4u] = static_cast<uint32_t>(workgroup_counts.size());
        std::copy(workgroup_counts.begin(), workgroup_counts.end(), key.begin() + base + 5u);
        if (materialize_policy) key.back() = materialize_policy;
    }
};

} // namespace Libs::Graphics::ShaderRecompiler::IR
