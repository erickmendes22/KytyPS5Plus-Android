#!/usr/bin/env python3
"""Assemble and execute the exact #940 camera sampler; optional original SELF.
No game code is bundled. Run on x86-64 Linux with AVX/FMA and binutils.
"""
import ctypes as C, mmap, struct, pathlib, math, hashlib, re, subprocess, sys, tempfile
ROOT=pathlib.Path(__file__).resolve().parent
CAM=0x8004000; TRACE=CAM+0x800; DATA=CAM+0x4000
source=(ROOT.parents[1]/'android/app/src/main/java/com/kytyps5/android/library/DemonsSoulsFirstBootPatch.kt').read_text()
old=bytes.fromhex(re.search(r'private val cameraCode = hexBytes\("([a-f0-9]+)"\)',source)[1])
names=['native_setup','native_orbit','native_collision','native_view','native_finalize','native_update','native_output']
natives=[0x188640,0x18db30,0x18de20,0x18f0d0,0x190c80,0x196d40,0x190f50]
with tempfile.TemporaryDirectory() as tmp:
    tmp=pathlib.Path(tmp)
    subprocess.run(['as','--64','-o',str(tmp/'trace.o'),str(ROOT/'ds_camera_trace.S')],check=True)
    subprocess.run(['ld','-Ttext',hex(TRACE),*[f'--defsym={k}={v:#x}' for k,v in zip(names,natives)],'-o',str(tmp/'trace.elf'),str(tmp/'trace.o')],check=True)
    subprocess.run(['objcopy','-O','binary','--only-section=.text',str(tmp/'trace.elf'),str(tmp/'trace.bin')],check=True)
    code=(tmp/'trace.bin').read_bytes()
assert len(code)==16960 and len(old)==1580
assert bytes.fromhex(re.search(r'private val cameraTraceCode = hexBytes\("([a-f0-9]+)"\)',source)[1])==code[:0x3800].rstrip(b'\x90')
assert code[0x3800:0x3808]==b'DSCAM940' and code[0x3808:]==bytes(64+8*320-8)
mm=mmap.mmap(-1,CAM+0x8000,prot=mmap.PROT_READ|mmap.PROT_WRITE|mmap.PROT_EXEC)
base=C.addressof(C.c_char.from_buffer(mm))
mm[CAM:CAM+len(old)]=old;mm[TRACE:TRACE+770]=code[:770];mm[DATA:DATA+2624]=code[0x3800:]
entries=[TRACE,TRACE+0x60,TRACE+0x90,TRACE+0xb0,TRACE+0xd0,TRACE+0xf0,TRACE+0x110]
sites=[0x191db5,0x196f46,0x196f4e,0x196f56,0x196ffd,0x191dcd,0x191e2a]
def call(src,dst):return b'\xe8'+struct.pack('<i',dst-src-5)
for i,n in enumerate(natives):
    assert call(sites[i],n).hex() in source and call(sites[i],entries[i]).hex() in source
    reg=b'\x48\x8b\x06' if i==5 else b'\x48\x8b\x07'
    mm[n:n+16]=reg+b'\xc7\x40\x40'+struct.pack('<f',i+.5)+b'\xb8\x01\x00\x00\x00\xc3'
F=C.CFUNCTYPE(None,C.c_void_p);f=[F(base+e) for e in entries]
fu=C.CFUNCTYPE(None,C.c_void_p,C.c_void_p)(base+entries[5])
obj=C.create_string_buffer(0x420);ctx=C.create_string_buffer(0x300)
struct.pack_into('<Q',ctx,0,C.addressof(obj));struct.pack_into('<I',ctx,0x74,0x280);struct.pack_into('<I',ctx,0x18,1234)
for at in (0x120,0x160,0x180,0x190):struct.pack_into('<4f',ctx,at,1,2,3,1)
for at in (0x10,0x20,0x30,0x50,0xb0,0xc0,0xd0,0xe0,0xf0,0x100,0x174):struct.pack_into('<4f',obj,at,1,2,3,1)
records=[]
@C.CFUNCTYPE(None,C.c_uint64)
def callback(ptr):
    assert ptr==base+DATA
    records.append(C.string_at(ptr,64+8*320))
struct.pack_into('<Q',mm,DATA+8,C.cast(callback,C.c_void_p).value)
for i in range(513):
    f[0](ctx);f[1](ctx);f[2](ctx);f[3](ctx);f[4](ctx);fu(None,ctx);f[6](ctx)
assert len(records)==33
for i,r in enumerate(records):
    assert r[:8]==b'DSCAM940' and struct.unpack_from('<Q',r,32)[0]==i*16+1
    assert struct.unpack_from('<Q',r,40)[0]==255
    assert struct.unpack_from('<Q',r,24)[0]==C.addressof(ctx)
    assert struct.unpack_from('<Q',r,48)[0]==C.addressof(obj)
    for st,want in enumerate([.5,.5,1.5,2.5,3.5,3.5,5.5,6.5]):
        assert struct.unpack_from('<f',r,64+st*320+144)[0]==want
        assert struct.unpack_from('<I',r,64+st*320+4)[0]==1234
assert struct.unpack_from('<Q',mm,DATA+24)[0]==0
while struct.unpack_from('<Q',mm,DATA+16)[0]%16:f[0](ctx);f[6](ctx)
f[0](ctx);f[6](ctx);assert struct.unpack_from('<Q',records[-1],40)[0]==129
other=C.create_string_buffer(0x300);obj2=C.create_string_buffer(0x420);struct.pack_into('<Q',other,0,C.addressof(obj2))
while struct.unpack_from('<Q',mm,DATA+16)[0]%16:f[0](ctx);f[6](ctx)
f[0](ctx);f[0](other);f[1](other);f[2](other);f[6](other);f[1](ctx);f[6](ctx)
assert struct.unpack_from('<Q',records[-1],40)[0]==135
print('PASS: 513 transactions, 33 samples; exact stage identity and values, alternate path, competing-context isolation')
if len(sys.argv)>1:
    data=pathlib.Path(sys.argv[1]).read_bytes()
    assert hashlib.sha256(data).hexdigest()=='d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5'
    for off,va,n in [(0xfe50,0,0x1e7848c),(0x1e8ba80,0x1e7c000,0x6f2af7),(0x257f0e0,0x2570000,0x16a130),(0x26e9790,0x26dc000,0xaf648)]:mm[va:va+n]=data[off:off+n]
    for site,n in zip(sites,natives):assert mm[site:site+5]==call(site,n),hex(site)
    struct.pack_into('<Q',mm,0x26d22c0,base+CAM+0x3000)
    libm=C.CDLL('libm.so.6');struct.pack_into('<Q',mm,0x26d2648,C.cast(libm.powf,C.c_void_p).value)
    for site,h in [(0x18db5e,'e99d64e70790909090'),(0x18f106,'e93550e7079090909090909090')]:mm[site:site+len(h)//2]=bytes.fromhex(h)
    ref_f=[F(base+n) for n in natives]
    def init(i):
        o=C.create_string_buffer(0x420);c=C.create_string_buffer(0x300)
        struct.pack_into('<Q',c,0,C.addressof(o));c[0x75]=b'\x02';c[0x74]=b'\x80' if i%2 else b'\x00'
        def put(b,at,*v):struct.pack_into('<'+'f'*len(v),b,at,*v)
        p=(i*.02,math.sin(i*.05),i*.01,1);t=(p[0]+.3,p[1]+.1,p[2]-.2,1);eye=(t[0]+3,t[1],t[2]+4,1)
        for at,v in [(0xb0,p),(0xa0,p),(0xc0,t),(0xd0,t),(0xe0,eye),(0x100,eye)]:put(o,at,*v)
        put(c,0x180,*p);put(c,0x160,*t);put(c,0x44,.1);put(o,0x1d4,1.5);put(o,0x1d8,-1.5);put(o,0x17c,4);put(o,0x174,1.5);put(o,0x178,4);put(o,0x2f8,-1)
        return o,c
    for i in range(1000):
        o,c=init(i);a,b=init(i)
        struct.pack_into('<Q',mm,DATA+24,C.addressof(c));struct.pack_into('<Q',mm,DATA+48,C.addressof(o));struct.pack_into('<Q',mm,DATA+40,0)
        for j in (1,2,3,4):ref_f[j](b);f[j](c)
        assert o.raw==a.raw and c.raw[8:]==b.raw[8:],i
        assert struct.unpack_from('<Q',mm,DATA+40)[0]==62
        assert mm[DATA+64+4*320+144:DATA+64+4*320+160]==o.raw[0x40:0x50]
        struct.pack_into('<Q',mm,DATA+24,0)
    print('PASS: 1000 original SELF #939 orbit/empty collision/view/finalizer comparisons, identical state')
