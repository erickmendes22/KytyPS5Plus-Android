#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Libs::Graphics::YoteiSpirvCompact {
// Narrow SPIR-V transform: compare all unrolled component regions before
// replacing them by a counted loop. No changes to main, descriptors, bounds
// checks, physical load, page lookup or null behavior.
struct Inst { uint16_t op; std::span<const uint32_t> a; };
struct Stats { uint32_t helpers=0, old_scalar_bodies=0, new_scalar_bodies=0, call_sites=0; };
inline void Emit(std::vector<uint32_t>& dst,uint16_t op,std::span<const uint32_t> args) {
    dst.push_back((uint32_t(args.size()+1u)<<16u)|op);
    dst.insert(dst.end(),args.begin(),args.end());
}
inline void Emit(std::vector<uint32_t>& dst,uint16_t op,std::initializer_list<uint32_t> args) {
    Emit(dst,op,std::span<const uint32_t>(args.begin(),args.size()));
}
inline bool Parse(std::span<const uint32_t> module,std::vector<Inst>& ins) {
    if(module.size()<5 || module[0]!=0x07230203u || module[3]==0) return false;
    for(size_t i=5;i<module.size();) {
        const auto n=module[i]>>16u;
        if(!n || n>module.size()-i) return false;
        ins.push_back({uint16_t(module[i]&65535u),module.subspan(i+1,n-1)});i+=n;
    }
    return true;
}
inline bool Name(const Inst& i,std::string_view s) {
    if(i.op!=5 || i.a.size()<2) return false;
    const auto* p=reinterpret_cast<const char*>(i.a.data()+1);
    const auto n=(i.a.size()-1)*4;
    return s.size()<n && p[s.size()]=='\0' && std::memcmp(p,s.data(),s.size())==0;
}
inline int ResultIndex(const Inst& i) {
    switch(i.op) {
        case 248:return i.a.size()==1?0:-2;
        case 249:case 250:case 247:return -1;
        case 130:case 167:case 169:case 170:case 171:case 174:case 176:case 178:
        case 245:case 57:case 120:case 61:return i.a.size()>=2?1:-2;
        default:return -2;
    }
}
inline bool IsLiteral(const Inst& i,size_t k) {
    return (i.op==247 && k==1) || (i.op==61 && k>=3);
}
inline uint32_t Remap(const std::unordered_map<uint32_t,uint32_t>& map,uint32_t id) {
    const auto it=map.find(id);return it==map.end()?id:it->second;
}
inline bool SameRegion(std::span<const Inst> a,std::span<const Inst> b,
                       std::unordered_map<uint32_t,uint32_t> map) {
    if(a.size()!=b.size()) return false;
    for(size_t j=0;j<a.size();++j) {
        if(a[j].op!=b[j].op || a[j].a.size()!=b[j].a.size()) return false;
        const auto k=ResultIndex(a[j]);if(k==-2) return false;
        if(k>=0 && !map.emplace(a[j].a[k],b[j].a[k]).second) return false;
    }
    for(size_t j=0;j<a.size();++j) for(size_t k=0;k<a[j].a.size();++k)
        if((IsLiteral(a[j],k)?a[j].a[k]:Remap(map,a[j].a[k]))!=b[j].a[k]) return false;
    return true;
}
inline uint32_t Const(std::span<const Inst> globals,uint32_t type,uint32_t value,bool wide=false) {
    for(const auto& i:globals) if(i.op==43 && i.a.size()==(wide?4u:3u) &&
        i.a[0]==type && i.a[2]==value && (!wide || i.a[3]==0)) return i.a[1];
    return 0;
}
inline bool RewriteHelper(std::span<const Inst> globals,std::span<const Inst> f,
        uint32_t components,uint32_t bda,uint32_t& next,std::vector<uint32_t>& constants,
        std::vector<uint32_t>& body,std::vector<uint32_t>& removed,Stats& stats) {
    if(f.size()<16 || f[0].op!=54 || f[0].a.size()!=4 || f[9].op!=248 ||
       f[9].a.size()!=1 || f[1].a.size()!=2 ||
       f.back().op!=56 || f[f.size()-2].op!=254 || f[f.size()-3].op!=80) return false;
    const auto& composite=f[f.size()-3].a;
    if(composite.size()!=components+2u || composite[0]!=f[0].a[0] ||
       f[f.size()-2].a.size()!=1 || f[f.size()-2].a[0]!=composite[1]) return false;
    const auto vec=composite[0];const auto u32=f[1].a[0];
    for(size_t k=1;k<=8;++k) if(f[k].op!=55 || f[k].a.size()!=2 || f[k].a[0]!=u32) return false;
    std::array<size_t,4> ends{};
    for(uint32_t c=0;c<components;++c) {
        for(size_t j=10;j+3<f.size();++j)
            if(f[j].op==245 && f[j].a.size()==6 && f[j].a[1]==composite[2+c]) ends[c]=j;
        if(!ends[c] || (c && ends[c]<=ends[c-1]+2)) return false;
    }
    const auto length=ends[1]-ends[0]-2u;
    if(length!=37 || ends[0]+1u<length || ends[components-1]!=f.size()-4) return false;
    const auto start=ends[0]+1-length;
    if(start<=10 || f[start-1].op!=199 || f[start-1].a.size()!=4) return false;
    const auto base=f[start-1].a[1],u64=f[start-1].a[0],offset=f[6].a[1];
    const auto entry=f[9].a[0];const auto first=f.subspan(start,length);
    if(first[0].op!=176 || first[0].a.size()!=4) return false;
    const auto boolean=first[0].a[0];
    const auto zero=Const(globals,u32,0),one=Const(globals,u32,1),four=Const(globals,u32,4),limit=Const(globals,u32,components);
    if(!zero || !one || !four || !limit || !bda) return false;
    uint32_t calls=0;
    for(const auto& i:first) if(i.op==57) {
        if(i.a.size()!=4 || i.a[2]!=bda || i.a[3]!=base) return false;
        ++calls;
    }
    if(calls!=1) return false;
    for(uint32_t c=1;c<components;++c) {
        const auto at=ends[c-1]+1;
        if(ends[c]-at+1!=length+2 || f[at].op!=128 || f[at+1].op!=128 ||
           f[at].a.size()!=4 || f[at+1].a.size()!=4) return false;
        auto a=f[at].a;auto o=f[at+1].a;
        if(a[0]!=u64 || a[2]!=base || a[3]!=Const(globals,u64,4*c,true) || !a[3] ||
           o[0]!=u32 || o[2]!=offset || o[3]!=Const(globals,u32,4*c) || !o[3] ||
           f[ends[c-1]-1].op!=248 || f[ends[c-1]-1].a.size()!=1) return false;
        if(!SameRegion(first,f.subspan(at+2,length),{{base,a[1]},{offset,o[1]},
                       {entry,f[ends[c-1]-1].a[0]}})) return false;
        removed.push_back(a[1]);removed.push_back(o[1]);
        for(const auto& i:f.subspan(at+2,length)) {
            const auto k=ResultIndex(i);if(k>=0) removed.push_back(i.a[k]);
        }
    }
    removed.push_back(composite[1]);
    for(size_t j=0;j<start;++j) Emit(body,f[j].op,f[j].a);
    const auto null_vec=next++,header=next++,loop_body=next++,cont=next++,merge=next++;
    const auto idx=next++,vec_phi=next++,inc=next++,updated=next++,more=next++;
    const auto disp=next++,dynamic_offset=next++,disp64=next++,dynamic_address=next++;
    Emit(constants,46,{vec,null_vec}); // OpConstantNull
    Emit(body,249,{header});Emit(body,248,{header});
    Emit(body,245,{u32,idx,zero,entry,inc,cont});
    Emit(body,245,{vec,vec_phi,null_vec,entry,updated,cont});
    Emit(body,176,{boolean,more,idx,limit});
    Emit(body,246,{merge,cont,2}); // DontUnroll
    Emit(body,250,{more,loop_body,merge});Emit(body,248,{loop_body});
    Emit(body,132,{u32,disp,idx,four});Emit(body,128,{u32,dynamic_offset,offset,disp});
    Emit(body,113,{u64,disp64,disp});Emit(body,128,{u64,dynamic_address,base,disp64});
    const std::unordered_map<uint32_t,uint32_t> map{{base,dynamic_address},{offset,dynamic_offset},{entry,loop_body}};
    for(const auto& i:first) {
        std::vector<uint32_t> args(i.a.begin(),i.a.end());
        for(size_t k=0;k<args.size();++k) if(!IsLiteral(i,k)) args[k]=Remap(map,args[k]);
        Emit(body,i.op,args);
    }
    Emit(body,78,{vec,updated,vec_phi,composite[2],idx}); // VectorInsertDynamic
    Emit(body,249,{cont});Emit(body,248,{cont});Emit(body,128,{u32,inc,idx,one});
    Emit(body,249,{header});Emit(body,248,{merge});Emit(body,254,{vec_phi});Emit(body,56,{});
    ++stats.helpers;stats.old_scalar_bodies+=components;++stats.new_scalar_bodies;
    return true;
}
inline bool Rewrite(std::vector<uint32_t>& module,Stats& stats) {
    std::vector<Inst> ins; if(!Parse(module,ins) || ins.empty() || ins.back().op!=56) return false;
    uint32_t x3=0,x4=0,bda=0;size_t first=ins.size();
    for(size_t j=0;j<ins.size();++j) {
        const auto& i=ins[j];if(i.op==54) {first=j;break;}
        if(Name(i,"load_indirect_buffer_32x3")) x3=i.a[0];
        if(Name(i,"load_indirect_buffer_32x4")) x4=i.a[0];
        if(Name(i,"get_bda_pointer")) bda=i.a[0];
    }
    if(!x3 || !x4 || !bda || first==ins.size() || module[3]>UINT32_MAX-64u) return false;
    uint32_t next=module[3];Stats st{};
    std::vector<uint32_t> constants,body,removed;body.reserve(module.size()-5);
    const auto globals=std::span<const Inst>(ins).first(first);
    for(size_t j=first;j<ins.size();) {
        const auto& i=ins[j];
        if(i.op==54 && i.a.size()==4 && (i.a[1]==x3 || i.a[1]==x4)) {
            size_t end=j+1;while(end<ins.size() && ins[end].op!=56) ++end;
            if(end==ins.size() || !RewriteHelper(globals,std::span<const Inst>(ins).subspan(j,end-j+1),
                   i.a[1]==x3?3u:4u,bda,next,constants,body,removed,st)) return false;
            j=end+1;continue;
        }
        if(i.op==57 && i.a.size()>=3 && (i.a[2]==x3 || i.a[2]==x4)) ++st.call_sites;
        Emit(body,i.op,i.a);++j;
    }
    if(st.helpers!=2 || st.call_sites!=504) return false;
    // Removed local ids must not have debug/annotation references in the
    // global section. Exact content fingerprint also guards all nonlocal uses.
    for(const auto& i:globals) if(i.op==5 || i.op==6 || i.op==71 || i.op==72)
        if(!i.a.empty() && std::find(removed.begin(),removed.end(),i.a[0])!=removed.end()) return false;
    std::vector<uint32_t> out(module.begin(),module.begin()+5);out[3]=next;
    out.reserve(module.size());for(const auto& i:globals) Emit(out,i.op,i.a);
    out.insert(out.end(),constants.begin(),constants.end());out.insert(out.end(),body.begin(),body.end());
    if(out.size()>=module.size()) return false;
    module.swap(out);stats=st;return true;
}
} // namespace Libs::Graphics::YoteiSpirvCompact
