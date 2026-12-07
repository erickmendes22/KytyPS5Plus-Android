#!/usr/bin/env python3
"""Execute the native Astro resolution-selector contract, without running the game.

The two small instruction windows were checked against the original 01.007
SELF. Only the fixture entry, exit and relocated global pointer are synthesized.
The production patch bytes are read from the repository, not a duplicate patch.
On x86-64 Linux this exercises the actual original instructions. It does not
validate rendering, resource allocation, visual correctness or performance.
"""
import ctypes
import json
import mmap
import pathlib
import platform
import struct

assert platform.machine() in ("x86_64", "AMD64")
root = pathlib.Path(__file__).resolve().parents[2]
assets = root / "android/app/src/main/assets/presets/PPSA21564"
patch = json.loads((assets / "astro_resolution_cap/launch/astro_resolution_cap.json").read_text())
legacy = json.loads((assets / "astro_resolution_cap_1009/launch/astro_resolution_cap_1009.json").read_text())
assert patch["mods"][0] == legacy["mods"][0]
assert len(patch["mods"][0]["memory"]) == 28
assert len(patch["mods"]) == 2 and len(patch["mods"][1]["memory"]) == 1
write = patch["mods"][1]["memory"][0]
start, middle, finish, end = 0xc53394, 0xc53611, 0xc533b2, 0xc53654
site = int(write["offset"], 16)
assert site == 0xc5361e
before, after = bytes.fromhex(write["off"]), bytes.fromhex(write["on"])
assert before.hex() == "80b855a52f000074108b8030ae2f00"
assert after == b"\x31\xc0" + b"\x90" * 13
first = bytes.fromhex("8b8ba8180000837864000f846d02000031d2898b60020000889364020000")
second = bytes.fromhex("898bac180000488b05fa63040e80b855a52f000074108b8030ae2f0039c80f846ffdffffeb0e8b839023000039c80f845ffdffffb20189c18983a8180000e952fdffff")
assert len(first) == finish-start and len(second) == end-middle
page = mmap.mmap(-1,4096,prot=mmap.PROT_READ|mmap.PROT_WRITE|mmap.PROT_EXEC)
ptr = ctypes.addressof(ctypes.c_char.from_buffer(page))
base = 128
ctx = (ctypes.c_ubyte * 0x2400)()
cfg = (ctypes.c_ubyte * 0x2fb000)()
gate = (ctypes.c_ubyte * 0x100)()
entry = bytes.fromhex("534889fb4889d0e9") + struct.pack("<i",base-12)
page[:len(entry)] = entry
page[base:base+finish-start] = first
page[base+finish-start:base+finish-start+2] = b"\x5b\xc3"
page[base+middle-start:base+end-start] = second
load = base+0xc53617-start
assert page[load:load+3] == bytes.fromhex("488b05")
page[load+3:load+7] = struct.pack("<i",3000-(load+7))
page[3000:3008] = struct.pack("<Q",ctypes.addressof(cfg))
fn = ctypes.CFUNCTYPE(None,ctypes.c_void_p,ctypes.c_void_p,ctypes.c_void_p)(ptr)
slot = base+site-start
assert page[slot:slot+15] == before

def set32(obj,address,value):
    struct.pack_into("<I",obj,address,value)

def get32(obj,address):
    return struct.unpack_from("<I",obj,address)[0]

def run(code,prev,dynamic,fixed,mode,g):
    page[slot:slot+15] = code
    set32(ctx,0x18a8,prev)
    set32(ctx,0x18ac,0x12345678)
    set32(ctx,0x2390,dynamic)
    set32(ctx,0x260,0x87654321)
    ctx[0x264] = 0xaa
    cfg[0x2fa555] = fixed
    set32(cfg,0x2fae30,mode)
    set32(gate,0x64,g)
    fn(ctypes.addressof(ctx),ctypes.addressof(cfg),ctypes.addressof(gate))
    return (get32(ctx,0x18a8),get32(ctx,0x18ac),get32(ctx,0x260),ctx[0x264])

count=diff=updates=gated=0
for prev in range(5):
    for dynamic in range(5):
        for fixed in (0,1):
            for mode in range(5):
                for g in (0,1):
                    expected=(prev if g else 0,0x12345678 if g else prev,prev if g else 0,int(not g and prev!=0))
                    reference=run(before,prev,dynamic,1,0,g)
                    actual=run(after,prev,dynamic,fixed,mode,g)
                    old=run(before,prev,dynamic,fixed,mode,g)
                    desired=mode if fixed else dynamic
                    assert old==(prev if g else desired,0x12345678 if g else prev,prev if g else desired,int(not g and prev!=desired))
                    assert actual==reference==expected
                    count+=1
                    diff+=old!=actual
                    updates+=actual[-1]
                    gated+=g
assert (count,diff,updates,gated)==(500,200,200,250)
print(f"PASS: {count} native instruction controls, {diff} old-policy differences, {updates} transitions, {gated} gated controls")
