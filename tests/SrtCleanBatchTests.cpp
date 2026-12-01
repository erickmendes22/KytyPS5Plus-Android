#include "graphics/shader/recompiler/ir/passes/ResourceMemo.h"
#include "graphics/shader/recompiler/ir/passes/SrtCleanReplay.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <shared_mutex>
#include <string_view>

#ifndef COHERENCE_CANDIDATE
#define COHERENCE_CANDIDATE 1
#endif

using namespace Libs::Graphics;
using namespace Libs::Graphics::ShaderRecompiler::IR;
namespace {
void Check(bool value, const char* message) {
    if (!value) { std::fprintf(stderr, "SrtCleanBatchTests: %s\n", message); std::abort(); }
}
constexpr uint64_t Base = 0x100000;
struct Fixture {
    ResourcePlan plan;
    Fixture(uint32_t leaves, uint32_t stride, bool nested = false) {
        plan.stage = ShaderType::Vertex;
        plan.user_data_count = 8;
        plan.resource_tracking_complete = plan.srt_plan_complete = true;
        plan.uniform_buffer_limit = 256;
        plan.memory_info.push_back({.kind = ResourceKind::ScalarAddress, .planning_only = true});
        const auto user = [&](uint32_t word) { return Emit(ValueOpcode::GetUserData, {Value(ScalarReg(word))}); };
        auto handle = Emit(ValueOpcode::GetAddressResource, {user(0), user(1)});
        if (nested) {
            const auto pointer = Read(handle, 0, 0);
            handle = Emit(ValueOpcode::GetAddressResource, {pointer, Value(0u)});
        }
        DescriptorSource descriptor;
        descriptor.dword_count = 4;
        for (uint32_t i = 0; i < leaves; ++i) {
            auto word = Read(handle, i * stride, static_cast<uint32_t>(plan.srt_reads.size()));
            if (i < 4) descriptor.dwords[i] = word;
        }
        plan.descriptor_sources.push_back(descriptor);
        plan.info.buffers.push_back({.source = 0});
        CompileSrtWalker(plan);
        for (const auto& node : plan.value_storage) (void)node.EvaluationIndex(plan.evaluation_value_count);
        CompileSrtArithmeticProgram(plan);
    }
    Value Emit(ValueOpcode opcode, std::initializer_list<Value> args = {}) {
        auto& node = plan.value_storage.emplace_back(opcode);
        size_t index = 0;
        for (auto arg : args) node.SetArg(index++, arg);
        return Value(&node);
    }
    Value Read(Value handle, uint32_t offset, uint32_t flat) {
        auto word = Emit(ValueOpcode::LoadAddressU32, {handle, Value(offset), Value(0u), Value(true)});
        word.Instruction()->SetFlags(SrtReadFlags{.index = 0});
        plan.srt_reads.push_back({word, flat});
        return word;
    }
};
struct Event {
    uint64_t address;
    uint32_t bytes;
    bool operator==(const Event&) const = default;
};
// Stateful coherent-reader fixture. All variants use exactly these callbacks,
// a real shared_mutex for backing copies, and the same mapping/owner ranges.
// This does not simulate a Vulkan driver or measure phone performance.
struct Memory {
    std::array<uint32_t, 8> user {uint32_t(Base), 0, 0, 0, 0, 0, 0, 0};
    std::array<uint32_t, 32768> cpu {}, gpu {};
    std::shared_mutex backing_mutex;
    uint64_t dirty_begin = 0, dirty_end = 0;
    uint64_t image_begin = 0, image_end = 0;
    uint64_t pending_begin = 0, pending_end = 0;
    uint64_t unmapped_begin = 0, unmapped_end = 0;
    uint64_t generation = 1;
    uint64_t normal = 0, clean = 0, wide = 0, maps = 0, copies = 0, locks = 0, publications = 0;
    uint64_t wide_refused = 0, copied_bytes = 0;
    bool log = false, change_generation_on_wide = false;
    std::vector<Event> ordinary_events;
    static thread_local Memory* current;
    Memory(uint32_t leaves, uint32_t stride) {
        for (uint32_t page = 0; page < cpu.size() / 1024; ++page) {
            for (uint32_t i = 0; i < leaves; ++i)
                cpu[page * 1024 + i * stride / 4] = 0x200000 + i * 32;
            cpu[page * 1024 + stride / 4] = 0;
            cpu[page * 1024 + 2 * stride / 4] = 64;
            cpu[page * 1024 + 3 * stride / 4] = 0;
        }
        gpu = cpu;
    }
    static bool Overlap(uint64_t address, uint64_t size, uint64_t begin, uint64_t end) {
        return begin < end && address < end && begin < address + size;
    }
    bool MappedRange(uint64_t address, uint64_t size) const {
        return address >= Base && size && size <= sizeof(cpu) && address - Base <= sizeof(cpu) - size &&
            !Overlap(address, size, unmapped_begin, unmapped_end);
    }
    static bool Mapped(uint64_t address, uint64_t size) {
        ++current->maps;
        return current->MappedRange(address, size);
    }
    template<int Kind>
    static bool Read(void* data, uint64_t address, std::span<uint32_t> words) {
        auto& m = *static_cast<Memory*>(data);
        if constexpr (Kind == 0) ++m.normal;
        if constexpr (Kind == 1) ++m.clean;
        if constexpr (Kind == 2) ++m.wide;
        const auto bytes = words.size_bytes();
        bool ok = m.MappedRange(address, bytes);
        const auto epoch = m.generation;
        if constexpr (Kind != 0) {
            ok &= !Overlap(address, bytes, m.dirty_begin, m.dirty_end) &&
                  !Overlap(address, bytes, m.image_begin, m.image_end);
            if constexpr (Kind == 2) {
                // The legacy802 narrow and ordinary callbacks do not guard
                // pending publications. Preserve that limitation in this
                // comparator; only the new pure union reader refuses them.
                ok &= !Overlap(address, bytes, m.pending_begin, m.pending_end);
                if (m.change_generation_on_wide) ++m.generation;
                ok &= bytes <= 4096 && (address & 4095) + bytes <= 4096 && epoch == m.generation;
            }
        }
        if (!ok) {
            if constexpr (Kind == 2) ++m.wide_refused;
            return false; // no copy or resource-publication effects
        }
        if constexpr (Kind == 0) {
            if (Overlap(address, bytes, m.dirty_begin, m.dirty_end) ||
                Overlap(address, bytes, m.image_begin, m.image_end)) {
                m.cpu = m.gpu;
                m.dirty_begin = m.dirty_end = m.image_begin = m.image_end = m.pending_begin = m.pending_end = 0;
                ++m.publications;
            }
            if (m.log) m.ordinary_events.push_back({address, uint32_t(bytes)});
        }
        std::shared_lock lock(m.backing_mutex);
        ++m.locks;
        ++m.copies;
        m.copied_bytes += bytes;
        std::memcpy(words.data(), reinterpret_cast<const uint8_t*>(m.cpu.data()) + address - Base, bytes);
        return true;
    }
    SrtRuntime Runtime(bool batch = true) {
        current = this;
        SrtRuntime runtime {.user_data = user, .read_memory = Read<0>, .userdata = this,
            .read_specialization_memory = Read<0>, .mapped = Mapped,
            .read_branch_memory = Read<0>, .read_clean_memory = Read<1>, .read_scalar_run = Read<1>};
#if COHERENCE_CANDIDATE
        if (batch) runtime.read_clean_run = Read<2>;
#else
        (void)batch;
#endif
        return runtime;
    }
    void ClearCounters() { normal = clean = wide = maps = copies = locks = publications = wide_refused = copied_bytes = 0; ordinary_events.clear(); }
};
thread_local Memory* Memory::current = nullptr;

bool Same(const ResourceSnapshot& a, const ResourceSnapshot& b) {
    return a.buffers == b.buffers && a.images == b.images && a.samplers == b.samplers &&
        a.bindless_heaps == b.bindless_heaps && a.flattened_srt == b.flattened_srt &&
        a.user_data == b.user_data && a.specialization_reads == b.specialization_reads &&
        a.uniform_fill == b.uniform_fill;
}
void Report(const char* label, const Memory& m, const ResourceMemo::Stats& s, double ms = 0, uint64_t checksum = 0) {
    std::printf("{\"case\":\"%s\",\"candidate\":%d,\"ms\":%.6f,\"normal\":%llu,\"clean\":%llu,\"wide\":%llu,\"maps\":%llu,\"copies\":%llu,\"locks\":%llu,\"bytes\":%llu,\"publications\":%llu,\"wide_refused\":%llu,\"hits\":%llu,\"misses\":%llu,\"stale\":%llu,\"admission_skips\":%llu,\"checksum\":%llu}\n", label, COHERENCE_CANDIDATE, ms,
        (unsigned long long)m.normal, (unsigned long long)m.clean, (unsigned long long)m.wide,
        (unsigned long long)m.maps, (unsigned long long)m.copies, (unsigned long long)m.locks,
        (unsigned long long)m.copied_bytes, (unsigned long long)m.publications,
        (unsigned long long)m.wide_refused, (unsigned long long)s.hits, (unsigned long long)s.misses,
        (unsigned long long)s.stale, (unsigned long long)s.admission_skips, (unsigned long long)checksum);
}
void Functional() {
    constexpr uint32_t Count = 64, Stride = 16;
    for (int scenario = 0; scenario < 15; ++scenario) {
        Fixture optimized(Count, Stride), reference(Count, Stride);
        Memory memory(Count, Stride), expected_memory(Count, Stride);
        ResourceMemo memo;
        ResourceSnapshot result, expected;
        ResourceSpecialization spec, expected_spec;
        Check(memo.Materialize(optimized.plan, memory.Runtime(), result, spec), "cold materialization failed");
        const auto alter = [&](Memory& m) {
            const auto last_byte = (Count - 1) * Stride + 3;
            if (scenario >= 1 && scenario <= 3) {
                const auto index = scenario == 1 ? 0 : scenario == 2 ? (Count / 2) * Stride : last_byte;
                reinterpret_cast<uint8_t*>(m.cpu.data())[index] ^= 0x40;
            }
            if (scenario >= 4 && scenario <= 6) {
                const auto address = Base + (Count - 1) * Stride;
                if (scenario == 4) { m.dirty_begin = address; m.dirty_end = address + 4; }
                if (scenario == 5) { m.image_begin = address; m.image_end = address + 4; }
                if (scenario == 6) { m.pending_begin = address; m.pending_end = address + 4; }
                m.gpu[(address - Base) / 4] ^= 0x40000000;
                ++m.generation;
            }
            if (scenario == 7) m.unmapped_begin = Base + 8, m.unmapped_end = Base + 12; // only a gap
            if (scenario == 8) m.dirty_begin = Base + 8, m.dirty_end = Base + 12;
            if (scenario == 9) m.image_begin = Base + 8, m.image_end = Base + 12;
            if (scenario == 10) m.pending_begin = Base + 8, m.pending_end = Base + 12;
            if (scenario == 11) m.user[0] += 4096; // pointer/key changes
            if (scenario == 12) m.cpu.fill(0); // valid zero values
            if (scenario == 13) m.change_generation_on_wide = true;
            if (scenario == 14) m.unmapped_begin = Base + (Count - 1) * Stride, m.unmapped_end = m.unmapped_begin + 4;
        };
        alter(memory); alter(expected_memory);
        memory.ClearCounters(); (void)ResourceMemo::TakeStats();
        Check(memo.Materialize(optimized.plan, memory.Runtime(), result, spec), "memo materialization failed");
        const auto stats = ResourceMemo::TakeStats();
        Check(MaterializeResources(reference.plan, expected_memory.Runtime(false), expected, expected_spec), "reference materialization failed");
        Check(Same(result, expected) && spec == expected_spec, "snapshot/specialization differs from full materialization");
        Check(memory.publications == expected_memory.publications, "batched proof changed resource-publication effects");
        char label[32]; std::snprintf(label, sizeof(label), "functional_%d", scenario); Report(label, memory, stats);
        if (scenario == 0) {
            Check(stats.hits == 1 && stats.stale == 0, "stable draw did not hit");
#if COHERENCE_CANDIDATE
            Check(memory.wide == 1 && memory.clean == 0 && memory.maps == 1 && memory.locks == 1,
                  "stable spaced table did not eliminate fragment callbacks/locks");
#endif
        }
        if (scenario >= 1 && scenario <= 5) Check(stats.stale == 1, "changed/owned final bytes accepted as cached");
        if (scenario == 6) {
            Check(stats.hits == 1 && memory.publications == 0,
                  "test no longer models the pre-existing802 pending-publication limitation");
#if COHERENCE_CANDIDATE
            Check(memory.wide_refused == 1, "wide reader copied bytes pending publication");
#endif
        }
    }
    {
        Fixture optimized(Count, Stride, true), direct(Count, Stride, true);
        Memory m(Count, Stride), reference(Count, Stride);
        m.cpu[0] = reference.cpu[0] = uint32_t(Base + 4096);
        ResourceMemo memo;
        ResourceSnapshot s, r; ResourceSpecialization a, b;
        Check(memo.Materialize(optimized.plan, m.Runtime(), s, a), "nested pointer warmup failed");
        m.cpu[0] = reference.cpu[0] = uint32_t(Base + 8192);
        m.cpu[2048 + (Count - 1) * Stride / 4] = reference.cpu[2048 + (Count - 1) * Stride / 4] = 0x76543210;
        m.ClearCounters(); (void)ResourceMemo::TakeStats();
        m.log = reference.log = true;
        Check(memo.Materialize(optimized.plan, m.Runtime(), s, a) &&
              MaterializeResources(direct.plan, reference.Runtime(false), r, b), "changed nested pointer failed");
        Check(Same(s, r) && a == b && m.ordinary_events == reference.ordinary_events,
              "nested pointer changed callback order or used old table bytes");
        Check(m.wide == 0 && m.clean == 1, "stale pointer prefetched the old target page");
        Report("nested_pointer_changes", m, ResourceMemo::TakeStats());
    }
    // All original cold/admission/cooldown decisions remain full-key and eight-slot.
    Fixture f(Count, Stride), direct(Count, Stride);
    Memory m(Count, Stride), reference(Count, Stride);
    ResourceMemo memo;
    ResourceSnapshot s, r; ResourceSpecialization a, b;
    for (uint32_t draw = 0; draw < 400; ++draw) {
        m.user[0] = reference.user[0] = uint32_t(Base + ((draw < 8 ? draw : draw % 11) * 4096));
        Check(memo.Materialize(f.plan, m.Runtime(), s, a) && MaterializeResources(direct.plan, reference.Runtime(false), r, b), "admission walk failed");
        Check(Same(s, r) && a == b && memo.Size() <= 8, "admission changed key/capacity or materialization");
    }
    Report("admission_and_cooldown", m, ResourceMemo::TakeStats());
}
#if COHERENCE_CANDIDATE
void PlanGuards() {
    SrtReadLog log;
    log.merge_adjacent = false;
    using Kind = SrtReadLog::Kind;
    std::array<uint32_t, 64> data {};
    for (uint32_t i = 0; i < data.size(); ++i) data[i] = i;
    const auto append = [&](uint64_t address, Kind kind) {
        const uint32_t offset = static_cast<uint32_t>(log.values.size());
        log.entries.push_back({address, 4, 0, Kind::Mapped, true});
        log.entries.push_back({address, 4, offset, kind, true});
        const auto* value = reinterpret_cast<const uint8_t*>(&data[(address - Base) / 4]);
        log.values.insert(log.values.end(), value, value + 4);
    };
    // Address reversal/repetition and read-kind changes are explicit boundaries.
    append(Base + 16, Kind::Ordinary); append(Base + 8, Kind::Ordinary);
    append(Base + 8, Kind::Ordinary); append(Base + 12, Kind::Spec);
    append(Base + 16, Kind::Branch);
    CleanSrtReplayPlan plan;
    plan.Compile(log);
    Check(plan.compiled && !plan.valid && plan.runs.size() == 5, "order/kind boundary crossed or useless wide plan enabled");
    std::vector<Event> events;
    auto read = [&](uint64_t address, std::span<uint32_t> words) {
        events.push_back({address, uint32_t(words.size_bytes())});
        std::memcpy(words.data(), reinterpret_cast<uint8_t*>(data.data()) + address - Base, words.size_bytes());
        return true;
    };
    auto mapped = [](uint64_t, uint64_t) { return true; };
    Check(MatchCompiledCleanSrtLog(log, plan, read, mapped, read), "ordered plan failed");
    for (size_t i = 0; i < events.size(); ++i)
        Check(events[i].address == log.entries[2 * i].address && events[i].bytes == 4, "observable read order changed");
    auto changed_values = log;
    changed_values.values.back() ^= 0x40;
    Check(plan.SameShape(log, changed_values), "fresh bytes invalidated equal structural plan");
    changed_values.entries.back().address += 4;
    Check(!plan.SameShape(log, changed_values), "changed read address retained structural plan");
    changed_values = log; changed_values.entries.back().value_offset -= 4;
    Check(!plan.SameShape(log, changed_values), "changed value offset retained structural plan");
    for (unsigned broken = 0; broken < 5; ++broken) {
        auto bad = log;
        if (broken == 0) bad.entries[1].ok = false;
        if (broken == 1) bad.entries[1].kind = Kind::Host;
        if (broken == 2) bad.entries[1].value_offset = UINT32_MAX;
        if (broken == 3) bad.entries[0].bytes = 8;
        if (broken == 4) bad.entries.pop_back();
        plan.Compile(bad);
        Check(!plan.valid, "malformed/non-paired log compiled");
    }
}
void SparseGapControls() {
    using Kind = SrtReadLog::Kind;
    std::array<uint32_t, 1024> backing {};
    for (uint32_t i = 0; i < backing.size(); ++i) backing[i] = 0x1000 + i;
    const auto run = [&](std::initializer_list<uint32_t> offsets, size_t expected_runs,
                         uint64_t expected_bytes, uint64_t expected_wide) {
        SrtReadLog log;
        log.merge_adjacent = false;
        for (const auto offset : offsets) {
            const auto value_offset = static_cast<uint32_t>(log.values.size());
            log.entries.push_back({Base + offset, 4, 0, Kind::Mapped, true});
            log.entries.push_back({Base + offset, 4, value_offset, Kind::Ordinary, true});
            const auto* bytes = reinterpret_cast<const uint8_t*>(&backing[offset / 4]);
            log.values.insert(log.values.end(), bytes, bytes + 4);
        }
        CleanSrtReplayPlan plan;
        plan.Compile(log);
        Check(plan.compiled && plan.valid == (expected_wide != 0) && plan.runs.size() == expected_runs,
              "sparse gap incorrectly grouped or useless wide plan enabled");
        uint64_t copied = 0, narrow_calls = 0, wide_calls = 0;
        const auto mapped = [](uint64_t address, uint64_t bytes) {
            return address >= Base && bytes && address - Base + bytes <= 4096;
        };
        const auto copy = [&](uint64_t address, std::span<uint32_t> words) {
            copied += words.size_bytes();
            std::memcpy(words.data(), reinterpret_cast<const uint8_t*>(backing.data()) + address - Base,
                        words.size_bytes());
            return true;
        };
        const auto narrow = [&](uint64_t address, std::span<uint32_t> words) {
            ++narrow_calls; return copy(address, words);
        };
        const auto wide = [&](uint64_t address, std::span<uint32_t> words) {
            ++wide_calls; return copy(address, words);
        };
        Check(MatchCompiledCleanSrtLog(log, plan, narrow, mapped, wide), "sparse control validation failed");
        Check(copied == expected_bytes && wide_calls == expected_wide &&
                  narrow_calls + wide_calls == expected_runs,
              "sparse control amplified copies or changed callback count");
        // The last byte must still invalidate the cached result after splitting.
        reinterpret_cast<uint8_t*>(backing.data())[*(offsets.end() - 1) + 3] ^= 1;
        Check(!MatchCompiledCleanSrtLog(log, plan, narrow, mapped, wide), "sparse final stale byte accepted");
        reinterpret_cast<uint8_t*>(backing.data())[*(offsets.end() - 1) + 3] ^= 1;
    };
    SrtReadLog empty;
    empty.merge_adjacent = false;
    CleanSrtReplayPlan empty_plan;
    empty_plan.Compile(empty);
    Check(empty_plan.compiled && !empty_plan.valid && empty_plan.runs.empty(), "empty log enabled wide matcher");
    run({0}, 1, 4, 0);                       // one DWORD keeps the original matcher
    run({0, 4092}, 2, 8, 0);                 // two reads never copy a 4KiB union
    run({0, 1024, 2048, 4092}, 4, 16, 0);    // four isolated reads copy exactly16B
    run({0, 64, 128, 192}, 1, 196, 1);       // measured stride64 path remains eligible
    run({0, 68}, 1, 72, 1);                 // exact64-byte empty-gap limit
    run({0, 72}, 2, 8, 0);                  //68-byte empty gap must split
    run({0, 64, 2048, 4092}, 3, 76, 1);      // only the nearby pair can merge
}
#endif
void Benchmark(uint32_t mode, uint32_t iterations) {
    constexpr uint32_t Count = 64;
    const uint32_t stride = mode == 0 ? 4 : mode == 3 ? 64 : 16;
    Fixture f(Count, stride);
    Memory m(Count, stride);
    ResourceMemo memo;
    ResourceSnapshot s; ResourceSpecialization p;
    for (uint32_t i = 0; i < 8; ++i) {
        m.user[0] = uint32_t(Base + i * 4096);
        Check(memo.Materialize(f.plan, m.Runtime(), s, p), "benchmark warmup failed");
    }
    m.ClearCounters(); (void)ResourceMemo::TakeStats();
    uint64_t checksum = 0;
    const auto start = std::chrono::steady_clock::now();
    for (uint32_t i = 0; i < iterations; ++i) {
        const auto page = mode == 4 ? i % 17 : i % 8;
        m.user[0] = uint32_t(Base + page * 4096);
        if (mode == 2 || mode == 6 || mode == 7 || (mode >= 8 && i % 16 == 0)) {
            const auto leaf = mode == 6 || mode == 8 ? 0 : mode == 7 || mode == 9 ? Count / 2 : Count - 1;
            reinterpret_cast<uint8_t*>(m.cpu.data())[page * 4096 + leaf * stride + 3] ^= 1;
        }
        if (mode == 5) { m.image_begin = Base + page * 4096 + 8; m.image_end = m.image_begin + 4; }
        Check(memo.Materialize(f.plan, m.Runtime(), s, p), "benchmark materialization failed");
        checksum += s.flattened_srt.back() + s.buffers.front().dwords[0];
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    char label[32]; std::snprintf(label, sizeof(label), "benchmark_%u", mode);
    Report(label, m, ResourceMemo::TakeStats(), ms, checksum);
}
}
namespace Common {
int DbgExitHandler(const char*, int, std::string_view message) { std::fprintf(stderr, "%.*s\n", int(message.size()), message.data()); std::abort(); }
int DbgExitHandler(const char*, int, fmt::text_style, std::string_view message) { std::fprintf(stderr, "%.*s\n", int(message.size()), message.data()); std::abort(); }
int DbgExitIfHandler(const char*, const char*, int) { return 1; }
void DbgExit(int) { std::abort(); }
}
int main(int argc, char** argv) {
    ResourceMemo::SetEnabled(true); ResourceMemo::SetSlots(8);
    if (argc > 1 && std::string_view(argv[1]) == "--benchmark") {
        const uint32_t repetitions = argc > 2 ? std::strtoul(argv[2], nullptr, 10) : 200000;
        for (uint32_t mode = 0; mode < 11; ++mode) Benchmark(mode, repetitions);
        return 0;
    }
    Functional();
#if COHERENCE_CANDIDATE
    PlanGuards();
    SparseGapControls();
#endif
    std::puts("SrtCleanBatchTests: all functional cases passed");
}
#include "graphics/shader/recompiler/ir/Block.cpp"
#include "graphics/shader/recompiler/ir/Program.cpp"
#include "graphics/shader/recompiler/ir/Type.cpp"
#include "graphics/shader/recompiler/ir/Value.cpp"
#include "graphics/shader/recompiler/ir/opcodes/ValueOpcodes.cpp"
