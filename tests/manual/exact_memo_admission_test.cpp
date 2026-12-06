#include "graphics/shader/recompiler/ir/passes/ExactMemoAdmission.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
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
    assert(!a.RequireRepeat(true, false));
    a.FinishWindow(true, 0);
    a.Reset();
    assert(a.RequireRepeat(true, false));
    assert(!a.RequireRepeat(false, false));
    assert(a.RequireRepeat(false, true));
    for (uint64_t i = 1; i <= 100000; ++i) assert(!a.Observe(i));
    a.Reset();
    assert(!a.Observe(0x100)); assert(a.Observe(0x100));
    a.FinishWindow(true, 15); assert(a.RequireRepeat(true, false));
    a.FinishWindow(true, 16); assert(!a.RequireRepeat(true, false));
    a.FinishWindow(false, 0); assert(!a.RequireRepeat(true, false));
    a.FinishWindow(true, 0); a.ResetPolicy();
    assert(!a.RequireRepeat(true, false)); assert(!a.Observe(0x100));
    Libs::Graphics::ShaderRecompiler::IR::NativeMemoBackoff native;
    for(unsigned round=0;round<1000;++round) {
        for(unsigned i=0;i<4;++i){assert(!native.Skip(true,true));native.Observe(true,true,true);}
        for(unsigned i=0;i<128;++i)assert(native.Skip(true,true));
        assert(!native.Skip(true,true));
        native.Observe(true,true,false);
        assert(!native.Skip(true,true));
    }
    for(unsigned i=0;i<4;++i)native.Observe(true,true,true);
    assert(!native.Skip(true,false));assert(!native.Skip(true,true));
    for(unsigned i=0;i<4;++i)native.Observe(true,true,true);
    assert(!native.Skip(false,true));assert(!native.Skip(true,true));
    std::puts("exact memo admission: original filter, 100000 cold unique keys, repeat, recovery, title isolation passed");
}
