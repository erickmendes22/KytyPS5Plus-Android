#!/usr/bin/env python3
"""Replay bounded UFC metadata fallback witnesses; not a gameplay FPS estimator."""
import collections
import json
import sys
import zipfile
CODES = [0, 0x10, 0x20, 0x40, 0x80, 0xc0]
PREFIX = '[UFC6_METADATA_WITNESS] '

def decision(row):
    b = row['before']
    if (not b.get('valid') or not row['mapping_stable'] or not row['first_match']
            or row['post_dirty'] or row['post_pending'] or b.get('pending')
            or b.get('priority') or b.get('image_overlap') or b.get('cpu_dirty')
            or not b.get('owner') or not b.get('exact_writer') or not b.get('writer')):
        return 'INCOMPLETE', 'authority'
    code, size, mask = row['code'], row['bytes'], row['decode_mask']
    if not 0 <= code < 256 or not 0 < size <= 65536 or not 0 <= mask < 64:
        return 'INCOMPLETE', 'shape'
    decodes = code in CODES and bool(mask & (1 << CODES.index(code)))
    if not decodes:
        expected = False
    elif row['run'] == size and row['mismatch_offset'] == -1:
        expected = True
    elif 0 < row['mismatch_offset'] < size and 0 <= row['mismatch_byte'] < 256 and row['mismatch_byte'] != code:
        expected = False
    else:
        return 'INCOMPLETE', 'reference_bytes'
    if expected != row['observed_clear']:
        return 'DIVERGENCE', 'reference'
    if b.get('full'):
        if b['full_code'] != code or (decodes and not expected):
            return 'DIVERGENCE', 'full_proof'
        return 'MATCH', 'full_proof'
    if b.get('first_known'):
        if b['first_code'] != code:
            return 'DIVERGENCE', 'first_proof'
        if not decodes:
            return 'MATCH', 'first_no_clear'
        if b.get('different_proof'):
            if not row.get('last_present') or row.get('last_byte') != b.get('last_code') or b.get('last_code') == code or expected:
                return 'DIVERGENCE', 'last_proof'
            return 'MATCH', 'different_bytes'
    return 'MATCH', 'fallback_clear' if expected else 'fallback_no_clear'

def analyze(lines):
    batches = collections.defaultdict(list)
    totals = collections.Counter()
    for line in lines:
        if PREFIX not in line:
            continue
        try:
            row = json.loads(line.split(PREFIX, 1)[1])
            batches[row['batch']].append(row)
        except (ValueError, KeyError, TypeError):
            totals['INCOMPLETE', 'truncated_json'] += 1
    for rows in batches.values():
        count = rows[0].get('count', 0)
        if not isinstance(count,int) or not 1 <= count <= 32 or len(rows) != count or any(r.get('count') != count for r in rows) or set(r.get('slice', -1) for r in rows) != set(range(count)):
            totals['INCOMPLETE', 'batch_slices'] += 1
            continue
        for row in rows:
            try:
                totals[decision(row)] += 1
            except (KeyError, TypeError, ValueError):
                totals['INCOMPLETE', 'missing_fields'] += 1
    return totals

def self_test():
    base = dict(batch=1,slice=0,count=1,bytes=4096,code=0,decode_mask=1,observed_clear=True,
        first_match=True,run=4096,mismatch_offset=-1,mismatch_byte=0,mapping_stable=True,
        post_dirty=False,post_pending=False,before=dict(valid=True,owner=3,writer=4,exact_writer=True,
            pending=False,priority=False,image_overlap=False,cpu_dirty=False,
            full=False,first_known=True,first_code=0,last_known=False))
    assert decision(base) == ('MATCH', 'fallback_clear')
    assert decision(dict(base,observed_clear=False))[0] == 'DIVERGENCE'
    assert decision(dict(base,mapping_stable=False))[0] == 'INCOMPLETE'
    mixed = dict(base,run=0,mismatch_offset=17,mismatch_byte=1,observed_clear=False)
    assert decision(mixed) == ('MATCH', 'fallback_no_clear')
    assert decision(dict(mixed,mismatch_byte=0))[0] == 'INCOMPLETE'
    assert decision(dict(base,code=255,run=0,observed_clear=False,before=dict(base['before'],first_code=255))) == ('MATCH', 'first_no_clear')
    endpoints = dict(mixed,last_present=True,last_byte=1,before=dict(base['before'],last_known=True,last_code=1,different_proof=True))
    assert decision(endpoints) == ('MATCH','different_bytes')
    assert decision(dict(endpoints,last_byte=0))[0] == 'DIVERGENCE'
    assert analyze([PREFIX+json.dumps(dict(base,count=2))])[('INCOMPLETE','batch_slices')] == 1
    print('UFC metadata witness controls passed')

if __name__ == '__main__':
    if len(sys.argv) == 2 and sys.argv[1] == '--self-test':
        self_test()
    elif len(sys.argv) == 2:
        name = sys.argv[1]
        if name.endswith('.zip'):
            with zipfile.ZipFile(name) as z:
                with z.open('logs/session.log') as f:
                    totals = analyze(line.decode('utf-8', 'replace') for line in f)
        else:
            with open(name,encoding='utf-8',errors='replace') as f:
                totals = analyze(f)
        print(json.dumps({'/'.join(k):v for k,v in sorted(totals.items())},indent=2))
        if not totals:
            print('INCOMPLETE: no retained witnesses')
        sys.exit(1 if any(k[0]=='DIVERGENCE' for k in totals) else 0)
    else:
        sys.exit('usage: ufc_metadata_replay.py --self-test | session.log | diagnostics.zip')
