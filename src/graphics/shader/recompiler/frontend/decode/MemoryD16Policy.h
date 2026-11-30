#pragma once
#include <cstdint>
namespace Libs::Graphics::ShaderRecompiler::Decoder::MemoryD16Policy {
// GFX10 native partial destinations use the existing SDWA word selectors.
// 6 = full dword, 4 = low 16, 5 = high 16. DST_U=preserve.
[[nodiscard]] constexpr uint32_t FlatLoadSelector(uint32_t encoding) {
    return encoding==0x24u?4u:encoding==0x25u?5u:6u;
}
[[nodiscard]] constexpr uint32_t BufferLoadSelector(uint32_t encoding) {
    switch(encoding) {
        case 0x20u:case 0x22u:case 0x24u:case 0x80u:return 4u;
        case 0x21u:case 0x23u:case 0x25u:case 0x26u:return 5u;
        default:return 6u;
    }
}
}
