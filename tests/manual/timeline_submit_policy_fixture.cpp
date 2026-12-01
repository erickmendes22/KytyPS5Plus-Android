#include <algorithm>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <queue>
#include <stop_token>
#include <string_view>
#include <vector>

void Check(bool passed, const char* message) {
    if (!passed) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

namespace UfcPerf {
unsigned inline_submits = 0, queued_submits = 0;
unsigned tracker_waits = 0;
enum class Site { TrackerQuery };
struct Scoped { explicit Scoped(Site) {} };
void NoteWaitSubmit(bool direct) {
    ++(direct ? inline_submits : queued_submits);
}
void NoteTrackerWait() { ++tracker_waits; }
}

struct CommandScheduler {
    struct PendingSubmit { uint64_t tick; };
    struct Worker { bool joinable() const { return running; } bool running = true; } m_submit_thread;
    std::mutex m_submit_mutex;
    struct Wake { void notify_one() { ++count; } unsigned count = 0; } m_submit_available;
    std::queue<PendingSubmit> m_submit_queue;
    bool m_submit_active = false;
    uint64_t active_tick = 0;
    std::vector<uint64_t> submitted;
    unsigned drains = 0;

    uint32_t m_work_since_submit = 0;
    bool m_protect_render_pass = false;
    struct Command {
        bool IsInvalid() const { return invalid; }
        bool IsRendering() const { return rendering; }
        bool invalid = false, rendering = false;
    } m_command;
    struct Timeline {
        uint64_t KnownGpuTick() const { return known; }
        uint64_t CurrentTick() const { return current; }
        uint64_t known = 0, current = 1;
    } m_master;

    bool m_inline_wait_submit = false;
    CommandScheduler() {
#include "submit_option.inc"
    }

    void SubmitPending(const PendingSubmit& pending, bool external_semaphores, bool wait_immediately);
    void QueueSubmit(const PendingSubmit& pending) {
        Check(submitted.empty() || submitted.back() < pending.tick, "out-of-order submit");
        submitted.push_back(pending.tick);
    }
    void DrainSubmitThread() {
        ++drains;
        if (m_submit_active) {
            QueueSubmit({active_tick});
            m_submit_active = false;
        }
        while (!m_submit_queue.empty()) {
            QueueSubmit(m_submit_queue.front());
            m_submit_queue.pop();
        }
    }

#include "starved.inc"
};

#include "submit.inc"
#include "idle.inc"

void CheckRouting(bool enabled) {
    for (bool worker: {false, true}) {
        for (bool external: {false, true}) {
            for (bool immediate: {false, true}) {
                for (unsigned backlog = 0; backlog < (worker ? 4u : 1u); ++backlog) {
                    CommandScheduler scheduler;
                    scheduler.m_submit_thread.running = worker;
                    if (backlog & 1u) {
                        scheduler.m_submit_active = true;
                        scheduler.active_tick = 1;
                    }
                    if (backlog & 2u) scheduler.m_submit_queue.push({2});

                    UfcPerf::inline_submits = UfcPerf::queued_submits = 0;
                    scheduler.SubmitPending({3}, external, immediate);
                    const bool eligible = worker && !external && immediate && enabled;
                    const bool direct = eligible && backlog == 0;
                    const bool queued = worker && !external && !direct;
                    Check(scheduler.m_submit_available.count == queued, "wrong worker notification");
                    Check(scheduler.drains == (!worker || external), "wrong drain decision");
                    Check(UfcPerf::inline_submits == direct && UfcPerf::queued_submits == (eligible && queued),
                          "wrong route telemetry");
                    if (queued) {
                        Check(scheduler.submitted.empty(), "worker bypassed with queued or active work");
                        Check(scheduler.m_submit_queue.back().tick == 3, "submit not appended");
                        scheduler.DrainSubmitThread();
                    }
                    std::vector<uint64_t> expected;
                    if (backlog & 1u) expected.push_back(1);
                    if (backlog & 2u) expected.push_back(2);
                    expected.push_back(3);
                    Check(scheduler.submitted == expected, "missing or reordered tick");
                }
            }
        }
    }
    std::printf("PASS: 20 submit routes (inline flag %d)\n", enabled);
}

namespace vk {
enum class Result { eSuccess, eTimeout, eErrorDeviceLost };
struct SemaphoreWaitInfo { unsigned semaphoreCount; int* pSemaphores; const uint64_t* pValues; };
}

void CheckGpuResult(const char*, vk::Result result) {
    if (result != vk::Result::eSuccess) throw result;
}
void GpuFatal(const char* operation, vk::Result result) { CheckGpuResult(operation, result); }

constexpr uint64_t kTrackerWaitNs = 100'000'000;
struct Device {
    uint64_t total = 64, group = 8, gpu_tick = 0;
    unsigned waits = 0, queries = 0;
    bool timeout = false, fail_query = false;
    vk::Result waitSemaphores(const vk::SemaphoreWaitInfo* info, uint64_t timeout_ns) {
        Check(info->semaphoreCount == 1 && timeout_ns == kTrackerWaitNs, "invalid wait");
        ++waits;
        if (timeout && waits == 1) return vk::Result::eTimeout;
        const auto target = *info->pValues;
        gpu_tick = std::max(gpu_tick, std::min(total, (target + group - 1) / group * group));
        return vk::Result::eSuccess;
    }
    vk::Result getSemaphoreCounterValue(int, uint64_t* result) {
        ++queries;
        if (fail_query) return vk::Result::eErrorDeviceLost;
        *result = gpu_tick;
        return vk::Result::eSuccess;
    }
};

struct MasterSemaphore {
    struct Graphics { Device device; } m_graphics;
    int m_semaphore = 0;
    std::mutex m_submitted_mutex;
    std::condition_variable m_submitted_cv;
    std::stop_source done;
    uint64_t known = 0;
    bool one_submitted = false;
    uint64_t KnownGpuTick() const { return known; }
    uint64_t SubmittedTick() const {
        const auto total = m_graphics.device.total;
        return one_submitted ? std::min(total, known + 1) : total;
    }
    void Advance(uint64_t tick) {
        Check(tick <= m_graphics.device.gpu_tick, "published uncompleted GPU work");
        known = std::max(known, tick);
        if (known == m_graphics.device.total) done.request_stop();
    }
    void TrackerThread(const std::stop_token&);
    void Run() {
        UfcPerf::tracker_waits = 0;
        TrackerThread(done.get_token());
        Check(known == m_graphics.device.total && UfcPerf::tracker_waits == m_graphics.device.waits,
              "missing completion or wait sample");
    }
};

#include "tracker.inc"

void CheckTracker(bool enabled) {
    MasterSemaphore bursts;
    bursts.Run();
    const auto& device = bursts.m_graphics.device;
    Check(device.waits == (enabled ? 8u : 64u), "completed ticks not coalesced as expected");
    Check(device.queries == (enabled ? 8u : 0u), "unexpected probes in completed bursts");

    MasterSemaphore serial_gpu;
    serial_gpu.m_graphics.device = {1024, 1};
    serial_gpu.Run();
    const auto& serial = serial_gpu.m_graphics.device;
    Check(serial.waits == 1024, "tracker skipped unfinished ticks");
    Check(serial.queries <= (enabled ? 40u : 0u), "probe backoff did not limit driver calls");

    MasterSemaphore shallow;
    shallow.one_submitted = true;
    shallow.m_graphics.device = {8, 1};
    shallow.m_graphics.device.timeout = true;
    shallow.Run();
    Check(shallow.m_graphics.device.waits == 9 && shallow.m_graphics.device.queries == 0,
          "timeout was not retried or one-ahead queue was probed");

    if (enabled) {
        MasterSemaphore lost;
        lost.m_graphics.device.fail_query = true;
        try {
            lost.Run();
            Check(false, "device loss was ignored");
        } catch (vk::Result result) {
            Check(result == vk::Result::eErrorDeviceLost && lost.known == 1,
                  "failed query changed completion or error code");
        }
    }
    std::printf("PASS: tracker flag %d, burst %u waits/%u queries, serial %u waits/%u queries\n",
                enabled, device.waits, device.queries, serial.waits, serial.queries);
}

void CheckIdle(uint32_t expected) {
    const auto min = IdleMinWorkDefault();
    Check(min == expected, "invalid idle threshold or legacy fallback");
    CommandScheduler scheduler;
    scheduler.m_protect_render_pass = min >= 32u;
    scheduler.m_work_since_submit = min - 1;
    Check(!scheduler.GpuStarved(min), "submitted below threshold");
    scheduler.m_work_since_submit = min;
    Check(scheduler.GpuStarved(min), "starved idle queue was not fed");
    scheduler.m_master.current = 2;
    Check(!scheduler.GpuStarved(min), "submitted with pending GPU work");
    scheduler.m_master.current = 1;
    scheduler.m_command.invalid = true;
    Check(!scheduler.GpuStarved(min), "submitted invalid commands");
    scheduler.m_command.invalid = false;
    scheduler.m_command.rendering = true;
    scheduler.m_work_since_submit = min * 4 - 1;
    Check(scheduler.GpuStarved(min) == !scheduler.m_protect_render_pass, "interrupted protected render pass");
    scheduler.m_work_since_submit = min * 4;
    Check(scheduler.GpuStarved(min), "rendering could starve indefinitely");
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const std::string_view mode(argv[1]);
    const auto value = std::strtoul(argv[2], nullptr, 10);
    if (mode == "routing") CheckRouting(value == 1);
    else if (mode == "tracker") CheckTracker(value == 1);
    else if (mode == "idle") CheckIdle(static_cast<uint32_t>(value));
    else return 2;
}
