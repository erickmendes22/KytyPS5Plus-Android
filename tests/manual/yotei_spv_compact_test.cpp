#include "graphics/host_gpu/renderer/pipeline/yoteiSpirvCompact.h"
#include <cassert>
#include <fstream>
#include <string>
#include <utility>
using namespace Libs::Graphics::YoteiSpirvCompact;

// Independent synthetic fixture. It has the same unrolled CFG contract as
// the witnessed helpers, but no game code or descriptors.
struct Fixture {
    std::vector<uint32_t> w{0x07230203,0x00010300,0,0,0};
    uint32_t next=1;
    uint32_t id(){return next++;}
    void op(uint16_t opcode,std::initializer_list<uint32_t> args){Emit(w,opcode,args);}
    void name(uint32_t target,const char* s){
        std::vector<uint32_t> a(1+(std::strlen(s)+4)/4,0);a[0]=target;
        std::memcpy(a.data()+1,s,std::strlen(s));Emit(w,5,a);
    }
    uint32_t value(uint16_t opcode,uint32_t type,std::initializer_list<uint32_t> args){
        const auto v=id();std::vector<uint32_t> a{type,v};a.insert(a.end(),args);Emit(w,opcode,a);return v;
    }
    void save(const std::string& file) const {
        std::ofstream o(file,std::ios::binary);o.write(reinterpret_cast<const char*>(w.data()),w.size()*4);assert(o.good());
    }
};
struct Types {
    uint32_t u32,u64,boolean,vec3,vec4,bda,fn3,fn4;
    std::array<uint32_t,13> c{};
    std::array<uint32_t,4> wide{};
    uint32_t mask;
};
void helper(Fixture& f,const Types& t,uint32_t fn,uint32_t components,bool corrupt) {
    const auto vec=components==3?t.vec3:t.vec4,signature=components==3?t.fn3:t.fn4;
    f.op(54,{vec,fn,0,signature});
    std::array<uint32_t,8> p{};for(auto& x:p){x=f.id();f.op(55,{t.u32,x});}
    auto predecessor=f.id();f.op(248,{predecessor});
    const auto wide=f.value(113,t.u64,{p[0]});
    const auto base=f.value(199,t.u64,{wide,t.mask});
    std::vector<uint32_t> result{vec,f.id()};
    for(uint32_t c=0;c<components;++c){
        const auto addr=c?f.value(128,t.u64,{base,t.wide[c]}):base;
        const auto off=c?f.value(128,t.u32,{p[5],t.c[4*c]}):p[5];
        auto bound=f.value(176,t.boolean,{off,p[1]});
        for(uint32_t i=0;i<21;++i)bound=f.value(167,t.boolean,{bound,bound});
        const auto outer_body=f.id(),outer_merge=f.id(),inner_body=f.id(),inner_merge=f.id();
        f.op(247,{outer_merge,0});f.op(250,{bound,outer_body,outer_merge});f.op(248,{outer_body});
        const auto ptr=f.value(57,t.u64,{t.bda,addr});
        const auto present=f.value(171,t.boolean,{ptr,t.wide[0]});
        f.op(247,{inner_merge,0});f.op(250,{present,inner_body,inner_merge});f.op(248,{inner_body});
        const auto loaded=f.value(169,t.u32,{present,t.c[(corrupt&&c==1)?2:1],t.c[0]});
        f.op(249,{inner_merge});f.op(248,{inner_merge});
        const auto inner=f.value(245,t.u32,{loaded,inner_body,t.c[0],outer_body});
        f.op(249,{outer_merge});f.op(248,{outer_merge});
        const auto outer=f.value(245,t.u32,{inner,inner_merge,t.c[0],predecessor});
        result.push_back(outer);predecessor=outer_merge;
    }
    Emit(f.w,80,result);f.op(254,{result[1]});f.op(56,{});
}
Fixture make(bool corrupt=false,uint32_t calls=504) {
    Fixture f;Types t{};
    const auto main=f.id(),x3=f.id(),x4=f.id();t.bda=f.id();
    const auto void_type=f.id();t.boolean=f.id();t.u32=f.id();t.u64=f.id();t.vec3=f.id();t.vec4=f.id();
    const auto main_sig=f.id(),bda_sig=f.id();t.fn3=f.id();t.fn4=f.id();
    f.op(17,{1});f.op(17,{11});f.op(14,{0,1});f.op(15,{5,main,0x6e69616d,0});f.op(16,{main,17,1,1,1});
    f.name(main,"main");f.name(x3,"load_indirect_buffer_32x3");f.name(x4,"load_indirect_buffer_32x4");f.name(t.bda,"get_bda_pointer");
    f.op(19,{void_type});f.op(20,{t.boolean});f.op(21,{t.u32,32,0});f.op(21,{t.u64,64,0});f.op(23,{t.vec3,t.u32,3});f.op(23,{t.vec4,t.u32,4});
    f.op(33,{main_sig,void_type});f.op(33,{bda_sig,t.u64,t.u64});
    for(auto [sig,vec]:{std::pair{t.fn3,t.vec3},std::pair{t.fn4,t.vec4}}){std::vector<uint32_t> a{sig,vec};a.insert(a.end(),8,t.u32);Emit(f.w,33,a);}
    for(uint32_t i=0;i<t.c.size();++i){t.c[i]=f.id();f.op(43,{t.u32,t.c[i],i});}
    for(uint32_t i=0;i<t.wide.size();++i){t.wide[i]=f.id();f.op(43,{t.u64,t.wide[i],4*i,0});}
    t.mask=f.id();f.op(43,{t.u64,t.mask,0xfffffffcu,0xffffffffu});
    f.op(54,{t.u64,t.bda,0,bda_sig});const auto p=f.id();f.op(55,{t.u64,p});f.op(248,{f.id()});f.op(254,{p});f.op(56,{});
    helper(f,t,x4,4,corrupt);helper(f,t,x3,3,false);
    f.op(54,{void_type,main,0,main_sig});f.op(248,{f.id()});
    for(uint32_t i=0;i<calls;++i){const auto is4=i<360;f.value(57,is4?t.vec4:t.vec3,{is4?x4:x3,t.c[4],t.c[12],t.c[0],t.c[0],t.c[0],t.c[0],t.c[0],t.c[0]});}
    f.op(253,{});f.op(56,{});f.w[3]=f.next;return f;
}
int main(int argc,char** argv){
    assert(argc==2);
    auto f=make();const auto old=f.w;const auto old_size=f.w.size();Stats s{};
    f.save(std::string(argv[1])+"before.spv");
    assert(Rewrite(f.w,s));assert(s.helpers==2 && s.old_scalar_bodies==7 && s.new_scalar_bodies==2 && s.call_sites==504);assert(f.w.size()<old_size);
    f.save(std::string(argv[1])+"after.spv");
    std::vector<Inst> a,b;assert(Parse(old,a)&&Parse(f.w,b));
    auto main_words=[](const std::vector<Inst>& ins){std::vector<uint32_t> out;bool active=false;for(auto& i:ins){if(i.op==54&&i.a[1]==1)active=true;if(active)Emit(out,i.op,i.a);if(active&&i.op==56)break;}return out;};
    assert(main_words(a)==main_words(b));
    auto different=make(true);auto original=different.w;assert(!Rewrite(different.w,s)&&different.w==original);
    auto fewer=make(false,503);original=fewer.w;assert(!Rewrite(fewer.w,s)&&fewer.w==original);
    auto truncated=make();truncated.w.pop_back();original=truncated.w;assert(!Rewrite(truncated.w,s)&&truncated.w==original);
}
