#pragma once
#include <cstdint>
#include "common/guestFaultWitness.h"
namespace Libs::Graphics::DsResetFaultHandoff {
// The timestamp records can move between launches. Check the actual first
// store and its destination rather than a historical allocation address.
inline constexpr uint64_t ResetRip=0x900a92611ull;
inline constexpr std::array<uint8_t,7> ResetStore{0x48,0xc7,0x00,0x00,0x00,0x00,0x00};
constexpr bool CandidateAddress(uint64_t fault,uint64_t bytes) {
    // The three permitted 80-byte records must all fit in the same 4 KiB page.
    return fault && bytes==1 && !(fault&7u) && fault<=UINT64_MAX-0x140 &&
           (fault&4095u)<=4096u-0x140u;
}
constexpr bool Candidate(uint64_t fault,uint64_t bytes,const Common::GuestFaultWitness::Evidence& guest) {
    if(!CandidateAddress(fault,bytes) || guest.rip!=ResetRip || guest.gpr[0]!=fault ||
       guest.code_bytes<ResetStore.size() || guest.code_bytes>guest.code.size())return false;
    for(std::size_t i=0;i<ResetStore.size();++i)if(guest.code[i]!=ResetStore[i])return false;
    return true;
}
constexpr bool Admit(uint64_t fault,uint64_t bytes,const Common::GuestFaultWitness::Evidence& guest,
                     uint32_t count,uint64_t begin,uint64_t length,
                     uint64_t writer,uint64_t known,uint64_t current,bool exact) {
    if(!Candidate(fault,bytes,guest) || count!=1 || length!=80 || !exact ||
       !writer || writer<=known || writer>current || begin<fault)return false;
    const auto delta=begin-fault;
    return delta==0x50 || delta==0xa0 || delta==0xf0;
}
}
