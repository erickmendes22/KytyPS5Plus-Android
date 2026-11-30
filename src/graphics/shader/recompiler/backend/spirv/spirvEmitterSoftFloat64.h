#pragma once

// Software binary64 for GPUs with shaderInt64 but without shaderFloat64.
// Representation is the original IEEE-754 uint64 bit pattern. All arithmetic
// and conversions use SPIR-V integer operations; no OpTypeFloat 64 is emitted.
// Scoped by SpirvEmitter to observed PPSA24156/PPSA26344 compute hashes.
#include "graphics/shader/recompiler/backend/spirv/spirvEmitterInternal.h"

namespace Libs::Graphics::ShaderRecompiler::Spirv::Emitter::Soft64 {
inline uint32_t K(EmitterState& s, uint64_t v) { return ConstantU64(s,v); }
inline uint32_t K32(EmitterState& s, uint32_t v) { return ConstantU32(s,v); }
inline uint32_t B(EmitterState& s, spv::Op op, uint32_t a,uint32_t b) {
    return Binary(s,op,TypeU64(s),a,b);
}
inline uint32_t A(EmitterState& s,uint32_t a,uint32_t b){return B(s,spv::OpIAdd,a,b);}
inline uint32_t D(EmitterState& s,uint32_t a,uint32_t b){return B(s,spv::OpISub,a,b);}
inline uint32_t And(EmitterState& s,uint32_t a,uint32_t b){return B(s,spv::OpBitwiseAnd,a,b);}
inline uint32_t Or(EmitterState& s,uint32_t a,uint32_t b){return B(s,spv::OpBitwiseOr,a,b);}
inline uint32_t Shl(EmitterState& s,uint32_t a,uint32_t n){return B(s,spv::OpShiftLeftLogical,a,n);}
inline uint32_t Shr(EmitterState& s,uint32_t a,uint32_t n){return B(s,spv::OpShiftRightLogical,a,n);}
inline uint32_t Cmp(EmitterState& s, spv::Op op,uint32_t a,uint32_t b) {
    return Binary(s,op,TypeBool(s),a,b);
}
inline uint32_t Eq(EmitterState& s,uint32_t a,uint32_t b){return Cmp(s,spv::OpIEqual,a,b);}
inline uint32_t Ne(EmitterState& s,uint32_t a,uint32_t b){return Cmp(s,spv::OpINotEqual,a,b);}
inline uint32_t Lt(EmitterState& s,uint32_t a,uint32_t b){return Cmp(s,spv::OpULessThan,a,b);}
inline uint32_t Gt(EmitterState& s,uint32_t a,uint32_t b){return Cmp(s,spv::OpUGreaterThan,a,b);}
inline uint32_t Bool(EmitterState& s,spv::Op op,uint32_t a,uint32_t b) {
    return Binary(s,op,TypeBool(s),a,b);
}
inline uint32_t Sel(EmitterState& s,uint32_t cond,uint32_t yes,uint32_t no) {
    return Select(s,TypeU64(s),cond,yes,no);
}
inline uint32_t Sign(EmitterState& s,uint32_t x){return And(s,x,K(s,0x8000000000000000ull));}
inline uint32_t Exp(EmitterState& s,uint32_t x){return And(s,Shr(s,x,K32(s,52)),K(s,2047));}
inline uint32_t Frac(EmitterState& s,uint32_t x){return And(s,x,K(s,0x000fffffffffffffull));}
inline uint32_t IsNan(EmitterState& s,uint32_t e,uint32_t f) {
    return Bool(s,spv::OpLogicalAnd,Eq(s,e,K(s,2047)),Ne(s,f,K(s,0)));
}
inline uint32_t IsInf(EmitterState& s,uint32_t e,uint32_t f) {
    return Bool(s,spv::OpLogicalAnd,Eq(s,e,K(s,2047)),Eq(s,f,K(s,0)));
}
inline uint32_t QuietNan(EmitterState& s) { return K(s,0x7ff8000000000000ull); }
inline uint32_t ShiftJam(EmitterState& s,uint32_t value,uint32_t count) {
    const auto high=Gt(s,count,K(s,63));
    const auto n=Sel(s,high,K(s,63),count);
    const auto shifted=Shr(s,value,n);
    const auto mask=D(s,Shl(s,K(s,1),n),K(s,1));
    const auto sticky=Ne(s,And(s,value,mask),K(s,0));
    const auto jam=Or(s,shifted,Sel(s,sticky,K(s,1),K(s,0)));
    return Sel(s,high,Sel(s,Ne(s,value,K(s,0)),K(s,1),K(s,0)),jam);
}
// Normalize nonzero mantissa to the designated leading bit, subtracting the
// shifts from a signed (two's complement) biased exponent.
inline void Normalize(EmitterState& s,uint32_t& sig,uint32_t& exp,uint32_t target) {
    for (uint32_t n: {32u,16u,8u,4u,2u,1u}) {
        if(n>target)continue;
        const auto shift=Bool(s,spv::OpLogicalAnd,Ne(s,sig,K(s,0)),
                            Lt(s,sig,K(s,1ull << (target-n+1u))));
        sig=Sel(s,shift,Shl(s,sig,K32(s,n)),sig);
        exp=Sel(s,shift,D(s,exp,K(s,n)),exp);
    }
}
inline uint32_t RoundPack(EmitterState& s,uint32_t sign,uint32_t sig,uint32_t exp) {
    // exp is a signed biased exponent in a uint64 SPIR-V register.
    const auto sub=Cmp(s,spv::OpSLessThan,exp,K(s,1));
    const auto sub_shift=D(s,K(s,1),exp);
    sig=Sel(s,sub,ShiftJam(s,sig,sub_shift),sig);
    exp=Sel(s,sub,K(s,1),exp);
    const auto mant=Shr(s,sig,K32(s,3));
    const auto low=And(s,sig,K(s,7));
    const auto round_up=Bool(s,spv::OpLogicalOr,Gt(s,low,K(s,4)),
                            Bool(s,spv::OpLogicalAnd,Eq(s,low,K(s,4)),
                                 Ne(s,And(s,mant,K(s,1)),K(s,0))));
    auto rounded=A(s,mant,Sel(s,round_up,K(s,1),K(s,0)));
    const auto carry=Ne(s,And(s,rounded,K(s,1ull<<53)),K(s,0));
    rounded=Sel(s,carry,Shr(s,rounded,K32(s,1)),rounded);
    exp=A(s,exp,Sel(s,carry,K(s,1),K(s,0)));
    const auto normal=Bool(s,spv::OpLogicalOr,Gt(s,exp,K(s,1)),
                            Bool(s,spv::OpLogicalAnd,Eq(s,exp,K(s,1)),
                                 Ne(s,And(s,rounded,K(s,1ull<<52)),K(s,0))));
    const auto field=Sel(s,normal,exp,K(s,0));
    const auto finite=Or(s,Or(s,sign,Shl(s,field,K32(s,52))),
                         And(s,rounded,K(s,0x000fffffffffffffull)));
    const auto overflow=Cmp(s,spv::OpSGreaterThanEqual,exp,K(s,2047));
    return Sel(s,overflow,Or(s,sign,K(s,0x7ff0000000000000ull)),finite);
}
// All signed and unsigned 32-bit integers fit exactly in binary64.
inline uint32_t FromInt32(EmitterState& s, uint32_t value, bool is_signed) {
    const auto wide=Unary(s,spv::OpUConvert,TypeU64(s),value);
    const auto negative=Ne(s,And(s,wide,K(s,is_signed ? 0x80000000ull : 0)),K(s,0));
    const auto magnitude=Sel(s,negative,And(s,D(s,K(s,0),wide),K(s,0xffffffffull)),wide);
    auto sig=magnitude, exp=K(s,1075);
    Normalize(s,sig,exp,52);
    const auto bits=Or(s,Sel(s,negative,K(s,1ull<<63),K(s,0)),
        Or(s,Shl(s,exp,K32(s,52)),And(s,sig,K(s,0x000fffffffffffffull))));
    return Sel(s,Eq(s,magnitude,K(s,0)),K(s,0),bits);
}
inline uint32_t FromFloat(EmitterState& s,uint32_t value) {
    const auto bits=Unary(s,spv::OpBitcast,TypeU32(s),value);
    const auto wide=Unary(s,spv::OpUConvert,TypeU64(s),bits);
    const auto sign=Shl(s,And(s,wide,K(s,0x80000000)),K32(s,32));
    const auto e=And(s,Shr(s,wide,K32(s,23)),K(s,255));
    const auto frac=And(s,wide,K(s,0x7fffff));
    auto exp=Sel(s,Eq(s,e,K(s,0)),K(s,897),A(s,e,K(s,896)));
    auto sig=frac;
    const auto sub=Eq(s,e,K(s,0));
    Normalize(s,sig,exp,23);
    // For normals the original mantissa already has a leading implicit bit.
    // Normalization above only changes nonzero subnormal significands.
    const auto field=Sel(s,sub,exp,A(s,e,K(s,896)));
    const auto mant=Sel(s,sub,And(s,sig,K(s,0x7fffff)),frac);
    const auto finite=Or(s,sign,Or(s,Shl(s,field,K32(s,52)),Shl(s,mant,K32(s,29))));
    const auto zero=Eq(s,frac,K(s,0));
    const auto result=Sel(s,Bool(s,spv::OpLogicalAnd,sub,zero),sign,finite);
    const auto is_special=Eq(s,e,K(s,255));
    const auto special=Or(s,sign,Or(s,K(s,0x7ff0000000000000ull),
                        Shl(s,frac,K32(s,29))));
    return Sel(s,is_special,Sel(s,zero,special,Or(s,special,K(s,1ull<<51))),result);
}
inline uint32_t ToFloat(EmitterState& s,uint32_t bits) {
    const auto sign=Shr(s,Sign(s,bits),K32(s,32));
    const auto e=Exp(s,bits), f=Frac(s,bits);
    const auto ef=D(s,e,K(s,896)); // signed exponent in binary32 bias
    const auto sub=Cmp(s,spv::OpSLessThan,ef,K(s,1));
    const auto effective=Sel(s,sub,K(s,1),ef);
    const auto significand=Or(s,f,K(s,1ull<<52));
    const auto shift=A(s,K(s,29),Sel(s,sub,D(s,K(s,1),ef),K(s,0)));
    const auto sig=ShiftJam(s,Shl(s,significand,K32(s,3)),shift);
    const auto mant=Shr(s,sig,K32(s,3)),lo=And(s,sig,K(s,7));
    const auto up=Bool(s,spv::OpLogicalOr,Gt(s,lo,K(s,4)),
                       Bool(s,spv::OpLogicalAnd,Eq(s,lo,K(s,4)),Ne(s,And(s,mant,K(s,1)),K(s,0))));
    auto rounded=A(s,mant,Sel(s,up,K(s,1),K(s,0)));
    const auto carry=Ne(s,And(s,rounded,K(s,1ull<<24)),K(s,0));
    rounded=Sel(s,carry,Shr(s,rounded,K32(s,1)),rounded);
    const auto exp_after=A(s,effective,Sel(s,carry,K(s,1),K(s,0)));
    const auto is_normal=Bool(s,spv::OpLogicalOr,Cmp(s,spv::OpSGreaterThan,ef,K(s,0)),
                             Ne(s,And(s,rounded,K(s,1ull<<23)),K(s,0)));
    const auto out_exp=Sel(s,is_normal,exp_after,K(s,0));
    auto finite=Or(s,sign,Or(s,Shl(s,out_exp,K32(s,23)),And(s,rounded,K(s,0x7fffff))));
    // Existing Kyty conversion saturates finite overflow at max finite F32.
    const auto overflow=Cmp(s,spv::OpSGreaterThanEqual,ef,K(s,255));
    finite=Sel(s,overflow,Or(s,sign,K(s,0x7f7fffff)),finite);
    // All binary64 subnormals are too small to be represented in binary32.
    finite=Sel(s,Eq(s,e,K(s,0)),sign,finite);
    const auto special=Or(s,sign,Sel(s,Eq(s,f,K(s,0)),K(s,0x7f800000),K(s,0x7fc00000)));
    const auto out=Sel(s,Eq(s,e,K(s,2047)),special,finite);
    const auto narrow=Unary(s,spv::OpUConvert,TypeU32(s),out);
    return Unary(s,spv::OpBitcast,TypeF32(s),narrow);
}
inline uint32_t Add(EmitterState& s,uint32_t x,uint32_t y) {
    const auto sa=Sign(s,x),sb=Sign(s,y),ea=Exp(s,x),eb=Exp(s,y);
    const auto fa=Frac(s,x),fb=Frac(s,y);
    const auto ma=Or(s,fa,Sel(s,Ne(s,ea,K(s,0)),K(s,1ull<<52),K(s,0)));
    const auto mb=Or(s,fb,Sel(s,Ne(s,eb,K(s,0)),K(s,1ull<<52),K(s,0)));
    const auto ax=Sel(s,Eq(s,ea,K(s,0)),K(s,1),ea);
    const auto bx=Sel(s,Eq(s,eb,K(s,0)),K(s,1),eb);
    const auto a_big=Bool(s,spv::OpLogicalOr,Gt(s,ax,bx),
                         Bool(s,spv::OpLogicalAnd,Eq(s,ax,bx),Cmp(s,spv::OpUGreaterThanEqual,ma,mb)));
    const auto bigexp=Sel(s,a_big,ax,bx);
    const auto smallexp=Sel(s,a_big,bx,ax);
    const auto big=Shl(s,Sel(s,a_big,ma,mb),K32(s,3));
    const auto small=ShiftJam(s,Shl(s,Sel(s,a_big,mb,ma),K32(s,3)),D(s,bigexp,smallexp));
    const auto same=Eq(s,sa,sb);
    const auto sum=A(s,big,small);
    const auto delta=D(s,big,small);
    const auto carry=Ne(s,And(s,sum,K(s,1ull<<56)),K(s,0));
    auto sig=Sel(s,same,Sel(s,carry,ShiftJam(s,sum,K(s,1)),sum),delta);
    auto exponent=A(s,bigexp,Sel(s,Bool(s,spv::OpLogicalAnd,same,carry),K(s,1),K(s,0)));
    Normalize(s,sig,exponent,55);
    const auto result=RoundPack(s,Sel(s,a_big,sa,sb),sig,exponent);
    const auto both_zero=Bool(s,spv::OpLogicalAnd,Eq(s,ma,K(s,0)),Eq(s,mb,K(s,0)));
    const auto cancel=Bool(s,spv::OpLogicalAnd,Ne(s,sa,sb),Eq(s,delta,K(s,0)));
    const auto zero=Sel(s,both_zero,And(s,sa,sb),K(s,0));
    const auto finite=Sel(s,Bool(s,spv::OpLogicalOr,both_zero,cancel),zero,result);
    const auto na=IsNan(s,ea,fa),nb=IsNan(s,eb,fb);
    const auto ia=IsInf(s,ea,fa),ib=IsInf(s,eb,fb);
    const auto infinity=Sel(s,ia,Or(s,sa,K(s,0x7ff0000000000000ull)),
                                    Or(s,sb,K(s,0x7ff0000000000000ull)));
    const auto invalid=Bool(s,spv::OpLogicalAnd,Bool(s,spv::OpLogicalAnd,ia,ib),Ne(s,sa,sb));
    const auto special=Sel(s,invalid,QuietNan(s),infinity);
    return Sel(s,Bool(s,spv::OpLogicalOr,na,nb),QuietNan(s),
               Sel(s,Bool(s,spv::OpLogicalOr,ia,ib),special,finite));
}
inline uint32_t Mul(EmitterState& s,uint32_t x,uint32_t y) {
    const auto sa=Sign(s,x),sb=Sign(s,y);
    const auto signed_result=B(s,spv::OpBitwiseXor,sa,sb);
    const auto ea=Exp(s,x),eb=Exp(s,y),fa=Frac(s,x),fb=Frac(s,y);
    const auto ma=Or(s,fa,Sel(s,Ne(s,ea,K(s,0)),K(s,1ull<<52),K(s,0)));
    const auto mb=Or(s,fb,Sel(s,Ne(s,eb,K(s,0)),K(s,1ull<<52),K(s,0)));
    auto aa=ma,bb=mb;
    auto xa=Sel(s,Eq(s,ea,K(s,0)),K(s,1),ea);
    auto xb=Sel(s,Eq(s,eb,K(s,0)),K(s,1),eb);
    Normalize(s,aa,xa,52);
    Normalize(s,bb,xb,52);
    const auto pair_type=s.builder.Type(spv::OpTypeStruct,TypeU64(s),TypeU64(s));
    const auto extended=s.builder.AllocateId();
    s.builder.AddFunction(spv::OpUMulExtended,pair_type,extended,aa,bb);
    const auto lo=s.builder.AllocateId(),hi=s.builder.AllocateId();
    s.builder.AddFunction(spv::OpCompositeExtract,TypeU64(s),lo,extended,0);
    s.builder.AddFunction(spv::OpCompositeExtract,TypeU64(s),hi,extended,1);
    const auto high=Ne(s,And(s,hi,K(s,1ull<<41)),K(s,0));
    const auto n=Sel(s,high,K(s,50),K(s,49));
    const auto shr=Shr(s,lo,n);
    const auto shl=Shl(s,hi,D(s,K(s,64),n));
    const auto mask=D(s,Shl(s,K(s,1),n),K(s,1));
    const auto sticky=Ne(s,And(s,lo,mask),K(s,0));
    const auto sig=Or(s,Or(s,shr,shl),Sel(s,sticky,K(s,1),K(s,0)));
    const auto exponent=A(s,D(s,A(s,xa,xb),K(s,1023)),Sel(s,high,K(s,1),K(s,0)));
    const auto finite=RoundPack(s,signed_result,sig,exponent);
    const auto zero=Bool(s,spv::OpLogicalOr,Eq(s,ma,K(s,0)),Eq(s,mb,K(s,0)));
    const auto ia=IsInf(s,ea,fa),ib=IsInf(s,eb,fb);
    const auto na=IsNan(s,ea,fa),nb=IsNan(s,eb,fb);
    const auto invalid=Bool(s,spv::OpLogicalAnd,Bool(s,spv::OpLogicalOr,ia,ib),zero);
    const auto infinity=Or(s,signed_result,K(s,0x7ff0000000000000ull));
    return Sel(s,Bool(s,spv::OpLogicalOr,na,nb),QuietNan(s),
               Sel(s,invalid,QuietNan(s),
                   Sel(s,Bool(s,spv::OpLogicalOr,ia,ib),infinity,
                       Sel(s,zero,signed_result,finite))));
}

inline uint32_t MinMax(EmitterState& s,uint32_t a,uint32_t b,bool want_max) {
    const auto sa=Sign(s,a), sb=Sign(s,b);
    const auto abs_a=And(s,a,K(s,0x7fffffffffffffffull));
    const auto abs_b=And(s,b,K(s,0x7fffffffffffffffull));
    const auto opposite=Ne(s,sa,sb);
    const auto negative=Ne(s,sa,K(s,0));
    const auto same_sign_less=Select(s,TypeBool(s),negative,Gt(s,a,b),Lt(s,a,b));
    const auto less=Select(s,TypeBool(s),opposite,negative,same_sign_less);
    const auto chosen=Select(s,TypeU64(s),want_max ? less :
        Unary(s,spv::OpLogicalNot,TypeBool(s),less),b,a);
    const auto both_zero=Binary(s,spv::OpLogicalAnd,TypeBool(s),
                               Eq(s,abs_a,K(s,0)),Eq(s,abs_b,K(s,0)));
    const auto zero_bits=want_max ? And(s,a,b) : Or(s,a,b);
    const auto nan_a=IsNan(s,Exp(s,a),Frac(s,a));
    const auto nan_b=IsNan(s,Exp(s,b),Frac(s,b));
    // Match the original Vulkan F64 lowering: other operand on NaN,
    // except if both are NaN, where the left operand wins.
    return Sel(s,nan_b,a,Sel(s,nan_a,b,Sel(s,both_zero,zero_bits,chosen)));
}
inline uint32_t Trunc(EmitterState& s,uint32_t x) {
    const auto e=Exp(s,x);
    const auto integral=Cmp(s,spv::OpUGreaterThanEqual,e,K(s,1075));
    const auto tiny=Lt(s,e,K(s,1023));
    const auto shift=Sel(s,integral,K(s,0),D(s,K(s,1075),e));
    const auto safe_shift=Sel(s,tiny,K(s,52),shift);
    const auto mask=D(s,Shl(s,K(s,1),safe_shift),K(s,1));
    const auto truncated=And(s,x,Unary(s,spv::OpNot,TypeU64(s),mask));
    const auto special=Eq(s,e,K(s,2047));
    return Sel(s,special,x,Sel(s,integral,x,Sel(s,tiny,Sign(s,x),truncated)));
}
enum class Relation { EQ,NE,LT,LE,GT,GE };
inline uint32_t Compare(EmitterState& s,uint32_t a,uint32_t b,Relation relation,bool unordered) {
    const auto nan=Bool(s,spv::OpLogicalOr,IsNan(s,Exp(s,a),Frac(s,a)),IsNan(s,Exp(s,b),Frac(s,b)));
    const auto zeros=Bool(s,spv::OpLogicalAnd,Eq(s,And(s,a,K(s,0x7fffffffffffffffull)),K(s,0)),
        Eq(s,And(s,b,K(s,0x7fffffffffffffffull)),K(s,0)));
    const auto equal=Bool(s,spv::OpLogicalOr,Eq(s,a,b),zeros);
    const auto sa=Sign(s,a),sb=Sign(s,b);
    const auto less_raw=Select(s,TypeBool(s),Ne(s,sa,sb),Ne(s,sa,K(s,0)),
        Select(s,TypeBool(s),Ne(s,sa,K(s,0)),Gt(s,a,b),Lt(s,a,b)));
    const auto less=Bool(s,spv::OpLogicalAnd,less_raw,Unary(s,spv::OpLogicalNot,TypeBool(s),equal));
    const auto le=Bool(s,spv::OpLogicalOr,less,equal);
    uint32_t test=equal;
    switch(relation) {
        case Relation::EQ: break;
        case Relation::NE:test=Unary(s,spv::OpLogicalNot,TypeBool(s),equal);break;
        case Relation::LT:test=less;break;
        case Relation::LE:test=le;break;
        case Relation::GT:test=Unary(s,spv::OpLogicalNot,TypeBool(s),le);break;
        case Relation::GE:test=Unary(s,spv::OpLogicalNot,TypeBool(s),less);break;
    }
    return unordered ? Bool(s,spv::OpLogicalOr,nan,test) :
        Bool(s,spv::OpLogicalAnd,Unary(s,spv::OpLogicalNot,TypeBool(s),nan),test);
}
inline uint32_t RoundIntegral(EmitterState& s,uint32_t a,bool ceil) {
    const auto truncated=Trunc(s,a);
    const auto negative=Ne(s,Sign(s,a),K(s,0));
    const auto direction=ceil ? Unary(s,spv::OpLogicalNot,TypeBool(s),negative) : negative;
    const auto fraction=Ne(s,a,truncated);
    const auto adjust=Bool(s,spv::OpLogicalAnd,direction,fraction);
    return Sel(s,adjust,Add(s,truncated,K(s,ceil ? 0x3ff0000000000000ull : 0xbff0000000000000ull)),truncated);
}
inline uint32_t Fract(EmitterState& s,uint32_t a) {
    return Add(s,a,B(s,spv::OpBitwiseXor,RoundIntegral(s,a,false),K(s,1ull<<63)));
}
// Exact significand rounding of 1/x via 57 steps of restoring division,
// using uint64 SPIR-V operations only. The quotient is 53+3 guard bits.
inline uint32_t Recip(EmitterState& s,uint32_t x) {
    const auto sign=Sign(s,x), e=Exp(s,x), frac=Frac(s,x);
    auto m=Or(s,frac,Sel(s,Ne(s,e,K(s,0)),K(s,1ull<<52),K(s,0)));
    auto exp=Sel(s,Eq(s,e,K(s,0)),K(s,1),e);
    Normalize(s,m,exp,52);
    uint32_t rem=K(s,1ull<<52), q=K(s,0);
    for(int bit=56;bit>=0;--bit) {
        const auto take=Cmp(s,spv::OpUGreaterThanEqual,rem,m);
        rem=Sel(s,take,D(s,rem,m),rem);
        q=Or(s,q,Sel(s,take,K(s,1ull<<bit),K(s,0)));
        if(bit!=0) rem=Shl(s,rem,K32(s,1));
    }
    const auto sticky=Ne(s,rem,K(s,0));
    auto sig=Or(s,q,Sel(s,sticky,K(s,1),K(s,0)));
    const auto top=Ne(s,And(s,sig,K(s,1ull<<56)),K(s,0));
    sig=Sel(s,top,ShiftJam(s,sig,K(s,1)),sig);
    const auto out_e=A(s,D(s,K(s,2045),exp),Sel(s,top,K(s,1),K(s,0)));
    const auto rounded=RoundPack(s,sign,sig,out_e);
    const auto special=Eq(s,e,K(s,2047));
    const auto zero=Binary(s,spv::OpLogicalAnd,TypeBool(s),
                           Eq(s,e,K(s,0)),Eq(s,frac,K(s,0)));
    return Sel(s,IsNan(s,e,frac),QuietNan(s),
        Sel(s,special,sign,Sel(s,zero,
            Or(s,sign,K(s,0x7ff0000000000000ull)),rounded)));
}
// Two uint64 limbs preserve the 106-bit product and aligned addend.
// Normalize to bit 126, preserve sticky bits, round only once.
struct Wide { uint32_t lo, hi; };
inline Wide WSel(EmitterState& s,uint32_t cond,Wide a,Wide b) {
    return {Sel(s,cond,a.lo,b.lo),Sel(s,cond,a.hi,b.hi)};
}
inline uint32_t WZero(EmitterState& s,Wide x) {
    return Eq(s,Or(s,x.lo,x.hi),K(s,0));
}
inline uint32_t WLt(EmitterState& s,Wide a,Wide b) {
    return Bool(s,spv::OpLogicalOr,Lt(s,a.hi,b.hi),
        Bool(s,spv::OpLogicalAnd,Eq(s,a.hi,b.hi),Lt(s,a.lo,b.lo)));
}
inline Wide WAdd(EmitterState& s,Wide a,Wide b) {
    const auto lo=A(s,a.lo,b.lo);
    return {lo,A(s,A(s,a.hi,b.hi),Sel(s,Lt(s,lo,a.lo),K(s,1),K(s,0)))};
}
inline Wide WSub(EmitterState& s,Wide a,Wide b) {
    return {D(s,a.lo,b.lo),D(s,D(s,a.hi,b.hi),Sel(s,Lt(s,a.lo,b.lo),K(s,1),K(s,0)))};
}
inline Wide WShl(EmitterState& s,Wide x,uint32_t n) {
    // n in [1,63]; never shift by the operand width.
    return {Shl(s,x.lo,n),Or(s,Shl(s,x.hi,n),Shr(s,x.lo,D(s,K(s,64),n)))};
}
inline Wide WShrJam(EmitterState& s,Wide x,uint32_t count) {
    const auto n=And(s,count,K(s,63));
    const auto inv=And(s,D(s,K(s,64),n),K(s,63));
    const auto zero=Eq(s,n,K(s,0));
    const auto mask=D(s,Shl(s,K(s,1),n),K(s,1));
    const auto carry=Sel(s,zero,K(s,0),Shl(s,x.hi,inv));
    const auto sticky=Ne(s,And(s,x.lo,mask),K(s,0));
    const Wide small{Or(s,Or(s,Shr(s,x.lo,n),carry),Sel(s,sticky,K(s,1),K(s,0))),
                     Shr(s,x.hi,n)};
    const auto large_sticky=Ne(s,Or(s,x.lo,And(s,x.hi,mask)),K(s,0));
    const Wide large{Or(s,Shr(s,x.hi,n),Sel(s,large_sticky,K(s,1),K(s,0))),K(s,0)};
    const Wide all{Sel(s,WZero(s,x),K(s,0),K(s,1)),K(s,0)};
    return WSel(s,Gt(s,count,K(s,127)),all,WSel(s,Gt(s,count,K(s,63)),large,small));
}
inline void WNormalize(EmitterState& s,Wide& x,uint32_t& exp) {
    const auto move64=Bool(s,spv::OpLogicalAnd,Eq(s,x.hi,K(s,0)),
        Bool(s,spv::OpLogicalAnd,Ne(s,x.lo,K(s,0)),Lt(s,x.lo,K(s,1ull<<63))));
    x=WSel(s,move64,{K(s,0),x.lo},x);
    exp=Sel(s,move64,D(s,exp,K(s,64)),exp);
    for(uint32_t n:{32u,16u,8u,4u,2u,1u}) {
        const auto shift=Bool(s,spv::OpLogicalAnd,
            Unary(s,spv::OpLogicalNot,TypeBool(s),WZero(s,x)),
            Lt(s,x.hi,K(s,1ull<<(63u-n))));
        x=WSel(s,shift,WShl(s,x,K(s,n)),x);
        exp=Sel(s,shift,D(s,exp,K(s,n)),exp);
    }
}
inline uint32_t Fma(EmitterState& s,uint32_t a,uint32_t b,uint32_t c) {
    const auto sp=B(s,spv::OpBitwiseXor,Sign(s,a),Sign(s,b)),sc=Sign(s,c);
    const auto ea=Exp(s,a),eb=Exp(s,b),ec=Exp(s,c);
    const auto fa=Frac(s,a),fb=Frac(s,b),fc=Frac(s,c);
    const auto ma=Or(s,fa,Sel(s,Ne(s,ea,K(s,0)),K(s,1ull<<52),K(s,0)));
    const auto mb=Or(s,fb,Sel(s,Ne(s,eb,K(s,0)),K(s,1ull<<52),K(s,0)));
    const auto mc=Or(s,fc,Sel(s,Ne(s,ec,K(s,0)),K(s,1ull<<52),K(s,0)));
    auto aa=ma,bb=mb,cc=mc;
    auto xa=Sel(s,Eq(s,ea,K(s,0)),K(s,1),ea);
    auto xb=Sel(s,Eq(s,eb,K(s,0)),K(s,1),eb);
    auto xc=Sel(s,Eq(s,ec,K(s,0)),K(s,1),ec);
    Normalize(s,aa,xa,52); Normalize(s,bb,xb,52); Normalize(s,cc,xc,52);
    const auto pair_type=s.builder.Type(spv::OpTypeStruct,TypeU64(s),TypeU64(s));
    const auto extended=s.builder.AllocateId();
    s.builder.AddFunction(spv::OpUMulExtended,pair_type,extended,aa,bb);
    Wide product{s.builder.AllocateId(),s.builder.AllocateId()};
    s.builder.AddFunction(spv::OpCompositeExtract,TypeU64(s),product.lo,extended,0);
    s.builder.AddFunction(spv::OpCompositeExtract,TypeU64(s),product.hi,extended,1);
    const auto high=Ne(s,And(s,product.hi,K(s,1ull<<41)),K(s,0));
    product=WShl(s,product,Sel(s,high,K(s,21),K(s,22)));
    const auto xp=A(s,D(s,A(s,xa,xb),K(s,1023)),Sel(s,high,K(s,1),K(s,0)));
    const Wide addend{K(s,0),Shl(s,cc,K32(s,10))};
    const auto p_big=Bool(s,spv::OpLogicalOr,Cmp(s,spv::OpSGreaterThan,xp,xc),
        Bool(s,spv::OpLogicalAnd,Eq(s,xp,xc),
            Unary(s,spv::OpLogicalNot,TypeBool(s),WLt(s,product,addend))));
    auto exp=Sel(s,p_big,xp,xc);
    const auto small_exp=Sel(s,p_big,xc,xp);
    const auto big=WSel(s,p_big,product,addend);
    const auto small=WShrJam(s,WSel(s,p_big,addend,product),D(s,exp,small_exp));
    const auto same=Eq(s,sp,sc),sign=Sel(s,p_big,sp,sc);
    auto sig=WSel(s,same,WAdd(s,big,small),WSub(s,big,small));
    const auto exact_zero=WZero(s,sig);
    const auto carry=Ne(s,And(s,sig.hi,K(s,1ull<<63)),K(s,0));
    sig=WSel(s,carry,WShrJam(s,sig,K(s,1)),sig);
    exp=A(s,exp,Sel(s,carry,K(s,1),K(s,0)));
    WNormalize(s,sig,exp);
    const auto rounded=RoundPack(s,sign,WShrJam(s,sig,K(s,71)).lo,exp);
    const auto p_zero=Bool(s,spv::OpLogicalOr,Eq(s,ma,K(s,0)),Eq(s,mb,K(s,0)));
    const auto c_zero=Eq(s,mc,K(s,0));
    const auto zero_result=And(s,sp,sc);
    const auto finite=Sel(s,p_zero,Sel(s,c_zero,zero_result,c),
        Sel(s,c_zero,Mul(s,a,b),Sel(s,exact_zero,K(s,0),rounded)));
    const auto nan=Bool(s,spv::OpLogicalOr,IsNan(s,ec,fc),
        Bool(s,spv::OpLogicalOr,IsNan(s,ea,fa),IsNan(s,eb,fb)));
    const auto p_inf=Bool(s,spv::OpLogicalOr,IsInf(s,ea,fa),IsInf(s,eb,fb));
    const auto c_inf=IsInf(s,ec,fc);
    const auto invalid=Bool(s,spv::OpLogicalAnd,p_inf,
        Bool(s,spv::OpLogicalOr,p_zero,Bool(s,spv::OpLogicalAnd,c_inf,Ne(s,sp,sc))));
    return Sel(s,Bool(s,spv::OpLogicalOr,nan,invalid),QuietNan(s),
        Sel(s,p_inf,Or(s,sp,K(s,0x7ff0000000000000ull)),Sel(s,c_inf,c,finite)));
}

// Limited compatibility lowering; Mul and Add round separately, unlike FMA.
// Use only on the known Gran Turismo shader while correctness is evaluated.
inline uint32_t FmaApprox(EmitterState& s,uint32_t a,uint32_t b,uint32_t c) {
    return Add(s,Mul(s,a,b),c);
}

} // namespace Libs::Graphics::ShaderRecompiler::Spirv::Emitter::Soft64
