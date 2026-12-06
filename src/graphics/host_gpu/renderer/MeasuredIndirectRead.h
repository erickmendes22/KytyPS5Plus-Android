#pragma once
#include <cstdint>
#include <array>
#include <cstddef>
#include <span>

namespace Libs::Graphics::MeasuredIndirectRead {
inline constexpr uint32_t TargetCount = 9;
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
