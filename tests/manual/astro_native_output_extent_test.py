#!/usr/bin/env python3
"""Execute original extent propagation instruction windows, not a GPU replay.

The fixture supplies ABI registers, memory objects and a return; all extent
loads/stores are exact 01.007.000 eboot instruction bytes. Optional SELF path
verifies the fixture bytes and every live patch guard against original input.
"""
import ctypes
import hashlib
import json
import mmap
import pathlib
import platform
import struct
import sys

assert platform.machine() in ('x86_64', 'AMD64')
root = pathlib.Path(__file__).resolve().parent.parent.parent
assets = root / 'android/app/src/main/assets/presets/PPSA21564'
if len(sys.argv) > 1:
    assets = pathlib.Path(sys.argv[1])
cap = assets / 'astro_resolution_cap/launch/astro_resolution_cap.json'
assert hashlib.sha256(cap.read_bytes()).hexdigest() == '44ec48420265eeaa0ca818599114910dce9627ae1578334788d1b647149ca0a3'
patch = json.loads((assets / 'astro_output_hd/launch/astro_output_hd.json').read_text())
assert (patch['id'],patch['version'],patch['process']) == ('PPSA21564','01.007.000','eboot.bin')
assert len(patch['mods']) == 1 and patch['mods'][0]['enabled']
assert len(patch['mods'][0]['memory']) == 3
write = patch['mods'][0]['memory'][0]
assert int(write['offset'],16) == 0x2b2acb
before,after = (bytes.fromhex(write[k]) for k in ('off','on'))
assert before == bytes.fromhex('48b8000f000070080000')
assert after == bytes.fromhex('48b88007000038040000')
windows = {
    0x2b2acb:'48b8000f000070080000bf5000000049898500050000',
    0x2a0ee9:'498b4710488b8000050000488985a8fdffff',
    0x4a2ed0:'c5f81006c5f81187881e0000',
    0x4a3c6e:'448ba7881e0000448baf8c1e0000',
    0x4a3cad:'4489a560feffff4489ad64feffff',
    0x4a3d04:'4489a544feffff4489ad48feffff',
    0x4a3d73:'664489a532ffffff664489ad34ffffff',
    0x4a410f:'8b8d44feffff448b8548feffff',
}
windows = {addr:bytes.fromhex(code) for addr,code in windows.items()}
rom = None
if len(sys.argv) > 2:
    with open(sys.argv[2],'rb') as f:
        rom = mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ)
    assert hashlib.sha256(rom).hexdigest() == '70d673f7c43edb189461a60f076e15baa73f9a82a579603e44372ae5b7225d3d'
    for addr,code in windows.items():
        assert rom[addr+0x3b1f0:addr+0x3b1f0+len(code)] == code
occupied = set()
for name in ('astro_resolution_cap','astro_output_hd','astro_nontiled','astro_disable_gi'):
    p = json.loads((assets / name / 'launch' / (name+'.json')).read_text())
    for mod in p['mods']:
        for w in mod['memory']:
            addr = int(w['offset'],16)
            old,new = (bytes.fromhex(w[k]) for k in ('off','on'))
            assert len(old) == len(new) and old != new
            span = set(range(addr,addr+len(old)))
            assert not occupied.intersection(span)
            occupied.update(span)
            if rom is not None:
                delta = 0x3b1f0 if addr < 0x74f0000 else 0x42df0
                assert rom[addr+delta:addr+delta+len(old)] == old
for addr,code in windows.items():
    if addr != 0x2b2acb:
        assert not occupied.intersection(range(addr,addr+len(code)))
assert not occupied.intersection(range(0x70cff0c,0x70d0138))

pages = []
def executable(code,restype,*args):
    page = mmap.mmap(-1,4096,prot=mmap.PROT_READ|mmap.PROT_WRITE|mmap.PROT_EXEC)
    page[:len(code)] = code
    pages.append(page)
    return ctypes.CFUNCTYPE(restype,*args)(ctypes.addressof(ctypes.c_char.from_buffer(page)))
P = ctypes.c_void_p
# Save callee-saved registers; original initializer overwrites edi.
def initializer(insn):
    return executable(bytes.fromhex('41554989fd')+insn+windows[0x2b2acb][10:]+bytes.fromhex('415dc3'),None,P)
copy_config = executable(bytes.fromhex('4157554989ff488dae58020000')+windows[0x2a0ee9]+bytes.fromhex('5d415fc3'),None,P,P)
copy_device = executable(windows[0x4a2ed0]+b'\xc3',None,P,P)
# Map rbp-relative local slots into fixture storage. Return the exact loaded
# VideoOut width/height registers as a packed pair (fixture-only epilogue).
copy_consumers = executable(bytes.fromhex('4154415555488dae bc010000'.replace(' ',''))+
    b''.join(windows[a] for a in (0x4a3c6e,0x4a3cad,0x4a3d04,0x4a3d73,0x4a410f))+
    bytes.fromhex('89c849c1e0204c09c05d415d415cc3'),ctypes.c_uint64,P,P)
old_init,new_init = initializer(before),initializer(after)

def pair(w,h): return struct.pack('<II',w,h)
def extent(w,h): return int.from_bytes(pair(w,h),'little')
def address(b): return ctypes.addressof(b)
count=0
for init,wh in ((old_init,(3840,2160)),(new_init,(1920,1080))):
    for seed in range(128):
        # Vary neighboring bytes, and assert the instruction windows write
        # only their actual fields. Test equal and unequal extent cases.
        config = ctypes.create_string_buffer(bytes([seed])*0x600,0x600)
        holder = ctypes.create_string_buffer(0x20)
        desc = ctypes.create_string_buffer(bytes([seed^0x55])*16,16)
        device = ctypes.create_string_buffer(bytes([seed^0xaa])*0x2000,0x2000)
        stack = ctypes.create_string_buffer(bytes([seed^0xff])*0x300,0x300)
        struct.pack_into('<Q',holder,0x10,address(config))
        expected_config=bytearray(config.raw);expected_config[0x500:0x508]=pair(*wh)
        init(address(config));assert config.raw==expected_config
        expected_desc=bytearray(desc.raw);expected_desc[:8]=pair(*wh)
        copy_config(address(holder),address(desc));assert desc.raw==expected_desc
        expected_device=bytearray(device.raw);expected_device[0x1e88:0x1e98]=desc.raw
        copy_device(address(device),address(desc));assert device.raw==expected_device
        expected_stack=bytearray(stack.raw)
        expected_stack[0:8]=pair(*wh);expected_stack[28:36]=pair(*wh)
        expected_stack[238:242]=struct.pack('<HH',*wh)
        registered=copy_consumers(address(device),address(stack))
        assert registered==extent(*wh) and stack.raw==expected_stack
        assert device.raw==expected_device and config.raw==expected_config
        count+=1
print(f'PASS: {count} original/HD executable extent propagation controls, unchanged neighboring fields; texture description and registration inputs agree')
print('Scope: instruction windows only; no native GPU allocation, shader attribution, visual or FPS claim.')
