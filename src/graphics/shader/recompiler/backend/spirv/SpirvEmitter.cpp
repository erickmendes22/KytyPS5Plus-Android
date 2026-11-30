#include "graphics/shader/recompiler/backend/spirv/SpirvEmitter.h"

#include "common/assert.h"
#include "common/logging/log.h"
#include "graphics/shader/recompiler/backend/spirv/laneBranches.h"
#include "graphics/shader/recompiler/backend/spirv/ldsInt64StoragePolicy.h"
#include "graphics/shader/recompiler/backend/spirv/spirvEmitterInternal.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"

#include <cstdlib>

#include <algorithm>
#include <array>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <fmt/format.h>

namespace Libs::Graphics::ShaderRecompiler::Spirv {

namespace {

// Rejection is fatal, matching the other unsupported-shader paths. Emitting SPIR-V that declares a
// capability the device does not expose would only fail later inside vkCreateShaderModule.
[[noreturn]] void RejectUnsupportedShader(const IR::Program& program, const char* feature) {
	EXIT("native shader rejected: hash=0x%016" PRIx64 " stage=%u needs %s, which this Vulkan "
	     "device does not support\n",
	     program.shader_hash, static_cast<unsigned>(program.stage), feature);
	std::abort();
}

[[noreturn]] void Fail(const IR::Program& program, const char* reason) {
	EXIT("SPIR-V validation failed: hash=0x%016" PRIx64 " stage=%u reason=%s\n",
	     program.shader_hash, static_cast<unsigned>(program.stage), reason);
	std::abort();
}

void ValidateNativeProgram(const IR::Program& program, bool lds_storage) {
	std::vector<bool> live_buffers(program.info.buffers.size());
	bool uses_lds = false;
	bool uses_gds = false;
	const auto uses_mapping = [](const auto& resource) {
		return resource.indirect_root != UINT32_MAX;
	};
	bool uses_flattened_srt = std::ranges::any_of(program.info.buffers, uses_mapping) ||
	                          std::ranges::any_of(program.info.images, uses_mapping);
	const auto planning_only_handle = [&](const IR::Inst& handle) {
		return !handle.Uses().empty() &&
		       std::ranges::all_of(handle.Uses(), [&](const IR::Use& use) {
			       const auto op = use.user->GetOpcode();
			       if (op != IR::ValueOpcode::LoadAddressU32 &&
			           op != IR::ValueOpcode::ReadConstBuffer) {
				       return false;
			       }
			       const auto index = use.user->Flags<IR::MemoryFlags>().index;
			       return index < program.memory_info.size() &&
			              program.memory_info[index].planning_only;
		       });
	};
	const auto indirect_buffer_handle = [&](const IR::Inst& handle) {
		return program.info.uses_dma && handle.NumArgs() == 4u && !handle.Uses().empty() &&
		       std::ranges::all_of(handle.Uses(), [&](const IR::Use& use) {
			       if (IR::BufferAccessOf(use.user->GetOpcode()) != IR::BufferAccess::Read) {
				       return false;
			       }
			       const auto index = use.user->Flags<IR::MemoryFlags>().index;
			       return index < program.memory_info.size() &&
			              program.memory_info[index].kind == IR::ResourceKind::IndirectBuffer;
		       });
	};
	const auto local_flat_handle = [&](const IR::Inst& handle) {
		return !handle.Uses().empty() &&
		       std::ranges::all_of(handle.Uses(), [&](const IR::Use& use) {
			       if (IR::AddressOpcodeInfoOf(use.user->GetOpcode()).access == IR::AddressAccess::None)
				       return false;
			       const auto index = use.user->Flags<IR::MemoryFlags>().index;
			       return index < program.memory_info.size() &&
			              program.memory_info[index].kind == IR::ResourceKind::FlatLocal;
		       });
	};
	for (const auto* block: program.blocks) {
		for (const auto& inst: *block) {
			const auto op = inst.GetOpcode();
			uses_flattened_srt |= op == IR::ValueOpcode::ReadConst;
			if (IR::BufferAccessOf(op) != IR::BufferAccess::None ||
			    IR::SharedAccessOf(op) != IR::SharedAccess::None ||
			    IR::AddressOpcodeInfoOf(op).access != IR::AddressAccess::None) {
				const auto index = inst.Flags<IR::MemoryFlags>().index;
				if (index >= program.memory_info.size()) {
					Fail(program, "typed shader contains invalid memory metadata");
				}
				const auto& memory = program.memory_info[index];
				if (!memory.planning_only) {
					uses_lds |= memory.kind == IR::ResourceKind::FlatLocal;
					if (IR::SharedAccessOf(op) != IR::SharedAccess::None) {
						if (memory.kind != IR::ResourceKind::Lds && memory.kind != IR::ResourceKind::Gds) {
							Fail(program, "typed shader contains invalid shared-memory metadata");
						}
						uses_gds |= memory.kind == IR::ResourceKind::Gds;
						uses_lds |= memory.kind == IR::ResourceKind::Lds;
					} else if (memory.kind == IR::ResourceKind::Buffer ||
					           memory.kind == IR::ResourceKind::ScalarBuffer) {
						if (memory.resource >= program.info.buffers.size()) {
							Fail(program, "typed shader contains an invalid buffer resource");
						}
						live_buffers[memory.resource] = true;
						for (const auto child: program.info.buffers[memory.resource].indirect_resources) {
							if (child >= program.info.buffers.size()) {
								Fail(program, "typed shader contains an invalid indirect buffer resource");
							}
							live_buffers[child] = true;
						}
					}
				}
			}
			const auto dense = inst.Flags<uint32_t>();
			switch (inst.GetOpcode()) {
				case IR::ValueOpcode::GetBufferResource:
					if (planning_only_handle(inst) || indirect_buffer_handle(inst)) {
						break;
					}
					if (dense >= program.info.buffers.size()) {
						Fail(program, "typed buffer handle has an invalid dense resource");
					}
					break;
				case IR::ValueOpcode::GetBufferResourceIndex:
					if (dense >= program.info.buffers.size()) {
						Fail(program, "typed buffer selector has an invalid dense resource");
					}
					break;
				case IR::ValueOpcode::GetAddressResource:
					if (planning_only_handle(inst)) {
						break;
					}
					if (inst.NumArgs() != 2 || (!program.info.uses_dma && !local_flat_handle(inst))) {
						Fail(program, "typed address handle has invalid DMA metadata");
					}
					break;
				case IR::ValueOpcode::GetScratchResource:
					if (inst.NumArgs() != 0 || program.scratch_dwords == 0) {
						Fail(program, "typed scratch handle has invalid shader metadata");
					}
					break;
				case IR::ValueOpcode::GetImageResource:
					if (dense >= program.info.images.size()) {
						Fail(program, "typed image handle has an invalid dense resource");
					}
					break;
				case IR::ValueOpcode::GetSamplerResource:
					if (dense >= program.info.samplers.size()) {
						Fail(program, "typed sampler handle has an invalid dense resource");
					}
					break;
				case IR::ValueOpcode::ReadConst: {
					const auto slot = inst.Arg(1).Resolve();
					if (!slot.IsImmediate() || slot.GetType() != IR::Type::U32 ||
					    slot.U32() >= program.srt_reads.size()) {
						Fail(program, "flattened SRT read has an invalid dense slot");
					}
					break;
				}
				default: break;
			}
		}
	}
	using Kind = IR::DescriptorBindingKind;
	std::array<uint32_t, static_cast<size_t>(Kind::Count)> expected {};
	auto& buffer_count = expected[static_cast<size_t>(Kind::Buffers)];
	auto& uniform_count = expected[static_cast<size_t>(Kind::UniformBuffers)];
	for (uint32_t index = 0; index < program.info.buffers.size(); ++index) {
		const auto& buffer = program.info.buffers[index];
		if (buffer.uniform && !live_buffers[index]) {
			Fail(program, "native uniform buffer is not live");
		}
		uniform_count += buffer.uniform;
		const auto slot = live_buffers[index] && !buffer.uniform ? buffer_count : UINT32_MAX;
        if (live_buffers[index] && !buffer.uniform) buffer_count += buffer.chunk_count;
		if (buffer.live != live_buffers[index] || (!buffer.uniform && buffer.descriptor_index != slot)) {
			Fail(program, "native buffer descriptor index does not match shader topology");
		}
	}
	for (uint32_t index = 0, slot = buffer_count; index < program.info.buffers.size(); ++index) {
		if (program.info.buffers[index].uniform && program.info.buffers[index].descriptor_index != slot++) {
			Fail(program, "native uniform buffer slot does not match shader topology");
		}
	}
	for (const auto& image: program.info.images) {
		const auto kind = IR::DescriptorBindingForImage(image);
		if (!kind.has_value()) {
			Fail(program, "native shader plan has an invalid image class");
		}
		if (image.mip_count == 0u ||
		    (image.mip_mode != IR::ImageMipMode::Dynamic && image.mip_count != 1u)) {
			Fail(program, "native shader plan has an invalid image mip descriptor count");
		}
        // Bindless images live in the shared set 1 table, not the stage-local
        // set 0 arrays. Match DefineResources without weakening native slots.
        if (image.bindless) {
            if (!program.bindless_images ||
                image.resource_class != IR::ImageResourceClass::Sampled ||
                image.indirect_root == IR::ImageResource::NoIndirectImage) {
                Fail(program, "invalid bindless image topology");
            }
            continue;
        }
		auto& count = expected[static_cast<size_t>(*kind)];
		if (image.descriptor_index != count) {
			Fail(program, "native image descriptor index does not match shader topology");
		}
		count += image.mip_count;
	}
	expected[static_cast<size_t>(Kind::Samplers)] = static_cast<uint32_t>(program.info.samplers.size());
	expected[static_cast<size_t>(Kind::Gds)] = uses_gds;
	expected[static_cast<size_t>(Kind::SharedMemory)] = uses_lds && lds_storage;
	expected[static_cast<size_t>(Kind::BdaPagetable)] = program.info.uses_dma;
	expected[static_cast<size_t>(Kind::FaultBuffer)] = program.info.uses_dma;
	expected[static_cast<size_t>(Kind::FlattenedSrt)] = uses_flattened_srt;
	expected[static_cast<size_t>(Kind::ShaderData)] =
	    program.bindings.ShaderDataDwords() != 0 && !program.bindings.UsesPushData();
	uint64_t descriptor_mask = 0;
	for (uint32_t index = 0; index < expected.size(); ++index) {
		if (expected[index] != 0) descriptor_mask |= uint64_t{1} << index;
	}
	if (program.bindings.descriptor_counts != expected ||
	    program.bindings.descriptor_mask != descriptor_mask) {
		Fail(program, "native descriptor counts do not match shader topology");
	}
	const auto shader_data_dwords = program.bindings.ShaderDataDwords();
	const auto& registers = program.info.user_data_registers;
	const bool has_dispatch_threads = program.bindings.dispatch_thread_dword != IR::PushData::NoStart;
	const bool has_group_base = program.bindings.group_base_dword != IR::PushData::NoStart;
	const auto fixed_dwords = static_cast<uint32_t>(registers.size()) +
	                          (has_dispatch_threads ? 3u : 0u) + (has_group_base ? 3u : 0u);
	if ((program.bindings.UsesPushData() &&
	     !IR::PushData::CanFit(program.bindings.push_data_start_dword, shader_data_dwords)) ||
	    (has_dispatch_threads && (program.stage != ShaderType::Compute ||
	                              program.bindings.dispatch_thread_dword != registers.size())) ||
	    (has_group_base && (program.stage != ShaderType::Compute ||
	                        program.bindings.group_base_dword + 3u != fixed_dwords)) ||
	    program.bindings.memory_offset_dword != fixed_dwords ||
	    !std::is_sorted(registers.begin(), registers.end()) ||
	    std::adjacent_find(registers.begin(), registers.end()) != registers.end()) {
		Fail(program, "native shader-data layout is inconsistent");
	}
}

} // namespace

namespace {

// KYTY_LANE_BRANCHES_HAZARDS=<hex>: LaneBranchHazard bits to convert anyway (bisecting aid).
uint32_t LaneBranchAllowedHazards() {
	static const uint32_t allowed = [] {
		const char* spec = std::getenv("KYTY_LANE_BRANCHES_HAZARDS");
		return spec != nullptr ? static_cast<uint32_t>(std::strtoul(spec, nullptr, 16)) : 0u;
	}();
	return allowed;
}

} // namespace

std::vector<uint32_t> EmitProgram(IR::Program& program, ShaderStageInputInfo input_info,
                                  uint32_t push_data_start_dword, bool maintenance8_enabled,
                                  const ShaderDeviceFeatures& device_features,
                                  const ShaderDeviceQuirks&   device_quirks,
                                  bool                        emit_debug_info) {
	using namespace Emitter;

	if (program.stage != ShaderType::Compute && program.stage != ShaderType::Vertex &&
	    program.stage != ShaderType::Pixel && program.stage != ShaderType::Mesh &&
	    program.stage != ShaderType::Local && program.stage != ShaderType::TessellationControl &&
	    program.stage != ShaderType::TessellationEvaluation) {
		Fail(program, "binary SPIR-V emitter received an unsupported shader stage");
	}
	if (!program.srt_plan_complete || !program.resource_tracking_complete ||
	    !program.shader_info_complete) {
		Fail(program, "SPIR-V emitter requires a fully planned native shader program");
	}
	IR::ValidateProgram(program, true);
	program.bindings = {.push_data_start_dword = push_data_start_dword};
	// Measured PPSA24156 and PPSA26344 compute shaders. Retain binary64
	// bits using integer SPIR-V on devices lacking native Float64.
	const char* yotei = std::getenv("KYTY_YOTEI_COMPAT");
	const bool yotei_fp64 = program.shader_hash == 0xeb13469f5d56dd21ull ||
	                       (yotei != nullptr && yotei[0] == '1' && yotei[1] == '\0');
	const bool software_float64 = program.info.float64 && !device_features.shader_float64 &&
	    (program.shader_hash == 0xbecd439e2fa1efd1ull ||
	     program.shader_hash == 0xdaced64c72398e80ull || yotei_fp64) &&
	    program.stage == ShaderType::Compute &&
	    input_info.compute != nullptr && input_info.compute->float_mode == 0xc0;
	if (software_float64) {
		for (const auto* block: program.blocks) {
			for (const auto& inst: *block) {
				bool fp64 = inst.GetType() == IR::Type::F64;
				for (uint32_t i=0; i<inst.NumArgs(); ++i)
					fp64 |= inst.Arg(i).Resolve().GetType() == IR::Type::F64;
				if (!fp64) continue;
				switch (inst.GetOpcode()) {
					case IR::ValueOpcode::BitCastF64U64:
					case IR::ValueOpcode::BitCastU64F64:
					case IR::ValueOpcode::ConvertF32F64:
					case IR::ValueOpcode::ConvertF64F32:
					case IR::ValueOpcode::ConvertF64S32:
					case IR::ValueOpcode::ConvertF64U32:
					case IR::ValueOpcode::FPAdd64:
					case IR::ValueOpcode::FPMul64:
					case IR::ValueOpcode::FPFma64:
					case IR::ValueOpcode::FPMin64:
					case IR::ValueOpcode::FPMax64:
					case IR::ValueOpcode::FPRecip64:
					case IR::ValueOpcode::Phi:
					case IR::ValueOpcode::Identity:
					case IR::ValueOpcode::FPIsNan64:
					case IR::ValueOpcode::FPFloor64:
					case IR::ValueOpcode::FPCeil64:
					case IR::ValueOpcode::FPFract64:
					case IR::ValueOpcode::FPOrdEqual64:
					case IR::ValueOpcode::FPOrdLessThanEqual64:
					case IR::ValueOpcode::FPOrdGreaterThanEqual64:
					case IR::ValueOpcode::FPOrdNotEqual64:
					case IR::ValueOpcode::FPOrdLessThan64:
					case IR::ValueOpcode::FPOrdGreaterThan64:
					case IR::ValueOpcode::FPUnordEqual64:
					case IR::ValueOpcode::FPUnordNotEqual64:
					case IR::ValueOpcode::FPUnordLessThan64:
					case IR::ValueOpcode::FPUnordGreaterThan64:
					case IR::ValueOpcode::FPUnordLessThanEqual64:
					case IR::ValueOpcode::FPUnordGreaterThanEqual64:
					case IR::ValueOpcode::FPTrunc64: break;
					default: RejectUnsupportedShader(program, "unhandled software FP64 operation");
				}
			}
		}
		if (yotei_fp64) Log::WriteToConsoleAndLog(fmt::format(
		    "[YOTEI_SOFT_FP64] hash=0x{:016x} binary64 integer lowering, fused FMA\n",
		    program.shader_hash));
		else LOGF("Software FP64 enabled for Gran Turismo compute shader 0x%016" PRIx64 "\n",program.shader_hash);
	}
	if (program.info.float64 && !device_features.shader_float64 && !software_float64) {
		// The failed PPSA24156 compute shader is a real device-capability mismatch.
		// Report the *surviving* native FP64 operations before rejecting it, without
		// inventing an imprecise substitute or advertising unsupported Vulkan features.
		// This is bounded to 32 instruction samples so default Silent logging still
		// captures the evidence in a diagnostic ZIP.
		std::map<std::string_view, uint32_t> op_counts;
		std::string detail;
		uint32_t f64_results = 0, f64_inputs = 0, fp64_instructions = 0;
		uint32_t block_index = 0;
		for (const auto* block: program.blocks) {
			uint32_t instruction_index = 0;
			for (const auto& inst: *block) {
				const bool result_f64 = inst.GetType() == IR::Type::F64;
				bool input_f64 = false;
				for (uint32_t arg = 0; arg < inst.NumArgs(); ++arg) {
					input_f64 |= inst.Arg(arg).Resolve().GetType() == IR::Type::F64;
				}
				if (result_f64 || input_f64) {
					++fp64_instructions;
					f64_results += result_f64;
					f64_inputs += input_f64;
					const auto opcode = IR::ValueOpcodeName(inst.GetOpcode());
					++op_counts[opcode];
					if (fp64_instructions <= 32) {
						detail += fmt::format("  block={} inst={} opcode={} result_f64={} input_f64={}\n",
						                      block_index, instruction_index, opcode, result_f64, input_f64);
					}
				}
				++instruction_index;
			}
			++block_index;
		}
		const uint32_t mode = input_info.compute != nullptr ? input_info.compute->float_mode : 0;
		std::string histogram;
		for (const auto& [opcode, count]: op_counts) {
			histogram += fmt::format(" {}={}", opcode, count);
		}
		Log::WriteToConsoleAndLog(fmt::format(
		    "FP64 required: hash=0x{:016x} stage={} float_mode=0x{:x} instructions={} "
		    "results={} inputs={} histogram:{}\n{}",
		    program.shader_hash, static_cast<unsigned>(program.stage), mode, fp64_instructions,
		    f64_results, f64_inputs, histogram, detail));
		RejectUnsupportedShader(program, "Float64 arithmetic (shaderFloat64)");
	}
	EmitterState state(program, input_info, maintenance8_enabled, device_features);
	state.device_quirks = device_quirks;
	state.soft_float64 = software_float64;
	state.soft_float64_precise = software_float64 && yotei_fp64;
	// The Android Turnip path provides Vulkan buffer int64 atomics, but not
	// shaderSharedInt64Atomics. Compute shaders needing DS 64-bit LDS atomics can
	// use the already implemented per-workgroup StorageBuffer LDS instead.
	// This changes the actual compiled descriptor layout, so ValidateNativeProgram
	// must inspect state.lds_storage_class rather than the input's size-only hint.
	static const bool ds_lds64_storage = [] {
		const char* value = std::getenv("KYTY_DS_LDS64_STORAGE");
		return value != nullptr && value[0] == '1' && value[1] == '\0';
	}();
	if (ShouldUseStorageLdsForInt64(ds_lds64_storage, program.stage == ShaderType::Compute,
	                               program.info.uses_lds, program.info.shared_int64_atomics,
	                               device_features.shader_shared_int64_atomics,
	                               state.lds_storage_class == spv::StorageClassWorkgroup)) {
		state.lds_storage_class = spv::StorageClassStorageBuffer;
	}
	// 64-bit atomics on StorageBuffer-backed LDS only need shaderBufferInt64Atomics, which is
	// required by the renderer. Workgroup-class LDS additionally needs shaderSharedInt64Atomics.
	if (program.info.shared_int64_atomics && state.lds_storage_class == spv::StorageClassWorkgroup &&
	    !device_features.shader_shared_int64_atomics) {
		RejectUnsupportedShader(program, "64-bit LDS atomics (shaderSharedInt64Atomics)");
	}
	if (emit_debug_info) {
		char name[64];
		std::snprintf(name, sizeof(name), "rdna2-%016" PRIx64 "-block-byte-pc-plus-one",
		              program.shader_hash);
		state.debug_source = state.builder.AddString(name);
	}
	const auto* workgroup = ShaderWorkgroupInput(program.stage, input_info);
	state.lane_count =
	    workgroup != nullptr && program.wave_size == 64u && workgroup->host_subgroup_size == 32u
	        ? 2u
	        : 1u;
	if (device_features.lane_exec_branches && state.lane_count == 1u && !state.subgroup_isolated) {
		const auto stats = ConvertExecVoteBranches(program, LaneBranchAllowedHazards());
		const auto& hazard = stats.hazard_regions;
		if (stats.converted != 0u || hazard[0] + hazard[1] + hazard[2] + hazard[3] != 0u) {
			LOGF("SPIR-V hash=0x%016" PRIx64
			     " lane branches: %u (hazard regions: vm=%u ret=%u mask=%u lod=%u)\n",
			     program.shader_hash, stats.converted, hazard[0], hazard[1], hazard[2], hazard[3]);
		}
	}
	DefineModule(state);
	ValidateNativeProgram(program, state.lds_storage_class == spv::StorageClassStorageBuffer);
	EmitProgram(state);
	state.builder.AddEntryPoint(MeshEmulated(state) ? spv::ExecutionModelGLCompute
	                                                : ExecutionModelForStage(state.program.stage),
	                            state.main_func,
	                            "main", state.interface_variables);

	return state.builder.Build();
}

} // namespace Libs::Graphics::ShaderRecompiler::Spirv
