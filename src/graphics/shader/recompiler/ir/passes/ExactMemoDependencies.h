#pragma once

#include "graphics/shader/recompiler/ir/ShaderIR.h"

#include <unordered_set>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {

// Conservative union of every retained input, including inactive arms and
// values that may currently be dead. No address/value distinction or rebase.
// Unknown shape/size disables projection rather than materialization.
inline uint64_t ExactMemoDependencyMask(const ResourcePlan& plan) {
    if (!plan.resource_tracking_complete || !plan.srt_plan_complete ||
        !plan.source_reads.empty()) return UINT64_MAX;
    constexpr size_t MaxNodes = 8192;
    constexpr size_t MaxPending = MaxNodes * 8;
    std::unordered_set<const Inst*> seen;
    std::vector<const Inst*> pending;
    uint64_t mask = 0;
    bool valid = true;
    const auto mark = [&](uint32_t index) {
        if (index >= 64) valid = false;
        else mask |= uint64_t{1} << index;
    };
    const auto queue = [&](Value value) {
        if (const auto* inst = value.TryInstruction()) {
            if (pending.size() == MaxPending) valid = false;
            else pending.push_back(inst);
        }
    };
    for (const auto& inst : plan.value_storage) {
        if (pending.size() == MaxPending) return UINT64_MAX;
        pending.push_back(&inst);
    }
    for (const auto& source : plan.descriptor_sources) {
        if (source.dword_count > source.dwords.size()) return UINT64_MAX;
        for (uint32_t i = 0; i < source.dword_count; ++i) queue(source.dwords[i]);
        if (source.indirect_descriptor) {
            queue(source.indirect_descriptor->key_count);
            queue(source.indirect_descriptor->selector_first);
            queue(source.indirect_descriptor->selector_mask);
        }
    }
    for (const auto& read : plan.srt_reads) queue(read.value);
    for (const auto& block : plan.control_flow) queue(block.condition);
    for (const auto value : plan.uniform_fill.values) queue(value);
    queue(plan.uniform_fill.pattern_size);
    queue(plan.uniform_fill.element_count);
    for (const auto& direct : plan.srt_direct_reads) {
        if (!direct.inst) continue;
        queue(direct.low);
        queue(direct.high);
        if (direct.user_pair != UINT32_MAX) {
            mark(direct.user_pair);
            if (direct.user_pair == UINT32_MAX - 1) valid = false;
            else mark(direct.user_pair + 1);
        }
    }
#if !KYTY_HOST_X86
    // Portable native-walk roots address pairs directly in user_data.
    if (plan.srt_code) {
        for (const auto& root : plan.srt_code->roots) {
            if (root.pointer_offset < 0 || (root.pointer_offset & 3)) return UINT64_MAX;
            const auto first = static_cast<uint32_t>(root.pointer_offset) / 4;
            mark(first);
            mark(first + 1);
        }
    }
#endif
    while (valid && !pending.empty()) {
        const auto* inst = pending.back();
        pending.pop_back();
        if (!seen.insert(inst).second) continue;
        if (seen.size() > MaxNodes) return UINT64_MAX;
        if (inst->GetOpcode() == ValueOpcode::GetUserData) {
            if (inst->NumArgs() != 1 || inst->Arg(0).GetType() != Type::ScalarReg)
                return UINT64_MAX;
            const auto reg = RegIndex(inst->Arg(0).ScalarRegister());
            if (reg < plan.user_data_base) return UINT64_MAX;
            mark(reg - plan.user_data_base);
        }
        for (size_t i = 0; i < inst->NumArgs(); ++i) queue(inst->Arg(i));
    }
    return valid ? mask : UINT64_MAX;
}

} // namespace Libs::Graphics::ShaderRecompiler::IR
