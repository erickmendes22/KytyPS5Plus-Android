#include "graphics/guest_gpu/userSgprBulk.h"
#include <cassert>
#include <cstdio>
#include <random>

using Libs::Graphics::HW::WriteUserSgprRun;
enum class Marker { Unknown, Region, Vsharp };
struct Info { uint32_t value[32]{}; Marker type[32]{}; uint32_t count{}; };
int main() {
    std::mt19937 random(994);
    unsigned cases = 0;
    for (uint32_t limit : {16u, 32u})
        for (uint32_t slot = 0; slot < limit; ++slot)
            for (uint32_t n = 0; n <= limit - slot; ++n)
                for (uint32_t old = 0; old <= limit; ++old)
                    for (Marker marker : {Marker::Unknown, Marker::Region, Marker::Vsharp}) {
                        Info a{};
                        uint32_t input[32]{};
                        a.count = old;
                        for (unsigned i = 0; i < 32; ++i) {
                            a.value[i] = random();
                            a.type[i] = static_cast<Marker>(random() % 3);
                            input[i] = (i % 2 == 0 && slot + i < 32) ? a.value[slot + i] : random();
                        }
                        Info b = a;
                        for (uint32_t i = 0; i < n; ++i) {
                            a.value[slot + i] = input[i];
                            a.type[slot + i] = marker;
                            a.count = std::max(a.count, slot + i + 1);
                        }
                        WriteUserSgprRun(b, slot, n, input, marker);
                        assert(a.count == b.count);
                        for (unsigned i = 0; i < 32; ++i) {
                            assert(a.value[i] == b.value[i]);
                            assert(a.type[i] == b.type[i]);
                        }
                        ++cases;
                    }
    unsigned alias_cases = 0;
    for (uint32_t dst = 0; dst < 32; ++dst)
        for (uint32_t src = 0; src < 32; ++src)
            for (uint32_t n = 0; n <= 32 - std::max(dst, src); ++n) {
                Info a{};
                for (uint32_t i = 0; i < 32; ++i) a.value[i] = i * 73 + 11;
                Info b = a;
                uint32_t input[32]{};
                std::copy_n(a.value + src, n, input);
                for (uint32_t i = 0; i < n; ++i) {
                    a.value[dst + i] = input[i];
                    a.type[dst + i] = Marker::Region;
                    a.count = std::max(a.count, dst + i + 1);
                }
                WriteUserSgprRun(b, dst, n, b.value + src, Marker::Region);
                assert(a.count == b.count);
                for (uint32_t i = 0; i < 32; ++i) {
                    assert(a.value[i] == b.value[i]);
                    assert(a.type[i] == b.type[i]);
                }
                ++alias_cases;
            }
    std::printf("SGPR bulk equivalence: %u cases; overlapping writes: %u\n", cases, alias_cases);
}
