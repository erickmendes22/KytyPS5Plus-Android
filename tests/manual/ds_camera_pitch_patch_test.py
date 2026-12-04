#!/usr/bin/env python3
"""Executable guest camera contract; optional local original SELF and #938 cave.
Run on x86-64 Linux with AVX/FMA and binutils. No game bytes are distributed.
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

CAM, IDLE, PAGE = 0x8004000, 0x8000000, 0x4000
ORBIT, SELECT = 0x18db5e, 0x18f106
TAIL, STORE, SLOW, DIRECT, LOOK, AFTER = 0x18db67, 0x18de04, 0x18f113, 0x18f965, 0x18fc00, 0x18fac2
OFF1 = bytes.fromhex('c5f05cd0c5fa104a0c')
OFF2 = bytes.fromhex('80ba2c010000000f8552080000')
OLD_RADIUS, OLD_RADIAL = 0x18dce4, 0x18fa5d
OFFR = bytes.fromhex('c5fa10a07c010000')
OFF3 = bytes.fromhex('c4e279188874010000')
F = C.c_float * 4
SIN, COS = math.sin(math.radians(35)), math.cos(math.radians(35))
def branch(src, dst, size):
    return b'\xe9' + struct.pack('<i', dst-src-5) + b'\x90'*(size-5)
def put(buf, off, *vals): struct.pack_into('<'+'f'*len(vals), buf, off, *vals)
def vec(buf, off): return struct.unpack_from('<4f', buf, off)
def get(buf, off): return struct.unpack_from('<f', buf, off)[0]
def addr(buf): return C.addressof(buf)
def sub(a,b): return tuple(x-y for x,y in zip(a,b))
def add(a,b): return tuple(x+y for x,y in zip(a,b))
def norm(v): return math.sqrt(sum(x*x for x in v[:3]))
def pitch(v): return math.degrees(math.atan2(v[1],math.hypot(v[0],v[2])))
def yaw(v): return math.degrees(math.atan2(v[0],v[2]))
def close(a,b,eps=3e-5): return all(math.isclose(x,y,rel_tol=eps,abs_tol=eps) for x,y in zip(a,b))
def dot(a,b): return sum(x*y for x,y in zip(a[:3],b[:3]))
def expected(pivot, direction, radius):
    h=math.hypot(direction[0],direction[2])
    return add(pivot,(radius*COS*direction[0]/h,radius*SIN,radius*COS*direction[2]/h,0))
def state(pivot, offset, direction, radius, actual, flags=0):
    o=C.create_string_buffer(0x800);c=C.create_string_buffer(0x800)
    struct.pack_into('<Q',c,0,addr(o));c[0x75]=b'\x02';c[0x74]=bytes([flags])
    put(o,0x1d4,1.5);put(o,0x1d8,-1.5);put(o,0x17c,radius);put(o,0x174,actual);put(o,0x178,radius);put(o,0x2f8,-1)
    t=add(pivot,offset)
    put(o,0xb0,*pivot);put(c,0x180,*pivot);put(c,0x160,*t);put(o,0xc0,*t);put(o,0xd0,*t);put(o,0xe0,*add(t,direction))
    put(o,0xa0,*pivot);put(o,0x100,*add(t,direction));put(c,0x44,.1)
    put(o,0x194,.5);put(o,0x1a0,.5);put(o,0x1ac,0)
    return o,c

root=pathlib.Path(__file__).resolve().parent
with tempfile.TemporaryDirectory() as temp:
    temp=pathlib.Path(temp)
    subprocess.run(['as','--64','-o',str(temp/'c.o'),str(root/'ds_camera_pitch_patch.S')],check=True)
    defs={'orbit_tail':TAIL,'orbit_store':STORE,'select_tail':SLOW,'select_direct':DIRECT,'native_look':LOOK,'after_radial':AFTER}
    subprocess.run(['ld','-Ttext',hex(CAM),*[f'--defsym={k}={v:#x}' for k,v in defs.items()],'-o',str(temp/'c.elf'),str(temp/'c.o')],check=True)
    subprocess.run(['objcopy','-O','binary','-j','.text',str(temp/'c.elf'),str(temp/'c.bin')],check=True)
    code=(temp/'c.bin').read_bytes()
assert IDLE+PAGE==CAM and len(code)==1580 and len(code)<PAGE
kotlin=root.parents[1]/'android/app/src/main/java/com/kytyps5/android/library/DemonsSoulsFirstBootPatch.kt'
source=kotlin.read_text() if kotlin.exists() else None
patches=[(ORBIT,OFF1,branch(ORBIT,CAM,len(OFF1))),(SELECT,OFF2,branch(SELECT,CAM+0x140,len(OFF2)))]
if source:
    assert bytes.fromhex(re.search(r'cameraCode = hexBytes\("([a-f0-9]+)"\)',source)[1])==code
    for site,off,on in patches: assert off.hex() in source and on.hex() in source
mm=mmap.mmap(-1,CAM+PAGE,prot=mmap.PROT_READ|mmap.PROT_WRITE|mmap.PROT_EXEC)
base=addr(C.c_char.from_buffer(mm));mm[IDLE:IDLE+PAGE]=b'\xa5'*PAGE
mm[CAM:CAM+len(code)]=code
assert mm[IDLE:IDLE+PAGE]==b'\xa5'*PAGE
for site,off,on in patches: mm[site:site+len(on)]=on
# ABI wrapper runs the real first hook. rax=obj, rdx=zero vector, r9=output.
start=0x7000000
w=bytes.fromhex('4989f1488b07488d1500000000c5f81080c0000000c5f81088e0000000');w=w[:9]+struct.pack('<i',0x40-13)+w[13:]
mm[start:start+len(w)]=w;mm[start+len(w):start+len(w)+5]=branch(start+len(w),ORBIT,5)
mm[TAIL:TAIL+6]=bytes.fromhex('c4c1781111c3')
# On fixed path, write only native f0 and return the eye in the wrapper output.
mm[STORE:STORE+13]=bytes.fromhex('c5f81180f0000000c4c1781101');mm[STORE+13]=0xc3
run=C.CFUNCTYPE(None,C.c_void_p,C.c_void_p)(base+start)
rng=random.Random(939)
for i in range(3000):
    p=(*[rng.uniform(-150,150) for _ in range(3)],1)
    offset=(*[rng.uniform(-2,2) for _ in range(3)],0)
    theta=rng.uniform(-math.pi,math.pi);h=rng.uniform(.2,8)
    d=(h*math.cos(theta),rng.uniform(-4,4),h*math.sin(theta),0)
    r=rng.uniform(.5,8);a=rng.uniform(.5,8)
    o,c=state(p,offset,d,r,a);before=o.raw;beforec=c.raw
    direction=sub(vec(o,0xe0),vec(o,0xc0));pivot=vec(c,0x180)
    out=F();run(c,out)
    assert close(out,expected(pivot,direction,3)) and abs(norm(sub(vec(o,0xf0),pivot))-3)<3e-5
    assert o.raw[:0xf0]==before[:0xf0] and o.raw[0x100:]==before[0x100:] and c.raw==beforec
    # Test positive native preemptive samples and negative sentinel.
    struct.pack_into('<Q',c,0x10,1);c[0x74]=b'\x20';sample=rng.uniform(.3,6);put(o,0x2f8,sample)
    b1=o.raw;b2=c.raw;run(c,out)
    assert close(out,expected(pivot,direction,min(3,sample)))
    assert o.raw[:0xf0]==b1[:0xf0] and o.raw[0x100:]==b1[0x100:] and c.raw==b2
    c[0x74]=b'\x00';struct.pack_into('<Q',c,0x10,0)
    # These modes must preserve the original direction and do not write any object field.
    for field,buf,val in [(0x75,c,b'\x00'),(0x74,c,b'\x08'),(0x120,c,struct.pack('<f',.1)),(0x12c,o,b'\x01'),(0x260,o,b'\x01'),(0x262,o,b'\x01'),(0x304,o,struct.pack('<f',.5)),(0x1d4,o,struct.pack('<f',.5))]:
        old=buf[field:field+len(val)];buf[field:field+len(val)]=val;b1=o.raw;b2=c.raw;run(c,out)
        assert close(out,direction) and o.raw==b1 and c.raw==b2,(i,field)
        buf[field:field+len(val)]=old
    # Fallback for invalid/very distant pivot and invalid radius.
    for bad in ((float('nan'),p[1],p[2],1),(p[0]+30,p[1],p[2],1),(p[0],p[1],p[2],0)):
        put(c,0x180,*bad);b1=o.raw;b2=c.raw;run(c,out)
        assert close(out,(direction[0],math.hypot(direction[0],direction[2])*math.tan(math.radians(35)),direction[2],0))
        assert o.raw==b1 and c.raw==b2
print('PASS: 3000 neutral orbits, 3000 preemptive samples, 24000 mode guards, 9000 invalid pivot fallbacks')

if len(sys.argv)>1:
    data=pathlib.Path(sys.argv[1]).read_bytes()
    assert hashlib.sha256(data).hexdigest()=='d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5'
    for off,va,n in [(0xfe50,0,0x1e7848c),(0x1e8ba80,0x1e7c000,0x6f2af7),(0x257f0e0,0x2570000,0x16a130),(0x26e9790,0x26dc000,0xaf648)]: mm[va:va+n]=data[off:off+n]
    for site,off,on in patches: assert mm[site:site+len(off)]==off
    if source:
        for va,h in re.findall(r'Ps5ExecutableMapping.Probe\(0x([0-9a-f]+)L, hexBytes\("([0-9a-f]+)"\)\)',source.split('private val cameraWitnesses = listOf(')[1].split('private val resolutionData')[0]):
            va=int(va,16);sig=bytes.fromhex(h);assert data[0xfe50+va:0xfe50+va+len(sig)]==sig,hex(va)
    struct.pack_into('<Q',mm,0x26d22c0,base+CAM+0x2000)
    libm=C.CDLL('libm.so.6');struct.pack_into('<Q',mm,0x26d2648,C.cast(libm.powf,C.c_void_p).value)
    orbit=C.CFUNCTYPE(None,C.c_void_p)(base+0x18db30)
    collision=C.CFUNCTYPE(None,C.c_void_p)(base+0x18de20)
    camera=C.CFUNCTYPE(None,C.c_void_p)(base+0x18f0d0)
    look=C.CFUNCTYPE(None,C.c_void_p,C.c_void_p,C.c_void_p)(base+LOOK)
    finalize=C.CFUNCTYPE(C.c_uint8,C.c_void_p)(base+0x190c80)
    validate=C.CFUNCTYPE(C.c_uint8,C.c_void_p)(base+0x190dd0)
    start=0x7000200;prefix=bytes.fromhex('534889fb488b03');raw=mm[0x18c4da:0x18c52b];w=prefix+raw+b'\x5b\xc3';mm[start:start+len(w)]=w
    translate=C.CFUNCTYPE(None,C.c_void_p)(base+start)
    def install(mode):
        for site,off,on in patches: mm[site:site+len(off)]=off
        mm[OLD_RADIUS:OLD_RADIUS+len(OFFR)]=OFFR;mm[OLD_RADIAL:OLD_RADIAL+len(OFF3)]=OFF3
        if mode=='new':
            mm[CAM:CAM+len(code)]=code
            for site,off,on in patches: mm[site:site+len(on)]=on
        elif mode=='old':
            old=pathlib.Path(sys.argv[2]).read_bytes();assert len(old)==1148
            mm[CAM:CAM+len(old)]=old
            for site,off,on in patches: mm[site:site+len(on)]=on
            mm[OLD_RADIUS:OLD_RADIUS+len(OFFR)]=bytes.fromhex('c57829fc90909090')
            mm[OLD_RADIAL:OLD_RADIAL+len(OFF3)]=branch(OLD_RADIAL,CAM+0x380,len(OFF3))
    # Old #938 contract demonstrably fails in ordinary neutral movement with
    # variable native radius/offset, even though no real collision is present.
    if len(sys.argv)>2 and sys.argv[2]!='-':
        install('old');dist=[];errors=[]
        for i in range(480):
            t=i*.02;p=(t,math.sin(t),t*.4,1);offset=(.7*math.sin(t*3),.15,.6*math.cos(t*2),0);d=(3,math.sin(t),4,0)
            r=3.6+2.1*math.sin(t*4);a=2.1+.8*math.cos(t*7)
            o,c=state(p,offset,d,r,a,0x80 if i%2 else 0)
            orbit(c);collision(c);camera(c)
            eye=vec(o,0x40);delta=sub(eye,vec(c,0x180));dist.append(norm(delta));errors.append(abs(dot(delta,vec(o,0x10))))
        print('OLD #938: 480 poses, actual eye-pivot radius %.6f..%.6f, max lateral aim error %.6f'%(min(dist),max(dist),max(errors)))
        assert max(dist)-min(dist)>1 and max(errors)>.1
    install('new')
    # Compare native look-at to an independent geometric oracle, including
    # native finalizer feedback and history carried across the full sequence.
    o,c=state((0,0,0,1),(.3,.1,-.4,0),(2,0,4,0),4,4)
    max_radius_error=max_pitch_error=max_yaw_error=max_aim_error=0
    distances=[]
    for i in range(4800):
        t=i*.02;p=(.2*t,math.sin(t)*2,.3*t,1);offset=(.6*math.sin(t*2),.2*math.cos(t),.7*math.cos(t*3),0)
        prev=vec(c,0x180);target=add(p,offset)
        put(o,0xb0,*p);put(c,0x180,*p);put(o,0xa0,*p);put(c,0x160,*target);put(o,0xc0,*target);put(o,0xd0,*target)
        put(o,0x90,*sub(p,prev));put(c,0x260,0,0,0,0);put(c,0x90,1)
        put(o,0x17c,3.6+2.1*math.sin(t*4));put(o,0x174,2.1+.8*math.cos(t*7));put(o,0x178,4.)
        c[0x74]=b'\x80' if i%2 else b'\x00';c[0x75]=b'\x02';put(o,0x2f8,-1)
        # Real native translation slice preserves e0; no test resets it.
        translate(c);p=vec(c,0x180);direction=sub(vec(o,0xe0),vec(o,0xc0));want=expected(p,direction,3)
        before=o.raw;beforec=c.raw
        orbit(c);assert close(vec(o,0xf0),want)
        assert o.raw[:0xf0]==before[:0xf0] and o.raw[0x100:]==before[0x100:] and c.raw==beforec
        collision(c);assert o[0x298]==b'\x00'
        for off,val in [(0x1a4,1),(0x1a8,.2),(0x1b8,2),(0x1bc,.3)]:put(o,off,val)
        before=o.raw;beforec=c.raw
        camera(c)
        assert o[0xc0:0xf0]==before[0xc0:0xf0] and o[0x174:0x180]==before[0x174:0x180] and c.raw==beforec
        assert get(o,0x1a8)==1 and get(o,0x1bc)==2
        eye=vec(o,0x40);delta=sub(eye,p);distances.append(norm(delta))
        max_radius_error=max(max_radius_error,abs(norm(delta)-3));max_pitch_error=max(max_pitch_error,abs(pitch(delta)-35))
        max_yaw_error=max(max_yaw_error,abs((yaw(delta)-yaw(direction)+180)%360-180))
        max_aim_error=max(max_aim_error,abs(dot(delta,vec(o,0x10))),abs(dot(delta,vec(o,0x20))))
        assert close(eye,want) and close(vec(o,0x100),eye)
        ref=C.create_string_buffer(64);look(addr(ref),F(*eye),F(*p));assert o[0x10:0x50]==ref.raw
        assert finalize(c)==1 and validate(c)==1
        assert close(vec(o,0x40),eye)
    assert max_radius_error<.0002 and max_pitch_error<.005 and max_yaw_error<.005 and max_aim_error<.0002
    print('NEW: 4800 consecutive native translations/orbit/empty collision/look-at/finalizer; radius %.6f..%.6f; errors radius %.8f pitch %.6f yaw %.6f aim %.8f'%(min(distances),max(distances),max_radius_error,max_pitch_error,max_yaw_error,max_aim_error))
    # Compare preemptive sample handling and native 174 overwrite by finalizer.
    for i in range(1200):
        p=(i*.02,math.sin(i*.03),i*.01,1);d=(3,0,4,0);sample=.4+5*(i%100)/99
        o,c=state(p,(.4,.1,-.2,0),d,5,1.1,0xa0)
        struct.pack_into('<Q',c,0x10,1);put(o,0x2f8,sample)
        orbit(c);collision(c);camera(c);eye=vec(o,0x40);delta=sub(eye,vec(c,0x180));want=min(3,sample)
        assert abs(norm(delta)-want)<.00015 and abs(pitch(delta)-35)<.005 and abs(dot(delta,vec(o,0x10)))<.0001
        assert finalize(c)==1 and abs(get(o,0x174)-want)<.00015
    print('PASS: 1200 preemptive collision-distance consumer cases; only genuine shorter native sample affects fixed radius')
    # Native special modes and primary-collision selector bypass must match
    # original code at the exact same f0 and state (world queries not mocked).
    for i in range(240):
        p=(i*.01,0,i*.02,1);d=(3,0,4,0);o,c=state(p,(0,0,0,0),d,5,2,0x80)
        # Simulate an already-resolved closer eye with primary collision flag.
        put(o,0xf0,p[0]+.5,p[1]+.6,p[2]+.8,1);o[0x298]=b'\x01'
        ref,rc=state(p,(0,0,0,0),d,5,2,0x80);C.memmove(ref,o,len(o));C.memmove(rc,c,len(c));struct.pack_into('<Q',rc,0,addr(ref))
        install('native');camera(rc)
        install('new');camera(c)
        assert o.raw==ref.raw and c.raw[8:]==rc.raw[8:],i
    print('PASS: 240 resolved-collision fallback comparisons byte-identical to original camera')

    # #940 live divergence: flag 1 can remain set across an unchanged f0.
    # Keep the exact prior selector available for a controlled A/B.
    old940=bytearray(code)
    old940[0x19f:0x1ac]=bytes.fromhex('80ba98020000000f85b1010000')
    old940[0x293:0x29b]=bytes.fromhex('c5f85c8ac0000000')
    old940[0x380:0x396]=b'\x90'*22
    assert hashlib.sha256(old940).hexdigest()=='6b1fc5d6e6a620ca4f2f6657e11cba9c8e5df036687c406ded3ae2a0c8960b19'
    # Branch-return wrapper tests the selector without executing unrelated
    # game interpolation with missing live operands. No fabricated raycasts.
    start=0x7000100
    w=bytes.fromhex('41564989fe498b16c5f81082f0000000')
    mm[start:start+len(w)]=w
    mm[start+len(w):start+len(w)+5]=branch(start+len(w),CAM+0x140,5)
    select=C.CFUNCTYPE(C.c_uint8,C.c_void_p)(base+start)
    def select_install(payload):
        mm[CAM:CAM+len(payload)]=payload
        for off,value in [(0x358,1),(0x35d,0),(0x5cf,2)]:
            mm[CAM+off:CAM+off+5]=bytes([0xb0,value,0x41,0x5e,0xc3])
    def replay_one(o,c):
        pivot=vec(c,0x180);eye=vec(o,0xf0);delta=sub(eye,pivot)
        select_install(old940);assert select(c)==0
        select_install(code);assert select(c)==2
        for off,val in [(0x1a4,1),(0x1a8,.25),(0x1b8,2),(0x1bc,.5)]:put(o,off,val)
        before=o.raw;beforec=c.raw
        install('new');camera(c)
        ref=C.create_string_buffer(64);look(addr(ref),F(*eye),F(*pivot))
        assert o[0x10:0x50]==ref.raw and vec(o,0x100)==eye
        assert o[0x298]==b'\x01' and o[0xc0:0x100]==before[0xc0:0x100] and c.raw==beforec
        assert o[0x50:0x60]==before[0x50:0x60] and get(o,0x1a8)==1 and get(o,0x1bc)==2
        assert finalize(c)==1 and validate(c)==1 and vec(o,0x40)==eye
        # Any uncertified changed radius with collision flag must fall back.
        for scale in (.5,1.2):
            put(o,0xf0,*(x+scale*y for x,y in zip(pivot,delta)))
            select_install(code);assert select(c)==0
        put(o,0xf0,*eye)
        for off,buf,value in [(0x120,c,struct.pack('<f',.1)),(0x304,o,struct.pack('<f',.5)),(0x260,o,b'\x01'),(0x298,o,b'\x02')]:
            saved=buf[off:off+len(value)];buf[off:off+len(value)]=value
            select_install(code);assert select(c)==0
            buf[off:off+len(value)]=saved
        install('new')
        return norm(delta),pitch(delta)
    for i in range(1200):
        t=i*.02;p=(t,math.sin(t),t*.2,1);d=(3,math.sin(t),4,0)
        o,c=state(p,(.35,.1,-.1,0),d,4.5,3.2,0xe7)
        c[0x75]=b'\xb3'
        struct.pack_into('<Q',c,0x10,1);put(o,0x2f8,2.6767 if i%10==0 else 4.5)
        orbit(c);o[0x298]=b'\x01'
        r,a=replay_one(o,c)
        assert abs(r-min(3,get(o,0x2f8)))<.0002 and abs(a-35)<.005
    print('PASS: 1200 flag=1 fixed-pose cases; 2400 altered-collision outcomes; 4800 special/invalid guards')
    # Optional real #940 diagnostic fixture. A third positional argument is
    # the old #938 cave, fourth the #940 ZIP (use "-" to skip #938).
    if len(sys.argv)>3:
        import zipfile,collections
        with zipfile.ZipFile(sys.argv[3]) as z: capture=z.read('logs/session.log').decode(errors='replace')
        pattern=re.compile(r'\[DS_CAMERA940\] seq=(\d+) ms=(\d+) ctx=([0-9a-f]+) obj=([0-9a-f]+) mask=([0-9a-f]+) stage=(\d+) data=([0-9a-f]+)')
        groups=collections.defaultdict(dict)
        for m in pattern.finditer(capture):
            seq,ms,ctx,obj,mask,stage,h=m.groups();key=(int(seq),ms,ctx,obj,mask)
            groups[key][int(stage)]=bytes.fromhex(h)
        count=0;rs=[];ps=[]
        for key,st in groups.items():
            if key[-1]!='ff' or set(st)!=set(range(8)) or any(len(x)!=320 for x in st.values()):continue
            b=st[3]
            o=C.create_string_buffer(0x800);c=C.create_string_buffer(0x800)
            struct.pack_into('<Q',c,0,addr(o));c[0x74:0x78]=b[:4];c[0x18:0x1c]=b[4:8]
            struct.pack_into('<Q',c,0x10,int(bool(struct.unpack_from('<Q',b,8)[0])))
            for at,src in [(0x44,16),(0x120,32),(0x160,48),(0x180,64),(0x190,80)]:c[at:at+16]=b[src:src+16]
            for at,src in [(0x10,96),(0x20,112),(0x30,128),(0x40,144),(0x50,160),(0xb0,176),(0xc0,192),(0xd0,208),(0xe0,224),(0xf0,240),(0x100,256),(0x174,272)]:o[at:at+16]=b[src:src+16]
            o[0x1d4:0x1dc]=b[288:296]
            for at,src in [(0x260,296),(0x298,300),(0x2f8,304),(0x304,308),(0x12c,312),(0x2ec,316)]:o[at:at+4]=b[src:src+4]
            if o[0x12c]!=b'\x00':
                select_install(old940);prior=select(c);select_install(code);assert prior==select(c)
                install('new');continue
            if o[0x298]!=b'\x01' or st[2][240:256]!=b[240:256]:continue
            r,a=replay_one(o,c);rs.append(r);ps.append(a);count+=1
        assert count>0
        print('LIVE REPLAY: %d unchanged collision outputs, radius %.6f..%.6f pitch %.6f..%.6f'%(count,min(rs),max(rs),min(ps),max(ps)))
