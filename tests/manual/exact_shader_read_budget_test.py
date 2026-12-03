#!/usr/bin/env python3
"""Exercise the production routing before any shader backing publication."""

import os
from pathlib import Path
import shlex
import subprocess
from tempfile import TemporaryDirectory


def route(source):
    start = source.index("bool TryReadShaderResourceBacking(")
    start = source.index("auto& renderer = GetGpuResources();", start)
    end = source.index("const Graphics::UfcPerf::ScopedDownloadOrigin", start)
    return source[start:end]


def completed_route(source):
    start = source.index("static bool ReadCompletedShaderResourceBacking(")
    start = source.index("auto& buffers = renderer.GetBufferCache();", start)
    end = source.index("\n}", start)
    return source[start:end]


def profiled_leaf_routes(source):
    start = source.index("static bool ProfiledSrtAllowsNativeWord(")
    end = source.index("\nbool GetProducerSamplerMirror(", start)
    capture = source.index("std::shared_ptr<const Graphics::NativeSrtSnapshot> CaptureNativeShaderWords(", end)
    finish = source.index("\nbool TryReadCleanBufferBacking(", capture)
    return source[start:end] + "\n" + source[capture:finish]


def main():
    root = Path(__file__).resolve().parents[2]
    source = (root / "src/kernel/memory.cpp").read_text()
    fixture = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <memory>
#include "graphics/host_gpu/renderer/demonsNativeLeafCommit.h"
#include "graphics/host_gpu/renderer/demonsSrtHotPolicy.h"
#include "kernel/addressFold.h"
namespace Graphics = Libs::Graphics;
namespace Libs::Graphics {
struct NativeSrtWord { uint64_t address; uint32_t slot; };
struct NativeSrtSnapshot { std::array<uint32_t, 2> flat; };
}
constexpr uint64_t first_leaf = 0x208880010;
constexpr uint64_t second_leaf = first_leaf + 4;
constexpr std::array<uint32_t, 2> reference{0x83a5fe01, 0x00300002};
static size_t LeafIndex(uint64_t address) {
    assert(address == first_leaf || address == second_leaf);
    return address == first_leaf ? 0 : 1;
}
namespace Common::PerfStats {
uint64_t CurrentTraceShader() { return 1; }
}
struct Cache {
    uint64_t attempts = 0;
    uint64_t completed_fallbacks = 0, mixed_fallbacks = 0;
    bool dirty = false, proof = false;
    unsigned ambiguous = 0, owners = 0, captures = 0;
    bool HasAmbiguousProducerWord(uint64_t address) const {
        return ambiguous & (1u << LeafIndex(address));
    }
    std::shared_ptr<const Graphics::NativeSrtSnapshot> CaptureNativeShaderWords(
            std::span<const uint32_t> flat, std::span<const Graphics::NativeSrtWord> words) {
        ++captures;
        auto snapshot = std::make_shared<Graphics::NativeSrtSnapshot>();
        assert(flat.size() == snapshot->flat.size());
        std::ranges::copy(flat, snapshot->flat.begin());
        for (const auto& word : words) snapshot->flat[word.slot] = reference[LeafIndex(word.address)];
        return snapshot;
    }
    uint64_t GpuDirtyGeneration() const { return 1; }
    bool HasGpuDirtyBytes(uint64_t, uint64_t) const { return dirty; }
    bool TryReadExactProducer(uint64_t, void* data, uint64_t, uint64_t) {
        ++attempts;
        if (!proof) return false;
        *static_cast<uint32_t*>(data) = 0x654321;
        return true;
    }
    bool TryReadShaderBytesBeforePagePublication(uint64_t, void* data, uint64_t,
                                                 bool wait, bool mixed) {
        assert(!wait);
        ++completed_fallbacks;
        mixed_fallbacks += mixed;
        if (dirty && !mixed) return false;
        *static_cast<uint32_t*>(data) = 0x123456;
        return true;
    }
};
struct Renderer {
    Cache cache;
    bool clean_page = false;
    Cache& GetBufferCache() { return cache; }
};
Renderer render;
Renderer* g_gpu_resources = &render;
Renderer& GetGpuResources() { return render; }
bool CanCaptureNativeShaderWord(uint64_t address) {
    return render.cache.owners & (1u << LeafIndex(address));
}
@PROFILED_LEAF_ROUTES@
void CheckProfiledCommit() {
    using namespace Graphics::DemonsSrtHot;
    using namespace Graphics::DemonsNativeLeafCommit;
    constexpr Graphics::NativeSrtWord first{first_leaf, 0}, second{second_leaf, 1};
    unsigned comparisons = 0, avoided = 0;
    for (bool observed : {false, true}) {
        for (bool host_before : {false, true}) {
            slow_srt_pages = {};
            slow_scalar_consumers.clear();
            slow_srt_pages.Observe(first_leaf, 4);
            if (host_before) slow_srt_pages.Observe(first_leaf + 64, 4, SlowSrtPages::Use::HostOperand);
            if (observed) ObserveSlowScalar(1, 4);
            for (unsigned before = 0; before < 4; ++before) {
                render.cache.ambiguous = before;
                render.cache.owners = 3;
                std::array<Graphics::NativeSrtWord, 2> deferred{};
                const std::array words{first, second};
                size_t count = 0;
                auto flat = reference;
                for (const auto& word : words) {
                    const bool selected = CanCaptureProfiledSrtLeaf(word.address);
                    assert(selected == (!host_before || (observed && (before & (1u << word.slot)))));
                    if (selected) {
                        flat[word.slot] = 0;
                        deferred[count++] = word;
                    }
                }
                if (count == 0) continue;
                for (bool host_after : {false, true}) {
                    const auto old_pages = slow_srt_pages;
                    if (host_after) slow_srt_pages.Observe(first_leaf + 64, 4, SlowSrtPages::Use::HostOperand);
                    for (unsigned after = 0; after < 4; ++after) {
                        for (unsigned owner = 0; owner < 4; ++owner) {
                            render.cache.ambiguous = after;
                            render.cache.owners = owner;
                            render.cache.captures = 0;
                            unsigned reads = 0;
                            auto result = flat;
                            std::shared_ptr<const Graphics::NativeSrtSnapshot> snapshot;
                            auto selected = std::span(deferred).first(count);
                            const auto outcome = Finish(std::span(result),
                                std::span<const Graphics::NativeSrtWord>(selected),
                                [&](auto flat, auto words) {
                                    snapshot = CaptureProfiledShaderWords(flat, words);
                                    return bool(snapshot);
                                }, [&](uint64_t address, uint32_t& value) {
                                    ++reads;
                                    value = reference[LeafIndex(address)];
                                    return true;
                                });
                            const bool expected = std::ranges::all_of(selected, [&](const auto& word) {
                                const unsigned bit = 1u << word.slot;
                                return (owner & bit) && (!(host_before || host_after) ||
                                       (observed && (after & bit)));
                            });
                            if (expected) {
                                assert(outcome == Result::Native && snapshot && snapshot->flat == reference);
                                assert(reads == 0 && render.cache.captures == 1);
                                avoided += count;
                            } else {
                                assert(outcome == Result::Restored && result == reference);
                                assert(reads == count && render.cache.captures == 0);
                            }
                            ++comparisons;
                        }
                    }
                    slow_srt_pages = old_pages;
                }
            }
        }
    }
    std::printf("%u profiled selection and commit cases, %u modeled output reads avoided\n",
                comparisons, avoided);
}
bool TryReadSrtCleanPage(Renderer& renderer, uint64_t, void* data, uint64_t) {
    if (!renderer.clean_page) return false;
    *static_cast<uint32_t*>(data) = 0x123456;
    return true;
}
bool Read(uint64_t vaddr, uint32_t* data, uint64_t size) {
@READ_ROUTE@
        return false;
    }
    (void)dirty_generation;
    *data = 0x123456;
    return true;
}
bool ReadCompleted(uint64_t folded, uint32_t* data, uint64_t size, bool mixed_trial) {
    auto& renderer = GetGpuResources();
@COMPLETED_ROUTE@
}
int main() {
    CheckProfiledCommit();
    uint32_t data = 0;
    // Same scale as the rejected-probe counter in the #891 capture.
    constexpr uint64_t count = 1 << 24;
    for (uint64_t i = 0; i < count; ++i) {
        render.clean_page = (i & 1) != 0;
        assert(Read(0x208880010 + (i & 63) * 4, &data, 4));
        assert(data == 0x123456);
        assert(ReadCompleted(0x208880010 + (i & 63) * 4, &data, 4, (i & 1) != 0));
        assert(data == 0x123456);
    }
    assert(render.cache.attempts == 0);
    render.clean_page = false;
    render.cache.dirty = true;
    assert(!Read(0x208880010, &data, 4));
    assert(render.cache.attempts == 1 && data == 0x123456);
    render.cache.proof = true;
    assert(Read(0x208880010, &data, 4));
    assert(render.cache.attempts == 2 && data == 0x654321);
    assert(render.cache.completed_fallbacks == count);
    assert(render.cache.mixed_fallbacks == count / 2);
    render.cache.proof = false;
    assert(!ReadCompleted(0x208880010, &data, 4, false));
    assert(render.cache.attempts == 3 && data == 0x654321);
    assert(ReadCompleted(0x208880010, &data, 4, true));
    assert(render.cache.attempts == 4 && data == 0x123456);
    assert(render.cache.completed_fallbacks == count + 2);
    assert(render.cache.mixed_fallbacks == count / 2 + 1);
    render.cache.proof = true;
    assert(ReadCompleted(0x208880010, &data, 4, true));
    assert(render.cache.attempts == 5 && data == 0x654321);
    assert(render.cache.completed_fallbacks == count + 2);
    std::printf("%llu clean reads per path: zero exact probes; dirty refusal and hit passed\n",
                static_cast<unsigned long long>(count));
}
"""
    fixture = fixture.replace("@READ_ROUTE@", route(source))
    fixture = fixture.replace("@COMPLETED_ROUTE@", completed_route(source))
    fixture = fixture.replace("@PROFILED_LEAF_ROUTES@", profiled_leaf_routes(source))
    compiler = shlex.split(os.environ.get("CXX", "c++"))
    with TemporaryDirectory(prefix="kyty-exact-read-budget-") as directory:
        folder = Path(directory)
        code = folder / "budget.cpp"
        target = folder / "budget"
        code.write_text(fixture)
        subprocess.run(
            [*compiler, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(root / "src"),
             str(code), "-o", str(target)],
            check=True,
        )
        subprocess.run([str(target)], check=True)


if __name__ == "__main__":
    main()
