"""Compare captured guest instance counters with the actual indexed draw."""
import argparse
import json
from collections import defaultdict
from pathlib import PurePosixPath
from zipfile import ZipFile

BUILDER = 0xf0c140ea8df8f532
BASE = 0x20934d2a0
INPUT = 0x2093634c0
EMITTERS = ("3b7e54e11ee65120", "fb18d110fab8234e")


def command_path(source, addresses):
    """Require an actual issued reset through builder prefix in one command buffer."""
    programs = []
    for cmd in source.get("command_buffers", []):
        words = cmd["words"]
        start = cmd["reset_offset"]
        if len(words) != cmd["size_dw"] or words[start:start+5] != [0xc0031500,44,1,1,65]:
            continue
        issued = [(offset, pc) for offset, pc in cmd["issued"] if offset >= start]
        ends = [offset for offset, pc in issued if pc == source["builder_program"]]
        if len(ends) != 1 or not issued or issued[0][0] != start:
            continue
        end = ends[0]
        # Require every packet in the prefix to be available and accounted for.
        walked = set()
        pos = start
        while pos <= end and pos < len(words):
            head = words[pos]
            if head >> 30 != 3:
                break
            if (head >> 8) & 255 in (0x15, 0x16):
                walked.add(pos)
            step = ((head >> 16) & 0x3fff) + 2
            if pos + step > len(words):
                break
            pos += step
        skipped = [(off, pc) for off, pc in cmd["skipped"] if start <= off <= end]
        taken = [(off, pc) for off, pc in issued if off <= end]
        if pos <= end or walked != {off for off, _ in taken + skipped}:
            continue
        programs.append({"issued": [pc for _,pc in taken], "skipped": [pc for _,pc in skipped]})
    if len(programs) != 1 or any(h not in addresses for h in EMITTERS):
        return "unresolved"
    path = programs[0]
    return {h: {"issued": path["issued"].count(addresses[h]),
                "predicated_skip": path["skipped"].count(addresses[h])} for h in EMITTERS}


def compare(builders, row, addresses):
    d = row["count_evidence"]
    key = (d["producer_shader"], d["producer_tick"], d["args_guest"])
    matches = builders.get(key, [])
    if len(matches) != 1 or key[0] != BUILDER or not key[1]:
        return {"status": "writer_generation_unresolved"}
    b, rec = matches[0]
    s = b["count_source"]
    delta = key[2] - BASE
    if (s.get("status") != "captured" or s.get("guest") != INPUT or
            s.get("output_guest") != BASE or not 0 <= delta <= 4*672 or delta % 672):
        return {"status": "layout_unresolved"}
    lane = delta//672
    if lane >= s["active_threads"]:
        return {"status": "lane_inactive_prior_writer_required"}
    source = s["gpu_words"][22*lane]
    record = s["output_words"][168*lane:168*lane+5]
    if record != rec["record"] or len(d["fixed"]) != 5:
        return {"status": "record_unresolved"}
    local_addresses = dict(addresses)
    for shader, values in s.get("producer_programs", {}).items():
        if len(values) == 1:
            local_addresses[shader] = values[0]
        else:
            local_addresses.pop(shader, None)
    result = {"builder_submit": b["submit"], "lane": lane, "input": source,
              "builder_count": record[1], "draw_count": d["fixed"][1],
              "passed_samples": row["passed_samples"], "commands": command_path(s,local_addresses)}
    if source != record[1]:
        status = "builder_divergence"
    elif record != d["fixed"]:
        status = "arguments_changed_before_draw"
    elif not source:
        status = "zero_input_zero_coverage" if not row["passed_samples"] else "inconsistent_query"
    else:
        status = "emitted_with_coverage" if row["passed_samples"] else "emitted_without_coverage"
    return dict(result, status=status)


def audit(path):
    builders = defaultdict(list)
    draws = []
    mappings = defaultdict(set)
    with ZipFile(path) as z:
        for member in z.namelist():
            name = PurePosixPath(member).name
            if name.startswith("ds_prelight_count_builder_") and name.endswith(".json"):
                b = json.loads(z.read(member))
                for r in b["records"]:
                    builders[r["producer_shader"],r["producer_tick"],r["site"]].append((b,r))
            elif name.startswith("count_coverage_") and member.startswith("p8-reference/"):
                draws.extend(json.loads(z.read(member)))
            elif any(name.startswith("ds_count_producer_"+h+"_") for h in EMITTERS):
                report=json.loads(z.read(member))
                if report.get("program_address"):
                    mappings[report["shader"]].add(report["program_address"])
    addresses = {h:next(iter(v)) for h,v in mappings.items() if len(v)==1}
    return [{"frame": d["frame"], "submit": d["submit"], "material": d["gbuffer_layer0"],
             "args_guest": d["indirect_guest"], **compare(builders,d,addresses)} for d in draws]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("zip")
    args = parser.parse_args()
    result = audit(args.zip)
    print(json.dumps({"draws": result, "status": "captured" if result else "missing_draws"}, indent=2))
