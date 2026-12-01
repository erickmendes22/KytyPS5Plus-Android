#include "graphics/host_gpu/renderer/ufcPerf.h"
#include "common/logging/log.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include "graphics/host_gpu/renderer/submitStats.h"
#include <fmt/format.h>

namespace Libs::Graphics::UfcPerf {
namespace {
constexpr size_t N = static_cast<size_t>(Site::Count);
std::array<std::atomic<uint64_t>, N> g_count{};
std::array<std::atomic<uint64_t>, N> g_ns{};
std::atomic<uint64_t> g_reused{0}, g_written{0}, g_submits{0}, g_work{0};
std::atomic<uint64_t> g_batches{0}, g_batch_buffers{0};
std::atomic<uint64_t> g_fan_on{0}, g_fan_off{0};
std::atomic<uint64_t> g_pipeline_on{0}, g_pipeline_off{0};
std::atomic<uint64_t> g_pending_deferred{0}, g_idle_submits{0};
std::array<std::atomic<uint64_t>, static_cast<size_t>(SpecResult::Count)> g_spec{};
std::atomic<uint64_t> g_bind_issued{0}, g_bind_skipped{0};
// Only sampled PM4 handler time, not guest waits or GPU execution time.
std::array<std::atomic<uint64_t>, 256> g_pm4_opcode_ns {};
std::array<std::atomic<uint64_t>, 256> g_pm4_opcode_samples {};
std::atomic<int64_t> g_last{0};
int64_t NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

static bool EnvEnabled(const char* name) {
    const char* v = std::getenv(name);
    return v != nullptr && std::strcmp(v, "1") == 0;
}
bool Enabled() {
    static const bool on = EnvEnabled("KYTY_UFC6_PERF") || EnvEnabled("KYTY_DS_PERF");
    return on;
}
bool DsCostsEnabled() {
    static const bool enabled = EnvEnabled("KYTY_DS_PERF") &&
        !(std::getenv("KYTY_DS_COSTS") && std::strcmp(std::getenv("KYTY_DS_COSTS"), "0") == 0);
    return enabled;
}

namespace {
constexpr size_t StageCount = static_cast<size_t>(Stage::Count);
struct SampleState {
    Stage stage = Stage::Other;
    int64_t entered = 0;
    uint64_t cpu_start = 0;
    std::array<uint64_t, StageCount> elapsed {};
};
thread_local SampleState sample;
std::array<std::atomic<uint64_t>, StageCount> stage_totals {};
std::array<std::atomic<uint64_t>, static_cast<size_t>(FastPath::Count)> fast_path_totals {};
std::atomic<uint64_t> sampled_packets{}, sampled_cpu{}, gpu_samples{}, gpu_ns{}, flips{};
}

Stage SwitchStage(Stage next) {
    const auto now = NowNs();
    const Stage previous = sample.stage;
    sample.elapsed[static_cast<size_t>(previous)] += now - sample.entered;
    sample.entered = now;
    sample.stage = next;
    return previous;
}
PacketSample::PacketSample() : owner(DsCostsEnabled() && !sampling_stages) {
    if (!owner) return;
    sample.elapsed.fill(0);
    sampled_fast_paths.fill(0);
    sample.stage = Stage::Other;
    sample.cpu_start = ThreadCpuNs();
    sample.entered = NowNs();
    sampling_stages = true;
}
PacketSample::~PacketSample() {
    if (!owner) return;
    SwitchStage(Stage::Other);
    sampling_stages = false;
    const auto cpu = ThreadCpuNs();
    if (sample.cpu_start && cpu >= sample.cpu_start)
        sampled_cpu.fetch_add(cpu - sample.cpu_start, std::memory_order_relaxed);
    for (size_t i = 0; i < StageCount; ++i)
        if (sample.elapsed[i]) stage_totals[i].fetch_add(sample.elapsed[i], std::memory_order_relaxed);
    for (size_t i = 0; i < sampled_fast_paths.size(); ++i)
        if (sampled_fast_paths[i]) fast_path_totals[i].fetch_add(sampled_fast_paths[i], std::memory_order_relaxed);
    sampled_packets.fetch_add(1, std::memory_order_relaxed);
}
void NoteGpuSample(uint64_t ns) {
    gpu_ns.fetch_add(ns, std::memory_order_relaxed);
    gpu_samples.fetch_add(1, std::memory_order_relaxed);
}
void NoteFlipCompletion() {
    if (DsCostsEnabled()) flips.fetch_add(1, std::memory_order_relaxed);
}
static void ReportDsCosts(int64_t now) {
    // ReportMaybe may be called by different threads. Elect one reporter per window.
    static std::atomic<int64_t> last{0};
    auto prior = last.load(std::memory_order_relaxed);
    if (!prior) { last.compare_exchange_strong(prior, now); return; }
    if (now - prior < 5000000000ll || !last.compare_exchange_strong(prior, now)) return;
    constexpr std::array names{"other", "pipeline", "materialize", "srt_walk", "variant",
        "coherent_read", "buffers", "images", "descriptors", "indirect_fixup", "flush", "wait"};
    static_assert(names.size() == StageCount);
    std::string stages;
    for (size_t i = 0; i < StageCount; ++i)
        stages += fmt::format(" {}={:.3f}", names[i], stage_totals[i].exchange(0) * 1e-6);
    constexpr std::array fast_names{"srt_generic_calls", "srt_program_calls",
        "image_page_hits", "image_range_hits", "image_searches", "srt_gpu_candidates",
        "srt_gpu_leaves", "srt_cpu_fallback_reads", "srt_clean_runs", "srt_resident_probes"};
    static_assert(fast_names.size() == static_cast<size_t>(FastPath::Count));
    std::string fast_paths;
    for (size_t i = 0; i < fast_names.size(); ++i)
        fast_paths += fmt::format(" {}={}", fast_names[i], fast_path_totals[i].exchange(0, std::memory_order_relaxed));
    const auto gpu_count = gpu_samples.exchange(0);
    const double gpu_ms = gpu_ns.exchange(0) * 1e-6;
    Log::WriteToConsoleAndLog(fmt::format(
        "[DS_COST] dt_s={:.3f} flip_completions={} sampled_packets={} p=1/128 packet_cpu_sample_ms={:.3f} "
        "gpu_cb_samples={} gpu_cb_elapsed_sum_ms={:.3f} exclusive_packet_wall_sample_ms{} fast_path_calls_sampled{}\n",
        (now-prior)*1e-9, flips.exchange(0), sampled_packets.exchange(0), sampled_cpu.exchange(0)*1e-6,
        gpu_count, gpu_ms, stages, fast_paths));
}
void Add(Site site, uint64_t ns) {
    if (!Enabled()) return;
    const auto i = static_cast<size_t>(site);
    g_count[i].fetch_add(1, std::memory_order_relaxed);
    g_ns[i].fetch_add(ns, std::memory_order_relaxed);
}
void NoteDescriptor(bool reused) {
    if (!Enabled()) return;
    (reused ? g_reused : g_written).fetch_add(1, std::memory_order_relaxed);
}
void NoteSubmit(uint32_t work) {
    if (!Enabled()) return;
    g_submits.fetch_add(1, std::memory_order_relaxed);
    g_work.fetch_add(work, std::memory_order_relaxed);
}
void NoteBatch(uint32_t buffers) {
    if (!Enabled() || buffers < 2) return;
    g_batches.fetch_add(1, std::memory_order_relaxed);
    g_batch_buffers.fetch_add(buffers, std::memory_order_relaxed);
}
void NoteFan(bool on) {
    if (!Enabled()) return;
    (on ? g_fan_on : g_fan_off).fetch_add(1, std::memory_order_relaxed);
}
bool SampleDrawPath() {
    if (!Enabled()) return false;
    static thread_local uint32_t rng = 0xa5b357e1u;
    rng ^= rng << 13u;
    rng ^= rng >> 17u;
    rng ^= rng << 5u;
    return (rng & 127u) == 0u;
}
bool SamplePm4Handler() {
    if (!Enabled()) return false;
    // Repeated PM4 packet sequences bias fixed-every-N sampling.
    // This uniform xorshift makes the same 1/128 decision per packet
    // with no atomics, clocks or allocations on the fast path.
    static thread_local uint32_t random = 0x82973bd1u;
    random ^= random << 13u;
    random ^= random >> 17u;
    random ^= random << 5u;
    return (random & 127u) == 0u;
}
void NotePm4Handler(uint32_t opcode, uint64_t duration_ns) {
    if (!Enabled()) return;
    const auto slot = opcode & 0xffu;
    g_pm4_opcode_ns[slot].fetch_add(duration_ns, std::memory_order_relaxed);
    g_pm4_opcode_samples[slot].fetch_add(1, std::memory_order_relaxed);
}
uint64_t ThreadCpuNs() {
#if defined(__ANDROID__)
    if (Enabled()) {
        timespec t{};
        if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) == 0)
            return uint64_t(t.tv_sec) * 1000000000ull + uint64_t(t.tv_nsec);
    }
#endif
    return 0;
}
void NoteIdleSubmit() {
    if (Enabled()) g_idle_submits.fetch_add(1, std::memory_order_relaxed);
}
void NotePendingDeferred() {
    if (Enabled()) g_pending_deferred.fetch_add(1u, std::memory_order_relaxed);
}
void NotePipeline(bool on) {
    if (!Enabled()) return;
    (on ? g_pipeline_on : g_pipeline_off).fetch_add(1, std::memory_order_relaxed);
}
void NoteSpeculative(SpecResult result) {
    if (DsCostsEnabled()) g_spec[static_cast<size_t>(result)].fetch_add(1, std::memory_order_relaxed);
}
void NoteStateBind(bool skipped) {
    if (DsCostsEnabled()) (skipped ? g_bind_skipped : g_bind_issued).fetch_add(1, std::memory_order_relaxed);
}
void ReportMaybe() {
    if (!Enabled()) return;
    const auto now = NowNs();
    auto old = g_last.load(std::memory_order_relaxed);
    if (old == 0) {
        (void)g_last.compare_exchange_strong(old, now, std::memory_order_relaxed);
        return;
    }
    if (now - old < 1'000'000'000ll ||
        !g_last.compare_exchange_strong(old, now, std::memory_order_relaxed)) return;
    if (DsCostsEnabled()) ReportDsCosts(now);
    const double seconds = static_cast<double>(now - old) * 1e-9;
    std::array<uint64_t, N> counts{}, total{};
    for (size_t i = 0; i < N; i++) {
        counts[i] = g_count[i].exchange(0, std::memory_order_relaxed);
        total[i] = g_ns[i].exchange(0, std::memory_order_relaxed);
    }
    const auto ms = [&](Site s) { return total[static_cast<size_t>(s)] * 1e-6 / seconds; };
    const auto calls = [&](Site s) { return counts[static_cast<size_t>(s)] / seconds; };
    const auto reuse = g_reused.exchange(0, std::memory_order_relaxed);
    const auto write = g_written.exchange(0, std::memory_order_relaxed);
    const auto submits = g_submits.exchange(0, std::memory_order_relaxed);
    const auto work = g_work.exchange(0, std::memory_order_relaxed);
    const auto batches = g_batches.exchange(0, std::memory_order_relaxed);
    const auto batch_buffers = g_batch_buffers.exchange(0, std::memory_order_relaxed);
    const auto fanon = g_fan_on.exchange(0, std::memory_order_relaxed);
    const auto fanoff = g_fan_off.exchange(0, std::memory_order_relaxed);
    const auto pipeon = g_pipeline_on.exchange(0, std::memory_order_relaxed);
    const auto pipeoff = g_pipeline_off.exchange(0, std::memory_order_relaxed);
    const auto deferred = g_pending_deferred.exchange(0, std::memory_order_relaxed);
    const auto idle = g_idle_submits.exchange(0, std::memory_order_relaxed);
    if (DsCostsEnabled()) {
        const auto take = [](SpecResult r) { return g_spec[static_cast<size_t>(r)].exchange(0, std::memory_order_relaxed); };
        Log::WriteToConsoleAndLog(fmt::format("[DS_PARALLEL] submitted={} used={} late={} rejected={} binds_issued={} binds_skipped={}\n",
            take(SpecResult::Submitted), take(SpecResult::Used), take(SpecResult::Late), take(SpecResult::Rejected),
            g_bind_issued.exchange(0, std::memory_order_relaxed), g_bind_skipped.exchange(0, std::memory_order_relaxed)));
    }
    // Top opcode handler samples are a direct CPU-work attribution, unlike
    // queue-submit time which is on another thread. Show the sample count
    // to distinguish a genuine hot opcode from one rare, expensive call.
    struct OpcodeCost {uint32_t opcode; uint64_t ns; uint64_t samples;};
    std::array<OpcodeCost, 4> top {};
    for (uint32_t opcode = 0; opcode < 256u; ++opcode) {
        const uint64_t ns = g_pm4_opcode_ns[opcode].exchange(0, std::memory_order_relaxed);
        const uint64_t count = g_pm4_opcode_samples[opcode].exchange(0, std::memory_order_relaxed);
        if (count == 0) continue;
        for (size_t i = 0; i < top.size(); ++i) {
            if (ns > top[i].ns) {
                for (size_t j = top.size() - 1; j > i; --j) top[j] = top[j - 1];
                top[i] = {opcode, ns, count};
                break;
            }
        }
    }
    std::string sampled_opcodes;
    for (const auto& op : top) {
        if (op.samples == 0) break;
        sampled_opcodes += fmt::format(" 0x{:02x}:{:.2f}us/{}",
            op.opcode, static_cast<double>(op.ns) / op.samples / 1000.0, op.samples);
    }
    const auto draw_us = [&](Site s) {
        const auto index = static_cast<size_t>(s);
        return counts[index] ? static_cast<double>(total[index]) / counts[index] / 1000.0 : 0.0;
    };
    Log::WriteToConsoleAndLog(fmt::format(
        "[{}] dt={:.2f}s pm4_cpu={:.1f}ms/s blocked={:.1f}ms/s "
        "submit_driver={:.1f}ms/s({:.1f}/s) submit_drain={:.1f}ms/s "
        "timeline_wait={:.1f}ms/s finish={:.1f}ms/s descriptor_prepare={:.1f}ms/s "
        "descriptor_update={:.1f}ms/s gc={:.1f}ms/s sets_reused={} sets_written={} "
        "submits={} work={} batches={} batch_buffers={} fan_on={} fan_off={} "
        "pipe_on={} pipe_off={} pending_deferred={} draw_restart={:.2f}us/{} "
        "draw_prepare={:.2f}us/{} draw_emit={:.2f}us/{} "
        "pm4_top_samples={} gpu_busy=not_measured pm4_thread_cpu={:.1f}ms/s idle_submits={} idle_min={} "
        "draw_shader_lookup={:.2f}us/{} draw_target_lookup={:.2f}us/{}\n",
        EnvEnabled("KYTY_DS_PERF") ? "DS_PERF" : "UFC6_PERF",
        seconds, ms(Site::Pm4), ms(Site::GpuQueueBlocked),
        ms(Site::VkQueueSubmit), calls(Site::VkQueueSubmit), ms(Site::SubmitDrain),
        ms(Site::TimelineWait), ms(Site::Finish), ms(Site::DescriptorPrepare),
        ms(Site::DescriptorUpdate), ms(Site::GarbageCollect),
        reuse, write, submits, work, batches, batch_buffers, fanon, fanoff, pipeon, pipeoff, deferred,
        draw_us(Site::DrawPrimitive), counts[static_cast<size_t>(Site::DrawPrimitive)],
        draw_us(Site::DrawPrepare), counts[static_cast<size_t>(Site::DrawPrepare)],
        draw_us(Site::DrawExecute), counts[static_cast<size_t>(Site::DrawExecute)], sampled_opcodes,
        ms(Site::Pm4ThreadCpu), idle, SubmitStats::IdleMinWork(),
        draw_us(Site::DrawShaderLookup), counts[static_cast<size_t>(Site::DrawShaderLookup)],
        draw_us(Site::DrawTargetLookup), counts[static_cast<size_t>(Site::DrawTargetLookup)]));
}
} // namespace Libs::Graphics::UfcPerf
