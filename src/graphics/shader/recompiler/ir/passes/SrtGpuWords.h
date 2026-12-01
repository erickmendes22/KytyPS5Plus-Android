#pragma once

#include <cstdint>

namespace Libs::Graphics::ShaderRecompiler::IR {

struct Program;

struct SrtGpuPlanStats {
	uint32_t slots = 0;
	uint32_t scalar_candidates = 0;
	uint32_t cpu_required = 0;
	uint32_t selected = 0;
	bool unsupported = false;
};

// Classify immutable dependencies only. Never reads guest memory. The initial
// path keeps the existing DMA/page-table setup, original slots and CPU values;
// an auxiliary guest address is optional and is resolved by the renderer.
SrtGpuPlanStats PlanSrtGpuWords(Program& program, bool enabled);

} // namespace Libs::Graphics::ShaderRecompiler::IR
