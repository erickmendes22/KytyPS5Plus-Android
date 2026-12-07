#!/usr/bin/env python3
"""Execute verified original Astro Bot compositor/paused-background extent dataflow.

The ABI wrappers supply only object/local storage and returns. Allocation, rendering
and shader-to-resource identity are not simulated. Optional SELF validates all guards.
"""
import ctypes
import hashlib
import json
import mmap
import pathlib
import struct
import sys

assets = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path(__file__).resolve().parents[2] / 'android/app/src/main/assets/presets/PPSA21564'
cap = assets / 'astro_resolution_cap/launch/astro_resolution_cap.json'
assert hashlib.sha256(cap.read_bytes()).hexdigest() == '44ec48420265eeaa0ca818599114910dce9627ae1578334788d1b647149ca0a3'
patch = json.loads((assets / 'astro_output_hd/launch/astro_output_hd.json').read_text())
assert (patch['id'], patch['version'], patch['process']) == ('PPSA21564', '01.007.000', 'eboot.bin')
assert len(patch['mods']) == 1 and patch['mods'][0]['enabled']
writes = {int(w['offset'],16): (bytes.fromhex(w['off']), bytes.fromhex(w['on'])) for w in patch['mods'][0]['memory']}
assert len(patch['mods'][0]['memory']) == len(writes) == 3
assert writes == {
    0x2b2acb: (bytes.fromhex('48b8000f000070080000'), bytes.fromhex('48b88007000038040000')),
    0xc51bf6: (bytes.fromhex('b9000f000041b870080000'), bytes.fromhex('b98007000041b838040000')),
    0xc51f4a: (bytes.fromhex('41b8000f000041b970080000'), bytes.fromhex('41b88007000041b938040000')),
}
windows = {a:bytes.fromhex(b) for a,b in {
    0xc51c01:'e83a277606',
    0x73b4369:'4889fb4589c74189cd',
    0x73b439d:'4489ab600100004489bb64010000',
    0x73b44b9:'488b8360010000c5f96ec048c1e820c5f9c4c001c5f97f85d0feffff',
    0x73b4540:'c5fa118522ffffff',
    0x73b4722:'c5fa118522ffffff',
    0x73b469d:'c5fa7e8360010000c5f972d001c5fb70c0e8c5f97f85d0feffff',
    0xc51f62:'e8a9bf7c06',
    0x741df2b:'4c898d30ffffff',
    0x741df43:'4589c7',
    0x741e05f:'4c8b8530ffffff',
    0x741e084:'44897b3444894338',
    0x741e0c1:'4d89c4',
    0x741e117:'6644897d926644896594',
}.items()}
rom = None
if len(sys.argv) > 2:
    with open(sys.argv[2],'rb') as f:
        rom=mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ)
    assert hashlib.sha256(rom).hexdigest() == '70d673f7c43edb189461a60f076e15baa73f9a82a579603e44372ae5b7225d3d'
    for a,b in windows.items():
        assert rom[a+0x3b1f0:a+0x3b1f0+len(b)] == b, hex(a)
    assert rom[0x82d98bc+0x42df0:0x82d98bc+0x42df0+17] == b'pause_background\0'
occupied=set()
for name in ('astro_resolution_cap','astro_output_hd','astro_nontiled','astro_disable_gi'):
    p=json.loads((assets/name/'launch'/(name+'.json')).read_text())
    for m in p['mods']:
        for w in m['memory']:
            a=int(w['offset'],16)
            old,new=bytes.fromhex(w['off']),bytes.fromhex(w['on'])
            assert len(old)==len(new) and old!=new
            span=set(range(a,a+len(old)))
            assert not span & occupied
            occupied |= span
            if rom is not None:
                delta=0x3b1f0 if a<0x74f0000 else 0x42df0
                assert rom[a+delta:a+delta+len(old)]==old,hex(a)
for a,b in windows.items():
    assert not occupied.intersection(range(a,a+len(b)))
for lo,hi in ((0x70cff0c,0x70d0138),(0x73d61d9,0x73d6262),(0x8718f48,0x8718f5c),(0x87e984c,0x87e9874)):
    assert not occupied.intersection(range(lo,hi))
P=ctypes.c_void_p
pages=[]
def executable(code):
    page=mmap.mmap(-1,4096,prot=mmap.PROT_READ|mmap.PROT_WRITE|mmap.PROT_EXEC)
    page[:len(code)]=code
    pages.append(page)
    return ctypes.CFUNCTYPE(None,P,P)(ctypes.addressof(ctypes.c_char.from_buffer(page)))
def h(s): return bytes.fromhex(s)
# rdi = object, rsi = 16-byte-aligned fixture local buffer; preserve callee-saved regs.
# full and half descriptor builders run separately to inspect their actual stores.
def compositor(i,half):
    return executable(h('534155415755488dae30010000')+writes[0xc51bf6][i]+windows[0x73b4369]+windows[0x73b439d]+windows[0x73b469d if half else 0x73b44b9]+windows[0x73b4722 if half else 0x73b4540]+h('5d415f415d5bc3'))
# rbx holds synthetic object; rbp=local+0xd0. r12 captures saved height before descriptor.
def pause(i):
    return executable(h('5341544157554889fb488daed0000000')+writes[0xc51f4a][i]+windows[0x741df2b]+windows[0x741df43]+windows[0x741e05f]+windows[0x741e084]+windows[0x741e0c1]+windows[0x741e117]+h('5d415f415c5bc3'))
count=0
for i,(w,hgt) in enumerate(((3840,2160),(1920,1080))):
    fs=[compositor(i,False),compositor(i,True),pause(i)]
    for seed in range(128):
        for kind,fn in enumerate(fs):
            obj=ctypes.create_string_buffer(bytes([seed])*0x200,0x200)
            local=ctypes.create_string_buffer(bytes([seed^0xff])*0x200,0x200)
            assert ctypes.addressof(local)%16==0
            expect_obj=bytearray(obj.raw); expect_local=bytearray(local.raw)
            if kind<2:
                struct.pack_into('<II',expect_obj,0x160,w,hgt)
                a,b=(w,hgt) if kind==0 else (w//2,hgt//2)
                struct.pack_into('<HH',expect_local,0,a,b)
                expect_local[4:16]=b'\0'*12
                if kind==1: struct.pack_into("<H",expect_local,4,b)
                struct.pack_into('<HH',expect_local,0x52,a,b)
            else:
                struct.pack_into('<II',expect_obj,0x34,w,hgt)
                struct.pack_into('<Q',expect_local,0,hgt)
                struct.pack_into('<HH',expect_local,0x62,w,hgt)
            fn(ctypes.addressof(obj),ctypes.addressof(local))
            assert obj.raw==expect_obj and local.raw==expect_local,(i,kind,seed)
            count+=1
print(f'PASS: {count} original/HD full, half, and pause-background descriptor controls; unchanged neighboring bytes')
print('Scope: native instruction dataflow, not GPU replay or visual/FPS proof.')
