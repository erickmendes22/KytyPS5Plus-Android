#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {
class Inst;
// Immutable, plan-owned decoding only. Never retain guest bytes, branch
// results, reachability, or a memo value across evaluation generations.
struct SrtOperandReplay {
    static constexpr uint32_t Immediate=UINT32_MAX;
    static constexpr uint32_t Fallback=UINT32_MAX-1u;
    static constexpr uint32_t MaxSlots=1024;
    struct Operand {
        union { uint64_t bits=0; const Inst* inst; };
        uint32_t slot=Fallback;
    };
    struct Recipe {
        std::array<Operand,4> operands{};
        uint32_t user_reg=Fallback;
    };
    std::vector<Recipe> recipes;
    [[nodiscard]] const Recipe* Find(uint32_t slot) const {
        return slot<recipes.size()?&recipes[slot]:nullptr;
    }
    template<class Evaluate,class Original>
    static bool Read(const Operand& op,uint64_t& value,Evaluate&& evaluate,Original&& original) {
        if(op.slot==Immediate){value=op.bits;return true;}
        if(op.slot<Fallback && op.inst)return evaluate(op.inst,op.slot,value);
        return original(value);
    }
};
}
