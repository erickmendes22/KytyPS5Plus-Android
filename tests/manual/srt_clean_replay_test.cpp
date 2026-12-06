#include "graphics/shader/recompiler/ir/passes/SrtPathReplay.h"
#include "common/srtArithmeticPolicy.h"
#include <string_view>
#include <cassert>
#include <random>
using Libs::Graphics::ShaderRecompiler::IR::SrtPathReplay;
struct Condition { bool empty; bool IsEmpty() const { return empty; } };
struct Block { Condition condition; std::vector<uint32_t> successors; };
static void TestStructuralReplay() {
	std::mt19937 rng(840);
	for (unsigned graph = 0; graph < 100; ++graph) {
		std::vector<Block> blocks(32);
		for (auto& block: blocks) {
			block.condition.empty = rng() % 4 == 0;
			const unsigned edges = block.condition.empty ? rng() % 4 : 2;
			for (unsigned i = 0; i < edges; ++i) block.successors.push_back(rng() % blocks.size());
		}
		SrtPathReplay path;
		std::vector<uint32_t> pending;
		std::vector<int> choices(blocks.size(), -1);
		for (unsigned draw = 0; draw < 200; ++draw) {
			if (draw % 3) choices[rng() % blocks.size()] = int(rng() % 3) - 1;
			std::vector<uint8_t> seen(blocks.size());
			std::vector<uint32_t> expected, actual, stack{0};
			while (!stack.empty()) {
				auto i = stack.back(); stack.pop_back();
				if (seen.at(i)) continue;
				seen[i] = 1;
				const auto& b = blocks[i];
				if (!b.condition.empty) expected.push_back(i);
				if (b.condition.empty || choices[i] < 0)
					stack.insert(stack.end(), b.successors.begin(), b.successors.end());
				else stack.push_back(b.successors.at(choices[i]));
			}
			path.Update(blocks, [&](uint32_t i) { actual.push_back(i); return choices[i]; }, pending);
			assert(path.reached == seen && actual == expected);
		}
	}
}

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

#include "graphics/host_gpu/renderer/srtCleanPageProof.h"

int main() {
    const char* values[] = {nullptr, "", "0", "1", "01", "10", "true"};
    for (auto ds : values) for (auto ufc : values) for (auto exact : values) {
        auto enabled = [](const char* value) { return value && std::string_view(value) == "1"; };
        assert(Common::SrtArithmeticPolicy::ShouldPrepare(ds, ufc, exact) ==
               (enabled(ds) || (enabled(ufc) && enabled(exact))));
    }
    for (auto ds : values) for (auto ufc : values) for (auto exact : values)
        for (auto astro : values) for (auto option : values) {
            auto enabled = [](const char* value) { return value && std::string_view(value) == "1"; };
            assert(Common::SrtArithmeticPolicy::ShouldPrepare(ds, ufc, exact, astro, option) ==
                   (enabled(ds) || (enabled(ufc) && enabled(exact)) ||
                    (enabled(astro) && (!option || enabled(option)))));
        }
    for (bool local : {false, true}) for (unsigned hits=0; hits<=64; ++hits)
        assert(Common::SrtArithmeticPolicy::ColdCooldown(local,hits) ==
               (local && hits==0 ? 1024u : 128u));
    // Exercise the same ownership dispatch used by the production UFC reader.
    // Positive certificates are possible only for clean dirty/image/pending
    // state; a refused page must preserve exact subrange fallback.
    for(unsigned mask=0;mask<16;++mask) {
        const bool dirty=mask&1,pending=mask&2,image=mask&4;
        const bool proven=(mask&8) && !dirty && !pending && !image;
        unsigned probes=0;
        const bool got=Libs::Graphics::SrtCleanOwnership(proven,
            [&]{++probes;return dirty;},[&]{++probes;return pending;},
            [&]{++probes;return image;});
        assert(got==(!dirty&&!pending&&!image));
        assert(probes==(proven?0u:dirty?1u:pending?2u:3u));
    }
    {
        Libs::Graphics::SrtCleanPageProof proof;
        unsigned cold=0,full=0;
        for(unsigned i=0;i<100000;++i) {
            assert(proof.ProveCold(0x207b25000ull,1,1,[&]{++cold;return true;},[&]{++full;return true;}));
        }
        assert(cold==1 && full==0);
        assert(!proof.ProveCold(0x207b25000ull,2,1,[&]{++cold;return false;},[&]{++full;return false;}));
        assert(!proof.ProveCold(0x207b25000ull,2,1,[&]{++cold;return false;},[&]{++full;return false;}));
        assert(full==1);
        assert(!proof.ProveCold(0x207b25000ull,2,2,[&]{++cold;return false;},[&]{++full;return true;}));
        assert(proof.ProveCold(0x207b25000ull,2,2,[&]{++cold;return false;},[&]{++full;return true;}));
        assert(full==2);
    }
	TestStructuralReplay();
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
