#pragma once

#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

// Synthetic guest program passed through the real ExtractResourcePlan. The
// descriptor prefix is CPU-required; ReadConst users of the remaining slots
// model shader-only leaves. This does not claim coverage of a shipped shader.
namespace SrtBatchingFixture {
using namespace Libs::Graphics::ShaderRecompiler::IR;

inline Program MakeProgram(bool nested, uint32_t leaves = 64, uint32_t direct_offset = 64) {
    Program p;
    p.stage = Libs::Graphics::ShaderType::Vertex;
    p.user_data_base = 8;
    p.user_data_count = 2;
    p.srt_plan_complete = p.resource_tracking_complete = true;
    p.info.uses_dma = true;
    p.info.uses_flattened_srt = true;
    p.memory_info.push_back({.kind = ResourceKind::ScalarAddress, .planning_only = true});
    auto storage = std::make_unique<Block>();
    auto& block = *storage;
    block.id = 0;
    p.blocks.push_back(&block);
    p.block_storage.push_back(std::move(storage));
    const auto emit = [&](ValueOpcode op, std::initializer_list<Value> args = {}) {
        return Value(&block.AppendNewInst(op,args));
    };
    const auto lo = emit(ValueOpcode::GetUserData,{Value(ScalarReg(8))});
    const auto hi = emit(ValueOpcode::GetUserData,{Value(ScalarReg(9))});
    const auto root = emit(ValueOpcode::GetAddressResource,{lo,hi});
    const auto read = [&](Value handle,uint32_t offset) {
        const auto value = emit(ValueOpcode::LoadAddressU32,
            {handle,Value(offset),Value(0u),Value(true)});
        value.Instruction()->SetFlags(MemoryFlags{.index=0,.pc=0x40u+4u*uint32_t(p.srt_reads.size())});
        p.srt_reads.push_back({value,uint32_t(p.srt_reads.size())});
        return value;
    };
    DescriptorSource source;
    source.dword_count = 4;
    for(uint32_t i=0;i<4;++i) source.dwords[i]=read(root,4*i);
    p.descriptor_sources.push_back(source);
    p.info.buffers.push_back({.source=0});
    const auto leaf_handle = nested ? emit(ValueOpcode::GetAddressResource,
        {source.dwords[0],source.dwords[1]}) : root;
    for(uint32_t i=0;i<leaves;++i) read(leaf_handle,(nested ? 0 : direct_offset)+4*i);
    const auto srt = emit(ValueOpcode::GetSrtResource);
    for(uint32_t i=0;i<leaves;++i) {
        const auto word = emit(ValueOpcode::ReadConst,{srt,Value(i+4u)});
        // Retain an explicit GPU consumer without making it a resource root.
        emit(ValueOpcode::ReferenceU32,{word});
    }
    return p;
}

struct Event {
    enum Kind : uint8_t { Ordinary, Clean, Run, Mapped };
    uint64_t address;
    uint32_t words;
    Kind kind;
    bool ok;
    bool operator==(const Event&) const = default;
};

struct Backing {
    uint64_t root_address = 0x100000;
    uint64_t leaf_address = 0x200000;
    uint32_t leaf_count = 64;
    std::array<uint32_t,2> user{0x100000,0};
    bool refuse_leaf_run = false;
    bool record = true;
    uint64_t ordinary_calls = 0, clean_calls = 0, run_attempts = 0, run_successes = 0;
    uint64_t ordinary_words = 0, run_words = 0, mapped_calls = 0;
    std::vector<Event> events;
    static inline thread_local Backing* current = nullptr;

    Backing(bool nested,uint32_t leaves=64,uint32_t root_page_offset=0,uint32_t direct_offset=64)
        : root_address(0x100000u+root_page_offset),
          leaf_address(nested ? 0x200000u : root_address+direct_offset),leaf_count(leaves) {
        user[0]=uint32_t(root_address);
        user[1]=uint32_t(root_address>>32);
    }
    bool IsLeaf(uint64_t address) const {
        return address>=leaf_address && address<leaf_address+uint64_t(leaf_count)*4;
    }
    bool Word(uint64_t address,uint32_t& value) const {
        if(address&3) return false;
        if(address>=root_address && address<root_address+16) {
            const std::array<uint32_t,4> root{
                uint32_t(leaf_address),uint32_t(leaf_address>>32),256u,0u};
            value=root[(address-root_address)/4];
            return true;
        }
        if(IsLeaf(address)) {
            value=1000u+uint32_t((address-leaf_address)/4)*3u;
            return true;
        }
        return false;
    }
    bool ReadValues(uint64_t address,std::span<uint32_t> words) const {
        for(size_t i=0;i<words.size();++i)
            if(!Word(address+4*i,words[i])) return false;
        return true;
    }
    static bool Mapped(uint64_t address,uint64_t bytes) {
        auto& self=*current;
        ++self.mapped_calls;
        uint32_t value=0;
        bool ok=(bytes&3)==0;
        for(uint64_t i=0;ok && i<bytes;i+=4) ok=self.Word(address+i,value);
        if(self.record) self.events.push_back({address,uint32_t(bytes/4),Event::Mapped,ok});
        return ok;
    }
    static bool Read(void* userdata,uint64_t address,std::span<uint32_t> words) {
        auto& self=*static_cast<Backing*>(userdata);
        ++self.ordinary_calls;
        self.ordinary_words+=words.size();
        const bool ok=self.ReadValues(address,words);
        if(self.record) self.events.push_back({address,uint32_t(words.size()),Event::Ordinary,ok});
        return ok;
    }
    static bool Clean(void* userdata,uint64_t address,std::span<uint32_t> words) {
        auto& self=*static_cast<Backing*>(userdata);
        ++self.clean_calls;
        bool ok=true;
        for(size_t i=0;ok && i<words.size();++i)
            if(self.refuse_leaf_run && self.IsLeaf(address+4*i)) ok=false;
        if(ok) ok=self.ReadValues(address,words);
        if(self.record) self.events.push_back({address,uint32_t(words.size()),Event::Clean,ok});
        return ok;
    }
    static bool Run(void* userdata,uint64_t address,std::span<uint32_t> words) {
        auto& self=*static_cast<Backing*>(userdata);
        ++self.run_attempts;
        uint32_t ignored=0;
        bool ok=!words.empty() && words.size()<=16 &&
            (address>>12)==((address+words.size_bytes()-1)>>12);
        // Proof completes before output is touched, matching the batching
        // callback's contract. A refusal has no prefix to replay.
        for(size_t i=0;ok && i<words.size();++i)
            ok=self.Word(address+4*i,ignored) &&
                !(self.refuse_leaf_run && self.IsLeaf(address+4*i));
        if(ok) {
            ++self.run_successes;
            self.run_words+=words.size();
            ok=self.ReadValues(address,words);
        }
        if(self.record) self.events.push_back({address,uint32_t(words.size()),Event::Run,ok});
        return ok;
    }
    SrtRuntime Runtime(bool batching=true) {
        current=this;
        return {.user_data=user,.read_memory=Read,.userdata=this,.read_specialization_memory=Read,
            .mapped=Mapped,.read_branch_memory=Read,.read_clean_memory=Clean,
            .read_scalar_run=batching ? Run : nullptr};
    }
    std::vector<uint32_t> ExpectedFlat() const {
        std::vector<uint32_t> result{uint32_t(leaf_address),uint32_t(leaf_address>>32),256u,0u};
        for(uint32_t i=0;i<leaf_count;++i) result.push_back(1000u+i*3u);
        return result;
    }
};

} // namespace SrtBatchingFixture
