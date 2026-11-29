#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <optional>
#include <cstdint>
#include <initializer_list>
#include <utility>
#include <vector>
#include <spirv/unified1/spirv.hpp>

namespace Libs::Graphics::DemonsCountExecProbe {
constexpr uint64_t Shader=0xfb18d110fab8234eull;
constexpr uint64_t Fingerprint=0x737447ebe010052eull;
constexpr uint64_t AlternateFingerprint=0xbc2046dc2a822ad8ull;
// Both captured native fingerprints use the same result IDs at the sampled sites.
constexpr bool SupportedFingerprint(uint64_t f) { return f==Fingerprint || f==AlternateFingerprint; }
// Exact module exported in 202757. 187 is the guest invocation index.
// All subgroup-any predicates/results, important float comparisons, BDA
// addresses/loads, and atomic operands/results. Values are RAW bits.
constexpr std::array<uint32_t,274> Sites{
    187, 208, 210, 211, 230, 246, 247, 249, 250, 251, 266, 307, 309, 311,
    313, 355, 357, 359, 361, 404, 406, 408, 410, 454, 456, 458, 460, 504,
    506, 508, 510, 554, 556, 558, 560, 579, 582, 585, 588, 591, 824, 838,
    840, 845, 931, 932, 938, 939, 945, 946, 951, 962, 971, 972, 977, 978,
    984, 985, 990, 1001, 1027, 1033, 1039, 1096, 1102, 1108, 1125, 1131, 1136, 1141,
    1142, 1187, 1193, 1199, 1232, 1233, 1234, 1235, 1249, 1255, 1256, 1257, 1258, 1329,
    1342, 1343, 1351, 1354, 1357, 1581, 1583, 1585, 1587, 1632, 1638, 1644, 1701, 1707,
    1713, 1719, 1724, 1729, 1730, 1775, 1781, 1787, 1818, 1819, 1820, 1821, 1832, 1838,
    1839, 1840, 1841, 1912, 1928, 1929, 2029, 2031, 2105, 2179, 2181, 2183, 2185, 2187,
    2261, 2335, 2339, 2341, 2368, 2373, 2374, 2385, 2421, 2509, 2510, 2511, 2512, 2529,
    2530, 2531, 2532, 2634, 2635, 2779, 2780, 3445, 3524, 3531, 3536, 3547, 3559, 3561,
    3588, 3599, 3623, 3633, 3650, 3656, 3660, 3661, 3667, 3671, 3672, 3678, 3682, 3683,
    3694, 3698, 3699, 3703, 3707, 3708, 3726, 3731, 3733, 3829, 3833, 3834, 3841, 3845,
    3846, 3847, 3848, 3904, 3905, 3908, 3953, 3954, 3955, 3956, 3979, 3980, 3981, 3982,
    4097, 4098, 4099, 4100, 4101, 4106, 4121, 4124, 4125, 4126, 4127, 4150, 4154, 4155,
    4156, 4157, 4199, 4200, 4317, 4328, 4348, 4421, 4422, 4423, 4511, 4513, 4514, 4515,
    4591, 4593, 4594, 4595, 4772, 4773, 4774, 4775, 4843, 4844, 4845, 4846, 5748, 5752,
    5753, 5754, 5755, 5756, 5776, 5779, 5780, 5781, 5782, 5784, 5798, 5804, 5805, 6320,
    6324, 6325, 6326, 6327, 6329, 6343, 6346, 6347, 6348, 6349, 6351, 6365, 6371, 6372,
    6490, 6491, 6496, 6497, 6503, 6504, 6509, 6518,
};
// Guest 0x8b0..0x904 uses ordered FP32 predicates with normalized operands.
constexpr uint32_t FlushComparisonInput(uint32_t bits) {
    return (bits & 0x7fffffffu) < 0x00800000u ? bits & 0x80000000u : bits;
}
inline float Float(uint32_t bits) { return std::bit_cast<float>(bits); }
struct ThresholdReplay {
    std::array<bool,5> predicates;
    bool selects_s3;
    uint32_t threshold;
};
inline ThresholdReplay ReplayThreshold(const std::array<uint32_t,10>& bits,
                                        uint32_t s3,uint32_t s12) {
    const auto f=[&](size_t i){return Float(bits[i]);};
    const std::array predicates{f(0)>f(1),f(2)<f(3),f(4)>f(5),f(6)>f(7),f(8)>f(9)};
    const bool selects_s3=predicates[0] || predicates[1] ||
                         (predicates[2] && predicates[3]) || predicates[4];
    return {predicates,selects_s3,selects_s3?s3:s12};
}
// Guest 0x0800..0x08ac. Compare only normal FP32 and signed zero so that
// denormal and non-finite mode differences cannot be reported as mismatches.
constexpr bool SpatialFloat(uint32_t bits) {
    const auto magnitude=bits&0x7fffffffu;
    return !magnitude || (magnitude>=0x00800000u && magnitude<0x7f800000u);
}
struct SpatialLength {
    std::array<uint32_t,3> delta;
    uint32_t sum;
    uint32_t length;
};
inline std::optional<SpatialLength> ReplaySpatialLength(
    const std::array<uint32_t,3>& left,const std::array<uint32_t,3>& right) {
    const auto supported=[](float value){return SpatialFloat(std::bit_cast<uint32_t>(value));};
    std::array<float,3> delta{},square{};
    for(size_t i=0;i<delta.size();++i) {
        if(!SpatialFloat(left[i]) || !SpatialFloat(right[i]))return {};
        delta[i]=Float(left[i])-Float(right[i]);
        if(!supported(delta[i]))return {};
        // Guest MAC in this slice rounds the multiply and add separately.
        const volatile float rounded=delta[i]*delta[i];
        square[i]=rounded;
        if(!supported(square[i]) || (delta[i]!=0 && square[i]==0))return {};
    }
    const volatile float first_sum=square[0]+square[1];
    const float sum=first_sum+square[2];
    if(!supported(sum))return {};
    return SpatialLength{{
        std::bit_cast<uint32_t>(delta[0]),std::bit_cast<uint32_t>(delta[1]),
        std::bit_cast<uint32_t>(delta[2])},std::bit_cast<uint32_t>(sum),
        std::bit_cast<uint32_t>(std::sqrt(sum))};
}
inline uint32_t FirstSpatialMismatch(
    const SpatialLength& expected,const std::array<uint32_t,5>& observed,
    const std::array<uint32_t,5>& sites) {
    const std::array<uint32_t,5> words{
        expected.delta[0],expected.delta[1],expected.delta[2],expected.sum,expected.length};
    for(size_t i=0;i<words.size();++i) {
        if(words[i]==observed[i] || !((words[i]|observed[i])&0x7fffffffu))continue;
        // Preserve exact classification at zero. Small sqrt approximation
        // differences on positive normal values do not change the diagnosis.
        if(i==4 && words[i]>=0x00800000u && words[i]<0x7f800000u &&
            observed[i]>=0x00800000u && observed[i]<0x7f800000u &&
            std::max(words[i],observed[i])-std::min(words[i],observed[i])<=4)continue;
        return sites[i];
    }
    return 0;
}
// Guest affine interpolation before either distance, PCs 0x0170–0x0220
// and 0x033c–0x03c4. Each row is [r0, r1, r2, translation].
struct SpatialTransform {
    uint32_t base;
    uint32_t slope;
    uint32_t position;
};
constexpr uint32_t FiniteClass56(uint32_t value) {
    return (value&0x7fffffffu)<0x7f800000u?value:0;
}
inline std::optional<float> SpatialMad(float x,float y,float add) {
    const volatile float product=x*y;
    if(!SpatialFloat(std::bit_cast<uint32_t>(static_cast<float>(product))) ||
        (product==0 && x!=0 && y!=0))return {};
    const float sum=product+add;
    if(!SpatialFloat(std::bit_cast<uint32_t>(sum)))return {};
    return sum;
}
inline std::optional<float> ReplaySpatialAffine(
    const std::array<uint32_t,4>& row,const std::array<uint32_t,3>& coordinate) {
    if(!std::ranges::all_of(row,SpatialFloat) ||
        !std::ranges::all_of(coordinate,SpatialFloat))return {};
    std::optional<float> value=Float(row[3]);
    for(size_t i:{2u,1u,0u}) {
        value=SpatialMad(Float(row[i]),Float(coordinate[i]),*value);
        if(!value)return {};
    }
    return value;
}
inline std::optional<SpatialTransform> ReplaySpatialTransform(
    const std::array<uint32_t,4>& basis,const std::array<uint32_t,4>& target,
    const std::array<uint32_t,3>& coordinate,uint32_t weight) {
    if(!std::ranges::all_of(target,SpatialFloat) || !SpatialFloat(weight))return {};
    const auto bits=[](float value){return std::bit_cast<uint32_t>(value);};
    const auto base=ReplaySpatialAffine(basis,coordinate);
    if(!base)return {};
    std::optional<float> slope=Float(target[3])-*base;
    if(!SpatialFloat(bits(*slope)))return {};
    for(size_t i:{2u,1u,0u}) {
        slope=SpatialMad(Float(target[i]),Float(coordinate[i]),*slope);
        if(!slope)return {};
    }
    const auto value=SpatialMad(Float(weight),*slope,*base);
    if(!value)return {};
    return SpatialTransform{bits(*base),bits(*slope),bits(*value)};
}
inline std::optional<uint32_t> SpatialProjectionReject(const std::array<uint32_t,3>& words) {
    if(!std::ranges::all_of(words,SpatialFloat))return {};
    constexpr uint32_t z_clip=1, v_clip=2, u_clip=4;
    const auto u=Float(words[0]),v=Float(words[1]),z=Float(words[2]);
    return (z<=-1.0f?z_clip:0u) | (v<0.0f||v>1.0f?v_clip:0u) |
        (u<0.0f||u>1.0f?u_clip:0u);
}
inline std::optional<uint32_t> ReplaySpatialWeight(const std::array<uint32_t,3>& inputs) {
    if(!std::ranges::all_of(inputs,SpatialFloat))return {};
    const volatile float product=Float(inputs[0])*Float(inputs[1]);
    const float weight=product*Float(inputs[2]);
    if(!SpatialFloat(std::bit_cast<uint32_t>(static_cast<float>(product))) ||
        !SpatialFloat(std::bit_cast<uint32_t>(weight)))return {};
    return std::bit_cast<uint32_t>(std::clamp(weight,0.0f,1.0f));
}
constexpr bool SameSpatialBits(uint32_t a,uint32_t b) {
    return a==b || !((a|b)&0x7fffffffu);
}
constexpr bool SpatialControlFrame(int32_t frame) { return frame>=312 && frame<=351; }
constexpr uint32_t Lanes=64, WordsPerSite=3;
constexpr uint32_t WordCount=1+Lanes*Sites.size()*WordsPerSite;
inline bool Instrument(std::vector<uint32_t>& spirv,uint64_t fingerprint,uint32_t binding) {
    if (!SupportedFingerprint(fingerprint) || spirv.size()<5) return false;
    constexpr uint32_t u32=1,f32=19,u64=31,boolean=113,void_type=153,ptr_word=147,ptr_input_word=6;
    uint32_t next=spirv[3];
    const auto id=[&]{return next++;};
    const auto emit=[](std::vector<uint32_t>& out,spv::Op op,std::initializer_list<uint32_t> args){
        out.push_back((static_cast<uint32_t>(args.size()+1)<<16)|op);
        out.insert(out.end(),args);
    };
    size_t first_type=0;
    uint32_t fn_type=0;
    for(size_t i=5;i<spirv.size();){
        const auto n=spirv[i]>>16;
        if(!n || n>spirv.size()-i)return false;
        const auto op=static_cast<spv::Op>(spirv[i]&65535u);
        if(!first_type && op>=spv::OpTypeVoid && op<=spv::OpTypeForwardPointer)first_type=i;
        if(op==spv::OpTypeFunction && n==7u && spirv[i+2]==void_type &&
           std::all_of(spirv.begin()+i+3,spirv.begin()+i+7,[&](uint32_t type){return type==u32;}))
            fn_type=spirv[i+1];
        i+=n;
    }
    if(!first_type)return false;
    std::vector<uint32_t> annotations,decl,fn,result(spirv.begin(),spirv.begin()+5);
    const auto data=id(),block=id(),ptr_block=id(),buffer=id();
    emit(annotations,spv::OpDecorate,{data,spv::DecorationArrayStride,4});
    emit(annotations,spv::OpDecorate,{block,spv::DecorationBlock});
    emit(annotations,spv::OpMemberDecorate,{block,0,spv::DecorationOffset,0});
    emit(annotations,spv::OpDecorate,{buffer,spv::DecorationDescriptorSet,0});
    emit(annotations,spv::OpDecorate,{buffer,spv::DecorationBinding,binding});
    emit(decl,spv::OpTypeRuntimeArray,{data,u32});
    emit(decl,spv::OpTypeStruct,{block,data});
    emit(decl,spv::OpTypePointer,{ptr_block,spv::StorageClassStorageBuffer,block});
    emit(decl,spv::OpVariable,{ptr_block,buffer,spv::StorageClassStorageBuffer});
    std::array<uint32_t,Sites.size()+1> constants{};
    for(uint32_t i=0;i<constants.size();++i){constants[i]=id();emit(decl,spv::OpConstant,{u32,constants[i],i});}
    const auto c0=constants[0],c1=constants[1],c2=constants[2],c3=constants[3],c64=constants[64],c32=constants[32],cs=constants[Sites.size()];
    if(!fn_type){
        fn_type=id();
        emit(decl,spv::OpTypeFunction,{fn_type,void_type,u32,u32,u32,u32});
    }
    const auto rec=id(),lane=id(),site=id(),lo=id(),hi=id(),entry_label=id();
    emit(fn,spv::OpFunction,{void_type,rec,0,fn_type});
    for(auto p:{lane,site,lo,hi})emit(fn,spv::OpFunctionParameter,{u32,p});
    emit(fn,spv::OpLabel,{entry_label});
    const auto flag_ptr=id(),flag=id(),enabled=id(),inrange=id(),active=id(),write=id(),merge=id();
    emit(fn,spv::OpAccessChain,{ptr_word,flag_ptr,buffer,c0,c0});
    emit(fn,spv::OpLoad,{u32,flag,flag_ptr});
    emit(fn,spv::OpINotEqual,{boolean,enabled,flag,c0});
    emit(fn,spv::OpULessThan,{boolean,inrange,lane,c64});
    emit(fn,spv::OpLogicalAnd,{boolean,active,enabled,inrange});
    emit(fn,spv::OpSelectionMerge,{merge,0});
    emit(fn,spv::OpBranchConditional,{active,write,merge});
    emit(fn,spv::OpLabel,{write});
    const auto row=id(),offset=id(),words=id(),base=id();
    emit(fn,spv::OpIMul,{u32,row,lane,cs});
    emit(fn,spv::OpIAdd,{u32,offset,row,site});
    emit(fn,spv::OpIMul,{u32,words,offset,c3});
    emit(fn,spv::OpIAdd,{u32,base,words,c1});
    for(auto [off,value]:std::array<std::pair<uint32_t,uint32_t>,3>{{{c0,c1},{c1,lo},{c2,hi}}}){
        const auto at=id(),ptr=id();
        emit(fn,spv::OpIAdd,{u32,at,base,off});
        emit(fn,spv::OpAccessChain,{ptr_word,ptr,buffer,c0,at});
        emit(fn,spv::OpStore,{ptr,value});
    }
    emit(fn,spv::OpBranch,{merge});emit(fn,spv::OpLabel,{merge});
    emit(fn,spv::OpReturn,{});emit(fn,spv::OpFunctionEnd,{});
    uint32_t safe_lane=0,seen=0;
    bool main=false,globals=false,entry=false;
    std::vector<std::pair<uint32_t,uint32_t>> pending;
    const auto record=[&](uint32_t type,uint32_t value){
        if(!safe_lane)return false;
        const auto iter=std::lower_bound(Sites.begin(),Sites.end(),value);
        if(iter==Sites.end()||*iter!=value)return false;
        uint32_t bits=value,upper=c0;
        if(type==boolean){bits=id();emit(result,spv::OpSelect,{u32,bits,value,c1,c0});}
        else if(type==f32){bits=id();emit(result,spv::OpBitcast,{u32,bits,value});}
        else if(type==u64){
            bits=id();const auto shifted=id();upper=id();
            emit(result,spv::OpUConvert,{u32,bits,value});
            emit(result,spv::OpShiftRightLogical,{u64,shifted,value,c32});
            emit(result,spv::OpUConvert,{u32,upper,shifted});
        }else if(type!=u32)return false;
        emit(result,spv::OpFunctionCall,{void_type,id(),rec,safe_lane,constants[iter-Sites.begin()],bits,upper});
        ++seen;return true;
    };
    for(size_t i=5;i<spirv.size();){
        const auto n=spirv[i]>>16;const auto op=static_cast<spv::Op>(spirv[i]&65535u);
        if(i==first_type)result.insert(result.end(),annotations.begin(),annotations.end());
        if(op==spv::OpFunction){
            if(!globals){result.insert(result.end(),decl.begin(),decl.end());globals=true;}
            main=spirv[i+2]==39;
        }
        if(main && op!=spv::OpPhi && !pending.empty()){
            for(auto [type,value]:pending)if(!record(type,value))return false;
            pending.clear();
        }
        if(op==spv::OpEntryPoint){
            if(entry)return false;
            // SPIR-V <=1.3 permits only Input/Output variables in the
            // entry-point interface. >=1.4 requires all used globals.
            // 214450 exported version 0x00010300, so listing the new
            // StorageBuffer here made the diagnostic invalid.
            if (spirv[1]>=0x00010400u) {
                result.push_back(spirv[i]+(1u<<16));
                result.insert(result.end(),spirv.begin()+i+1,spirv.begin()+i+n);
                result.push_back(buffer);
            } else {
                result.insert(result.end(),spirv.begin()+i,spirv.begin()+i+n);
            }
            entry=true;
        }else result.insert(result.end(),spirv.begin()+i,spirv.begin()+i+n);
        if(main && n>=3){
            const auto type=spirv[i+1],value=spirv[i+2];
            if((type==u32||type==u64||type==f32||type==boolean) &&
               std::binary_search(Sites.begin(),Sites.end(),value)){
                if(value==187){
                    // Exact module's WorkgroupId input is %4. Discard all
                    // workgroups beyond X=0 and Y/Z=0, without touching guest EXEC.
                    const auto yp=id(),zp=id(),y=id(),z=id(),yz=id(),first=id();
                    safe_lane=id();
                    emit(result,spv::OpAccessChain,{ptr_input_word,yp,4,c1});
                    emit(result,spv::OpAccessChain,{ptr_input_word,zp,4,c2});
                    emit(result,spv::OpLoad,{u32,y,yp});emit(result,spv::OpLoad,{u32,z,zp});
                    emit(result,spv::OpBitwiseOr,{u32,yz,y,z});
                    emit(result,spv::OpIEqual,{boolean,first,yz,c0});
                    emit(result,spv::OpSelect,{u32,safe_lane,first,value,c64});
                }
                if(op==spv::OpPhi)pending.emplace_back(type,value);
                else if(!record(type,value))return false;
            }
        }
        if(op==spv::OpFunctionEnd)main=false;
        i+=n;
    }
    if(!entry||!globals||seen!=Sites.size()||!pending.empty())return false;
    result.insert(result.end(),fn.begin(),fn.end());result[3]=next;
    spirv=std::move(result);return true;
}
} // namespace Libs::Graphics::DemonsCountExecProbe
