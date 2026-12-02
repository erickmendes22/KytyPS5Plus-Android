#include "graphics/host_gpu/renderer/pipeline/yoteiComputeCompilerPolicy.h"
#include <cassert>
#include <cstddef>
#include <fstream>
#include <string>
using namespace Libs::Graphics;
using namespace YoteiLargeCompute;
int main(int argc,char** argv) {
    static_assert(YoteiComputeCompilerPolicy::GameHubStall(true,true,0x44050a31,0x06802063,
        "custom-fnv64:1d6856d878bbf55d:d9ce60",Guest,true));
    static_assert(!YoteiComputeCompilerPolicy::GameHubStall(true,true,0x44050a31,0x06802063,
        "custom-fnv64:1d6856d878bbf55d:d9ce60",0xa893be6e5bb32506ull,true));
    static_assert(!YoteiComputeCompilerPolicy::GameHubStall(true,true,0x44050a31,0x06802063,
        "different",Guest,true));
    assert(argc==3);
    std::ifstream input(argv[1],std::ios::binary|std::ios::ate);
    const auto bytes=static_cast<std::streamoff>(input.tellg());
    assert(input && bytes>0 && bytes%4==0);
    std::vector<uint32_t> data(static_cast<size_t>(bytes)/4);
    input.seekg(0);input.read(reinterpret_cast<char*>(data.data()),bytes);
    assert(input);
    Stats orig{},hint{},reduced{};
    assert(Inspect(data,orig) && orig.loops==1 && orig.unroll_none==1);
    const auto before=data;
    assert(!MarkDontUnroll(data,2) && data==before);
    assert(MarkDontUnroll(data,1) && Inspect(data,hint));
    assert(hint.loops==1 && hint.dont_unroll==1 && hint.instructions==orig.instructions &&
           hint.phis==orig.phis && hint.blocks==orig.blocks && hint.effects==orig.effects);
    size_t changed=0;
    for(size_t i=0;i<data.size();++i) if(data[i]!=before[i]) {
        assert(i>=8 && (data[i-3]&65535u)==246u && before[i]==0u && data[i]==2u);
        ++changed;
    }
    assert(changed==1 && !MarkDontUnroll(data,1));
    reduced=hint;--reduced.instructions;assert(AcceptOptimization(hint,reduced));
    assert(reduced.effects[61] == 1 && reduced.effects[62] == 1);
    --reduced.effects[61];
    assert(!AcceptOptimization(hint,reduced));
    assert(!AcceptOptimization(hint,reduced,Hinted,DeadBranchesRemoved));
    assert(!AcceptOptimization(hint,reduced,ValueNumbered,ValueNumbered));
    assert(!AcceptOptimization(hint,reduced,Hinted,ValueNumbered ^ 1u));
    assert(AcceptOptimization(hint,reduced,Hinted,ValueNumbered));
    auto cleanup = reduced;
    --cleanup.instructions;
    --cleanup.blocks;
    --cleanup.effects[62];
    assert(!AcceptOptimization(reduced,cleanup,Hinted,DeadBranchesRemoved));
    assert(AcceptOptimization(reduced,cleanup,ValueNumbered,DeadBranchesRemoved));
    ++cleanup.dont_unroll;
    assert(!AcceptOptimization(reduced,cleanup,ValueNumbered,DeadBranchesRemoved));
    reduced=hint;--reduced.instructions;++reduced.blocks;assert(!AcceptOptimization(hint,reduced));
    auto bad=before;bad[5]&=65535u;assert(!MarkDontUnroll(bad,1));
    std::ofstream output(argv[2],std::ios::binary);
    output.write(reinterpret_cast<const char*>(data.data()),data.size()*4);assert(output);
}
