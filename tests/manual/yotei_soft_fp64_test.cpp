// Evaluate actual integer emitter helpers using a scalar integer-op interpreter.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
namespace spv { enum Op { OpIAdd, OpISub, OpBitwiseAnd, OpBitwiseOr, OpShiftLeftLogical, OpShiftRightLogical, OpIEqual, OpINotEqual, OpULessThan, OpUGreaterThan, OpLogicalAnd, OpSLessThan, OpLogicalOr, OpSGreaterThanEqual, OpUConvert, OpBitcast, OpSGreaterThan, OpUGreaterThanEqual, OpBitwiseXor, OpTypeStruct, OpUMulExtended, OpCompositeExtract, OpLogicalNot, OpNot }; }
#define EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_SPIRVEMITTER_INTERNAL_H_
namespace Libs::Graphics::ShaderRecompiler::Spirv::Emitter {
struct Builder {
    std::vector<uint64_t> values{0};
    std::vector<uint64_t> high{0};
    uint32_t AllocateId(){ values.push_back(0); high.push_back(0); return static_cast<uint32_t>(values.size()-1); }
    uint32_t put(uint64_t value){auto id=AllocateId(); values[id]=value; return id;}
    uint32_t Type(spv::Op, uint32_t, uint32_t){return 128;}
    void AddFunction(spv::Op op,uint32_t,uint32_t out,uint32_t a,uint32_t b) {
        if(op==spv::OpUMulExtended) {
            const auto product=static_cast<__uint128_t>(values[a])*values[b];
            values[out]=static_cast<uint64_t>(product); high[out]=static_cast<uint64_t>(product>>64);
        } else if(op==spv::OpCompositeExtract) values[out]=b==0?values[a]:high[a];
        else std::abort();
    }
};
struct EmitterState { Builder builder; };
uint32_t TypeU64(EmitterState&){return 64;}
uint32_t TypeU32(EmitterState&){return 32;}
uint32_t TypeF32(EmitterState&){return 32;}
uint32_t TypeBool(EmitterState&){return 1;}
uint32_t ConstantU64(EmitterState& s,uint64_t x){return s.builder.put(x);}
uint32_t ConstantU32(EmitterState& s,uint32_t x){return s.builder.put(x);}
uint32_t Unary(EmitterState& s,spv::Op op,uint32_t type,uint32_t a) {
    auto x=s.builder.values[a];uint64_t y;
    switch(op){
        case spv::OpBitcast: case spv::OpUConvert: y=x;break;
        case spv::OpNot:y=~x;break;
        case spv::OpLogicalNot:y=!x;break;
        default:std::abort();
    }
    return s.builder.put(type==32?static_cast<uint32_t>(y):y);
}
uint32_t Binary(EmitterState& s,spv::Op op,uint32_t,uint32_t a,uint32_t b) {
    const auto x=s.builder.values[a],y=s.builder.values[b];
    const auto sx=std::bit_cast<int64_t>(x),sy=std::bit_cast<int64_t>(y);
    uint64_t v;
    switch(op){
        case spv::OpIAdd:v=x+y;break;case spv::OpISub:v=x-y;break;
        case spv::OpBitwiseAnd:v=x&y;break;case spv::OpBitwiseOr:v=x|y;break;case spv::OpBitwiseXor:v=x^y;break;
        case spv::OpShiftLeftLogical:if(y>=64)std::abort();v=x<<y;break;
        case spv::OpShiftRightLogical:if(y>=64)std::abort();v=x>>y;break;
        case spv::OpIEqual:v=x==y;break;case spv::OpINotEqual:v=x!=y;break;
        case spv::OpULessThan:v=x<y;break;case spv::OpUGreaterThan:v=x>y;break;
        case spv::OpUGreaterThanEqual:v=x>=y;break;
        case spv::OpSLessThan:v=sx<sy;break;case spv::OpSGreaterThan:v=sx>sy;break;
        case spv::OpSGreaterThanEqual:v=sx>=sy;break;
        case spv::OpLogicalAnd:v=x&&y;break;case spv::OpLogicalOr:v=x||y;break;
        default:std::abort();
    }
    return s.builder.put(v);
}
uint32_t Select(EmitterState& s,uint32_t,uint32_t c,uint32_t a,uint32_t b){
    return s.builder.put(s.builder.values[s.builder.values[c]?a:b]);
}
}
#include "graphics/shader/recompiler/backend/spirv/spirvEmitterSoftFloat64.h"
using namespace Libs::Graphics::ShaderRecompiler::Spirv::Emitter;
static void Check(uint64_t got,uint64_t expected,const char* op) {
    if(got==expected || (std::isnan(std::bit_cast<double>(got))&&std::isnan(std::bit_cast<double>(expected))))return;
    std::fprintf(stderr,"%s mismatch: %016llx != %016llx\n",op,(unsigned long long)got,(unsigned long long)expected);
    std::abort();
}
static void CheckFma(uint64_t a,uint64_t b,uint64_t c) {
    EmitterState s;const auto x=ConstantU64(s,a),y=ConstantU64(s,b),z=ConstantU64(s,c);
    const auto out=Soft64::Fma(s,x,y,z);
    Check(s.builder.values[out],std::bit_cast<uint64_t>(std::fma(std::bit_cast<double>(a),
        std::bit_cast<double>(b),std::bit_cast<double>(c))),"fused FMA");
}
static void CheckInt(uint32_t n) {
    for(bool sign:{false,true}){
        EmitterState s;const auto x=ConstantU32(s,n), out=Soft64::FromInt32(s,x,sign);
        const double expected=sign?static_cast<double>(std::bit_cast<int32_t>(n)):static_cast<double>(n);
        Check(s.builder.values[out],std::bit_cast<uint64_t>(expected),"integer widening");
    }
}
static void CheckAdditional(uint64_t a,uint64_t b) {
    const double x=std::bit_cast<double>(a),y=std::bit_cast<double>(b);
    EmitterState s;const auto va=ConstantU64(s,a),vb=ConstantU64(s,b);
    const bool unordered=std::isnan(x)||std::isnan(y);
    using R=Soft64::Relation;
    const std::array<R,6> rels{R::EQ,R::NE,R::LT,R::LE,R::GT,R::GE};
    const std::array<bool,6> truth{x==y,x!=y,x<y,x<=y,x>y,x>=y};
    for(size_t i=0;i<rels.size();++i)for(bool unord:{false,true}) {
        const auto id=Soft64::Compare(s,va,vb,rels[i],unord);
        const bool expected=unordered ? unord : truth[i];
        if(s.builder.values[id]!=expected) std::abort();
    }
    const auto floor=Soft64::RoundIntegral(s,va,false);
    const auto ceil=Soft64::RoundIntegral(s,va,true);
    const auto fract=Soft64::Fract(s,va);
    Check(s.builder.values[floor],std::bit_cast<uint64_t>(std::floor(x)),"floor");
    Check(s.builder.values[ceil],std::bit_cast<uint64_t>(std::ceil(x)),"ceil");
    Check(s.builder.values[fract],std::bit_cast<uint64_t>(x-std::floor(x)),"fract");
}
int main(){
    std::mt19937_64 rng(0x26344);
    constexpr std::array<uint32_t,7> integers{0,1,0xffffffffu,0x80000000u,0x7fffffffu,0x1000001u,0xfeffffffu};
    for(uint32_t n:integers)CheckInt(n);
    constexpr std::array<uint64_t,12> edges{0,1,0x8000000000000000ull,0x8000000000000001ull,
        0x0010000000000000ull,0x3ff0000000000000ull,0xbff0000000000000ull,0x3ff0000000000001ull,
        0x7fefffffffffffffull,0x7ff0000000000000ull,0xfff0000000000000ull,0x7ff8000000000000ull};
    for(auto a:edges)for(auto b:edges){CheckAdditional(a,b);for(auto c:edges)CheckFma(a,b,c);}
    for(int i=0;i<4000;i++){
        uint64_t a=rng(),b=rng(),c=rng();
        if(i%2==0){
            a=(a&0x800fffffffffffffull)|((1000+rng()%47)<<52);
            b=(b&0x800fffffffffffffull)|((1000+rng()%47)<<52);
            c=(c&0x800fffffffffffffull)|((1000+rng()%47)<<52);
        }
        CheckFma(a,b,c);
        CheckAdditional(a,b);
        CheckInt(static_cast<uint32_t>(rng()));
    }
    // Fused operation yields -2^-54; separate mul/add yields zero.
    CheckFma(std::bit_cast<uint64_t>(1.0+std::ldexp(1.0,-27)),
             std::bit_cast<uint64_t>(1.0-std::ldexp(1.0,-27)),std::bit_cast<uint64_t>(-1.0));
    std::puts("Yotei software FP64 integer widening and fused FMA regression passed");
}
