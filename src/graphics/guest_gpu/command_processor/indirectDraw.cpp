// --gpu-indirect: DRAW_INDIRECT, DRAW_INDEX_INDIRECT and their _MULTI forms executed as Vulkan
// indirect draws, so the command processor never reads arguments that a shader of the open
// command buffer wrote (a synchronous submit-and-wait readback per packet). See
// graphics/host_gpu/renderer/renderIndirect.h for the host side.

#include "common/assert.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/perfWaits.h"
#include "graphics/guest_gpu/command_processor/commandProcessor.h"
#include "graphics/guest_gpu/command_processor/demonsMatrixCpRead.h"
#include "graphics/guest_gpu/command_processor/demons038Policy.h"
#include "graphics/guest_gpu/command_processor/pm4Dispatch.h"
#include "graphics/guest_gpu/pm4.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/renderer/ufcPerf.h"
#include "kernel/memory.h"
#include <fmt/format.h>

#include <algorithm>
#include <atomic>

namespace Libs::Graphics {

namespace {

// NGG vertex shaders receive SPI_SHADER_USER_DATA_GS_n in s(8 + n) (ShaderParams user_data_base).
constexpr uint32_t VertexUserDataFirstSgpr = 8;

// The absolute SGPR a packet's user-data destination register names, or false if the vertex
// prologue cannot provide it.
bool ToVertexSgpr(uint32_t location, int8_t& sgpr) {
	if (location == Pm4::SH_NOP) {
		sgpr = -1;
		return true;
	}
	if (location < Pm4::SPI_SHADER_USER_DATA_GS_0 || location > Pm4::SPI_SHADER_USER_DATA_GS_31) {
		return false;
	}
	sgpr = static_cast<int8_t>(VertexUserDataFirstSgpr + (location - Pm4::SPI_SHADER_USER_DATA_GS_0));
	return true;
}

void LogUnsupportedPacket(const char* reason,const IndirectDrawArgs& args,
                          uint64_t submit,uint64_t tick) {
	static std::atomic<uint32_t> log_count {0};
    const auto n=log_count.fetch_add(1,std::memory_order_relaxed);
	if (n < 16) {
		LOGF("GPU indirect draw: CPU path for %s\n", reason);
	}
    if(UfcPerf::AstroEnabled() && (n<32 || n%128==0))Log::WriteToConsoleAndLog(fmt::format(
        "[ASTRO_INDIRECT_FALLBACK] stage=packet event={} reason=\"{}\" opcode=0x{:x} submit={} tick={} args=0x{:x} count_addr=0x{:x} stride={} max={} indexed={}\n",
        n,reason,Common::PerfStats::CurrentPm4Opcode(),submit,tick,args.args_addr,args.count_addr,
        args.stride,args.max_count,args.indexed));
}

} // namespace

bool CommandProcessor::TryDrawIndirectOnGpu(uint32_t data_offset, uint32_t max_count,
                                            const volatile uint32_t* count_addr,
                                            uint32_t stride_in_bytes,
                                            IndirectDrawRegisters registers, bool indexed,
                                            bool ds_split_child,
                                            const uint32_t* ds_instance_value) {
	if (max_count == 0) {
		return false; // Nothing to draw and nothing to read either way.
	}
	if (ds_instance_value && (!ds_split_child ||
	    registers.instance_offset != Demons038::ObservedInstanceRegister ||
	    registers.vertex_offset != Pm4::SH_NOP)) return false;
	IndirectDrawArgs args {};
	args.args_addr  = m_draw_indirect_args_base_addr + data_offset;
	args.stride     = stride_in_bytes;
	args.max_count  = max_count;
	args.count_addr = reinterpret_cast<uint64_t>(count_addr);
	args.indexed    = indexed;
	args.ds_split_child = ds_split_child;
	if ((args.args_addr & 3u) != 0 || (stride_in_bytes & 3u) != 0 || (args.count_addr & 3u) != 0) {
		LogUnsupportedPacket("unaligned records",args,m_submit_id,GetScheduler().CurrentTick());
		return false;
	}
	static_assert(IndirectDrawPacketPolicy::NoRegister == Pm4::SH_NOP);
	if (IndirectDrawPacketPolicy::RequiresCpu(registers.index_offset, registers.draw_index)) {
		// Current GPU prologue handles vertex/instance bases, not an arbitrary
		// first-index or subdraw-index user SGPR. Preserve guest semantics.
		LogUnsupportedPacket(registers.draw_index != Pm4::SH_NOP ?
		    "a subdraw-index user SGPR" : "a first-index user SGPR",args,m_submit_id,GetScheduler().CurrentTick());
		return false;
	}
	args.sgprs.enabled = true;
	if (!ToVertexSgpr(registers.vertex_offset, args.sgprs.vertex_sgpr) ||
	    !ToVertexSgpr(registers.instance_offset, args.sgprs.instance_sgpr)) {
		LogUnsupportedPacket("offsets outside the vertex user data",args,m_submit_id,GetScheduler().CurrentTick());
		return false;
	}
	auto& executor = m_renderer.GetRenderExecutor();
	if (Config::GpuIndirectPredictsEmpty() && executor.IndirectDrawLikelyEmpty(args.args_addr)) {
        if(UfcPerf::AstroEnabled())LogUnsupportedPacket("predicted empty",args,m_submit_id,GetScheduler().CurrentTick());
		Common::PerfStats::Count(Common::PerfStats::Counter::IndirectDrawsCpuEmpty);
		return false;
	}
	if (indexed) {
		args.index_type_and_size = m_index_type_and_size;
		args.index_base_addr     = m_index_base_addr;
		args.index_buffer_size   = m_index_buffer_size;
	}

	// The shader takes the offsets from the draw parameters; the CPU path would write the
	// record's values here. Generic draws use zero; the exact DS child retains the
	// proven CPU-visible value while the shader still receives its original destination.
	for (const auto location: {registers.vertex_offset, registers.instance_offset}) {
		if (location != Pm4::SH_NOP) {
			g_hw_sh_indirect_func[location](*this, location,
			    Demons038::InitialOffset(location,registers.instance_offset,ds_instance_value));
		}
	}
	if (!executor.DrawIndirect(m_submit_id, CurrentBuffer(), args)) {
		return false;
	}
	m_pending_instances = {.records    = args.args_addr,
	                       .stride     = stride_in_bytes,
	                       .max_count  = max_count,
	                       .count_addr = count_addr};
	return true;
}

uint32_t CommandProcessor::NumInstances() {
	if (m_pending_instances.records != 0) {
		const auto pending  = m_pending_instances;
		m_pending_instances = {};
        if(UfcPerf::AstroEnabled()) {
            static std::atomic<uint64_t> events{};
            const auto n=events.fetch_add(1,std::memory_order_relaxed);
            if(n<32 || n%128==0)Log::WriteToConsoleAndLog(fmt::format(
                "[ASTRO_INDIRECT_NUM_INSTANCES] event={} opcode=0x{:x} submit={} tick={} args=0x{:x} count_addr=0x{:x} stride={} max={}\n",
                n,Common::PerfStats::CurrentPm4Opcode(),m_submit_id,GetScheduler().CurrentTick(),
                pending.records,reinterpret_cast<uint64_t>(pending.count_addr),pending.stride,pending.max_count));
        }
		uint32_t count      = pending.max_count;
		if (pending.count_addr != nullptr) {
			count = std::min(DemonsCausalMatrix::Mode()==DemonsCausalMatrix::CpCoherent ?
                DemonsMatrixCpRead::Read<uint32_t>(m_renderer,reinterpret_cast<uint64_t>(pending.count_addr)) :
                LibKernel::Memory::ReadAstroIndirectWord(pending.count_addr,"num_instances_count"), pending.max_count);
		}
		if (count != 0) {
			// instanceCount is the second word of both record layouts.
			const auto* last = reinterpret_cast<const volatile uint32_t*>(
			    pending.records + uint64_t {count - 1u} * pending.stride);
			m_num_instances = DemonsCausalMatrix::Mode()==DemonsCausalMatrix::CpCoherent ?
                DemonsMatrixCpRead::Read<uint32_t>(m_renderer,reinterpret_cast<uint64_t>(last+1)) :
                LibKernel::Memory::ReadAstroIndirectWord(last+1,"num_instances_value"); // As the CPU path leaves it.
			static std::atomic<uint32_t> log_count {0};
			if (log_count.fetch_add(1, std::memory_order_relaxed) < 8) {
				LOGF("GPU indirect draw: a later draw reads NUM_INSTANCES (%u) back\n",
				     m_num_instances);
			}
		}
	}
	return m_num_instances;
}

} // namespace Libs::Graphics
