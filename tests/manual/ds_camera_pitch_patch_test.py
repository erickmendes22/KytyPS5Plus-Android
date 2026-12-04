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
ASM = pathlib.Path(__file__).with_name("ds_camera_pitch_patch.S").read_text()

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
def f32(x): return struct.unpack("<f", struct.pack("<f", x))[0]
def clamp(x, lo, hi): return min(hi, max(lo, x))
def put(buf, off, x): struct.pack_into("<f", buf, off, x)
def get(buf, off): return struct.unpack_from("<f", buf, off)[0]
ANGLE = f32(math.radians(35))

def case(previous, native, dt, delta=(0,0,0), lo=-1.2, hi=1.2, mode=0, origin=(10,20,30)):
    # 0x110 is the previous pitch copied at 196dd4 before native recomputation.
    ctx, obj = bytearray(0x300), bytearray(0x300)
    struct.pack_into("<Q", ctx, 0, ctypes.addressof(ctypes.c_char.from_buffer(obj)))
    ctx[0x75]=2
    put(ctx,0x110,previous);put(ctx,0x44,dt)
    put(obj,0x130,native);put(obj,0x140,.234);put(obj,0x134,.456)
    put(obj,0x1d4,hi);put(obj,0x1d8,lo)
    for i,(p,d) in enumerate(zip(origin,delta)):
        put(ctx,0x260+4*i,p);put(obj,0x90+4*i,p+d)
    if mode==1:put(ctx,0x120,.25)
    elif mode==2:ctx[0x75]=0
    elif mode==3:ctx[0x74]=8
    elif mode==4:obj[0x260]=1
    elif mode==5:obj[0x263]=1
    elif mode==6:ctx[0x118]=1;put(ctx,0x124,.8)
    elif mode==7:put(ctx,0x120,-0.)
    elif mode==8:put(ctx,0x120,-.9)
    elif mode==9:put(ctx,0x120,float('nan'))
    before, cbefore = bytes(obj), bytes(ctx)
    out = run(ctypes.addressof(ctypes.c_char.from_buffer(ctx)))
    last,dt,lo,hi=get(ctx,0x110),get(ctx,0x44),get(obj,0x1d8),get(obj,0x1d4)
    if mode in (0,6,7) and all(map(math.isfinite,(last,dt,lo,hi))) and lo<=hi and dt>0:
        dx,dy,dz=(f32(get(obj,0x90+4*i)-get(ctx,0x260+4*i)) for i in range(3))
        h=math.hypot(dx,dz);target=ANGLE
        if math.isfinite(h) and math.isfinite(dy) and h<=2 and abs(dy)<=2 and h>=max(.005,.5*dt):
            target-=clamp(.35*dy/h,-math.radians(10),math.radians(15))
        expected=clamp(last+(clamp(target,lo,hi)-last)*min(1,4*dt),lo,hi)
        assert abs(out-expected)<3e-7,(out,expected,mode,dt,delta)
        assert get(obj,0x130)==out==get(obj,0x140)
        assert obj[:0x130]==before[:0x130] and obj[0x134:0x140]==before[0x134:0x140] and obj[0x144:]==before[0x144:]
    else:
        assert bytes(obj)==before and out==get(obj,0x130)
    assert bytes(ctx)==cbefore
    return out

rng=random.Random(933)
for i in range(12000):
    lo,hi=sorted((rng.uniform(-1.3,.8),rng.uniform(-.8,1.5)))
    case(rng.uniform(-1.3,1.3),rng.uniform(lo,hi),rng.uniform(.0001,.5),tuple(rng.uniform(-.7,.7) for _ in range(3)),lo,hi,i%10)
for dt in (0.,-1.,float('nan'),float('inf')):case(0.5,.2,dt)
for last in (float('nan'),float('inf')):case(last,.2,.1)
for lo,hi in ((.4,.2),(-float('inf'),1),(0,float('nan'))):case(.5,.2,.1,lo=lo,hi=hi)
for delta in ((0,1,0),(4,1,1),(float('nan'),0,0),(0,float('inf'),1)):
    assert abs(case(ANGLE,.0,.1,delta)-ANGLE)<1e-6
# Flat movement with deliberately different native recomputation every frame.
for fps in (7,10,15,30,60):
    dt=1/fps; p=ANGLE
    for i in range(4*fps):
        p=case(p,rng.uniform(-.6,.9),dt,(2*dt,0,0),mode=6 if i%2 else 0)
        assert abs(p-ANGLE)<1e-6
    for name,slope,target in [('up',.9,math.radians(20)),('down',-.9,math.radians(45)),('flat',0,ANGLE)]:
        for i in range(3*fps):p=case(p,rng.uniform(-.6,.9),dt,(2*dt,2*dt*slope,0))
        assert abs(p-target)<0.0001,(fps,name,math.degrees(p),math.degrees(target))
    p=case(p,-.5,dt,mode=8)
    assert p==-.5
    for i in range(3*fps):p=case(p,rng.uniform(-.6,.9),dt,(2*dt,0,0))
    assert abs(p-ANGLE)<1e-4
print("PASS: 12000 native cases + invalid inputs + flat movement, stairs, release at 7/10/15/30/60 FPS")
