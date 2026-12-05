#!/usr/bin/env python3
"""Test exact completed SRT reads with the current production function bodies.

    python3 tests/manual/completed_shader_read_test.py
    python3 tests/manual/completed_shader_read_test.py --output-dir /tmp/completed-read

Needs Python 3, a Linux C++20 compiler and the checkout's fmt headers (or
--fmt-include PATH). No Vulkan driver, Android SDK, captures or private files.
An isolated temporary directory is used unless --output-dir is specified.

The fixture uses real MemoryTracker, RegionManager, PageManager, RangeSet,
MultiLevelPageTable and AddressFold. It extracts the complete production
SetWriteTick, WriterTick, ReadBackInPlace and TryReadShaderBytesBeforePagePublication bodies,
plus the page collector from DownloadBufferMemory. GPU execution, native bytes,
guest backing, protection syscalls, buffer slots and scheduler are modeled.
This proves host decisions/ownership effects, not Vulkan visibility or gameplay
coverage, timing or FPS. Source hashes and results are written to manifest.json.
Preserving dirty ranges may increase ResourceMemo misses until ordinary page
publication. The test does not measure this tradeoff or relax clean/strict reads.

Eight mutations must fail: accepting an incomplete writer, ignoring pending
publication, discarding unpublished dirty bytes, copying before the closed
writer wait, ignoring another writer in a noncoherent atom, ignoring a competing image owner, retaining a stale fill proof after publication, and retaining a stale exact
mirror after publication.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile


CONFIG = """#define KYTY_VERSION "host-test"
#define KYTY_BUILD_REPOSITORY "completed-read-test"
#define KYTY_RELEASE_TAG "host-test"
#define KYTY_FORK_BUILD
#define KYTY_ENDIAN KYTY_ENDIAN_LITTLE
#define KYTY_PLATFORM KYTY_PLATFORM_LINUX
#define KYTY_COMPILER KYTY_COMPILER_GCC
#define KYTY_LINKER KYTY_LINKER_LD
#define KYTY_BUILD KYTY_BUILD_RELEASE
"""


def extract(source, signature, following):
    if source.count(signature) != 1:
        raise ValueError(f"Expected one signature: {signature}")
    start = source.index(signature)
    end = source.index(following, start + len(signature))
    result = source[start:end].strip()
    if not result.endswith("\n}"):
        raise ValueError(f"Function boundary changed: {signature}")
    return result


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError("Mutation boundary changed; review the regression fixture")
    return source.replace(old, new, 1)


def run(args, output):
    repo = Path(__file__).resolve().parents[2]
    cpp = repo / "src/graphics/host_gpu/renderer/cache/bufferCache.cpp"
    source = cpp.read_text(encoding="utf-8")
    memory = repo / "src/kernel/memory.cpp"
    memory_header = memory.with_suffix(".h")
    pipeline = repo / "src/graphics/host_gpu/renderer/pipeline/pipelineCache.cpp"
    header = memory_header.read_text(encoding="utf-8")
    read_mode, = re.findall(r"enum class ShaderResourceRead \{[^{}]+\};", header)
    default_mode, = re.findall(r"ShaderResourceRead read = (ShaderResourceRead::\w+)", header)
    resource_reader = extract(memory.read_text(encoding="utf-8"),
                              "bool TryReadShaderResourceBacking(",
                              "\nbool TryReadCleanShaderResourceBacking(")
    # Compile the real dispatch guard with the same cache body below. Other
    # ownership decisions and legacy publication are exercised by the fixture.
    dispatch, = re.findall(
        r"if \(read_mode[^;{}]+TryReadShaderBytesBeforePagePublication[^;{}]+;",
        resource_reader)
    pipeline_source = pipeline.read_text(encoding="utf-8")
    reader = extract(pipeline_source, "bool ReadShaderScalarMemory(", "\n// A clean VkBuffer")
    scalar_policy = "ShaderResourceRead::OrdinaryScalar"
    if reader.count(scalar_policy) != 1 or pipeline_source.count(scalar_policy) != 1:
        raise ValueError("Only the ordinary scalar reader should opt in")
    boundaries = {
        # Use the production policy and implementation in both writer modes.
        "ExactWriterTicksEnabled": ("bool ExactWriterTicksEnabled()", "\n} // namespace"),
        "SetWriteTick": ("void BufferCache::SetWriteTick", "\nuint64_t BufferCache::WriterTick"),
        "WriterTick": ("uint64_t BufferCache::WriterTick", "\nnamespace {\n\n// VK_EXT_device_fault"),
        "ReadBackInPlace": (
            "Common::PerfStats::ReadbackMode\nBufferCache::ReadBackInPlace",
            "\nbool BufferCache::ShaderWriteRetickEnabled"),
        "TryReadShaderBytesBeforePagePublication": (
            "bool BufferCache::TryReadShaderBytesBeforePagePublication",
            "\nstd::shared_ptr<const NativeSrtSnapshot> BufferCache::CaptureNativeShaderTable"),
        "CaptureNativeShaderTable": (
            "std::shared_ptr<const NativeSrtSnapshot> BufferCache::CaptureNativeShaderTable",
            "\nBuffer* BufferCache::NativeSrtWordSource"),
    }
    parts = {name: extract(source, *boundary) for name, boundary in boundaries.items()}
    download = extract(source, "bool BufferCache::DownloadBufferMemory",
                       "\nCommon::PerfStats::ReadbackMode\nBufferCache::ReadBackInPlace")
    prefix = download[download.index("{") + 1:download.index("\n\tif (copies.empty())")]
    collector = ("std::vector<vk::BufferCopy> Harness::CollectPage(uint64_t vaddr,uint64_t size) {"
                 + prefix + "\nreturn copies;\n}")
    route = (
        f"{read_mode}\n"
        f"bool FastReadForKernel(Harness& buffers, uint64_t vaddr, void* data, uint64_t size,"
        f" ShaderResourceRead read_mode = {default_mode}) {{\n"
        f"{dispatch}\nreturn false;\n}}"
    )
    extracted = "\n\n".join(body.replace("BufferCache::", "Harness::")
                             for body in parts.values()) + "\n\n" + collector + route + "\n"
    output.mkdir(parents=True, exist_ok=True)
    (output / "cmake_config.h").write_text(CONFIG, encoding="utf-8")
    fixture = Path(__file__).with_name("completed_shader_read_fixture.cpp")
    fmt = Path(args.fmt_include).resolve() if args.fmt_include else repo / "3rdparty/fmt/include"
    if not (fmt / "fmt/format.h").is_file():
        raise FileNotFoundError("fmt headers unavailable: initialize 3rdparty/fmt or pass --fmt-include")
    units = [repo / "src/graphics/host_gpu/memoryTracker.cpp",
             repo / "src/graphics/host_gpu/pageManager.cpp"]
    compiler = shlex.split(args.cxx)
    command = compiler + ["-std=c++20", "-O2", "-pthread", "-DFMT_HEADER_ONLY", "-Wall", "-Wextra",
                          "-I" + str(repo / "src"), "-I" + str(output), "-I" + str(fmt),
                          str(fixture), *(str(unit) for unit in units)]
    variants = {
        "production": extracted,
        "incomplete_writer": replace_once(
            extracted, "const bool wait_for_writer = wait_tick > known;",
            "const bool wait_for_writer = false;"),
        "pending_publication": replace_once(
            extracted,
            "if (m_scheduler.HasOutstandingPriorityOperations() ||\n\t    HasPendingBackingPublication(vaddr, size)) return false;",
            "if (false) return false;"),
        "lost_dirty_bytes": replace_once(
            extracted, "std::memcpy(data, view.data() + offset, static_cast<size_t>(size));",
            "std::memcpy(data, view.data() + offset, static_cast<size_t>(size));\n"
            "\tm_gpu_modified_ranges.Subtract(vaddr, size);"),
        "skip_exact_wait": replace_once(
            extracted, "m_scheduler.Wait(wait_tick);\n\t\tUfcPerf::NoteFastPath",
            "UfcPerf::NoteFastPath"),
        "ignore_atom_writers": replace_once(
            extracted, "const auto wait_tick = buffer.IsCoherent() ? writer :\n"
                       "\t    WriterTick(buffer.CpuAddress() + invalidate_begin, buffer.CpuAddress() + invalidate_end);",
            "const auto wait_tick = writer;"),
        "stale_color_fill_proof": replace_once(
            extracted, "if(m_color_metadata_fills.active)m_color_metadata_fills.Invalidate(address,bytes);",
            "/* unsafe mutation: retain stale fill proof */"),
        "stale_exact_mirror": replace_once(
            extracted, "m_exact_producer_reads.RetireMirrors(address,bytes);",
            "/* unsafe mutation: retain stale exact mirror */"),
        "ignore_native_image_owner": replace_once(
            extracted, "m_texture_cache.HasCachedImageOverlap(address, size)) return {};", "false) return {};"),
    }
    results = {}
    controls = 0
    for name, body in variants.items():
        (output / "production-extract.inc").write_text(body, encoding="utf-8")
        binary = output / name
        with (output / (name + "-compile.log")).open("w") as log:
            compiled = subprocess.run(command + ["-o", str(binary)], stdout=log,
                                      stderr=subprocess.STDOUT, timeout=120)
        if compiled.returncode:
            compile_log = output / (name + "-compile.log")
            print(compile_log.read_text(encoding="utf-8", errors="replace"), flush=True)
            raise RuntimeError(f"Compile failed: {compile_log}")
        if name == "production":
            argv_cases = [[], ["--disabled"], ["--other-title"], ["--submitted-writer"], ["--noncoherent"], ["--native-srt"], ["--scalar-consumer"]]
        elif name == "skip_exact_wait":
            argv_cases = [["--submitted-writer"]]
        elif name == "ignore_atom_writers":
            argv_cases = [["--noncoherent"]]
        elif name == "ignore_native_image_owner":
            argv_cases = [["--native-srt"]]
        else:
            argv_cases = [[]]
        rows = []
        (output / (name + "-results.log")).write_text("", encoding="utf-8")
        for exact_writer_ticks in ("0", "1"):
            env = dict(os.environ, KYTY_DS_PM4_EXACT_WRITER_TICKS=exact_writer_ticks)
            for argv in argv_cases:
                completed = subprocess.run([str(binary), *argv], capture_output=True,
                                           text=True, timeout=60, env=env)
                rows.append({"argv": argv, "exact_writer_ticks": exact_writer_ticks,
                             "returncode": completed.returncode})
                with (output / (name + "-results.log")).open("a") as log:
                    log.write(f"writer_ticks={exact_writer_ticks} argv={argv}\n")
                    log.write(completed.stdout + completed.stderr)
                if (name == "production") != (completed.returncode == 0):
                    raise RuntimeError(f"Unexpected result for {name}, writer_ticks={exact_writer_ticks}: {completed.stdout}{completed.stderr}")
                if name == "production":
                    for line in completed.stdout.splitlines():
                        if not line.startswith('{"case":'):
                            continue
                        if json.loads(line).get("status") != "pass":
                            raise RuntimeError("A production control did not pass")
                        controls += 1
        results[name] = rows
        print(name + ": " + ("PASS" if name == "production" else "rejected as required"), flush=True)
    # Leave the exact production body available when an output directory is kept.
    (output / "production-extract.inc").write_text(extracted, encoding="utf-8")
    if controls != 130:
        raise RuntimeError(f"Expected 65 production controls per writer mode (130 total), observed {controls}")
    sources = [cpp, memory, memory_header, pipeline, fixture, Path(__file__).resolve(), *units, repo / "src/graphics/host_gpu/memoryTracker.h",
               repo / "src/graphics/host_gpu/pageManager.h", repo / "src/graphics/host_gpu/regionManager.h",
               repo / "src/graphics/host_gpu/rangeSet.h", repo / "src/kernel/addressFold.h",
               repo / "src/graphics/host_gpu/renderer/cache/multiLevelPageTable.h",
               repo / "src/graphics/host_gpu/renderer/ExactWriterTickMap.h",
               repo / "src/graphics/host_gpu/renderer/cache/ColorMetadataFillProof.h",
               repo / "src/graphics/host_gpu/renderer/ExactSmallProducerRead.h",
               repo / "src/graphics/host_gpu/renderer/ExactProducerMirror.h"]
    manifest = {
        "status": "pass", "command": command, "passed_controls": controls,
        "source_sha256": {str(path.relative_to(repo)): hashlib.sha256(path.read_bytes()).hexdigest()
                          for path in sources},
        "extracted_sha256": {name: hashlib.sha256(body.encode()).hexdigest() for name, body in parts.items()},
        "collector_sha256": hashlib.sha256(prefix.encode()).hexdigest(),
        "cases": results,
        "scope": "Production host control flow with real tracker/index/folding. GPU, scheduler, native/backing/protection modeled. No device timing or gameplay coverage.",
    }
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"{controls} controls passed; {2 * (len(variants) - 1)} unsafe mutation/mode cases rejected.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    parser.add_argument("--fmt-include")
    parser.add_argument("--output-dir", type=Path)
    args = parser.parse_args()
    if args.output_dir:
        run(args, args.output_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="completed-shader-read-") as folder:
            run(args, Path(folder))


if __name__ == "__main__":
    main()
