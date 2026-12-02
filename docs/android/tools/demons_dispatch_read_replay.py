#!/usr/bin/env python3
"""Check the 0x15 SRT witness in an Android diagnostics ZIP."""

import argparse
import ctypes
import ctypes.util
import json
from pathlib import Path
from zipfile import ZipFile


SHADER = "7cbb6b7bf8165d80"
ADDRESS = 0x20ED7FF50
LOG = "logs/session.log"
MAX_LOG_BYTES = 16 * 1024 * 1024  # Diagnostics.kt


def dispatch_descriptors(archive, reads):
    if LOG not in archive.namelist() or archive.getinfo(LOG).file_size > MAX_LOG_BYTES:
        return []
    by_version = {(r["writer_tick"], r["reader_tick"]): r for r in reads}
    descriptors = []
    producers = {}
    for line in archive.read(LOG).decode("utf-8", "replace").splitlines():
        tag, _, payload = line.partition(" ")
        if tag not in {"[DS_SRT_DISPATCH_DESCRIPTOR]", "[DS_SRT_DISPATCH_PRODUCER]"}:
            continue
        fields = dict(field.split("=", 1) for field in payload.split() if "=" in field)
        version = (fields.get("writer_tick"), fields.get("reader_tick"))
        if tag == "[DS_SRT_DISPATCH_PRODUCER]":
            if fields.get("shader") == SHADER and all(version):
                producers[(*version, fields.get("submit"))] = fields
            continue
        read = by_version.get(version)
        raw = fields.get("raw", "").split(",")
        if (
            fields.get("shader") != SHADER or read is None or read.get("read_ok") != "true"
            or len(raw) != 4 or raw[0] != read.get("word")
        ):
            continue
        authority = (
            fields.get("covered") == "true" and fields.get("ambiguous") == "false"
            and fields.get("candidate") == read.get("candidate") == "22e0328668b00aa3"
            and fields.get("candidate_tick") == read.get("candidate_tick") == version[0]
        )
        descriptors.append(dict(fields, has_writer_coverage=authority))
    for entry in descriptors:
        producer = producers.get((entry["writer_tick"], entry["reader_tick"], entry.get("submit")))
        if entry["has_writer_coverage"] and producer is not None:
            entry["producer"] = producer
    return descriptors


def xxh3(data):
    library = ctypes.CDLL(ctypes.util.find_library("xxhash") or "libxxhash.so.0")
    digest = library.XXH3_64bits
    digest.argtypes = [ctypes.c_char_p, ctypes.c_size_t]
    digest.restype = ctypes.c_uint64
    return f"{digest(data, len(data)):016x}"


def inspect_logs(archive, shader=SHADER):
    if LOG not in archive.namelist() or archive.getinfo(LOG).file_size > MAX_LOG_BYTES:
        return None, []
    expected_size = None
    code = bytearray()
    reads = []
    for line in archive.read(LOG).decode("utf-8", "replace").splitlines():
        tag, _, payload = line.partition(" ")
        if tag not in {"[DS_SRT_GUEST]", "[DS_SRT_CODE]", "[DS_SRT_DISPATCH_READ]"}:
            continue
        fields = dict(field.split("=", 1) for field in payload.split() if "=" in field)
        if fields.get("shader") != shader:
            continue
        if tag == "[DS_SRT_GUEST]":
            expected_size = int(fields["bytes"]) if fields.get("captured") == "true" else None
        elif tag == "[DS_SRT_CODE]" and expected_size is not None:
            if int(fields["offset"]) != len(code):
                expected_size = None
            else:
                code.extend(bytes.fromhex(fields["hex"]))
        elif tag == "[DS_SRT_DISPATCH_READ]":
            if fields.get("opcode") == "0x15" and int(fields["address"], 16) == ADDRESS and fields.get("bytes") == "4":
                reads.append(fields)
    if not expected_size or len(code) != expected_size or xxh3(bytes(code)) != shader:
        return None, reads
    return bytes(code), reads


def outcome(code, read):
    if code is None or not read.get("sgprs") or read.get("read_ok") != "true":
        return "INCOMPLETE"
    writer = int(read["writer_tick"])
    base = int(read["begin"], 16)
    if (
        not writer or writer > int(read["reader_tick"])
        or read.get("covered") != "true" or read.get("ambiguous") != "false"
        or int(read["candidate_tick"]) != writer or read.get("candidate") != "22e0328668b00aa3"
        or not 0 <= ADDRESS - base <= int(read["size"]) - 4
        or read.get("reference_available") != "true"
    ):
        return "INCOMPLETE"
    return "MATCH" if int(read["word"], 16) == int(read["reference"], 16) else "DIVERGENCE"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("--shader-output", type=Path)
    args = parser.parse_args()
    with ZipFile(args.archive) as archive:
        code, reads = inspect_logs(archive)
        bindings = dispatch_descriptors(archive, reads)
    if code is not None and args.shader_output:
        args.shader_output.write_bytes(code)
    print(json.dumps({
        "verified_guest_bytes": len(code or b""),
        "reads": [dict(read, comparison=outcome(code, read)) for read in reads],
        "bound_descriptors": bindings,
    }, indent=2))


if __name__ == "__main__":
    main()
