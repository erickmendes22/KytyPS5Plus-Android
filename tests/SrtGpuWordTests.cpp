#include "SrtGpuWordFixture.h"
#include "graphics/shader/recompiler/ir/passes/SrtGpuWords.h"
#include "graphics/shader/recompiler/ir/passes/SrtGpuWordRuntime.h"
#include "graphics/shader/recompiler/ir/passes/SrtPathReplay.h"

#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <string>
#include <string_view>

namespace SrtGpuWordTests {
using namespace Libs::Graphics::ShaderRecompiler::IR;
void Check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "SrtGpuWordTests: %s\n", message); std::abort(); }
}

ResourcePlan Plan(bool nested, uint32_t leaves, uint64_t hash, bool enabled) {
    auto program = SrtBatchingFixture::MakeProgram(nested, leaves);
    program.shader_hash = hash;
    const auto stats = PlanSrtGpuWords(program, enabled);
    Check(stats.selected == (enabled&&nested?leaves:0), "planner lost nested leaves or selected direct table");
    auto plan = ExtractResourcePlan(program);
    Check(plan.info.srt_gpu_words == program.info.srt_gpu_words, "plan ABI not copied");
    if (enabled&&nested) for (uint32_t i = 0; i < leaves; ++i)
        Check(plan.srt_reads[i + 4].gpu_address_offset == program.info.srt_gpu_words[i].address_lo,
              "per-slot address offset not copied");
    return plan;
}

// Deterministic backing/owner model. Waits count calls, with no invented latency.
// The real walker, plan extraction, classifier and binding state machine execute.
struct Memory {
    SrtBatchingFixture::Backing layout;
    uint32_t version = 0;
    uint32_t ordinary = 0, clean = 0, runs = 0, run_attempts = 0, waits = 0, probes = 0;
    bool resident = true, dirty = false, timeline_done = false, fail = false;
    uint32_t image = UINT32_MAX, unmapped = UINT32_MAX;
    uint32_t written = UINT32_MAX;
    bool publish_other_group = false;
    bool has_condition = false, unknown_condition = false;
    uint32_t condition = 1;
    void* reader_context = nullptr;
    bool (*external_read)(void*,uint64_t,uint32_t*,size_t,bool) = nullptr;
    bool (*external_resident)(void*,uint64_t,size_t) = nullptr;
    bool (*external_mapped)(void*,uint64_t,uint64_t) = nullptr;
    static inline thread_local Memory* current = nullptr;
    explicit Memory(bool nested, uint32_t leaves=64):layout(nested, leaves) { layout.record = false; }
    bool Word(uint64_t address, uint32_t& value) const {
        if(has_condition&&address==layout.root_address+16){value=condition;return true;}
        if (!layout.Word(address,value)) return false;
        if (layout.IsLeaf(address)) value += version;
        return true;
    }
    bool At(uint64_t address,uint64_t bytes,uint32_t index)const{
        if(index==UINT32_MAX)return false;
        const auto target=layout.leaf_address+4u*index;
        return address<target+4u&&target<address+bytes;
    }
    static bool Mapped(uint64_t address,uint64_t bytes){
        auto& self=*current;
        if(!bytes||(bytes&3)||AtEnd(address,bytes))return false;
        if(self.external_mapped)return !self.At(address,bytes,self.unmapped)&&
            self.external_mapped(self.reader_context,address,bytes);
        for(uint64_t off=0;off<bytes;off+=4){uint32_t ignored=0;
            if(!self.Word(address+off,ignored)||self.At(address+off,4,self.unmapped))return false;}
        return true;
    }
    static bool AtEnd(uint64_t a,uint64_t n){return a>UINT64_MAX-n;}
    static bool Read(void* opaque,uint64_t address,std::span<uint32_t> values){
        auto& self=*static_cast<Memory*>(opaque);++self.ordinary;
        if(self.fail&&self.layout.IsLeaf(address))return false;
        if(self.dirty&&self.layout.IsLeaf(address)&&!self.timeline_done){++self.waits;self.timeline_done=true;}
        if(self.publish_other_group&&self.At(address,values.size_bytes(),self.image)){
            self.written=32;self.publish_other_group=false;
        }
        if(self.external_read)return self.external_read(self.reader_context,address,values.data(),values.size(),false);
        for(size_t i=0;i<values.size();++i)if(!self.Word(address+4*i,values[i]))return false;
        return true;
    }
    static bool Clean(void* opaque,uint64_t address,std::span<uint32_t> values){
        auto& self=*static_cast<Memory*>(opaque);++self.clean;
        if(self.At(address,values.size_bytes(),self.image)||
           (self.dirty&&self.layout.IsLeaf(address)))return false;
        if(self.external_read)return self.external_read(self.reader_context,address,values.data(),values.size(),true);
        for(size_t i=0;i<values.size();++i)if(!self.Word(address+4*i,values[i]))return false;
        return true;
    }
    static bool Run(void* opaque,uint64_t address,std::span<uint32_t> values){
        auto& self=*static_cast<Memory*>(opaque);++self.run_attempts;
        if(!Mapped(address,values.size_bytes())||!Clean(opaque,address,values))return false;
        ++self.runs;return true;
    }
    static bool Branch(void* opaque,uint64_t address,std::span<uint32_t> values){
        auto& self=*static_cast<Memory*>(opaque);
        if(self.unknown_condition&&address==self.layout.root_address+16)return false;
        return Read(opaque,address,values);
    }
    SrtRuntime Runtime(bool defer){
        current=this;
        return {.user_data=layout.user,.read_memory=Read,.userdata=this,
            .read_specialization_memory=Read,.mapped=Mapped,.read_branch_memory=Branch,.read_clean_memory=Clean,
            .read_scalar_run=Run,.defer_gpu_srt_reads=defer};
    }
    bool Resident(uint64_t address,uint64_t bytes){
        ++probes;
        return resident&&!At(address,bytes,image)&&!At(address,bytes,written)&&Mapped(address,bytes)&&
            (!external_resident||external_resident(reader_context,address,bytes));
    }
    bool Bind(const ResourcePlan& plan,const ResourceSnapshot& source,SrtGpuWordBindings& state,
              std::vector<uint32_t>& upload){
        current=this;
        if(!source.has_deferred_srt){state.uses_snapshot=true;return true;}
        return state.Resolve(&source,std::span {plan.info.srt_gpu_words},std::span {source.flattened_srt},upload,
            Mapped,[&](uint64_t a,uint64_t n){return Resident(a,n);},
            [&](uint64_t a,std::span<uint32_t> words){return Clean(this,a,words);},
            [&](uint64_t a,uint32_t& value){return Read(this,a,{&value,1});});
    }
    uint64_t Consume(const ResourcePlan& plan,const ResourceSnapshot& source,
                     const SrtGpuWordBindings& state,const std::vector<uint32_t>& upload)const{
        const auto& flat=state.uses_snapshot?source.flattened_srt:upload;
        if(plan.info.srt_gpu_words.empty())
            return std::accumulate(source.flattened_srt.begin()+4,source.flattened_srt.end(),uint64_t{});
        uint64_t sum=0;
        for(const auto& word:plan.info.srt_gpu_words){
            const uint64_t address=uint64_t(flat[word.address_lo])|(uint64_t(flat[word.address_hi])<<32);
            uint32_t value=flat[word.slot];
            if(address)Check(Word(address,value),"shader page-table model address");
            sum+=value;
        }
        return sum;
    }
};

void TestMaterializeAndBind(){
    for(bool nested:{false,true})for(bool dirty:{false,true})for(bool resident:{false,true}){
        const uint64_t hash=0x90000+8*nested+4*dirty+resident;
        auto old=Plan(nested,64,hash,false),next=Plan(nested,64,hash,true);
        Memory a(nested),b(nested);a.dirty=b.dirty=dirty;b.resident=resident;
        ResourceSnapshot sa,sb;ResourceSpecialization va,vb;
        Check(MaterializeResources(old,a.Runtime(false),sa,va),"baseline materialization");
        Check(MaterializeResources(next,b.Runtime(true),sb,vb),"deferred materialization");
        Check(sa.buffers==sb.buffers&&va==vb,"descriptor/specialization changed");
        if(!nested&&!dirty)Check(a.runs==5&&a.ordinary==0,"802 direct batching baseline lost");
        if(nested||dirty)Check(a.runs==1&&a.ordinary==64,"802 scalar fallback baseline lost");
        Check(b.ordinary==(nested||!dirty?0u:a.ordinary),"hybrid scalar leaf callback count changed");
        Check(sb.has_deferred_srt==(dirty&&nested),"deferred snapshot flag disagrees with clean proof");
        if(!nested)Check(next.info.srt_gpu_words.empty()&&next.info.flattened_srt_words==0&&
                         sb.flattened_srt==sa.flattened_srt,"direct table acquired auxiliary layout");
        if(!dirty)Check(b.clean==5&&b.runs==(nested?1u:5u),"clean 64-byte run path changed");
        const auto saved=sb.flattened_srt;
        SrtGpuWordBindings state;state.Reset(&sb,next.info.srt_gpu_words.size(),sb.has_deferred_srt);
        std::vector<uint32_t> upload;
        Check(b.Bind(next,sb,state,upload),"bind failed");
        const auto expected=std::accumulate(sa.flattened_srt.begin()+4,sa.flattened_srt.end(),uint64_t{});
        Check(b.Consume(next,sb,state,upload)==expected,"full-flow value mismatch");
        Check(sb.flattened_srt==saved,"device/bind data entered immutable snapshot");
        if(!sb.has_deferred_srt)Check(state.uses_snapshot&&b.probes==0&&state.stats.fallback_reads==0,
                       "CPU-clean snapshot reached per-leaf binding work");
        else if(resident)Check(state.stats.resident==64&&b.probes==4&&b.waits==0,
                          "resident words did not share four range proofs");
        else Check(state.stats.fallback_reads==64&&b.waits==1,"dirty fallback wait contract");
        const auto reads=b.ordinary,clean=b.clean;
        for(int pass=0;pass<4;++pass)Check(b.Bind(next,sb,state,upload),"rebind failed");
        Check(b.ordinary==reads&&b.clean==clean,"rebind repeated CPU leaf/prefix callbacks");
    }
}

void TestLateOwnershipAndFailure(){
    auto plan=Plan(true,64,0x91234,true);
    Memory memory(true);memory.dirty=true;
    ResourceSnapshot snapshot;ResourceSpecialization specialization;
    Check(MaterializeResources(plan,memory.Runtime(true),snapshot,specialization),"late image walk");
    memory.image=0;memory.publish_other_group=true;
    SrtGpuWordBindings state;state.Reset(&snapshot,plan.info.srt_gpu_words.size());
    std::vector<uint32_t> upload;
    Check(memory.Bind(plan,snapshot,state,upload),"late publication bind");
    Check(state.stats.resident==32&&state.stats.fallback_reads==32&&memory.waits==1,
          "publication did not revalidate a previously resident group");
    const auto calls=memory.ordinary;
    Check(memory.Bind(plan,snapshot,state,upload)&&memory.ordinary==calls,"late rebind reread values");

    Memory now_clean(true);now_clean.resident=false;
    state.Reset(&snapshot,plan.info.srt_gpu_words.size());
    Check(now_clean.Bind(plan,snapshot,state,upload)&&state.stats.clean_runs==4&&
          state.stats.fallback_reads==0,"late CPU-clean fallback was not grouped");

    Memory failed(true);failed.dirty=true;failed.image=0;failed.fail=true;failed.Runtime(true);
    SrtGpuWordBindings refusal;refusal.Reset(&snapshot,plan.info.srt_gpu_words.size());
    Check(!failed.Bind(plan,snapshot,refusal,upload),"strict callback refusal hidden");
    Check(!failed.Bind(plan,snapshot,refusal,upload)&&failed.ordinary==1,"failed callback repeated");
    failed.fail=false;refusal.Reset(&snapshot,plan.info.srt_gpu_words.size());
    Check(failed.Bind(plan,snapshot,refusal,upload),"state did not reset on next preparation");
    auto other=snapshot;
    Check(!failed.Bind(plan,other,refusal,upload),"snapshot identity not checked");
    snapshot.flattened_srt[plan.info.srt_gpu_words[0].address_lo]+=4;
    Check(!failed.Bind(plan,snapshot,refusal,upload),"changed address reused old CPU fallback");
}

void TestReadLogCaptureAndUnmapped(){
    auto plan=Plan(true,32,0x92345,true);
    plan.capture_specialization_reads=true;
    Memory memory(true,32);memory.dirty=true;
    ResourceSnapshot snapshot;ResourceSpecialization specialization;
    SrtReadLog log;
    {const auto runtime=memory.Runtime(true);ScopedSrtReadLog scope(log,runtime,true);
        Check(MaterializeResources(plan,scope.Runtime(),snapshot,specialization),"read-log walk");}
    Check(snapshot.specialization_reads.size()==36,"deferred address lost write-range exclusion metadata");
    Check(log.complete&&log.values.size()==16,"leaf values retained in resource memo");
    memory.version=17;
    Check(SrtReadLogMatches(log,memory.Runtime(true)),"dependency-only memo replay failed");
    SrtGpuWordBindings state;state.Reset(&snapshot,plan.info.srt_gpu_words.size());
    std::vector<uint32_t> upload;
    Check(memory.Bind(plan,snapshot,state,upload),"memo-hit bind");
    uint64_t expected=0;for(uint32_t i=0;i<32;++i)expected+=1000+3*i+17;
    Check(memory.Consume(plan,snapshot,state,upload)==expected,"memo-hit leaf values stale");
    // Mapping changed after materialization: exactly the missing word becomes
    // the baseline scalar zero; no reader is called for that unmapped leaf.
    Memory unmapped(true,32);unmapped.resident=false;unmapped.dirty=true;unmapped.unmapped=3;
    state.Reset(&snapshot,plan.info.srt_gpu_words.size());
    Check(unmapped.Bind(plan,snapshot,state,upload),"unmapped bind");
    Check(upload[plan.info.srt_gpu_words[3].slot]==0&&state.stats.fallback_reads==31,
          "unmapped word triggered a read or became a pointer");
}

void TestAdmission(){
    constexpr uint64_t hash=0x93456;constexpr uint32_t stage=2;
    for(unsigned i=0;i<4;++i){Check(SrtGpuWordAdmission::BeginDraw(hash,stage),"early cooldown");
        SrtGpuWordAdmission::Observe(hash,stage,4,0);}
    Check(!SrtGpuWordAdmission::MayDefer(hash,stage),"zero coverage did not cool down");
    for(unsigned i=0;i<128;++i)Check(!SrtGpuWordAdmission::BeginDraw(hash,stage),"cooldown budget changed");
    Check(SrtGpuWordAdmission::MayDefer(hash,stage)&&SrtGpuWordAdmission::BeginDraw(hash,stage),
          "residency was never reprobed");
    SrtGpuWordAdmission::Observe(hash,stage,4,64);
    for(unsigned i=0;i<3;++i)SrtGpuWordAdmission::Observe(hash,stage,4,0);
    Check(SrtGpuWordAdmission::MayDefer(hash,stage),"positive coverage did not clear zero streak");
}

void TestClassifierBounds(){
    auto direct=SrtBatchingFixture::MakeProgram(false,64);
    Check(PlanSrtGpuWords(direct,true).selected==0&&direct.info.flattened_srt_words==0,
          "direct table acquired optional address payloads");
    for(const auto& read:direct.srt_reads)Check(read.gpu_address_offset==UINT32_MAX,"direct per-slot offset changed");
    auto basic=SrtBatchingFixture::MakeProgram(true,4);
    Check(PlanSrtGpuWords(basic,true).selected==4,"nonzero MemoryFlags.pc mistaken for clean SRT flags");
    basic.srt_reads.push_back({basic.srt_reads[4].value,uint32_t(basic.srt_reads.size())});
    Check(PlanSrtGpuWords(basic,true).selected==3,"raw alias delegated");
    auto large=SrtBatchingFixture::MakeProgram(true,129);
    Check(PlanSrtGpuWords(large,true).selected==128&&
          large.info.flattened_srt_words==large.srt_reads.size()+256,"selected word limit/layout");
    auto over=SrtBatchingFixture::MakeProgram(true,4093);
    Check(PlanSrtGpuWords(over,true).unsupported&&over.info.srt_gpu_words.empty(),"slot budget exceeded");
    for(unsigned gate=0;gate<4;++gate){
        auto p=SrtBatchingFixture::MakeProgram(true,4);
        if(gate==0)p.has_address_writes=true;
        if(gate==1)p.source_reads.push_back({0x100000,4});
        if(gate==2)p.shader_hash=0x552d823dcfcf2deeull;
        if(gate==3)p.info.uses_dma=false;
        Check(PlanSrtGpuWords(p,true).selected==0&&p.info.flattened_srt_words==0,"unsupported gate lost");
    }
}

ResourcePlan ConditionalPlan(bool enabled){
    auto p=SrtBatchingFixture::MakeProgram(true,32);
    p.shader_hash=0x94567;
    auto& entry=*p.blocks.front();
    for(uint32_t i=0;i<2;++i){
        auto block=std::make_unique<Block>();block->id=i+1;
        p.blocks.push_back(block.get());p.block_storage.push_back(std::move(block));
    }
    auto& yes=*p.blocks[1];auto& no=*p.blocks[2];
    // Move each GPU ReadConst and its Reference to the branch that consumes it;
    // retained raw reads remain planning nodes in the entry block.
    for(auto it=entry.begin();it!=entry.end();){
        auto current=it++;
        const Inst* read=&*current;
        if(read->GetOpcode()==ValueOpcode::ReferenceU32)read=read->Arg(0).Resolve().TryInstruction();
        if(!read||read->GetOpcode()!=ValueOpcode::ReadConst)continue;
        const auto slot=read->Arg(1).U32();
        auto& target=slot<20?yes:no;
        target.Instructions().splice(target.end(),entry.Instructions(),current);
    }
    const auto handle=p.srt_reads[0].value.Instruction()->Arg(0);
    auto& raw=entry.AppendNewInst(ValueOpcode::LoadAddressU32,{handle,Value(16u),Value(0u),Value(true)});
    raw.SetFlags(MemoryFlags{.index=0,.pc=0x800});
    const auto condition_slot=uint32_t(p.srt_reads.size());
    p.srt_reads.push_back({Value(&raw),condition_slot});
    auto& srt=entry.AppendNewInst(ValueOpcode::GetSrtResource);
    auto& word=entry.AppendNewInst(ValueOpcode::ReadConst,{Value(&srt),Value(condition_slot)});
    auto& condition=entry.AppendNewInst(ValueOpcode::IEqual32,{Value(&word),Value(1u)});
    entry.condition=Value(&condition);
    entry.terminator.kind=Libs::Graphics::ShaderRecompiler::CFG::TerminatorKind::ConditionalBranch;
    entry.terminator.true_block=&yes;entry.terminator.false_block=&no;
    entry.AddBranch(&yes);entry.AddBranch(&no);
    const auto stats=PlanSrtGpuWords(p,enabled);
    Check(!enabled||(stats.selected==32&&p.srt_reads.back().gpu_address_offset==UINT32_MAX),
          "condition read delegated or branch leaves lost");
    auto plan=ExtractResourcePlan(p);
    Check(plan.control_flow.size()==3,"conditional fixture did not retain control flow");
    return plan;
}

void TestConditionalReachability(){
    auto old=ConditionalPlan(false),next=ConditionalPlan(true);
    Memory a(true,32),b(true,32);a.has_condition=b.has_condition=true;
    ResourceSnapshot sa,sb;ResourceSpecialization va,vb;
    std::vector<uint32_t> upload;
    for(bool dirty:{true,false,true})for(const auto [choice,unknown]:std::array<std::pair<uint32_t,bool>,6>{{{1,false},{1,false},
            {0,false},{0,false},{1,true},{1,false}}}){
        a.dirty=b.dirty=dirty;
        a.condition=b.condition=choice;a.unknown_condition=b.unknown_condition=unknown;
        Check(MaterializeResources(old,a.Runtime(false),sa,va)&&
              MaterializeResources(next,b.Runtime(true),sb,vb),"conditional materialization");
        Check(va==vb&&sa.buffers==sb.buffers&&sa.specialization_reads.size()==sb.specialization_reads.size(),
              "conditional descriptor/specialization changed");
        Check(sb.has_deferred_srt==dirty,"conditional deferred flag did not reset");
        SrtGpuWordBindings state;state.Reset(&sb,next.info.srt_gpu_words.size(),sb.has_deferred_srt);
        Check(b.Bind(next,sb,state,upload),"conditional bind");
        auto normalized=sb.flattened_srt;
        const auto& bound=state.uses_snapshot?sb.flattened_srt:upload;
        for(const auto& word:next.info.srt_gpu_words){
            const uint64_t address=uint64_t(bound[word.address_lo])|(uint64_t(bound[word.address_hi])<<32);
            uint32_t value=bound[word.slot];
            if(address)Check(b.Word(address,value),"conditional page-table value");
            normalized[word.slot]=value;
            const bool active=unknown||(choice==1?word.slot<20:word.slot>=20);
            Check((active&&dirty)==(address!=0),"inactive branch leaked a guest address or active leaf lost");
        }
        normalized.resize(sa.flattened_srt.size());
        Check(normalized==sa.flattened_srt,"conditional normalized flat differs from baseline");
        Check(next.scratch.serial_path&&next.scratch.serial_path->ready&&
              next.scratch.serial_path->guards.size()==1,"serial-path case was not exercised");
    }
}

void TestGroupedCleanLogAndFlag(){
    auto plan=Plan(true,32,0x95678,true);
    plan.capture_specialization_reads=true;
    Memory memory(true,32);
    ResourceSnapshot snapshot;ResourceSpecialization specialization;SrtReadLog log;
    {const auto runtime=memory.Runtime(true);ScopedSrtReadLog scope(log,runtime,true);
        Check(MaterializeResources(plan,scope.Runtime(),snapshot,specialization),"captured clean groups");}
    Check(!snapshot.has_deferred_srt&&snapshot.specialization_reads.size()==36&&
          log.complete&&log.values.size()==36*4&&log.entries.size()==12,
          "clean groups lost CPU values/range capture or retained per-word mapping replay");
    Check(SrtReadLogMatches(log,memory.Runtime(true)),"clean grouped log did not replay");
    ++memory.version;
    Check(!SrtReadLogMatches(log,memory.Runtime(true)),"clean grouped log accepted changed leaf values");
    memory.dirty=true;
    Check(MaterializeResources(plan,memory.Runtime(true),snapshot,specialization)&&
          snapshot.has_deferred_srt,"dirty walk did not set deferred flag");
    memory.dirty=false;
    Check(MaterializeResources(plan,memory.Runtime(true),snapshot,specialization)&&
          !snapshot.has_deferred_srt,"later clean walk retained stale deferred flag");
    snapshot.has_deferred_srt=true;plan.srt_plan_complete=false;
    Check(!MaterializeResources(plan,memory.Runtime(true),snapshot,specialization)&&
          !snapshot.has_deferred_srt,"failed output retained deferred flag");
}

void TestMixedPublicationOrder(){
    // Local publication contract, independent of whether a particular scheduler
    // currently leaves such a publication pending at a gameplay boundary.
    struct Publication {
        Memory* memory=nullptr;
        bool published=false;
        unsigned clean_later=0;
        static bool Read(void* opaque,uint64_t address,uint32_t* out,size_t count,bool clean){
            auto& self=*static_cast<Publication*>(opaque);
            const auto leaf=self.memory->layout.leaf_address;
            const bool early=address>=leaf&&address<leaf+64;
            const bool later=address>=leaf+64&&address<leaf+128;
            if(clean&&early){std::fill_n(out,count,0xdeadbeefu);return false;}
            if(clean&&later)++self.clean_later;
            if(!clean&&early)self.published=true;
            for(size_t i=0;i<count;++i){
                if(!self.memory->Word(address+4*i,out[i]))return false;
                if(address+4*i>=leaf+64&&address+4*i<leaf+128&&self.published)out[i]+=10000;
            }
            return true;
        }
    };
    auto old=Plan(true,32,0x96789,false),next=Plan(true,32,0x96789,true);
    Memory a(true,32),b(true,32);a.resident=b.resident=false;
    Publication pa{&a},pb{&b};
    a.reader_context=&pa;b.reader_context=&pb;
    a.external_read=b.external_read=Publication::Read;
    ResourceSnapshot sa,sb;ResourceSpecialization va,vb;
    Check(MaterializeResources(old,a.Runtime(false),sa,va)&&
          MaterializeResources(next,b.Runtime(true),sb,vb),"mixed publication materialization");
    Check(sb.has_deferred_srt&&pb.clean_later==0&&!pb.published,
          "walker copied later clean group before earlier deferred publication");
    SrtGpuWordBindings state;state.Reset(&sb,next.info.srt_gpu_words.size(),sb.has_deferred_srt);
    std::vector<uint32_t> upload;
    Check(b.Bind(next,sb,state,upload)&&pb.published&&pb.clean_later==1,
          "bind did not consume publication before later clean group");
    Check(std::equal(sa.flattened_srt.begin(),sa.flattened_srt.end(),upload.begin()),
          "mixed clean/coherent values differ from original callback order");
    const auto calls=b.ordinary,clean=b.clean;
    Check(b.Bind(next,sb,state,upload)&&b.ordinary==calls&&b.clean==clean,
          "mixed rebind repeated CPU callbacks");

    // Guest addresses descend: grouping must still respect slot order, not
    // sort addresses before a coherent callback that changes a later slot.
    const std::array<SrtGpuWord,2> words{{{0,2,3},{1,4,5}}};
    const std::array<uint32_t,6> source{0,0,0x20000,0,0x10000,0};
    bool published=false;unsigned reads=0;
    state.Reset(source.data(),words.size());
    Check(state.Resolve(source.data(),std::span<const SrtGpuWord>{words},
        std::span<const uint32_t>{source},upload,[](uint64_t,uint64_t){return true;},
        [](uint64_t,uint64_t){return false;},
        [&](uint64_t address,std::span<uint32_t> out){
            out[0]=address==0x10000?(published?29:7):0xdeadbeef;
            return address==0x10000;
        },[&](uint64_t,uint32_t& out){++reads;published=true;out=11;return true;})&&
        upload[0]==11&&upload[1]==29&&reads==1,"address sort reordered coherent and clean slots");
}

void TestPcRelightRemainsCpu(){
    const char* current=std::getenv("KYTY_DS_PC_RENDER_PARITY");
    const std::string previous=current?current:"";
    const bool had_value=current!=nullptr;
#if defined(_WIN32)
    _putenv_s("KYTY_DS_PC_RENDER_PARITY","1");
#else
    setenv("KYTY_DS_PC_RENDER_PARITY","1",1);
#endif
    auto old=ConditionalPlan(false),next=ConditionalPlan(true);
    old.shader_hash=next.shader_hash=0xbcbcc6ba1e68c974ull;
    old.capture_specialization_reads=next.capture_specialization_reads=true;
    Memory a(true,32),b(true,32);a.has_condition=b.has_condition=true;a.dirty=b.dirty=true;
    ResourceSnapshot sa,sb;ResourceSpecialization va,vb;
    Check(MaterializeResources(old,a.Runtime(false),sa,va)&&
          MaterializeResources(next,b.Runtime(true),sb,vb),"PC relight CPU materialization");
    Check(!sb.has_deferred_srt&&sa.buffers==sb.buffers&&va==vb&&
          std::equal(sa.flattened_srt.begin(),sa.flattened_srt.end(),sb.flattened_srt.begin()),
          "PC relight emitted an unfinalized guest payload");
    for(const auto& word:next.info.srt_gpu_words)
        Check(sb.flattened_srt[word.address_lo]==0&&sb.flattened_srt[word.address_hi]==0,
              "PC relight nonzero aux with CPU-only output");
#if defined(_WIN32)
    _putenv_s("KYTY_DS_PC_RENDER_PARITY",had_value?previous.c_str():"");
#else
    if(had_value)setenv("KYTY_DS_PC_RENDER_PARITY",previous.c_str(),1);
    else unsetenv("KYTY_DS_PC_RENDER_PARITY");
#endif
}

void Run(){TestMaterializeAndBind();TestLateOwnershipAndFailure();TestReadLogCaptureAndUnmapped();
    TestAdmission();TestClassifierBounds();TestConditionalReachability();
    TestGroupedCleanLogAndFlag();TestMixedPublicationOrder();TestPcRelightRemainsCpu();}
} // namespace SrtGpuWordTests

#ifndef KYTY_SRT_GPU_WORD_NO_MAIN
namespace Common {
int DbgExitHandler(const char* f,int n,std::string_view s){std::fprintf(stderr,"%s:%d %.*s\n",f,n,int(s.size()),s.data());std::abort();}
int DbgExitHandler(const char* f,int n,fmt::text_style,std::string_view s){return DbgExitHandler(f,n,s);}
int DbgExitIfHandler(const char* e,const char* f,int n){std::fprintf(stderr,"%s:%d %s\n",f,n,e);return 1;}
void DbgExit(int){std::abort();}
}
int main(){SrtGpuWordTests::Run();std::puts("SrtGpuWordTests: all cases passed (host contracts, no Vulkan execution)");}
#include "graphics/shader/recompiler/ir/Block.cpp"
#include "graphics/shader/recompiler/ir/Program.cpp"
#include "graphics/shader/recompiler/ir/Type.cpp"
#include "graphics/shader/recompiler/ir/Value.cpp"
#include "graphics/shader/recompiler/ir/opcodes/ValueOpcodes.cpp"
#endif
