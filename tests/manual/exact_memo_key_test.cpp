#include "graphics/shader/recompiler/ir/passes/ExactMemoKey.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <random>
#include <vector>

using Libs::Graphics::ShaderRecompiler::IR::ExactMemoKey;

// Independent oracle: the full layout and a linear scan for a projected key.
static std::vector<uint32_t> ReferenceKey(const ExactMemoKey& input) {
    std::vector<uint32_t> key;
    key.push_back(static_cast<uint32_t>(input.user_data.size()));
    for (size_t i = 0; i < input.user_data.size(); ++i)
        if (!input.IsProjected() || ((input.user_data_mask >> i) & 1u))
            key.push_back(input.user_data[i]);
    key.push_back(static_cast<uint32_t>(input.shader_base));
    key.push_back(static_cast<uint32_t>(input.shader_base >> 32u));
    key.push_back(static_cast<uint32_t>(input.indirect_args_address));
    key.push_back(static_cast<uint32_t>(input.indirect_args_address >> 32u));
    key.push_back(static_cast<uint32_t>(input.workgroup_counts.size()));
    key.insert(key.end(), input.workgroup_counts.begin(), input.workgroup_counts.end());
    if (input.materialize_policy) key.push_back(input.materialize_policy);
    return key;
}

static uint64_t ReferenceHash(const std::vector<uint32_t>& words) {
    uint64_t hash = 0xcbf29ce484222325ull;
    for (const auto word : words) {
        hash = (hash ^ word) * 0x100000001b3ull;
        hash ^= hash >> 29u;
    }
    return hash;
}

int main() {
    std::mt19937_64 random(0xd5e798);
    std::array<uint32_t, 64> user{};
    std::array<uint32_t, 8> groups{};
    std::vector<uint32_t> stored;
    for (size_t trial = 0; trial < 200000; ++trial) {
        for (auto& word : user) word = static_cast<uint32_t>(random());
        for (auto& word : groups) word = static_cast<uint32_t>(random());
        const auto count = trial % 65u;
        const auto present = count == 64 ? UINT64_MAX : (uint64_t{1} << count) - 1u;
        const auto mask = trial % 2 ? random() & present : UINT64_MAX;
        const ExactMemoKey view{std::span(user).first(count), random(), random(),
                                std::span(groups).first(trial % 9u), mask, static_cast<uint32_t>(trial % 4u)};
        auto expected = ReferenceKey(view);
        view.Assign(stored);
        assert(stored == expected);
        assert(view.Hash() == ReferenceHash(expected));
        assert(view.Matches(expected));
        for (size_t i = 0; i < count; ++i) {
            user[i] ^= 1u;
            assert(view.Matches(expected) == (view.IsProjected() && ((mask >> i) & 1u) == 0));
            user[i] ^= 1u;
        }
        // Equality must reject every changed word independently of hashing,
        // including sizes, both address halves and every dispatch dimension.
        for (auto& word : expected) {
            word ^= 1u;
            assert(!view.Matches(expected));
            word ^= 1u;
        }
        expected.push_back(0u);
        assert(!view.Matches(expected));
        expected.resize(expected.size() - 2u);
        assert(!view.Matches(expected));
        assert(!view.Matches({}));
    }
    std::puts("exact_memo_key: 200000 differential layouts and all-word mutations passed");
}
