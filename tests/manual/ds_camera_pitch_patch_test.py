#!/usr/bin/env python3
"""DS read-only radius regression: executable x86 and optional original SELF."""
import ctypes as C, hashlib, math, mmap, pathlib, random, re, struct, subprocess, sys, tempfile
CAM,IDLE,PAGE=0x8004000,0x8000000,0x4000
ORBIT,RADIUS,SELECT,RADIAL=0x18db5e,0x18dce4,0x18f106,0x18fa5d
TAIL,SLOW,DIRECT,RADTAIL=0x18db67,0x18f113,0x18f965,0x18fa66
OFF1=bytes.fromhex('c5f05cd0c5fa104a0c'); OFFR=bytes.fromhex('c5fa10a07c010000'); OFF2=bytes.fromhex('80ba2c010000000f8552080000'); OFF3=bytes.fromhex('c4e279188874010000')
ONR=bytes.fromhex('c57829fc90909090')
TAN=math.tan(math.radians(35))
def branch(src,dst,n):return b'\xe9'+struct.pack('<i',dst-src-5)+b'\x90'*(n-5)
patches=[(ORBIT,OFF1,branch(ORBIT,CAM,len(OFF1))),(RADIUS,OFFR,ONR),(SELECT,OFF2,branch(SELECT,CAM+0x140,len(OFF2))),(RADIAL,OFF3,branch(RADIAL,CAM+0x380,len(OFF3)))]
def put(o,at,*x):struct.pack_into('<'+'f'*len(x),o,at,*x)
def vec(o,at):return struct.unpack_from('<4f',o,at)
def get(o,at):return struct.unpack_from('<f',o,at)[0]
def addr(o):return C.addressof(o)
def close(a,b,eps=3e-5):return all(math.isclose(x,y,rel_tol=eps,abs_tol=eps) for x,y in zip(a,b))
def sub(a,b):return tuple(x-y for x,y in zip(a,b))
def add(a,b):return tuple(x+y for x,y in zip(a,b))
def norm(a):return math.sqrt(sum(x*x for x in a[:3]))
def pitch(a):return math.degrees(math.atan2(a[1],math.hypot(a[0],a[2])))
def yaw(a):return math.degrees(math.atan2(a[0],a[2]))
def state(pivot,offset,delta,radius,actual=None,flags=0):
    o=C.create_string_buffer(0x800);c=C.create_string_buffer(0x800)
    struct.pack_into('<Q',c,0,addr(o));c[0x75]=b'\x02';c[0x74]=bytes([flags])
    put(o,0x1d4,1.5);put(o,0x1d8,-1.5);put(o,0x17c,radius);put(o,0x174,radius if actual is None else actual)
    put(o,0xb0,*pivot);put(c,0x180,*pivot)
    t=add(pivot,offset);put(c,0x160,*t);put(o,0xc0,*t);put(o,0xd0,*t);put(o,0xe0,*add(t,delta))
    return o,c
root=pathlib.Path(__file__).resolve().parent
with tempfile.TemporaryDirectory() as tmp:
    tmp=pathlib.Path(tmp)
    subprocess.run(['as','--64','-o',str(tmp/'c.o'),str(root/'ds_camera_pitch_patch.S')],check=True)
    subprocess.run(['ld','-Ttext',hex(CAM),'--defsym',f'orbit_tail={TAIL}','--defsym',f'select_tail={SLOW}','--defsym',f'select_direct={DIRECT}','--defsym',f'radial_tail={RADTAIL}','-o',str(tmp/'c.elf'),str(tmp/'c.o')],check=True)
    subprocess.run(['objcopy','-O','binary','-j','.text',str(tmp/'c.elf'),str(tmp/'c.bin')],check=True);code=(tmp/'c.bin').read_bytes()
assert IDLE+PAGE==CAM and len(code)==1148
kotlin=root.parents[1]/'android/app/src/main/java/com/kytyps5/android/library/DemonsSoulsFirstBootPatch.kt'
source=kotlin.read_text() if kotlin.exists() else None
if source:
    assert bytes.fromhex(re.search(r'cameraCode = hexBytes\("([a-f0-9]+)"\)',source)[1])==code
    for site,off,on in patches:assert off.hex() in source and on.hex() in source
mm=mmap.mmap(-1,CAM+PAGE,prot=mmap.PROT_READ|mmap.PROT_WRITE|mmap.PROT_EXEC)
base=C.addressof(C.c_char.from_buffer(mm));mm[IDLE:IDLE+PAGE]=b'\xa5'*PAGE;mm[CAM:CAM+len(code)]=code
assert mm[IDLE:IDLE+PAGE]==b'\xa5'*PAGE
for site,off,on in patches:mm[site:site+len(on)]=on
start=0x7000000
w=bytes.fromhex('4989f1488b07488d1500000000c5f81080c0000000c5f81088e0000000');w=w[:9]+struct.pack('<i',0x40-13)+w[13:]
mm[start:start+len(w)]=w;mm[start+len(w):start+len(w)+5]=branch(start+len(w),ORBIT,5)
mm[TAIL:TAIL+12]=bytes.fromhex('c4c1781111c4417a117910c3')
run=C.CFUNCTYPE(None,C.c_void_p,C.c_void_p)(base+start)
start+=0x100;w=bytes.fromhex('41564989fe488b07');mm[start:start+len(w)]=w;mm[start+len(w):start+len(w)+5]=branch(start+len(w),RADIAL,5)
mm[RADTAIL:RADTAIL+7]=bytes.fromhex('c5f828c1415ec3')
radial=C.CFUNCTYPE(C.c_float,C.c_void_p)(base+start)
rng=random.Random(938)
for i in range(3000):
    p=(*[rng.uniform(-100,100) for _ in range(3)],1);off=(*[rng.uniform(-1,1) for _ in range(3)],0);d=(rng.uniform(1,6),rng.uniform(-4,4),rng.uniform(1,6),0);r=rng.uniform(.5,8);a=rng.uniform(.5,8)
    o,c=state(p,off,d,r,a);before=o.raw;beforec=c.raw;actual=sub(vec(o,0xe0),vec(o,0xc0));out=(C.c_float*5)();run(c,out)
    assert close(out[:4],(actual[0],math.hypot(actual[0],actual[2])*TAN,actual[2],0))
    assert math.isclose(out[4],min(r,3),abs_tol=1e-6) and math.isclose(radial(c),min(a,3),abs_tol=1e-6)
    assert o.raw==before and c.raw==beforec
    for field,buf,val in [(0x75,c,b'\x00'),(0x74,c,b'\x08'),(0x120,c,struct.pack('<f',.1)),(0x12c,o,b'\x01'),(0x260,o,b'\x01'),(0x262,o,b'\x01'),(0x304,o,struct.pack('<f',.5)),(0x1d4,o,struct.pack('<f',.5))]:
        old=buf[field:field+len(val)];buf[field:field+len(val)]=val;b1=o.raw;b2=c.raw;run(c,out)
        assert close(out[:4],actual) and math.isclose(out[4],r,abs_tol=1e-6) and math.isclose(radial(c),a,abs_tol=1e-6)
        assert o.raw==b1 and c.raw==b2;buf[field:field+len(val)]=old
    put(c,0x160,p[0]+4,p[1],p[2],1);run(c,out);assert math.isclose(out[4],r,abs_tol=1e-6) and math.isclose(radial(c),a,abs_tol=1e-6)
    put(c,0x160,float('nan'),p[1],p[2],1);run(c,out);assert math.isclose(out[4],r,abs_tol=1e-6) and math.isclose(radial(c),a,abs_tol=1e-6)
print('PASS: 3000 randomized radius reads; 24000 mode guards; zero input-state writes; distinct idle page')
if len(sys.argv)>1:
    p=pathlib.Path(sys.argv[1]).read_bytes();assert hashlib.sha256(p).hexdigest()=='d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5'
    for off,va,n in [(0xfe50,0,0x1e7848c),(0x1e8ba80,0x1e7c000,0x6f2af7),(0x257f0e0,0x2570000,0x16a130),(0x26e9790,0x26dc000,0xaf648)]:mm[va:va+n]=p[off:off+n]
    for site,off,on in patches:assert mm[site:site+len(off)]==off;mm[site:site+len(on)]=on
    if source:
        for va,h in re.findall(r'Ps5ExecutableMapping.Probe\(0x([0-9a-f]+)L, hexBytes\("([0-9a-f]+)"\)\)',source.split('private val cameraWitnesses = listOf(')[1].split('private val resolutionData')[0]):
            va=int(va,16);sig=bytes.fromhex(h);assert p[0xfe50+va:0xfe50+va+len(sig)]==sig,hex(va)
    struct.pack_into('<Q',mm,0x26d22c0,base+CAM+0x2000)
    orbit=C.CFUNCTYPE(None,C.c_void_p)(base+0x18db30)
    collision=C.CFUNCTYPE(None,C.c_void_p)(base+0x18de20)
    camera=C.CFUNCTYPE(None,C.c_void_p)(base+0x18f0d0)
    start=0x7000200;prefix=bytes.fromhex('534889fb488b03');raw=mm[0x18c4da:0x18c52b];w=prefix+raw+b'\x5b\xc3';mm[start:start+len(w)]=w
    translate=C.CFUNCTYPE(None,C.c_void_p)(base+start)
    for i in range(2400):
        p=(*[rng.uniform(-100,100) for _ in range(3)],1);off=(*[rng.uniform(-1,1) for _ in range(3)],0);d=(rng.uniform(1,6),rng.uniform(-4,4),rng.uniform(1,6),0);r=max(rng.uniform(.5,8),norm(off)+.3)
        o,c=state(p,off,d,r);before=o.raw;beforec=c.raw;orbit(c);eye=vec(o,0xf0)
        assert o.raw[:0xf0]==before[:0xf0] and o.raw[0x100:]==before[0x100:] and c.raw==beforec
        assert abs(norm(sub(eye,vec(c,0x180)))-min(r,3))<.0002,(i,eye,r)
        assert abs(pitch(sub(eye,vec(o,0xc0)))-35)<.004
        assert abs(yaw(sub(eye,vec(o,0xc0)))-yaw(sub(vec(o,0xe0),vec(o,0xc0))))<.004
    for i in range(1200):
        t=i*.01;p=(t,math.sin(t),t*.3,1);off=(.12*math.sin(t),.1,.08*math.cos(t),0);d=(4*math.sin(t),math.sin(t*3),4*math.cos(t),0);r=4+abs(math.sin(t*7));a=1.5 if i%4==0 else r
        flags=0x80 if i%2 else 0
        o,c=state(p,off,d,r,a,flags);ref,rc=state(p,off,d,min(r,3),min(a,3),flags)
        mm[RADIUS:RADIUS+len(OFFR)]=OFFR;mm[RADIAL:RADIAL+len(OFF3)]=OFF3
        orbit(rc);collision(rc);camera(rc)
        mm[RADIUS:RADIUS+len(ONR)]=ONR;mm[RADIAL:RADIAL+len(OFF3)]=patches[3][2]
        orbit(c);collision(c);camera(c)
        assert get(o,0x17c)==struct.unpack('<f',struct.pack('<f',r))[0] and get(o,0x174)==struct.unpack('<f',struct.pack('<f',a))[0]
        put(ref,0x17c,r);put(ref,0x174,a)
        assert o.raw==ref.raw,(i,[(j,x,y) for j,(x,y) in enumerate(zip(o.raw,ref.raw)) if x!=y][:20])
        assert c.raw[8:]==rc.raw[8:]
        eye=vec(o,0x40);assert abs(norm(sub(eye,vec(c,0x180)))-(min(a,3) if flags else 3))<.0002
    print('PASS: 1200 native orbit/empty-collision/look-at/radial cases exactly equal to explicit capped-radius reference')
    o,c=state((0,0,0,1),(.05,0,0,0),(0,0,4,0),5);initial_yaw=yaw(sub(vec(o,0xe0),vec(o,0xc0)))
    for i in range(2400):
        p=(i*.025,0,i*.015,1);t=add(p,(.05,0,0,0));put(o,0xb0,*p);put(c,0x180,*p);put(c,0x160,*t);put(o,0xc0,*t);put(o,0xd0,*t)
        put(o,0x90,0 if i==0 else .025,0,0 if i==0 else .015,0);put(c,0x260,0,0,0,0);put(c,0x90,1)
        translate(c);b1=o.raw;b2=c.raw;orbit(c)
        assert o.raw[:0xf0]==b1[:0xf0] and o.raw[0x100:]==b1[0x100:] and c.raw==b2
        d=sub(vec(o,0xf0),vec(o,0xc0));assert abs(yaw(d)-initial_yaw)<.02,(i,yaw(d));assert abs(pitch(d)-35)<.005
        assert abs(norm(sub(vec(o,0xf0),vec(c,0x180)))-3)<.0002
    print('PASS: 2400 native orbit cases and 2400 persisted translations, yaw unchanged, radius 3 when eligible')
    if len(sys.argv)>2:
        old=pathlib.Path(sys.argv[2]).read_bytes();mm[CAM:CAM+len(old)]=old
        for site,off,on in patches:mm[site:site+len(off)]=off
        mm[ORBIT:ORBIT+len(OFF1)]=branch(ORBIT,CAM,len(OFF1))
        o,c=state((0,0,0,1),(.05,0,0,0),(0,0,4,0),5)
        for i in range(240):
            p=(i*.025,0,i*.015,1);t=add(p,(.05,0,0,0));put(o,0xb0,*p);put(c,0x180,*p);put(c,0x160,*t);put(o,0xc0,*t);put(o,0xd0,*t);put(o,0x17c,5)
            put(o,0x90,0 if i==0 else .025,0,0 if i==0 else .015,0);put(c,0x260,0,0,0,0);put(c,0x90,1)
            translate(c);orbit(c)
        old_yaw=yaw(sub(vec(o,0xf0),vec(o,0xc0)));assert abs(old_yaw)>45,old_yaw
        print('OLD #937 feedback reproduced: yaw drift after 240 translations:',old_yaw)
