#include "graphics/host_gpu/renderer/cache/astroDepthArrayGrowth.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <compare>
#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

namespace Policy = Libs::Graphics::AstroDepthArrayGrowth;
struct Extent {
    uint32_t width, height, depth;
    auto operator<=>(const Extent&) const = default;
};
struct Info {
    struct { uint32_t levels, layers; } resources;
    struct { uint64_t address, size; } data;
    Extent extent;
    uint32_t samples, type, pixel_format, guest_format, tile_mode, pitch, bytes_per_block;
    uint64_t linear_slice_stride, tiled_slice_stride;
    bool depth = true, stencil = false, volume = false;
    bool IsDepth() const { return depth; }
    bool HasStencil() const { return stencil; }
    bool IsVolume() const { return volume; }
};

static Info Make(uint32_t dimension, uint32_t layers, uint32_t bpp, bool tiled) {
    const uint64_t stride = uint64_t{dimension} * dimension * bpp;
    return {{1, layers}, {0x500000000ULL, stride * layers}, {dimension, dimension, 1},
            1, 2, bpp == 2 ? 124u : 126u, bpp, tiled ? 1u : 0u, dimension, bpp,
            stride, tiled ? stride : 0u};
}

int main() {
    assert(Policy::EnabledTitle("PPSA21564"));
    for (const auto title : {"PPSA01341", "PPSA23566", "PPSA21567", ""})
        assert(!Policy::EnabledTitle(title));
    unsigned cases = 0;
    for (auto dimension : {1024u, 1536u, 2048u}) {
        for (auto bpp : {2u, 4u}) {
            for (bool tiled : {false, true}) {
                for (uint32_t src = 1; src <= 16; ++src) {
                    for (uint32_t dst = 1; dst <= 16; ++dst) {
                        const auto a = Make(dimension, src, bpp, tiled);
                        const auto b = Make(dimension, dst, bpp, tiled);
                        assert(Policy::NeedsGuestImport(a, b) == (dst > src));
                        ++cases;
                    }
                }
            }
        }
    }
    const auto a = Make(1536, 2, 4, true);
    const auto b = Make(1536, 16, 4, true);
    assert(Policy::NeedsGuestImport(a, b));
    auto bad = b;
    bad.data.address += 4096; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.data.size -= 1; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.linear_slice_stride += 16; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.tiled_slice_stride += 16; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.stencil = true; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.depth = false; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.volume = true; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.samples = 2; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.resources.levels = 2; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.extent.height -= 1; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.pitch += 64; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.pixel_format = 124; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.guest_format = 2; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.tile_mode = 0; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.type += 1; assert(!Policy::NeedsGuestImport(a,bad)); bad = b;
    bad.bytes_per_block = 2; assert(!Policy::NeedsGuestImport(a,bad));
    // Actual-size payloads with independent GPU and guest-memory values.
    for (uint32_t bpp : {2u,4u}) {
        const size_t stride = 1536u * 1536u * bpp;
        for (const auto& [src,dst] : std::array<std::pair<uint32_t,uint32_t>,3>{{{1,2},{2,3},{2,16}}}) {
            std::vector<uint8_t> gpu(size_t{src} * stride, 0xAC);
            std::vector<uint8_t> guest(size_t{dst} * stride);
            for (uint32_t layer = 0; layer < dst; ++layer)
                std::fill_n(guest.data() + size_t{layer} * stride, stride, uint8_t(0x10 + layer));
            std::vector<uint8_t> output(guest.size(), 0xEE);
            bool imported = false, copied = false;
            const auto refresh = [&] { assert(!copied); output = guest; imported = true; };
            const auto copy = [&] { std::copy(gpu.begin(), gpu.end(), output.begin()); copied = true; };
            Policy::ImportThenOverlay(false, refresh, copy);
            assert(!imported && copied && output[gpu.size()] == 0xEE && output[gpu.size()] != guest[gpu.size()]);
            std::fill(output.begin(), output.end(), 0xEE);
            copied = false;
            Policy::ImportThenOverlay(Policy::NeedsGuestImport(Make(1536,src,bpp,true),Make(1536,dst,bpp,true)), refresh, copy);
            assert(imported && copied);
            assert(std::equal(gpu.begin(),gpu.end(),output.begin()));
            assert(std::equal(guest.begin()+gpu.size(),guest.end(),output.begin()+gpu.size()));
        }
    }
    std::printf("PASS: %u geometry cases, 16 incompatible layouts, 6 full-size before/after depth-array data cases\n", cases);
}
