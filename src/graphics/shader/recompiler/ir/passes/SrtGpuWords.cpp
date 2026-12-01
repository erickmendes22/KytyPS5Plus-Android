#include "graphics/shader/recompiler/ir/passes/SrtGpuWords.h"

#include "graphics/shader/recompiler/ir/ShaderIR.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {
namespace {

constexpr uint32_t MaxSlots = 4096;
constexpr uint32_t MaxGpuWords = 128;
constexpr size_t MaxGraphNodes = 65536;
constexpr uint64_t MaterialScalarShader = 0x552d823dcfcf2deeull;

// ReadConst is a reference to the retained raw read, not an independent CPU
// value. Following that edge is essential when a descriptor or another raw
// read consumes a slot that also appears in GPU code.
class Dependencies {
public:
	explicit Dependencies(const Program& program): program(program) {}

	bool Add(Value root) {
		std::vector<Value> pending {root};
		while (!pending.empty()) {
			const auto value = pending.back().Resolve();
			pending.pop_back();
			const auto* inst = value.TryInstruction();
			if (inst == nullptr || !nodes.insert(inst).second) continue;
			if (nodes.size() > MaxGraphNodes) return false;
			if (inst->GetOpcode() == ValueOpcode::ReadConst) {
				if (inst->NumArgs() != 2) return false;
				const auto slot = inst->Arg(1).Resolve();
				if (!slot.IsImmediate() || slot.GetType() != Type::U32 ||
				    slot.U32() >= program.srt_reads.size()) return false;
				pending.push_back(program.srt_reads[slot.U32()].value);
			} else {
				for (size_t arg = 0; arg < inst->NumArgs(); ++arg)
					pending.push_back(inst->Arg(arg));
			}
		}
		return true;
	}

	const Program& program;
	std::unordered_set<const Inst*> nodes;
};

bool IsRawRead(const Inst& inst) {
	return inst.GetOpcode() == ValueOpcode::LoadAddressU32 ||
	       inst.GetOpcode() == ValueOpcode::ReadConstBuffer ||
	       inst.GetOpcode() == ValueOpcode::LoadBufferU32;
}

bool HasIndirectLayout(const ShaderInfo& info) {
	return std::ranges::any_of(info.buffers, [](const auto& resource) {
		return resource.indirect_root != BufferResource::NoIndirectBuffer ||
		       !resource.indirect_resources.empty();
	}) || std::ranges::any_of(info.images, [](const auto& resource) {
		return resource.bindless || resource.indirect_root != ImageResource::NoIndirectImage ||
		       !resource.indirect_resources.empty();
	}) || std::ranges::any_of(info.samplers, [](const auto& resource) {
		return resource.bindless || resource.indirect_root != SamplerResource::NoIndirectSampler ||
		       !resource.indirect_resources.empty();
	});
}

bool SimpleScalarAddress(const Program& program, const Inst& raw, size_t& visited) {
	if (visited >= MaxGraphNodes) return false;
	if (raw.GetOpcode() != ValueOpcode::LoadAddressU32 || raw.NumArgs() != 4) return false;
	// This pass runs on Program, before ExtractResourcePlan converts flags.
	// MemoryFlags::pc must never be interpreted as SrtReadFlags::clean.
	const auto memory = raw.Flags<MemoryFlags>().index;
	if (memory >= program.memory_info.size() ||
	    program.memory_info[memory].kind != ResourceKind::ScalarAddress) return false;
	const auto* handle = raw.Arg(0).ResolveInstruction();
	if (handle == nullptr || handle->GetOpcode() != ValueOpcode::GetAddressResource ||
	    handle->NumArgs() != 2) return false;
	Dependencies address(program);
	// Direct user-data tables already have the cheap 64-byte scalar-run path.
	// Keep their original layout: the demonstrated gain is in addresses that
	// themselves depend on an earlier raw read (pointer or dynamic offset).
	if (!address.Add(raw.Arg(0)) || !address.Add(raw.Arg(1))) return false;
	const bool nested = std::ranges::any_of(address.nodes, [&](const Inst* inst) {
		return inst != &raw && IsRawRead(*inst);
	});
	const auto address_nodes = address.nodes.size();
	visited += address_nodes;
	if (!nested || visited > MaxGraphNodes) return false;
	for (size_t arg = 2; arg < raw.NumArgs(); ++arg)
		if (!address.Add(raw.Arg(arg))) return false;
	visited += address.nodes.size() - address_nodes;
	if (visited > MaxGraphNodes) return false;
	// Context-dependent address evaluation remains in the ordinary path in
	// this first port. Its reader/fixed-point contracts are not weakened.
	return std::ranges::none_of(address.nodes, [](const Inst* inst) {
		return inst->GetOpcode() == ValueOpcode::Phi ||
		       inst->GetOpcode() == ValueOpcode::ReadFirstLane;
	});
}

} // namespace

SrtGpuPlanStats PlanSrtGpuWords(Program& program, bool enabled) {
	SrtGpuPlanStats stats;
	stats.slots = static_cast<uint32_t>(program.srt_reads.size());
	program.info.srt_gpu_words.clear();
	program.info.flattened_srt_words = 0;
	for (auto& read: program.srt_reads) read.gpu_address_offset = UINT32_MAX;
	if (!enabled) return stats;
	if (!program.info.uses_dma || program.info.bda_writes || program.has_address_writes ||
	    !program.resource_tracking_complete || !program.srt_plan_complete ||
	    !program.source_reads.empty() || program.shader_hash == MaterialScalarShader ||
	    program.srt_reads.empty() || program.srt_reads.size() > MaxSlots ||
	    program.uniform_fill.fill.kind != UniformFillKind::None ||
	    !program.uniform_fill.pattern_size.IsEmpty() ||
	    !program.uniform_fill.element_count.IsEmpty() || HasIndirectLayout(program.info)) {
		stats.unsupported = true;
		return stats;
	}
	for (const auto& value: program.uniform_fill.values) {
		if (!value.IsEmpty()) { stats.unsupported = true; return stats; }
	}
	Dependencies all(program), cpu(program);
	std::unordered_map<const Inst*, uint32_t> aliases;
	for (const auto& read: program.srt_reads) {
		if (!all.Add(read.value)) { stats.unsupported = true; return stats; }
		if (const auto* raw = read.value.ResolveInstruction()) ++aliases[raw];
	}
	for (const auto& source: program.descriptor_sources) {
		if (source.indirect_descriptor || source.dword_count > source.dwords.size()) {
			stats.unsupported = true; return stats;
		}
		for (uint32_t word = 0; word < source.dword_count; ++word)
			if (!cpu.Add(source.dwords[word])) { stats.unsupported = true; return stats; }
	}
	// ResourcePlan::control_flow is populated by extraction later. At this
	// point the actual conditions and indirect targets are still on IR blocks.
	for (const auto* block: program.blocks) {
		if (!cpu.Add(block->condition) || !cpu.Add(block->indirect_target)) {
			stats.unsupported = true; return stats;
		}
	}
	// Every address operand, including guards/record counts of other raw
	// read kinds, remains a CPU dependency. Never delegate a pointer chase.
	for (const auto* inst: all.nodes) {
		if (!IsRawRead(*inst)) continue;
		for (size_t arg = 0; arg < inst->NumArgs(); ++arg)
			if (!cpu.Add(inst->Arg(arg))) { stats.unsupported = true; return stats; }
	}
	std::vector<uint8_t> gpu_used(program.srt_reads.size());
	for (const auto* block: program.blocks) {
		for (const auto& inst: *block) {
			if (inst.GetOpcode() != ValueOpcode::ReadConst || inst.NumArgs() != 2) continue;
			const auto slot = inst.Arg(1).Resolve();
			if (!slot.IsImmediate() || slot.GetType() != Type::U32 ||
			    slot.U32() >= gpu_used.size()) { stats.unsupported = true; return stats; }
			if (!inst.Uses().empty() || block->condition.ResolveInstruction() == &inst ||
			    block->indirect_target.ResolveInstruction() == &inst)
				gpu_used[slot.U32()] = 1;
		}
	}
	std::vector<uint8_t> scalar(program.srt_reads.size());
	size_t address_visits = 0;
	for (uint32_t slot = 0; slot < program.srt_reads.size(); ++slot) {
		const auto& read = program.srt_reads[slot];
		const auto* raw = read.value.ResolveInstruction();
		scalar[slot] = gpu_used[slot] && read.flat_offset == slot && raw != nullptr &&
		               aliases[raw] == 1 && SimpleScalarAddress(program, *raw, address_visits);
		stats.scalar_candidates += scalar[slot] != 0;
		// A root left in the CPU evaluator may consume another scalar read.
		// Mark its whole dependency closure, not only its address operands.
		if (!scalar[slot] && !cpu.Add(read.value)) { stats.unsupported = true; return stats; }
	}
	uint32_t next = static_cast<uint32_t>(program.srt_reads.size());
	for (uint32_t slot = 0; slot < program.srt_reads.size(); ++slot) {
		if (!scalar[slot]) continue;
		const auto* raw = program.srt_reads[slot].value.ResolveInstruction();
		if (cpu.nodes.contains(raw)) { ++stats.cpu_required; continue; }
		if (program.info.srt_gpu_words.size() == MaxGpuWords) continue;
		program.info.srt_gpu_words.push_back({slot, next, next + 1});
		program.srt_reads[slot].gpu_address_offset = next;
		next += 2;
	}
	stats.selected = static_cast<uint32_t>(program.info.srt_gpu_words.size());
	if (stats.selected != 0) program.info.flattened_srt_words = next;
	return stats;
}

} // namespace Libs::Graphics::ShaderRecompiler::IR
