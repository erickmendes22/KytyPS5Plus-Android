#!/usr/bin/env python3
"""Verify the actual guest camera patch, native orbit and look-at if SELF is supplied."""
import ctypes as C, hashlib, math, mmap, pathlib, random, re, struct, subprocess, sys, tempfile
CAM, IDLE, PAGE = 0x8004000, 0x8000000, 0x4000
ORBIT, SELECT = 0x18db5e, 0x18f106
TAIL, STORE, SLOW, DIRECT = 0x18db67, 0x18de04, 0x18f113, 0x18f965
OFF1 = bytes.fromhex('c5f05cd0c5fa104a0c')
OFF2 = bytes.fromhex('80ba2c010000000f8552080000')
F = C.c_float*4
def branch(src,dst,n):return b'\xe9'+struct.pack('<i',dst-src-5)+b'\x90'*(n-5)
def put(o,at,*x):struct.pack_into('<'+'f'*len(x),o,at,*x)
def vec(o,at):return struct.unpack_from('<4f',o,at)
def get(o,at):return struct.unpack_from('<f',o,at)[0]
def addr(o):return C.addressof(o)
def close(a,b,eps=3e-5):return all(math.isclose(x,y,rel_tol=eps,abs_tol=eps) for x,y in zip(a,b))
def sub(a,b):return tuple(x-y for x,y in zip(a,b))
def add(a,b):return tuple(x+y for x,y in zip(a,b))
def norm(a):return math.sqrt(sum(x*x for x in a[:3]))
def pitch(a):return math.degrees(math.atan2(a[1],math.hypot(a[0],a[2])))
def state(pivot,offset,delta,radius,actual=None,flags=0):
    o=C.create_string_buffer(0x800); c=C.create_string_buffer(0x800)
    struct.pack_into('<Q',c,0,addr(o));c[0x75]=b'\x02';c[0x74]=bytes([flags])
    put(o,0x1d4,1.5);put(o,0x1d8,-1.5);put(o,0x17c,radius);put(o,0x174,radius if actual is None else actual)
    put(o,0xb0,*pivot);put(c,0x180,*pivot)
    t=add(pivot,offset);put(c,0x160,*t);put(o,0xc0,*t);put(o,0xd0,*t);put(o,0xe0,*add(t,delta))
    return o,c
root=pathlib.Path(__file__).resolve().parent
with tempfile.TemporaryDirectory() as temp:
    temp=pathlib.Path(temp)
    subprocess.run(['as','--64','-o',str(temp/'c.o'),str(root/'ds_camera_pitch_patch.S')],check=True)
    subprocess.run(['ld','-Ttext',hex(CAM),'--defsym',f'orbit_tail={TAIL}','--defsym',f'orbit_store={STORE}','--defsym',f'select_tail={SLOW}','--defsym',f'select_direct={DIRECT}','-o',str(temp/'c.elf'),str(temp/'c.o')],check=True)
    subprocess.run(['objcopy','-O','binary','-j','.text',str(temp/'c.elf'),str(temp/'c.bin')],check=True)
    code=(temp/'c.bin').read_bytes()
assert IDLE+PAGE==CAM and len(code)<PAGE
kotlin=root.parents[1]/'android/app/src/main/java/com/kytyps5/android/library/DemonsSoulsFirstBootPatch.kt'
source=kotlin.read_text()
assert int(re.search(r'CAMERA_CAVE = (0x[0-9a-fA-F]+)L',source)[1],16)==CAM
assert bytes.fromhex(re.search(r'cameraCode = hexBytes\("([a-f0-9]+)"\)',source)[1])==code
assert branch(ORBIT,CAM,len(OFF1)).hex() in source and branch(SELECT,CAM+0x100,len(OFF2)).hex() in source
mm=mmap.mmap(-1,CAM+PAGE,prot=mmap.PROT_READ|mmap.PROT_WRITE|mmap.PROT_EXEC)
base=C.addressof(C.c_char.from_buffer(mm));mm[IDLE:IDLE+PAGE]=b'\xa5'*PAGE;mm[CAM:CAM+len(code)]=code
assert mm[IDLE:IDLE+PAGE]==b'\xa5'*PAGE
# Synthetic ABI wrapper with both branches.
mm[ORBIT:ORBIT+len(OFF1)]=branch(ORBIT,CAM,len(OFF1))
mm[SELECT:SELECT+len(OFF2)]=branch(SELECT,CAM+0x100,len(OFF2))
start=0x7000000
w=bytes.fromhex('4989f1488b07488d1500000000c5f81080c0000000c5f81088e0000000');w=w[:9]+struct.pack('<i',0x40-13)+w[13:]
mm[start:start+len(w)]=w;mm[start+len(w):start+len(w)+5]=branch(start+len(w),ORBIT,5)
mm[TAIL:TAIL+6]=bytes.fromhex('c4c1781111c3')
mm[STORE:STORE+13]=bytes.fromhex('c5f81180f0000000c4c1781101')
mm[STORE+13]=0xc3
run=C.CFUNCTYPE(None,C.c_void_p,C.c_void_p)(base+start)
w=bytes.fromhex('41564989fe498b16c5f81082f0000000');start+=0x100
mm[start:start+len(w)]=w;mm[start+len(w):start+len(w)+5]=branch(start+len(w),SELECT,5)
mm[SLOW:SLOW+5]=bytes.fromhex('31c0415ec3');mm[DIRECT:DIRECT+8]=bytes.fromhex('b801000000415ec3')
select=C.CFUNCTYPE(C.c_int,C.c_void_p)(base+start)
rng=random.Random(937)
for i in range(3000):
    pivot=(*[rng.uniform(-100,100) for _ in range(3)],1)
    offset=(*[rng.uniform(-2,2) for _ in range(3)],0)
    yaw=rng.uniform(-math.pi,math.pi);h=rng.uniform(.2,8)
    delta=(h*math.cos(yaw),rng.uniform(-4,4),h*math.sin(yaw),0)
    r=rng.uniform(.5,8);actual=rng.uniform(.3,8);o,c=state(pivot,offset,delta,r,actual)
    original_delta=sub(vec(o,0xe0),vec(o,0xc0));p=vec(c,0x180);want=min(get(o,0x17c),3.)
    out=F();run(c,out)
    eye=vec(o,0xf0);d=sub(eye,p)
    assert close(vec(o,0xc0),p) and close(vec(o,0xd0),p) and close(vec(c,0x160),p)
    assert close(sub(vec(o,0xe0),p),original_delta,8e-5)
    assert math.isclose(norm(d),want,abs_tol=3e-5) and abs(pitch(d)-35)<.003,(i,d,want,pitch(d))
    assert math.isclose(get(o,0x17c),want,abs_tol=1e-6) and math.isclose(get(o,0x174),min(actual,want),abs_tol=1e-6)
    assert select(c)==1
    for off,buf,val in [(0x75,'c',b'\x00'),(0x74,'c',b'\x08'),(0x120,'c',struct.pack('<f',.1)),(0x12c,'o',b'\x01'),(0x260,'o',b'\x01'),(0x262,'o',b'\x01'),(0x304,'o',struct.pack('<f',.5)),(0x1d4,'o',struct.pack('<f',.5))]:
        a,b=state(pivot,offset,delta,r,actual); buf2=b if buf=='c' else a;buf2[off:off+len(val)]=val;before=a.raw;beforec=b.raw
        run(b,out);assert a.raw==before and b.raw==beforec,(i,off)
    a,b=state(pivot,(30,0,0,0),delta,r,actual);before=a.raw;beforec=b.raw;run(b,out);assert a.raw==before and b.raw==beforec
    a,b=state(pivot,offset,delta,r,actual);put(b,0x180,float('nan'),*pivot[1:]);before=a.raw;beforec=b.raw;run(b,out);assert a.raw==before and b.raw==beforec
    # Preserve #936 range-update behavior and no partial writes on invalid input.
    for off,val in [(0x1a4,1),(0x1a8,.2),(0x1b8,2),(0x1bc,.3)]:put(o,off,val)
    assert select(c)==1 and get(o,0x1a8)==1 and get(o,0x1bc)==2
    put(o,0x1a8,.2);put(o,0x1b8,float('nan'));before=o.raw
    assert select(c)==0 and o.raw==before
    o[0x298]=b'\x01';before=o.raw;assert select(c)==0 and o.raw==before
print('PASS: 3000 randomized close orbits, native radius cap, coherent target, 24000 special/manual guards, invalid target and collision fallback')
if len(sys.argv)>1:
    p=pathlib.Path(sys.argv[1]).read_bytes();assert hashlib.sha256(p).hexdigest()=='d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5'
    for off,va,n in [(0xfe50,0,0x1e7848c),(0x1e8ba80,0x1e7c000,0x6f2af7),(0x257f0e0,0x2570000,0x16a130),(0x26e9790,0x26dc000,0xaf648)]:mm[va:va+n]=p[off:off+n]
    assert mm[ORBIT:ORBIT+len(OFF1)]==OFF1 and mm[SELECT:SELECT+len(OFF2)]==OFF2
    for va,h in re.findall(r'Ps5ExecutableMapping.Probe\(0x([0-9a-f]+)L, hexBytes\("([0-9a-f]+)"\)\)',source.split('private val cameraWitnesses = listOf(')[1].split('private val resolutionData')[0]):
        a=int(va,16); assert mm[a:a+len(h)//2]==bytes.fromhex(h),va
    struct.pack_into('<Q',mm,0x26d22c0,base+CAM+0x2000)
    mm[ORBIT:ORBIT+len(OFF1)]=branch(ORBIT,CAM,len(OFF1));mm[SELECT:SELECT+len(OFF2)]=branch(SELECT,CAM+0x100,len(OFF2))
    orbit=C.CFUNCTYPE(None,C.c_void_p)(base+0x18db30);collision=C.CFUNCTYPE(None,C.c_void_p)(base+0x18de20);camera=C.CFUNCTYPE(None,C.c_void_p)(base+0x18f0d0)
    for i in range(2400):
        t=i/10;pivot=(t*.3,math.sin(t*.3)*3,t*.4,1);yaw=t*.6
        offset=(math.sin(t*2)*1.1,.5*math.cos(t*4),math.cos(t*2)*1.2,0)
        delta=(4*math.cos(yaw),math.sin(t*9)*3,4*math.sin(yaw),0)
        rad=4+1.5*math.sin(t*4)+1.5
        flags=0x80 if i%2 else 0
        actual=rad if i%4 else 1.8
        o,c=state(pivot,offset,delta,rad,actual,flags)
        # Original empty collision path is exercised; real world collision
        # queries are not emulated here and remain unchanged by this patch.
        orbit(c);collision(c);camera(c)
        focus=vec(o,0xc0);eye=vec(o,0x40);d=sub(eye,focus);r=norm(d)
        want=min(3,actual) if flags else 3
        assert close(focus,vec(c,0x180)) and abs(pitch(d)-35)<.004,(i,pitch(d),d)
        assert abs(r-want)<.00012,(i,r,want,flags)
        f=vec(o,0x30);right=vec(o,0x10);up=vec(o,0x20)
        assert abs(abs(sum(x*y for x,y in zip(d[:3],f[:3])))-r)<.00015
        assert abs(sum(x*y for x,y in zip(d[:3],right[:3])))<.00015
        assert abs(sum(x*y for x,y in zip(d[:3],up[:3])))<.00015
    print('PASS: 2400 actual SELF orbit/empty collision/look-at poses, fixed radius, dynamic focus offsets, radial override and closer native distances')
