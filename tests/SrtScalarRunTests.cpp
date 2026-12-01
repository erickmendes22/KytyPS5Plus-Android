#define main MaterializationRegressionMain
#include "ResourceMaterializationTests.cpp"
#undef main

#include <chrono>
#include <cstdlib>
#include <string_view>

#ifndef SRT_WIDE_RUN_CANDIDATE
#define SRT_WIDE_RUN_CANDIDATE 1
#endif
#ifndef SRT_CAPTURE_RUN_CANDIDATE
#define SRT_CAPTURE_RUN_CANDIDATE 1
#endif
#ifndef SRT_NESTED_RUN_CANDIDATE
#define SRT_NESTED_RUN_CANDIDATE 1
#endif

namespace ScalarRunTests {
using namespace Libs::Graphics::ShaderRecompiler::IR;

bool ExtendedRunsRequested() {
    const auto* value = std::getenv("KYTY_DS_SRT_EXTENDED_BATCH");
    return value != nullptr && std::string_view(value) == "1";
}

Program MakeProgram(uint32_t count, uint32_t stride) {
    Program p;
    p.stage = Libs::Graphics::ShaderType::Compute;
    p.srt_plan_complete = p.resource_tracking_complete = true;
    p.user_data_count = 2;
    p.info.uses_flattened_srt = p.info.uses_dma = true;
    p.memory_info.push_back({.kind = ResourceKind::ScalarAddress, .planning_only = true});
    auto& b = AddValueBlock(p);
    const auto emit = [&](ValueOpcode op, std::initializer_list<Value> args = {}) {
        return Value(&b.AppendNewInst(op, args));
    };
    using UserRegister = decltype(std::declval<Value>().ScalarRegister());
    const auto lo = emit(ValueOpcode::GetUserData, {Value(UserRegister(0))});
    const auto hi = emit(ValueOpcode::GetUserData, {Value(UserRegister(1))});
    const auto address = emit(ValueOpcode::GetAddressResource, {lo, hi});
    const auto table = emit(ValueOpcode::GetSrtResource);
    for (uint32_t i = 0; i < count; ++i) {
        const auto word = emit(ValueOpcode::LoadAddressU32,
            {address, Value(i * stride), Value(0u), Value(true)});
        word.Instruction()->SetFlags(MemoryFlags{.index = 0, .pc = 0x40u + i * 4});
        p.srt_reads.push_back({word, i});
        const auto loaded = emit(ValueOpcode::ReadConst, {table, Value(i)});
        emit(ValueOpcode::ReferenceU32, {loaded});
    }
    DescriptorSource descriptor;
    descriptor.dword_count = 4;
    descriptor.dwords = {Value(0x300000u), Value(0u), Value(256u), Value(0u)};
    p.descriptor_sources.push_back(descriptor);
    p.info.buffers.push_back({.source = 0});
    return p;
}

Program MakeNestedProgram(uint32_t count, uint32_t stride, uint32_t parents, bool distinct = false) {
    Program p;
    p.stage = Libs::Graphics::ShaderType::Compute;
    p.srt_plan_complete = p.resource_tracking_complete = true;
    p.user_data_count = 2;
    p.info.uses_flattened_srt = p.info.uses_dma = true;
    p.memory_info.push_back({.kind = ResourceKind::ScalarAddress, .planning_only = true});
    auto& block = AddValueBlock(p);
    const auto emit = [&](ValueOpcode op, std::initializer_list<Value> args = {}) {
        return Value(&block.AppendNewInst(op, args));
    };
    using Register = decltype(std::declval<Value>().ScalarRegister());
    const auto root = emit(ValueOpcode::GetAddressResource, {
        emit(ValueOpcode::GetUserData, {Value(Register(0))}),
        emit(ValueOpcode::GetUserData, {Value(Register(1))})});
    const auto load = [&](Value base, uint32_t offset) {
        const auto value = emit(ValueOpcode::LoadAddressU32, {base, Value(offset), Value(0u), Value(true)});
        value.Instruction()->SetFlags(MemoryFlags{.index = 0});
        return value;
    };
    const auto table = emit(ValueOpcode::GetSrtResource);
    const auto retain = [&](Value value) {
        const auto slot = uint32_t(p.srt_reads.size());
        p.srt_reads.push_back({value, slot});
        emit(ValueOpcode::ReferenceU32, {emit(ValueOpcode::ReadConst, {table, Value(slot)})});
    };
    const auto low = load(root, 0), high = load(root, 4);
    if (parents & 1u) retain(low);
    if (parents & 2u) retain(high);
    const auto common = emit(ValueOpcode::GetAddressResource, {low, high});
    for (uint32_t i = 0; i < count; ++i) {
        const auto base = distinct ? emit(ValueOpcode::GetAddressResource, {load(root, 0), load(root, 4)}) : common;
        retain(load(base, i * stride));
    }
    DescriptorSource descriptor;
    descriptor.dword_count = 4;
    descriptor.dwords = {Value(0x300000u), Value(0u), Value(256u), Value(0u)};
    p.descriptor_sources.push_back(descriptor);
    p.info.buffers.push_back({.source = 0});
    return p;
}

struct Reader {
    std::array<uint32_t, 2> user{0x100000u, 0};
    uint64_t base = 0x100000u;
    std::array<uint32_t, 4096> bytes{};
    uint64_t dirty = 0, image = 0, pending = 0, unmapped = 0;
    uint64_t ordinary = 0, narrow = 0, broad = 0, broad_ok = 0, maps = 0, publishes = 0;
    bool stateful = false;
    bool mutate_user_data = false, mutate_user_on_publish = false;
    static inline thread_local Reader* current = nullptr;
    bool Range(uint64_t addr, uint64_t size) const {
        return size != 0 && addr >= base && size <= sizeof(bytes) &&
               addr - base <= sizeof(bytes) - size && (addr & 3u) == 0;
    }
    static bool Contains(uint64_t addr, uint64_t size, uint64_t point) {
        return point != 0 && addr <= point && point - addr < size;
    }
    static bool Mapped(uint64_t addr, uint64_t size) {
        ++current->maps;
        return current->Range(addr, size) && !Contains(addr, size, current->unmapped);
    }
    bool Copy(uint64_t addr, std::span<uint32_t> values) {
        if (!Range(addr, values.size_bytes())) return false;
        std::memcpy(values.data(), reinterpret_cast<const uint8_t*>(bytes.data()) + addr - base,
                    values.size_bytes());
        return true;
    }
    static bool Ordinary(void* data, uint64_t addr, std::span<uint32_t> values) {
        auto& r = *static_cast<Reader*>(data);
        ++r.ordinary;
        if (Contains(addr, values.size_bytes(), r.dirty) ||
            Contains(addr, values.size_bytes(), r.image)) {
            ++r.publishes;
            r.dirty = r.image = 0;
            if (r.mutate_user_on_publish) r.user[0] += 64u;
        }
        const bool ok = r.Copy(addr, values);
        if (r.stateful) for (auto& word : r.bytes) word += 13;
        if (r.mutate_user_data) r.user[0] += 4u;
        return ok;
    }
    static bool ProofImpl(void* data, uint64_t addr, std::span<uint32_t> values, bool broad) {
        auto& r = *static_cast<Reader*>(data);
        return !values.empty() && values.size_bytes() <= 4096 &&
            (addr & 4095u) + values.size_bytes() <= 4096 &&
            r.Range(addr, values.size_bytes()) &&
            !Contains(addr, values.size_bytes(), r.dirty) &&
            !Contains(addr, values.size_bytes(), r.image) &&
            (!broad || !Contains(addr, values.size_bytes(), r.pending)) &&
            !Contains(addr, values.size_bytes(), r.unmapped) && r.Copy(addr, values);
    }
    static bool Proof(void* data, uint64_t addr, std::span<uint32_t> values) {
        // Match 802: the narrow/ordinary reader has no pending-publication
        // query. Only the new broad proof refuses it. These modeled cases
        // certify refusal/fallback equivalence, not resolution of publication.
        return ProofImpl(data, addr, values, false);
    }
    static bool Narrow(void* data, uint64_t addr, std::span<uint32_t> values) {
        ++static_cast<Reader*>(data)->narrow;
        return values.size() <= 16 && Mapped(addr, values.size_bytes()) && Proof(data, addr, values);
    }
    static bool Broad(void* data, uint64_t addr, std::span<uint32_t> values) {
        auto& r = *static_cast<Reader*>(data);
        ++r.broad;
        const bool ok = ProofImpl(data, addr, values, true);
        r.broad_ok += ok;
        return ok;
    }
    SrtRuntime Runtime(bool wide) {
        current = this;
        auto result = SrtRuntime{.user_data = user, .read_memory = Ordinary, .userdata = this,
            .read_specialization_memory = Ordinary, .mapped = Mapped,
            .read_branch_memory = Ordinary, .read_clean_memory = Proof,
            .read_scalar_run = stateful || mutate_user_data ? nullptr : Narrow};
#if SRT_WIDE_RUN_CANDIDATE
        result.read_clean_run = wide && !stateful && !mutate_user_data ? Broad : nullptr;
#else
        (void)wide;
#endif
        return result;
    }
    void Reset(uint32_t draw, uint32_t page_offset) {
        base = 0x100000u + (draw % 7) * 32768u;
        user = {uint32_t(base + page_offset), uint32_t((base + page_offset) >> 32)};
        for (size_t i = 0; i < bytes.size(); ++i)
            bytes[i] = uint32_t(i * 37u + draw * 97u);
    }
};

bool Same(const ResourceSnapshot& a, const ResourceSnapshot& b) {
    return a.buffers == b.buffers && a.images == b.images && a.samplers == b.samplers &&
        a.bindless_heaps == b.bindless_heaps && a.flattened_srt == b.flattened_srt &&
        a.user_data == b.user_data && a.specialization_reads == b.specialization_reads &&
        a.uniform_fill == b.uniform_fill &&
        a.diagnostic_scalar_complete == b.diagnostic_scalar_complete &&
        a.diagnostic_scalar_reads.empty() == b.diagnostic_scalar_reads.empty();
}

void Functional() {
    uint64_t checked = 0, broad_ok = 0;
    for (uint32_t count : {1u, 2u, 16u, 64u, 128u})
    for (uint32_t stride : {4u, 8u, 16u, 64u}) {
        auto program = MakeProgram(count, stride);
        auto plan = ExtractResourcePlan(program);
        for (uint32_t draw = 0; draw < 12; ++draw)
        for (uint32_t offset : {0u, 4000u, 4092u})
        for (uint32_t mode = 0; mode < 9; ++mode) {
            Reader reference, candidate;
            reference.Reset(draw, offset);
            candidate = reference;
            const auto middle = uint64_t(reference.user[0]) + (count / 2) * stride;
            const auto position = mode >= 5 ? middle + 4u : middle;
            if (mode == 1 || mode == 5) reference.dirty = candidate.dirty = position;
            if (mode == 2 || mode == 6) reference.image = candidate.image = position;
            if (mode == 3 || mode == 7) reference.pending = candidate.pending = position;
            if (mode == 4) reference.unmapped = candidate.unmapped = middle;
            if (mode == 8) reference.stateful = candidate.stateful = true;
            ResourceSnapshot a, b;
            ResourceSpecialization va, vb;
            auto runtime = reference.Runtime(false);
            const bool oka = MaterializeResources(plan, runtime, a, va);
            runtime = candidate.Runtime(true);
            const bool okb = MaterializeResources(plan, runtime, b, vb);
            Check(oka == okb && Same(a, b) && va == vb &&
                      reference.publishes == candidate.publishes && reference.bytes == candidate.bytes,
                  "wide scalar run changed output, specialization, publication or stateful reader");
            broad_ok += candidate.broad_ok;
            ++checked;
        }
    }
    auto program = MakeProgram(64, 16);
    auto plan = ExtractResourcePlan(program);
    Reader reader;
    reader.Reset(4, 0);
    SrtReadLog log;
    log.merge_adjacent = false;
    const auto runtime = reader.Runtime(true);
    ResourceSnapshot snapshot;
    ResourceSpecialization specialization;
    {
        ScopedSrtReadLog logging(log, runtime, true);
        Check(MaterializeResources(plan, logging.Runtime(), snapshot, specialization), "logged run failed");
    }
    Check(log.complete && log.entries.size() == 128 && log.values.size() == 256,
          "wide run logged its gaps or overflowed exact access boundaries");
    for (size_t i = 0; i < 64; ++i) {
        const auto& map = log.entries[i * 2];
        const auto& read = log.entries[i * 2 + 1];
        Check(map.kind == SrtReadLog::Kind::Mapped && read.kind == SrtReadLog::Kind::Ordinary &&
                  map.bytes == 4 && read.bytes == 4 && map.address == reader.base + 16 * i &&
                  read.address == map.address, "logged run changed original field order");
    }
    const auto broad_before = reader.broad;
    plan.capture_specialization_reads = true;
    Check(MaterializeResources(plan, reader.Runtime(true), snapshot, specialization) &&
              (SRT_CAPTURE_RUN_CANDIDATE && ExtendedRunsRequested()
                  ? reader.broad > broad_before : reader.broad == broad_before),
          "capture wrapper lost scalar proof capability or passed wrong userdata");
    auto large_program = MakeProgram(1024, 4);
    auto large_plan = ExtractResourcePlan(large_program);
    Reader large_reader;
    large_reader.Reset(0, 0);
    SrtReadLog large_log;
    large_log.merge_adjacent = false;
    large_log.max_value_bytes = 4096;
    const auto large_runtime = large_reader.Runtime(true);
    {
        ScopedSrtReadLog logging(large_log, large_runtime, true);
        Check(MaterializeResources(large_plan, logging.Runtime(), snapshot, specialization),
              "large contiguous logged run failed");
    }
    Check(large_log.complete && large_log.values.size() == 4096 && large_log.entries.size() == 128,
          "wide run changed exact memo admission of a 1024-word contiguous table");
    ResourceMemo original_memo, wide_memo;
    ResourceMemo::SetEnabled(true);
    ResourceMemo::SetSlots(8);
    auto memo_program = MakeProgram(64, 16);
    auto memo_plan = ExtractResourcePlan(memo_program);
    Reader original_memory, wide_memory;
    for (uint32_t draw = 0; draw < 256; ++draw) {
        // Mix cold keys, steady hits, early/middle/late mutations and eviction.
        const auto key = draw / 16;
        original_memory.Reset(key, 0);
        if (draw % 8 == 0) original_memory.bytes[0] ^= draw;
        if (draw % 8 == 1) original_memory.bytes[32 * 4] ^= draw;
        if (draw % 8 == 2) original_memory.bytes[63 * 4] ^= draw;
        wide_memory = original_memory;
        ResourceSnapshot a, b;
        ResourceSpecialization va, vb;
        const bool oka = original_memo.Materialize(memo_plan, original_memory.Runtime(false), a, va);
        const bool okb = wide_memo.Materialize(memo_plan, wide_memory.Runtime(true), b, vb);
        Check(oka == okb && Same(a, b) && va == vb, "wide miss changed subsequent exact memo hit or stale result");
    }
    std::printf("scalar-run checked=%llu broad_successes=%llu candidate=%d\n",
        static_cast<unsigned long long>(checked), static_cast<unsigned long long>(broad_ok),
        SRT_WIDE_RUN_CANDIDATE);
}

bool SameLog(const SrtReadLog& a, const SrtReadLog& b) {
    if (a.complete != b.complete || a.merge_adjacent != b.merge_adjacent ||
        a.values != b.values || a.user_data_words != b.user_data_words || a.entries.size() != b.entries.size())
        return false;
    for (size_t i = 0; i < a.entries.size(); ++i) {
        const auto& x = a.entries[i]; const auto& y = b.entries[i];
        if (x.address != y.address || x.bytes != y.bytes || x.value_offset != y.value_offset ||
            x.kind != y.kind || x.ok != y.ok) return false;
    }
    return true;
}

void ObservedFunctional() {
    uint64_t checked = 0, baseline_reads = 0, candidate_reads = 0, wide = 0;
    for (uint32_t count : {1u, 2u, 4u, 8u, 16u, 64u, 128u, 1024u})
    for (uint32_t stride : {4u, 8u, 16u, 64u}) {
        if (uint64_t(count - 1u) * stride >= 16000u) continue;
        auto program = MakeProgram(count, stride);
        auto plan = ExtractResourcePlan(program);
        plan.capture_specialization_reads = true;
        for (uint32_t offset : {0u, 4000u, 4092u})
        for (uint32_t mode = 0; mode < 9; ++mode)
        for (bool exact : {false, true})
        for (bool logging : {false, true}) {
            Reader reference, candidate;
            reference.Reset(mode + 1u, offset);
            candidate = reference;
            const uint64_t middle = uint64_t(reference.user[0]) + (count / 2u) * stride;
            const uint64_t point = mode >= 5 ? middle + 4u : middle;
            if (mode == 1 || mode == 5) reference.dirty = candidate.dirty = point;
            if (mode == 2 || mode == 6) reference.image = candidate.image = point;
            if (mode == 3 || mode == 7) reference.pending = candidate.pending = point;
            if (mode == 4) reference.unmapped = candidate.unmapped = point;
            if (mode == 8) reference.stateful = candidate.stateful = true;
            ResourceSnapshot a, b;
            ResourceSpecialization va, vb;
            SrtReadLog la, lb;
            const auto run = [&](Reader& memory, bool batched, ResourceSnapshot& result,
                                 ResourceSpecialization& variant, SrtReadLog& log) {
                auto runtime = memory.Runtime(batched);
                if (!exact) runtime.read_clean_memory = nullptr;
                if (!batched) { runtime.read_scalar_run = nullptr; runtime.read_clean_run = nullptr; }
                if (!logging) return MaterializeResources(plan, runtime, result, variant);
                ScopedSrtReadLog scope(log, runtime, true);
                return MaterializeResources(plan, scope.Runtime(), result, variant);
            };
            const bool oka = run(reference, false, a, va, la);
            const bool okb = run(candidate, true, b, vb, lb);
            Check(oka == okb && Same(a, b) && va == vb &&
                      reference.publishes == candidate.publishes && reference.bytes == candidate.bytes,
                  "observed run changed resources, ranges, order or publication");
            Check(!logging || SameLog(la, lb), "observed run changed exact read log/admission shape");
            if (mode == 8)
                Check(reference.ordinary == candidate.ordinary && candidate.broad == 0 && candidate.narrow == 0,
                      "stateful observed reader was replaced by a proof");
            baseline_reads += reference.ordinary;
            candidate_reads += candidate.ordinary;
            wide += candidate.broad_ok;
            ++checked;
        }
    }

    // Wrappers compose in either order. The log belongs to the outer wrapper,
    // while both observers retain exactly the semantic DWORD ranges.
    for (bool logged_outside : {false, true})
    for (bool host_source : {false, true}) {
        auto program = MakeProgram(64, 16);
        auto plan = ExtractResourcePlan(program);
        plan.capture_specialization_reads = true;
        Reader reference, candidate;
        reference.Reset(1, 0); candidate = reference;
        std::vector<std::pair<uint64_t, uint64_t>> ra, rb;
        SrtReadLog la, lb;
        ResourceSnapshot a, b;
        ResourceSpecialization va, vb;
        const auto run = [&](Reader& memory, bool batch, auto& ranges, auto& log, auto& snapshot, auto& variant) {
            auto runtime = memory.Runtime(batch);
            if (!batch) { runtime.read_scalar_run = nullptr; runtime.read_clean_run = nullptr; }
            if (host_source) runtime.read_memory = nullptr;
            ScopedSrtThreadReader host(+[](void* data, uint64_t address, void* output, size_t size) {
                auto& memory = *static_cast<Reader*>(data);
                ++memory.ordinary;
                return memory.Copy(address, {static_cast<uint32_t*>(output), size / 4u});
            }, &memory);
            if (logged_outside) {
                SrtReadCapture outer(runtime, ranges);
                ScopedSrtReadLog logging(log, outer.ObservedRuntime(), true);
                return MaterializeResources(plan, logging.Runtime(), snapshot, variant);
            }
            ScopedSrtReadLog logging(log, runtime, true);
            SrtReadCapture outer(logging.Runtime(), ranges);
            return MaterializeResources(plan, outer.ObservedRuntime(), snapshot, variant);
        };
        const bool oka = run(reference, false, ra, la, a, va);
        const bool okb = run(candidate, true, rb, lb, b, vb);
        Check(oka && okb && Same(a, b) && va == vb && SameLog(la, lb) && ra == rb,
              "nested capture/log wrappers lost original userdata or semantic ranges");
        Check(ra.size() == 64 && a.specialization_reads.size() == 64,
              "captured interval added gaps or changed observer cardinality");
        if (host_source)
            Check(candidate.broad == 0 && candidate.narrow == 0 && candidate.ordinary == reference.ordinary,
                  "host-read capture changed callback kinds through logging");
    }

    // Clean and branch readers still retain their original callback policies.
    Reader policy;
    auto runtime = policy.Runtime(true);
    std::vector<std::pair<uint64_t, uint64_t>> ranges;
    SrtReadCapture capture(runtime, ranges);
    const auto observed = capture.ObservedRuntime();
    for (const auto transformed : {CleanRuntime(observed), BranchRuntime(observed)})
        Check(transformed.read_scalar_run == nullptr && transformed.read_clean_run == nullptr,
              "strict/branch runtime acquired an ordinary scalar capability");
    if (SRT_CAPTURE_RUN_CANDIDATE && ExtendedRunsRequested()) {
        Check(wide > 0 && candidate_reads < baseline_reads, "observed fixture never exercised the new path");
    } else {
        Check(wide == 0 && candidate_reads == baseline_reads, "disabled observed runs still attempted batching");
    }
    std::printf("observed-run checked=%llu baseline_callbacks=%llu candidate_callbacks=%llu broad=%llu candidate=%d\n",
        static_cast<unsigned long long>(checked), static_cast<unsigned long long>(baseline_reads),
        static_cast<unsigned long long>(candidate_reads), static_cast<unsigned long long>(wide),
        SRT_CAPTURE_RUN_CANDIDATE);
}

void NestedFunctional() {
    uint64_t checked = 0, reference_reads = 0, candidate_reads = 0, successful = 0;
    for (uint32_t count : {2u, 4u, 8u, 16u, 64u})
    for (uint32_t stride : {4u, 8u, 16u, 64u})
    for (uint32_t parents : {0u, 1u, 2u, 3u}) {
        auto program = MakeNestedProgram(count, stride, parents);
        auto plan = ExtractResourcePlan(program);
        for (bool captured : {false, true})
        for (bool logging : {false, true})
        for (uint32_t draw = 0; draw < 4; ++draw)
        for (uint32_t mode = 0; mode < 5; ++mode) {
            plan.capture_specialization_reads = captured;
            Reader reference, candidate;
            reference.Reset(draw, 0);
            const uint64_t table = reference.base + 4096u + (draw & 1u) * 4000u;
            reference.bytes[0] = uint32_t(table);
            reference.bytes[1] = uint32_t(table >> 32u);
            candidate = reference;
            const uint64_t middle = table + (count / 2u) * stride;
            if (mode == 1) reference.dirty = candidate.dirty = middle;
            if (mode == 2) reference.image = candidate.image = middle + 4u;
            if (mode == 3) reference.unmapped = candidate.unmapped = middle;
            // A reader with side effects supplies no pure run capability.
            if (mode == 4) reference.stateful = candidate.stateful = true;
            ResourceSnapshot a, b;
            ResourceSpecialization va, vb;
            SrtReadLog la, lb;
            const auto run = [&](Reader& memory, bool batching, auto& snapshot, auto& variant, auto& log) {
                auto runtime = memory.Runtime(batching);
                if (!batching) { runtime.read_scalar_run = nullptr; runtime.read_clean_run = nullptr; }
                if (!logging) return MaterializeResources(plan, runtime, snapshot, variant);
                ScopedSrtReadLog scope(log, runtime, true);
                return MaterializeResources(plan, scope.Runtime(), snapshot, variant);
            };
            const bool oka = run(reference, false, a, va, la);
            const bool okb = run(candidate, true, b, vb, lb);
            Check(oka == okb && Same(a, b) && va == vb && reference.bytes == candidate.bytes &&
                      reference.publishes == candidate.publishes,
                  "nested grouping changed order, pointer generation, publication or output");
            // Existing root-UD narrow runs may coalesce the two pointer fields.
            // Captured runs and nested fields must retain the original log.
            if (logging && captured)
                Check(SameLog(la, lb), "nested capture changed semantic log entries");
            reference_reads += reference.ordinary;
            candidate_reads += candidate.ordinary;
            successful += candidate.broad_ok;
            ++checked;
        }
    }

    // Distinct retained pointer expressions must not be merged because they
    // happened to return the same address in a previous invocation.
    for (bool distinct : {false, true}) {
        auto program = MakeNestedProgram(8, 16, 3, distinct);
        auto plan = ExtractResourcePlan(program);
        const auto& first = plan.srt_direct_reads[2];
        const bool grouped = !distinct && SRT_NESTED_RUN_CANDIDATE && ExtendedRunsRequested();
        Check(first.clean_run_length == (grouped ? 8 : 1),
              "nested group ignored its pointer identity or the opt-in");
    }

    // Evaluate low and high under separate reader contexts first. Neither
    // completed context can be treated as the current walker's memo.
    for (uint32_t clean_parent : {1u, 2u, 3u}) {
        auto program = MakeNestedProgram(8, 16, 3);
        auto plan = ExtractResourcePlan(program);
        plan.capture_specialization_reads = true;
        for (uint32_t i = 0; i < 2; ++i) {
            const bool clean = ((clean_parent >> i) & 1u) != 0;
            plan.srt_clean_slots[i] = clean;
            auto* inst = plan.srt_reads[i].value.ResolveInstruction();
            auto flags = inst->Flags<SrtReadFlags>();
            flags.clean = clean;
            inst->SetFlags(flags);
        }
        // The extracted plan keeps this table and the retained instruction's
        // policy consistent. Recompile the structural groups after marking it.
        CompileSrtWalker(plan);
        Reader reference, candidate;
        reference.Reset(clean_parent, 0);
        reference.bytes[0] = uint32_t(reference.base + 4096u);
        reference.bytes[1] = uint32_t(reference.base >> 32u);
        candidate = reference;
        const auto runtime = [&](Reader& memory, bool batching) {
            auto r = memory.Runtime(batching);
            if (!batching) { r.read_scalar_run = nullptr; r.read_clean_run = nullptr; }
            r.read_specialization_memory = +[](void* data, uint64_t address, std::span<uint32_t> out) {
                auto& m = *static_cast<Reader*>(data);
                if (!Reader::Ordinary(data, address, out)) return false;
                if (address == m.base) out[0] += 4096u;
                return true;
            };
            return r;
        };
        ResourceSnapshot a, b;
        ResourceSpecialization va, vb;
        const bool oka = MaterializeResources(plan, runtime(reference, false), a, va);
        const bool okb = MaterializeResources(plan, runtime(candidate, true), b, vb);
        Check(oka && okb && Same(a, b) && va == vb,
              "nested group borrowed another reader context's pointer");
    }
    std::printf("nested-run checked=%llu reference_callbacks=%llu candidate_callbacks=%llu broad=%llu candidate=%d\n",
        static_cast<unsigned long long>(checked), static_cast<unsigned long long>(reference_reads),
        static_cast<unsigned long long>(candidate_reads), static_cast<unsigned long long>(successful),
        SRT_NESTED_RUN_CANDIDATE);
}

void MemoStateFunctional() {
    uint32_t checked = 0;
    for (uint32_t stride : {4u, 16u})
    for (uint32_t state = 0; state < 12; ++state) {
        auto program = MakeNestedProgram(8, stride, 0);
        auto plan = ExtractResourcePlan(program);
        Reader reference, candidate;
        reference.Reset(state, 0);
        const uint64_t table = reference.base + 4096u;
        reference.bytes[0] = uint32_t(table);
        reference.bytes[1] = uint32_t(table >> 32u);
        candidate = reference;
        SrtReadLog la, lb;
        std::vector<uint32_t> a, b;
        std::vector<std::pair<uint64_t, uint64_t>> ra, rb;
        const auto run = [&](Reader& memory, bool batch, auto& flat, auto& log, auto& ranges) {
            auto runtime = memory.Runtime(batch);
            if (!batch) { runtime.read_scalar_run = nullptr; runtime.read_clean_run = nullptr; }
            ScopedSrtReadLog logging(log, runtime, true);
            SrtReadCapture capture(logging.Runtime(), ranges);
            ResourcePlan::Scratch scratch;
            SrtWalker walker(plan, scratch, capture.ObservedRuntime());
            auto& context = scratch.evaluation_contexts.front();
            context.values.resize(plan.evaluation_value_count);
            context.unknown_epoch = table + 128u;
            const auto& first = plan.srt_direct_reads[0];
            auto& low = context.values[first.low_slot];
            auto& high = context.values[first.high_slot];
            const auto generation = context.generation;
            if (state == 0 || state == 1 || state >= 3) low = {table, generation};
            if (state == 0 || state == 2 || state >= 3) high = {table >> 32u, generation};
            if (state == 3) low = {table + 4096u, generation - 4u};
            if (state == 4) high = {1u, generation - 4u};
            if (state == 5) low.generation = generation | 1u;
            if (state == 6) high.generation = generation | 1u;
            if (state == 7) low = {context.unknown_epoch, generation | 2u};
            if (state == 8) high = {context.unknown_epoch, generation | 2u};
            if (state >= 9) {
                auto& other = scratch.evaluation_contexts.emplace_back();
                other.session = &walker;
                other.read_policy = 1u;
                other.generation = generation;
                other.values.resize(plan.evaluation_value_count);
                other.values[first.low_slot] = {table + 4096u, generation};
                other.values[first.high_slot] = {0u, generation};
                if (state != 10) low = {};
                if (state != 11) high = {};
            }
            return walker.RefreshFlatBuffer(flat);
        };
        const bool oka = run(reference, false, a, la, ra);
        const bool okb = run(candidate, true, b, lb, rb);
        Check(oka == okb && a == b && SameLog(la, lb) && ra == rb,
              "nested group used partial, stale, Visiting, Unknown or foreign-context memo");
        ++checked;
    }
    for (uint32_t parents : {0u, 1u, 2u, 3u})
    for (bool captured : {false, true})
    for (bool on_publish : {false, true}) {
        auto program = MakeNestedProgram(8, 16, parents);
        auto plan = ExtractResourcePlan(program);
        plan.capture_specialization_reads = captured;
        Reader reference, candidate;
        reference.Reset(parents, 0);
        reference.bytes[0] = uint32_t(reference.base + 4096u);
        reference.bytes[1] = uint32_t(reference.base >> 32u);
        reference.mutate_user_data = !on_publish;
        reference.mutate_user_on_publish = on_publish;
        if (on_publish) reference.dirty = reference.base;
        candidate = reference;
        ResourceSnapshot a, b;
        ResourceSpecialization va, vb;
        auto runtime = reference.Runtime(false);
        runtime.read_scalar_run = nullptr;
        const bool oka = MaterializeResources(plan, runtime, a, va);
        const bool okb = MaterializeResources(plan, candidate.Runtime(true), b, vb);
        Check(oka == okb && Same(a, b) && va == vb && reference.user == candidate.user &&
                  (on_publish || reference.ordinary == candidate.ordinary) &&
                  reference.publishes == candidate.publishes,
              "nested grouping changed callback-induced userdata mutation or refusal order");
        ++checked;
    }
    std::printf("nested-memo-state checked=%u candidate=%d\n", checked, SRT_NESTED_RUN_CANDIDATE);
}

void Benchmark() {
    for (uint32_t count : {1u, 16u, 64u, 128u})
    for (uint32_t stride : {4u, 16u, 64u}) {
        auto program = MakeProgram(count, stride);
        auto plan = ExtractResourcePlan(program);
        Reader reader;
        reader.Reset(0, 0);
        ResourceSnapshot snapshot;
        ResourceSpecialization specialization;
        constexpr uint32_t iterations = 20000;
        const auto runtime = reader.Runtime(true);
        uint64_t checksum = 0;
        for (uint32_t i = 0; i < 100; ++i)
            Check(MaterializeResources(plan, runtime, snapshot, specialization), "warmup failed");
        reader.ordinary = reader.broad = reader.broad_ok = reader.narrow = reader.maps = 0;
        const auto begin = std::chrono::steady_clock::now();
        for (uint32_t i = 0; i < iterations; ++i) {
            reader.bytes[0] = i;
            if (!MaterializeResources(plan, runtime, snapshot, specialization)) std::abort();
            checksum += snapshot.flattened_srt[0];
        }
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - begin).count();
        std::printf("{\"candidate\":%d,\"count\":%u,\"stride\":%u,\"ns_per_walk\":%.3f,"
                    "\"ordinary\":%llu,\"narrow\":%llu,\"broad\":%llu,\"maps\":%llu,\"checksum\":%llu}\n",
            SRT_WIDE_RUN_CANDIDATE, count, stride, double(ns) / iterations,
            static_cast<unsigned long long>(reader.ordinary), static_cast<unsigned long long>(reader.narrow),
            static_cast<unsigned long long>(reader.broad_ok), static_cast<unsigned long long>(reader.maps),
            static_cast<unsigned long long>(checksum));
    }
}
}

int main(int argc, char** argv) {
    if (argc > 1 && std::string_view(argv[1]) == "--benchmark") {
        ScalarRunTests::Benchmark();
        return 0;
    }
    MaterializationRegressionMain();
    ScalarRunTests::Functional();
    ScalarRunTests::ObservedFunctional();
    ScalarRunTests::NestedFunctional();
    ScalarRunTests::MemoStateFunctional();
    return 0;
}
