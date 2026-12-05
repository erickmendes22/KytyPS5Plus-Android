#pragma once
#include <cstdint>
namespace Libs::Graphics::DemonsHotVolumePolicy {
// Optional gameplay experiment only. The two 3D outputs are not replaced
// with guessed values. Never alter another title, shader or indirect dispatch.
constexpr bool Skip(bool ds, bool selected, uint64_t hash, uint32_t opcode) {
    return ds && selected && hash == 0xb358b44018ddbcafull && opcode == 0x15u;
}
}
