#ifndef PROJECTED_BUILD
#define PROJECTED_BUILD 1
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
    if (!ok) { std::fprintf(stderr, "ProjectionTests: %s\n", message); std::abort(); }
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
    std::array<std::array<uint32_t, 4>, 64> cpu {}, gpu {};
    std::array<bool, 64> dirty {};
    std::vector<Event> events;
    uint64_t normal = 0, clean = 0, mapped = 0, publications = 0;
    bool record = true, mutate_unused = false, mapped_ok = true;
    bool mutate_clean = false, mutate_miss_end = false;
    uint32_t fail_normal_at = 0;
    static thread_local Memory* current;
    Memory() {
        for (uint32_t i = 0; i < 64; ++i)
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
            if ((Clean && self.mutate_clean) ||
                (!Clean && self.mutate_miss_end && word + words.size() == 4)) {
                self.user[0] = 0x120000;
                self.user[7] = 0x76543210;
            }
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

void TestProjectedSequence() {
    auto cached = TableFixture(), reference = TableFixture();
    Memory a, b;
    a.mutate_unused = b.mutate_unused = true;
    ResourceMemo memo;
    ResourceSnapshot sa, sb;
    ResourceSpecialization va, vb;
    (void)ResourceMemo::TakeStats();
    for (uint32_t draw = 0; draw < 48; ++draw) {
        // Irrelevant GPU payload changes every draw; descriptor pointer only
        // changes every sixteen draws. Every dependency is compared exactly.
        a.Set(draw / 16, draw);
        b.Set(draw / 16, draw);
        if (draw == 7) {
            a.gpu[0][2] = b.gpu[0][2] = 1024;
            a.dirty[0] = b.dirty[0] = true;
        }
        Check(memo.Materialize(cached.plan, a.Runtime(), sa, va), "memo sequence failed");
        Check(MaterializeResources(reference.plan, b.Runtime(), sb, vb), "reference sequence failed");
        Check(SameSnapshot(sa, sb) && va == vb && a.user == b.user,
            "projected result, specialization, user payload or publication differs");
    }
    auto stats = ResourceMemo::TakeStats();
#if PROJECTED_BUILD
    Check(stats.hits == 44 && stats.misses == 3 && stats.stale == 1 && memo.Size() == 3,
        "projected sequence did not preserve relevant misses/stale validation");
    Check(stats.projected_hits == 44 && stats.projected_input_hits == 44,
        "projection counters did not identify changed excluded input words");
    Check(a.clean > 0 && a.normal == 16, "projected hits repeated ordinary reads");
#else
    Check(stats.hits == 0 && stats.stale == 0, "full-key baseline unexpectedly projected");
#endif
    Check(a.publications == 1 && b.publications == 1 && !a.dirty[0], "ownership publication skipped/repeated");
    Check(stats.rebased == 0 && stats.rebase_fail == 0, "projection performed rebasing");
}

void TestStaleAndFailurePrefix() {
    auto f = TableFixture();
    Memory m;
    ResourceMemo memo;
    ResourceSnapshot s;
    ResourceSpecialization v;
    Check(memo.Materialize(f.plan, m.Runtime(), s, v), "initial memory walk");
    m.events.clear();
    m.gpu[0][0] ^= 0x100;
    m.dirty[0] = true;
    (void)ResourceMemo::TakeStats();
    Check(memo.Materialize(f.plan, m.Runtime(), s, v), "stale refresh");
    Check(m.publications == 1 && m.normal == 8 && m.clean == 1,
        "dirty proof did not retain the existing validation-then-walk sequence");
    auto stats = ResourceMemo::TakeStats();
    Check(stats.stale == 1, "dirty bytes were accepted as a hit");
    m.events.clear();
    m.user[0] += 4096; // relevant miss; fail the second ordinary read
    m.fail_normal_at = static_cast<uint32_t>(m.normal + 2);
    const auto before = m.normal;
    Check(!memo.Materialize(f.plan, m.Runtime(), s, v), "failed callback accepted");
    Check(m.normal == before + 2, "failure repeated an ordinary prefix");
    auto reference = TableFixture();
    Memory independent;
    independent.user = m.user;
    independent.fail_normal_at = 2;
    ResourceSnapshot reference_snapshot;
    ResourceSpecialization reference_specialization;
    Check(!MaterializeResources(reference.plan, independent.Runtime(), reference_snapshot,
                                reference_specialization), "independent failure oracle accepted read");
    Check(m.events == independent.events,
          "relevant miss changed callback order, addresses, mapping checks or failure prefix");
    m.fail_normal_at = 0;
    Check(memo.Materialize(f.plan, m.Runtime(), s, v), "retry following refusal");
    m.mapped_ok = false;
    Check(memo.Materialize(f.plan, m.Runtime(), s, v) && s.flattened_srt == std::vector<uint32_t>(4),
        "unmapped read kept a cached value");
}

Fixture ConditionalFillFixture() {
    auto f = TableFixture();
    const auto original = f.plan.descriptor_sources[0].dwords[0];
    const auto other = f.Emit(ValueOpcode::IAdd32, {original, f.User(3)});
    f.plan.descriptor_sources[0].dwords[0] =
        f.Emit(ValueOpcode::SelectU32, {f.User(2), original, other});
    f.plan.uniform_fill.fill = {.kind = UniformFillKind::Buffer, .resource = 0, .words = 1};
    f.plan.uniform_fill.values[0] = f.User(4);
    f.plan.uniform_fill.pattern_size = f.User(5);
    f.plan.uniform_fill.element_count = f.User(6);
    f.Seal();
    return f;
}

void TestConditionalFillAndSources() {
    auto cached = ConditionalFillFixture(), reference = ConditionalFillFixture();
    Memory a, b;
    ResourceMemo memo;
    ResourceSnapshot sa, sb;
    ResourceSpecialization va, vb;
    a.user = b.user = {0x100000, 0, 1, 32, 0x1234, 1, 7, 0};
#if PROJECTED_BUILD
    Check(ExactMemoDependencyMask(cached.plan) == 0x7f, "conditional/fill dependency union incomplete");
#endif
    for (uint32_t i = 0; i < 12; ++i) {
        a.user[7] = b.user[7] = i;
        if (i == 2) a.user[2] = b.user[2] = 0; // choose the other descriptor arm
        if (i == 4) a.user[3] = b.user[3] = 64;
        if (i == 6) a.user[4] = b.user[4] = 0x9876;
        if (i == 8) a.user[6] = b.user[6] = 9;
        Check(memo.Materialize(cached.plan, a.Runtime(), sa, va) &&
              MaterializeResources(reference.plan, b.Runtime(), sb, vb), "conditional/fill walk failed");
        Check(SameSnapshot(sa,sb) && va == vb, "condition/fill projected a live input");
    }
    // Existing source-read policy must stay an uncached path irrespective of mask.
    auto calls = TableFixture();
    calls.plan.source_reads.push_back({0x100000,4});
    ResourceMemo linked;
    (void)ResourceMemo::TakeStats();
    for (uint32_t i = 0; i < 3; ++i) {
        a.Set(0,i);
        Check(linked.Materialize(calls.plan,a.Runtime(),sa,va), "source-read walk failed");
    }
    const auto stats = ResourceMemo::TakeStats();
    Check(stats.uncached == 3 && stats.hits == 0 && linked.Size() == 0,
          "source-changing program entered projected memo");
}

void TestKeyCompleteness() {
    std::array<uint32_t, 8> user {1,2,3,4,5,6,7,8};
    std::array<uint32_t, 3> groups {8,3,2};
    ExactMemoKey key {user, 0x1010101020202020, 0xabcdef0112345678, groups};
#if PROJECTED_BUILD
    key.user_data_mask = 0x25; // keep 0,2,5 exactly
#endif
    std::vector<uint32_t> stored;
    key.Assign(stored);
    const auto hash = key.Hash();
    for (size_t i = 0; i < user.size(); ++i) {
        user[i] ^= 0x80;
#if PROJECTED_BUILD
        const bool relevant = (key.user_data_mask >> i) & 1;
#else
        const bool relevant = true;
#endif
        Check(key.Matches(stored) != relevant && (key.Hash() == hash) != relevant,
            "key included irrelevant data or omitted relevant bits");
        user[i] ^= 0x80;
    }
    // All size/address/dispatch words remain exact, even if no plan node uses them.
    for (size_t i : {size_t{0}, size_t{9}, size_t{10}, size_t{11}, size_t{12}, size_t{13}, size_t{14}, size_t{15}, size_t{16}}) {
        stored[i] ^= 1;
        Check(!key.Matches(stored), "key weakened size/base/dispatch fields");
        stored[i] ^= 1;
    }
    Check(stored[1] == 1 && stored[2] == 2, "pre-callback complete serialization changed");
}

void TestReaderMutationContract() {
    auto f = TableFixture();
    Memory m;
    ResourceMemo memo;
    ResourceSnapshot snapshot;
    ResourceSpecialization specialization;
    m.mutate_miss_end = true;
    const auto original_user = m.user;
    Check(memo.Materialize(f.plan,m.Runtime(),snapshot,specialization), "mutating miss failed");
    // Ordinary materialization copies the post-reader payload. Its memo key
    // must still contain the input values from BEFORE that callback.
    Check(snapshot.user_data[0] == 0x120000 && snapshot.user_data[7] == 0x76543210,
          "miss changed the existing post-reader snapshot contract");
    const auto stored_payload = snapshot.user_data;
    m.user = original_user;
    m.mutate_miss_end = false;
    m.mutate_clean = true;
    (void)ResourceMemo::TakeStats();
    Check(memo.Materialize(f.plan,m.Runtime(),snapshot,specialization), "mutating validation failed");
    auto stats = ResourceMemo::TakeStats();
    Check(stats.hits == 1 && stats.misses == 0, "reader mutation changed pre-reader key");
#if PROJECTED_BUILD
    Check(stats.projected_hits == 1 && stats.projected_input_hits == 0,
          "projection counter observed post-reader mutation instead of inputs");
#endif
    Check(snapshot.user_data[0] == stored_payload[0], "projected hit changed relevant cached payload");
    Check(m.user[0] == 0x120000, "clean mutation not exercised");
    // A separate clean-hit case makes relevant and excluded words observably
    // different from their cached values, not accidentally equal to the miss.
    Memory n;
    ResourceMemo other;
    Check(other.Materialize(f.plan,n.Runtime(),snapshot,specialization), "second warmup failed");
    const auto warm = snapshot.user_data;
    n.mutate_clean = true;
    Check(other.Materialize(f.plan,n.Runtime(),snapshot,specialization), "second validation failed");
    Check(n.user[0] != warm[0] && snapshot.user_data[0] == warm[0],
          "relevant clean mutation leaked into an exact hit");
#if PROJECTED_BUILD
    Check(n.user[7] != warm[7] && snapshot.user_data[7] == n.user[7],
          "excluded payload was not refreshed after clean validation");
#else
    Check(snapshot.user_data[7] == warm[7], "baseline exact payload behavior changed");
#endif
    n.mutate_clean = false;
    (void)ResourceMemo::TakeStats();
    Check(other.Materialize(f.plan,n.Runtime(),snapshot,specialization), "new relevant key failed");
    stats = ResourceMemo::TakeStats();
    Check(stats.misses == 1 && snapshot.user_data[0] == n.user[0],
          "next call failed to key a relevant reader mutation");
}

void TestFullAndVariableKeyFallbacks() {
    auto f = TableFixture();
    Memory memory;
    ResourceMemo memo;
    ResourceSnapshot snapshot;
    ResourceSpecialization specialization;
    // Both present words are live. No key projection or excluded-word traversal
    // is needed, even though the plan would exclude a larger span's tail.
    auto runtime = memory.Runtime();
    runtime.user_data = std::span(memory.user).first(2);
    Check(memo.Materialize(f.plan,runtime,snapshot,specialization), "full-mask warmup failed");
    (void)ResourceMemo::TakeStats();
    Check(memo.Materialize(f.plan,runtime,snapshot,specialization), "full-mask hit failed");
    auto stats = ResourceMemo::TakeStats();
    Check(stats.hits == 1 && snapshot.user_data.size() == 2, "full-mask hit changed behavior");
#if PROJECTED_BUILD
    Check(stats.projected_hits == 0 && stats.projected_input_hits == 0,
          "full-mask hit entered projection");
#endif
    // More than 64 words cannot use this bounded dependency mask. Every word,
    // including the tail and the span size, retains the original exact policy.
    std::array<uint32_t,65> long_user {};
    long_user[0] = memory.user[0];
    runtime.user_data = long_user;
    Check(memo.Materialize(f.plan,runtime,snapshot,specialization), "long-span warmup failed");
    long_user[64] = 7;
    (void)ResourceMemo::TakeStats();
    Check(memo.Materialize(f.plan,runtime,snapshot,specialization), "long-span changed key failed");
    stats = ResourceMemo::TakeStats();
    Check(stats.misses == 1 && stats.hits == 0 && snapshot.user_data[64] == 7,
          "oversized span projected a tail input");
    runtime.user_data = std::span(long_user).first(64);
    (void)ResourceMemo::TakeStats();
    Check(memo.Materialize(f.plan,runtime,snapshot,specialization), "changed span size failed");
    stats = ResourceMemo::TakeStats();
    Check(stats.misses == 1 && stats.hits == 0 && snapshot.user_data.size() == 64,
          "key projected user-data span size");
}

#if PROJECTED_BUILD
void TestDependencyUnion() {
    auto f = TableFixture();
    Check(ExactMemoDependencyMask(f.plan) == 3, "ordinary table roots not classified");
    // Roots outside owned storage model hand-built plans and ensure that the
    // analysis does not silently rely on the list containing every dependency.
    Fixture external;
    f.plan.uniform_fill.pattern_size = external.User(2);
    f.plan.uniform_fill.element_count = external.User(3);
    f.plan.uniform_fill.values[0] = external.User(4);
    f.plan.control_flow.push_back({.condition = external.User(5)});
    f.plan.descriptor_sources[0].indirect_descriptor.emplace(
        DescriptorSource::IndirectDescriptor{});
    f.plan.descriptor_sources[0].indirect_descriptor->selector_mask = external.User(6);
    auto phi = external.Emit(ValueOpcode::Phi);
    phi.Instruction()->AddPhiOperand(nullptr, external.User(7));
    phi.Instruction()->AddPhiOperand(nullptr, phi);
    f.plan.descriptor_sources[0].indirect_descriptor->key_count = phi;
    Check(ExactMemoDependencyMask(f.plan) == 0xff, "inactive/fill/selector/cyclic roots omitted");
    phi.Instruction()->Invalidate();
    Fixture direct;
    auto sentinel = direct.Emit(ValueOpcode::IAdd32, {Value(1u), Value(2u)});
    direct.plan.srt_direct_reads.push_back({.inst = sentinel.Instruction(), .user_pair = 5});
    Check(ExactMemoDependencyMask(direct.plan) == (3ull << 5), "direct user pair omitted");
    direct.plan.source_reads.push_back({0x100000,4});
    Check(ExactMemoDependencyMask(direct.plan) == UINT64_MAX, "call/source input projected");
    Fixture malformed;
    malformed.Emit(ValueOpcode::GetUserData, {Value(ScalarReg(3))});
    Check(ExactMemoDependencyMask(malformed.plan) == UINT64_MAX, "out-of-base input projected");
    Fixture incomplete;
    incomplete.plan.srt_plan_complete = false;
    Check(ExactMemoDependencyMask(incomplete.plan) == UINT64_MAX, "incomplete plan projected");
    Fixture out_of_mask;
    out_of_mask.User(64);
    Check(ExactMemoDependencyMask(out_of_mask.plan) == UINT64_MAX, "out-of-mask input projected");
    Fixture large;
    for (size_t i = 0; i < 8193; ++i) large.Emit(ValueOpcode::IAdd32, {Value(1u),Value(2u)});
    Check(ExactMemoDependencyMask(large.plan) == UINT64_MAX, "analysis budget did not fail closed");
}

void TestPlanIdentityChange() {
    auto first = TableFixture(), second = TableFixture(), reference = TableFixture();
    for (auto* fixture : {&second,&reference}) {
        fixture->plan.descriptor_sources[0].dwords[0] = fixture->Emit(ValueOpcode::IAdd32,
            {fixture->plan.descriptor_sources[0].dwords[0], fixture->User(2)});
        fixture->Seal();
    }
    Memory cached, independent;
    cached.user[2] = independent.user[2] = 16;
    ResourceMemo memo;
    ResourceSnapshot actual, expected;
    ResourceSpecialization actual_variant, expected_variant;
    Check(memo.Materialize(first.plan,cached.Runtime(),actual,actual_variant), "plan switch warmup failed");
    (void)ResourceMemo::TakeStats();
    Check(memo.Materialize(second.plan,cached.Runtime(),actual,actual_variant) &&
          MaterializeResources(reference.plan,independent.Runtime(),expected,expected_variant),
          "new plan materialization failed");
    const auto stats = ResourceMemo::TakeStats();
    Check(stats.misses == 1 && stats.hits == 0 && SameSnapshot(actual,expected) &&
          actual_variant == expected_variant, "plan identity reused a previous dependency mask");
}

void TestGpuReadPolicyChange() {
    auto fixture = TableFixture();
    Memory memory;
    ResourceMemo memo;
    ResourceSnapshot snapshot;
    ResourceSpecialization specialization;
    auto runtime = memory.Runtime();
    Check(memo.Materialize(fixture.plan,runtime,snapshot,specialization), "policy warmup failed");
    const auto expected = snapshot;
    const auto expected_specialization = specialization;
    for (bool deferred : {true,false}) {
        runtime.defer_gpu_srt_reads = deferred;
        (void)ResourceMemo::TakeStats();
        Check(memo.Materialize(fixture.plan,runtime,snapshot,specialization), "policy transition failed");
        auto stats = ResourceMemo::TakeStats();
        Check(stats.misses == 1 && stats.hits == 0 && memo.Size() == 1 &&
              SameSnapshot(snapshot,expected) && specialization == expected_specialization,
              "GPU-read policy reused entries from another reader contract");
        Check(memo.Materialize(fixture.plan,runtime,snapshot,specialization), "steady policy failed");
        stats = ResourceMemo::TakeStats();
        Check(stats.hits == 1 && stats.misses == 0, "steady GPU-read policy lost its exact hit");
    }
}
#endif

void Benchmark(uint32_t mode) {
    constexpr uint32_t Draws = 60000;
    auto f = TableFixture();
    Memory m;
    m.record = false;
    ResourceMemo memo;
    ResourceSnapshot s;
    ResourceSpecialization v;
    (void)ResourceMemo::TakeStats();
    uint64_t sum = 0;
    const auto start = std::chrono::steady_clock::now();
    for (uint32_t i = 0; i < Draws; ++i) {
        m.Set(mode == 0 ? 0 : mode == 1 ? i % 64 : (i / 8) % 32, i);
        Check(memo.Materialize(f.plan, m.Runtime(), s, v), "benchmark materialization");
        sum += s.buffers[0].dwords[0] + s.user_data[7] + s.flattened_srt[2];
    }
    const double ms = std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    const auto stats = ResourceMemo::TakeStats();
    std::printf("projection=%d mode=%u draws=%u ms=%.3f checksum=%llu hits=%llu misses=%llu uncached=%llu ordinary=%llu clean=%llu size=%zu\n",
        PROJECTED_BUILD, mode, Draws, ms, (unsigned long long)sum,
        (unsigned long long)stats.hits, (unsigned long long)stats.misses,
        (unsigned long long)stats.uncached, (unsigned long long)m.normal,
        (unsigned long long)m.clean, memo.Size());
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
    ResourceMemo::SetSlots(8);
    TestKeyCompleteness();
    TestProjectedSequence();
    TestStaleAndFailurePrefix();
    TestConditionalFillAndSources();
    TestReaderMutationContract();
    TestFullAndVariableKeyFallbacks();
#if PROJECTED_BUILD
    TestDependencyUnion();
    TestPlanIdentityChange();
    TestGpuReadPolicyChange();
#endif
    std::puts("ProjectionTests: all cases passed");
    if (argc > 1 && std::string_view(argv[1]) == "--benchmark")
        for (uint32_t mode = 0; mode < 3; ++mode) Benchmark(mode);
}

#include "graphics/shader/recompiler/ir/Block.cpp"
#include "graphics/shader/recompiler/ir/Program.cpp"
#include "graphics/shader/recompiler/ir/Type.cpp"
#include "graphics/shader/recompiler/ir/Value.cpp"
#include "graphics/shader/recompiler/ir/opcodes/ValueOpcodes.cpp"
