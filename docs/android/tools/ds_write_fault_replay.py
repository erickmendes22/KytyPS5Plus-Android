#!/usr/bin/env python3
"""Offline, conservative store footprint audit. Never authorizes discard."""
import argparse
import json
import re
import zipfile
from pathlib import Path

MASK = (1 << 64) - 1
LOW = 1 << 39


def store_span(code, rip, gpr, fs=0):
    """Fixed-width, unmasked MOV stores only; reject every other form."""
    if not rip or len(gpr) != 16:
        return None
    i = 0
    seg = 0
    prefix = 0
    rex = 0
    try:
        if code[i] == 0x64:
            seg = fs
            i += 1
        if code[i] in (0x66, 0xf3, 0xf2):
            prefix = code[i]
            i += 1
        if 0x40 <= code[i] <= 0x4f:
            rex = code[i]
            i += 1
        op = code[i]
        i += 1
        imm = 0
        extension = False
        if op in (0xc4, 0xc5):
            if prefix or rex:
                return None
            vex = code[i]
            i += 1
            if op == 0xc4:
                if vex & 0x1f != 1:  # 0F opcode map only
                    return None
                rex = ((~vex >> 5) & 3)  # X/B, inverted
                vex = code[i]
                i += 1
                if vex & 0x80:  # only the tested W=0 encoding
                    return None
            if vex & 0x78 != 0x78:  # reserved vvvv for these stores
                return None
            pp = vex & 3
            length = 32 if vex & 4 else 16
            opcode = code[i]
            i += 1
            if opcode in (0x11, 0x29) and pp in (0, 1):
                width = length
            elif opcode == 0x11 and pp in (2, 3) and length == 16:
                width = 4 if pp == 2 else 8
            elif opcode == 0x13 and pp in (0, 1) and length == 16:
                width = 8  # VMOVLPS/VMOVLPD stores
            elif opcode == 0x7f and pp in (1, 2):
                width = length
            elif opcode == 0xe7 and pp == 1:
                width = length
            else:
                return None
        elif op in (0x88, 0x89, 0xc6, 0xc7) and prefix in (0, 0x66):
            width = 1 if op in (0x88, 0xc6) else 8 if rex & 8 else 2 if prefix else 4
            if op in (0xc6, 0xc7):
                extension = True
                imm = min(width, 4)
        elif op == 0x0f:
            op = code[i]
            i += 1
            # MOVUPS/MOVUPD/MOVSS/MOVSD, MOVAPS/MOVAPD, MOVDQU/MOVDQA,
            # MOVNTDQ: memory destinations of these exact encodings.
            width = {(0x11, 0): 16, (0x11, 0x66): 16,
                     (0x11, 0xf3): 4, (0x11, 0xf2): 8,
                     (0x29, 0): 16, (0x29, 0x66): 16,
                     (0x7f, 0x66): 16, (0x7f, 0xf3): 16,
                     (0xe7, 0x66): 16}.get((op, prefix), 0)
            if not width:
                return None
        else:
            return None
        modrm = code[i]
        i += 1
        mod, reg, rm = modrm >> 6, (modrm >> 3) & 7, modrm & 7
        if mod == 3 or (extension and reg != 0):
            return None
        base = index = 0
        disp = 0
        ip = False
        if rm == 4:
            sib = code[i]
            i += 1
            scale, ix, b = sib >> 6, (sib >> 3) & 7, sib & 7
            if ix != 4 or rex & 2:
                index = gpr[ix + (8 if rex & 2 else 0)] << scale
            if mod == 0 and b == 5:
                disp = 4
            else:
                base = gpr[b + (8 if rex & 1 else 0)]
        elif mod == 0 and rm == 5:
            disp, ip = 4, True
        else:
            base = gpr[rm + (8 if rex & 1 else 0)]
        if mod:
            disp = 1 if mod == 1 else 4
        end = i + disp + imm
        if end > len(code) or end > 15:
            return None
        displacement = int.from_bytes(code[i:i+disp], 'little', signed=True)
        address = ((rip + end if ip else base) + index + displacement + seg) & MASK
        # Folded high memory needs the actual mapping/shift; never guess it.
        if not address or address >= LOW or address + width > LOW:
            return None
        return address, address + width
    except IndexError:
        return None


def classify(line):
    f = dict(re.findall(r'(\w+)=([^\s]*)', line))
    try:
        if int(f['spans']) <= 0 or f['truncated'] != 'false':
            return 'INCOMPLETE: dirty spans truncated or absent'
        code = bytes.fromhex(f['code'])
        if len(code) != int(f['code_bytes']):
            return 'INCOMPLETE: code length'
        regs = [int(x, 16) for x in f['gpr'].split(',')]
        dest = store_span(code, int(f['guest_rip'], 16), regs, int(f['fs'], 16))
        fault = int(f['fault'], 16)
        if dest is None or not dest[0] <= fault < dest[1]:
            return 'INCOMPLETE: instruction or fault address not certified'
        spans = []
        for part in f['ranges'].split(','):
            m = re.fullmatch(r'([0-9a-fA-F]+)\+([0-9a-fA-F]+)@(\d+)', part)
            if m is None:
                return 'INCOMPLETE: malformed dirty range'
            a, size = int(m[1], 16), int(m[2], 16)
            if not size or a + size > MASK:
                return 'INCOMPLETE: invalid dirty range'
            spans.append((a, a + size))
        spans.sort()
        if len(spans) != int(f['spans']) or sum(b-a for a,b in spans) != int(f['dirty_bytes']) or any(b>c for (_,b),(c,_) in zip(spans,spans[1:])):
            return 'INCOMPLETE: inconsistent dirty ranges'
        preserved = sum(b-a-max(0,min(b,dest[1])-max(a,dest[0])) for a,b in spans)
        if preserved == 0:
            return 'COVERED: candidate only; retry and ownership unproved'
        if preserved == int(f['dirty_bytes']):
            return 'DISJOINT: all dirty bytes need preservation'
        return f'PARTIAL: {preserved} dirty bytes need preservation'
    except (ValueError, KeyError, TypeError):
        return 'INCOMPLETE: unavailable or invalid fields'


def audit(path):
    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as z:
            lines = z.read('logs/session.log').decode(errors='replace').splitlines()
    else:
        lines = Path(path).read_text(errors='replace').splitlines()
    results = [classify(line) for line in lines if '[DS_WRITE_FAULT_WITNESS]' in line]
    return {'path': str(path), 'events': len(results), 'results': results,
            'status': 'reviewed' if results else 'INCOMPLETE: no instruction-bound witness'}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('logs', nargs='+')
    args = parser.parse_args()
    print(json.dumps([audit(path) for path in args.logs], indent=2))
