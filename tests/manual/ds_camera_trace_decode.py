#!/usr/bin/env python3
"""Read DS_CAMERA940 session log or diagnostics ZIP. Never mix transactions."""
import argparse, collections, json, math, re, struct, zipfile
LINE=re.compile(r'\[DS_CAMERA940\] seq=(\d+) ms=(\d+) ctx=([0-9a-f]+) obj=([0-9a-f]+) mask=([0-9a-f]+) stage=(\d+) data=([0-9a-f]+)')
def decode(data):
    if len(data)!=320:raise ValueError('bad stage size')
    def vec(at):return struct.unpack_from('<4f',data,at)
    def scalar(at):return struct.unpack_from('<f',data,at)[0]
    def u32(at):return struct.unpack_from('<I',data,at)[0]
    def delta(a,b):return [x-y for x,y in zip(a[:3],b[:3])]
    def norm(v):return math.sqrt(sum(x*x for x in v))
    pivot=vec(64);eye=vec(144);desired=vec(240);output=vec(256)
    d=delta(eye,pivot);direction=delta(vec(224),vec(192))
    return dict(flags=hex(u32(0)),camera_id=u32(4),collision_ptr=hex(struct.unpack_from('<Q',data,8)[0]),
        input=vec(32),focus=vec(192),pivot=pivot,desired=desired,eye=eye,output=output,
        desired_radius=norm(delta(desired,pivot)),output_radius=norm(delta(output,pivot)),eye_radius=norm(d),
        pitch=math.degrees(math.atan2(d[1],math.hypot(d[0],d[2]))),yaw=math.degrees(math.atan2(d[0],d[2])),
        native_yaw=math.degrees(math.atan2(direction[0],direction[2])),
        aim_error=[sum(x*y for x,y in zip(d,vec(96)[:3])),sum(x*y for x,y in zip(d,vec(112)[:3]))],
        projection_inputs=vec(160),radius_history=vec(272),pitch_bounds=struct.unpack_from('<2f',data,288),
        modes=hex(u32(296)),collision_flags=hex(u32(300)),preemptive=scalar(304),transition=scalar(308),special=hex(u32(312)),alpha=scalar(316))
def transactions(text):
    groups={};invalid=set()
    for m in LINE.finditer(text):
        seq,ms,ctx,obj,mask,st,h=m.groups();key=(int(seq),int(ms),ctx,obj,int(mask,16));st=int(st)
        if st>7 or len(h)!=640 or not (key[-1]&(1<<st)):
            invalid.add(key);continue
        g=groups.setdefault(key,{})
        if st in g and g[st]!=h:invalid.add(key)
        g[st]=h
    for key,g in groups.items():
        expected={i for i in range(8) if key[-1]&(1<<i)}
        if key in invalid or set(g)!=expected or 7 not in g:
            yield dict(key=key,status='INCOMPLETE');continue
        d={i:decode(bytes.fromhex(h)) for i,h in sorted(g.items())}
        yield dict(key=key,status='NORMAL' if set(g)==set(range(8)) else 'ALTERNATE_OR_EARLY_PATH',stages=d)
def main():
    p=argparse.ArgumentParser();p.add_argument('capture');a=p.parse_args()
    if zipfile.is_zipfile(a.capture):
        with zipfile.ZipFile(a.capture) as z:text=z.read('logs/session.log').decode(errors='replace')
    else:
        with open(a.capture,errors='replace') as f:text=f.read()
    for tx in transactions(text):print(json.dumps(tx,allow_nan=True))
if __name__=='__main__':main()
