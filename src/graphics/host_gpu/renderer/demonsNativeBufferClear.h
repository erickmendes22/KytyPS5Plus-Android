#pragma once

#include "graphics/host_gpu/renderer/ExactSmallProducerRead.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

namespace Libs::Graphics::DemonsNativeBufferClear {

inline constexpr uint64_t Shader = 0x7cbb6b7bf8165d80ull;
inline constexpr uint32_t Words = 180;
inline constexpr uint32_t FirstWord = 168;
inline constexpr uint64_t AddressMask = (uint64_t{1} << 48) - 1;
inline constexpr std::array<uint32_t, 28> Code {
    0xbfa00001, 0xd7460000, 0x04010c02, 0xf4080000, 0xfa000000, 0xbf8cc07f, 0xf4041a80,
    0xfa000000, 0xf4080001, 0xfa0002a0, 0xbf8cc07f, 0x7da8006a, 0xbf880005, 0x4a0200ff,
    0x00002000, 0x7e040280, 0xe0102000, 0x80000201, 0xbefe04c1, 0x7da8006b, 0xbf880005,
    0xd7460000, 0x020d0700, 0x7e020280, 0xe0102000, 0x80000100, 0xbf810000, 0x00000000,
};

inline bool MatchesCode(uint64_t hash, std::span<const uint32_t> code) {
    return hash == Shader && code.size() == Code.size() && std::ranges::equal(code, Code);
}

inline uint64_t ScalarAddress(uint32_t low, uint32_t high) {
    return ((uint64_t{high} << 32) | low) & (AddressMask & ~uint64_t{3});
}

using Descriptor = std::array<uint32_t, 4>;

// The shared producer domain for (180, 168, 180) has two tuples:
// indices 168..171 together, or four out-of-range loads (zero).
// The live GPU descriptor still decides whether to write.
inline bool WritableCandidate(const ExactSmallProducer::ReadRecord& record, uint64_t address,
                              Descriptor& descriptor) {
    if (!record.proof.Valid() || record.proof.period != Words ||
        record.destination.bytes != Words * 4 || !record.CoversSampler(address) ||
        address - record.destination.address != FirstWord * 4) return false;
    for(size_t i=FirstWord;i<FirstWord+descriptor.size();++i)
        if(!record.source_availability.Has(i))return false;
    std::copy_n(record.source.begin() + FirstWord, descriptor.size(), descriptor.begin());
    // Unswizzled four-byte records, R32_UINT, DstSelX=R, ordinary buffer OOB rules.
    return descriptor[1] >> 16 == 4 && descriptor[2] != 0 && descriptor[3] == 0x00014004 &&
           descriptor[0] % 4 == 0;
}

// Maximum covered work must not overflow either guest index expression.
inline constexpr uint32_t MaxInvocations = UINT32_MAX / 8;
inline constexpr uint32_t LocalSize = 64;

constexpr uint32_t DispatchInvocations(uint32_t mode, uint32_t x, uint32_t groups,
                                       uint32_t max_groups) {
    constexpr uint32_t base = 0x41;
    constexpr uint32_t thread_dimensions = 1u << 5;
    constexpr uint32_t scheduling_flags = 0x2018;
    if ((mode & ~(thread_dimensions | scheduling_flags)) != base || x == 0 ||
        groups == 0 || groups > max_groups || groups > MaxInvocations / LocalSize) return 0;
    const auto threads = (mode & thread_dimensions) != 0;
    const auto needed_groups = threads ? 1 + (x - 1) / LocalSize : x;
    if (groups != needed_groups) return 0;
    return threads ? x : groups * LocalSize;
}

struct Limits {
    uint64_t native = 0;
    std::array<uint32_t, 2> backing{};
};

struct Bindings {
    uint64_t live = 0;
    uint64_t destination = 0;
    uint64_t guest_destination = 0;
    Descriptor expected{};
    Limits limits{};
};
} // namespace Libs::Graphics::DemonsNativeBufferClear
