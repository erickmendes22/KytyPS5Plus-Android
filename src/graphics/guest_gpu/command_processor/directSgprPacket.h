#pragma once
#include <cstdint>

namespace Libs::Graphics::HW::DirectSgprPacket {
enum class Bank : uint8_t { None, Ps, Gs, Hs, Cs };
struct Run { Bank bank=Bank::None; uint32_t slot=0, count=0; };
// Only canonical SET_SH_REG packets, wholly inside one ordinary user-data bank.
// All other registers, predication, malformed lengths and markers keep the
// original parser. The caller also verifies the registered handler identity.
constexpr Run Decode(uint32_t header,uint32_t offset,uint32_t remaining) noexcept {
    if((header&0xc000ffffu)!=0xc0007600u)return {};
    const uint32_t count=(header>>16u)&0x3fffu;
    if(!count || remaining<2u || count>remaining-2u)return {};
    if(offset>=0x240u && offset<=0x24fu) {
        const auto slot=offset-0x240u;
        return count<=16u-slot ? Run{Bank::Cs,slot,count}:Run{};
    }
    const auto low=offset&0x7fu, bank=offset>>7u;
    if(bank>2u || low<0xcu || low>0x2bu)return {};
    const auto slot=low-0xcu;
    return count<=32u-slot ? Run{static_cast<Bank>(bank+1u),slot,count}:Run{};
}
}
