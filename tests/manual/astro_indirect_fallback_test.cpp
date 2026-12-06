#include "graphics/host_gpu/renderer/astroIndirectFallback.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include "graphics/shader/recompiler/ir/passes/HostPlanValueRoots.h"
#include <array>
#include <memory>
#include <optional>
#include <vector>

namespace {
// Mirror the non-owning roots of Program, not the owning shader IR.
// A read of a released instruction is a real heap-use-after-free under ASan.
// The production visitor/retirement templates are instantiated unchanged.
struct Node { volatile unsigned opcode=1; };
struct Ref {
    const Node* node=nullptr;
    bool IsIdentity() const {return node && node->opcode==1;}
};
struct Indirect {
    Ref key_count,selector_first,selector_mask;
    bool indexed=true;
};
struct Descriptor {
    std::array<Ref,8> dwords{};
    unsigned dword_count=4;
    std::optional<Indirect> indirect_descriptor;
};
struct Read {Ref value; unsigned flat_offset=17;};
struct Block {Ref condition; unsigned successor=3;};
struct Fill {
    std::array<Ref,4> values{};
    Ref pattern_size,element_count;
    unsigned kind=2;
};
struct Plan {
    std::vector<Descriptor> descriptor_sources{Descriptor{}};
    std::vector<Read> srt_reads{Read{}};
    std::vector<Block> control_flow{Block{}};
    Fill uniform_fill;
    std::vector<Read> scalar_writes{Read{}};
};
void Bind(Plan& plan,const Node* node) {
    plan.descriptor_sources[0].indirect_descriptor.emplace();
    Libs::Graphics::ShaderRecompiler::IR::VisitHostPlanValueRoots(plan,[&](Ref& v){v={node};});
    plan.scalar_writes[0].value={node};
}
void TestRetiredHostPlanRoots() {
    using namespace Libs::Graphics::ShaderRecompiler::IR;
    auto transient_owner=std::make_unique<Node>();
    auto retained_owner=std::make_unique<Node>();
    Plan transient,retained;
    Bind(transient,transient_owner.get());
    Bind(retained,retained_owner.get());
    unsigned roots=0;
    VisitHostPlanValueRoots(transient,[&](Ref& v){assert(v.IsIdentity());++roots;});
    assert(roots==19 && transient.scalar_writes[0].value.IsIdentity());
    // The former ordering released transient_owner before the subsequent
    // identity walk. The cached plan owns different nodes and is unchanged.
    RetireHostPlanValueRoots(transient);
    transient_owner.reset();
    roots=0;
    VisitHostPlanValueRoots(transient,[&](Ref& v){
        assert(!v.IsIdentity());assert(v.node==nullptr);++roots;
    });
    assert(roots==19 && !transient.scalar_writes[0].value.IsIdentity());
    assert(transient.descriptor_sources.size()==1);
    assert(transient.descriptor_sources[0].dword_count==4);
    assert(transient.descriptor_sources[0].indirect_descriptor->indexed);
    assert(transient.srt_reads.size()==1 && transient.srt_reads[0].flat_offset==17);
    assert(transient.control_flow[0].successor==3 && transient.uniform_fill.kind==2);
    VisitHostPlanValueRoots(retained,[](Ref& v){assert(v.IsIdentity());});
    assert(retained.scalar_writes[0].value.IsIdentity());
    // Later native passes call RemoveIdentities again; retirement is idempotent.
    RetireHostPlanValueRoots(transient);
    VisitHostPlanValueRoots(transient,[](Ref& v){assert(!v.IsIdentity());});
    // Optional descriptors and empty plans must not dereference anything.
    Plan empty;
    empty.descriptor_sources.clear();empty.srt_reads.clear();
    empty.control_flow.clear();empty.scalar_writes.clear();
    RetireHostPlanValueRoots(empty);
    VisitHostPlanValueRoots(empty,[](Ref& v){assert(!v.IsIdentity());});
    std::puts("Astro host-plan retirement: all non-owning roots, retained plan and backend metadata preserved");
}
} // namespace

int main() {
    TestRetiredHostPlanRoots();
    using namespace Libs::Graphics::AstroIndirect;
    unsigned cases = 0;
    // Reproduce the actual pre-install state: an allocated module has
    // ID zero until the cache installs it, so operator bool is false.
    for (unsigned mask=0; mask<64; ++mask) {
        const bool astro=mask&1, mesh=mask&2, indirect=mask&4, witness=mask&8;
        const bool module=mask&16, assigned=mask&32;
        const bool measured=MeasuredNativeInstall(astro,mesh,indirect,witness?WitnessMesh:0);
        const bool installed_ready=module && assigned;
        assert(measured==((mask&15)==15));
        assert(RefuseBeforeInstall(measured,module,installed_ready)==
            (measured?!module:!installed_ready));
        ++cases;
    }
    assert(!RefuseBeforeInstall(true,true,false));
    assert(RefuseBeforeInstall(true,false,false));
    for (unsigned slot=0; slot<8; ++slot) {
        for (uint64_t bytes : {0ull, 19ull, 20ull, 21ull, 24ull, 2097152ull, 2097156ull}) {
            assert(CaptureAllowed(true,true,WitnessMesh,bytes,slot) ==
                (slot<4 && (bytes==20 || bytes==24 || bytes==2097152)));
            assert(!CaptureAllowed(false,true,WitnessMesh,bytes,slot));
            assert(!CaptureAllowed(true,false,WitnessMesh,bytes,slot));
            assert(!CaptureAllowed(true,true,0,bytes,slot));
            cases+=4;
        }
    }
    std::printf("Astro native indirect fallback and bounded capture policy: %u cases\n", cases);
}
