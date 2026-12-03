#include "common/perfWaits.h"
#include "graphics/host_gpu/renderer/ufcPerf.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <thread>

// Standalone host validation links the real ufcPerf.cpp and perfWaits.cpp.
// Only the unrelated logging sink, submit tuning and perf-stats enabled flag
// are supplied here; clocks/cause mapping/counters/formatting are production code.
#if defined(KYTY_UFC_WAIT_STANDALONE_TEST)
namespace Common::PerfStats::Detail { std::atomic<bool> g_enabled {false}; }
namespace Log { void WriteToConsoleAndLog(std::string_view) {} }
namespace Libs::Graphics::SubmitStats { uint32_t IdleMinWork() { return 32; } }
#endif

namespace {
using namespace Libs::Graphics::UfcPerf;
using Common::PerfStats::CurrentWaitSite;
using Common::PerfStats::ScopedWaitSite;
using Common::PerfStats::Wait;

void Check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        std::abort();
    }
}
struct FakeClock {
    using duration = std::chrono::nanoseconds;
    using rep = duration::rep;
    using period = duration::period;
    using time_point = std::chrono::time_point<FakeClock>;
    static constexpr bool is_steady = true;
    static inline time_point value {duration {1000}};
    static inline uint64_t calls = 0;
    static time_point now() { ++calls; return value; }
    static void Advance(uint64_t ns) { value += duration {ns}; }
};
using Measured = BasicScoped<FakeClock, true>;

const WaitFamilySnapshot& Family(const WaitSnapshot& snapshot, WaitFamily family) {
    return snapshot.families[static_cast<size_t>(family)];
}
const WaitValue& Cause(const WaitSnapshot& snapshot, WaitFamily family, WaitCause cause) {
    return Family(snapshot, family).causes[static_cast<size_t>(cause)];
}
void Equal(const WaitValue& value, uint64_t count, uint64_t ns, const char* message) {
    Check(value.count == count && value.ns == ns, message);
}
void Empty(const WaitSnapshot& snapshot) {
    for (const auto& family : snapshot.families) {
        Equal(family.Total(), 0, 0, "snapshot was not reset");
        Equal(family.current_tick_submit, 0, 0, "current-tick subset was not reset");
    }
    for (const auto& bucket: snapshot.downloads_by_opcode)
        Equal(bucket, 0, 0, "download source was not reset");
}

void Mapping() {
    constexpr std::array waits {Wait::SemStreamBuffer, Wait::SemMeshRing, Wait::SemDownload,
        Wait::SemReadFault, Wait::SemWriteFault, Wait::SemIndirectArgs, Wait::SemMetadata,
        Wait::SemGcBuffer, Wait::SemGcImage, Wait::SemGcImageChunk,
        Wait::SemFaultBuffer, Wait::SemSwapchain, Wait::SemDescriptors,
        Wait::SemFlush, Wait::SemFinish, Wait::SemPriority, Wait::SemOther};
    constexpr std::array causes {WaitCause::Stream, WaitCause::MeshRing, WaitCause::Download,
        WaitCause::ReadFault, WaitCause::WriteFault, WaitCause::Indirect, WaitCause::Metadata,
        WaitCause::GcBuffer, WaitCause::GcImage, WaitCause::GcImageChunk,
        WaitCause::FaultBuffer, WaitCause::Swapchain, WaitCause::Descriptors,
        WaitCause::Flush, WaitCause::Finish, WaitCause::BackgroundPriority, WaitCause::Other};
    for (size_t i = 0; i < waits.size(); ++i) {
        const ScopedWaitSite site(waits[i]);
        Check(AttributeWait(CurrentWaitSite()) == causes[i], "wrong caller attribution");
    }
    Check(AttributeWait(Wait::SemOther, WaitCause::Finish) == WaitCause::Finish,
          "explicit Finish fallback lost");
    Check(AttributeWait(Wait::SemReadFault, WaitCause::Flush) == WaitCause::ReadFault,
          "Flush replaced the original fault cause");
    Check(AttributeWait(Wait::GpuIdle) == WaitCause::Other, "unknown caller escaped Other");
}

void ScopesAndSubsets() {
    Empty(TakeWaitAttribution());
    const auto clocks_before = FakeClock::calls;
    {
        const ScopedWaitSite site(Wait::SemStreamBuffer);
        Measured measured(Site::TimelineWait, {AttributeWait(CurrentWaitSite())});
        FakeClock::Advance(125);
    }
    {
        const ScopedWaitSite site(Wait::SemDownload);
        Measured measured(Site::TimelineWait, {AttributeWait(CurrentWaitSite())});
        measured.NoteCurrentTickSubmit();
        FakeClock::Advance(32);
    }
    {
        Measured measured(Site::TimelineWait);
        measured.NoteCurrentTickSubmit();
        FakeClock::Advance(17);
    }
    {
        const ScopedWaitSite site(Wait::SemReadFault);
        Measured measured(Site::TimelineWait, {AttributeWait(CurrentWaitSite())});
        const ScopedWaitSite inner(Wait::SemFlush);
        FakeClock::Advance(11);
    }
    { Measured already_complete(Site::TimelineWait); }
    Check(FakeClock::calls - clocks_before == 10, "scopes added another timestamp");
    const auto snapshot = TakeWaitAttribution();
    Equal(Family(snapshot, WaitFamily::Timeline).Total(), 5, 185, "timeline total duplicated a subset");
    Equal(Cause(snapshot, WaitFamily::Timeline, WaitCause::Stream), 1, 125, "stream elapsed wrong");
    Equal(Cause(snapshot, WaitFamily::Timeline, WaitCause::Download), 1, 32, "current tick lost download cause");
    Equal(Cause(snapshot, WaitFamily::Timeline, WaitCause::Flush), 1, 17, "current tick default cause wrong");
    Equal(Cause(snapshot, WaitFamily::Timeline, WaitCause::ReadFault), 1, 11, "nested site changed captured cause");
    Equal(Cause(snapshot, WaitFamily::Timeline, WaitCause::Other), 1, 0, "zero-duration call omitted");
    Equal(Family(snapshot, WaitFamily::Timeline).current_tick_submit, 2, 49, "current tick subset wrong");
    const auto line = FormatWaitAttribution(snapshot, 2.5);
    Check(line.find("dt_s=2.500000") != std::string::npos &&
          line.find("timeline_count=5 timeline_ns=185") != std::string::npos &&
          line.find("current_tick_submit_count=2 current_tick_submit_ns=49") != std::string::npos &&
          line.find("timeline_stream_count=1 timeline_stream_ns=125") != std::string::npos &&
          line.find("sampled=0") != std::string::npos,
          "report scaled or lost continuous raw counters");
    Empty(TakeWaitAttribution());
}

void GcPartition() {
    Add(Site::TimelineWait, 11, {WaitCause::GcBuffer});
    Add(Site::TimelineWait, 13, {WaitCause::GcImage});
    Add(Site::TimelineWait, 17, {WaitCause::GcImageChunk});
    const auto snapshot = TakeWaitAttribution();
    Equal(Family(snapshot, WaitFamily::Timeline).Total(), 3, 41, "GC was counted twice");
    const auto summary = FormatWaitAttribution(snapshot, 1.0);
    Check(summary.find("timeline_gc_count=3 timeline_gc_ns=41") != std::string::npos,
          "aggregate GC lost work");
    Check(summary.find("timeline_gc_buffer_count=1 timeline_gc_buffer_ns=11") != std::string::npos &&
          summary.find("timeline_gc_image_count=1 timeline_gc_image_ns=13") != std::string::npos &&
          summary.find("timeline_gc_image_chunk_count=1 timeline_gc_image_chunk_ns=17") != std::string::npos,
          "GC site split lost work");
}

void NestedFamilies() {
    {
        const ScopedWaitSite caller(Wait::SemGcBuffer);
        Measured finish(Site::Finish, {AttributeWait(CurrentWaitSite(), WaitCause::Finish)});
        const ScopedWaitSite finish_site(Wait::SemFinish);
        FakeClock::Advance(10);
        {
            Measured priority(Site::PriorityWait, {AttributeWait(CurrentWaitSite())});
            priority.NoteCurrentTickSubmit(); // must not mark a non-timeline family
            FakeClock::Advance(20);
        }
        FakeClock::Advance(7);
    }
    const auto snapshot = TakeWaitAttribution();
    Equal(Family(snapshot, WaitFamily::Timeline).Total(), 0, 0, "Finish changed legacy Timeline scope");
    Equal(Cause(snapshot, WaitFamily::Finish, WaitCause::GcBuffer), 1, 37, "Finish lost outer GC cause");
    Equal(Cause(snapshot, WaitFamily::Priority, WaitCause::Finish), 1, 20, "priority scope attribution wrong");
    Equal(Family(snapshot, WaitFamily::Priority).current_tick_submit, 0, 0, "priority marked as submit");
    Check(FormatWaitAttribution(snapshot, 1).find("families_may_overlap=1") != std::string::npos,
          "nested scopes presented as additive");
}

void ConcurrentCounts() {
    constexpr uint64_t repetitions = 2000;
    std::array<std::thread, 3> threads;
    for (size_t i = 0; i < threads.size(); ++i) {
        threads[i] = std::thread([i] {
            const auto family = static_cast<Site>(std::array {Site::TimelineWait, Site::Finish, Site::PriorityWait}[i]);
            for (uint64_t n = 0; n < repetitions; ++n)
                Add(family, n + 1, {WaitCause::Metadata, i == 0 && (n & 1u) != 0});
        });
    }
    for (auto& thread : threads) thread.join();
    const auto snapshot = TakeWaitAttribution();
    for (const auto& family : snapshot.families)
        Equal(family.Total(), repetitions, repetitions * (repetitions + 1) / 2, "concurrent counts lost");
    Equal(Family(snapshot, WaitFamily::Timeline).current_tick_submit,
          repetitions / 2, (repetitions / 2) * (repetitions / 2 + 1), "concurrent subset lost");
    Empty(TakeWaitAttribution());
}

void DownloadOpcodes() {
    Common::PerfStats::SetPm4Opcode(0x25);
    Add(Site::TimelineWait, 125, {WaitCause::Download, true});
    Add(Site::TimelineWait, 30, {WaitCause::Download});
    Add(Site::TimelineWait, 8, {WaitCause::Stream});
    Add(Site::PriorityWait, 7, {WaitCause::Download});
    Common::PerfStats::SetPm4Opcode(0x16);
    Add(Site::TimelineWait, 43, {WaitCause::Download});
    Common::PerfStats::SetPm4Opcode(0);
    Add(Site::TimelineWait, 11, {WaitCause::Download});
    const auto snapshot = TakeWaitAttribution();
    Equal(snapshot.downloads_by_opcode[0x25], 2, 155, "draw download source wrong");
    Equal(snapshot.downloads_by_opcode[0x16], 1, 43, "dispatch download source wrong");
    Equal(snapshot.downloads_by_opcode[0], 1, 11, "unknown download source disappeared");
    Equal(Cause(snapshot, WaitFamily::Timeline, WaitCause::Download), 4, 209, "download total changed");
    Equal(Family(snapshot, WaitFamily::Timeline).current_tick_submit, 1, 125, "submit scope changed");
    const auto line = FormatWaitAttribution(snapshot, 1);
    Check(line.find("download_op_25=155/2") != std::string::npos &&
          line.find("download_op_16=43/1") != std::string::npos &&
          line.find("download_op_00=11/1") != std::string::npos, "download sources not exported");
    Empty(TakeWaitAttribution());
    Common::PerfStats::SetPm4Opcode(0x16);
    {
        ScopedDownloadOrigin outer(DownloadOrigin::SrtPublish);
        Add(Site::TimelineWait, 100, {WaitCause::Download, true});
        {
            ScopedDownloadOrigin inner(DownloadOrigin::SrtScalar);
            Add(Site::TimelineWait, 40, {WaitCause::Download});
        }
        Add(Site::TimelineWait, 20, {WaitCause::Download});
        Add(Site::Finish, 9, {WaitCause::Indirect});
    }
    Add(Site::TimelineWait, 3, {WaitCause::Download});
    NoteReadbackLeadSubmit();
    const auto split = TakeWaitAttribution();
    Equal(split.downloads_by_opcode[0x16], 4, 163, "op16 total lost");
    Equal(split.indirect_download_origins[static_cast<size_t>(DownloadOrigin::SrtPublish)], 2, 120, "strict origin wrong");
    Equal(split.indirect_download_origins[static_cast<size_t>(DownloadOrigin::SrtScalar)], 1, 40, "scalar origin wrong");
    Equal(split.indirect_download_origins[static_cast<size_t>(DownloadOrigin::Other)], 1, 3, "nested origin not restored");
    Equal(split.indirect_download_current_submit, 1, 100, "op16 current submit subset wrong");
    Check(split.readback_lead_submits == 1, "early submit count wrong");
    const auto report = FormatWaitAttribution(split, 1);
    Check(report.find("op16_srt_publish=120/2") != std::string::npos &&
          report.find("op16_current_submit=100/1") != std::string::npos,
          "op16 origin export missing");
    Common::PerfStats::SetPm4Opcode(0x16u);
    {
        Common::PerfStats::ScopedTraceSite branch("branch");
        Add(Site::TimelineWait, 110, {WaitCause::Download, true});
        NoteSrtSlowRead(0x16u, 0x200001000, 4, 9, 10, 10, 2'000'000);
        NoteSrtSlowRead(0x16u, 0x200001000, 4, 11, 12, 12, 3'000'000);
        NoteSrtSlowRead(0x16u, 0x200001000, 4, 11, 12, 12, 999'999);
    }
    {
        Common::PerfStats::ScopedTraceSite args("dispatch-args");
        Add(Site::TimelineWait, 90, {WaitCause::Download});
    }
    Common::PerfStats::SetPm4Opcode(0x35u);
    { Common::PerfStats::ScopedTraceSite desc("desc"); Add(Site::TimelineWait, 70, {WaitCause::Download}); }
    Common::PerfStats::SetPm4Opcode(0x15u);
    { Common::PerfStats::ScopedTraceSite srt("srt"); Add(Site::TimelineWait, 130, {WaitCause::Download}); }
    Add(Site::TimelineWait,150,{WaitCause::WriteFault});
    Common::PerfStats::SetPm4Opcode(0x25u);
    { Common::PerfStats::ScopedTraceSite srt("srt-clean"); Add(Site::TimelineWait, 140, {WaitCause::Download}); }
    Add(Site::TimelineWait,160,{WaitCause::ReadFault});
    const auto sites = TakeWaitAttribution();
    Equal(sites.srt_wait_sites[0x15][static_cast<size_t>(SrtWaitSite::Scalar)],1,130,"direct compute attribution lost");
    Equal(sites.srt_wait_sites[0x25][static_cast<size_t>(SrtWaitSite::CleanScalar)],1,140,"draw attribution lost");
    Equal(sites.write_faults_by_reader[0x15],1,150,"write fault attribution lost");
    Equal(sites.read_faults_by_reader[0x25],1,160,"read fault attribution lost");
    Equal(sites.srt_wait_sites[0x16][static_cast<size_t>(SrtWaitSite::Branch)], 1, 110, "branch split wrong");
    Equal(sites.srt_wait_sites[0x16][static_cast<size_t>(SrtWaitSite::DispatchArgs)], 1, 90, "dispatch args split wrong");
    Equal(sites.srt_wait_sites[0x35][static_cast<size_t>(SrtWaitSite::Descriptor)], 1, 70, "draw descriptor split wrong");
    Equal(sites.srt_slow_reads[0].value, 2, 5'000'000, "slow read aggregation wrong");
    Check(sites.srt_slow_reads[0].exact_writer == 11 && sites.srt_slow_reads[0].page_writer == 12,
          "slow writer tick record wrong");
    const auto detail = FormatWaitAttribution(sites, 1);
    Check(detail.find("op16_site_branch=110/1") != std::string::npos &&
          detail.find("op16_site_dispatch_args=90/1") != std::string::npos &&
          detail.find("op35_site_desc=70/1") != std::string::npos, "site export wrong");
    Common::PerfStats::SetPm4Opcode(0);
    const auto reset = TakeWaitAttribution();
    for (const auto& origin: reset.indirect_download_origins) Equal(origin, 0, 0, "op16 origin did not reset");
    Check(reset.readback_lead_submits == 0, "early submits did not reset");
    for (const auto& op: reset.srt_wait_sites) for (const auto& site: op) Equal(site, 0, 0, "site did not reset");
    for (const auto& read: reset.srt_slow_reads) Equal(read.value, 0, 0, "slow read did not reset");
    for(const auto& read:reset.read_faults_by_reader)Equal(read,0,0,"read fault did not reset");
    for(const auto& write:reset.write_faults_by_reader)Equal(write,0,0,"write fault did not reset");
}
}

int main(int argc, char** argv) {
    const auto mode = argc > 1 ? std::string_view(argv[1]) : std::string_view{};
    const bool disabled = mode == "--disabled";
    const bool scalar = mode == "--scalar-readback";
    const bool details = mode == "--pm4-attribution";
#if defined(_WIN32)
    _putenv_s("KYTY_DS_SCALAR_READBACK", scalar ? "1" : "0");
    _putenv_s("KYTY_UFC6_PERF", "0");
    _putenv_s("KYTY_DS_PERF", disabled ? "0" : "1");
    _putenv_s("KYTY_DS_PM4_ATTRIBUTION", details ? "1" : "0");
#else
    setenv("KYTY_DS_SCALAR_READBACK", scalar ? "1" : "0", 1);
    setenv("KYTY_UFC6_PERF", "0", 1);
    setenv("KYTY_DS_PERF", disabled ? "0" : "1", 1);
    setenv("KYTY_DS_PM4_ATTRIBUTION", details ? "1" : "0", 1);
#endif
    Common::PerfStats::Detail::g_enabled.store(false); // DS telemetry must work independently
    Mapping();
    if (disabled) {
        { Measured measured(Site::TimelineWait); measured.NoteCurrentTickSubmit(); FakeClock::Advance(31); }
        Add(Site::Finish, 99, {WaitCause::GcImage});
        Add(Site::PriorityWait, 77);
        Check(FakeClock::calls == 0, "disabled scope queried the clock");
        Empty(TakeWaitAttribution());
    } else {
        ScopesAndSubsets();
        GcPartition();
        NestedFamilies();
        ConcurrentCounts();
        { // DS opcode attribution must also work with scalar readback OFF.
            DownloadOpcodes();
            {
                ScopedDownloadReader guest(Common::PerfStats::kReaderGuestRead);
                { ScopedDownloadReader nested(0x25); Add(Site::TimelineWait, 12, {WaitCause::Download}); }
                Add(Site::TimelineWait, 20, {WaitCause::Download});
            }
            const auto snap = TakeWaitAttribution();
            Equal(snap.downloads_by_opcode[256], 1, 20, "guest origin lost across nested command");
            Equal(snap.downloads_by_opcode[0x25], 1, 12, "nested command attributed to guest");
        }
    }
    std::printf("ufc_wait_attribution_tests: passed mode=%s\n", disabled ? "disabled" : details ? "pm4-attribution" : "enabled");
}
