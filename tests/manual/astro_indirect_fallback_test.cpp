#include "graphics/host_gpu/renderer/astroIndirectFallback.h"
#include "graphics/host_gpu/renderer/astroGraphicsReadiness.h"
#include "graphics/host_gpu/renderer/image/astroImageSync.h"
#include "loader/astroPatchIdentity.h"
#include <algorithm>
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
void TestGraphicsReadiness() {
    using namespace Libs::Graphics::AstroGraphics;
    constexpr std::array<std::string_view,7> titles{"PPSA21564", "PPSA21567", "PPSA01341", "PPSA23566", "PPSA24156", "", "ppsa21564"};
    unsigned cases=0;
    for(const auto title:titles)for(bool android:{false,true})for(bool coverage:{false,true}){
        const auto policy=ForTitle(title,android);
        const bool expected=android&&title=="PPSA21564";
        assert(policy.complete==expected);
        assert(policy.AllowAsyncPrograms()==!expected);
        assert(policy.BlockGraphicsPipeline(coverage)==(expected||coverage));
        assert(policy.BlockEmulatedMeshPipeline()==expected);
        cases+=4;
    }
    std::printf("Astro readiness policy: %u assertions passed\n",cases);
}
void TestAstroImageSync() {
    using namespace Libs::Graphics::AstroImageSync;
    struct Scope { uint64_t pl_stage, access_mask; unsigned layout; };
    unsigned cases=0;
    // Different layers can have fragment reads, compute writes, or transfer
    // access. The aggregate is only the last layer's state.
    for (unsigned a=0;a<8;++a) for(unsigned b=0;b<8;++b) for(unsigned c=0;c<8;++c) {
        const Scope aggregate{1ull<<a,1ull<<((a+1)%8),1};
        const std::array<Scope,2> layers{{{1ull<<b,1ull<<((b+2)%8),2},{1ull<<c,1ull<<((c+3)%8),3}}};
        const auto result=OverwriteScope(aggregate,layers);
        uint64_t stages=0, accesses=0;
        for(unsigned bit=0;bit<8;++bit) {
            const uint64_t flag=1ull<<bit;
            if ((aggregate.pl_stage&flag)||(layers[0].pl_stage&flag)||(layers[1].pl_stage&flag)) stages+=flag;
            if ((aggregate.access_mask&flag)||(layers[0].access_mask&flag)||(layers[1].access_mask&flag)) accesses+=flag;
        }
        assert(result.pl_stage==stages && result.access_mask==accesses && result.layout==aggregate.layout);
        assert(UnbarrieredStages(UnbarrieredStages(aggregate.pl_stage,layers[0].pl_stage),layers[1].pl_stage)==stages);
        ++cases;
    }
    const Scope last{4,8,1}; const std::array<Scope,2> readers{{{1,2,2},{2,4,3}}};
    const auto required=OverwriteScope(last,readers);
    assert(last.pl_stage!=required.pl_stage && last.access_mask!=required.access_mask);
    const auto fresh=OverwriteScope(last,std::array<Scope,0>{});
    assert(fresh.pl_stage==last.pl_stage && fresh.access_mask==last.access_mask);
    std::printf("Astro alternate image synchronization: %u scope cases and two controls passed\n",cases);
}
void TestPatchIdentity() {
    using Loader::AstroPatchIdentity::Fingerprint;
    struct Write { uint64_t source_address, target_address; std::vector<uint8_t> off,on; };
    const std::vector<Write> writes{{0x711d0b3,0x1234,{0x0f,0xb6},{0xb8,0x00}},{0x73eb993,0x5678,{0x45,0x84},{0x45,0x31}}};
    const auto id=Fingerprint(writes);
    auto changed=writes;
    changed[0].target_address=0x9999; assert(Fingerprint(changed)==id);
    changed=writes;changed.pop_back();assert(Fingerprint(changed)!=id);
    changed=writes;changed[0].source_address++;assert(Fingerprint(changed)!=id);
    changed=writes;changed[0].off[0]^=1;assert(Fingerprint(changed)!=id);
    changed=writes;changed[0].on[0]^=1;assert(Fingerprint(changed)!=id);
    changed=writes;changed[0].on.push_back(0);assert(Fingerprint(changed)!=id);
    changed=writes;std::reverse(changed.begin(),changed.end());assert(Fingerprint(changed)!=id);
    changed=writes;assert(Fingerprint(changed)==id);
    std::puts("Astro applied-write identity: 8 assertions passed");
}
} // namespace

int main() {
    TestGraphicsReadiness();
    TestAstroImageSync();
    TestPatchIdentity();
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
