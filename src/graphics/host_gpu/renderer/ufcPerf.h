#ifndef KYTY_RENDERER_UFC_PERF_H_
#define KYTY_RENDERER_UFC_PERF_H_

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>

namespace Common::PerfStats { enum class Wait : uint8_t; }

namespace Libs::Graphics::UfcPerf {
// Low-overhead, UFC6-only telemetry. A single atomic pair per timed site,
// with one session.log report per second. No sampling signals, GPU readbacks,
// extra Vulkan submissions, or threads. GPU hardware busy is NOT inferred.
enum class Site : uint8_t {
    Pm4, GpuQueueBlocked, VkQueueSubmit, SubmitDrain, TimelineWait,
    Finish, DescriptorPrepare, DescriptorUpdate, GarbageCollect,
    DrawPrimitive, DrawPrepare, DrawExecute, Pm4ThreadCpu, DrawShaderLookup, DrawTargetLookup,
    PriorityWait, WaitForSubmit, TrackerQuery, Count
};
[[nodiscard]] bool Enabled();
void Add(Site site, uint64_t duration_ns);

// Continuous elapsed scopes, not GPU busy time or sampled handler estimates.
// Causes partition each family; different families may be nested and must not
// be added together. TimelineWait retains Submit/BeginNext when those run.
enum class WaitCause : uint8_t {
    Stream, MeshRing, Download, ReadFault, WriteFault, Indirect, Metadata, GcBuffer, GcImage, GcImageChunk,
    FaultBuffer, Swapchain, Descriptors, Flush, Finish, BackgroundPriority, Other, Count
};
enum class WaitFamily : uint8_t { Timeline, Finish, Priority, Count };
struct WaitTag {
    WaitCause cause = WaitCause::Other;
    bool current_tick_submit = false; // subset of Timeline: Wait(tick == CurrentTick())
};
struct WaitValue { uint64_t count = 0, ns = 0; };
struct WaitFamilySnapshot {
    std::array<WaitValue, static_cast<size_t>(WaitCause::Count)> causes {};
    WaitValue current_tick_submit {};
    [[nodiscard]] WaitValue Total() const {
        WaitValue total;
        for (const auto& value : causes) {
            total.count += value.count;
            total.ns += value.ns;
        }
        return total;
    }
};
// Preserve the requesting reader across a synchronous command sent to the GPU thread.
class ScopedDownloadReader {
public:
    explicit ScopedDownloadReader(uint32_t reader);
    ~ScopedDownloadReader();
    ScopedDownloadReader(const ScopedDownloadReader&) = delete;
    ScopedDownloadReader& operator=(const ScopedDownloadReader&) = delete;
private:
    int previous;
};

enum class DownloadOrigin : uint8_t { Other, SrtScalar, SrtPublish, Count };
inline thread_local DownloadOrigin download_origin = DownloadOrigin::Other;
class ScopedDownloadOrigin {
public:
    explicit ScopedDownloadOrigin(DownloadOrigin origin) : previous(download_origin) { download_origin = origin; }
    ~ScopedDownloadOrigin() { download_origin = previous; }
    ScopedDownloadOrigin(const ScopedDownloadOrigin&) = delete;
private:
    DownloadOrigin previous;
};

// Independent, continuous breakdown for every PM4 opcode and guest fault reader.
enum class SrtWaitSite : uint8_t {
    Other, Branch, DispatchArgs, Descriptor, WrittenDescriptor, KeyCount,
    Scalar, CleanScalar, Fill, Materialize, Count
};
inline constexpr auto SrtDownloadOpcodes=[] {
    std::array<uint32_t,259> values{};
    for(uint32_t i=0;i<values.size();++i)values[i]=i;
    return values;
}();
struct SrtSlowRead {
    uint64_t shader=0, address=0, bytes=0, exact_writer=0, page_writer=0, current_tick=0;
    uint32_t opcode=0;
    SrtWaitSite site=SrtWaitSite::Other;
    WaitValue value {};
};
bool ProfileSrtDownload(uint32_t opcode);
void NoteSrtSlowRead(uint32_t opcode, uint64_t address, uint64_t bytes, uint64_t exact_writer,
                     uint64_t page_writer, uint64_t current_tick, uint64_t elapsed_ns);

struct WaitSnapshot {
    std::array<WaitFamilySnapshot, static_cast<size_t>(WaitFamily::Count)> families {};
    // Subset of the timeline Download cause, collected only in attribution mode.
    std::array<WaitValue, 259> downloads_by_opcode {};
    std::array<WaitValue, 259> read_faults_by_reader {}, write_faults_by_reader {};
    std::array<WaitValue, static_cast<size_t>(DownloadOrigin::Count)> indirect_download_origins {};
    WaitValue indirect_download_current_submit {};
    uint64_t readback_lead_submits = 0;
    std::array<std::array<WaitValue, static_cast<size_t>(SrtWaitSite::Count)>, SrtDownloadOpcodes.size()> srt_wait_sites {};
    std::array<SrtSlowRead, 128> srt_slow_reads {};
    WaitValue srt_slow_overflow {};
};
[[nodiscard]] WaitCause AttributeWait(Common::PerfStats::Wait caller,
                                     WaitCause fallback = WaitCause::Other);
void Add(Site site, uint64_t duration_ns, WaitTag wait);
[[nodiscard]] WaitSnapshot TakeWaitAttribution();
[[nodiscard]] std::string FormatWaitAttribution(const WaitSnapshot& snapshot, double seconds, bool ufc = false, bool astro = false);
void NoteDescriptor(bool reused);
void NoteSubmit(uint32_t work_items);
void NoteBatch(uint32_t queued_command_buffers);
void NoteFan(bool enabled);
void NotePipeline(bool enabled);
void NotePendingDeferred();
void NoteIdleSubmit();
void NoteReadbackLeadSubmit();
void NoteWaitSubmit(bool inline_submit);
void NoteTrackerWait();
// Per-thread CPU time (Android), separate from elapsed Process() time.
[[nodiscard]] uint64_t ThreadCpuNs();
// Sample ~1/128 PM4 handlers with a thread-local xorshift, not a
// periodic fixed opcode slot (games emit repeating packet sequences).
[[nodiscard]] bool SamplePm4Handler();
// About 1/128 indexed draws; three monotonic timestamps only for selected
// samples. Separates custom primitive-reset scans, shader/target preparation,
// and command emission in the UFC6 gameplay's hot DRAW_INDEX_2 handler.
[[nodiscard]] bool SampleDrawPath();
void NotePm4Handler(uint32_t opcode, uint64_t duration_ns);
enum class SpecResult : uint8_t { Submitted, Used, Late, Rejected, Count };
void NoteSpeculative(SpecResult result);
void NoteStateBind(bool skipped);
void ReportMaybe();
enum class Stage : uint8_t { Other, Pipeline, Materialize, SrtWalk, Variant, CoherentRead,
                             Buffers, Images, Descriptors, IndirectFixup, Flush, Wait, ShaderRegisters, SrtMemo, DrawSetup, DrawRecord, Count };
bool DsCostsEnabled();
bool AstroEnabled();
bool UfcStageCostsEnabled();
void NoteOcclusionDump(uint64_t address,uint64_t submit,uint64_t tick,uint64_t counter);
inline thread_local bool sampling_stages = false;
// Counts from the same sampled packets as DS_COST, not lifetime totals or
// per-plan timings. TLS increments avoid an atomic or timer on each lookup.
enum class FastPath : uint8_t {
    SrtGeneric, SrtProgram, ImageEmptyPage, ImageEmptyRange, ImageSearch,
    SrtRecipeRead, MemoWideAttempts, MemoWideReads, MemoWideWords,
    SrtMissWideAttempts, SrtMissWideReads, SrtMissWideWords, SrtMissWideFields,
    SrtCompletedTry, SrtCompletedWriter, SrtCompletedPageWait,
    SrtCompletedRead, SrtCompletedBytes, SrtCapturedFields, SrtNestedFields, SrtExactWriterWait,
    UniqueImageOwner, MemoCompletedRead, NativeSrtSnapshot,
    InvariantGuardElided, IndirectFillElided, SrtCleanPageProof, CounterGateAdmitted, CounterGateRefused, SrtBatchComparisons, SrtBatchParts, SrtBatchGroups, SrtBatchRefused,
    MetadataUploadReused, DirectSgprPacket, SrtDecodedOperand,
    SrtMemoKeyMiss, SrtMemoStale, SrtMemoRefusal, SrtMemoCooldown, SrtMemoAdmission,
    SrtMemoCaptureRejected, SrtMemoCaptured, SrtMemoHit, Count
};
inline thread_local std::array<uint64_t, static_cast<size_t>(FastPath::Count)> sampled_fast_paths {};
inline void NoteFastPath(FastPath path, uint64_t count = 1) {
#if defined(__ANDROID__)
    if (sampling_stages) sampled_fast_paths[static_cast<size_t>(path)] += count;
#else
    (void)path;
    (void)count;
#endif
}
Stage SwitchStage(Stage next);
class StageScope {
public:
    #if defined(__ANDROID__)
    explicit StageScope(Stage next) : active(sampling_stages) { if (active) previous = SwitchStage(next); }
    ~StageScope() { if (active) SwitchStage(previous); }
    #else
    explicit StageScope(Stage) {}
#endif
    StageScope(const StageScope&) = delete;
private:
    bool active;
    Stage previous = Stage::Other;
};
class PacketSample {
public:
    explicit PacketSample(uint8_t opcode);
    ~PacketSample();
    PacketSample(const PacketSample&) = delete;
private:
    bool owner;
    uint8_t opcode;
};
void NoteGpuSample(uint64_t ns);
void NoteFlipCompletion();

template<class Clock = std::chrono::steady_clock, bool Attribution = false>
class BasicScoped {
public:
    explicit BasicScoped(Site site): m_site(site) {
        if (Enabled()) m_start = Clock::now();
    }
    BasicScoped(Site site, WaitTag wait) requires(Attribution) : BasicScoped(site) { m_wait = wait; }
    ~BasicScoped() {
        if (m_start != typename Clock::time_point{}) {
            const auto elapsed = Clock::now() - m_start;
            const auto ns = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
            if constexpr (Attribution) Add(m_site, ns, m_wait);
            else Add(m_site, ns);
        }
    }
    // Called inside the existing submit branch; never queries the semaphore.
    void NoteCurrentTickSubmit() requires(Attribution) {
        if (m_site != Site::TimelineWait) return;
        m_wait.current_tick_submit = true;
        if (m_wait.cause == WaitCause::Other) m_wait.cause = WaitCause::Flush;
    }
    BasicScoped(const BasicScoped&) = delete;
    BasicScoped& operator=(const BasicScoped&) = delete;
private:
    Site m_site;
    struct NoWaitTag {};
    [[no_unique_address]] std::conditional_t<Attribution, WaitTag, NoWaitTag> m_wait {};
    typename Clock::time_point m_start{};
};
using Scoped = BasicScoped<>;
using AttributedScoped = BasicScoped<std::chrono::steady_clock, true>;
} // namespace Libs::Graphics::UfcPerf

#endif
