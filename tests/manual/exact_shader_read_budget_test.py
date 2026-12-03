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


def main():
    root = Path(__file__).resolve().parents[2]
    source = (root / "src/kernel/memory.cpp").read_text()
    fixture = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
namespace Common::PerfStats {
uint64_t CurrentTraceShader() { return 1; }
}
struct Cache {
    uint64_t attempts = 0;
    uint64_t completed_fallbacks = 0, mixed_fallbacks = 0;
    bool dirty = false, proof = false;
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
Renderer& GetGpuResources() { return render; }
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
    compiler = shlex.split(os.environ.get("CXX", "c++"))
    with TemporaryDirectory(prefix="kyty-exact-read-budget-") as directory:
        folder = Path(directory)
        code = folder / "budget.cpp"
        target = folder / "budget"
        code.write_text(fixture)
        subprocess.run(
            [*compiler, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
             str(code), "-o", str(target)],
            check=True,
        )
        subprocess.run([str(target)], check=True)


if __name__ == "__main__":
    main()
