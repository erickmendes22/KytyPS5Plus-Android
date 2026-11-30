#include "graphics/shader/recompiler/ir/passes/ExactMemoAdmission.h"
#include <cassert>
#include <cstdint>
int main() {
    using Libs::Graphics::ShaderRecompiler::IR::ExactMemoAdmission;
    ExactMemoAdmission a;
    assert(!a.Observe(0)); assert(a.Observe(0));
    a.Reset(); assert(!a.Observe(0));
    assert(!a.Observe(16)); assert(a.Observe(16));
    assert(!a.Observe(0)); assert(a.Observe(0));
    a.Reset();
    for (uint64_t i = 1; i <= 100000; ++i) assert(!a.Observe(i));
    a.Reset();
    for (uint64_t i = 1; i <= 16; ++i) assert(!a.Observe(i));
    for (uint64_t i = 1; i <= 16; ++i) assert(a.Observe(i));
}
