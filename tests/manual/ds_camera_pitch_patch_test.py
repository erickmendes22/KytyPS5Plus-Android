#!/usr/bin/env python3
"""Execute exact assembled camera patch on x86-64; optional original SELF oracle.
Linux x86-64 AVX/FMA + GNU binutils. Pass local decrypted eboot.bin to verify
native look-at, finalization, signatures and original invalid-matrix recovery.
The game executable is not bundled and never modified on disk.
"""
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
KOTLIN = ROOT / 'android/app/src/main/java/com/kytyps5/android/library/DemonsSoulsFirstBootPatch.kt'
CAMERA, HOOK, FINAL, VALIDATE = 0x8000000, 0x196ffd, 0x190c80, 0x190dd0
with tempfile.TemporaryDirectory() as tmp:
    p = pathlib.Path(tmp)
    subprocess.run(['as','--64','-o',str(p/'a.o'),str(pathlib.Path(__file__).with_name('ds_camera_pitch_patch.S'))],check=True)
    subprocess.run(['ld','-Ttext',hex(CAMERA),'--defsym=native_finalize='+hex(FINAL),'-o',str(p/'a.elf'),str(p/'a.o')],check=True)
    subprocess.run(['objcopy','-O','binary','-j','.text',str(p/'a.elf'),str(p/'a.bin')],check=True)
    code = (p/'a.bin').read_bytes()
hook = b'\xe8'+struct.pack('<i', CAMERA-HOOK-5)
src=KOTLIN.read_text()
assert code == bytes.fromhex(re.search(r'private val cameraCode = hexBytes\("([0-9a-f]+)"\)',src)[1])
assert hook.hex() in src
mm=mmap.mmap(-1,CAMERA+8192,prot=mmap.PROT_READ|mmap.PROT_WRITE|mmap.PROT_EXEC)
base=C.addressof(C.c_char.from_buffer(mm))
native=next((pathlib.Path(a) for a in sys.argv[1:] if not a.startswith('--')),None)
if native:
    data=native.read_bytes()
    assert hashlib.sha256(data).hexdigest()=='d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5'
    for off,va,n in [(0xfe50,0,0x1e7848c),(0x1e8ba80,0x1e7c000,0x6f2af7),(0x257f0e0,0x2570000,0x16a130),(0x26e9790,0x26dc000,0xaf648)]:
        mm[va:va+n]=data[off:off+n]
    assert mm[HOOK:HOOK+5]==bytes.fromhex('e87e9cffff')
    for va, sig in re.findall(r'Ps5ExecutableMapping.Probe\(0x([0-9a-f]+)L, hexBytes\("([0-9a-f]+)"\)\)',src.split('private val cameraWitnesses = listOf(')[1].split('private val resolutionData')[0]):
        a=int(va,16); assert mm[a:a+len(sig)//2]==bytes.fromhex(sig),va
    struct.pack_into('<Q',mm,0x26d22c0,base+CAMERA+4096)
    look=C.CFUNCTYPE(None,C.c_void_p,C.c_void_p,C.c_void_p)(base+0x18fc00)
    validate=C.CFUNCTYPE(C.c_uint8,C.c_void_p)(base+VALIDATE)
else:
    # Standalone ABI oracle: return 1 without touching the input context.
    mm[FINAL:FINAL+3]=bytes.fromhex('b001c3')
mm[CAMERA:CAMERA+len(code)]=code
# Real CALL rel32, aligned as in guest; original finalizer returns to wrapper.
# sub rsp,8 ; call cave ; add rsp,8 ; ret
mm[HOOK-4:HOOK]=bytes.fromhex('4883ec08')
mm[HOOK:HOOK+5]=hook
mm[HOOK+5:HOOK+10]=bytes.fromhex('4883c408c3')
run=C.CFUNCTYPE(C.c_uint8,C.c_void_p)(base+HOOK-4)
original=C.CFUNCTYPE(C.c_uint8,C.c_void_p)(base+FINAL)
F=C.c_float*4
rng=random.Random(934)
S=math.sin(math.radians(35)); K=math.cos(math.radians(35))
def put(buf,off,*vals): struct.pack_into('<'+'f'*len(vals),buf,off,*vals)
def addr(b): return C.addressof(C.c_char.from_buffer(b))
def floats(buf,off,n): return struct.unpack_from('<'+'f'*n,buf,off)
def close(got,want): assert max(abs(a-b) for a,b in zip(got,want))<2e-5,(got,want)

def case(yaw,pitch,eye,mode=0):
    obj=bytearray(0x400); ctx=bytearray(0x400)
    ctx[0x75]=2; put(obj,0x1d4,1.4); put(obj,0x1d8,-1.4)
    put(obj,0x130,pitch); put(obj,0x140,pitch)
    put(ctx,0x180,0,0,0,1)
    h=(math.sin(yaw),0,math.cos(yaw),0)
    r=(h[2],0,-h[0],0)
    p=math.sin(pitch); c=math.cos(pitch)
    if native:
        target=tuple(eye[i]+v for i,v in enumerate((5*c*h[0],-5*p,5*c*h[2],0)))
        look(addr(obj)+0x10,F(*eye),F(*target))
    else:
        put(obj,0x10,*r);put(obj,0x20,p*h[0],c,p*h[2],0);put(obj,0x30,c*h[0],-p,c*h[2],0);put(obj,0x40,*eye)
    if mode==1: put(ctx,0x120,.8)
    elif mode==2: ctx[0x75]=0
    elif mode==3: ctx[0x74]=8
    elif mode==4: obj[0x260]=1
    elif mode==5: obj[0x263]=1
    elif mode==6: put(ctx,0x124,-.8)
    elif mode==7: put(ctx,0x120,-0.)
    elif mode==8: put(ctx,0x120,-.9)
    elif mode==9: put(ctx,0x120,float('nan'))
    elif mode==10: put(obj,0x304,.2)
    elif mode==11: obj[0x12c]=1
    elif mode==12: put(obj,0x1d4,.2)
    elif mode==13: put(obj,0x1d8,.9)
    elif mode==14: put(obj,0x14,.02)
    elif mode==15: put(obj,0x10,0,0,0,0)
    elif mode==16: put(obj,0x20,float('nan'))
    elif mode==17: put(obj,0x30,float('nan'))
    elif mode==18: put(obj,0x1d4,float('nan'))
    elif mode==19: put(obj,0x1d8,float('nan'))
    elif mode==20: put(obj,0x10,float('inf'))
    elif mode==21: put(obj,0x10,float('nan'))
    elif mode==22: put(obj,0x1c,.1)
    expected=bytearray(obj); refctx=bytearray(ctx)
    struct.pack_into('<Q',ctx,0,addr(obj)); struct.pack_into('<Q',refctx,0,addr(expected))
    # Preserve an original valid pose for invalid-matrix recovery comparison.
    put(ctx,0x1f0,1,0,0,0,0,1,0,0,0,0,1,0,*eye)
    refctx[0x1f0:0x230]=ctx[0x1f0:0x230]
    ret=original(addr(refctx)); got=run(addr(ctx)); assert got==ret
    if mode in (0,6,7):
        rx,ry,rz,rw=floats(expected,0x10,4); h=(-rz,0,rx,0)
        close(floats(obj,0x20,4),(S*h[0],K,S*h[2],0)); close(floats(obj,0x30,4),(K*h[0],-S,K*h[2],0))
        close(floats(obj,0x30,4),(K*math.sin(yaw),-S,K*math.cos(yaw),0))
        assert obj[:0x20]==expected[:0x20] and obj[0x40:]==expected[0x40:]
        if native: assert validate(addr(ctx))==1
    else:
        assert obj==expected,mode
        if native:
            assert validate(addr(ctx))==validate(addr(refctx)),mode
            assert obj==expected,mode
    assert ctx[8:]==refctx[8:],mode

for i in range(12000):
    case(rng.uniform(-math.pi,math.pi),rng.uniform(-1.2,1.2),(rng.uniform(-30,30),rng.uniform(-10,30),rng.uniform(-30,30),1),i%23)
# Walking/running, climbing and descending steps: varying native pitch and
# camera translation may not change neutral output pitch; preserve yaw.
for fps in (7,10,15,30,60):
    for i in range(12*fps):
        t=i/fps
        case(.2*t, .7*math.sin(t*9), (2*t, 2+math.sin(t*3)+.4*t, 5+t,1),6 if i%2 else 0)
print('PASS: 12000 randomized and 1464 movement cases; '+('original SELF look-at, finalizer and recovery' if native else 'standalone call ABI')+'; '+str(len(code))+' cave bytes')
