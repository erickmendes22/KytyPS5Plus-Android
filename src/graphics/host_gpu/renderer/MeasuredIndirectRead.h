#pragma once
#include <cstdint>

namespace Libs::Graphics::MeasuredIndirectRead {
// #982: both measured SRT allocations relocate between launches. Shader
// identity only scopes attempts; the actual owner/version proves every byte.
constexpr bool Target(uint32_t opcode, uint64_t shader, uint64_t address, uint64_t bytes) {
    return opcode == 0x16u && bytes == 4 && address && !(address&3u) &&
        address<=UINT64_MAX-bytes &&
        (shader == 0x503037057cade3dfull || shader == 0x873eb8affbd8bf12ull);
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
