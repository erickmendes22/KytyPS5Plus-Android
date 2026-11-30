#include "graphics/shader/recompiler/ir/passes/SrtCleanReplay.h"
#include <cassert>
#include <vector>

struct Log {
    enum class Kind { Host, Spec, Branch, Mapped, Ordinary };
    struct Entry { uint64_t address; uint32_t bytes, value_offset; Kind kind; bool ok; };
    bool complete = true, merge_adjacent = false;
    std::vector<Entry> entries;
    std::vector<uint8_t> values;
};

int main() {
    using Libs::Graphics::ShaderRecompiler::IR::MatchCleanSrtLog;
    using K = Log::Kind;
    std::array<uint32_t, 32> backing {};
    for (size_t i = 0; i < backing.size(); ++i) backing[i] = static_cast<uint32_t>(i * 17 + 9);
    Log log;
    for (uint32_t i = 0; i < 16; ++i) {
        log.entries.push_back({0x1000 + i * 4, 4, 0, K::Mapped, true});
        log.entries.push_back({0x1000 + i * 4, 4, i * 4, K::Ordinary, true});
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(backing.data());
    log.values.assign(bytes, bytes + 64);
    unsigned copies = 0, probes = 0;
    bool native_owner = false, is_mapped = true;
    auto read = [&](uint64_t address, std::span<uint32_t> words) {
        ++copies;
        if (native_owner || address < 0x1000 || address + words.size_bytes() > 0x1080) return false;
        std::memcpy(words.data(), bytes + (address - 0x1000), words.size_bytes());
        return true;
    };
    auto mapped = [&](uint64_t, uint64_t) { ++probes; return is_mapped; };
    assert(MatchCleanSrtLog(log, read, mapped));
    assert(copies == 1 && probes == 1);
    // A mapped union can fail on a mapping boundary even when all scalars map.
    auto scalar_mapped = [&](uint64_t, uint64_t size) { return size == 4; };
    assert(MatchCleanSrtLog(log, read, scalar_mapped));
    backing[7] ^= 1;
    assert(!MatchCleanSrtLog(log, read, mapped));
    backing[7] ^= 1;
    native_owner = true;
    assert(!MatchCleanSrtLog(log, read, mapped));
    native_owner = false;
    is_mapped = false;
    assert(!MatchCleanSrtLog(log, read, mapped));
    is_mapped = true;
    auto broken = log;
    broken.entries[1].kind = K::Host;
    assert(!MatchCleanSrtLog(broken, read, mapped));
    broken = log; broken.entries[1].ok = false;
    assert(!MatchCleanSrtLog(broken, read, mapped));
    broken = log; broken.entries[1].value_offset = UINT32_MAX;
    assert(!MatchCleanSrtLog(broken, read, mapped));
    broken = log; broken.merge_adjacent = true;
    assert(!MatchCleanSrtLog(broken, read, mapped));
    broken = log; broken.entries[1].address = UINT64_MAX - 1;
    assert(!MatchCleanSrtLog(broken, read, mapped));
    broken = log; broken.complete = false;
    assert(!MatchCleanSrtLog(broken, read, mapped));
    broken = log; broken.entries[3].kind = K::Spec;
    copies = 0;
    assert(MatchCleanSrtLog(broken, read, mapped));
    assert(copies == 3);
    broken = log; broken.entries.resize(4); broken.entries[2].address = 0x1008;
    broken.entries[3].address = 0x1008; broken.entries[3].value_offset = 8;
    copies = 0;
    assert(MatchCleanSrtLog(broken, read, mapped));
    assert(copies == 2);
}
