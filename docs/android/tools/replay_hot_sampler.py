#!/usr/bin/env python3
"""Same-version comparison of a DS hot sampler witness; absent data is INCOMPLETE."""
import argparse
import collections
import re
import zipfile
from pathlib import Path

def indices():
    mask = (1 << 32) - 1
    floor = ((1 << 32) - 512) // 180
    results = [set() for _ in range(4)]
    for first in range(floor-20, floor+22):
        correction = (((-180*first)&mask)*first)>>32
        for seed in range(floor-20,floor+22):
            for i,lane in enumerate(range(80,84)):
                q=(((seed+correction)&mask)*lane)>>32
                x=(lane-180*q)&mask
                if x>=180:x-=180
                if x>=180:x-=180
                results[i].add(x)
    assert results==[{80},{81},{82},{83}]
    return tuple(next(iter(s)) for s in results)

INDICES=indices()
def parse(text):
    records=collections.defaultdict(lambda:{"chunks":{},"conflict":False})
    for line in text.splitlines():
        if "[DS_HOT_SAMPLER_WITNESS]" not in line:continue
        fields=dict(re.findall(r"(\w+)=([^\s]+)",line.split("[DS_HOT_SAMPLER_WITNESS]",1)[1]))
        record=None
        try:
            key=int(fields["id"]),int(fields["writer"])
            if not all(key):continue
            record=records[key];kind=fields["kind"]
            if kind=="data":
                start=int(fields["offset"]);words=[int(x,16) for x in fields["words"].split(",")]
                if start<0 or start+len(words)>188 or any(not 0<=x<=0xffffffff for x in words):raise ValueError("invalid range")
                for i,word in enumerate(words,start):
                    if i in record["chunks"] and record["chunks"][i]!=word:record["conflict"]=True
                    record["chunks"][i]=word
            elif kind in ("arm","read","publication","snapshot","capture_refused","invalidate"):
                if kind in record and record[kind]!=fields:record["conflict"]=True
                record[kind]=fields
        except (ValueError,KeyError):
            if record is not None:record["conflict"]=True
    return records

def compare(r):
    if r["conflict"]:return "INCOMPLETE","conflict"
    if not all(k in r for k in ("arm","read","snapshot")):return "INCOMPLETE","missing_identity"
    if len(r["chunks"])!=188:return "INCOMPLETE","missing_operands"
    if r["read"].get("exact")!="true":return "INCOMPLETE","writer_coverage"
    words=[r["chunks"][i] for i in range(188)]
    if words[180:182]!=[180,180]:return "INCOMPLETE","unsupported_period"
    gpu=words[184:188];expected=[words[i] for i in INDICES]
    refused=r["read"].get("refused")=="true"
    ref=r.get("publication") if refused else r.get("read")
    if not ref:return "INCOMPLETE","no_original_publication"
    try:actual=[int(x,16) for x in ref["raw"].split(",")]
    except (ValueError,KeyError):return "INCOMPLETE","missing_raw_reference"
    if len(actual)!=4:return "INCOMPLETE","reference_size"
    if gpu!=expected:return "DIVERGENCE","producer_arithmetic"
    if actual!=gpu:return "DIVERGENCE","consumer_version_or_materialization"
    return "MATCH","refusal_with_exact_output" if refused else "admitted_exact_output"

def main():
    p=argparse.ArgumentParser();p.add_argument("input");a=p.parse_args()
    if zipfile.is_zipfile(a.input):
        with zipfile.ZipFile(a.input) as z:text=z.read("logs/session.log").decode(errors="replace")
    else:text=Path(a.input).read_text(errors="replace")
    records=parse(text);totals=collections.Counter()
    for key,r in sorted(records.items()):
        result,reason=compare(r);totals[result]+=1
        print(*key,result,reason,r.get("arm",{}).get("reason","missing"))
    print("Joined witnesses:",len(records),dict(totals))
    if not records:print("INCOMPLETE: capture format absent.")
if __name__=="__main__":main()
