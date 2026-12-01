#!/usr/bin/env python3
"""Compile the scheduler, tracker and idle policy bodies against a fake driver."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile


def between(source, first, following):
    start = source.index(first)
    return source[start:source.index(following, start + len(first))]


def main():
    here = Path(__file__).resolve().parent
    renderer = here.parents[1] / "src/graphics/host_gpu/renderer"
    scheduler = (renderer / "commandScheduler.cpp").read_text()
    header = (renderer / "commandScheduler.h").read_text()
    tracker = (renderer / "masterSemaphore.cpp").read_text()
    stats = (renderer / "submitStats.cpp").read_text()
    wiring = (
        ("uint64_t CommandScheduler::Submit(", "uint64_t CommandScheduler::SubmitInternal(",
         "return SubmitInternal(submit, false);"),
        ("void CommandScheduler::FlushAndWait()", "void CommandScheduler::Finish()",
         "SubmitInternal({}, true);"),
        ("void CommandScheduler::Finish()", "void CommandScheduler::Wait(",
         "SubmitInternal({}, true);"),
        ("void CommandScheduler::Wait(", "const auto submitted_tick",
         "tick == CurrentTick()"),
    )
    for first, following, expected in wiring:
        if expected not in between(scheduler, first, following):
            raise AssertionError(f"unexpected submit routing in {first}")
    if "const auto submitted_tick = SubmitInternal({}, true);" not in scheduler:
        raise AssertionError("current-tick wait does not request immediate submission")

    with tempfile.TemporaryDirectory() as temp:
        temp = Path(temp)
        (temp / "submit.inc").write_text(between(
            scheduler, "void CommandScheduler::SubmitPending(", "void CommandScheduler::QueueSubmit("))
        (temp / "submit_option.inc").write_text(between(
            scheduler, "const char* inline_wait =", "m_host_visible_writes ="))
        (temp / "starved.inc").write_text(between(
            header, "[[nodiscard]] bool GpuStarved(", "[[nodiscard]] static bool InDeferredOperation("))
        (temp / "tracker.inc").write_text(between(
            tracker, "void MasterSemaphore::TrackerThread(", "} // namespace Libs::Graphics"))
        (temp / "idle.inc").write_text(between(
            stats, "uint32_t IdleMinWorkDefault()", "\nuint32_t IdleMinWork()"))

        binary = temp / "policy"
        subprocess.run([
            *shlex.split(os.environ.get("CXX", "c++")), "-std=c++20", "-O2", "-pthread",
            "-Wall", "-Wextra", "-Werror", "-I", str(temp),
            str(here / "timeline_submit_policy_fixture.cpp"), "-o", str(binary),
        ], check=True)

        flags = ("KYTY_DS_INLINE_WAIT_SUBMIT", "KYTY_DS_TIMELINE_CATCHUP",
                 "KYTY_DS_IDLE_MIN", "KYTY_DS_IDLE_MIN32")
        clean = {name: value for name, value in os.environ.items() if name not in flags}
        for value in ("0", "1", "10"):
            subprocess.run([binary, "routing", str(int(value == "1"))],
                           env={**clean, flags[0]: value}, check=True, timeout=10)
            subprocess.run([binary, "tracker", str(int(value == "1"))],
                           env={**clean, flags[1]: value}, check=True, timeout=10)
        for threshold in ("16", "32", "128", "8192"):
            subprocess.run([binary, "idle", threshold],
                           env={**clean, flags[2]: threshold, flags[3]: "1"}, check=True, timeout=10)
        for invalid in ("", "15", "8193", "128x", "-16", "+128", " 128", "4294967296"):
            subprocess.run([binary, "idle", "32"],
                           env={**clean, flags[2]: invalid, flags[3]: "1"}, check=True, timeout=10)
        subprocess.run([binary, "idle", "16"], env=clean, check=True, timeout=10)
        print("PASS: 13 idle threshold configurations and render-pass gating")


if __name__ == "__main__":
    main()
