#include "graphics/host_gpu/renderer/ExactSmallProducerRead.h"

#include <cassert>
#include <cstdio>
#include <random>

using namespace Libs::Graphics;

int main() {
    constexpr uint32_t words = 796;
    std::array<uint32_t, words> source {};
    for (uint32_t i = 0; i < words; ++i) source[i] = 0xa0000000u | i;
    std::mt19937 random(902);
    uint64_t checked = 0;
    std::size_t max_candidates = 0;
    for (uint32_t period = 2; period <= words; ++period) {
        const auto seeds = ExactModuloCertificate::BoundSeeds(period);
        const auto seed = [&] { return seeds.low + random() % (seeds.high - seeds.low + 1u); };
        for (auto first: {0u, 27u, 31u, 48u, 196u, 512u, 760u, 768u, words - 8}) {
            const auto domain = ProducerSamplerDomain::BuildIndexDomain<8>(period, first, words);
            const auto candidates = ProducerSamplerDomain::Mirror(source, domain);
            assert(!candidates.empty());
            max_candidates = std::max(candidates.size(), max_candidates);
            for (uint32_t wave_size: {32u, 64u}) {
                for (int trial = 0; trial < 32; ++trial) {
                    std::array<uint32_t, 8> image {};
                    uint32_t wave = UINT32_MAX;
                    uint32_t correction = 0;
                    for (uint32_t word = 0; word < image.size(); ++word) {
                        const uint32_t lane = first + word;
                        if (lane / wave_size != wave) {
                            wave = lane / wave_size;
                            const uint32_t leader = seed();
                            correction = uint32_t((uint64_t(uint32_t(0u - period) * leader) * leader) >> 32);
                        }
                        const uint32_t reciprocal = uint32_t(seed()) + correction;
                        uint32_t index = lane - period * uint32_t((uint64_t(reciprocal) * lane) >> 32);
                        if (index >= period) index -= period;
                        if (index >= period) index -= period;
                        image[word] = index < source.size() ? source[index] : 0u;
                    }
                    assert(std::ranges::binary_search(candidates, image));
                    ++checked;
                }
            }
            for (std::size_t word = 0; word < 8; ++word) {
                auto mismatch = candidates.front();
                mismatch[word] ^= 0x01000000u;
                assert(!std::ranges::binary_search(candidates, mismatch));
            }
        }
    }
    assert(ProducerSamplerDomain::BuildIndexDomain<8>(796, words - 7, words).empty());
    assert(ProducerSamplerDomain::BuildIndexDomain<8>(0, 0, words).empty());
    {
        ExactSmallProducer::ReadTable records;
        constexpr uint64_t destination = 0x208880010;
        const ExactSmallProducer::Shape shape {
            {0x200300a00, sizeof(source)}, {destination, sizeof(source)},
            {0x2174ff4f8, 16}, words, 13};
        const std::array params {words, words, 0u, 0u};
        assert(records.Arm(shape, source, params, {1, 2}, 16, 3));
        auto* record = records.Find(destination, 4);
        assert(record && record->writer == 16 && records.HasWholeTable());
        for (const auto offset: {760u, 768u}) {
            const auto& candidates = record->ImageMirror(destination + 4 * offset);
            assert(candidates.size() == 2);
            std::array<uint32_t, 8> exact {};
            std::copy_n(source.begin() + offset, exact.size(), exact.begin());
            assert(std::ranges::binary_search(candidates, exact));
        }
        assert(record->DescriptorMirror<8>(destination - 4).empty());
        assert(record->DescriptorMirror<8>(destination + 4 * (words - 7)).empty());
        records.Invalidate(destination + 4 * 768, 4);
        assert(record->ImageMirror(destination + 4 * 768).empty() && !records.HasWholeTable());
        source[768] = 0x12345678;
        assert(records.Arm(shape, source, params, {1, 3}, 17, 3));
        record = records.Find(destination, 4);
        const auto& candidates = record->ImageMirror(destination + 4 * 768);
        assert(record->writer == 17);
        assert(std::ranges::any_of(candidates, [](const auto& descriptor) {
            return descriptor[0] == 0x12345678;
        }));
    }
    std::printf("image descriptor cases=%llu, maximum complete candidates=%zu\n",
                static_cast<unsigned long long>(checked), max_candidates);
}
