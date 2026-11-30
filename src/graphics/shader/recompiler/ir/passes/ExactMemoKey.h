#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {

// A view of the complete exact-memo key. Hashing and lookup need not first
// copy the input words into a temporary vector. Equality still checks every
// word; the hash is only an index, never a proof that two inputs are equal.
struct ExactMemoKey {
    std::span<const uint32_t> user_data;
    uint64_t shader_base;
    uint64_t indirect_args_address;
    std::span<const uint32_t> workgroup_counts;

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
        for (const auto word : user_data) append(word);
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
        if (!std::equal(user_data.begin(), user_data.end(), key.begin() + 1)) return false;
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
