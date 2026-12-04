#!/usr/bin/env python3
"""Assemble and execute the exact guest camera cave, not a mathematical substitute.
Linux x86_64 + AVX/FMA, Python 3, GNU binutils. No guest executable needed."""
import ctypes
import math
import mmap
import pathlib
import random
import re
import struct
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
KOTLIN = ROOT / "android/app/src/main/java/com/kytyps5/android/library/DemonsSoulsFirstBootPatch.kt"
CAMERA = 0x8000000
HOOK = 0x18d49c
TAIL = HOOK + 7
ASM = r""".intel_syntax noprefix
.global _start
_start:
 test byte ptr [r14+0x75],2
 jz done
 test byte ptr [r14+0x74],8
 jnz done
 cmp byte ptr [rax+0x260],0
 jne done
 cmp byte ptr [rax+0x263],0
 jne done
 cmp byte ptr [r14+0x118],1
 je done
 test dword ptr [r14+0x120],0x7fffffff
 jnz done
 vmovss xmm1,dword ptr [rax+0x1d4]
 vucomiss xmm1,dword ptr [rax+0x1d8]
 jp done
 jb done
 vucomiss xmm0,xmm0
 jp done
 vmovss xmm2,dword ptr [r14+0x44]
 vucomiss xmm2,xmm2
 jp done
 mov ecx,0x3f1c61aa
 vmovd xmm1,ecx
 vminss xmm1,xmm1,dword ptr [rax+0x1d4]
 vmaxss xmm1,xmm1,dword ptr [rax+0x1d8]
 vsubss xmm1,xmm1,xmm0
 vaddss xmm2,xmm2,xmm2
 vaddss xmm2,xmm2,xmm2
 vxorps xmm3,xmm3,xmm3
 vmaxss xmm2,xmm2,xmm3
 vminss xmm2,xmm2,dword ptr [rip+one]
 vfmadd132ss xmm1,xmm0,xmm2
 vmovaps xmm0,xmm1
 vmovss dword ptr [rax+0x130],xmm0
 vmovss dword ptr [rax+0x140],xmm0
done:
 lea rbx,[rbp-0x70]
 mov rdi,rbx
 jmp tail_continue
one: .long 0x3f800000
"""

def assemble(source, address, symbol, target):
    with tempfile.TemporaryDirectory() as d:
        p = pathlib.Path(d)
        (p / "a.S").write_text(source)
        subprocess.run(["as", "--64", "-o", str(p/"a.o"), str(p/"a.S")], check=True)
        subprocess.run(["ld", "-Ttext", hex(address), "-o", str(p/"a.elf"),
                        str(p/"a.o"), "--defsym="+symbol+"="+hex(target)], check=True)
        subprocess.run(["objcopy", "-O", "binary", "-j", ".text",
                        str(p/"a.elf"), str(p/"a.bin")], check=True)
        return (p/"a.bin").read_bytes()

camera = assemble(ASM, CAMERA, "tail_continue", TAIL)
source = KOTLIN.read_text()
assert camera == bytes.fromhex(re.search(r'private val cameraCode = hexBytes\("([0-9a-f]+)"\)', source)[1])
hook = b"\xe9" + struct.pack("<i", CAMERA-(HOOK+5)) + b"\x90\x90"
assert hook.hex() in source
wrapper = assemble(r""".intel_syntax noprefix
.global _start
_start:
 push rbp
 mov rbp,rsp
 push rbx
 push r14
 sub rsp,0x80
 mov r14,rdi
 mov rax,[r14]
 vmovss xmm0,dword ptr [rax+0x130]
 jmp hook_entry
""", HOOK-0x100, "hook_entry", HOOK)
tail = bytes.fromhex("4881c480000000415e5b5dc3")
mm = mmap.mmap(-1, CAMERA+4096, prot=mmap.PROT_READ|mmap.PROT_WRITE|mmap.PROT_EXEC)
mm[HOOK-0x100:HOOK-0x100+len(wrapper)] = wrapper
mm[HOOK:HOOK+len(hook)] = hook
mm[TAIL:TAIL+len(tail)] = tail
mm[CAMERA:CAMERA+len(camera)] = camera
base = ctypes.addressof(ctypes.c_char.from_buffer(mm))
run = ctypes.CFUNCTYPE(ctypes.c_float, ctypes.c_void_p)(base+HOOK-0x100)
rng = random.Random(930)
for i in range(4000):
    ctx, obj = bytearray(0x200), bytearray(0x300)
    struct.pack_into("<Q", ctx, 0, ctypes.addressof(ctypes.c_char.from_buffer(obj)))
    ctx[0x75] = 2
    lo, hi = sorted([rng.uniform(-1.3, .8),rng.uniform(-.8,1.5)])
    pitch, dt = rng.uniform(lo, hi), rng.uniform(0,.3)
    for a,v in [(0x130,pitch),(0x140,rng.random()),(0x134,rng.random()),(0x1d4,hi),(0x1d8,lo)]:
        struct.pack_into("<f",obj,a,v)
    struct.pack_into("<f",ctx,0x44,dt)
    mode = i%8
    if mode==1: struct.pack_into("<f",ctx,0x120,rng.choice([-1.,1.,.00001]))
    if mode==2: ctx[0x75]=0
    if mode==3: ctx[0x74]=8
    if mode==4: obj[0x260]=1
    if mode==5: obj[0x263]=1
    if mode==6: ctx[0x118]=1
    if mode==7: struct.pack_into("<f",ctx,0x120,-0.)
    before, ctxbefore = bytes(obj), bytes(ctx)
    old = struct.unpack_from("<f",before,0x130)[0]
    result = run(ctypes.addressof(ctypes.c_char.from_buffer(ctx)))
    new = struct.unpack_from("<f",obj,0x130)[0]
    if mode in (0,7):
        lo=struct.unpack_from("<f",before,0x1d8)[0]
        hi=struct.unpack_from("<f",before,0x1d4)[0]
        dt=struct.unpack_from("<f",ctx,0x44)[0]
        expected=old+(max(lo,min(hi,math.radians(35)))-old)*min(1,4*dt)
        assert abs(new-expected)<2e-7 and new==result==struct.unpack_from("<f",obj,0x140)[0]
        assert obj[:0x130]==before[:0x130] and obj[0x134:0x140]==before[0x134:0x140] and obj[0x144:]==before[0x144:]
    else:
        assert bytes(obj)==before and result==old
    assert bytes(ctx)==ctxbefore
print("DS camera: 4000 native execution comparisons passed")
