#ifndef KYTY_RENDERER_UFC_PERF_H_
#define KYTY_RENDERER_UFC_PERF_H_

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace Libs::Graphics::UfcPerf {
// Low-overhead, UFC6-only telemetry. A single atomic pair per timed site,
// with one session.log report per second. No sampling signals, GPU readbacks,
// extra Vulkan submissions, or threads. GPU hardware busy is NOT inferred.
enum class Site : uint8_t {
    Pm4, GpuQueueBlocked, VkQueueSubmit, SubmitDrain, TimelineWait,
    Finish, DescriptorPrepare, DescriptorUpdate, GarbageCollect,
    DrawPrimitive, DrawPrepare, DrawExecute, Pm4ThreadCpu, DrawShaderLookup, DrawTargetLookup, Count
};
[[nodiscard]] bool Enabled();
void Add(Site site, uint64_t duration_ns);
void NoteDescriptor(bool reused);
void NoteSubmit(uint32_t work_items);
void NoteBatch(uint32_t queued_command_buffers);
void NoteFan(bool enabled);
void NotePipeline(bool enabled);
void NotePendingDeferred();
void NoteIdleSubmit();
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
                             Buffers, Images, Descriptors, IndirectFixup, Flush, Wait, Count };
bool DsCostsEnabled();
inline thread_local bool sampling_stages = false;
// Counts from the same sampled packets as DS_COST, not lifetime totals or
// per-plan timings. TLS increments avoid an atomic or timer on each lookup.
enum class FastPath : uint8_t {
    SrtGeneric, SrtProgram, ImageEmptyPage, ImageEmptyRange, ImageSearch,
    SrtGpuCandidates, SrtGpuLeaves, SrtCpuFallback, SrtCleanRuns, SrtResidentProbes, Count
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
    PacketSample();
    ~PacketSample();
    PacketSample(const PacketSample&) = delete;
private:
    bool owner;
};
void NoteGpuSample(uint64_t ns);
void NoteFlipCompletion();

class Scoped {
public:
    explicit Scoped(Site site): m_site(site) {
        if (Enabled()) m_start = std::chrono::steady_clock::now();
    }
    ~Scoped() {
        if (m_start != std::chrono::steady_clock::time_point{}) {
            const auto elapsed = std::chrono::steady_clock::now() - m_start;
            Add(m_site, static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()));
        }
    }
    Scoped(const Scoped&) = delete;
    Scoped& operator=(const Scoped&) = delete;
private:
    Site m_site;
    std::chrono::steady_clock::time_point m_start{};
};
} // namespace Libs::Graphics::UfcPerf

#endif
