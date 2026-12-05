#pragma once
#include <cstdint>

namespace Libs::Graphics::MeasuredIndirectRead {
// #981: these are SRT scalar reads, not dispatch-indirect arguments. The
// pairs scope work only; they never certify native ownership or byte values.
constexpr bool Target(uint32_t opcode, uint64_t shader, uint64_t address, uint64_t bytes) {
    return opcode == 0x16u && bytes == 4 &&
        ((shader == 0x503037057cade3dfull && address == 0x20fa6b890ull) ||
         (shader == 0x873eb8affbd8bf12ull && address == 0x207b22960ull));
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
