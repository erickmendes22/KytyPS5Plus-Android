#include "graphics/shader/recompiler/ir/ShaderIR.h"
#include <array>
#include <bit>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace Libs::Graphics::ShaderRecompiler::IR;
using Libs::Graphics::ShaderType;
namespace {
constexpr std::array loads{ValueOpcode::LoadBufferU32,ValueOpcode::LoadBufferU32x2,
    ValueOpcode::LoadBufferU32x3,ValueOpcode::LoadBufferU32x4};
constexpr std::array stores{ValueOpcode::StoreBufferU32,ValueOpcode::StoreBufferU32x2,
    ValueOpcode::StoreBufferU32x3,ValueOpcode::StoreBufferU32x4};
void Check(bool ok,std::string_view why) {
    if(!ok) throw std::runtime_error(std::string(why));
}
// Construct the actual post-resource-tracking IR contract and run the
// production Program.cpp validator, including argument types, SSA and
// reverse-use links. No copied/mock validation algorithm.
void Validate(MemoryInfo mem,ValueOpcode op,bool bda,
              ShaderType stage=ShaderType::Compute) {
    Program p;
    p.stage=stage;
    p.shader_hash=0xd32c993b8a2f732eull; // diagnostic label, synthetic IR
    p.info.bda_writes=bda;
    p.info.uses_dma=mem.kind==ResourceKind::IndirectBuffer;
    p.has_address_writes=bda;
    p.resource_tracking_complete=true;
    p.memory_info.push_back(mem);
    p.block_storage.push_back(std::make_unique<Block>());
    auto* b=p.block_storage.back().get();
    p.blocks.push_back(b);
    const Value z(0u),one(1u),active(true);
    const Value resource(&b->AppendNewInst(ValueOpcode::GetBufferResource,{z,z,z,z}));
    const auto flags=std::bit_cast<uint64_t>(MemoryFlags{0u,0x4b8u});
    const auto width=BufferComponentCount(op);
    if(op==ValueOpcode::ReadConstBuffer) {
        b->AppendNewInst(op,{resource,z},flags);
    } else if(BufferAccessOf(op)==BufferAccess::Read) {
        b->AppendNewInst(op,{resource,z,z,z,active},flags);
    } else {
        Value data=one;
        if(op==ValueOpcode::StoreBufferU8)data=Value(uint8_t{1});
        else if(op==ValueOpcode::StoreBufferU16)data=Value(uint16_t{1});
        else if(width==2u)data=Value(&b->AppendNewInst(ValueOpcode::CompositeConstructU32x2,{one,z}));
        else if(width==3u)data=Value(&b->AppendNewInst(ValueOpcode::CompositeConstructU32x3,{one,z,z}));
        else if(width==4u)data=Value(&b->AppendNewInst(ValueOpcode::CompositeConstructU32x4,{one,z,z,z}));
        b->AppendNewInst(op,{resource,z,z,z,data,active},flags);
    }
    ValidateProgram(p,true);
}
void Reject(MemoryInfo m,ValueOpcode op,bool bda,
            ShaderType stage=ShaderType::Compute) {
    try { Validate(m,op,bda,stage); }
    catch(const std::runtime_error& error) {
        Check(std::string_view(error.what()).find("indirect buffer capability mismatch")!=
              std::string_view::npos,error.what());
        return;
    }
    throw std::runtime_error("invalid indirect access accepted");
}
}
int main() {
    try {
        unsigned positives=0,negatives=0;
        for(bool typed:{false,true}) for(uint32_t bits:{16u,32u})
            for(uint32_t channels=1;channels<=4;++channels) {
                MemoryInfo m;
                m.kind=ResourceKind::IndirectBuffer;
                m.formatted=true;
                m.typed=typed;
                m.data_bits=bits;
                m.component_count=channels;
                m.data_dwords=bits==16u?(channels+1u)/2u:channels;
                const auto load=loads[m.data_dwords-1],store=stores[m.data_dwords-1];
                const bool legacy=!typed && bits==32u && channels==1u;
                Check(m.SupportsIndirectRead(load,true),"tracker rejected supported load");
                Check(m.SupportsIndirectWrite(store,true),"tracker rejected supported store");
                Check(m.SupportsIndirectRead(load,false)==legacy,"legacy title scope widened");
                Check(!m.SupportsIndirectWrite(store,false),"legacy title writes widened");
                Validate(m,load,false);++positives;
                Validate(m,store,true);++positives;
                Reject(m,store,false);++negatives;
                if(!legacy){Reject(m,load,false,ShaderType::Pixel);++negatives;}
                // Wrong vector width, malformed D16 shape, nonzero component
                // offset, and formatted atomic must remain rejected.
                Reject(m,loads[m.data_dwords%4],false);++negatives;
                auto invalid=m;invalid.component_index=1u;
                Reject(invalid,load,false);++negatives;
                invalid=m;invalid.component_count=5u;
                Reject(invalid,load,false);++negatives;
                Reject(m,ValueOpcode::BufferAtomicIAdd32,true);++negatives;
                // Direct D16 XYZ and XYZW both occupy two DWORDs.
                m.kind=ResourceKind::Buffer;
                Validate(m,load,false);++positives;
                Validate(m,store,false);++positives;
            }
        MemoryInfo raw;
        raw.kind=ResourceKind::IndirectBuffer;
        for(uint32_t width=1;width<=4;++width) {
            raw.data_dwords=raw.component_count=width;
            Validate(raw,loads[width-1],false);++positives;
            Validate(raw,stores[width-1],true);++positives;
            Reject(raw,stores[width-1],false);++negatives;
        }
        raw.data_dwords=raw.component_count=1;
        for(uint32_t bits:{8u,16u}) {
            raw.data_bits=bits;
            Validate(raw,bits==8u?ValueOpcode::LoadBufferU8:ValueOpcode::LoadBufferU16,false);++positives;
            Validate(raw,bits==8u?ValueOpcode::StoreBufferU8:ValueOpcode::StoreBufferU16,true);++positives;
        }
        raw.data_bits=32u;
        Validate(raw,ValueOpcode::ReadConstBuffer,false);++positives;
        Validate(raw,ValueOpcode::BufferAtomicIAdd32,true);++positives;
        Reject(raw,ValueOpcode::BufferAtomicIAdd32,false);++negatives;
        std::cout<<"Yotei actual ValidateProgram: "<<positives<<" valid, "
                 <<negatives<<" invalid cases passed\n";
    } catch(const std::exception& e) {
        std::cerr<<"Yotei actual ValidateProgram failed: "<<e.what()<<'\n';return 1;
    }
}
namespace Common {
int DbgExitHandler(const char*,int,std::string_view text) {
    throw std::runtime_error(std::string(text));
}
int DbgExitHandler(const char*,int,fmt::text_style,std::string_view text) {
    throw std::runtime_error(std::string(text));
}
int DbgExitIfHandler(const char* expr,const char*,int) {throw std::runtime_error(expr);}
int DbgNotImplementedHandler(const char* expr,const char*,int) {throw std::runtime_error(expr);}
void DbgExit(int) {throw std::runtime_error("typed IR assertion");}
}
