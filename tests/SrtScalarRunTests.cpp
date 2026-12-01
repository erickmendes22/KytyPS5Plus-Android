#define main MaterializationRegressionMain
#include "ResourceMaterializationTests.cpp"
#undef main

#include <chrono>
#include <string_view>

#ifndef SRT_WIDE_RUN_CANDIDATE
#define SRT_WIDE_RUN_CANDIDATE 1
#endif

namespace ScalarRunTests {
using namespace Libs::Graphics::ShaderRecompiler::IR;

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

struct Reader {
    std::array<uint32_t, 2> user{0x100000u, 0};
    uint64_t base = 0x100000u;
    std::array<uint32_t, 4096> bytes{};
    uint64_t dirty = 0, image = 0, pending = 0, unmapped = 0;
    uint64_t ordinary = 0, narrow = 0, broad = 0, broad_ok = 0, maps = 0, publishes = 0;
    bool stateful = false;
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
        }
        const bool ok = r.Copy(addr, values);
        if (r.stateful) for (auto& word : r.bytes) word += 13;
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
            .read_scalar_run = stateful ? nullptr : Narrow};
#if SRT_WIDE_RUN_CANDIDATE
        result.read_clean_run = wide && !stateful ? Broad : nullptr;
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
              reader.broad == broad_before, "capture wrapper passed wrong userdata to broad reader");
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
    return 0;
}
