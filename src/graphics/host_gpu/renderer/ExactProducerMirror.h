#pragma once
#include <cstdint>
#include <initializer_list>

namespace Libs::Graphics::ExactProducerMirror {
// The two measured table shapes have an identity on every lane of the
// complete canonical producer, independently of its actual binding address.
// This is not a guest-backing clean-page claim.
inline constexpr uint64_t Matrix=0x208880010ull, Shared=0x20ed7fcb0ull;
inline constexpr uint64_t MatrixBytes=796u*4u, SharedBytes=180u*4u;
constexpr bool Inside(uint64_t address,uint64_t bytes,uint64_t begin,uint64_t length) {
    return bytes && bytes<=length && address>=begin && address-begin<=length-bytes;
}
constexpr bool KnownSpan(uint64_t address,uint64_t bytes) {
    return !((address|bytes)&3u) &&
        (Inside(address,bytes,Matrix,MatrixBytes)||Inside(address,bytes,Shared,SharedBytes));
}
constexpr bool Identity(uint64_t address,uint64_t bytes,uint32_t period,bool canonical) {
    return canonical && address && !(address&3u) && bytes<=UINT64_MAX-address &&
        ((bytes==MatrixBytes && period==796) || (bytes==SharedBytes && period==180));
}
// A failed broad proof is not retried for this writer. Temporary pending
// publications are tested before admission and do not poison the proof.
// Every overlapping write/rebind retires the record; actual page downloads
// retire this view even when the record is retained as a diagnostic witness.
struct Authority {
    bool eligible=false, validated=false, retired=false;
    uint64_t image_epoch=0;
    void Reset(bool enabled) { *this={enabled,false,false,0}; }
    void Retire() { retired=true;validated=false; }
    bool Available() const { return eligible&&!retired; }
    template<class Verify>
    bool Admit(bool stable,uint64_t epoch,Verify&& verify) {
        if(!Available()||!stable)return false;
        if(validated&&image_epoch==epoch)return true;
        if(!verify()){Retire();return false;}
        validated=true;image_epoch=epoch;return true;
    }
};
inline constexpr unsigned ScalarBudget=16;
constexpr bool MeasuredScalar(uint32_t opcode,uint64_t address,uint64_t bytes) {
    if(bytes!=4)return false;
    if(opcode==0x16u)return address==Shared+48u*4u || address==Matrix+48u*4u;
    if(opcode!=0x15u)return false;
    if(address==0x20ec7ff70ull)return true;
    for(unsigned i:{768u,608u,180u,24u})if(address==Matrix+i*4u)return true;
    for(unsigned i:{156u,72u,80u,168u})if(address==Shared+i*4u)return true;
    return false;
}
}
