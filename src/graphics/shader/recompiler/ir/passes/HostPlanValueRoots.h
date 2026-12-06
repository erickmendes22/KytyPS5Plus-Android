#pragma once

namespace Libs::Graphics::ShaderRecompiler::IR {

// These are non-owning Value roots, not Inst::Uses(). Keep the traversal
// shared by live-plan identity resolution and retirement before emission.
// The backend still needs descriptor shape/indirect flags and flat offsets;
// do not erase the containers or replace the descriptor structures.
template<class Plan,class Visit>
void VisitHostPlanValueRoots(Plan& plan,Visit&& visit) {
    for(auto& source:plan.descriptor_sources) {
        for(auto& dword:source.dwords)visit(dword);
        if(source.indirect_descriptor) {
            auto& indirect=*source.indirect_descriptor;
            visit(indirect.key_count);
            visit(indirect.selector_first);
            visit(indirect.selector_mask);
        }
    }
    for(auto& read:plan.srt_reads)visit(read.value);
    for(auto& block:plan.control_flow)visit(block.condition);
    for(auto& value:plan.uniform_fill.values)visit(value);
    visit(plan.uniform_fill.pattern_size);
    visit(plan.uniform_fill.element_count);
}

// CompileProgram already consumed specialization from the independently
// retained ResourcePlan. Do NOT resolve the old roots: they no longer
// participate in host materialization, and may point into nodes being
// discarded. Drop the references without inspecting the target instruction.
template<class Plan>
void RetireHostPlanValueRoots(Plan& plan) {
    VisitHostPlanValueRoots(plan,[](auto& value){value={};});
    for(auto& write:plan.scalar_writes)write.value={};
}

} // namespace Libs::Graphics::ShaderRecompiler::IR
