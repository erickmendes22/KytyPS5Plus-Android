#include "graphics/host_gpu/renderer/pipeline/metadataUploadReuse.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <random>
#include <vector>

using Libs::Graphics::MetadataUploadReuse;

int main() {
    MetadataUploadReuse reuse;
    uint64_t offset = 0;
    const std::array same {3u, 2u, 1u};
    const std::array different {3u, 2u, 4u};
    assert(!reuse.Find(1, same, offset));
    reuse.Remember(1, same, 256);
    assert(reuse.Find(1, same, offset) && offset == 256);
    assert(!reuse.Find(1, different, offset));
    assert(!reuse.Find(1, std::span(same).first(2), offset));
    assert(!reuse.Find(2, same, offset));
    assert(!reuse.Find(1, {}, offset));
    std::array<uint32_t, 257> oversized {};
    reuse.Remember(1, oversized, 512);
    assert(!reuse.Find(1, oversized, offset));
    assert(reuse.Find(1, same, offset) && offset == 256);

    // Every returned descriptor must contain the bytes of a fresh upload.
    // A new allocation tick may reuse an old numerical offset.
    std::mt19937 rng(901);
    std::vector<uint32_t> data;
    constexpr uint64_t requests = 65536;
    uint64_t uploads = 0;
    uint64_t words_checked = 0;
    for (uint64_t tick = 10; tick < 10 + requests / 16; ++tick) {
        std::vector<std::vector<uint32_t>> ring;
        for (uint64_t call = 0; call < 16; ++call) {
            if (data.empty() || (rng() & 3) == 0) {
                data.resize(1 + rng() % 192);
                for (auto& word: data) word = rng();
            }
            if (!reuse.Find(tick, data, offset)) {
                offset = ring.size();
                ring.push_back(data);
                reuse.Remember(tick, data, offset);
                ++uploads;
            }
            assert(ring.at(offset) == data);
            words_checked += data.size();
        }
    }
    assert(uploads < requests / 3);
    std::printf("metadata: %llu uploads -> %llu, %llu words verified\n",
                static_cast<unsigned long long>(requests), static_cast<unsigned long long>(uploads),
                static_cast<unsigned long long>(words_checked));
}
