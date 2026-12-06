#pragma once
#include <cstdint>
namespace Libs::Graphics::DsResetFaultHandoff {
inline constexpr uint64_t Address=0x23b2e9000ull;
constexpr bool Candidate(uint64_t fault,uint64_t bytes) { return fault==Address && bytes==1; }
constexpr bool Admit(uint64_t fault,uint64_t bytes,uint32_t count,uint64_t begin,uint64_t length,
                     uint64_t writer,uint64_t known,uint64_t current,bool exact) {
    if(!Candidate(fault,bytes) || count!=1 || length!=80 || !exact ||
       !writer || writer<=known || writer>current || begin<fault)return false;
    const auto delta=begin-fault;
    return delta==0x50 || delta==0xa0 || delta==0xf0;
}
}
