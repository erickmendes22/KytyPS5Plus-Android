#include "graphics/host_gpu/renderer/ufcPerf.h"
#include "graphics/host_gpu/renderer/demonsSrtHotPolicy.h"
#include "common/logging/log.h"
#include "common/perfWaits.h"

#include <algorithm>
#include <array>
#include <mutex>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include "graphics/host_gpu/renderer/submitStats.h"
#include "common/ufcPureSrtStats.h"
#include <fmt/format.h>

namespace Libs::Graphics::UfcPerf {
namespace {
constexpr size_t N = static_cast<size_t>(Site::Count);
std::array<std::atomic<uint64_t>, N> g_count{};
std::array<std::atomic<uint64_t>, N> g_ns{};
struct AtomicWaitValue { std::atomic<uint64_t> count {}, ns {}; };
// Splitting the current-tick subset into a separate bucket avoids an extra
// atomic pair on that path. Report totals are derived from these same buckets.
constexpr size_t WaitFamilyCount = static_cast<size_t>(WaitFamily::Count);
constexpr size_t WaitCauseCount = static_cast<size_t>(WaitCause::Count);
std::array<std::array<std::array<AtomicWaitValue, 2>, WaitCauseCount>, WaitFamilyCount> g_waits {};
constexpr std::array WaitSites {Site::TimelineWait, Site::Finish, Site::PriorityWait};
static_assert(WaitSites.size() == WaitFamilyCount);
constexpr WaitFamily FamilyFor(Site site) {
    switch (site) {
        case Site::TimelineWait: return WaitFamily::Timeline;
        case Site::Finish: return WaitFamily::Finish;
        case Site::PriorityWait: return WaitFamily::Priority;
        default: return WaitFamily::Count;
    }
}
std::atomic<uint64_t> g_reused{0}, g_written{0}, g_submits{0}, g_work{0};
std::atomic<uint64_t> g_batches{0}, g_batch_buffers{0};
std::atomic<uint64_t> g_fan_on{0}, g_fan_off{0};
std::atomic<uint64_t> g_pipeline_on{0}, g_pipeline_off{0};
std::atomic<uint64_t> g_pending_deferred{0}, g_idle_submits{0};
std::atomic<uint64_t> g_inline_wait_submits{0}, g_queued_wait_submits{0};
std::atomic<uint64_t> g_tracker_waits{0};
std::array<std::atomic<uint64_t>, static_cast<size_t>(SpecResult::Count)> g_spec{};
std::atomic<uint64_t> g_bind_issued{0}, g_bind_skipped{0};
// Sampled elapsed PM4 handlers can include waits. CPU samples are separate.
std::array<std::atomic<uint64_t>, 256> g_pm4_opcode_ns {};
std::array<std::atomic<uint64_t>, 256> g_pm4_opcode_samples {};
std::array<AtomicWaitValue, 256> g_cpu_by_opcode {};
AtomicWaitValue g_ds76_cpu{};
std::atomic<uint64_t> g_ds76_wall{};
thread_local int g_download_reader = -1;
std::array<AtomicWaitValue, 259> g_downloads_by_opcode {};
std::array<AtomicWaitValue,259> g_read_faults_by_reader {},g_write_faults_by_reader {};
std::array<AtomicWaitValue, static_cast<size_t>(DownloadOrigin::Count)> g_indirect_download_origins {};
AtomicWaitValue g_indirect_download_current_submit {};
std::atomic<uint64_t> g_readback_lead_submits {};
std::array<std::array<AtomicWaitValue, static_cast<size_t>(SrtWaitSite::Count)>, SrtDownloadOpcodes.size()> g_srt_wait_sites {};
std::mutex g_srt_slow_mutex;
std::array<SrtSlowRead, 128> g_srt_slow_reads {};
WaitValue g_srt_slow_overflow {};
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
bool AstroEnabled() {
    static const bool on=EnvEnabled("KYTY_ASTRO_PERF");
    return on;
}
bool UfcStageCostsEnabled() {
    static const bool on=[] {
        const char* value=std::getenv("KYTY_UFC6_STAGE_COSTS");
        return EnvEnabled("KYTY_UFC6_PERF") && (!value || (value[0]=='1' && value[1]=='\0'));
    }();
    return on;
}
bool Enabled() {
    static const bool on = EnvEnabled("KYTY_UFC6_PERF") || EnvEnabled("KYTY_DS_PERF") || AstroEnabled();
    return on;
}
bool DsCostsEnabled() {
    static const bool enabled = EnvEnabled("KYTY_DS_PERF") &&
        !(std::getenv("KYTY_DS_COSTS") && std::strcmp(std::getenv("KYTY_DS_COSTS"), "0") == 0);
    return enabled;
}
static bool StageCostsEnabled() {
    return DsCostsEnabled() || AstroEnabled() || UfcStageCostsEnabled();
}
static bool DetailedAttributionEnabled() {
    static const bool enabled = (EnvEnabled("KYTY_DS_PERF") && EnvEnabled("KYTY_DS_PM4_ATTRIBUTION")) ||
        (EnvEnabled("KYTY_UFC6_PERF") && UfcStageCostsEnabled() &&
         (!std::getenv("KYTY_UFC6_CPU_ATTRIBUTION") || EnvEnabled("KYTY_UFC6_CPU_ATTRIBUTION")));
    return enabled;
}

static bool DownloadAttributionEnabled() {
    // Keep continuous download attribution available in the reference A/B,
    // independently of the experimental scalar-readback optimization.
    static const bool enabled = DetailedAttributionEnabled() || EnvEnabled("KYTY_DS_PERF") || AstroEnabled() || EnvEnabled("KYTY_UFC6_PERF");
    return enabled;
}

namespace {
constexpr size_t StageCount = static_cast<size_t>(Stage::Count);
struct SampleState {
    Stage stage = Stage::Other;
    int64_t entered = 0;
    uint64_t cpu_start = 0;
    std::array<uint64_t, StageCount> elapsed {};
    uint64_t cpu_entered = 0;
    std::array<uint64_t, StageCount> cpu_elapsed {};
};
thread_local SampleState sample;
std::array<std::atomic<uint64_t>, StageCount> stage_totals {};
std::array<std::atomic<uint64_t>, StageCount> stage_cpu_totals {};
std::atomic<uint64_t> stage_cpu_samples {};
std::array<std::atomic<uint64_t>, static_cast<size_t>(FastPath::Count)> fast_path_totals {};
std::atomic<uint64_t> sampled_packets{}, sampled_cpu{}, gpu_samples{}, gpu_ns{}, flips{};
}

Stage SwitchStage(Stage next) {
    const auto now = NowNs();
    const Stage previous = sample.stage;
    sample.elapsed[static_cast<size_t>(previous)] += now - sample.entered;
    sample.entered = now;
    if (sample.cpu_entered != 0) {
        const auto cpu = ThreadCpuNs();
        if (cpu >= sample.cpu_entered)
            sample.cpu_elapsed[static_cast<size_t>(previous)] += cpu - sample.cpu_entered;
        sample.cpu_entered = cpu;
    }
    sample.stage = next;
    return previous;
}
PacketSample::PacketSample(uint8_t op) : owner(StageCostsEnabled() && !sampling_stages), opcode(op) {
    if (!owner) return;
    sample.elapsed.fill(0);
    sampled_fast_paths.fill(0);
    sample.stage = Stage::Other;
    sample.cpu_start = ThreadCpuNs();
    sample.cpu_entered = 0;
    // Extra CPU clocks only on 1/16 of the existing 1/128 packet samples.
    if (DetailedAttributionEnabled()) {
        static thread_local uint32_t rng = 0xa3579b69u;
        rng ^= rng << 13u;
        rng ^= rng >> 17u;
        rng ^= rng << 5u;
        if ((rng & 15u) == 0u) {
            sample.cpu_elapsed.fill(0);
            sample.cpu_entered = sample.cpu_start;
        }
    }
    sample.entered = NowNs();
    sampling_stages = true;
}
PacketSample::~PacketSample() {
    if (!owner) return;
    SwitchStage(Stage::Other);
    sampling_stages = false;
    const auto cpu = ThreadCpuNs();
    if (sample.cpu_start && cpu >= sample.cpu_start) {
        sampled_cpu.fetch_add(cpu - sample.cpu_start, std::memory_order_relaxed);
        if(opcode==0x76u && DsCostsEnabled()) {
            uint64_t wall=0;
            for(auto ns:sample.elapsed)wall+=ns;
            g_ds76_cpu.ns.fetch_add(cpu-sample.cpu_start,std::memory_order_relaxed);
            g_ds76_wall.fetch_add(wall,std::memory_order_relaxed);
            g_ds76_cpu.count.fetch_add(1,std::memory_order_relaxed);
        }
        if (DetailedAttributionEnabled()) {
            g_cpu_by_opcode[opcode].ns.fetch_add(cpu - sample.cpu_start, std::memory_order_relaxed);
            g_cpu_by_opcode[opcode].count.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (sample.cpu_entered != 0) {
        for (size_t i = 0; i < StageCount; ++i)
            if (sample.cpu_elapsed[i]) stage_cpu_totals[i].fetch_add(sample.cpu_elapsed[i], std::memory_order_relaxed);
        stage_cpu_samples.fetch_add(1, std::memory_order_relaxed);
    }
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
static std::atomic<uint64_t> perf_flips {};
static std::atomic<uint64_t> astro_occlusion_dumps {};
void NoteOcclusionDump(uint64_t address,uint64_t submit,uint64_t tick,uint64_t counter) {
    if(!AstroEnabled())return;
    astro_occlusion_dumps.fetch_add(1,std::memory_order_relaxed);
    static thread_local uint64_t serial=0;
    const auto n=++serial;
    if(n<=64 || (n&255u)==0)Log::WriteToConsoleAndLog(fmt::format(
        "[ASTRO_OCCLUSION] event={} address=0x{:x} submit={} tick={} synthetic_counter={}\\n",n,address,submit,tick,counter));
}
void NoteFlipCompletion() {
    if (Enabled()) perf_flips.fetch_add(1, std::memory_order_relaxed);
    if (StageCostsEnabled()) flips.fetch_add(1, std::memory_order_relaxed);
}
static void ReportDsCosts(int64_t now) {
    // ReportMaybe may be called by different threads. Elect one reporter per window.
    static std::atomic<int64_t> last{0};
    auto prior = last.load(std::memory_order_relaxed);
    if (!prior) { last.compare_exchange_strong(prior, now); return; }
    if (now - prior < 5000000000ll || !last.compare_exchange_strong(prior, now)) return;
    constexpr std::array names{"other", "pipeline", "materialize", "srt_walk", "variant",
        "coherent_read", "buffers", "images", "descriptors", "indirect_fixup", "flush", "wait", "shader_registers", "srt_memo", "draw_setup", "draw_record"};
    static_assert(names.size() == StageCount);
    std::string stages;
    for (size_t i = 0; i < StageCount; ++i)
        stages += fmt::format(" {}={:.3f}", names[i], stage_totals[i].exchange(0) * 1e-6);
    constexpr std::array fast_names{"srt_generic_calls", "srt_program_calls",
        "image_page_hits", "image_range_hits", "image_searches", "srt_recipe_reads",
        "memo_wide_attempts", "memo_wide_reads", "memo_wide_copy_words",
        "srt_miss_wide_attempts", "srt_miss_wide_reads", "srt_miss_wide_copy_words", "srt_miss_wide_fields",
        "srt_completed_try", "srt_completed_writer", "srt_completed_page_wait",
        "srt_completed_reads", "srt_completed_bytes", "srt_captured_fields", "srt_nested_fields",
        "srt_exact_writer_wait", "unique_image_owner", "memo_completed_reads", "native_srt_snapshots",
        "srt_invariant_guards_elided", "srt_indirect_fills_elided", "srt_clean_page_proofs",
        "srt_counter_gate_admitted", "srt_counter_gate_refused", "srt_batch_comparisons",
        "srt_batch_parts", "srt_batch_groups", "srt_batch_refused", "metadata_upload_reused", "direct_sgpr_packets", "srt_decoded_operands",
        "srt_memo_key_miss", "srt_memo_stale", "srt_memo_refusal", "srt_memo_cooldown", "srt_memo_admission",
        "srt_memo_capture_rejected", "srt_memo_captured", "srt_memo_hit"};
    static_assert(fast_names.size() == static_cast<size_t>(FastPath::Count));
    std::string fast_paths;
    for (size_t i = 0; i < fast_names.size(); ++i)
        fast_paths += fmt::format(" {}={}", fast_names[i], fast_path_totals[i].exchange(0, std::memory_order_relaxed));
    const auto gpu_count = gpu_samples.exchange(0);
    const double gpu_ms = gpu_ns.exchange(0) * 1e-6;
    const auto completed_flips = flips.exchange(0);
    Log::WriteToConsoleAndLog(fmt::format(
        "[{}] dt_s={:.3f} flip_completions={} sampled_packets={} p=1/128 packet_cpu_sample_ms={:.3f} "
        "gpu_cb_samples={} gpu_cb_elapsed_sum_ms={:.3f} exclusive_packet_wall_sample_ms{} fast_path_calls_sampled{}\n",
        AstroEnabled()?"ASTRO_COST":UfcStageCostsEnabled()?"UFC6_COST":"DS_COST",
        (now-prior)*1e-9, completed_flips, sampled_packets.exchange(0), sampled_cpu.exchange(0)*1e-6,
        gpu_count, gpu_ms, stages, fast_paths));
    if(DsCostsEnabled()) {
        const auto samples=g_ds76_cpu.count.exchange(0,std::memory_order_relaxed);
        const auto cpu=g_ds76_cpu.ns.exchange(0,std::memory_order_relaxed);
        const auto wall=g_ds76_wall.exchange(0,std::memory_order_relaxed);
        if(samples)Log::WriteToConsoleAndLog(fmt::format(
            "[DS_76_COST] dt_s={:.3f} samples={} cpu_ns={} wall_ns={} flips={}\n",
            (now-prior)*1e-9,samples,cpu,wall,completed_flips));
    }
    if (DetailedAttributionEnabled()) {
        std::string cpu_stages, cpu_opcodes;
        for (size_t i = 0; i < StageCount; ++i)
            cpu_stages += fmt::format(" {}_ns={}", names[i], stage_cpu_totals[i].exchange(0));
        for (size_t op = 0; op < g_cpu_by_opcode.size(); ++op) {
            const auto count = g_cpu_by_opcode[op].count.exchange(0);
            const auto ns = g_cpu_by_opcode[op].ns.exchange(0);
            if (count != 0 || ns != 0) cpu_opcodes += fmt::format(" {:02x}:{}/{}", op, ns, count);
        }
        Log::WriteToConsoleAndLog(fmt::format(
            "[{}] dt_s={:.3f} flip_completions={} stage_sample_p=1/2048 stage_sample_count={}"
            "{} opcode_sample_p=1/128 opcode_cpu_ns_and_count={}\n",
            UfcStageCostsEnabled()?"UFC6_CPU_ATTR":"DS_CPU_ATTR",
            (now-prior)*1e-9, completed_flips, stage_cpu_samples.exchange(0), cpu_stages, cpu_opcodes));
    }
}
WaitCause AttributeWait(Common::PerfStats::Wait caller, WaitCause fallback) {
    using Wait = Common::PerfStats::Wait;
    switch (caller) {
        case Wait::SemStreamBuffer: return WaitCause::Stream;
        case Wait::SemMeshRing: return WaitCause::MeshRing;
        case Wait::SemDownload: return WaitCause::Download;
        case Wait::SemReadFault: return WaitCause::ReadFault;
        case Wait::SemWriteFault: return WaitCause::WriteFault;
        case Wait::SemIndirectArgs: return WaitCause::Indirect;
        case Wait::SemMetadata: return WaitCause::Metadata;
        case Wait::SemGcBuffer: return WaitCause::GcBuffer;
        case Wait::SemGcImage: return WaitCause::GcImage;
        case Wait::SemGcImageChunk: return WaitCause::GcImageChunk;
        case Wait::SemFaultBuffer: return WaitCause::FaultBuffer;
        case Wait::SemSwapchain: return WaitCause::Swapchain;
        case Wait::SemDescriptors: return WaitCause::Descriptors;
        case Wait::SemFlush: return WaitCause::Flush;
        case Wait::SemFinish: return WaitCause::Finish;
        case Wait::SemPriority: return WaitCause::BackgroundPriority;
        default: return fallback;
    }
}
namespace {
constexpr std::array srt_site_names{"other", "branch", "dispatch_args", "desc", "desc_written",
    "key_count", "srt", "srt_clean", "fill", "materialize"};
static_assert(srt_site_names.size() == static_cast<size_t>(SrtWaitSite::Count));
int SrtOpcodeSlot(uint32_t opcode) {
    return opcode<SrtDownloadOpcodes.size()?static_cast<int>(opcode):-1;
}
SrtWaitSite CurrentSrtWaitSite() {
    const auto* site = Common::PerfStats::CurrentTraceSite();
    if (!site) return SrtWaitSite::Other;
    constexpr std::array names{"", "branch", "dispatch-args", "desc", "desc-written",
        "key-count", "srt", "srt-clean", "fill", "materialize"};
    for (size_t i=1; i<names.size(); ++i)
        if (std::strcmp(site, names[i]) == 0) return static_cast<SrtWaitSite>(i);
    return SrtWaitSite::Other;
}
}
bool ProfileSrtDownload(uint32_t opcode) {
    static const bool enabled = EnvEnabled("KYTY_DS_PERF");
    return enabled && SrtOpcodeSlot(opcode) >= 0;
}
void NoteSrtSlowRead(uint32_t opcode, uint64_t address, uint64_t bytes, uint64_t exact_writer,
                     uint64_t page_writer, uint64_t current_tick, uint64_t elapsed_ns) {
    if (elapsed_ns < 1'000'000 || !ProfileSrtDownload(opcode)) return;
    const auto shader = Common::PerfStats::CurrentTraceShader();
    const auto site = CurrentSrtWaitSite();
    using SrtPageUse = DemonsSrtHot::SlowSrtPages::Use;
    if (site == SrtWaitSite::Scalar && opcode < 256u) {
        DemonsSrtHot::ObserveSlowScalar(shader, bytes);
        DemonsSrtHot::slow_srt_pages.Observe(address, bytes);
    } else if (opcode < 256u && (site == SrtWaitSite::CleanScalar || site == SrtWaitSite::Branch ||
               site == SrtWaitSite::Descriptor || site == SrtWaitSite::WrittenDescriptor ||
               site == SrtWaitSite::KeyCount || site == SrtWaitSite::Fill)) {
        DemonsSrtHot::slow_srt_pages.Observe(address, bytes, SrtPageUse::HostOperand);
    }
    if(auto* r=DemonsSrtHot::Observe(shader,address,bytes)){
        Log::WriteToConsoleAndLog(fmt::format(
            "[DS_SRT_WRITER] reader={:016x} address=0x{:x} exact_tick={} candidate={:016x} candidate_tick={} begin=0x{:x} size={} ambiguous={}\n",
            shader,address,exact_writer,r->writer,r->tick,r->begin,r->size,r->ambiguous));
    }
    const std::scoped_lock lock(g_srt_slow_mutex);
    SrtSlowRead* free = nullptr;
    for (auto& record: g_srt_slow_reads) {
        if (!record.value.count) { if (!free) free = &record; continue; }
        if (record.opcode != opcode || record.site != site || record.shader != shader ||
            record.address != address || record.bytes != bytes) continue;
        // Store the ticks of the latest observation. The sum/count includes
        // all identical read requests in this report interval.
        record.exact_writer = exact_writer; record.page_writer = page_writer;
        record.current_tick = current_tick;
        record.value.count++; record.value.ns += elapsed_ns;
        return;
    }
    if (free) *free = {shader,address,bytes,exact_writer,page_writer,current_tick,opcode,site,{1,elapsed_ns}};
    else { g_srt_slow_overflow.count++; g_srt_slow_overflow.ns += elapsed_ns; }
}
ScopedDownloadReader::ScopedDownloadReader(uint32_t reader) : previous(g_download_reader) {
    using namespace Common::PerfStats;
    if (reader == kReaderGuestRead) g_download_reader = 256;
    else if (reader == kReaderGuestWrite) g_download_reader = 257;
    else if (reader == kReaderOther) g_download_reader = 258;
    else g_download_reader = reader & 0xffu;
}
ScopedDownloadReader::~ScopedDownloadReader() { g_download_reader = previous; }

void Add(Site site, uint64_t ns) { Add(site, ns, {}); }
void Add(Site site, uint64_t ns, WaitTag wait) {
    if (!Enabled()) return;
    const auto family = FamilyFor(site);
    if (family != WaitFamily::Count) {
        const auto cause = wait.cause < WaitCause::Count ? wait.cause : WaitCause::Other;
        const bool current = family == WaitFamily::Timeline && wait.current_tick_submit;
        auto& bucket = g_waits[static_cast<size_t>(family)][static_cast<size_t>(cause)][current];
        bucket.count.fetch_add(1, std::memory_order_relaxed);
        bucket.ns.fetch_add(ns, std::memory_order_relaxed);
        if(family==WaitFamily::Timeline && DownloadAttributionEnabled() &&
           (cause==WaitCause::ReadFault || cause==WaitCause::WriteFault)) {
            const auto reader=g_download_reader>=0?static_cast<unsigned>(g_download_reader):
                (Common::PerfStats::CurrentPm4Opcode()&0xffu);
            auto& fault=cause==WaitCause::ReadFault?g_read_faults_by_reader[reader]:
                g_write_faults_by_reader[reader];
            fault.count.fetch_add(1,std::memory_order_relaxed);
            fault.ns.fetch_add(ns,std::memory_order_relaxed);
        }
        if (family == WaitFamily::Timeline && cause == WaitCause::Download && DownloadAttributionEnabled()) {
            // Zero includes callers outside PM4 and cases without live opcode context.
            const auto reader = g_download_reader >= 0 ? static_cast<unsigned>(g_download_reader) :
                (Common::PerfStats::CurrentPm4Opcode() & 0xffu);
            auto& source = g_downloads_by_opcode[reader];
            source.count.fetch_add(1, std::memory_order_relaxed);
            source.ns.fetch_add(ns, std::memory_order_relaxed);
            if (const auto slot = SrtOpcodeSlot(reader); slot >= 0) {
                auto& classified = g_srt_wait_sites[slot][static_cast<size_t>(CurrentSrtWaitSite())];
                classified.count.fetch_add(1, std::memory_order_relaxed);
                classified.ns.fetch_add(ns, std::memory_order_relaxed);
            }
            if (reader == 0x16u) {
                auto& origin = g_indirect_download_origins[static_cast<size_t>(download_origin)];
                origin.count.fetch_add(1, std::memory_order_relaxed);
                origin.ns.fetch_add(ns, std::memory_order_relaxed);
                if (wait.current_tick_submit) {
                    g_indirect_download_current_submit.count.fetch_add(1, std::memory_order_relaxed);
                    g_indirect_download_current_submit.ns.fetch_add(ns, std::memory_order_relaxed);
                }
            }
        }
        return;
    }
    const auto i = static_cast<size_t>(site);
    g_count[i].fetch_add(1, std::memory_order_relaxed);
    g_ns[i].fetch_add(ns, std::memory_order_relaxed);
}
WaitSnapshot TakeWaitAttribution() {
    WaitSnapshot snapshot;
    if (DownloadAttributionEnabled()) {
        for (size_t op = 0; op < g_downloads_by_opcode.size(); ++op) {
            snapshot.downloads_by_opcode[op] = {g_downloads_by_opcode[op].count.exchange(0),
                                                g_downloads_by_opcode[op].ns.exchange(0)};
            snapshot.read_faults_by_reader[op]={g_read_faults_by_reader[op].count.exchange(0),g_read_faults_by_reader[op].ns.exchange(0)};
            snapshot.write_faults_by_reader[op]={g_write_faults_by_reader[op].count.exchange(0),g_write_faults_by_reader[op].ns.exchange(0)};
        }
    }
    for (size_t origin = 0; origin < g_indirect_download_origins.size(); ++origin) {
        auto& bucket = g_indirect_download_origins[origin];
        snapshot.indirect_download_origins[origin] = {bucket.count.exchange(0), bucket.ns.exchange(0)};
    }
    snapshot.indirect_download_current_submit = {g_indirect_download_current_submit.count.exchange(0),
                                                 g_indirect_download_current_submit.ns.exchange(0)};
    snapshot.readback_lead_submits = g_readback_lead_submits.exchange(0);
    for (size_t op=0; op<g_srt_wait_sites.size(); ++op)
        for (size_t site=0; site<g_srt_wait_sites[op].size(); ++site) {
            auto& bucket = g_srt_wait_sites[op][site];
            snapshot.srt_wait_sites[op][site] = {bucket.count.exchange(0), bucket.ns.exchange(0)};
        }
    {
        const std::scoped_lock lock(g_srt_slow_mutex);
        snapshot.srt_slow_reads = g_srt_slow_reads;
        snapshot.srt_slow_overflow = g_srt_slow_overflow;
        g_srt_slow_reads = {};
        g_srt_slow_overflow = {};
    }
    for (size_t family = 0; family < WaitFamilyCount; ++family) {
        auto& result = snapshot.families[family];
        for (size_t cause = 0; cause < WaitCauseCount; ++cause) {
            for (size_t current = 0; current < 2; ++current) {
                auto& bucket = g_waits[family][cause][current];
                const auto count = bucket.count.exchange(0, std::memory_order_relaxed);
                const auto ns = bucket.ns.exchange(0, std::memory_order_relaxed);
                result.causes[cause].count += count;
                result.causes[cause].ns += ns;
                if (current != 0) {
                    result.current_tick_submit.count += count;
                    result.current_tick_submit.ns += ns;
                }
            }
        }
    }
    return snapshot;
}
std::string FormatWaitAttribution(const WaitSnapshot& snapshot, double seconds, bool ufc, bool astro) {
    constexpr std::array families {"timeline", "finish", "priority"};
    constexpr std::array causes {"stream", "mesh_ring", "download", "read_fault", "write_fault",
        "indirect", "metadata", "gc_buffer", "gc_image", "gc_image_chunk",
        "fault_buffer", "swapchain", "descriptors", "flush",
        "finish", "background_priority", "other"};
    static_assert(families.size() == WaitFamilyCount && causes.size() == WaitCauseCount);
    auto line = fmt::format("[{}] dt_s={:.6f} scope=elapsed_calls sampled=0 families_may_overlap=1", astro ? "ASTRO_WAIT" : ufc ? "UFC6_WAIT" : "DS_WAIT", seconds);
    for (size_t family = 0; family < WaitFamilyCount; ++family) {
        const auto total = snapshot.families[family].Total();
        line += fmt::format(" {}_count={} {}_ns={}", families[family], total.count, families[family], total.ns);
    }
    const auto& current = snapshot.families[static_cast<size_t>(WaitFamily::Timeline)].current_tick_submit;
    line += fmt::format(" current_tick_submit_count={} current_tick_submit_ns={}", current.count, current.ns);
    for (size_t family = 0; family < WaitFamilyCount; ++family) {
        WaitValue gc {};
        for (size_t cause = 0; cause < WaitCauseCount; ++cause) {
            const auto& value = snapshot.families[family].causes[cause];
            if (value.count == 0 && value.ns == 0) continue;
            if (cause >= static_cast<size_t>(WaitCause::GcBuffer) &&
                cause <= static_cast<size_t>(WaitCause::GcImageChunk)) {
                gc.count += value.count;
                gc.ns += value.ns;
            }
            line += fmt::format(" {}_{}_count={} {}_{}_ns={}", families[family], causes[cause], value.count,
                families[family], causes[cause], value.ns);
        }
        if (gc.count || gc.ns)
            line += fmt::format(" {}_gc_count={} {}_gc_ns={}", families[family], gc.count, families[family], gc.ns);
    }
    for (size_t op = 0; op < snapshot.downloads_by_opcode.size(); ++op) {
        const auto& bucket = snapshot.downloads_by_opcode[op];
        if (bucket.count == 0 && bucket.ns == 0) continue;
        if (op < 256) line += fmt::format(" download_op_{:02x}={}/{}", op, bucket.ns, bucket.count);
        else {
            constexpr std::array readers {"guest_read", "guest_write", "other"};
            line += fmt::format(" download_{}={}/{}", readers[op - 256], bucket.ns, bucket.count);
        }
    }
    for(size_t reader=0;reader<snapshot.read_faults_by_reader.size();++reader) {
        const auto& read=snapshot.read_faults_by_reader[reader];
        const auto& write=snapshot.write_faults_by_reader[reader];
        if(read.count||read.ns)line+=fmt::format(" read_fault_reader_{:x}={}/{}",reader,read.ns,read.count);
        if(write.count||write.ns)line+=fmt::format(" write_fault_reader_{:x}={}/{}",reader,write.ns,write.count);
    }
    constexpr std::array origins {"other", "srt_scalar", "srt_publish"};
    for (size_t i = 0; i < origins.size(); ++i) {
        const auto& bucket = snapshot.indirect_download_origins[i];
        if (bucket.count || bucket.ns)
            line += fmt::format(" op16_{}={}/{}", origins[i], bucket.ns, bucket.count);
    }
    const auto& op16_current = snapshot.indirect_download_current_submit;
    line += fmt::format(" op16_current_submit={}/{} readback_lead_submits={}",
                        op16_current.ns, op16_current.count, snapshot.readback_lead_submits);
    for (size_t op=0; op<snapshot.srt_wait_sites.size(); ++op)
        for (size_t site=0; site<snapshot.srt_wait_sites[op].size(); ++site) {
            const auto& bucket = snapshot.srt_wait_sites[op][site];
            if (bucket.count || bucket.ns)
                line += fmt::format(" op{:02x}_site_{}={}/{}", SrtDownloadOpcodes[op],
                                    srt_site_names[site], bucket.ns, bucket.count);
        }
    auto slow = snapshot.srt_slow_reads;
    std::sort(slow.begin(), slow.end(), [](const auto& a, const auto& b) { return a.value.ns > b.value.ns; });
    // Include the largest record per reader before filling the remaining
    // report with the largest records overall; one busy opcode cannot hide all others.
    std::array<bool,SrtDownloadOpcodes.size()> seen{};
    std::array<bool,128> selected{};
    size_t emitted=0;
    for(size_t i=0;i<slow.size()&&slow[i].value.count;++i) {
        if(slow[i].opcode>=seen.size()||seen[slow[i].opcode])continue;
        seen[slow[i].opcode]=true;selected[i]=true;++emitted;
    }
    for(size_t i=0;i<slow.size()&&slow[i].value.count&&emitted<12;++i) {
        if(!selected[i]){selected[i]=true;++emitted;}
    }
    for (size_t i=0; i<slow.size() && slow[i].value.count; ++i) {
        if(!selected[i])continue;
        const auto& r = slow[i];
        line += fmt::format(" hot{:02x}={}:0x{:016x}:0x{:x}:{}:{}:{}:{}:{}/{}",
            r.opcode, srt_site_names[static_cast<size_t>(r.site)], r.shader, r.address, r.bytes,
            r.exact_writer, r.page_writer, r.current_tick, r.value.ns, r.value.count);
    }
    if (snapshot.srt_slow_overflow.count)
        line += fmt::format(" hot_overflow={}/{}", snapshot.srt_slow_overflow.ns, snapshot.srt_slow_overflow.count);
    line += '\n';
    return line;
}
void NoteReadbackLeadSubmit() {
    if (Enabled()) g_readback_lead_submits.fetch_add(1, std::memory_order_relaxed);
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
void NoteWaitSubmit(bool inline_submit) {
    if (Enabled())
        (inline_submit ? g_inline_wait_submits : g_queued_wait_submits).fetch_add(1, std::memory_order_relaxed);
}
void NoteTrackerWait() {
    if (Enabled()) g_tracker_waits.fetch_add(1, std::memory_order_relaxed);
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
    if (StageCostsEnabled()) ReportDsCosts(now);
    const double seconds = static_cast<double>(now - old) * 1e-9;
    std::array<uint64_t, N> counts{}, total{};
    for (size_t i = 0; i < N; i++) {
        counts[i] = g_count[i].exchange(0, std::memory_order_relaxed);
        total[i] = g_ns[i].exchange(0, std::memory_order_relaxed);
    }
    // Derive the legacy totals and the new cause report from one collection:
    // every cause is counted once, with no second timer or sample scaling.
    const auto wait_snapshot = TakeWaitAttribution();
    for (size_t family = 0; family < WaitFamilyCount; ++family) {
        const auto value = wait_snapshot.families[family].Total();
        const auto site = static_cast<size_t>(WaitSites[family]);
        counts[site] = value.count;
        total[site] = value.ns;
    }
    const auto ms = [&](Site s) { return total[static_cast<size_t>(s)] * 1e-6 / seconds; };
    const auto calls = [&](Site s) { return counts[static_cast<size_t>(s)] / seconds; };
    const auto completed = perf_flips.exchange(0, std::memory_order_relaxed);
    if(AstroEnabled())Log::WriteToConsoleAndLog(fmt::format(
        "[ASTRO_OCCLUSION_SUM] dt_s={:.6f} flips={} dumps={} mode=synthetic\\n",seconds,completed,
        astro_occlusion_dumps.exchange(0,std::memory_order_relaxed)));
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
    Log::WriteToConsoleAndLog(FormatWaitAttribution(wait_snapshot, seconds, !EnvEnabled("KYTY_DS_PERF"), AstroEnabled()));
    if (EnvEnabled("KYTY_UFC6_PERF")) {
        const auto [hits, walks] = ::Common::UfcPureSrtStats::Take();
        Log::WriteToConsoleAndLog(fmt::format("[UFC6_PURE_SRT] dt={:.2f}s hits={} capture_walks={}\n", seconds, hits, walks));
        const auto [exact_hits, attempts] = ::Common::UfcPureSrtStats::TakeExact();
        Log::WriteToConsoleAndLog(fmt::format("[UFC6_EXACT_SRT] dt={:.2f}s hits={} attempts={} cold_skips={}\n",
            seconds, exact_hits, attempts, ::Common::UfcPureSrtStats::TakeColdSkips()));
    }
    Log::WriteToConsoleAndLog(fmt::format(
        "[{}] dt={:.2f}s pm4_cpu={:.1f}ms/s blocked={:.1f}ms/s "
        "submit_driver={:.1f}ms/s({:.1f}/s) submit_drain={:.1f}ms/s "
        "timeline_wait={:.1f}ms/s finish={:.1f}ms/s priority_wait={:.1f}ms/s descriptor_prepare={:.1f}ms/s "
        "descriptor_update={:.1f}ms/s gc={:.1f}ms/s sets_reused={} sets_written={} "
        "submits={} work={} batches={} batch_buffers={} fan_on={} fan_off={} "
        "pipe_on={} pipe_off={} pending_deferred={} draw_restart={:.2f}us/{} "
        "draw_prepare={:.2f}us/{} draw_emit={:.2f}us/{} "
        "pm4_top_samples={} gpu_busy=not_measured pm4_thread_cpu={:.1f}ms/s idle_submits={} idle_min={} "
        "draw_shader_lookup={:.2f}us/{} draw_target_lookup={:.2f}us/{} "
        "wait_submit_inline={} wait_submit_queued={} wait_submit_pending={:.2f}ms/s({:.1f}/s) "
        "tracker_waits={:.1f}/s tracker_queries={:.2f}ms/s({:.1f}/s) flip_completions={} flips_per_s={:.2f}\n",
        AstroEnabled() ? "ASTRO_PERF" : EnvEnabled("KYTY_DS_PERF") ? "DS_PERF" : "UFC6_PERF",
        seconds, ms(Site::Pm4), ms(Site::GpuQueueBlocked),
        ms(Site::VkQueueSubmit), calls(Site::VkQueueSubmit), ms(Site::SubmitDrain),
        ms(Site::TimelineWait), ms(Site::Finish), ms(Site::PriorityWait), ms(Site::DescriptorPrepare),
        ms(Site::DescriptorUpdate), ms(Site::GarbageCollect),
        reuse, write, submits, work, batches, batch_buffers, fanon, fanoff, pipeon, pipeoff, deferred,
        draw_us(Site::DrawPrimitive), counts[static_cast<size_t>(Site::DrawPrimitive)],
        draw_us(Site::DrawPrepare), counts[static_cast<size_t>(Site::DrawPrepare)],
        draw_us(Site::DrawExecute), counts[static_cast<size_t>(Site::DrawExecute)], sampled_opcodes,
        ms(Site::Pm4ThreadCpu), idle, SubmitStats::IdleMinWork(),
        draw_us(Site::DrawShaderLookup), counts[static_cast<size_t>(Site::DrawShaderLookup)],
        draw_us(Site::DrawTargetLookup), counts[static_cast<size_t>(Site::DrawTargetLookup)],
        g_inline_wait_submits.exchange(0, std::memory_order_relaxed),
        g_queued_wait_submits.exchange(0, std::memory_order_relaxed),
        ms(Site::WaitForSubmit), calls(Site::WaitForSubmit),
        g_tracker_waits.exchange(0, std::memory_order_relaxed) / seconds,
        ms(Site::TrackerQuery), calls(Site::TrackerQuery), completed, completed / seconds));
}
} // namespace Libs::Graphics::UfcPerf
