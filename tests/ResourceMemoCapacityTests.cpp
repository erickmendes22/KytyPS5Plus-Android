// Host test using real ResourceMemo, SrtWalker and MaterializeResources.
// Readers model deterministic CPU/GPU publication; this is not a driver/gameplay test.
#ifndef PROJECTED_BUILD
#define PROJECTED_BUILD 1
#endif
#ifndef ADAPTIVE_BUILD
#define ADAPTIVE_BUILD 4
#endif
#include "graphics/shader/recompiler/ir/passes/ResourceMemo.h"
#include "graphics/shader/recompiler/ir/passes/ExactMemoKey.h"
#if PROJECTED_BUILD
#include "graphics/shader/recompiler/ir/passes/ExactMemoDependencies.h"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>

using namespace Libs::Graphics;
using namespace Libs::Graphics::ShaderRecompiler::IR;

namespace {
void Check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "ResourceMemoCapacityTests: %s\n", message); std::abort(); }
}

struct Fixture {
    ResourcePlan plan;
    Fixture() {
        plan.stage = ShaderType::Vertex;
        plan.user_data_base = 8;
        plan.user_data_count = 8;
        plan.resource_tracking_complete = plan.srt_plan_complete = true;
        plan.uniform_buffer_limit = 256;
        plan.memory_info.push_back({.kind = ResourceKind::ScalarAddress, .planning_only = true});
    }
    Value Emit(ValueOpcode op, std::initializer_list<Value> args = {}) {
        auto& node = plan.value_storage.emplace_back(op);
        size_t n = 0;
        for (auto arg : args) node.SetArg(n++, arg);
        return Value(&node);
    }
    Value User(uint32_t index) { return Emit(ValueOpcode::GetUserData, {Value(ScalarReg(index + plan.user_data_base))}); }
    void Seal() {
        CompileSrtWalker(plan);
        for (const auto& node : plan.value_storage) (void)node.EvaluationIndex(plan.evaluation_value_count);
        CompileSrtArithmeticProgram(plan);
    }
};

Fixture TableFixture() {
    Fixture f;
    auto handle = f.Emit(ValueOpcode::GetAddressResource, {f.User(0), f.User(1)});
    DescriptorSource descriptor;
    descriptor.dword_count = 4;
    for (uint32_t i = 0; i < 4; ++i) {
        auto value = f.Emit(ValueOpcode::LoadAddressU32, {handle, Value(i * 4), Value(0u), Value(true)});
        value.Instruction()->SetFlags(SrtReadFlags{.index = 0});
        f.plan.srt_reads.push_back({value, i});
        descriptor.dwords[i] = value;
    }
    // A shared structural descriptor expression: the 802 arithmetic executor
    // remains enabled in BOTH alternatives.
    auto base = descriptor.dwords[0];
    for (uint32_t i = 0; i < 12; ++i) {
        const auto next = f.Emit(ValueOpcode::IAdd32, {base, Value(i + 1)});
        base = f.Emit(ValueOpcode::BitwiseXor32, {next, Value(i + 1)});
    }
    descriptor.dwords[0] = f.Emit(ValueOpcode::BitwiseAnd32, {base, Value(0xfffffff0u)});
    f.plan.descriptor_sources.push_back(descriptor);
    f.plan.info.buffers.push_back({.source = 0});
    f.Seal();
    return f;
}

struct Event {
    uint64_t address;
    uint32_t bytes;
    uint8_t kind;
    bool ok;
    bool operator==(const Event&) const = default;
};

// Independent copies are used for memo and uncached reference. Dirty GPU bytes
// must publish before a normal read, while a clean proof refuses them.
struct Memory {
    std::array<uint32_t, 8> user {0x100000, 0, 0, 0, 0, 0, 0, 0};
    std::vector<std::array<uint32_t, 4>> cpu, gpu;
    std::vector<uint8_t> dirty;
    std::vector<Event> events;
    uint64_t normal = 0, clean = 0, mapped = 0, publications = 0;
    bool record = true, mutate_unused = false, mapped_ok = true;
    uint32_t fail_normal_at = 0;
    static thread_local Memory* current;
    Memory(uint32_t pages = 256) : cpu(pages), gpu(pages), dirty(pages) {
        for (uint32_t i = 0; i < pages; ++i)
            cpu[i] = gpu[i] = {0x500000 + i * 256, 0, 64, 0};
    }
    void Set(uint32_t page, uint32_t irrelevant) {
        user[0] = 0x100000 + page * 4096;
        for (uint32_t i = 2; i < user.size(); ++i) user[i] = irrelevant * 17 + i;
    }
    static bool Mapped(uint64_t address, uint64_t bytes) {
        ++current->mapped;
        if (current->record) current->events.push_back({address, static_cast<uint32_t>(bytes), 0, current->mapped_ok});
        return current->mapped_ok;
    }
    template<bool Clean>
    static bool Read(void* opaque, uint64_t address, std::span<uint32_t> words) {
        auto& self = *static_cast<Memory*>(opaque);
        auto& count = Clean ? self.clean : self.normal;
        ++count;
        const auto page = (address - 0x100000) / 4096;
        const auto word = (address & 4095) / 4;
        bool ok = page < self.cpu.size() && word + words.size() <= 4;
        if constexpr (Clean) ok = ok && !self.dirty[page];
        else ok = ok && (!self.fail_normal_at || count != self.fail_normal_at);
        if (ok) {
            if constexpr (!Clean) {
                if (self.dirty[page]) {
                    self.cpu[page] = self.gpu[page];
                    self.dirty[page] = false;
                    ++self.publications;
                }
            }
            std::copy_n(self.cpu[page].begin() + word, words.size(), words.begin());
            if (self.mutate_unused) self.user[7] = 0xabcd9876;
        }
        if (self.record) self.events.push_back({address, static_cast<uint32_t>(words.size_bytes()), Clean ? 4u : 1u, ok});
        return ok;
    }
    SrtRuntime Runtime() {
        current = this;
        return {.user_data = user, .read_memory = Read<false>, .userdata = this,
            .read_specialization_memory = Read<false>, .mapped = Mapped,
            .read_branch_memory = Read<false>, .read_clean_memory = Read<true>};
    }
};
thread_local Memory* Memory::current = nullptr;

bool SameSnapshot(const ResourceSnapshot& a, const ResourceSnapshot& b) {
    const auto& x = a.ds_transition_descriptor;
    const auto& y = b.ds_transition_descriptor;
    return a.buffers == b.buffers && a.images == b.images && a.samplers == b.samplers &&
        a.bindless_heaps == b.bindless_heaps && a.flattened_srt == b.flattened_srt &&
        a.user_data == b.user_data && a.specialization_reads == b.specialization_reads &&
        a.uniform_fill == b.uniform_fill && a.diagnostic_scalar_reads.empty() &&
        b.diagnostic_scalar_reads.empty() && a.diagnostic_scalar_complete == b.diagnostic_scalar_complete &&
        a.diagnostic_user_data_base == b.diagnostic_user_data_base &&
        x.captured == y.captured && x.active == y.active && x.normalized == y.normalized &&
        x.source == y.source && x.raw == y.raw;
}

void TestSequence(uint32_t working_set, bool vary_unused) {
    auto cached = TableFixture(), reference = TableFixture();
    Memory a, b;
    a.record = b.record = false;
    ResourceMemo memo;
    ResourceSnapshot sa, sb;
    ResourceSpecialization va, vb;
    (void)ResourceMemo::TakeStats();
    for (uint32_t draw = 0; draw < 4096; ++draw) {
        const auto page = draw % working_set;
        a.Set(page, vary_unused ? draw : 0);
        b.Set(page, vary_unused ? draw : 0);
        if (draw % 101 == 19) {
            a.gpu[page][2] = b.gpu[page][2] = 64 + draw;
            a.dirty[page] = b.dirty[page] = true;
        }
        a.mapped_ok = b.mapped_ok = draw % 131 != 71;
        Check(memo.Materialize(cached.plan, a.Runtime(), sa, va), "memo sequence failed");
        Check(MaterializeResources(reference.plan, b.Runtime(), sb, vb), "reference sequence failed");
        Check(SameSnapshot(sa, sb) && va == vb && a.user == b.user,
            "result, specialization, or user payload differs from uncached execution");
        Check(a.publications == b.publications && a.dirty == b.dirty,
            "coherent publication differs from uncached execution");
        Check(memo.Size() <= (ADAPTIVE_BUILD ? 32u : 8u), "entry bound exceeded");
    }
    auto stats = ResourceMemo::TakeStats();
    Check(stats.rebased == 0 && stats.rebase_fail == 0, "exact mode rebased");
}

void TestSlotLimit() {
    ResourceMemo::SetSlots(8);
    auto f = TableFixture();
    Memory m;
    m.record = false;
    ResourceMemo memo;
    ResourceSnapshot s;
    ResourceSpecialization v;
    for (uint32_t i = 0; i < 2048; ++i) {
        m.Set(i % 16, 0);
        Check(memo.Materialize(f.plan, m.Runtime(), s, v), "slot-limit materialization");
        Check(memo.Size() <= 8, "SetSlots bound exceeded");
    }
    ResourceMemo::SetSlots(256);
}


#if ADAPTIVE_BUILD == 4
void WarmCapacity(ResourceMemo& memo, ResourcePlan& plan, Memory& m) {
    ResourceSnapshot s;
    ResourceSpecialization v;
    for (uint32_t i = 0; i < 512; ++i) {
        m.Set(i % 16, 0);
        Check(memo.Materialize(plan, m.Runtime(), s, v), "warm budgeted memo");
    }
}
void TestGlobalBudget() {
    Check(ExactMemoExtraBudget::UsedSlots() == 0, "budget leaked before exhaustion test");
    auto f = TableFixture();
    Memory m;
    m.record = false;
    std::vector<std::unique_ptr<ResourceMemo>> memos;
    const size_t count = ExactMemoExtraBudget::MaxSlots / 8;
    for (size_t i = 0; i < count + 2; ++i) {
        auto memo = std::make_unique<ResourceMemo>();
        WarmCapacity(*memo, f.plan, m);
        Check(memo->Size() == (i < count ? 16u : 8u), "global exhaustion not respected");
        memos.push_back(std::move(memo));
        Check(ExactMemoExtraBudget::UsedSlots() <= ExactMemoExtraBudget::MaxSlots, "global slots overflow");
    }
    Check(ExactMemoExtraBudget::UsedSlots() == ExactMemoExtraBudget::MaxSlots, "budget did not fill");
    memos.resize(count / 2);
    Check(ExactMemoExtraBudget::UsedSlots() == ExactMemoExtraBudget::MaxSlots / 2, "destructor did not release quota");
    auto retry = std::make_unique<ResourceMemo>();
    WarmCapacity(*retry, f.plan, m);
    Check(retry->Size() == 16, "released slots unavailable to a new memo");
    memos.clear();
    retry.reset();
    Check(ExactMemoExtraBudget::UsedSlots() == 0, "budget leaked after destruction");
}
void TestLargeAndResetBudget() {
    auto f = TableFixture(), reference = TableFixture();
    Memory a,b;
    a.record = b.record = false;
    ResourceMemo memo;
    WarmCapacity(memo,f.plan,a);
    Check(memo.Size() == 16 && ExactMemoExtraBudget::UsedSlots() == 8, "no initial expansion");
    std::vector<uint32_t> large(4096,0);
    ResourceSnapshot sa,sb;
    ResourceSpecialization va,vb;
    for (uint32_t i = 0; i < 512; ++i) {
        a.Set((i / 8) % 16,0); b.Set((i / 8) % 16,0);
        std::copy(a.user.begin(),a.user.end(),large.begin());
        auto ra=a.Runtime(); ra.user_data=large;
        Check(memo.Materialize(f.plan,ra,sa,va), "large input materialization");
        auto rb=b.Runtime(); rb.user_data=large;
        Check(MaterializeResources(reference.plan,rb,sb,vb) && SameSnapshot(sa,sb) && va==vb,
              "large fallback changed output");
        if (i != 0) Check(memo.Size() <= 8 && ExactMemoExtraBudget::UsedSlots() == 0,
              "large admitted entry did not return expansion quota");
    }
    ResourceMemo reset;
    WarmCapacity(reset,f.plan,a);
    Check(ExactMemoExtraBudget::UsedSlots() == 8,"reset fixture did not reserve");
    auto runtime=a.Runtime(); runtime.read_clean_memory=nullptr;
    ResourceMemo::SetRebase(false);
    Check(reset.Materialize(f.plan,runtime,sa,va),"mode reset materialization");
    Check(ExactMemoExtraBudget::UsedSlots() == 0,"mode reset retained expansion quota");
    ResourceMemo::SetRebase(true);
}
#endif

void Benchmark(uint32_t working_set, bool vary_unused, uint32_t repeat,
               uint32_t draws, bool streaming, uint32_t phase) {
    auto f = TableFixture();
    Memory m(streaming ? draws + 128 : 256);
    m.record = false;
    ResourceMemo memo;
    ResourceSnapshot s;
    ResourceSpecialization v;
    (void)ResourceMemo::TakeStats();
    uint64_t sum = 0;
    size_t peak_entries = 0;
    const auto start = std::chrono::steady_clock::now();
    for (uint32_t i = 0; i < draws; ++i) {
        uint32_t page = streaming ? i : (i / repeat) % working_set;
        if (phase == 1 && i >= draws / 2) page = 128 + (i / repeat) % 8;
        if (phase == 2 && i < draws / 2) page = 128 + (i / repeat) % 8;
        m.Set(page, vary_unused ? i : 0);
        Check(memo.Materialize(f.plan, m.Runtime(), s, v), "benchmark materialization");
        peak_entries = std::max(peak_entries, memo.Size());
        sum += s.buffers[0].dwords[0] + s.user_data[7] + s.flattened_srt[2];
    }
    const double ns = std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-start).count() / draws;
    const auto stats = ResourceMemo::TakeStats();
    std::printf("projection=%d adaptive=%d ws=%u unused=%u repeat=%u stream=%u phase=%u draws=%u ns=%.3f checksum=%llu hits=%llu misses=%llu stale=%llu uncached=%llu evicted=%llu admission=%llu cooldown=%llu ordinary=%llu clean=%llu size=%zu peak=%zu\n",
        PROJECTED_BUILD, ADAPTIVE_BUILD, working_set, vary_unused, repeat, streaming, phase,
        draws, ns, (unsigned long long)sum, (unsigned long long)stats.hits,
        (unsigned long long)stats.misses, (unsigned long long)stats.stale,
        (unsigned long long)stats.uncached, (unsigned long long)stats.evicted,
        (unsigned long long)stats.admission_skips, (unsigned long long)stats.cooldown_skips,
        (unsigned long long)m.normal, (unsigned long long)m.clean, memo.Size(), peak_entries);
}
} // namespace

namespace Common {
int DbgExitHandler(const char*, int, std::string_view message) { std::fprintf(stderr,"%.*s\n",int(message.size()),message.data()); std::abort(); }
int DbgExitHandler(const char*, int, fmt::text_style, std::string_view message) { std::fprintf(stderr,"%.*s\n",int(message.size()),message.data()); std::abort(); }
int DbgExitIfHandler(const char*, const char*, int) { return 1; }
void DbgExit(int) { std::abort(); }
}

int main(int argc, char** argv) {
    ResourceMemo::SetEnabled(true);
    ResourceMemo::SetSlots(256);
    if (argc > 1 && std::string_view(argv[1]) == "--benchmark") {
        const uint32_t draws = argc > 2 ? std::strtoul(argv[2], nullptr, 10) : 60000;
        for (uint32_t ws : {8,16,32,128})
            for (bool unused : {false,true})
                for (uint32_t repeat : {1,8}) Benchmark(ws,unused,repeat,draws,false,0);
        Benchmark(0,false,1,draws,true,0);
        Benchmark(0,true,1,draws,true,0);
        Benchmark(32,false,1,draws,false,1);
        Benchmark(32,false,1,draws,false,2);
        return 0;
    }
    for (uint32_t ws : {8,16,32,128})
        for (bool unused : {false,true}) TestSequence(ws,unused);
    TestSlotLimit();
#if ADAPTIVE_BUILD == 4
    TestGlobalBudget();
    TestLargeAndResetBudget();
#endif
    std::puts("CapacityTests: 32768 comparisons with real uncached materialization passed; slot bounds and exact/no-rebase policy passed");
}

#include "graphics/shader/recompiler/ir/Block.cpp"
#include "graphics/shader/recompiler/ir/Program.cpp"
#include "graphics/shader/recompiler/ir/Type.cpp"
#include "graphics/shader/recompiler/ir/Value.cpp"
#include "graphics/shader/recompiler/ir/opcodes/ValueOpcodes.cpp"
