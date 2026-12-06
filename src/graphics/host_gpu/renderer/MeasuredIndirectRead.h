#pragma once
#include <cstdint>
#include <array>
#include <cstddef>
#include <span>
#include "MeasuredProducerWords.h"

namespace Libs::Graphics::MeasuredIndirectRead {
inline constexpr uint32_t TargetCount = 9;
inline constexpr uint32_t IndirectRecordTarget = TargetCount;
inline constexpr uint32_t IndirectInstanceTarget = TargetCount+1;
// #984: measured ordinary and branch readers. Identity only scopes attempts;
// actual ownership and exact writer version certify the returned word.
constexpr uint32_t TargetIndex(uint32_t opcode, uint64_t shader, uint64_t address,
                               uint64_t bytes, bool ordinary = true) {
    if (bytes != 4 || !address || (address&3u) || address>UINT64_MAX-bytes) return UINT32_MAX;
    if (ordinary && opcode == 0x16u) {
        switch(shader) {
        case 0x503037057cade3dfull: return 0;
        case 0x873eb8affbd8bf12ull: return 1;
        case 0x8d81d528da05dbb3ull: return 2;
        case 0xc81ea83ba9cf3225ull: return 3;
        case 0xb213157ad251f2c7ull: return 7;
        }
    }
    if (!ordinary && opcode == 0x15u) {
        if (shader == 0x2c94b316cd9a2ecaull) return 4;
        if (shader == 0x6b9fe9e6f4494251ull) return 5;
    }
    if (!ordinary && opcode == 0x16u && shader == 0x357f975113c02969ull) return 6;
    if (!ordinary && opcode == 0x16u && shader == 0x9f9677a03f555ffCull) return 8;
    return UINT32_MAX;
}
constexpr bool Target(uint32_t opcode,uint64_t shader,uint64_t address,uint64_t bytes,bool ordinary=true) {
    return TargetIndex(opcode,shader,address,bytes,ordinary)!=UINT32_MAX;
}
constexpr bool NativeLeafConsumer(uint32_t opcode,uint64_t shader) {
    const auto index=TargetIndex(opcode,shader,4,4,true);
    return index<4 || index==7;
}
// Only ordinary 0x16 readers already measured on the serial path; never
// replace strict branches or cross a guest page. A completed run does not wait.
constexpr uint32_t CompletedRunTarget(uint32_t opcode,uint64_t shader,uint64_t address,uint64_t bytes) {
    if (bytes < 8 || bytes > 64 || (bytes & 3u) ||
        address > UINT64_MAX-bytes || bytes > 4096u-(address&4095u) ||
        !NativeLeafConsumer(opcode,shader)) return UINT32_MAX;
    return TargetIndex(opcode,shader,address,4,true);
}
template<class Read>
bool CompletedRun(uint64_t writer,uint64_t known,uint64_t current,
                  std::span<uint32_t> output,Read&& read) {
    if (!writer || writer>=current || writer>known || output.size()<2 || output.size()>16) return false;
    std::array<uint32_t,16> staged{};
    if (!read(staged.data())) return false;
    for (size_t i=0;i<output.size();++i) output[i]=staged[i];
    return true;
}
constexpr bool MeasuredShader(uint64_t shader) {
    return NativeLeafConsumer(0x16u,shader) ||
           Target(0x16u,shader,4,4,false);
}
// The original CP consumer reads all five words. Use a single authoritative
// span only when the entire record is in the same page and exact writer.
constexpr bool RecordSpan(uint32_t opcode,uint64_t address,uint64_t bytes) {
    return opcode==0x38u && address && !(address&3u) && bytes==20 &&
           address<=UINT64_MAX-bytes && bytes<=4096u-(address&4095u);
}
constexpr bool InstanceSpan(uint32_t opcode,uint64_t address,uint64_t bytes) {
    return opcode==0x38u && address && !(address&3u) && bytes==4 && address<=UINT64_MAX-bytes;
}
template<class Probe,class Wait,class Read>
bool ClosedRecord(uint64_t writer,uint64_t known,uint64_t current,
                  std::span<uint32_t,5> output,Probe&& probe,Wait&& wait,Read&& read) {
    if (!writer || writer>=current) return false;
    if (writer>known) {
        if (!probe()) return false;
        wait(writer);
    }
    std::array<uint32_t,5> staged{};
    if (!read(staged.data())) return false;
    for (size_t i=0;i<output.size();++i) output[i]=staged[i];
    return true;
}
// Observation only. A bound writable span is not proof that the shader
// actually wrote every byte. Never use this table to authorize a value.
class CandidateLedger {
public:
    struct Candidate {uint64_t address=0,bytes=0,tick=0,shader=0;};
    static constexpr bool Relevant(uint64_t a,uint64_t n) {
        if (!n || a>UINT64_MAX-n) return false;
        constexpr std::array<uint64_t,6> pages{0x207b10000ull,0x207b20000ull,
            0x20fa60000ull,0x20fa70000ull,0x20ed70000ull,0x2092e0000ull};
        for(auto p:pages) if(a<p+65536 && p<a+n)return true;
        return a<0x21de10000ull && 0x21de00000ull<a+n;
    }
    void Remember(uint64_t address,uint64_t bytes,uint64_t tick,uint64_t shader) {
        if (!tick || !shader || (!Relevant(address,bytes) &&
            !(shader==MeasuredProducerWords::Producer && MeasuredProducerWords::CandidateSize(bytes) && address<=UINT64_MAX-bytes)))return;
        entries[next++%entries.size()]={address,bytes,tick,shader};
    }
    Candidate Find(uint64_t address,uint64_t bytes,uint64_t tick) const {
        if (!tick || !bytes || address>UINT64_MAX-bytes)return {};
        Candidate result{};
        for(const auto& e:entries) {
            if(e.tick!=tick || !e.bytes || address>=e.address+e.bytes || e.address>=address+bytes)continue;
            // Partial overlap or competing dispatch/binding: identity unknown.
            if(address<e.address || address+bytes>e.address+e.bytes || result.shader)return {};
            result=e;
        }
        return result;
    }
    void Watch(uint64_t hash) {
        if(!hash)return;
        for(auto v:watched)if(v==hash)return;
        for(auto& v:watched)if(!v){v=hash;return;}
    }
    bool Watched(uint64_t hash) const {
        if(!hash)return false;
        for(auto v:watched)if(v==hash)return true;
        return false;
    }
private:
    std::array<Candidate,128> entries{};
    std::array<uint64_t,8> watched{};
    size_t next=0;
};
inline thread_local CandidateLedger candidates;
constexpr bool NativeLeafWriter(bool scoped,uint64_t writer,uint64_t current,bool exact) {
    return scoped && writer!=0 && writer<=current && exact;
}
// Never submit an open command buffer. The caller's probe validates the
// actual owner/version before a wait; read revalidates that same version and
// copies into a private word. Refusal never changes the caller's output.
template<class Probe, class Wait, class Read>
bool ClosedWord(uint64_t writer, uint64_t known, uint64_t current, uint32_t& out,
                Probe&& probe, Wait&& wait, Read&& read) {
    if (!writer || writer >= current) return false;
    if (writer > known) {
        if (!probe()) return false;
        wait(writer);
    }
    uint32_t candidate = 0;
    if (!read(candidate)) return false;
    out = candidate;
    return true;
}
}
