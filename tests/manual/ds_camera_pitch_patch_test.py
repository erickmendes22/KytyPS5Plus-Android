#!/usr/bin/env python3
"""Execute the x86-64 camera patches, optionally with the verified local SELF."""
import ctypes as C
import hashlib
import math
import mmap
import pathlib
import random
import re
import struct
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
CAM = 0x8004000
IDLE = 0x8000000
PAGE = 0x4000
ORBIT, SELECT = 0x18db5e, 0x18f106
TAIL, SLOW, DIRECT = 0x18db67, 0x18f113, 0x18f965
OFF1 = bytes.fromhex('c5f05cd0c5fa104a0c')
OFF2 = bytes.fromhex('80ba2c010000000f8552080000')
F = C.c_float * 4
TAN = math.tan(math.radians(35))

def branch(src, dst, size):
    return b'\xe9' + struct.pack('<i', dst-src-5) + b'\x90'*(size-5)

def assemble():
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        subprocess.run(['as','--64','-o',str(tmp/'p.o'),str(ROOT/'tests/manual/ds_camera_pitch_patch.S')],check=True)
        subprocess.run(['ld','-Ttext',hex(CAM),'--defsym',f'orbit_tail={TAIL}', '--defsym',f'select_tail={SLOW}','--defsym',f'select_direct={DIRECT}','-o',str(tmp/'p.elf'),str(tmp/'p.o')],check=True)
        subprocess.run(['objcopy','-O','binary','--only-section=.text',str(tmp/'p.elf'),str(tmp/'p.bin')],check=True)
        return (tmp/'p.bin').read_bytes()

code = assemble()
assert len(code) <= PAGE
assert IDLE + PAGE == CAM
kotlin = ROOT/'android/app/src/main/java/com/kytyps5/android/library/DemonsSoulsFirstBootPatch.kt'
if kotlin.exists():
    source = kotlin.read_text()
    assert int(re.search(r'CAMERA_CAVE = (0x[0-9a-fA-F]+)L',source)[1],16)==CAM
    assert bytes.fromhex(re.search(r'cameraCode = hexBytes\("([a-f0-9]+)"\)',source)[1])==code
    assert branch(ORBIT,CAM,len(OFF1)).hex() in source
    assert branch(SELECT,CAM+0x100,len(OFF2)).hex() in source

# Reserve both full guest pages, not just the bytes of the thunks.
mm = mmap.mmap(-1,CAM+PAGE,prot=mmap.PROT_READ|mmap.PROT_WRITE|mmap.PROT_EXEC)
base = C.addressof(C.c_char.from_buffer(mm))
mm[IDLE:IDLE+PAGE] = b'\xa5'*PAGE
mm[CAM:CAM+len(code)] = code
assert mm[IDLE:IDLE+PAGE] == b'\xa5'*PAGE
mm[ORBIT:ORBIT+len(OFF1)] = branch(ORBIT,CAM,len(OFF1))
mm[SELECT:SELECT+len(OFF2)] = branch(SELECT,CAM+0x100,len(OFF2))
# SysV wrappers run the exact machine-code hooks with the original live registers.
# orbit: r9=output, rax=obj, rdx=zero vector, xmm0=c0, xmm1=e0.
wrap = bytes.fromhex('4989f1488b07488d1500000000c5f81080c0000000c5f81088e0000000')
start=0x7000000
wrap=wrap[:9]+struct.pack('<i',0x40-13)+wrap[13:]
mm[start:start+len(wrap)] = wrap
mm[start+len(wrap):start+len(wrap)+5] = branch(start+len(wrap),ORBIT,5)
mm[TAIL:TAIL+5] = bytes.fromhex('c4c1781111')
mm[TAIL+5]=0xc3
orbit=C.CFUNCTYPE(None,C.c_void_p,C.c_void_p)(base+start)
# select: r14=ctx, rdx=obj, xmm0=f0. Return selected continuation.
wrap=bytes.fromhex('41564989fe498b16c5f81082f0000000')
start+=0x100
mm[start:start+len(wrap)]=wrap
mm[start+len(wrap):start+len(wrap)+5]=branch(start+len(wrap),SELECT,5)
mm[SLOW:SLOW+5]=bytes.fromhex('31c0415ec3')
mm[DIRECT:DIRECT+8]=bytes.fromhex('b801000000415ec3')
select=C.CFUNCTYPE(C.c_int,C.c_void_p)(base+start)

def state(target,delta):
    obj=C.create_string_buffer(0x800);ctx=C.create_string_buffer(0x800)
    struct.pack_into('<Q',ctx,0,C.addressof(obj))
    ctx[0x75]=b'\x02'
    struct.pack_into('<f',obj,0x1d4,1.5)
    struct.pack_into('<f',obj,0x1d8,-1.5)
    struct.pack_into('<f',obj,0x17c,5.0)
    struct.pack_into('<4f',obj,0xc0,*target)
    struct.pack_into('<4f',obj,0xe0,*(x+y for x,y in zip(target,delta)))
    return obj,ctx

def vec(o,at):return struct.unpack_from('<4f',o,at)
def close(a,b):return all(math.isclose(x,y,rel_tol=2e-5,abs_tol=2e-5) for x,y in zip(a,b))

rng=random.Random(935)
for _ in range(2000):
    t=(*[rng.uniform(-30,30) for _ in range(3)],1)
    theta=rng.uniform(-math.pi,math.pi);h=rng.uniform(.1,10)
    d=(h*math.cos(theta),rng.uniform(-8,8),h*math.sin(theta),0)
    obj,ctx=state(t,d)
    actual=tuple(a-b for a,b in zip(vec(obj,0xe0),vec(obj,0xc0)))
    expected=(actual[0],math.hypot(actual[0],actual[2])*TAN,actual[2],0)
    out=F();orbit(ctx,out)
    assert close(out,expected),(list(out),expected)
    struct.pack_into('<4f',obj,0xf0,*(a+b for a,b in zip(vec(obj,0xc0),out)))
    assert select(ctx)==1
    for offset,buf,value in [(0x75,ctx,b'\x00'),(0x74,ctx,b'\x08'),(0x120,ctx,struct.pack('<f',.1)),(0x260,obj,b'\x01'),(0x262,obj,b'\x01'),(0x304,obj,struct.pack('<f',.5)),(0x1d4,obj,struct.pack('<f',.5))]:
        before=buf[offset:offset+len(value)];buf[offset:offset+len(value)]=value
        orbit(ctx,out);assert close(out,actual);assert select(ctx)==0
        buf[offset:offset+len(value)]=before
    obj[0x298]=b'\x01';assert select(ctx)==0;obj[0x298]=b'\x00'
    # Range changes must not reject a valid, collision-resolved orbit.
    for offset,val in [(0x1a4,1),(0x1a8,.2),(0x1b8,2),(0x1bc,.3)]:struct.pack_into('<f',obj,offset,val)
    assert select(ctx)==1
    assert struct.unpack_from('<f',obj,0x1a8)[0]==1 and struct.unpack_from('<f',obj,0x1bc)[0]==2
    obj[0x261]=b'\x01';orbit(ctx,out);assert close(out,expected);assert select(ctx)==1
    obj[0x261]=b'\x00'
    # Invalid second comparison must not partially commit the first clamp.
    struct.pack_into('<f',obj,0x1a8,.25);struct.pack_into('<f',obj,0x1b8,float('nan'))
    before=obj.raw;assert select(ctx)==0;assert obj.raw==before
    # Collision remains a hard bypass and does not mutate the range state.
    obj[0x298]=b'\x01';before=obj.raw;assert select(ctx)==0;assert obj.raw==before
    obj[0x298]=b'\x00'
    obj[0x12c]=b'\x01';assert select(ctx)==1
print('PASS: 2000 randomized orbits, guard/fallback checks, distinct 16 KiB pages')

if len(sys.argv)>1:
    p=pathlib.Path(sys.argv[1]).read_bytes()
    assert hashlib.sha256(p).hexdigest()=='d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5'
    for off,va,n in [(0xfe50,0,0x1e7848c),(0x1e8ba80,0x1e7c000,0x6f2af7),(0x257f0e0,0x2570000,0x16a130),(0x26e9790,0x26dc000,0xaf648)]:
        mm[va:va+n]=p[off:off+n]
    assert mm[ORBIT:ORBIT+len(OFF1)]==OFF1 and mm[SELECT:SELECT+len(OFF2)]==OFF2
    struct.pack_into('<Q',mm,0x26d22c0,base+CAM+0x1000)
    mm[ORBIT:ORBIT+len(OFF1)]=branch(ORBIT,CAM,len(OFF1))
    mm[SELECT:SELECT+len(OFF2)]=branch(SELECT,CAM+0x100,len(OFF2))
    native_orbit=C.CFUNCTYPE(None,C.c_void_p)(base+0x18db30)
    native_camera=C.CFUNCTYPE(None,C.c_void_p)(base+0x18f0d0)
    # Substitute only the imported powf for the local x86-64 oracle.
    libm=C.CDLL("libm.so.6")
    struct.pack_into("<Q",mm,0x26d2648,C.cast(libm.powf,C.c_void_p).value)
    for i in range(1464):
        t=(i*.01,math.sin(i*.02)*3,i*.02,1)
        theta=i*.1;d=(math.cos(theta)*4,math.sin(i*.3)*3,math.sin(theta)*4,0)
        obj,ctx=state(t,d)
        native_orbit(ctx)
        target=vec(obj,0xc0);eye=vec(obj,0xf0)
        delta=tuple(a-b for a,b in zip(eye,target))
        assert close((math.sqrt(sum(x*x for x in delta[:3])),math.atan2(delta[1],math.hypot(delta[0],delta[2]))),(5,math.radians(35))),(eye,target,delta)
        ref,refctx=state(t,d);C.memmove(ref,obj,len(obj));ref[0x12c]=b'\x01'
        native_camera(refctx);ref[0x12c]=b'\x00'
        native_camera(ctx)
        assert obj.raw==ref.raw, (i,[(j,a,b) for j,(a,b) in enumerate(zip(obj.raw,ref.raw)) if a!=b][:20])
        assert close(vec(obj,0x100),eye) and close(vec(obj,0x40),eye)
        aim=tuple(-v for v in delta[:3]);forward=vec(obj,0x30)[:3]
        assert math.isclose(abs(sum(x*y for x,y in zip(aim,forward))),5,abs_tol=1e-4)
        assert abs(sum(x*y for x,y in zip(aim,vec(obj,0x10)[:3])))<1e-4
        assert abs(sum(x*y for x,y in zip(aim,vec(obj,0x20)[:3])))<1e-4
    print('PASS: 1464 native SELF orbit/look-at poses, moving target, elevation, 35 degrees, radius and exact native direct-path equivalence')

    # Counterexample: the current target is 35 degrees, but the previous eye
    # was at another elevation and the native range clamp has to update.
    for i in range(1464):
        t=(i*.2,1+math.sin(i*.5),i*.4,1); d=(3,0,4,0)
        obj,ctx=state(t,d);native_orbit(ctx);eye=vec(obj,0xf0)
        struct.pack_into('<4f',obj,0xd0,*t)
        struct.pack_into('<4f',obj,0x100,t[0]+3,t[1]+.2*math.sin(i),t[2]+4,1)
        for off,val in [(0x1a4,1),(0x1a8,.2),(0x1b8,1),(0x1bc,.2),(0x194,.5),(0x1a0,.5),(0x1ac,0),(0x120,0)]:struct.pack_into('<f',obj,off,val)
        struct.pack_into('<f',ctx,0x44,1/10)
        # Compare with the unmodified native slow path for the range side effects.
        ref,refctx=state(t,d);C.memmove(ref,obj,len(obj));C.memmove(refctx,ctx,len(ctx));struct.pack_into('<Q',refctx,0,C.addressof(ref))
        mm[SELECT:SELECT+len(OFF2)]=OFF2
        native_camera(refctx)
        oldpos=vec(ref,0x100);old_delta=[a-b for a,b in zip(oldpos,t)];old_pitch=math.degrees(math.atan2(old_delta[1],math.hypot(old_delta[0],old_delta[2])))
        assert abs(old_pitch-35)>1,(i,old_pitch)
        old_clamps=(ref[0x1a8:0x1ac],ref[0x1bc:0x1c0])
        mm[SELECT:SELECT+len(OFF2)]=branch(SELECT,CAM+0x100,len(OFF2))
        native_camera(ctx)
        pos=vec(obj,0x100);delta=[a-b for a,b in zip(pos,t)];pitch=math.degrees(math.atan2(delta[1],math.hypot(delta[0],delta[2])))
        assert abs(pitch-35)<.002,(i,pitch)
        assert close(pos,eye) and close(vec(obj,0x40),eye)
        assert (obj[0x1a8:0x1ac],obj[0x1bc:0x1c0])==old_clamps
        aim=tuple(-v for v in delta[:3]);forward=vec(obj,0x30)[:3]
        assert math.isclose(abs(sum(x*y for x,y in zip(aim,forward))),5,abs_tol=.001)
    print('PASS: 1464 native movement/clamp counterexamples; original clamp bytes, 35 degree output and focus preserved')
