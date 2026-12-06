#!/usr/bin/env python3
"""Check the production readiness/stream wait bodies with a fake timeline.

Run from any directory:
    python3 tests/manual/scheduler_readiness_test.py [--cxx g++]

Only Python's standard library and a C++20 compiler are required. The test reads
the current C++ function bodies from this checkout; it does not duplicate their
implementation in a fixture. Explicit source boundaries fail closed if those
functions are moved or renamed. Temporary C++ sources/binaries are removed.

The fake driver supplies completion observations and records queries, waits,
submits, and priority publication. Tests cover ring watch state and queued or
active backing writes. Mutants disable individual checks in temporary source.
The test does not execute Vulkan or measure gameplay.
"""

import argparse
import os
from pathlib import Path
import shlex
import subprocess
import tempfile


PREFIX = r"""
#include "kernel/addressFold.h"
#include "graphics/host_gpu/renderer/priorityBackingWrite.h"
namespace PriorityBackingWrite = Libs::Graphics::PriorityBackingWrite;
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <queue>
#include <semaphore>
#include <thread>
#include <vector>

void Check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

namespace Common::PerfStats {
enum class Wait { SemStreamBuffer, SemPriority };
struct ScopedWaitSite { explicit ScopedWaitSite(Wait) {} };
}
namespace Common { template<class T> using UniqueFunction = std::function<T()>; }
#define EXIT_IF(condition) Check(!(condition), #condition)

struct FakeMaster {
    uint64_t known = 0, current = 1, actual = 0;
    unsigned queries = 0;
    bool IsFree(uint64_t tick) const { return known >= tick; }
    uint64_t CurrentTick() const { return current; }
    void Wait(uint64_t) const {}
    void Refresh() {
        ++queries;
        known = std::max(known, actual);
    }
};

struct Event {
    char kind;
    uint64_t tick;
    bool operator==(const Event&) const = default;
};

class CommandScheduler {
public:
    FakeMaster m_master;
    std::vector<Event> events;
    unsigned submissions = 0;
    struct PendingOperation { Common::UniqueFunction<void> callback; uint64_t tick = 0; };
    struct BackingWriteRange { uint64_t begin = 0, end = 0; };
    struct PriorityOperation : PendingOperation { BackingWriteRange backing; };
    enum class OperationState { Open, Closed };
    std::queue<PendingOperation> m_pending_operations;
    std::deque<PriorityOperation> m_priority_operations;
    std::mutex m_operation_mutex;
    std::condition_variable m_operation_available;
    std::atomic<uint64_t> m_priority_outstanding {0};
    bool m_priority_active = false;
    uint64_t m_priority_active_tick = 0;
    BackingWriteRange m_priority_active_backing;
    OperationState m_operation_state = OperationState::Open;

    void DeferOperation(Common::UniqueFunction<void>&&);
    void DeferPriorityOperation(Common::UniqueFunction<void>&&);
    void DeferPriorityNotification(Common::UniqueFunction<void>&&);
    void DeferPriorityBackingWrite(Common::UniqueFunction<void>&&, uint64_t, uint64_t);
    bool HasOutstandingPriorityBackingWrite(uint64_t, uint64_t);
    bool HasPendingPriorityOperations();
    bool HasOutstandingPriorityOperations() const { return m_priority_outstanding.load(std::memory_order_acquire) != 0; }
    void QueueOperation(Common::UniqueFunction<void>&&, std::optional<BackingWriteRange> = std::nullopt);
    void PriorityOperationsThread(std::stop_token);
    void CheckActive() const {}
    uint64_t CurrentTick() const { return m_master.current; }
    void RunOperation(Common::UniqueFunction<void>&& operation) { operation(); }
    bool IsFree(uint64_t tick);  // Definition comes from production source.
    void Wait(uint64_t tick) {
        Check(tick <= m_master.current, "wait requested a future tick");
        if (tick == m_master.current) {
            ++submissions;
            ++m_master.current;
            events.push_back({'S', tick});
        }
        events.push_back({'W', tick});
        // The fake driver completes the requested tick when a wait returns.
        m_master.actual = std::max(m_master.actual, tick);
        m_master.known = std::max(m_master.known, tick);
    }
    void WaitPriorityOperations(uint64_t tick) {
        Check(m_master.IsFree(tick), "priority publication preceded completion");
        events.push_back({'P', tick});
    }
};
static thread_local CommandScheduler* g_deferred_callback_scheduler = nullptr;

enum class MemoryUsage { Upload, Download };
class StreamBuffer {
public:
    struct Watch { uint64_t upper_bound, tick; };
    CommandScheduler scheduler;
    MemoryUsage usage = MemoryUsage::Upload;
    CommandScheduler& Scheduler() { return scheduler; }
    MemoryUsage Usage() const { return usage; }
    bool WaitPendingOperations(const std::vector<Watch>&, std::optional<size_t>,
                               uint64_t, bool, size_t&, uint64_t&);
};
"""


CHECKS = r"""
void CheckPriorityBackingWrites() {
    CommandScheduler scheduler;
    constexpr uint64_t descriptor = 0x20ff0;
    constexpr uint64_t bytes = 16;
    const auto conflicts = [&] { return scheduler.HasOutstandingPriorityBackingWrite(descriptor, bytes); };
    CommandScheduler invalid;
    invalid.DeferPriorityBackingWrite([] {}, UINT64_MAX - 2, 4);
    Check(invalid.HasOutstandingPriorityBackingWrite(descriptor, bytes),
          "invalid publication range failed open");
    std::binary_semaphore notification_entered{0}, notification_complete{0};
    std::binary_semaphore predecessor_entered{0}, predecessor_complete{0};
    std::binary_semaphore overlap_entered{0}, overlap_complete{0};
    scheduler.DeferPriorityNotification([&] {
        notification_entered.release();
        notification_complete.acquire();
    });
    scheduler.DeferPriorityBackingWrite([&] {
        predecessor_entered.release();
        predecessor_complete.acquire();
    }, descriptor - 8, 8);
    scheduler.DeferPriorityBackingWrite([] {}, descriptor + bytes, 4);
    Check(!conflicts(), "unrelated queued publications blocked the descriptor");
    std::jthread worker([&](std::stop_token stop) { scheduler.PriorityOperationsThread(stop); });
    notification_entered.acquire();
    Check(scheduler.HasOutstandingPriorityOperations() && !conflicts(),
          "active notification blocked the descriptor");

    scheduler.DeferPriorityBackingWrite([&] {
        overlap_entered.release();
        overlap_complete.acquire();
    }, Kernel::AddressFold::kFoldSize + descriptor + bytes - 1, 1);
    Check(conflicts(), "queued folded last-byte overlap was missed");
    notification_complete.release();
    predecessor_entered.acquire();
    Check(!scheduler.HasOutstandingPriorityBackingWrite(descriptor + bytes + 4, 4),
          "adjacent query was treated as overlap");
    predecessor_complete.release();
    overlap_entered.acquire();
    Check(conflicts(), "active backing write was missed");
    scheduler.DeferPriorityOperation([] {});
    Check(scheduler.HasOutstandingPriorityBackingWrite(0x1000, 4),
          "unknown priority write failed open");
    overlap_complete.release();
    {
        std::unique_lock lock(scheduler.m_operation_mutex);
        scheduler.m_operation_available.wait(lock, [&] { return !scheduler.HasOutstandingPriorityOperations(); });
    }
    Check(!conflicts() && scheduler.events.empty() && scheduler.submissions == 0,
          "finished publication lingered or the query changed GPU work");
    {
        std::lock_guard lock(scheduler.m_operation_mutex);
        worker.request_stop();
    }
    scheduler.m_operation_available.notify_all();
    std::puts("PASS: queued and active notifications, disjoint and folded overlapping writes, and unknown publications");
}

int main() {
    unsigned cases = 0;
    // Independent completion oracle: actual >= target. Only reachable states
    // are generated (known <= actual < current); future/open ticks cannot finish.
    for (uint64_t current = 1; current < 33; ++current)
        for (uint64_t actual = 0; actual < current; ++actual)
            for (uint64_t known = 0; known <= actual; ++known)
                for (uint64_t target = 0; target <= current + 1; ++target) {
                    CommandScheduler s;
                    s.m_master = {known, current, actual, 0};
                    Check(s.IsFree(target) == (actual >= target),
                          "readiness disagreed with actual completion");
                    if (target >= current) {
                        Check(s.m_master.queries == 0 && s.m_master.known == known,
                              "unsubmitted readiness polled the driver");
                    } else if (target <= known) {
                        Check(s.m_master.queries == 0,
                              "known completion polled the driver");
                    } else {
                        Check(s.m_master.queries == 1 && s.m_master.known == actual,
                              "submitted readiness did not refresh stale progress");
                    }
                    Check(s.submissions == 0 && s.events.empty() &&
                              s.m_master.current == current,
                          "readiness changed submission or wait state");
                    ++cases;
                }

    // 1. Nonblocking open watch: refuse without polling, submitting, or mutating
    // the reservation cursor/bound, even when an older tick completed unnoticed.
    {
        StreamBuffer s;
        s.scheduler.m_master = {3, 5, 4, 0};
        const std::vector<StreamBuffer::Watch> watches{{16, 5}};
        size_t cursor = 0;
        uint64_t bound = 0;
        Check(!s.WaitPendingOperations(watches, 1, 8, false, cursor, bound),
              "nonblocking open watch was accepted");
        Check(cursor == 0 && bound == 0 && s.scheduler.events.empty() &&
                  s.scheduler.submissions == 0 &&
                  s.scheduler.m_master.current == 5 &&
                  s.scheduler.m_master.queries == 0,
              "nonblocking refusal changed state or queried the driver");
    }
    // 2. Blocking open watch: Wait must perform one implicit submit and complete
    // it before the production function advances the ring watch.
    {
        StreamBuffer s;
        s.scheduler.m_master = {3, 5, 4, 0};
        const std::vector<StreamBuffer::Watch> watches{{16, 5}};
        size_t cursor = 0;
        uint64_t bound = 0;
        Check(s.WaitPendingOperations(watches, 1, 8, true, cursor, bound),
              "blocking open watch was refused");
        Check(cursor == 1 && bound == 16 && s.scheduler.submissions == 1 &&
                  s.scheduler.m_master.current == 6 &&
                  s.scheduler.m_master.known == 5 &&
                  s.scheduler.m_master.queries == 0 &&
                  s.scheduler.events == std::vector<Event>{{'S', 5}, {'W', 5}},
              "blocking open watch lost its submit/wait boundary");
    }
    // 3. Nonblocking submitted watch: actual completion must be discovered when
    // known progress is stale, without introducing a submission.
    {
        StreamBuffer s;
        s.scheduler.m_master = {3, 6, 5, 0};
        const std::vector<StreamBuffer::Watch> watches{{16, 5}};
        size_t cursor = 0;
        uint64_t bound = 0;
        Check(s.WaitPendingOperations(watches, 1, 8, false, cursor, bound),
              "completed submitted watch was refused");
        Check(cursor == 1 && bound == 16 && s.scheduler.submissions == 0 &&
                  s.scheduler.m_master.queries == 1 &&
                  s.scheduler.events == std::vector<Event>{{'W', 5}},
              "submitted watch lost its completion check");
    }
    // 4. Blocking download watches: a separate readiness query is unnecessary;
    // each explicit wait and its priority publication must retain their order.
    {
        StreamBuffer s;
        s.scheduler.m_master = {3, 6, 3, 0};
        s.usage = MemoryUsage::Download;
        const std::vector<StreamBuffer::Watch> watches{{16, 4}, {32, 5}};
        size_t cursor = 0;
        uint64_t bound = 0;
        Check(s.WaitPendingOperations(watches, 2, 24, true, cursor, bound),
              "blocking download watches were refused");
        Check(s.scheduler.m_master.queries == 0,
              "blocking watch performed a redundant readiness query");
        Check(cursor == 2 && bound == 32 && s.scheduler.submissions == 0 &&
                  s.scheduler.events ==
                      std::vector<Event>{{'W', 4}, {'P', 4}, {'W', 5}, {'P', 5}},
              "download watch advanced without ordered waits/publication");
    }
    CheckPriorityBackingWrites();
    std::printf("PASS: %u reachable timeline states and 4 stream scenarios\n", cases);
}
"""


def extract_function(path, signature, following):
    """Use exact adjacent function/namespace boundaries, never a copied body."""
    source = path.read_text(encoding="utf-8")
    if source.count(signature) != 1:
        raise ValueError(f"Expected one function signature in {path}: {signature}")
    start = source.index(signature)
    if source[start:].count(following) != 1:
        raise ValueError(f"Expected one following boundary in {path}: {following}")
    end = source.index(following, start)
    function = source[start:end].strip()
    if not function.endswith("\n}"):
        raise ValueError(f"Unexpected function closing boundary in {path}")
    return function


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError("Negative-control source pattern changed; review this test")
    return source.replace(old, new, 1)


def compile_and_run(folder, name, source, compiler, repo):
    cpp = folder / f"{name}.cpp"
    executable = folder / name
    cpp.write_text(source, encoding="utf-8")
    command = compiler + ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread", "-I", str(repo / "src"),
                          str(cpp), "-o", str(executable)]
    compiled = subprocess.run(command, capture_output=True, text=True, timeout=60)
    if compiled.returncode:
        raise RuntimeError(f"Compilation failed for {name}:\n{compiled.stdout}{compiled.stderr}")
    return subprocess.run([str(executable)], capture_output=True, text=True, timeout=15)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"),
                        help="C++ compiler command (default: CXX or c++)")
    args = parser.parse_args()
    compiler = shlex.split(args.cxx)
    if not compiler:
        parser.error("--cxx must name a compiler")
    repo = Path(__file__).resolve().parents[2]
    scheduler_path = repo / "src/graphics/host_gpu/renderer/commandScheduler.cpp"
    scheduler = extract_function(
        scheduler_path,
        "bool CommandScheduler::IsFree(uint64_t tick)",
        "\nvoid CommandScheduler::CheckActive() const")
    stream = extract_function(
        repo / "src/graphics/host_gpu/renderer/cache/streamBuffer.cpp",
        "bool StreamBuffer::WaitPendingOperations(",
        "\n} // namespace Libs::Graphics")
    queue = extract_function(scheduler_path, "void CommandScheduler::DeferOperation(",
                             "\nvoid CommandScheduler::DrainPriorityOperations()")
    source = "\n".join((PREFIX, scheduler, stream, queue, CHECKS))
    no_guard = replace_once(
        source,
        "\tif (tick >= m_master.CurrentTick()) {\n\t\treturn false;\n\t}\n", "")
    no_short_circuit = replace_once(
        source, "if (!allow_wait && !Scheduler().IsFree(watch.tick))",
        "if (!Scheduler().IsFree(watch.tick) && !allow_wait)")
    controls = [
        ("without_open_tick_guard", no_guard,
         "FAIL: unsubmitted readiness polled the driver"),
        ("without_short_circuit", no_short_circuit,
         "FAIL: blocking watch performed a redundant readiness query"),
        ("without_active_publication", replace_once(source,
         "return (m_priority_active && overlaps(m_priority_active_backing)) ||", "return"),
         "FAIL: active backing write was missed"),
    ]
    with tempfile.TemporaryDirectory(prefix="kyty_scheduler_readiness_") as directory:
        folder = Path(directory)
        result = compile_and_run(folder, "production", source, compiler, repo)
        if result.returncode:
            raise RuntimeError(f"Production bodies failed:\n{result.stdout}{result.stderr}")
        print(result.stdout.strip())
        for name, mutation, expected_failure in controls:
            result = compile_and_run(folder, name, mutation, compiler, repo)
            if result.returncode != 1 or expected_failure not in result.stderr:
                raise RuntimeError(f"Negative control {name} did not fail as expected:\n"
                                   f"exit={result.returncode}\n{result.stdout}{result.stderr}")
            print(f"PASS: negative control {name} rejected at the expected check")
    print("Scope: extracted production control flow with fake completion; no Vulkan/GPU/gameplay validation.")


if __name__ == "__main__":
    main()
