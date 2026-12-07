#include "common/PerformanceAdmission.h"
#include "graphics/shader/meshBoundsCheck.h"
#include "graphics/host_gpu/renderer/gpuPipeline.h"
#include "graphics/host_gpu/renderer/demonsMixedPixelPolicy.h"
#include "graphics/host_gpu/renderer/ExactSmallProducerRead.h"
#include "graphics/host_gpu/renderer/ufcPerf.h"
#include "common/srtArithmeticPolicy.h"
#include "graphics/host_gpu/renderer/astroIndirectFallback.h"
#include "graphics/host_gpu/renderer/astroMeshOutputPolicy.h"
#include "graphics/host_gpu/renderer/MeasuredIndirectRead.h"
#include "graphics/host_gpu/renderer/demonsSrtHotPolicy.h"
#include "graphics/host_gpu/renderer/demonsCounterGate.h"
#include "graphics/host_gpu/renderer/demonsSrtRetry.h"
#include "graphics/host_gpu/renderer/demonsCausalMatrix.h"
#include "graphics/host_gpu/renderer/pipeline/demonsMaterialScalarPolicy.h"
#include "graphics/shader/recompiler/ir/passes/SrtWalker.h"
#include "graphics/host_gpu/renderer/demonsDominantGeometry.h"
#include "graphics/shader/demonsPcDppPolicy.h"
#include "graphics/host_gpu/renderer/pipeline/demonsLightMathProbe.h"
#include "graphics/host_gpu/renderer/pipeline/demonsCountExecProbe.h"
#include "graphics/host_gpu/renderer/pipeline/demonsCountArithmeticProbe.h"
#include "graphics/host_gpu/renderer/pipeline/demonsRelightProbe.h"
#include "graphics/host_gpu/renderer/pipeline/demonsVertexPositionProbe.h"
#include "graphics/host_gpu/renderer/pipeline/demonsMaterialCoverage.h"
#include "graphics/host_gpu/renderer/demonsQueueProbe.h"
#include "graphics/host_gpu/renderer/pipeline/pipelineCache.h"
#include "graphics/host_gpu/renderer/meshNativeWorkgroup.h"
#include "graphics/host_gpu/renderer/meshMerge.h"
#include "graphics/shader/recompiler/ir/MeshEmulationLayout.h"
#include "graphics/host_gpu/renderer/pipeline/shaderDiskCache.h"

#include "graphics/host_gpu/renderer/image/renderScale.h"

#include "common/assert.h"
#include "graphics/host_gpu/pipelineAllocationRecovery.h"
#include "common/emulatorConfig.h"
#include "common/perfStats.h"
#include "common/perfWaits.h"
#include "common/file.h"
#include "common/logging/log.h"
#include "common/profiler.h"
#include "common/threads.h"
#include "graphics/guest_gpu/gpu_format.h"
#include "graphics/guest_gpu/hardwareContext.h"
#include "graphics/host_gpu/renderer/colorRenderTarget.h"
#include "graphics/host_gpu/renderer/demonsRadianceTrace.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/depthRenderTarget.h"
#include "graphics/host_gpu/renderer/image/imageView.h"
#include "graphics/host_gpu/renderer/pipeline/blendMapping.h"
#include "graphics/host_gpu/renderer/pipeline/hostShaderQuirks.h"
#include "graphics/host_gpu/renderer/pipeline/deadLaneDefaults.h"
#include "graphics/host_gpu/renderer/pipeline/descriptors.h"
#include "graphics/host_gpu/renderer/colorWritePolicy.h"
#include "graphics/host_gpu/renderer/pipeline/demonsLightingMemoryPolicy.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/host_gpu/renderer/pipeline/laneBranchDefaults.h"
#include "graphics/host_gpu/renderer/pipeline/pipelineStats.h"
#include "graphics/host_gpu/renderer/pipeline/shaderDump.h"
#include "graphics/host_gpu/renderer/demonsPrelightTrace.h"
#include "graphics/host_gpu/renderer/pipeline/walkFan.h"
#include "graphics/host_gpu/renderer/pipeline/astroFanValidation.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/presentation/window/vulkanDriver.h"
#include "graphics/shader/recompiler/ShaderRecompiler.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMemo.h"
#include "graphics/shader/shaderCompiler.h"
#include "graphics/shader/loopGuard.h"
#include "kernel/memory.h"
#include "loader/systemContent.h"

#include <algorithm>
#include <bit>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <fmt/format.h>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <optional>
#include <span>
#include <spirv-tools/libspirv.hpp>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#include <unordered_set>
#include <variant>
#include <xxhash.h>

namespace Libs::Graphics {

namespace {

// KYTY_SHADER_IR_DUMP=<hex prefixes> (KYTY_PIPELINE_STATS syntax): the guest disassembly and IR of
// the matching shaders go to the log without enabling it for every shader.
bool IrDumpRequested(uint64_t hash) {
	static const std::vector<std::string> prefixes = [] {
		const char* spec = std::getenv("KYTY_SHADER_IR_DUMP");
		return spec != nullptr ? PipelineStats::ParseSpec(spec) : std::vector<std::string> {};
	}();
	return !prefixes.empty() && PipelineStats::Matches(prefixes, hash);
}

// Android ends apps without running destructors, so it checkpoints the driver cache much more
// often (on a worker thread, see CheckpointDriverCache).
#if defined(__ANDROID__)
constexpr auto DriverCacheSaveInterval = std::chrono::seconds {10};
#else
constexpr auto DriverCacheSaveInterval = std::chrono::minutes {5};
#endif

uint8_t RemapSourceAlphaFactor(uint8_t factor) {
	switch (static_cast<Prospero::BlendFactor>(factor)) {
		case Prospero::BlendFactor::kSrcAlpha:
			return static_cast<uint8_t>(Prospero::BlendFactor::kSrc1Alpha);
		case Prospero::BlendFactor::kOneMinusSrcAlpha:
			return static_cast<uint8_t>(Prospero::BlendFactor::kOneMinusSrc1Alpha);
		default: return factor;
	}
}

vk::PolygonMode ResolvePolygonMode(const HW::ModeControl& mode, bool cull_front, bool cull_back) {
	// CxPrimitiveSetup::PolygonMode disables both per-face modes when it is zero.
	if (mode.poly_mode == 0) {
		return vk::PolygonMode::eFill;
	}
	EXIT_NOT_IMPLEMENTED(mode.poly_mode != 1);
	if (cull_front && cull_back) {
		return vk::PolygonMode::eFill;
	}
	if (!cull_front && !cull_back && mode.polymode_front_ptype != mode.polymode_back_ptype) {
		EXIT("Pipeline: different polygon modes for two visible faces are unsupported\n");
	}
	// Vulkan has one polygon mode. A culled face does not constrain that mode.
	const auto polygon_mode = cull_front ? mode.polymode_back_ptype : mode.polymode_front_ptype;
	switch (polygon_mode) {
		case 0: return vk::PolygonMode::ePoint;
		case 1: return vk::PolygonMode::eLine;
		case 2: return vk::PolygonMode::eFill;
		default: EXIT("Pipeline: invalid polygon mode %u\n", polygon_mode);
	}
}

std::string DriverCacheSignature(const vk::PhysicalDeviceProperties& properties) {
	constexpr char hex[] = "0123456789abcdef";
	std::string    uuid(VK_UUID_SIZE * 2, '0');
	for (size_t i = 0; i < VK_UUID_SIZE; i++) {
		uuid[i * 2]     = hex[properties.pipelineCacheUUID[i] >> 4u];
		uuid[i * 2 + 1] = hex[properties.pipelineCacheUUID[i] & 0xfu];
	}
	// Driver cache entries already distinguish shader code and pipeline state across builds.
	return fmt::format("KytyPC3:{:08x}:{:08x}:{:08x}:{}:{}\n",
	                   properties.vendorID, properties.deviceID, properties.driverVersion, uuid,
	                   VulkanDriver::DriverCacheIdentity());
}

std::string PipelineCacheTitleId() {
	std::string title_id;
	if ((!Loader::SystemContentParamSfoGetString("TITLE_ID", &title_id) || title_id.empty()) &&
	    (!Loader::SystemContentParamSfoGetString("CONTENT_ID", &title_id) || title_id.empty())) {
		return {};
	}
	if (!std::ranges::all_of(title_id, [](unsigned char c) {
		    return std::isalnum(c) != 0 || c == '-' || c == '_';
	    })) {
		return {};
	}
	return title_id;
}

template <typename... Args>
void PipelineCacheLog(fmt::format_string<Args...> format, Args&&... args) {
	auto message = fmt::format(format, std::forward<Args>(args)...);
	message += '\n';
	Log::WriteToConsoleAndLog(message);
}

// Called on the recorder-side resource walk, after title loading.
bool AstroFanValidationEnabled() {
#if defined(__ANDROID__)
    static const bool enabled = PipelineCacheTitleId() == "PPSA21564";
    return enabled;
#else
    return false;
#endif
}

// The SRT materializer may be used before the SFO is ready. Do not cache a
// failed TITLE_ID lookup forever (the previous function-local static did).
// The Android launcher supplies an explicit, title-scoped switch so all
// material / BVH / lighting producer and consumer programs use the same path.
bool DsCoherentSrtEnabled() {
	// A normal UFC launch explicitly selects ordinary reads. Avoid locking
	// the SFO registry for every shader scalar on this hot path.
	static const auto policy = []() -> std::optional<bool> {
		const char* value = std::getenv("KYTY_DS_SRT_COHERENT");
		if (value && std::strcmp(value, "0") == 0) return false;
		if (value && std::strcmp(value, "1") == 0) return true;
		return std::nullopt;
	}();
	if (policy == false) return false;
	if (policy == true) {
		static const bool reported = [] {
			PipelineCacheLog("[DS_SRT_COHERENCE] enabled=1 source=launch early_title_safe=1");
			return true;
		}();
		(void)reported;
		return true;
	}
	std::string title;
	return Loader::SystemContentParamSfoGetString("TITLE_ID", &title) &&
	       title == "PPSA01341";
}

bool DsOptionEnabled(const char* name) {
    const auto* v = std::getenv(name);
    return v && std::strcmp(v, "1") == 0;
}

void ReportShaderTrial(const char* stage, bool omitted, uint64_t& count) {
    const auto n = ++count;
    if (n <= 4 || (n & (n-1)) == 0)
        PipelineCacheLog("[DS_SHADER_TRIAL] stage={} skipped={} count={}", stage, omitted, n);
}

bool ReadShaderGuestMemory(void*, uint64_t address, std::span<uint32_t> values) {
	if (values.empty()) return false;
	const bool coherent = DsCoherentSrtEnabled() && GuestGpu::IsGpuThread();
	const char* site = ShaderRecompiler::IR::SpecializationTraceSite();
	const bool collect = address == DemonsSrtHot::DispatchReadAddress && coherent && site &&
	    std::strcmp(site, "srt-clean") == 0 && DemonsSrtHot::Enabled() &&
	    DemonsSrtHot::BeginDispatchRead(Common::PerfStats::CurrentTraceShader(),
	        Common::PerfStats::CurrentPm4Opcode(), address, values.size_bytes());
	const bool ok = coherent
	    ? Libs::LibKernel::Memory::TryReadShaderResourceBacking(
	          address, values.data(), values.size_bytes(), true)
	    : Libs::LibKernel::Memory::TryReadBufferBacking(
	          address, values.data(), values.size_bytes());
	DemonsSrtHot::NoteDispatchOperand(address, values, ok);
	if (collect && DemonsSrtHot::FinishDispatchRead(ok, ok ? values.front() : 0u)) {
		const auto& read = DemonsSrtHot::dispatch_read;
		const auto& candidate = read.candidate;
		std::string sgprs;
		for (const auto word: DemonsSrtHot::dispatch_user_data) sgprs += fmt::format("{:08x},", word);
		Log::WriteToConsoleAndLog(fmt::format(
		    "[DS_SRT_DISPATCH_READ] shader={:016x} opcode=0x15 address=0x{:x} bytes=4 site=srt_clean "
		    "read_ok={} word={:08x} writer_tick={} reader_tick={} covered={} ns={} "
		    "candidate={:016x} candidate_tick={} begin=0x{:x} size={} ambiguous={} "
		    "reference_available={} reference={:08x} sgprs={}\n",
		    DemonsSrtHot::DispatchReadShader, address, ok, read.observed_word,
		    read.writer_tick, read.reader_tick, read.covered, read.elapsed_ns,
		    candidate.writer, candidate.tick, candidate.begin, candidate.size, candidate.ambiguous,
		    read.reference_available, read.reference, sgprs));
	}
	return ok;
}

// Do not substitute old CPU-backed descriptor contents for a GPU-produced
// resource table. The new resource readiness path handles native buffers and
// single-owner native images. Null/unmapped table addresses remain zero, as
// the PS5 scalar read returns zero on missing pages.
bool ReadShaderCleanReplay(void*, uint64_t address, std::span<uint32_t> values) {
    if (values.empty()) return false;
    const bool ok = Libs::LibKernel::Memory::TryReadCleanShaderResourceBacking(
        address, values.data(), values.size_bytes());
    if (ok) DemonsSrtHot::NoteDispatchOperand(address, values, true);
    return ok;
}

bool ReadShaderScalarMemory(void*, uint64_t address, std::span<uint32_t> values) {
	if (values.empty()) return true; // an empty scalar read is a successful no-op
	const bool coherent = DsCoherentSrtEnabled() && GuestGpu::IsGpuThread();
	const bool ok = coherent
	    ? Libs::LibKernel::Memory::TryReadShaderResourceBacking(
	          address, values.data(), values.size_bytes(), true,
		          Libs::LibKernel::Memory::ShaderResourceRead::OrdinaryScalar)
	    : GuestGpu::IsGpuThread() && AstroFanValidationEnabled()
	        ? Libs::LibKernel::Memory::TryReadAstroScalarBacking(
	              address, values.data(), values.size_bytes())
	        : Libs::LibKernel::Memory::TryReadBacking(
	              address, values.data(), values.size_bytes());
	DemonsSrtHot::NoteDispatchOperand(address, values, ok);
	if (!ok) {
		std::ranges::fill(values, 0u);
		if (coherent) {
			static std::atomic_uint32_t refused {0};
			const auto n = refused.fetch_add(1u, std::memory_order_relaxed) + 1u;
			if (n <= 12u || (n & (n - 1u)) == 0u) {
				PipelineCacheLog("[DS_SRT_ZERO_FALLBACK] count={} addr=0x{:x} bytes={}",
				                 n, address, values.size_bytes());
			}
		}
	}
	return true;
}

// A clean VkBuffer does not exclude a newer overlapping image. On the title's
// coherent path, resolve ownership before accepting a CPU branch predicate.
bool ReadShaderGuestMemoryNoSync(void*, uint64_t address, std::span<uint32_t> values) {
	if (values.empty()) return false;
	if (DsCoherentSrtEnabled() && GuestGpu::IsGpuThread()) {
		return Libs::LibKernel::Memory::TryReadShaderResourceBacking(
		    address, values.data(), values.size_bytes(), true);
	}
	return Libs::LibKernel::Memory::TryReadCleanBufferBacking(
	    address, values.data(), values.size_bytes());
}

// Verify the actual uniform material input, not the color resulting from
// its gamma encoding. The GFX10 program uses three raw RGB scalars and a
// fourth flag, not texture samples. Do not replace intentional guest zeros.
// Only the exact captured layout, descriptor-free shader and coherent live
// pointer chain authorize changing a flat word.
void ReconcileDsMaterialScalars(const ShaderRecompiler::IR::ResourcePlan& plan,
                                 ShaderRecompiler::IR::ResourceSnapshot& snapshot) {
    namespace P = DemonsMaterialScalarPolicy;
    namespace IR = ShaderRecompiler::IR;
    if (plan.shader_hash != P::Shader || !GuestGpu::IsGpuThread() ||
        !DsCoherentSrtEnabled() || snapshot.user_data.size() != 2 ||
        snapshot.flattened_srt.size() != 10 || !snapshot.buffers.empty() ||
        !snapshot.images.empty() || !snapshot.samplers.empty()) return;
    auto& flat = snapshot.flattened_srt;
    std::array<uint32_t,4> fields {P::NoSlot,P::NoSlot,P::NoSlot,P::NoSlot};
    for (const auto& read: plan.srt_reads) {
        if (read.flat_offset < 6 || read.flat_offset >= 10) continue;
        const auto* inst = read.value.ResolveInstruction();
        if (!inst || inst->GetOpcode() != IR::ValueOpcode::LoadAddressU32) continue;
        const auto index = inst->Flags<IR::SrtReadFlags>().index;
        if (index >= plan.memory_info.size()) continue;
        const auto offset = inst->Arg(1).Resolve();
        if (!offset.IsImmediate()) continue;
        const auto& mem = plan.memory_info[index];
        const uint32_t effective = (mem.offset & ~3u) + (offset.U32() & ~3u);
        fields[read.flat_offset-6] = P::Field(effective);
    }
    static std::atomic_uint32_t checks {0};
    const auto n = checks.fetch_add(1, std::memory_order_relaxed) + 1u;
    const bool report = n <= 8 || n % 128 == 0;
    const auto root = P::Pointer(snapshot.user_data[0], snapshot.user_data[1]);
    std::array<uint32_t,2> first {}, second {}, screen {};
    const auto coherent = [](uint64_t address, auto& words) {
        return Libs::LibKernel::Memory::IsMappedRange(address, sizeof(words)) &&
            Libs::LibKernel::Memory::TryReadShaderResourceBacking(address, words.data(), sizeof(words), true);
    };
    const bool roots = root && coherent(root+8, first) && coherent(root+0x18, second);
    const auto first_ptr = P::Pointer(first[0], first[1]);
    const auto second_ptr = P::Pointer(second[0], second[1]);
    const bool screen_ok = roots && first_ptr && coherent(first_ptr+0x2a8, screen);
    const bool layout = screen_ok && P::Layout(flat,first,second,screen) && P::Fields(fields);
    std::array<uint32_t,5> raw {}, backing {};
    const bool backing_ok = roots && second_ptr &&
        Libs::LibKernel::Memory::TryReadBacking(second_ptr+0x10, backing.data(), sizeof(backing));
    const bool source_ok = roots && second_ptr && coherent(second_ptr+0x10,raw);
    std::array<uint32_t,4> previous {flat[6],flat[7],flat[8],flat[9]};
    uint32_t changed = 0;
    if (layout && source_ok) {
        for (size_t i=0; i<fields.size(); ++i) {
            const auto word = raw[fields[i]];
            changed += flat[i+6] != word;
            flat[i+6] = word;
        }
    }
    if(DemonsPrelightTrace::Enabled()){
        // Existing reconciliation already reads the real coherent scalar
        // chain. Log that result without another read or change to it.
        DemonsPrelightTrace::Record({{"kind","witness_material_scalar"},{"root",root},
            {"source",second_ptr+0x10},{"roots",roots},{"screen_ok",screen_ok},{"layout",layout},
            {"source_ok",source_ok},{"backing_ok",backing_ok},{"fields",fields},
            {"old",previous},{"raw",raw},{"backing",backing},{"flat",flat},{"changed",changed}});
    }
    if (report || changed) PipelineCacheLog(
        "[DS_MATERIAL_SCALAR] n={} root=0x{:x} source=0x{:x} roots={} screen={} layout={} "
        "source_ok={} backing_ok={} fields={},{},{},{} old={:08x},{:08x},{:08x},{:08x} "
        "raw={:08x},{:08x},{:08x},{:08x},{:08x} backing={:08x},{:08x},{:08x},{:08x},{:08x} changed={}",
        n,root,second_ptr+0x10,roots,screen_ok,layout,source_ok,backing_ok,
        fields[0],fields[1],fields[2],fields[3],previous[0],previous[1],previous[2],previous[3],
        raw[0],raw[1],raw[2],raw[3],raw[4],backing[0],backing[1],backing[2],backing[3],backing[4],changed);
}

void DumpShaderSpirv(const char* stage_name, uint64_t shader_hash,
                     const std::vector<uint32_t>& spirv) {
	if (!Config::GraphicsDebugDumpEnabled()) {
		return;
	}
	static std::atomic_int id = 0;
	const auto path = Config::GetShaderLogFolder() / fmt::format("{:04d}_new_shader_{}_{:016x}.spv",
	                                                             id++, stage_name, shader_hash);
	Common::File::CreateDirectories(path.parent_path());
	Common::File file(path);
	if (file.IsInvalid()) {
		const auto path_text = Common::PathToString(path);
		LOGF_COLOR(Log::Color::BrightRed, "Can't create file: %s\n", path_text.c_str());
		return;
	}
	file.Write(spirv.data(), spirv.size() * sizeof(uint32_t));
}

void DumpShaderOriginal(const char* stage_name, uint64_t shader_hash,
                        std::span<const uint32_t> code) {
	if (!Config::GraphicsDebugDumpEnabled()) {
		return;
	}
	EXIT_IF(code.empty());
	static std::atomic_int id = 0;
	const auto path = Config::GetShaderLogFolder() / "original" /
	                  fmt::format("{:04d}_new_shader_{}_{:016x}.bin", id++, stage_name, shader_hash);
	Common::File::CreateDirectories(path.parent_path());
	Common::File file(path);
	if (file.IsInvalid()) {
		const auto path_text = Common::PathToString(path);
		LOGF_COLOR(Log::Color::BrightRed, "Can't create file: %s\n", path_text.c_str());
		return;
	}
	file.Write(code.data(), code.size_bytes());
}

// Preserve the unmodified target module even when normal shader dumps are off.
// Fixed slots bound disk usage; an incomplete write is never published as SPIR-V.
void CaptureAstroNativeWitness(const ShaderRecompiler::CompileOptions& options,
                               const std::vector<uint32_t>& spirv, uint32_t push_start) {
    if (options.stage != ShaderType::Mesh) return;
    const auto* vertex = options.input_info.vertex;
    if (!vertex || vertex->mesh.emulated ||
        !AstroIndirect::CaptureAllowed(UfcPerf::AstroEnabled(), true, options.shader_hash,
                                      spirv.size() * sizeof(uint32_t), 0)) return;
    const bool indirect = vertex->indirect.enabled;
    if (indirect && !vertex->indirect.native_mesh) return;
    static std::array<std::atomic_uint32_t, 2> slots{};
    const auto slot = slots[indirect ? 1u : 0u].fetch_add(1, std::memory_order_relaxed);
    const auto bytes = spirv.size() * sizeof(uint32_t);
    if (!AstroIndirect::CaptureAllowed(true, true, options.shader_hash, bytes, slot)) return;
    const auto path = std::filesystem::path("logs") / "astro-native-indirect" /
        fmt::format("{}_{}.spv", indirect ? "indirect" : "direct", slot);
    auto temp = path;
    temp += ".tmp";
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) return;
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(spirv.data()), static_cast<std::streamsize>(bytes));
    out.close();
    if (out) {
        std::filesystem::rename(temp, path, ec);
        if (!ec) {
            Log::WriteToConsoleAndLog(fmt::format(
                "[ASTRO_NATIVE_WITNESS] shader={:016x} binary={:016x} file={} bytes={} indirect={} passes={} push_start={} maintenance8={}\n",
                options.shader_hash, XXH3_64bits(spirv.data(), bytes), path.filename().string(),
                bytes, indirect, vertex->mesh.passes, push_start, options.maintenance8_enabled));
            return;
        }
    }
    std::filesystem::remove(temp, ec);
    Log::WriteToConsoleAndLog("[ASTRO_NATIVE_WITNESS] failed to publish module\n");
}

bool ValidateShaderSpirv(const char* label, uint64_t shader_hash,
                         const std::vector<uint32_t>& spirv, bool maintenance8_enabled, bool force = false,
                         bool persist_native_indirect_failure = false) {
	if (!force && !Config::ShaderValidationEnabled()) {
		return true;
	}
	spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_3);
	std::string          messages;
	tools.SetMessageConsumer([&messages](spv_message_level_t, const char*,
	                                     const spv_position_t& position, const char* message) {
		messages += fmt::format("{}: {} ({}) {}\n", static_cast<int>(position.line),
		                        static_cast<int>(position.column), static_cast<int>(position.index),
		                        message);
	});
	spvtools::ValidatorOptions validator_options;
	validator_options.SetAllowOffsetTextureOperand(maintenance8_enabled);
	if (tools.Validate(spirv.data(), spirv.size(), validator_options)) {
		return true;
	}
	if (persist_native_indirect_failure) {
		Log::WriteToConsoleAndLog(fmt::format(
		    "[NATIVE_INDIRECT_VALIDATION_FAILED] shader={:016x} binary={:016x} {}\n",
		    shader_hash, XXH3_64bits(spirv.data(), spirv.size()*sizeof(uint32_t)), messages.substr(0, 4096)));
	}
	spvtools::SpirvTools disassembler(SPV_ENV_VULKAN_1_2);
	std::string          text;
	disassembler.Disassemble(spirv, &text,
	                         static_cast<uint32_t>(SPV_BINARY_TO_TEXT_OPTION_NO_HEADER) |
	                             static_cast<uint32_t>(SPV_BINARY_TO_TEXT_OPTION_FRIENDLY_NAMES) |
	                             static_cast<uint32_t>(SPV_BINARY_TO_TEXT_OPTION_COMMENT) |
	                             static_cast<uint32_t>(SPV_BINARY_TO_TEXT_OPTION_INDENT) |
	                             static_cast<uint32_t>(SPV_BINARY_TO_TEXT_OPTION_COLOR));
	if (force && shader_hash == DemonsCountExecProbe::Shader) {
		Log::WriteToConsoleAndLog(fmt::format("[DS_COUNT_EXEC_VALIDATION_FAILED] shader=0x{:016x} {}\n",
		    shader_hash, messages.substr(0, 4096)));
	}
	LOGF_COLOR(Log::Color::BrightRed, "%s SPIR-V validation failed hash=0x%016" PRIx64 ":\n%s",
	           label, shader_hash, messages.c_str());
	LOGF("%s\n", text.c_str());
	return false;
}

} // namespace

std::size_t PipelineCache::GraphicsPipelineKeyHash::operator()(const GraphicsPipelineKey& key) const {
	std::size_t hash = 0;
	PipelineKeyHash::Mix(hash, key.rendering.color_count);
	for (uint32_t i = 0; i < key.rendering.color_count; i++) {
		PipelineKeyHash::Mix(hash, static_cast<uint32_t>(key.rendering.color_formats[i]));
	}
	PipelineKeyHash::Mix(hash, static_cast<uint32_t>(key.rendering.depth_format));
	PipelineKeyHash::Mix(hash, static_cast<uint32_t>(key.rendering.stencil_format));
	for (const auto id: key.vertex_shader_ids) {
		PipelineKeyHash::Mix(hash, id);
	}
	PipelineKeyHash::Mix(hash, key.ps_shader_id);
	PipelineKeyHash::Mix(hash, key.vertex_input.binding_count);
	for (uint32_t i = 0; i < key.vertex_input.binding_count; i++) {
		PipelineKeyHash::Mix(hash, key.vertex_input.bindings[i].stride);
		PipelineKeyHash::Mix(hash, key.vertex_input.bindings[i].instance);
	}
	PipelineKeyHash::Mix(hash, key.vertex_input.attribute_count);
	for (uint32_t i = 0; i < key.vertex_input.attribute_count; i++) {
		PipelineKeyHash::Mix(hash, key.vertex_input.attributes[i].offset);
		PipelineKeyHash::Mix(hash, key.vertex_input.attributes[i].binding);
	}
	PipelineKeyHash::Mix(hash, XXH3_64bits(&key.static_params, sizeof(key.static_params)));
	return hash;
}

struct PipelineCache::ProgramCache {
	struct ProgramKey {
		ShaderType            stage           = ShaderType::Unknown;
		uint64_t              hash            = 0;
		uint32_t              user_data_count = 0;
		uint32_t              code_size       = 0;
		std::vector<uint32_t> static_state;

		bool operator==(const ProgramKey&) const = default;
	};

	struct Permutation {
		std::vector<uint32_t>                       function_code;
		ShaderRecompiler::IR::ResourceSpecialization specialization;
		ShaderRecompiler::IR::CompiledShaderInfo     program;
		ShaderProgram                                handle;
	};

	// Translates one guest program from copies of everything the recompiler reads, so it can run
	// on a worker while the guest moves on. A job for a new source stops at the resource plan: its
	// specialization needs guest descriptor memory, which only the GPU thread may read (and only
	// at a draw that uses the shader), so the GPU thread materializes and emits at pickup (~10 ms
	// measured, against 0.3-4.6 s for the translation itself). A job for a known source carries
	// the specialization and also emits SPIR-V and the module.
	struct TranslateJob: ShaderWorkerPool::Job {
		// Inputs, owned.
		std::vector<uint32_t>            code;
		std::vector<uint32_t>            back_code;
		std::array<uint32_t, 40>         user_data {};
		ShaderVertexInputInfo            vertex_input {};
		ShaderPixelInputInfo             pixel_input {};
		ShaderComputeInputInfo           compute_input {};
		ShaderRecompiler::CompileOptions options; // spans and pointers refer to the members above
		const char*                      stage_name = nullptr;
		GraphicContext*                  graphics   = nullptr;
		// A compile request: the entry exists and this specialization is wanted.
		bool                                         compile = false;
		ShaderRecompiler::IR::ResourceSpecialization specialization;
		uint32_t                                     push_data_cursor = 0;
		// Results, valid once Done().
		bool                               needs_sync = false; // calls other code: link on the GPU thread
		ShaderRecompiler::TranslateResult  translated;
		ShaderRecompiler::IR::ResourcePlan plan;
		std::optional<Permutation>         permutation; // compile == true

		~TranslateJob() override {
			if (permutation && permutation->handle.module != nullptr) {
				ShaderDump::ForgetModule(permutation->handle.module);
				graphics->device.destroyShaderModule(permutation->handle.module, nullptr);
				for (const auto& replay: permutation->handle.material_coverage) {
					if (replay.module) graphics->device.destroyShaderModule(replay.module, nullptr);
				}
			}
		}

		void Run() override {
			std::optional<Common::PerfStats::ScopedStall> worker_time;
			if (ShaderWorkerPool::OnWorkerThread()) {
				worker_time.emplace(Common::PerfStats::StallKind::ShaderWorker, stage_name);
			}
			{
				const Common::PerfStats::ScopedTranslatePhase phase(Common::PerfStats::TranslatePhase::Translate);
				auto source = ShaderRecompiler::PrepareShaderSource(code, options);
				if (source.call) {
					needs_sync = true;
					return;
				}
				translated = ShaderRecompiler::TranslateProgram(source.decoded, options);
			}
			if (compile) {
				permutation = CompilePermutation(*graphics, stage_name, options, std::move(translated),
				                                 specialization, push_data_cursor, {});
			} else {
				const Common::PerfStats::ScopedTranslatePhase phase(Common::PerfStats::TranslatePhase::Plan);
				plan = ShaderRecompiler::IR::ExtractResourcePlan(translated.program);
			}
		}
	};

	struct SourceEntry {
		SourceEntry(ShaderRecompiler::IR::ResourcePlan plan,
		            std::unique_ptr<ShaderRecompiler::ShaderSource> call_source)
		    : call_source(std::move(call_source)), resource_plan(std::move(plan)) {
			if(DemonsSrtHot::Enabled()&&(DemonsSrtHot::Consumer(resource_plan.shader_hash) ||
                DemonsSrtHot::HotMatrixSnapshotConsumer(resource_plan.shader_hash,0x15u) ||
                MeasuredIndirectRead::MeasuredShader(resource_plan.shader_hash))){
				static thread_local std::array<uint64_t,25> dumped{};
				if(std::ranges::find(dumped,resource_plan.shader_hash)==dumped.end())
				if(auto it=std::ranges::find(dumped,uint64_t{0});it!=dumped.end()){
					*it=resource_plan.shader_hash;
					Log::WriteToConsoleAndLog(fmt::format("[DS_SRT_PLAN] shader={:016x} blocks={} phi={} sources={} slots={} contiguous_native={} mixed_leaves={} counter_gate={}\n",
					    resource_plan.shader_hash,resource_plan.control_flow.size(),resource_plan.control_phi_predecessors.size(),
					    resource_plan.descriptor_sources.size(),resource_plan.srt_reads.size(),resource_plan.srt_native_snapshot,
					    std::ranges::count(resource_plan.srt_native_leaf_slots,uint8_t{1}),resource_plan.ds_counter_gate));
					if(MeasuredIndirectRead::MeasuredShader(resource_plan.shader_hash)) {
						for(size_t i=0;i<resource_plan.srt_direct_reads.size()&&i<256;++i){
							const auto& direct=resource_plan.srt_direct_reads[i];
							const bool native=i<resource_plan.srt_native_leaf_slots.size() &&
							    resource_plan.srt_native_leaf_slots[i];
							Log::WriteToConsoleAndLog(fmt::format(
							    "[DS_16_PLAN_SLOT] shader={:016x} slot={} direct={} pair={} relative={} run={} native_leaf={}\n",
							    resource_plan.shader_hash,i,direct.inst!=nullptr,direct.user_pair,direct.relative,direct.run_length,native));
						}
					}
					for(size_t i=0;i<resource_plan.control_flow.size()&&i<256;++i){
						const auto& b=resource_plan.control_flow[i];std::string edges,sources,slots;
						for(auto x:b.successors)if(edges.size()<512)edges+=fmt::format("{},",x);
						for(auto x:b.sources)if(sources.size()<512)sources+=fmt::format("{},",x);
						for(auto x:b.srt_reads)if(slots.size()<512)slots+=fmt::format("{},",x);
						Log::WriteToConsoleAndLog(fmt::format("[DS_SRT_BLOCK] shader={:016x} block={} conditional={} next={} sources={} slots={}\n",
						    resource_plan.shader_hash,i,!b.condition.IsEmpty(),edges,sources,slots));
					}
				}
			}
		}

		std::span<const uint32_t> FunctionCode() const {
			return call_source
			    ? std::span<const uint32_t>(call_source->linked->code).subspan(call_source->code.size())
			    : std::span<const uint32_t>{};
		}

		bool RefreshCallSource(const ShaderRecompiler::IR::SrtRuntime& runtime) {
			const auto revision = call_source->revision;
			ShaderRecompiler::RefreshShaderSource(*call_source, runtime);
			resource_plan.source_reads = call_source->reads;
			return revision != call_source->revision;
		}

		template <bool HasCalls>
		Permutation* FindPermutation(const ShaderRecompiler::IR::SrtRuntime& runtime,
		                             uint32_t push_data_cursor) {
			if constexpr (HasCalls) {
				memo.InvalidateOutput();
				EXIT_IF(!ShaderRecompiler::IR::MaterializeResources(
				    resource_plan, runtime, resources, specialization));
			} else {
				if(auto* deferred=TryDeferredCounter(runtime,push_data_cursor))return deferred;
				if (runtime.allow_write_descriptor_gate && runtime.read_clean_memory &&
				    resource_plan.sole_write_buffer != UINT32_MAX &&
				    ShaderRecompiler::IR::MaterializeGatedWriteDescriptor(resource_plan, resource_plan.scratch, runtime,
				        Libs::LibKernel::Memory::GetProducerWritableCandidate, gated_resources, gated_specialization)) {
					memo.InvalidateOutput();
					std::swap(resources, gated_resources);
					std::swap(specialization, gated_specialization);
					return MatchPermutation<HasCalls>(push_data_cursor);
				}
				auto execution=runtime;
                // One authoritative walk for a GPU-owned S#. Preserve the proven
                // legacy mixed path for plans where no direct sampler is eligible.
                const bool producer_sampler_path=(DemonsMixedPixel::Consumer(resource_plan.shader_hash) || DemonsSrtHot::Enabled()) &&
                    !resource_plan.producer_sampler_slots.empty() && runtime.producer_sampler_limit &&
                    runtime.read_clean_memory && GuestGpu::IsGpuThread() &&
                    !ShaderDump::DsLightingCapture() && !DemonsPrelightTrace::Enabled();
                if(producer_sampler_path) {
                    execution.get_producer_sampler_mirror=Libs::LibKernel::Memory::GetProducerSamplerMirror;
                }
                if(DemonsMixedPixel::Consumer(resource_plan.shader_hash) && !producer_sampler_path) {
                    if(TryMixedNative(runtime))return MatchPermutation<HasCalls>(push_data_cursor);
                } else if(runtime.read_clean_memory && !runtime.local_exact_memo && !resource_plan.srt_native_leaf_slots.empty() &&
                    resource_plan.shader_hash!=DemonsMaterialScalarPolicy::Shader &&
                    !ShaderDump::DsLightingCapture() && !DemonsPrelightTrace::Enabled()) {
                    if (DemonsSrtHot::slow_srt_pages.size != 0 ||
                        DemonsSrtHot::ObservedSlowScalar(resource_plan.shader_hash) ||
                        MeasuredIndirectRead::NativeLeafConsumer(Common::PerfStats::CurrentPm4Opcode(),resource_plan.shader_hash)) {
                        execution.can_native_word=Libs::LibKernel::Memory::CanCaptureProfiledSrtLeaf;
                        execution.capture_mixed_srt=Libs::LibKernel::Memory::CaptureProfiledShaderWords;
                    }
                }
				using Output = ShaderRecompiler::IR::ResourceMemo::Output;
				static const bool retain_output = [] {
					const char* value = std::getenv("KYTY_DS_SRT_RETAIN_OUTPUT");
					return value == nullptr || std::strcmp(value, "0") != 0;
				}();
				// Reuse the existing exact, same-slot output only after the memo
				// revalidates its key and reads. UFC's serial exact memo has the
				// same ownership; the DS reconciliation shader mutates the output.
				const bool retain = retain_output && runtime.read_clean_memory != nullptr &&
				    resource_plan.shader_hash != DemonsMaterialScalarPolicy::Shader;
				EXIT_IF(!memo.Materialize(resource_plan, execution, resources, specialization,
				                          retain ? Output::Retain : Output::Copy));
				RememberCounterWitness();
			}
			return MatchPermutation<HasCalls>(push_data_cursor);
		}

		struct CounterWitness {
			std::vector<ShaderRecompiler::IR::DescriptorValue> buffers,images,samplers;
			ShaderRecompiler::IR::ResourceSpecialization spec;
			bool Matches(const ShaderRecompiler::IR::ResourceSnapshot& s,
			             const ShaderRecompiler::IR::ResourceSpecialization& p)const{
				return spec==p&&buffers==s.buffers&&images==s.images&&samplers==s.samplers;
			}
		};
		std::deque<CounterWitness> counter_witnesses;
		ShaderRecompiler::IR::ResourceSnapshot gated_resources;
		ShaderRecompiler::IR::ResourceSpecialization gated_specialization;
		ShaderRecompiler::IR::ResourcePlan::Scratch counter_scratch;
		unsigned counter_admits=0,counter_refusals=0;
		DemonsSrtRetry counter_retry;
		void RememberCounterWitness(){
			if(!resource_plan.ds_counter_gate||resources.native_srt||
			   std::ranges::any_of(counter_witnesses,[&](const auto& w){return w.Matches(resources,specialization);}))return;
			if(counter_witnesses.size()==8)counter_witnesses.pop_front();
			counter_witnesses.push_back({resources.buffers,resources.images,resources.samplers,specialization});
		}
		Permutation* TryDeferredCounter(const ShaderRecompiler::IR::SrtRuntime& runtime,uint32_t push_data_cursor) {
			using namespace ShaderRecompiler::IR;
			namespace M=Libs::LibKernel::Memory;
			static const bool enabled=[] {
				const char* v=std::getenv("KYTY_DS_DEFER_COUNTER");
				const char* matrix=std::getenv("KYTY_DS_MATRIX");
				return (!v||std::strcmp(v,"1")==0)&&(!matrix||std::strcmp(matrix,"0")==0);
			}();
			if(!enabled||!resource_plan.ds_counter_gate||!runtime.read_clean_memory||
			   !DemonsSrtHot::Enabled()||Common::PerfStats::CurrentPm4Opcode()!=0x16u||
			   runtime.indirect_args_address==0||ShaderDump::DsLightingCapture()||DemonsPrelightTrace::Enabled()||
			   counter_witnesses.empty())return nullptr;
			const auto hint=DemonsSrtHot::Hint(resource_plan.shader_hash);
			if(!hint||!counter_retry.Ready()||!M::CanCaptureNativeShaderWord(hint))return nullptr;
			struct State {
				DemonsCounterGate::Trial trial;
				uint64_t refused_address=0,refused_bytes=0;
				uint32_t current_branch=UINT32_MAX;
				static bool Read(void* ptr,uint64_t addr,std::span<uint32_t> values){
					auto& s=*static_cast<State*>(ptr);
					const bool ok=M::TryReadCleanShaderResourceRunBacking(addr,values.data(),values.size_bytes());
					if(!ok&&!s.trial.refused){s.trial.refused=true;s.refused_address=addr;s.refused_bytes=values.size_bytes();}
					return ok;
				}
				static bool Branch(void* ptr,uint64_t addr,std::span<uint32_t> values){
					auto& s=*static_cast<State*>(ptr);
					if(s.current_branch==1&&addr==s.trial.address&&values.size()==1&&s.trial.Defer(true,addr,4,M::CanCaptureNativeShaderWord(addr)))
						return false; // unknown, not zero or last frame's value
					return Read(ptr,addr,values);
				}
			} state{{hint}};
			auto trial=runtime;trial.userdata=&state;
			trial.read_memory=State::Read;trial.read_specialization_memory=State::Read;
			trial.read_clean_memory=State::Read;trial.read_branch_memory=State::Branch;
			trial.current_resource_branch=&state.current_branch;
			trial.read_clean_run=nullptr;trial.read_scalar_run=nullptr;trial.compare_clean_batch=nullptr;
			trial.read_completed_ordinary=nullptr;trial.capture_native_srt=nullptr;
			trial.native_words=nullptr;trial.can_native_word=nullptr;
			trial.elide_invariant_guards=false;
			ResourceSnapshot candidate;ResourceSpecialization candidate_spec;
			const bool walked=MaterializeResources(resource_plan,counter_scratch,trial,candidate,candidate_spec);
			const char* refusal=!walked?"walk":state.trial.refused?"other_read":!state.trial.deferred?"not_deferred":nullptr;
			if(!refusal&&!std::ranges::any_of(counter_witnesses,[&](const auto& w){return w.Matches(candidate,candidate_spec);}))
				refusal="no_strict_witness";
			Permutation* permutation=nullptr;
			if(!refusal){
				for(auto& p:permutations)if(p.specialization==candidate_spec&&
				   p.program.bindings.push_data_start_dword==PushData::StartFor(push_data_cursor,p.program.bindings.ShaderDataDwords())){
					permutation=&p;break;
				}
				if(!permutation)refusal="no_permutation";
			}
			// An unknown branch read is not logged by SrtReadCapture. Preserve
			// its exact live range for the binder's write/alias overlap audit.
			if(!refusal){
				candidate.specialization_reads.emplace_back(hint,4);
				refusal=M::DeferredDsCounterRefusal(permutation->program,candidate,hint);
			}
			const bool owner=!refusal&&M::CanCaptureNativeShaderWord(hint);
			if(state.trial.Finish(walked,!refusal,permutation!=nullptr,owner,!refusal)){
				memo.InvalidateOutput();resources=std::move(candidate);specialization=std::move(candidate_spec);
				counter_retry.Success();
				UfcPerf::NoteFastPath(UfcPerf::FastPath::CounterGateAdmitted);
				const auto n=++counter_admits;
				if(n<=8||(n&(n-1u))==0)Log::WriteToConsoleAndLog(fmt::format(
				    "[DS_COUNTER_GATE] shader={:016x} admitted=1 count={} address=0x{:x}\n",resource_plan.shader_hash,n,hint));
				return permutation;
			}
			UfcPerf::NoteFastPath(UfcPerf::FastPath::CounterGateRefused);
			const auto n=++counter_refusals;
			if(n<=8||(n&(n-1u))==0)Log::WriteToConsoleAndLog(fmt::format(
			    "[DS_COUNTER_GATE] shader={:016x} admitted=0 count={} reason={} address=0x{:x} other=0x{:x}/{}\n",
			    resource_plan.shader_hash,n,refusal?refusal:"writer_changed",hint,state.refused_address,state.refused_bytes));
			counter_retry.Failure();
			return nullptr;
		}

		// Clean-only speculative walk: a refusal cannot submit or publish guest
		// data. Never memoize a native snapshot or its staging placeholders.
		bool TryMixedNative(const ShaderRecompiler::IR::SrtRuntime& runtime) {
			using namespace ShaderRecompiler::IR;
			static const bool enabled=[] {const char* v=std::getenv("KYTY_DS_SRT_MIXED_NATIVE");return !v||std::strcmp(v,"0")!=0;}();
			// A pixel sampler still needs authoritative CPU-visible bytes. Only retry
			// a failed walk after its first missing range becomes readable.
			const bool hot_pixel = DemonsMixedPixel::Consumer(resource_plan.shader_hash);
			const bool late_scalar = DemonsSrtHot::LateScalarConsumer(resource_plan.shader_hash);
			if(!hot_pixel && !late_scalar && resource_plan.shader_hash!=0x1114dd977f3d0adbull&&resource_plan.shader_hash!=0xaff9c7ef505c6253ull)return false;
			if(!enabled || !runtime.read_clean_memory || resource_plan.srt_native_leaf_slots.empty() ||
			   !DemonsSrtHot::Enabled() || ShaderDump::DsLightingCapture() || DemonsPrelightTrace::Enabled())return false;
			const auto op=Common::PerfStats::CurrentPm4Opcode();
			if(op!=0x2du && op!=0x35u)return false;
			const auto hint=DemonsSrtHot::Hint(resource_plan.shader_hash);
			if(!hint||!mixed_retry.Ready()||!Libs::LibKernel::Memory::CanCaptureNativeShaderWord(hint))return false;
            if ((hot_pixel || late_scalar) && mixed_missing_bytes) {
                std::array<uint32_t,16> current{};
                const bool native_retry = DemonsMixedPixel::CanRetryNative(mixed_missing_bytes,
                    mixed_missing_bytes == 4 &&
                    Libs::LibKernel::Memory::CanCaptureNativeShaderWord(mixed_missing_address));
                if (!native_retry && !Libs::LibKernel::Memory::TryReadCleanShaderResourceRunBacking(
                        mixed_missing_address,current.data(),mixed_missing_bytes) &&
                    !(hot_pixel && Libs::LibKernel::Memory::TryReadMixedShaderResourceBacking(
                        mixed_missing_address,current.data(),mixed_missing_bytes))) {
                    mixed_missing_bytes=0;
                    mixed_retry.Failure();
                    return false;
                }
                mixed_missing_bytes=0;
            }
			struct State{bool completed=false;bool refused=false;uint64_t address=0,bytes=0;const char* site=nullptr;} state;
            state.completed=hot_pixel;
			const auto read=+[](void* userdata,uint64_t addr,std::span<uint32_t> words) {
				auto& s=*static_cast<State*>(userdata);
				const bool ok=Libs::LibKernel::Memory::TryReadCleanShaderResourceRunBacking(addr,words.data(),words.size_bytes()) ||
                    (s.completed && words.size_bytes()<=64 && Libs::LibKernel::Memory::TryReadMixedShaderResourceBacking(addr,words.data(),words.size_bytes()));
				if(!ok&&!s.refused){
                    s.refused=true;s.address=addr;s.bytes=words.size_bytes();
                    s.site=SpecializationTraceSite();
                }
                return ok;
			};
			// Specialization receives real authoritative CPU values, never placeholders.
            const auto strict=+[](void* userdata,uint64_t addr,std::span<uint32_t> words) {
                auto& s=*static_cast<State*>(userdata);
                const bool ok=Libs::LibKernel::Memory::TryReadCleanShaderResourceRunBacking(addr,words.data(),words.size_bytes()) ||
                    (s.completed && words.size_bytes()<=64 && Libs::LibKernel::Memory::TryReadMixedShaderResourceBacking(addr,words.data(),words.size_bytes()));
                if(!ok&&!s.refused){
                    s.refused=true;s.address=addr;s.bytes=words.size_bytes();s.site=SpecializationTraceSite();
                }
                return ok;
            };
            auto trial=runtime;trial.userdata=&state;
			trial.read_memory=read;trial.read_specialization_memory=strict;
			trial.read_branch_memory=strict;trial.read_clean_memory=strict;
			trial.read_clean_run=nullptr;trial.read_scalar_run=nullptr;trial.compare_clean_batch=nullptr;
			trial.capture_native_srt=nullptr;trial.read_completed_ordinary=nullptr;
			trial.elide_invariant_guards=false;
			std::vector<NativeSrtWord> words;
			trial.native_words=&words;trial.can_native_word=Libs::LibKernel::Memory::CanCaptureNativeShaderWord;
			ResourceSnapshot candidate;ResourceSpecialization candidate_spec;
			const bool walked=MaterializeResources(resource_plan,mixed_scratch,trial,candidate,candidate_spec);
			// For the newly observed shader, a native snapshot is useful only if the
			// actual expensive address was proved to be a GPU-only leaf. If it is
			// a sampler/control operand, keep the authoritative serial path.
			const bool hot_word_native = std::ranges::any_of(words,[&](const auto& w){return w.address==hint;});
			if(walked&&!state.refused&&!words.empty()&&(!late_scalar||hot_word_native)&&candidate.bindless_heaps.empty()&&
			   candidate.flattened_srt.size()==resource_plan.srt_reads.size()) {
				auto native=Libs::LibKernel::Memory::CaptureNativeShaderWords(candidate.flattened_srt,words);
				if(native){
					candidate.native_srt=std::move(native);candidate.flattened_srt.clear();
					memo.InvalidateOutput();resources=std::move(candidate);specialization=std::move(candidate_spec);
					mixed_retry.Success();
					const auto n = ++mixed_success_reports;
                    if(n<=8||(n&(n-1u))==0)Log::WriteToConsoleAndLog(fmt::format(
                        "[DS_SRT_MIXED] shader={:016x} words={} admitted=1 count={} hot_word={}\n",
                        resource_plan.shader_hash,words.size(),n,
                        std::ranges::any_of(words,[&](const auto& w){return w.address==hint;})));
					return true;
				}
			}
			if(mixed_reports++<8)Log::WriteToConsoleAndLog(fmt::format(
			    "[DS_SRT_MIXED] shader={:016x} words={} admitted=0 walked={} refused={} first_addr=0x{:x} bytes={} site={}\n",
			    resource_plan.shader_hash,words.size(),walked,state.refused,state.address,state.bytes,state.site?state.site:"none"));
			if((hot_pixel || late_scalar) && state.refused && state.bytes && state.bytes<=64){
                mixed_missing_address=state.address;
                mixed_missing_bytes=state.bytes;
            }
            mixed_retry.Failure();
            return false;
		}
		ShaderRecompiler::IR::ResourcePlan::Scratch mixed_scratch;
		DemonsSrtRetry mixed_retry;
        uint64_t mixed_missing_address=0,mixed_missing_bytes=0;
		unsigned mixed_reports=0,mixed_success_reports=0;

		// The installed permutation for the current resources/specialization, if any.
		template <bool HasCalls>
		Permutation* MatchPermutation(uint32_t push_data_cursor) {
			const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Variant);
			const auto matches = [&](const Permutation& candidate) {
				const auto& layout = candidate.program.bindings;
				if (layout.push_data_start_dword != ShaderRecompiler::IR::PushData::StartFor(
				        push_data_cursor, layout.ShaderDataDwords()) ||
				    candidate.specialization != specialization) return false;
				if constexpr (HasCalls) return std::ranges::equal(candidate.function_code, FunctionCode());
				return true;
			};
			if (last_match < permutations.size() && matches(permutations[last_match]))
				return &permutations[last_match];
			for (size_t i = 0; i < permutations.size(); ++i) {
				if (i == last_match || !matches(permutations[i])) continue;
				last_match = i;
				return &permutations[i];
			}
			return nullptr;
		}

		// A job compiling this specialization at this push-data cursor, if one is in flight.
		std::shared_ptr<TranslateJob> FindPendingCompile(uint32_t push_data_cursor) const {
			for (const auto& job: pending) {
				if (job->push_data_cursor == push_data_cursor && job->specialization == specialization) {
					return job;
				}
			}
			return nullptr;
		}

		std::unique_ptr<ShaderRecompiler::ShaderSource> call_source;
		ShaderRecompiler::IR::ResourcePlan           resource_plan;
		ShaderRecompiler::IR::ResourceSnapshot       resources;
		ShaderRecompiler::IR::ResourceSpecialization specialization;
		// Per-draw materializations of this source (KYTY_SRT_MEMO).
		ShaderRecompiler::IR::ResourceMemo           memo;
		// Draws, pipeline jobs and the stage runtimes keep pointers to installed permutations:
		// a deque never moves them.
		std::deque<Permutation>                      permutations;
		size_t                                       last_match = SIZE_MAX;
		std::vector<std::shared_ptr<TranslateJob>>   pending;
	};

	struct ProgramKeyHash {
		std::size_t operator()(const ProgramKey& key) const {
			std::size_t hash = static_cast<std::size_t>(key.stage);
			PipelineKeyHash::Mix(hash, static_cast<std::size_t>(key.hash));
			if constexpr (sizeof(std::size_t) < sizeof(uint64_t)) {
				PipelineKeyHash::Mix(hash, static_cast<std::size_t>(key.hash >> 32u));
			}
			PipelineKeyHash::Mix(hash, key.user_data_count);
			PipelineKeyHash::Mix(hash, key.code_size);
			PipelineKeyHash::Mix(hash, key.static_state.size());
			// Bucket same-shape static variants by source. ProgramKey equality performs the one
			// exact state comparison needed on a stable hit without hashing the full state first.
			return hash;
		}
	};

	static constexpr std::size_t MaxStaticKeyWords = 32 + ShaderVertexInputInfo::RES_MAX * 6;

	// Emits SPIR-V for a translated program and creates its module. Runs on any thread: it reads
	// only its arguments and immutable device state. The handle id is assigned at install.
	static Permutation CompilePermutation(GraphicContext& graphics, const char* stage_name,
	                                      const ShaderRecompiler::CompileOptions&      options,
	                                      ShaderRecompiler::TranslateResult            translated,
	                                      ShaderRecompiler::IR::ResourceSpecialization specialization,
	                                      uint32_t                  push_data_start_dword,
	                                      std::span<const uint32_t> function_code) {
		const bool multipass=options.stage==ShaderType::Mesh && options.input_info.vertex &&
		    options.input_info.vertex->mesh.passes>1u;
		const bool native_indirect=options.stage==ShaderType::Mesh && options.input_info.vertex &&
		    !options.input_info.vertex->mesh.emulated && options.input_info.vertex->indirect.native_mesh &&
		    options.input_info.vertex->indirect.enabled;
		const bool recoverable= multipass || native_indirect;
		ShaderRecompiler::CompileResult result;
		{
			const Common::PerfStats::ScopedTranslatePhase phase(Common::PerfStats::TranslatePhase::Emit);
			result = ShaderRecompiler::CompileProgram(std::move(translated), options,
			                                          specialization, push_data_start_dword);
			CaptureAstroNativeWitness(options, result.spirv, push_data_start_dword);
			if (recoverable && result.spirv.empty()) {
				if (native_indirect) Log::WriteToConsoleAndLog(fmt::format(
				    "[NATIVE_INDIRECT_EMIT_FAILED] shader={:016x}\n", options.shader_hash));
				return {};
			}
			if (!ValidateShaderSpirv(options.dump_label, options.shader_hash, result.spirv,
			                         options.maintenance8_enabled,recoverable,native_indirect)) {
				if(recoverable)return {};
				DumpShaderSpirv(stage_name, options.shader_hash, result.spirv);
				EXIT("%s failed hash=0x%016" PRIx64 ": SPIR-V validation failed\n", options.dump_label,
				     options.shader_hash);
			}
		}
		auto program = std::move(result.program).TakeCompiledInfo();
		// Pair every captured compute/vertex permutation with the executable
		// that existed before diagnostic stores were inserted. The producer
		// witness uses the bound handle to recover this exact original.
		const auto original_file = ShaderDump::DsDecisionCapture() &&
		    (options.stage == ShaderType::Compute || options.stage == ShaderType::Vertex)
		    ? ShaderDump::RecordUninstrumentedModule(stage_name, options.shader_hash, result.spirv)
		    : std::string{};
		const auto* trace = std::getenv("KYTY_DS_COLOR_PROBE_TARGETED");
		if ((options.shader_hash == DemonsLightMathProbe::Shader || options.shader_hash == DemonsCountExecProbe::Shader) && trace && trace[0] == '1' &&
		    trace[1] == '\0') {
			constexpr auto kind = ShaderRecompiler::IR::DescriptorBindingKind::SharedMemory;
			constexpr auto slot = static_cast<size_t>(kind);
			const auto fingerprint = XXH3_64bits(result.spirv.data(), result.spirv.size() * sizeof(uint32_t));
			auto copy = result.spirv;
			const auto binding = ShaderRecompiler::IR::NativeBinding(program.stage, kind);
			const bool free_slot = !program.bindings.descriptor_counts[slot];
			const bool assembled = free_slot &&
			    (options.shader_hash == DemonsCountExecProbe::Shader ?
			     DemonsCountExecProbe::Instrument(copy, fingerprint, binding) :
			     DemonsLightMathProbe::Instrument(copy, fingerprint, binding));
			const bool validated = assembled &&
			    ValidateShaderSpirv(options.dump_label, options.shader_hash, copy,
			                        options.maintenance8_enabled, true);
			if (options.shader_hash == DemonsCountExecProbe::Shader) {
                const auto path=Config::GetShaderDumpFolder()/"spv"/fmt::format("cs_{:016x}_{:016x}_causal.spv",options.shader_hash,fingerprint);
                Common::File::CreateDirectories(path.parent_path());
                Common::File native(path);
                if(!native.IsInvalid()) native.Write(result.spirv.data(),result.spirv.size()*sizeof(uint32_t));
				Log::WriteToConsoleAndLog(fmt::format(
				    "[DS_COUNT_EXEC_STATUS] binary=0x{:016x} version=0x{:08x} free_slot={} assembled={} validated={}\n",
				    fingerprint, result.spirv[1], free_slot, assembled, validated));
			}
			if (validated) {
				result.spirv = std::move(copy);
				program.bindings.descriptor_counts[slot] = 1;
				program.bindings.descriptor_mask |= uint64_t{1} << slot;
				program.ds_light_math_variant = fingerprint;
			}
			Log::WriteToConsoleAndLog(fmt::format(
			    "[DS_LIGHT_MATH_VARIANT] shader=0x{:016x} binary=0x{:016x} instrumented={}\n",
			    options.shader_hash, fingerprint, program.ds_light_math_variant != 0));
		}
        if (options.shader_hash==DemonsCountArithmeticProbe::Shader && trace && std::strcmp(trace,"1")==0) {
            constexpr auto kind=ShaderRecompiler::IR::DescriptorBindingKind::SharedMemory;
            constexpr auto slot=static_cast<size_t>(kind);
            const auto fp=XXH3_64bits(result.spirv.data(),result.spirv.size()*sizeof(uint32_t));
            auto copy=result.spirv;
            const bool assembled=!program.bindings.descriptor_counts[slot] &&
                DemonsCountArithmeticProbe::Instrument(copy,fp,ShaderRecompiler::IR::NativeBinding(program.stage,kind));
            const bool valid=assembled && ValidateShaderSpirv(options.dump_label,options.shader_hash,copy,options.maintenance8_enabled,true);
            const auto path=Config::GetShaderDumpFolder()/"spv"/fmt::format("cs_{:016x}_{:016x}_causal.spv",options.shader_hash,fp);
            Common::File::CreateDirectories(path.parent_path());
            Common::File native(path);
            if(!native.IsInvalid())native.Write(result.spirv.data(),result.spirv.size()*sizeof(uint32_t));
            Log::WriteToConsoleAndLog(fmt::format("[DS_COUNT_ARITH_STATUS] binary={:016x} assembled={} validated={}\n",fp,assembled,valid));
            if(valid){
                result.spirv=std::move(copy);
                program.bindings.descriptor_counts[slot]=1;
                program.bindings.descriptor_mask|=uint64_t{1}<<slot;
                program.ds_light_math_variant=fp;
            }
        }
		if (options.shader_hash==DemonsRelightProbe::Shader && trace && std::strcmp(trace,"1")==0) {
            constexpr auto kind=ShaderRecompiler::IR::DescriptorBindingKind::SharedMemory;
            constexpr auto slot=static_cast<size_t>(kind);
            const auto fp=XXH3_64bits(result.spirv.data(),result.spirv.size()*sizeof(uint32_t));
            auto copy=result.spirv;
            DemonsRelightProbe::Site12Resource site12;
            const bool assembled=!program.bindings.descriptor_counts[slot] &&
                DemonsRelightProbe::Instrument(copy,fp,ShaderRecompiler::IR::NativeBinding(program.stage,kind),&site12);
            const bool valid=assembled && ValidateShaderSpirv(options.dump_label,options.shader_hash,copy,options.maintenance8_enabled,true);
            Log::WriteToConsoleAndLog(fmt::format("[DS_RELIGHT_TRACE_STATUS] binary={:016x} assembled={} validated={}\n",fp,assembled,valid));
            if(valid){
                result.spirv=std::move(copy);
                program.bindings.descriptor_counts[slot]=1;
                program.bindings.descriptor_mask|=uint64_t{1}<<slot;
                program.ds_light_math_variant=fp;
                program.ds_relight_site12_binding=site12.binding;
                program.ds_relight_site12_element=site12.element;
            }
        }
		// F records every structurally supported bound VS in the fixed
		// cycle. The previous allowlist omitted the actual foreground VS.
		const bool decision_vertex = ShaderDump::DsDecisionCapture() && options.stage == ShaderType::Vertex;
		const bool legacy_vertex = !ShaderDump::DsDecisionCapture() &&
		    DemonsVertexPositionProbe::Watched(options.shader_hash);
		if ((decision_vertex || legacy_vertex) && trace && std::strcmp(trace,"1")==0) {
            constexpr auto kind=ShaderRecompiler::IR::DescriptorBindingKind::SharedMemory;
            constexpr auto slot=static_cast<size_t>(kind);
            const auto fp=XXH3_64bits(result.spirv.data(),result.spirv.size()*sizeof(uint32_t));
            auto copy=result.spirv;
            const char* capture_reason = "diagnostic_storage_binding_in_use";
            const bool assembled=!program.bindings.descriptor_counts[slot] &&
                DemonsVertexPositionProbe::Instrument(copy,options.shader_hash,fp,
                    ShaderRecompiler::IR::NativeBinding(program.stage,kind),true,&capture_reason);
            const bool valid=assembled && ValidateShaderSpirv(options.dump_label,options.shader_hash,copy,options.maintenance8_enabled,true);
            if (assembled && !valid) capture_reason = "instrumented_spirv_validation_failed";
            Log::WriteToConsoleAndLog(fmt::format("[DS_VERTEX_POSITION_STATUS] shader={:016x} binary={:016x} assembled={} validated={} reason={}\n",
                options.shader_hash,fp,assembled,valid,capture_reason));
            if(valid){
                result.spirv=std::move(copy);
                program.bindings.descriptor_counts[slot]=1;
                program.bindings.descriptor_mask|=uint64_t{1}<<slot;
                program.ds_light_math_variant=fp;
            }
        }
		DumpShaderSpirv(stage_name, options.shader_hash, result.spirv);

		vk::ShaderModule module = nullptr;
		{
			const Common::PerfStats::ScopedTranslatePhase phase(Common::PerfStats::TranslatePhase::Module);
			if(recoverable) {
				vk::ShaderModuleCreateInfo info{};
				info.codeSize=result.spirv.size()*sizeof(uint32_t);
				info.pCode=result.spirv.data();
				const auto status = graphics.device.createShaderModule(&info,nullptr,&module);
				if (status != vk::Result::eSuccess || !module) {
					if (native_indirect) Log::WriteToConsoleAndLog(fmt::format(
					    "[NATIVE_INDIRECT_MODULE_FAILED] shader={:016x} result={} module_present={}\n",
					    options.shader_hash, vk::to_string(status), static_cast<bool>(module)));
					return {};
				}
			} else module = CompileSPV(result.spirv, graphics.device);
		}
		EXIT_IF(module == nullptr);
		ShaderProgram handle {.module = module};
		if (options.stage == ShaderType::Pixel && graphics.occlusion_query_precise_enabled &&
		    trace && std::strcmp(trace, "1") == 0 &&
		    (DemonsDominantGeometry::ProbeDepthPs(options.shader_hash) ||
		     std::ranges::find(DemonsQueueProbe::GBufferShaders, options.shader_hash) !=
		         DemonsQueueProbe::GBufferShaders.end())) {
			for (size_t i = 0; i < handle.material_coverage.size(); ++i) {
				const auto replay = DemonsMaterialCoverage::ReplayShader(result.spirv, i == 1);
				if (replay.empty() ||
				    !ValidateShaderSpirv(options.dump_label, options.shader_hash, replay,
				                         options.maintenance8_enabled, true)) continue;
				vk::ShaderModuleCreateInfo info {};
				info.codeSize = replay.size() * sizeof(uint32_t);
				info.pCode = replay.data();
				vk::ShaderModule replay_module {};
				if (graphics.device.createShaderModule(&info, nullptr, &replay_module) ==
				    vk::Result::eSuccess) {
					handle.material_coverage[i].module = replay_module;
				}
			}
		}
		ShaderDump::RecordModule(module, stage_name, options.shader_hash, result.spirv, original_file);
		if (options.dump_ir) {
			LOGF("%s SPIR-V words=%" PRIu64 " wave_size=%u\n", options.dump_label,
			     static_cast<uint64_t>(result.spirv.size()), options.wave_size);
		}
		return {
		    .function_code  = {function_code.begin(), function_code.end()},
		    .specialization = std::move(specialization),
		    .program        = std::move(program),
		    .handle         = handle,
		};
	}

	template <typename InputInfo>
	std::shared_ptr<TranslateJob>
	MakeJob(const ShaderParams& params, const InputInfo& input_info,
	        const ShaderRecompiler::CompileOptions& options, const char* stage_name,
	        const ShaderRecompiler::IR::ResourceSpecialization* specialization,
	        uint32_t push_data_cursor) {
		auto job      = std::make_shared<TranslateJob>();
		job->graphics = &graphics;
		job->code.assign(params.code.begin(), params.code.end());
		job->back_code.assign(params.back_code.begin(), params.back_code.end());
		job->user_data         = params.user_data;
		job->options           = options;
		job->options.user_data = std::span<const uint32_t>(job->user_data).first(params.user_data_count);
		job->options.back_code = job->back_code;
		if constexpr (std::is_same_v<InputInfo, ShaderVertexInputInfo>) {
			job->vertex_input              = input_info;
			job->options.input_info.vertex = &job->vertex_input;
		} else if constexpr (std::is_same_v<InputInfo, ShaderPixelInputInfo>) {
			job->pixel_input              = input_info;
			job->options.input_info.pixel = &job->pixel_input;
		} else {
			job->compute_input              = input_info;
			job->options.input_info.compute = &job->compute_input;
		}
		job->stage_name = stage_name;
		if (specialization != nullptr) {
			job->compile          = true;
			job->specialization   = *specialization;
			job->push_data_cursor = push_data_cursor;
		}
		return job;
	}

	void LogShaderCounts() const {
		std::array<size_t, static_cast<size_t>(ShaderType::TessellationEvaluation) + 1> counts {};
		for (const auto& [key, source]: programs) {
			counts[static_cast<size_t>(key.stage)] += source.permutations.size();
		}
		// Guest geometry shaders are compiled through the host mesh stage.
		std::printf("Shaders: VS %zu | PS %zu | CS %zu | GS %zu | LS %zu | HS %zu | TES %zu\n",
		            counts[static_cast<size_t>(ShaderType::Vertex)],
		            counts[static_cast<size_t>(ShaderType::Pixel)],
		            counts[static_cast<size_t>(ShaderType::Compute)],
		            counts[static_cast<size_t>(ShaderType::Mesh)],
		            counts[static_cast<size_t>(ShaderType::Local)],
		            counts[static_cast<size_t>(ShaderType::TessellationControl)],
		            counts[static_cast<size_t>(ShaderType::TessellationEvaluation)]);
	}

	static std::pair<const char*, const char*> StageLabels(ShaderType stage) {
		switch (stage) {
			case ShaderType::Vertex: return {"ShaderRecompiler VS", "vs"};
			case ShaderType::Mesh: return {"ShaderRecompiler MS", "ms"};
			case ShaderType::Local: return {"ShaderRecompiler LS", "ls"};
			case ShaderType::TessellationControl: return {"ShaderRecompiler HS", "hs"};
			case ShaderType::TessellationEvaluation: return {"ShaderRecompiler DS", "ds"};
			case ShaderType::Pixel: return {"ShaderRecompiler PS", "ps"};
			case ShaderType::Compute: return {"ShaderRecompiler CS", "cs"};
			default: EXIT("invalid pipeline shader stage\n");
		}
		return {};
	}

	// Varying locations usable between the vertex and fragment stages.
	uint32_t PackedVaryingLocations() const {
		const auto& limits = graphics.GetPhysicalDeviceProperties().limits;
		return std::min<uint32_t>({limits.maxVertexOutputComponents,
		                           limits.maxFragmentInputComponents, 128u}) / 4u;
	}

	// Everything the recompiler is told besides the program itself. The spans and input_info must
	// outlive the options (MakeJob re-points them at the job's own copies).
	template <typename InputInfo>
	ShaderRecompiler::CompileOptions MakeOptions(ShaderType stage, uint64_t hash,
	                                             std::span<const uint32_t> user_data,
	                                             std::span<const uint32_t> back_code,
	                                             const InputInfo& input_info, const char* label) const {
		ShaderStageInputInfo stage_input {};
		if constexpr (std::is_same_v<InputInfo, ShaderVertexInputInfo>) {
			stage_input.vertex = &input_info;
		} else if constexpr (std::is_same_v<InputInfo, ShaderPixelInputInfo>) {
			stage_input.pixel = &input_info;
		} else {
			stage_input.compute = &input_info;
		}
		ShaderRecompiler::CompileOptions options;
		options.stage       = stage;
		static const bool demons_invariant_position = PipelineCacheTitleId() == "PPSA01341";
		const bool pre_raster = stage == ShaderType::Vertex || stage == ShaderType::Local ||
		                        stage == ShaderType::TessellationControl ||
		                        stage == ShaderType::TessellationEvaluation;
		// KYTY_UBO_CONSTANTS=cs leaves the graphics stages on storage buffers.
		const bool ubo_stage = !fast_paths.uniform_constants_compute_only || stage == ShaderType::Compute;
		options.maintenance8_enabled = graphics.maintenance8_enabled;
        options.bindless_images = graphics.bindless_enabled;
		options.device_features      = {
		         .fragment_shader_barycentric = graphics.optional_features.fragment_shader_barycentric,
		         .geometry_varying_locations  = graphics.optional_features.geometry_varying_locations,
		         .shader_float64              = graphics.optional_features.shader_float64,
		         .shader_shared_int64_atomics = graphics.optional_features.shader_shared_int64_atomics,
		         .signed_zero_inf_nan_preserve_f32 =
		             graphics.optional_features.shader_signed_zero_inf_nan_preserve_f32,
		         .ftz32_ops = fast_paths.ftz32_ops,
		         .pixel_live_election = fast_paths.pixel_live_election,
		         .invariant_position = demons_invariant_position && pre_raster,
		         .subgroup_vertex       = graphics.SubgroupOpsSupported(vk::ShaderStageFlagBits::eVertex),
		         .subgroup_tessellation =
		             graphics.SubgroupOpsSupported(vk::ShaderStageFlagBits::eTessellationControl) &&
		             graphics.SubgroupOpsSupported(vk::ShaderStageFlagBits::eTessellationEvaluation),
		         .subgroup_fragment = graphics.SubgroupOpsSupported(vk::ShaderStageFlagBits::eFragment),
		         .subgroup_vote =
		             graphics.SubgroupOperationSupported(vk::SubgroupFeatureFlagBits::eVote),
		         .subgroup_arithmetic =
		             graphics.SubgroupOperationSupported(vk::SubgroupFeatureFlagBits::eArithmetic),
		         .subgroup_quad_dpp = fast_paths.quad_dpp,
		         .relative_swizzle  = fast_paths.relative_swizzle,
		         .fold_user_depth   = fast_paths.fold_user_depth,
		         .bvh_vector_loads  = fast_paths.bvh_vector_loads,
		         .bvh_emulation     = fast_paths.bvh_emulation,
		         .packed_varying_locations = fast_paths.packed_interp ? PackedVaryingLocations() : 0u,
		         .drop_carried_vertex_data = fast_paths.drop_carried,
		         .fold_same_condition_selects = fast_paths.select_fold,
		         .vs_live_vertex_exec         = fast_paths.vs_live_exec,
		         .dead_lane_fold              = fast_paths.dead_lane ||
		                           (fast_paths.dead_lane_defaults && DeadLaneFoldByDefault(hash)),
		         .single_mode_alias_slots     = fast_paths.alias_slots,
		         .storage_image_array_non_uniform_indexing =
		             graphics.optional_features.storage_image_array_non_uniform_indexing,
		         .mesh_shader       = graphics.mesh_shader_enabled,
		         .native_float_min_max = fast_paths.native_float_min_max,
		         .robust_buffer_loads  = fast_paths.robust_buffer_loads,
		         .uniform_constant_buffer_bytes = ubo_stage ? fast_paths.uniform_constant_buffer_bytes : 0u,
		         .uniform_buffers_per_stage     = ubo_stage ? fast_paths.uniform_buffers_per_stage : 0u,
		         .native_float16                = graphics.optional_features.native_float16,
		         .lane_exec_branches   = (fast_paths.lane_exec_branches ||
		                                  (fast_paths.lane_branch_defaults && LaneBranchesByDefault(hash))) &&
		                               LaneFastPathAllowed(LaneFastPath::LaneBranches, hash),
		         .wqm_entry_lane_fold  = fast_paths.wqm_entry_lane_fold &&
		                               LaneFastPathAllowed(LaneFastPath::WqmLaneFold, hash),
		         .wave_slices          = fast_paths.wave_slices &&
		                        LaneFastPathAllowed(LaneFastPath::WaveSlices, hash),
		         .constant_lane_broadcast  = fast_paths.lane_broadcast,
		         .first_lane_value_sets    = fast_paths.first_lane_sets,
		         .subgroup_size_min        = graphics.min_subgroup_size != 0
		                                         ? std::min(graphics.min_subgroup_size, graphics.subgroup_size)
		                                         : graphics.subgroup_size,
		         .compute_required_subgroup_min =
		             graphics.compute_subgroup_size_control_enabled ? graphics.min_subgroup_size : 0u,
		         .compute_required_subgroup_max =
		             graphics.compute_subgroup_size_control_enabled ? graphics.max_subgroup_size : 0u,
		         .render_scale      = RenderScale::Active(Config::GetRenderScale()),
		         .render_scale_keep_fragcoord =
		             (Config::GetRenderScaleFlags() & Config::RENDER_SCALE_FLAG_KEEP_FRAGCOORD) != 0,
		         .render_scale_keep_texels =
		             (Config::GetRenderScaleFlags() & Config::RENDER_SCALE_FLAG_KEEP_TEXELS) != 0,
		         .device_clock_period_ps = graphics.device_clock_period_ps,
		         .storage_buffer_chunk_bytes = std::bit_floor(
		             graphics.GetPhysicalDeviceProperties().limits.maxStorageBufferRange),
		         .shader_resource_min_lod = graphics.optional_features.shader_resource_min_lod,
		};
		if constexpr (std::is_same_v<InputInfo, ShaderComputeInputInfo>) {
			if ((input_info.bvh_live & 0x80u) != 0u) {
				options.device_features.bvh_emulation    = input_info.bvh_live & 0x0fu;
				options.device_features.bvh_vector_loads = (input_info.bvh_live & 0x10u) != 0u;
			}
			if (input_info.lane_branch_live != 0u) {
				options.device_features.lane_exec_branches =
				    input_info.lane_branch_live == 2u &&
				    LaneFastPathAllowed(LaneFastPath::LaneBranches, hash);
			}
			if (input_info.dead_lane_live != 0u) {
				options.device_features.dead_lane_fold = input_info.dead_lane_live == 2u;
			}
		}
		options.device_quirks = device_quirks;
		options.shader_hash = hash;
		options.user_data   = user_data;
		options.back_code      = back_code;
		options.dump_ir     = Config::GetShaderLogDirection() != Config::LogDirection::Silent ||
		                  IrDumpRequested(hash);
		options.early_dump  = options.dump_ir;
		options.emit_debug_info = Config::GraphicsDebugDumpEnabled();
		options.dump_label  = label;
		options.input_info  = stage_input;

		if constexpr (std::is_same_v<InputInfo, ShaderVertexInputInfo>) {
			options.user_data_base = 8;
			options.wave_size = input_info.wave_size;
			if (stage == ShaderType::Mesh || stage == ShaderType::TessellationControl) {
				options.user_data_base = 0;
				options.wave_size = stage == ShaderType::Mesh ? input_info.mesh.wave_size : 64u;
			}
		} else {
			options.wave_size = input_info.wave_size;
		}

		return options;
	}

	// The rejected multipass key includes the complete static shader ABI.
	// Only the original compute-emulated path is used for such a key.
	bool MeshPassesRejected(const ShaderParams& params,const ShaderVertexInputInfo& input) const {
		if(input.mesh.passes<=1u && !(input.indirect.native_mesh && input.indirect.enabled && !input.mesh.emulated))return false;
		ProgramKey key;
		key.stage=ShaderType::Mesh;key.hash=params.hash;
		key.user_data_count=params.user_data_count;key.code_size=static_cast<uint32_t>(params.code.size());
		BuildStageStaticKey(input,key.static_state);
		std::shared_lock lock(programs_mutex);
		return mesh_pass_refused.contains(key);
	}
	// Returns the program for this draw, or a null program while it is still translating on a
	// worker (allow_async; the caller skips the draw). A caller that cannot skip (compute) gets
	// the translation on this thread.
	template <typename InputInfo>
	ShaderProgram Get(const ShaderParams& params, InputInfo& input_info,
	                  uint32_t& push_data_cursor, bool allow_async) {
		ShaderType stage;
		if constexpr (std::is_same_v<InputInfo, ShaderVertexInputInfo>) {
			stage = input_info.logical_stage;
		} else if constexpr (std::is_same_v<InputInfo, ShaderPixelInputInfo>) {
			stage = ShaderType::Pixel;
		} else {
			static_assert(std::is_same_v<InputInfo, ShaderComputeInputInfo>);
			stage = ShaderType::Compute;
		}

		const auto user_data = std::span(params.user_data).first(params.user_data_count);
		if (auto* sink = WalkFan::t_walk_sink; sink != nullptr) {
			SubmitWalk(*sink, stage, params, input_info);
			return {};
		}
		// The active witness can use an already compiled permutation. Save
		// its actual guest source before the cache-hit return, including all
		// graphics hashes in F instead of the old sample-only allowlist.
		const auto [label, stage_name] = StageLabels(stage);
		if(DemonsSrtHot::Enabled()&&(DemonsSrtHot::WantCode(params.hash) ||
		    MeasuredIndirectRead::MeasuredShader(params.hash) || MeasuredIndirectRead::candidates.Watched(params.hash))){
			static thread_local std::array<uint64_t,34> dumped{};
			const auto quota = params.hash == DemonsSrtHot::DispatchReadShader
			    ? std::span(dumped).first(1)
			    : MeasuredIndirectRead::MeasuredShader(params.hash) ? std::span(dumped).subspan(1,9)
			    : MeasuredIndirectRead::candidates.Watched(params.hash) ? std::span(dumped).subspan(10,8)
			    : std::span(dumped).subspan(18);
			if(std::ranges::find(quota,params.hash)==quota.end())
			if(auto it=std::ranges::find(quota,uint64_t{0});it!=quota.end()){
				*it=params.hash;
				const auto raw=std::as_bytes(std::span{params.code});
				Log::WriteToConsoleAndLog(fmt::format("[DS_SRT_GUEST] shader={:016x} stage={} bytes={} captured={}\n",
				    params.hash,stage_name,raw.size(),raw.size()<=65536));
				if(raw.size()<=65536)for(size_t start=0;start<raw.size();start+=256){
					std::string hex;hex.reserve(512);
					constexpr char digits[]="0123456789abcdef";
					for(auto b:raw.subspan(start,std::min<size_t>(256,raw.size()-start))){
						const auto v=std::to_integer<unsigned>(b);hex+=digits[v>>4];hex+=digits[v&15];
					}
					Log::WriteToConsoleAndLog(fmt::format("[DS_SRT_CODE] shader={:016x} offset={} hex={}\n",params.hash,start,hex));
				}
			}
		}
		if (ShaderDump::DsLightingCapture() &&
		    (ShaderDump::DsDecisionCapture() || DemonsDominantGeometry::Watched(params.hash))) {
			ShaderDump::RecordDsProbeGuestCode(params.hash, params.code, stage_name);
		}
		// KYTY_FAULT_TRACE: specialization readbacks below name this shader.
		struct TraceShaderScope {
			explicit TraceShaderScope(uint64_t hash) { Common::PerfStats::SetTraceShader(hash); }
			~TraceShaderScope() { Common::PerfStats::SetTraceShader(0); }
			TraceShaderScope(const TraceShaderScope&)            = delete;
			TraceShaderScope& operator=(const TraceShaderScope&) = delete;
		} trace_shader {params.hash};
		struct DispatchInputScope {
			bool active;
			std::span<const uint32_t> previous;
			DispatchInputScope(uint64_t hash, std::span<const uint32_t> sgprs)
			    : active(hash == DemonsSrtHot::DispatchReadShader &&
			             Common::PerfStats::CurrentPm4Opcode() == 0x15u && DemonsSrtHot::Enabled() &&
			             DemonsSrtHot::dispatch_read_reports < DemonsSrtHot::DispatchReadBudget) {
				if (active) {
					previous = DemonsSrtHot::dispatch_user_data;
					DemonsSrtHot::dispatch_user_data = sgprs;
					DemonsSrtHot::dispatch_operand_count = 0;
					DemonsSrtHot::dispatch_operands_complete = true;
				}
			}
			~DispatchInputScope() { if (active) DemonsSrtHot::dispatch_user_data = previous; }
		} dispatch_input {params.hash, user_data};
		lookup_key.stage           = stage;
		lookup_key.hash            = params.hash;
		lookup_key.user_data_count = params.user_data_count;
		lookup_key.code_size       = static_cast<uint32_t>(params.code.size());
		BuildStageStaticKey(input_info, lookup_key.static_state);
		auto                                         entry = programs.find(lookup_key);
		ShaderRecompiler::IR::SrtRuntime             runtime {
		    .user_data                  = user_data,
		    .shader_base                = params.Base(),
		    .read_memory                = ReadShaderScalarMemory,
		    .read_specialization_memory = ReadShaderGuestMemory,
		    .mapped                     = Libs::LibKernel::Memory::IsMappedRange,
		    .read_branch_memory         = ReadShaderGuestMemoryNoSync,
		};
		const auto& native_limits = graphics.GetPhysicalDeviceProperties().limits;
		if (graphics.optional_features.sampled_image_array_non_uniform_indexing) {
			runtime.producer_sampler_limit = std::min({native_limits.maxPerStageDescriptorSamplers,
			    native_limits.maxDescriptorSetSamplers, ShaderRecompiler::IR::ShaderInfo::MaxSamplers});
		}
		static const bool exact_memo = [] {
			const char* value = std::getenv("KYTY_DS_SRT_EXACT");
			return value != nullptr && value[0] == '1' && value[1] == '\0';
		}();
		if (exact_memo && DemonsCausalMatrix::Mode() == DemonsCausalMatrix::Control &&
		    DsCoherentSrtEnabled() && GuestGpu::IsGpuThread()) {
			static const bool project_user_data = [] {
				const char* value = std::getenv("KYTY_DS_SRT_PROJECT_USER_DATA");
				return value != nullptr && value[0] == '1' && value[1] == '\0';
			}();
			// ShaderParams owns the copied SGPRs for this call.
			runtime.project_exact_user_data = project_user_data;
			runtime.read_clean_memory = ReadShaderCleanReplay;
			static const bool elide_guards = [] {
				const char* value = std::getenv("KYTY_DS_SRT_GUARD_ELISION");
				return !value || std::strcmp(value, "1") == 0;
			}();
			static const bool skip_indirect_fill = [] {
				const char* value = std::getenv("KYTY_DS_SRT_SKIP_INDIRECT_FILL");
				return !value || std::strcmp(value, "1") == 0;
			}();
			const auto opcode = Common::PerfStats::CurrentPm4Opcode();
			const bool diagnostic = ShaderDump::DsLightingCapture() || DemonsPrelightTrace::Enabled();
			// The walker preserves captured specialization reads for these new
			// opcodes. Other branches can use the unchanged resource-frontier proof.
			runtime.elide_invariant_guards = elide_guards && !diagnostic &&
			    (opcode == 0x15u || opcode == 0x16u || opcode == 0x25u ||
			     opcode == 0x2du || opcode == 0x35u);
			runtime.preserve_guard_specialization_reads = opcode == 0x15u || opcode == 0x25u;
			if constexpr (std::is_same_v<InputInfo, ShaderComputeInputInfo>) {
				runtime.skip_uniform_fill = skip_indirect_fill && !diagnostic &&
				    opcode == 0x16u && input_info.indirect_args_address != 0;
			}
			static const bool gpu_srt_snapshot = [] {
				const char* value = std::getenv("KYTY_DS_NATIVE_SRT_SNAPSHOT");
				return value && value[0] == '1' && value[1] == '\0';
			}();
			if (gpu_srt_snapshot && params.hash != DemonsMaterialScalarPolicy::Shader &&
			    !ShaderDump::DsLightingCapture() && !DemonsPrelightTrace::Enabled()) {
				runtime.capture_native_srt = Libs::LibKernel::Memory::CaptureNativeShaderTable;
			}
			static const bool completed_memo = [] {
				const char* value = std::getenv("KYTY_DS_SRT_MEMO_COMPLETED");
				return value && value[0] == '1' && value[1] == '\0';
			}();
			if (completed_memo) {
				runtime.read_completed_ordinary = +[](void*, uint64_t addr, std::span<uint32_t> words) {
					return Libs::LibKernel::Memory::TryReadCompletedShaderResourceBacking(
					    addr, words.data(), words.size_bytes());
				};
			}
            static const bool batch_replay=[]{
                const char* v=std::getenv("KYTY_DS_SRT_BATCH_COMPARE");return !v||std::strcmp(v,"1")==0;
            }();
            if(batch_replay&&!diagnostic)runtime.compare_clean_batch=Libs::LibKernel::Memory::CompareCleanShaderResourceBatch;
            runtime.read_clean_run = +[](void*, uint64_t addr, std::span<uint32_t> words) {
                return !words.empty() && Libs::LibKernel::Memory::TryReadCleanShaderResourceRunBacking(
                    addr, words.data(), words.size_bytes());
            };
			runtime.read_scalar_run = +[](void* ctx, uint64_t addr, std::span<uint32_t> words) {
				return Libs::LibKernel::Memory::IsMappedRange(addr, words.size_bytes()) &&
				       ReadShaderCleanReplay(ctx, addr, words);
			};
            if (!diagnostic && MeasuredIndirectRead::NativeLeafConsumer(opcode,params.hash)) {
                runtime.measured_indirect_runs=true;
                runtime.read_scalar_run=+[](void* ctx,uint64_t addr,std::span<uint32_t> words) {
                    const auto target=MeasuredIndirectRead::TargetIndex(0x16u,
                        Common::PerfStats::CurrentTraceShader(),4,4,true);
                    if(target==UINT32_MAX)return false;
                    struct Counts {uint64_t attempts=0,clean=0,completed=0,words=0;};
                    static thread_local std::array<Counts,MeasuredIndirectRead::TargetCount> counters{};
                    auto& c=counters[target]; const auto n=++c.attempts;
                    bool ok=false;
                    if(Libs::LibKernel::Memory::IsMappedRange(addr,words.size_bytes())) {
                        if(ReadShaderCleanReplay(ctx,addr,words)){++c.clean;ok=true;}
                        else if(Libs::LibKernel::Memory::TryReadCompletedMeasuredIndirectSrtRunBacking(
                            addr,words.data(),words.size_bytes())){
                            ++c.completed;ok=true;DemonsSrtHot::NoteDispatchOperand(addr,words,true);
                        }
                    }
                    if(ok)c.words+=words.size();
                    if(n<=8 || (n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
                        "[DS_16_RUN_CALLBACK] shader={:016x} attempts={} clean={} completed={} words={}\n",
                        Common::PerfStats::CurrentTraceShader(),n,c.clean,c.completed,c.words));
                    return ok;
                };
            }
            if (!diagnostic && params.hash==DemonsSrtHot::MatrixReaderShader && opcode==0x35u) {
                runtime.exact_matrix_runs=true;
                runtime.read_scalar_run=+[](void* ctx,uint64_t addr,std::span<uint32_t> words) {
                    if (!Libs::LibKernel::Memory::IsMappedRange(addr,words.size_bytes()))return false;
                    return ReadShaderCleanReplay(ctx,addr,words) ||
                        Libs::LibKernel::Memory::TryReadExactMatrixRunBacking(addr,words.data(),words.size_bytes());
                };
            }
		}
		static const bool astro_arithmetic = ::Common::SrtArithmeticPolicy::AstroSerial(
		    std::getenv("KYTY_ASTRO_PERF"), std::getenv("KYTY_ASTRO_SRT_ARITHMETIC"));
		const auto* astro_back = astro_arithmetic ? GpuPipeline::BackIfCreated() : nullptr;
		runtime.serial_arithmetic = astro_arithmetic &&
		    ::Common::PerformanceAdmission::IdleFront(GuestGpu::IsGpuThread(),GpuPipeline::OnBack(),
		        GpuPipeline::Enabled(),astro_back!=nullptr,!astro_back||astro_back->Idle()) &&
		    !WalkFan::t_prewalk && DemonsCausalMatrix::Mode() == DemonsCausalMatrix::Control &&
		    !ShaderDump::DsLightingCapture() && !DemonsPrelightTrace::Enabled();
		if (!runtime.read_clean_memory && Libs::LibKernel::Memory::UfcExactSrtSerial() &&
            !WalkFan::t_prewalk && !ShaderDump::DsLightingCapture() && !DemonsPrelightTrace::Enabled()) {
            runtime.local_exact_memo = true;
            runtime.project_exact_user_data = true;
            runtime.read_clean_memory = +[](void*, uint64_t addr, std::span<uint32_t> words) {
                return !words.empty() && Libs::LibKernel::Memory::TryReadUfcExactSrtBacking(
                    addr, words.data(), words.size_bytes());
            };
            // Contiguous ordinary SRT fields can use one proven backing read.
            // Refused ownership or mapping proofs fall back to the scalar walker.
            runtime.read_scalar_run = runtime.read_clean_memory;
            runtime.read_clean_run = runtime.read_clean_memory;
            runtime.compare_clean_batch = Libs::LibKernel::Memory::CompareCleanShaderResourceBatch;
        }
		if constexpr (std::is_same_v<InputInfo, ShaderComputeInputInfo>) {
			runtime.workgroup_counts = input_info.workgroup_counts;
			runtime.indirect_args_address = input_info.indirect_args_address;
			runtime.allow_write_descriptor_gate = !runtime.local_exact_memo && input_info.allow_write_descriptor_gate && runtime.read_clean_memory &&
			    !ShaderDump::DsLightingCapture() && !DemonsPrelightTrace::Enabled();
		}
		bool source_changed = false;
		const bool astro_fan = WalkFan::t_prewalk != nullptr && AstroFanValidationEnabled();
		// KYTY_GPU_FAN: the front's walk job for this request (the recorder takes one per request,
		// in the front's order).
		std::shared_ptr<WalkFan::WalkJob> prewalk;
		auto prewalk_reason = WalkFan::Outcome::Count;
		if (auto* list = WalkFan::t_prewalk; list != nullptr) {
			prewalk = list->Next(prewalk_reason);
			if (prewalk && (entry == programs.end() || prewalk->entry != &entry->second ||
			                prewalk->stage != static_cast<uint32_t>(stage))) {
				prewalk_reason = WalkFan::Outcome::Mismatch;
				prewalk.reset();
			}
			if (!prewalk) WalkFan::Count(prewalk_reason);
		}
		if constexpr(std::is_same_v<InputInfo,ShaderVertexInputInfo>) {
			if(stage==ShaderType::Mesh && MeshPassesRejected(params,input_info)) {
				input_info.stage={};
				return {};
			}
		}
		if (entry != programs.end()) {
			auto& cached = entry->second;
			Permutation* permutation = nullptr;
			if (cached.call_source) {
				source_changed = cached.RefreshCallSource(runtime);
				if (!source_changed) permutation = cached.FindPermutation<true>(runtime, push_data_cursor);
			} else if (auto* list = WalkFan::t_prewalk;
			           !astro_fan && list != nullptr && prewalk_reason == WalkFan::Outcome::Rerequest &&
			           list->Walked(&cached)) {
				// KYTY_GPU_FAN: the same draw's re-request of an entry it already materialized.
				WalkFan::Count(WalkFan::Outcome::Reused);
				permutation = cached.MatchPermutation<false>(push_data_cursor);
			} else {
				if (prewalk && TakePrewalk(cached, *prewalk, runtime, astro_fan, params.hash)) {
					permutation = cached.MatchPermutation<false>(push_data_cursor);
				} else {
					permutation = cached.FindPermutation<false>(runtime, push_data_cursor);
				}
				if (auto* list = WalkFan::t_prewalk; list != nullptr) list->NoteWalked(&cached);
			}
			if (permutation != nullptr) {
				ReconcileDsMaterialScalars(entry->second.resource_plan, entry->second.resources);
				input_info.stage = {.program = &permutation->program, .resources = &entry->second.resources};
				permutation->program.bindings.AdvancePushData(push_data_cursor);
				return permutation->handle;
			}
		}

		auto options = MakeOptions(stage, params.hash, user_data, params.back_code, input_info, label);
		// Bind admission to the complete guest instruction stream and the
		// compiled variant, never a hash prefix or an observed data value.
		options.ds_canonical_period796 = stage==ShaderType::Compute &&
		    ExactSmallProducer::MatchesCode(params.hash,params.code) &&
		    DsCoherentSrtEnabled() && DemonsCausalMatrix::Mode()==DemonsCausalMatrix::Control &&
		    !ShaderDump::DsLightingCapture() && !DemonsPrelightTrace::Enabled();

		// Installs a compiled permutation for this draw; the GPU thread owns the entry.
		const auto install = [&](Permutation&& compiled) -> ShaderProgram {
			if constexpr(std::is_same_v<InputInfo,ShaderVertexInputInfo>) {
				const bool native_indirect = input_info.indirect.native_mesh &&
				    input_info.indirect.enabled && !input_info.mesh.emulated;
				const bool measured_astro = AstroIndirect::MeasuredNativeInstall(UfcPerf::AstroEnabled(),
				    stage==ShaderType::Mesh, native_indirect, params.hash);
				// CompilePermutation returns a valid VkShaderModule with id=0.
				// ShaderProgram::operator bool is deliberately for INSTALLED handles.
				// Fix the measured Astro witness first; leave other mesh modes
				// on their historical admission policy until validated separately.
				const bool refuse = AstroIndirect::RefuseBeforeInstall(measured_astro,
				    compiled.handle.module != nullptr, static_cast<bool>(compiled.handle));
				if(stage==ShaderType::Mesh && refuse && (input_info.mesh.passes>1u || native_indirect)) {
					std::unique_lock lock(programs_mutex);
					mesh_pass_refused.insert(lookup_key);
					if(measured_astro) Log::WriteToConsoleAndLog(fmt::format(
					    "[ASTRO_NATIVE_INSTALL] shader={:016x} accepted=0 module_present={} pre_id={}\n",
					    params.hash, compiled.handle.module != nullptr, compiled.handle.id));
					input_info.stage={};
					return {};
				}
				if(measured_astro) Log::WriteToConsoleAndLog(fmt::format(
				    "[ASTRO_NATIVE_INSTALL] shader={:016x} accepted=1 module_present={} pre_id={}\n",
				    params.hash, compiled.handle.module != nullptr, compiled.handle.id));
			}
			compiled.handle.id = ++next_shader_id;
			for (auto& replay: compiled.handle.material_coverage) {
				if (replay.module) replay.id = ++next_shader_id;
			}
			entry->second.permutations.push_back(std::move(compiled));
			const auto& permutation = entry->second.permutations.back();
			ReconcileDsMaterialScalars(entry->second.resource_plan, entry->second.resources);
			input_info.stage = {.program = &permutation.program, .resources = &entry->second.resources};
			permutation.program.bindings.AdvancePushData(push_data_cursor);
			LogShaderCounts();
			return permutation.handle;
		};

		DumpShaderOriginal(stage_name, options.shader_hash, params.code);
		// Blocking time on this thread: a synchronous translation, or the pickup of a worker's.
		std::optional<Common::PerfStats::ScopedStall> stall;
		// Sources that call other code are linked through guest memory on this thread (below).
		if (entry == programs.end() || !entry->second.call_source) {
			const bool async = allow_async && workers.Async();
			std::shared_ptr<TranslateJob> job;
			if (entry == programs.end()) {
				if (const auto pending = pending_programs.find(lookup_key); pending != pending_programs.end()) {
					job = pending->second;
					workers.Prioritize(job); // a disk cache warm-up job the game now needs
				}
			} else {
				job = entry->second.FindPendingCompile(push_data_cursor);
			}
			if (!job) {
				job = MakeJob(params, input_info, options, stage_name,
				              entry == programs.end() ? nullptr : &entry->second.specialization,
				              push_data_cursor);
				if (entry == programs.end()) {
					pending_programs.emplace(lookup_key, job);
				} else {
					entry->second.pending.push_back(job);
				}
				if (async) workers.Submit(job);
			}
			if (!async) {
				stall.emplace(Common::PerfStats::StallKind::ShaderTranslate, stage_name);
				workers.RunNow(job);
			}
			if (!job->Done()) {
				return {};
			}
			if (entry == programs.end()) {
				pending_programs.erase(lookup_key);
			} else {
				std::erase(entry->second.pending, job);
			}
			if (!job->needs_sync) {
				if (!stall) stall.emplace(Common::PerfStats::StallKind::ShaderTranslate, stage_name);
				if (job->compile) {
					auto compiled = std::move(*job->permutation);
					job->permutation.reset();
					return install(std::move(compiled));
				}
				RecordProgram(lookup_key, *job);
				{
					const std::unique_lock lock(programs_mutex); // the front's SubmitWalk lookups
					entry = programs.try_emplace(lookup_key, std::move(job->plan), nullptr).first;
				}
				{
					const Common::PerfStats::ScopedTranslatePhase phase(Common::PerfStats::TranslatePhase::Materialize);
					EXIT_IF(!ShaderRecompiler::IR::MaterializeResources(
					    entry->second.resource_plan, runtime, entry->second.resources,
					    entry->second.specialization));
				}
				return install(CompilePermutation(graphics, stage_name, job->options,
				                                  std::move(job->translated),
				                                  entry->second.specialization, push_data_cursor, {}));
			}
		}
		if (!stall) stall.emplace(Common::PerfStats::StallKind::ShaderTranslate, stage_name);
		ShaderRecompiler::ShaderSource source;
		ShaderRecompiler::TranslateResult translated;
		{
			const Common::PerfStats::ScopedTranslatePhase phase(Common::PerfStats::TranslatePhase::Translate);
			if (entry == programs.end()) source = ShaderRecompiler::PrepareShaderSource(params.code, options);
			auto* current = entry == programs.end() ? &source : entry->second.call_source.get();
			if (current != nullptr) {
				if (current->call) {
					if (entry == programs.end()) ShaderRecompiler::RefreshShaderSource(*current, runtime);
					translated = ShaderRecompiler::TranslateProgram(current->linked->decoded, options);
					translated.program.source_reads = current->reads;
				} else {
					translated = ShaderRecompiler::TranslateProgram(current->decoded, options);
				}
			} else {
				translated = ShaderRecompiler::TranslateProgram(params.code, options);
			}
		}
		if (entry == programs.end()) {
			auto retained = source.call ? std::make_unique<ShaderRecompiler::ShaderSource>(std::move(source)) : nullptr;
			ShaderRecompiler::IR::ResourcePlan plan;
			{
				const Common::PerfStats::ScopedTranslatePhase phase(Common::PerfStats::TranslatePhase::Plan);
				plan = ShaderRecompiler::IR::ExtractResourcePlan(translated.program);
			}
			{
				const std::unique_lock lock(programs_mutex); // the front's SubmitWalk lookups
				entry = programs.try_emplace(lookup_key, std::move(plan), std::move(retained)).first;
			}
			const Common::PerfStats::ScopedTranslatePhase phase(Common::PerfStats::TranslatePhase::Materialize);
			EXIT_IF(!ShaderRecompiler::IR::MaterializeResources(
			    entry->second.resource_plan, runtime, entry->second.resources,
			    entry->second.specialization));
		} else if (source_changed) {
			{
				const Common::PerfStats::ScopedTranslatePhase phase(Common::PerfStats::TranslatePhase::Plan);
				entry->second.resource_plan = ShaderRecompiler::IR::ExtractResourcePlan(translated.program);
			}
			if (const auto* permutation = entry->second.FindPermutation<true>(runtime, push_data_cursor)) {
				ReconcileDsMaterialScalars(entry->second.resource_plan, entry->second.resources);
				input_info.stage = {.program = &permutation->program, .resources = &entry->second.resources};
				permutation->program.bindings.AdvancePushData(push_data_cursor);
				return permutation->handle;
			}
		}
		return install(CompilePermutation(graphics, stage_name, options, std::move(translated),
		                                  entry->second.specialization, push_data_cursor,
		                                  entry->second.FunctionCode()));
	}

	// KYTY_GPU_FAN front: queues a walk of this request's program entry on the walk pool instead of
	// walking (the recorder takes the result in Get). Only reads the entry map, under a shared lock:
	// the recorder inserts with it held exclusively, and never erases while running. Entries whose
	// plan can change (call sources) and the memo walk on the recorder.
	template <typename InputInfo>
	void SubmitWalk(WalkFan::PrewalkList& sink, ShaderType stage, const ShaderParams& params,
	                const InputInfo& input_info) {
		const auto* context = WalkFan::Context();
		if (context == nullptr) {
			sink.Push(nullptr, WalkFan::Outcome::NoContext);
			return;
		}
		if (ShaderRecompiler::IR::ResourceMemo::Enabled()) {
			sink.Push(nullptr, WalkFan::Outcome::Memo);
			return;
		}
		thread_local ProgramKey key;
		key.stage           = stage;
		key.hash            = params.hash;
		key.user_data_count = params.user_data_count;
		key.code_size       = static_cast<uint32_t>(params.code.size());
		BuildStageStaticKey(input_info, key.static_state);
		const SourceEntry* entry = nullptr;
		{
			const Common::PerfStats::ScopedWait lookup(Common::PerfStats::Wait::GpuFanLookup);
			// fan_memo: request key -> entry without the shared lock (front thread only; full key
			// compared on a hit; misses are not remembered).
			thread_local WalkFan::LookupMemo<ProgramKey, const SourceEntry> memo;
			thread_local bool memo_was_on = false;
			const bool memo_on = WalkFan::MemoEnabled();
			if (memo_on != memo_was_on) {
				memo.Clear();
				memo_was_on = memo_on;
			}
			size_t memo_hash = 0;
			if (memo_on) {
				memo_hash = ProgramKeyHash {}(key) ^
				            static_cast<size_t>(XXH3_64bits(key.static_state.data(),
				                                            key.static_state.size() * sizeof(uint32_t)));
				entry = memo.Find(key, memo_hash);
			}
			if (entry == nullptr) {
				{
					const std::shared_lock lock(programs_mutex);
					if (const auto it = programs.find(key); it != programs.end()) entry = &it->second;
				}
				if (memo_on && entry != nullptr) memo.Insert(key, memo_hash, entry);
			}
		}
		if (entry == nullptr) {
			sink.Push(nullptr, WalkFan::Outcome::NoEntry);
			return;
		}
		if (entry->call_source) {
			sink.Push(nullptr, WalkFan::Outcome::CallSource);
			return;
		}
		auto job         = std::make_shared<WalkFan::WalkJob>();
		job->plan        = &entry->resource_plan;
		job->entry       = entry;
		job->stage       = static_cast<uint32_t>(stage);
		const auto words = std::span(params.user_data).first(params.user_data_count);
		job->user_data.assign(words.begin(), words.end());
		job->shader_base = params.Base();
		job->mapped      = Libs::LibKernel::Memory::IsMappedRange;
		if constexpr (std::is_same_v<InputInfo, ShaderComputeInputInfo>) {
			std::copy(std::begin(input_info.workgroup_counts), std::end(input_info.workgroup_counts),
			          job->workgroup_counts.begin());
			job->has_workgroup_counts  = true;
			job->indirect_args_address = input_info.indirect_args_address;
		}
		// One view per item (the recorder publishes between items, never during one).
		if (sink.view == nullptr) sink.view = WalkFan::Publisher().Current();
		job->view = sink.view;
		WalkFan::CountSubmitted();
		sink.PushPending(std::move(job)); // submitted with the item's other jobs (ScopedList)
	}

	// fan_shadow: what differs between the worker's walk (in `entry`) and this thread's (first 32).
	static void LogShadowMismatch(const WalkFan::WalkJob& job, bool walked,
	                              const ShaderRecompiler::IR::ResourceSnapshot&       mine,
	                              const ShaderRecompiler::IR::ResourceSpecialization& mine_spec,
	                              const SourceEntry&                                  entry) {
		static std::atomic<uint32_t> logged {0};
		if (logged.fetch_add(1) >= 32) return;
		const auto& theirs = entry.resources;
		std::string diff;
		const auto first_diff = [&](const char* name, const auto& a, const auto& b) {
			if (a == b) return;
			size_t i = 0;
			while (i < a.size() && i < b.size() && a[i] == b[i]) i++;
			diff += fmt::format(" {}[{}/{}vs{}]", name, i, a.size(), b.size());
		};
		first_diff("buffers", theirs.buffers, mine.buffers);
		first_diff("images", theirs.images, mine.images);
		first_diff("samplers", theirs.samplers, mine.samplers);
		first_diff("flat", theirs.flattened_srt, mine.flattened_srt);
		for (size_t i = 0; i < theirs.flattened_srt.size() && i < mine.flattened_srt.size(); i++) {
			if (theirs.flattened_srt[i] != mine.flattened_srt[i]) {
				diff += fmt::format(" flat{}=0x{:08x}/0x{:08x}", i, theirs.flattened_srt[i], mine.flattened_srt[i]);
				break;
			}
		}
		for (size_t i = 0; i < theirs.buffers.size() && i < mine.buffers.size(); i++) {
			if (!(theirs.buffers[i] == mine.buffers[i])) {
				diff += fmt::format(" buf{}=0x{:08x}{:08x}/0x{:08x}{:08x}", i, theirs.buffers[i].dwords[1],
				                    theirs.buffers[i].dwords[0], mine.buffers[i].dwords[1], mine.buffers[i].dwords[0]);
				break;
			}
		}
		first_diff("user", theirs.user_data, mine.user_data);
		first_diff("spec_reads", theirs.specialization_reads, mine.specialization_reads);
		if (!(theirs.uniform_fill == mine.uniform_fill)) diff += " uniform_fill";
		if (!(entry.specialization == mine_spec)) diff += " specialization";
		uint64_t read_bytes = 0;
		for (const auto& range: job.reads.ranges) read_bytes += range.end - range.begin;
		LOGF("[fan-shadow] stage=%u gt_walk=%s view_gen=%" PRIu64 " reads=%zu (%" PRIu64
		     " B, %u calls)%s\n",
		     job.stage, walked ? "ok" : "FAILED", job.view_generation, job.reads.ranges.size(),
		     read_bytes, job.reads.reads, diff.c_str());
	}

	// KYTY_GPU_FAN recorder: waits for (or runs) the front's walk of this request and, when the
	// pickup rule accepts it, moves its result into the entry. False: walk here as before.
	bool TakePrewalk(SourceEntry& entry, WalkFan::WalkJob& job,
	                 const ShaderRecompiler::IR::SrtRuntime& runtime,
	                 bool astro, uint64_t shader_hash) {
        if (astro && !AstroFanValidation::SameInputs(job, runtime)) {
            static thread_local uint64_t input_refused=0;
            const auto n=++input_refused;
            if(n<=16 || (n&(n-1))==0) {
                std::string words;
                for (size_t i=0;i<job.user_data.size();++i)
                    words+=fmt::format(" {:08x}",job.user_data[i]);
                std::string actual;
                for(auto value:runtime.user_data) actual+=fmt::format(" {:08x}",value);
                PipelineCacheLog("[ASTRO_FAN_INPUT] refusal={} shader={:016x} stage={} worker_base=0x{:x} serial_base=0x{:x} worker_indirect=0x{:x} serial_indirect=0x{:x} worker_sgprs=[{}] serial_sgprs=[{}] worker_groups={}/{}/{} serial_groups_count={}",
                    n,shader_hash,job.stage,job.shader_base,runtime.shader_base,
                    job.indirect_args_address,runtime.indirect_args_address,words,actual,
                    job.workgroup_counts[0],job.workgroup_counts[1],job.workgroup_counts[2],runtime.workgroup_counts.size());
            }
            WalkFan::Count(WalkFan::Outcome::Mismatch);
            return false;
        }
		const auto& context = *WalkFan::Context();
		bool        taken   = false;
		{
			const Common::PerfStats::ScopedWait wait(Common::PerfStats::Wait::GpuFanWait);
			taken = job.TakeOrWait(context);
		}
		if (taken) {
			WalkFan::CountStolen();
		} else {
			Common::PerfStats::AddWait(Common::PerfStats::Wait::GpuFanWorker, job.walk_ns);
		}
		const auto outcome = WalkFan::Accept(job, context);
		WalkFan::Count(outcome);
		if (outcome != WalkFan::Outcome::Accepted) {
			return false;
		}
        if (astro) {
            // The worker reads a fault-free backing alias before this invocation.
            // A GPU-write journal alone is not a byte-for-byte authority proof.
            // Materialize on the recorder with the actual invocation's runtime;
            // never publish a speculative result if the reference is unavailable.
            ShaderRecompiler::IR::ResourceSnapshot reference;
            ShaderRecompiler::IR::ResourceSpecialization reference_spec;
            const bool walked=ShaderRecompiler::IR::MaterializeResources(
                entry.resource_plan,runtime,reference,reference_spec);
            static thread_local uint64_t checked=0,matched=0,diverged=0,unavailable=0;
            const auto n=++checked;
            if(!walked) {
                const auto missing=++unavailable;
                if(missing<=16 || (missing&(missing-1))==0)
                    PipelineCacheLog("[ASTRO_FAN_REFERENCE] unavailable={} checked={} shader={:016x} stage={} generation={}",missing,n,shader_hash,job.stage,job.view_generation);
                return false;
            }
            const auto mask=AstroFanValidation::Differences(
                job.resources,job.specialization,reference,reference_spec);
            if(mask) {
                const auto mismatches=++diverged;
                WalkFan::CountShadowMismatch();
                if(mismatches<=32 || (mismatches&(mismatches-1))==0) {
                    std::string detail;
                    const auto descriptor_diff=[&](const char* kind,const auto& a,const auto& b) {
                        if(a==b)return;
                        size_t i=0;
                        while(i<a.size()&&i<b.size()&&a[i]==b[i])++i;
                        detail+=fmt::format(" {}[{}] counts={}/{}",kind,i,a.size(),b.size());
                        if(i<a.size()) {
                            detail+=fmt::format(" worker_count={}",a[i].dword_count);
                            for(auto v:a[i].dwords)detail+=fmt::format(" {:08x}",v);
                        }
                        if(i<b.size()) {
                            detail+=fmt::format(" serial_count={}",b[i].dword_count);
                            for(auto v:b[i].dwords)detail+=fmt::format(" {:08x}",v);
                        }
                    };
                    descriptor_diff("image",job.resources.images,reference.images);
                    descriptor_diff("buffer",job.resources.buffers,reference.buffers);
                    descriptor_diff("sampler",job.resources.samplers,reference.samplers);
                    const auto& a=job.resources.flattened_srt;
                    const auto& b=reference.flattened_srt;
                    if(a!=b) {
                        size_t i=0;
                        while(i<a.size()&&i<b.size()&&a[i]==b[i])++i;
                        detail+=fmt::format(" flat[{}] counts={}/{} worker=0x{:08x} serial=0x{:08x}",i,a.size(),b.size(),i<a.size()?a[i]:0u,i<b.size()?b[i]:0u);
                    }
                    PipelineCacheLog("[ASTRO_FAN_DIVERGENCE] count={} checked={} shader={:016x} stage={} generation={} mask=0x{:x} shader_base=0x{:x}{}",mismatches,n,shader_hash,job.stage,job.view_generation,mask,runtime.shader_base,detail);
                }
            } else ++matched;
            if(n<=8 || (n&(n-1))==0)
                PipelineCacheLog("[ASTRO_FAN_REFERENCE] checked={} match={} divergence={} unavailable={} shader={:016x} stage={} generation={} serial_published=1",n,matched,diverged,unavailable,shader_hash,job.stage,job.view_generation);
            entry.memo.InvalidateOutput();
            std::swap(entry.resources,reference);
            std::swap(entry.specialization,reference_spec);
            return true;
        }
		entry.memo.InvalidateOutput();
		std::swap(entry.resources, job.resources);
		std::swap(entry.specialization, job.specialization);
		if (WalkFan::Shadow()) {
			// fan_shadow: walk here as well; on a difference keep this thread's result.
			ShaderRecompiler::IR::ResourceSnapshot       resources;
			ShaderRecompiler::IR::ResourceSpecialization specialization;
			const bool walked = ShaderRecompiler::IR::MaterializeResources(entry.resource_plan, runtime,
			                                                               resources, specialization);
			if (!walked || !WalkFan::SameResult(resources, specialization, entry.resources,
			                                    entry.specialization)) {
				WalkFan::CountShadowMismatch();
				LogShadowMismatch(job, walked, resources, specialization, entry);
				if (walked) {
					std::swap(entry.resources, resources);
					std::swap(entry.specialization, specialization);
				}
			}
		}
		return true;
	}

	ProgramCache(GraphicContext& graphics, ShaderWorkerPool& workers)
	    : graphics(graphics), workers(workers),
	      device_quirks(ResolveShaderDeviceQuirks(graphics.physical_device)),
	      fast_paths(ResolveShaderFastPaths(graphics)) {
		lookup_key.static_state.reserve(MaxStaticKeyWords);
	}
	~ProgramCache() {
		// Walk jobs whose item was never recorded may still run on the walk pool: they read our plans.
		WalkFan::Pool().Quiesce();
		// The pool is stopped before this runs; jobs that never got installed release their own
		// modules.
		pending_programs.clear();
		for (auto& [key, entry]: programs) {
			(void)key;
			entry.pending.clear();
			for (const auto& permutation: entry.permutations) {
				graphics.device.destroyShaderModule(permutation.handle.module, nullptr);
				for (const auto& replay: permutation.handle.material_coverage) {
					if (replay.module) graphics.device.destroyShaderModule(replay.module, nullptr);
				}
			}
		}
	}

	// --shader-disk-cache: appends each newly translated source; WarmUp replays the file.
	void OpenDiskCache(const std::string& title_id) {
		if (!workers.Async()) {
			PipelineCacheLog("Shader disk cache: disabled (needs --async-shaders workers)");
			return;
		}
		disk_cache = ShaderDiskCache::Open(std::filesystem::path("_ShaderCache") / (title_id + ".bin"),
		                                   OptionsSignature());
		if (!disk_cache) {
			return;
		}
		auto loaded = disk_cache->TakeLoaded();
		std::vector<std::shared_ptr<ShaderWorkerPool::Job>> warm_up;
		warm_up.reserve(loaded.size());
		for (auto& record: loaded) {
			std::visit([&](auto& input) { QueueWarmUp(record, input, warm_up); }, record.input);
		}
		PipelineCacheLog("Shader disk cache: warming up {} of {} programs on background workers",
		                 warm_up.size(), loaded.size());
		workers.SubmitBackground(std::move(warm_up));
	}

	// Everything besides the program inputs that changes translation output. A change starts the
	// cache over (replayed jobs use the current options anyway; this keeps the file honest).
	uint64_t OptionsSignature() const {
		ShaderVertexInputInfo dummy {};
		const auto  options = MakeOptions(ShaderType::Vertex, 0, {}, {}, dummy, "");
		const auto& f       = options.device_features;
		const auto  text    = fmt::format(
            "{} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} m8={} q={} ubo={}/{} f16={} quad={} bvh={} packed={} dropc={} selfold={} vsexec={} deadlane={} alias={} ubocs={} lanebc={}/{}/{}/{} fls={} bvhopt={}", f.fragment_shader_barycentric,
            f.geometry_varying_locations, f.shader_float64, f.shader_shared_int64_atomics,
            f.signed_zero_inf_nan_preserve_f32, f.subgroup_vertex, f.subgroup_tessellation,
            f.subgroup_fragment, f.subgroup_vote, f.subgroup_arithmetic,
            f.storage_image_array_non_uniform_indexing, f.mesh_shader, f.native_float_min_max,
            f.robust_buffer_loads, f.lane_exec_branches, f.wqm_entry_lane_fold, f.wave_slices, f.render_scale,
            f.render_scale_keep_fragcoord, f.render_scale_keep_texels, options.maintenance8_enabled,
            options.device_quirks.branchless_bounds_checks, f.uniform_constant_buffer_bytes,
            f.uniform_buffers_per_stage, f.native_float16, f.subgroup_quad_dpp, f.bvh_vector_loads, f.packed_varying_locations, f.drop_carried_vertex_data, f.fold_same_condition_selects, f.vs_live_vertex_exec, f.dead_lane_fold, f.single_mode_alias_slots, fast_paths.uniform_constants_compute_only,
            f.constant_lane_broadcast, f.subgroup_size_min,
            f.compute_required_subgroup_min, f.compute_required_subgroup_max,
            f.first_lane_value_sets, f.bvh_emulation) + fmt::format(" ftz32={} pslive={} rswz={} fud={}", f.ftz32_ops, f.pixel_live_election, f.relative_swizzle, f.fold_user_depth) +
            fmt::format(" ssbo_chunk={} clock_ps={} loopguard={}/{} bindless_images={}", f.storage_buffer_chunk_bytes, f.device_clock_period_ps,
                        LoopGuard::Spec() != nullptr ? LoopGuard::Spec() : "",
                        LoopGuard::Limit(), options.bindless_images) +
            fmt::format(" lodclamp_v2={} ds_pc_dpp={} mesh_merge_ubo={} {}", f.shader_resource_min_lod, DemonsPcDppPolicy::Enabled(), ShaderRecompiler::IR::MeshMergeUniformAsStorage(),
                DsCoherentSrtEnabled()?"canonical180_796_v2":"canonical796_v1");
		return XXH3_64bits(text.data(), text.size()) ^ (f.invariant_position ? 0xca029dfb62ec438aull : 0);
	}

	template <typename InputInfo>
	void QueueWarmUp(const ShaderDiskCache::Record& record, InputInfo& input_info,
	                 std::vector<std::shared_ptr<ShaderWorkerPool::Job>>& out) {
		ProgramKey key;
		key.stage           = record.stage;
		key.hash            = record.hash;
		key.user_data_count = record.user_data_count;
		key.code_size       = static_cast<uint32_t>(record.code.size());
		BuildStageStaticKey(input_info, key.static_state);
		if (!recorded.insert(key).second) {
			return; // duplicate record
		}
		ShaderParams params;
		params.code            = record.code;
		params.back_code       = record.back_code;
		params.user_data       = record.user_data;
		params.user_data_count = record.user_data_count;
		params.hash            = record.hash;
		const auto [label, stage_name] = StageLabels(record.stage);
		const auto user_data = std::span<const uint32_t>(params.user_data).first(params.user_data_count);
		auto options =
		    MakeOptions(record.stage, record.hash, user_data, params.back_code, input_info, label);
		options.ds_canonical_period796 = record.stage==ShaderType::Compute &&
		    ExactSmallProducer::MatchesCode(params.hash,params.code) &&
		    DsCoherentSrtEnabled() && DemonsCausalMatrix::Mode()==DemonsCausalMatrix::Control &&
		    !ShaderDump::DsLightingCapture() && !DemonsPrelightTrace::Enabled();
		auto job = MakeJob(params, input_info, options, stage_name, nullptr, 0);
		pending_programs.emplace(std::move(key), job);
		out.push_back(std::move(job));
	}

	// The inputs of a source translated for the first time, for the next run's warm-up.
	void RecordProgram(const ProgramKey& key, const TranslateJob& job) {
		if (!disk_cache || !recorded.insert(key).second) {
			return;
		}
		ShaderDiskCache::Record record;
		record.stage           = key.stage;
		record.hash            = key.hash;
		record.user_data_count = key.user_data_count;
		std::copy(job.user_data.begin(), job.user_data.end(), record.user_data.begin());
		record.code      = job.code;
		record.back_code = job.back_code;
		if (key.stage == ShaderType::Pixel) {
			record.input = job.pixel_input;
		} else if (key.stage == ShaderType::Compute) {
			record.input = job.compute_input;
		} else {
			record.input = job.vertex_input;
		}
		disk_cache->Append(record);
	}

	std::unique_ptr<ShaderDiskCache>                            disk_cache;
	std::unordered_set<ProgramKey, ProgramKeyHash>              recorded;
	std::unordered_set<ProgramKey, ProgramKeyHash>              mesh_pass_refused;
	std::unordered_map<ProgramKey, SourceEntry, ProgramKeyHash> programs;
	// KYTY_GPU_FAN: the front looks entries up (shared) while the recorder inserts (exclusive).
	mutable std::shared_mutex                                   programs_mutex;
	// Translations of sources without an entry yet, by the key they will get.
	std::unordered_map<ProgramKey, std::shared_ptr<TranslateJob>, ProgramKeyHash> pending_programs;
	ProgramKey                                                  lookup_key;
	GraphicContext&                                             graphics;
	ShaderWorkerPool&                                           workers;
	ShaderDeviceQuirks                                          device_quirks;
	ShaderFastPaths                                             fast_paths;
	uint64_t                                                    next_shader_id = 0;
};


namespace {

uint32_t ShaderWorkerThreads() {
	if (!Config::AsyncShadersEnabled()) {
		return 0;
	}
	const auto configured = Config::GetShaderThreads();
	return configured != 0 ? configured
	                       : ShaderWorkerPool::DefaultThreadCount(std::thread::hardware_concurrency());
}

} // namespace

// One pipeline creation (vkCreate*Pipelines and the layouts it needs) from copies of the state
// it reads. The stage runtimes inside vertex_info/pixel_info point at installed permutations and
// entries of the ProgramCache, which never move or disappear while the cache lives.
struct PipelineCache::PipelineJob: ShaderWorkerPool::Job {
	GraphicContext*   graphics     = nullptr;
	vk::PipelineCache driver_cache = nullptr;
	bool              compute      = false;
	// Graphics.
	PipelineRenderingState               rendering;
	PipelineVertexInputState             vertex_input;
	std::array<ShaderVertexInputInfo, 3> vertex_info {};
	uint32_t                             vertex_count = 0;
	std::optional<ShaderPixelInputInfo>  pixel_info;
	GraphicsPrograms                     programs;
	PipelineStaticParameters             static_params;
	// Compute (also the compute half of an emulated mesh draw).
	const ShaderRecompiler::IR::CompiledShaderInfo* program = nullptr;
	vk::ShaderModule                                module  = nullptr;
	// Result, valid once Done(); taken by the GPU thread at install.
	std::unique_ptr<Pipeline> result;
	vk::Result allocation_result = vk::Result::eSuccess;

	void ReleasePipeline() {
		if (result) {
			graphics->device.destroyPipeline(result->pipeline, nullptr);
			graphics->device.destroyPipelineLayout(result->pipeline_layout, nullptr);
			graphics->device.destroyDescriptorSetLayout(result->descriptor_set_layout, nullptr);
			result.reset();
		}
	}
	~PipelineJob() override { ReleasePipeline(); }

	void Run() override {
		auto pipeline = std::make_unique<Pipeline>();
		if (compute) {
			CreatePipelineInternal(*graphics, *pipeline, *program, module, driver_cache);
		} else {
			allocation_result = CreatePipelineInternal(*graphics, *pipeline, rendering, vertex_input,
			                       std::span<const ShaderVertexInputInfo>(vertex_info.data(), vertex_count),
			                       pixel_info ? &*pixel_info : nullptr, programs, static_params,
			                       driver_cache);
		}
		result = std::move(pipeline);
	}
};

template <typename Key, typename Hash, typename MakeJob>
PipelineCache::Pipeline* PipelineCache::PollPipeline(
    std::unordered_map<Key, std::unique_ptr<Pipeline>, Hash>&   installed,
    std::unordered_map<Key, std::shared_ptr<PipelineJob>, Hash>& pending, const Key& key,
    MakeJob&& make_job, bool blocking, CommandScheduler* recovery_scheduler, bool optional_probe) {
	if (const auto found = installed.find(key); found != installed.end()) {
		found->second->last_used = ++m_pipeline_use_clock;
		return found->second.get();
	}
	auto                         pending_it = pending.find(key);
	std::shared_ptr<PipelineJob> job;
	if (pending_it != pending.end()) {
		job = pending_it->second;
	} else {
		job        = make_job();
		pending_it = pending.emplace(key, job).first;
		if (m_workers->Async() && !blocking) {
			m_workers->Submit(job);
		}
	}
	if (blocking || !m_workers->Async()) {
		m_workers->RunNow(job);
	}
	if (!job->Done()) {
		return nullptr;
	}
	pending.erase(pending_it);
	if (optional_probe && (job->allocation_result != vk::Result::eSuccess || !job->result ||
	                       !job->result->pipeline || !job->result->pipeline_layout)) return nullptr;
	if (recovery_scheduler != nullptr) {
		const auto initial = static_cast<int32_t>(job->allocation_result);
		const auto result = RecoverPipelineAllocation(initial,
		    [&] { job->ReleasePipeline(); job.reset(); },
		    [&] {
			// Pending jobs carry copies of m_driver_cache. Complete every user
			// before reclaiming that optional cache, including compute jobs.
			for (auto& [pending_key, pending_job]: m_pending_graphics) {
				(void)pending_key;
				m_workers->RunNow(pending_job);
			}
			for (auto& [pending_key, pending_job]: m_pending_compute) {
				(void)pending_key;
				m_workers->RunNow(pending_job);
			}
			recovery_scheduler->Finish();
		},
		    [&] { ReclaimGraphicsPipelines(); },
		    [&] {
			job = make_job();
			// A retry must not grow the driver's optional compilation cache.
			job->driver_cache = nullptr;
			m_workers->RunNow(job);
			return static_cast<int32_t>(job->allocation_result);
		});
		if (result != static_cast<int32_t>(vk::Result::eSuccess)) {
			EXIT("GT graphics pipeline allocation failed after one GPU-drained recovery: %s\n",
			     vk::to_string(static_cast<vk::Result>(result)).c_str());
		}
	}
	EXIT_NOT_IMPLEMENTED(!job->result || job->result->pipeline == nullptr ||
	                     job->result->pipeline_layout == nullptr);
	job->result->last_used = ++m_pipeline_use_clock;
	auto [iter, inserted] = installed.emplace(key, std::move(job->result));
	EXIT_IF(!inserted);
	CheckpointDriverCache();
	return iter->second.get();
}

bool PipelineCache::ReleaseDriverCacheForImageOom(CommandScheduler& scheduler) {
	(void)scheduler;
	if (m_driver_cache == nullptr) return false;
	// This code is called on the guest-GPU processing thread. Running outstanding
	// shader jobs synchronously and waiting for the Vulkan GPU here can starve
	// every other guest queue (Wolverine: 108 queued, zero flips for minutes).
	// VkPipelineCache itself is a *host compile cache*: in-flight GPU draws
	// reference installed VkPipelines, not this cache handle.
	if (!m_pending_graphics.empty() || !m_pending_compute.empty() ||
	    m_flush_active.load(std::memory_order_acquire)) {
		static std::atomic<uint32_t> deferred {0};
		if (deferred.fetch_add(1, std::memory_order_relaxed) < 8) {
			PipelineCacheLog("Wolverine driver-cache reclaim deferred: async graphics={} "
			                 "compute={} checkpoint_active={}",
			                 m_pending_graphics.size(), m_pending_compute.size(),
			                 m_flush_active.load() ? 1 : 0);
		}
		return false;
	}
	// A finished snapshot may still own a joinable std::thread, but joining it
	// cannot wait on GPU work because m_flush_active is false.
	if (m_flush_thread.joinable()) m_flush_thread.join();
	const auto before = m_graphics.GetLiveDeviceMemory();
	m_graphics.device.destroyPipelineCache(m_driver_cache, nullptr);
	m_driver_cache = nullptr;
	m_driver_cache_dirty = false;
	const auto after = m_graphics.GetLiveDeviceMemory();
	PipelineCacheLog("Wolverine VkPipelineCache OOM recovery: before={} MiB after={} MiB "
	                 "freed={} MiB; retained {} graphics and {} compute pipelines",
	                 before >> 20u, after >> 20u,
	                 (before > after ? before - after : 0) >> 20u,
	                 m_graphics_pipelines.size(), m_compute_pipelines.size());
	return true;
}

void PipelineCache::ReclaimGraphicsPipelines() {
	// Called only after Finish(): no submitted or open GPU command retains these
	// handles. Workers read shader permutations, not installed Pipeline objects.
	// Keep the newest half (at most 128), so frequently reused states survive.
	const auto keep = std::min<size_t>(128, m_graphics_pipelines.size() / 2);
	const auto count = m_graphics_pipelines.size() - keep;
	// Do not allocate a sorting buffer while handling an allocation failure.
	while (m_graphics_pipelines.size() > keep) {
		auto oldest = m_graphics_pipelines.begin();
		for (auto it = m_graphics_pipelines.begin(); it != m_graphics_pipelines.end(); ++it)
			if (it->second->last_used < oldest->second->last_used) oldest = it;
		const auto& pipeline = *oldest->second;
		m_graphics.device.destroyPipeline(pipeline.pipeline, nullptr);
		m_graphics.device.destroyPipelineLayout(pipeline.pipeline_layout, nullptr);
		m_graphics.device.destroyDescriptorSetLayout(pipeline.descriptor_set_layout, nullptr);
		m_graphics_pipelines.erase(oldest);
	}
	// Turnip's VkPipelineCache can retain compiled shader references after
	// vkDestroyPipeline. All pipeline jobs using this handle were drained above;
	// drop it too, or retirement may leave those allocations resident. Existing
	// retained pipelines own their shader references and remain valid.
	if (m_driver_cache != nullptr) {
		m_graphics.device.destroyPipelineCache(m_driver_cache, nullptr);
		m_driver_cache = nullptr;
		m_driver_cache_dirty = false;
	}
	PipelineCacheLog("GT pipeline OOM recovery: retired {} graphics pipelines, kept {}; retry once without driver cache",
	                 count, keep);
}

PipelineCache::PipelineCache(GraphicContext& graphics)
    : m_graphics(graphics), m_workers(std::make_unique<ShaderWorkerPool>(ShaderWorkerThreads())),
      m_program_cache(std::make_unique<ProgramCache>(graphics, *m_workers)),
      m_next_driver_cache_save(std::chrono::steady_clock::now() + DriverCacheSaveInterval) {
	EXIT_NOT_IMPLEMENTED(!Common::Thread::IsMainThread());
#if defined(__ANDROID__)
	m_graphics_readiness = AstroGraphics::ForTitle(PipelineCacheTitleId(), true);
#endif
	PipelineCacheLog("Shader workers: {} ({})", m_workers->ThreadCount(),
	                 m_workers->Async() ? (m_graphics_readiness.complete
	                     ? "background workers; required graphics complete before drawing"
	                     : "async shaders: draws skip pipelines that are not ready")
	                                    : "synchronous");
	if (m_graphics_readiness.complete) {
		PipelineCacheLog("[ASTRO_GRAPHICS_POLICY] program_drop=0 graphics_pipeline_drop=0 mesh_pipeline_drop=0 cache_preserved=1");
	}
	InitializeDriverCache();
#if defined(__ANDROID__)
	m_gt_no_live_cache_checkpoint = PipelineCacheTitleId() == "PPSA24156";
	if (m_gt_no_live_cache_checkpoint) {
		PipelineCacheLog("GT Vulkan driver cache: disable repeated live checkpoints; "
		                 "save only after shader workers stop on clean exit");
	}
#endif
	if (Config::ShaderDiskCacheEnabled()) {
		if (const auto title_id = PipelineCacheTitleId(); !title_id.empty()) {
			m_program_cache->OpenDiskCache(title_id);
		}
	}
}

PipelineCache::~PipelineCache() {
	// Stop the workers first: a job still running owns Vulkan objects it must finish creating,
	// and the pending maps below release the ones nobody installed.
	m_workers.reset();
	m_pending_graphics.clear();
	m_pending_compute.clear();
	Save();
	auto destroy = [this](const auto& pipelines) {
		for (const auto& [key, pipeline]: pipelines) {
			(void)key;
			m_graphics.device.destroyPipeline(pipeline->pipeline, nullptr);
			m_graphics.device.destroyPipelineLayout(pipeline->pipeline_layout, nullptr);
			m_graphics.device.destroyDescriptorSetLayout(pipeline->descriptor_set_layout, nullptr);
		}
	};
	destroy(m_graphics_pipelines);
	destroy(m_compute_pipelines);
	m_program_cache.reset();
	if (m_driver_cache != nullptr) {
		m_graphics.device.destroyPipelineCache(m_driver_cache, nullptr);
	}
}

void PipelineCache::InitializeDriverCache() {
	const auto title_id = PipelineCacheTitleId();
	if (title_id.empty()) {
		return;
	}
	if (KYTY_BUILD != KYTY_BUILD_RELEASE) {
		PipelineCacheLog("Vulkan pipeline cache: disabled (non-Release build)");
		return;
	}
	// One file per driver build: a cache written by another driver (the system driver vs an
	// imported Turnip) fails the signature check, and alternating drivers would otherwise discard
	// each other's cache on every launch and recompile every pipeline (seconds each on mobile).
	const auto& device_properties = m_graphics.GetPhysicalDeviceProperties();
	const auto& binary_identity = VulkanDriver::DriverCacheIdentity();
	const auto binary_hash = XXH3_64bits(binary_identity.data(), binary_identity.size());
	m_driver_cache_path = std::filesystem::path("_PipelineCache") /
	                      fmt::format("{}-{:08x}-{:08x}-{:016x}.bin", title_id,
	                                  device_properties.deviceID,
	                                  device_properties.driverVersion, binary_hash);
	const auto path         = Common::PathToString(m_driver_cache_path);
	const bool cache_exists = Common::File::IsFileExisting(m_driver_cache_path);
	if (cache_exists) {
		PipelineCacheLog("Vulkan pipeline cache: loading {}", path);
	} else {
		PipelineCacheLog("Vulkan pipeline cache: initializing {}", path);
	}
	std::vector<uint8_t> initial_data;
	if (cache_exists) {
		Common::File file(m_driver_cache_path, Common::File::Mode::Read);
		const auto   file_size = file.IsInvalid() ? 0 : file.Size();
		const auto   signature = DriverCacheSignature(m_graphics.GetPhysicalDeviceProperties());
		if (file_size >= signature.size() + sizeof(uint64_t) &&
		    file_size <= std::numeric_limits<uint32_t>::max()) {
			std::string cached_signature(signature.size(), '\0');
			uint64_t    payload_hash = 0;
			initial_data.resize(file_size - signature.size() - sizeof(payload_hash));
			uint32_t signature_read = 0;
			uint32_t hash_read      = 0;
			uint32_t payload_read   = 0;
			file.Read(cached_signature.data(), static_cast<uint32_t>(cached_signature.size()),
			          &signature_read);
			file.Read(&payload_hash, sizeof(payload_hash), &hash_read);
			file.Read(initial_data.data(), static_cast<uint32_t>(initial_data.size()),
			          &payload_read);
			file.Close();
			if (signature_read != cached_signature.size() || hash_read != sizeof(payload_hash) ||
			    payload_read != initial_data.size() || cached_signature != signature ||
			    XXH3_64bits(initial_data.data(), initial_data.size()) != payload_hash) {
				initial_data.clear();
				PipelineCacheLog(
				    "Vulkan pipeline cache: invalidating {} (driver or data mismatch)",
				    path);
			}
		} else {
			file.Close();
			PipelineCacheLog("Vulkan pipeline cache: invalidating {} (invalid file size)", path);
		}
	}

	vk::PipelineCacheCreateInfo create {};
	create.initialDataSize = initial_data.size();
	create.pInitialData    = initial_data.empty() ? nullptr : initial_data.data();
	auto result = m_graphics.device.createPipelineCache(&create, nullptr, &m_driver_cache);
	if (result != vk::Result::eSuccess && !initial_data.empty()) {
		PipelineCacheLog("Vulkan pipeline cache: driver rejected {} ({}); starting empty", path,
		                 vk::to_string(result));
		initial_data.clear();
		create.initialDataSize = 0;
		create.pInitialData    = nullptr;
		result = m_graphics.device.createPipelineCache(&create, nullptr, &m_driver_cache);
	}
	if (result != vk::Result::eSuccess) {
		PipelineCacheLog("Vulkan pipeline cache: disabled ({})", vk::to_string(result));
		m_driver_cache = nullptr;
		return;
	}
	if (!initial_data.empty()) {
		// createPipelineCache accepted the validated on-disk snapshot.
		// A later byte-identical checkpoint must not rewrite this file.
		m_last_driver_cache_hash = XXH3_64bits(initial_data.data(), initial_data.size());
		m_last_driver_cache_size = initial_data.size();
		m_last_driver_cache_valid = true;
		PipelineCacheLog("Vulkan pipeline cache: loaded {} bytes from {}", initial_data.size(),
		                 path);
	} else {
		PipelineCacheLog("Vulkan pipeline cache: initialized empty");
	}
}

void PipelineCache::CheckpointDriverCache() {
	if (m_driver_cache == nullptr) {
		return;
	}
	m_driver_cache_dirty = true;
	// The Android app's SIGKILL reports contain repeated 72-MB driver cache
	// snapshots (several byte-identical) throughout guest boot. The snapshot
	// itself is not a proof of SIGKILL origin, but this removes avoidable
	// vkGetPipelineCacheData / file I/O while shaders and pipelines are live.
	// Keep the cache loaded for reuse; a normal exit still calls Save().
	if (m_gt_no_live_cache_checkpoint) {
		return;
	}
	if (std::chrono::steady_clock::now() < m_next_driver_cache_save) {
		return;
	}
#if defined(__ANDROID__)
	// Android ends apps without running destructors, so new pipelines are written out in the
	// background, at most once per DriverCacheSaveInterval, instead of only at shutdown.
	if (m_flush_thread.joinable()) {
		// A driver cache snapshot can take seconds on mobile storage. A guest
		// GPU dispatch must not block behind ongoing checkpoint file I/O.
		if (m_flush_active.load(std::memory_order_acquire)) return;
		m_flush_thread.join();
	}
	m_next_driver_cache_save = std::chrono::steady_clock::now() + DriverCacheSaveInterval;
	m_driver_cache_dirty     = false;
	m_flush_active.store(true, std::memory_order_release);
	m_flush_thread = std::thread([this] {
		(void)WriteDriverCacheFile();
		m_flush_active.store(false, std::memory_order_release);
	});
#else
	Save();
#endif
}

void PipelineCache::Save() {
	if (m_flush_thread.joinable()) {
		m_flush_thread.join();
	}
	if (m_driver_cache == nullptr || !m_driver_cache_dirty) {
		return;
	}
	m_next_driver_cache_save = std::chrono::steady_clock::now() + DriverCacheSaveInterval;
	if (WriteDriverCacheFile()) {
		m_driver_cache_dirty = false;
	}
}

// Serializes the driver cache to disk without releasing it. vkGetPipelineCacheData does not need
// external synchronization against pipeline creation, so this may run on a worker thread.
bool PipelineCache::WriteDriverCacheFile() const {
	if (m_driver_cache == nullptr) {
		return false;
	}
	size_t               size = 0;
	vk::Result           result;
	std::vector<uint8_t> payload;
	for (uint32_t attempt = 0; attempt < 3; attempt++) {
		size   = 0;
		result = m_graphics.device.getPipelineCacheData(m_driver_cache, &size, nullptr);
		if (result != vk::Result::eSuccess || size == 0 ||
		    size > std::numeric_limits<uint32_t>::max()) {
			break;
		}
		payload.resize(size);
		result = m_graphics.device.getPipelineCacheData(m_driver_cache, &size, payload.data());
		if (result != vk::Result::eIncomplete) {
			break;
		}
	}
	if (result != vk::Result::eSuccess || size == 0 ||
	    size > std::numeric_limits<uint32_t>::max()) {
		PipelineCacheLog("Vulkan pipeline cache: save failed ({}, {} bytes)",
		                 vk::to_string(result), size);
		return false;
	}
	payload.resize(size);
	auto       prefix       = DriverCacheSignature(m_graphics.GetPhysicalDeviceProperties());
	const auto payload_hash = XXH3_64bits(payload.data(), payload.size());
	if (m_last_driver_cache_valid && m_last_driver_cache_hash == payload_hash &&
	    m_last_driver_cache_size == payload.size() &&
	    Common::File::IsFileExisting(m_driver_cache_path)) {
		// Exact same cache contents are already durable. Preserve the existing
		// file and skip write, flush and atomic rename (no stale .tmp files).
		return true;
	}
	prefix.append(reinterpret_cast<const char*>(&payload_hash), sizeof(payload_hash));
	if (!Common::File::CreateDirectories(m_driver_cache_path.parent_path())) {
		PipelineCacheLog("Vulkan pipeline cache: failed to create cache directory");
		return false;
	}
	auto temp_path = m_driver_cache_path;
	temp_path += ".tmp";
	Common::File file;
	uint32_t     prefix_written  = 0;
	uint32_t     payload_written = 0;
	if (file.Create(temp_path)) {
		file.Write(prefix.data(), static_cast<uint32_t>(prefix.size()), &prefix_written);
		file.Write(payload.data(), static_cast<uint32_t>(payload.size()), &payload_written);
	}
	const bool flushed = !file.IsInvalid() && file.Flush();
	file.Close();
	const bool written = prefix_written == prefix.size() && payload_written == payload.size() && flushed;
	std::error_code error;
	if (written) {
		std::filesystem::rename(temp_path, m_driver_cache_path, error);
	}
	if (!written || error) {
		PipelineCacheLog("Vulkan pipeline cache: failed to write {}",
		                 Common::PathToString(m_driver_cache_path));
		return false;
	}
	m_last_driver_cache_hash = payload_hash;
	m_last_driver_cache_size = payload.size();
	m_last_driver_cache_valid = true;
	PipelineCacheLog("Vulkan pipeline cache: saved {} bytes to {}", payload.size(),
	                 Common::PathToString(m_driver_cache_path));
	return true;
}

// KYTY_MESH_PATH=auto|native|emulated picks how mesh pipelines run when the host has
// VK_EXT_mesh_shader. auto (default): native, except pipelines whose pixel shader needs emulated
// fragment barycentrics (a geometry stage, which a mesh pipeline cannot have) take the compute
// emulation. native: always native (such pipelines then fail). emulated: always the emulation.
enum class MeshPathPolicy { Auto, Native, Emulated };

static MeshPathPolicy GetMeshPathPolicy() {
	static const MeshPathPolicy policy = [] {
		const char* value  = std::getenv("KYTY_MESH_PATH");
		const auto  parsed = value == nullptr                       ? MeshPathPolicy::Auto
		                     : std::strcmp(value, "native") == 0   ? MeshPathPolicy::Native
		                     : std::strcmp(value, "emulated") == 0 ? MeshPathPolicy::Emulated
		                                                           : MeshPathPolicy::Auto;
		if (value != nullptr && parsed == MeshPathPolicy::Auto && std::strcmp(value, "auto") != 0) {
			PipelineCacheLog("KYTY_MESH_PATH={}: unknown value, using auto", value);
		}
		return parsed;
	}();
	return policy;
}

// Logs the mesh path of each mesh/pixel shader pair once.
static void LogMeshPathChoice(uint64_t mesh_hash, uint64_t pixel_hash, bool emulated,
                              const char* reason) {
	static std::mutex                                       mutex;
	static std::unordered_set<uint64_t>                     logged;
	const uint64_t key = mesh_hash * 0x9e3779b97f4a7c15ull ^ pixel_hash;
	std::lock_guard lock(mutex);
	if (logged.insert(key).second) {
		PipelineCacheLog("Mesh path: MS 0x{:016x} PS 0x{:016x} -> {} ({})", mesh_hash, pixel_hash,
		                 emulated ? "emulated" : "native", reason);
	}
}

// Some Turnip Gen8 driver builds expose VK_EXT_mesh_shader but advertise output
// limits below the requirements of PS5 mesh workgroups (e.g. Astro Bot asks for
// 216 vertices and 210 primitives). Use the existing compute emulation in auto
// mode instead of aborting the emulator. Never spoof/raise Vulkan device limits.
static bool MeshExceedsNativeHostLimits(const GraphicContext& graphics,
                                        const ShaderMeshInputInfo& mesh) {
	const auto& limits = graphics.mesh_shader_properties;
	const auto logical_threads = uint64_t{mesh.threads_num[0]} * mesh.threads_num[1] * mesh.threads_num[2];
	const auto all_threads = MeshNativeWorkgroup::Threads(logical_threads, mesh.wave_size,
	                                                      mesh.host_subgroup_size);
	const auto host_threads=all_threads==UINT64_MAX?all_threads:all_threads/std::max(mesh.passes,1u);
	return host_threads > limits.maxMeshWorkGroupInvocations ||
	       host_threads > limits.maxMeshWorkGroupSize[0] ||
	       mesh.max_vertices > limits.maxMeshOutputVertices ||
	       mesh.max_primitives > limits.maxMeshOutputPrimitives ||
	       static_cast<uint64_t>(mesh.lds_size_dwords) * sizeof(uint32_t) >
	           limits.maxMeshSharedMemorySize;
}

// Mesh emulation runs the mesh workgroup as a compute workgroup, so it is bound by the compute
// limits instead of the mesh ones. The host subgroup size follows the compute stage.
static void CheckMeshEmulationLimits(const GraphicContext& graphics, ShaderMeshInputInfo& mesh) {
	mesh.passes=1u;
	mesh.host_subgroup_size = graphics.SupportsComputeWave64() ? 64u : 32u;
	const auto& limits = graphics.GetPhysicalDeviceProperties().limits;
	const auto logical_threads = mesh.threads_num[0] * mesh.threads_num[1] * mesh.threads_num[2];
	const auto host_threads    = ((logical_threads + mesh.wave_size - 1u) / mesh.wave_size) *
	                          std::min(mesh.host_subgroup_size, mesh.wave_size);
	// Guest LDS, the allocation pair and the shared per-vertex Layer staging.
	const auto shared_bytes = (static_cast<uint64_t>(mesh.lds_size_dwords) + 2u +
	                           mesh.max_vertices) * sizeof(uint32_t);
	if (host_threads > limits.maxComputeWorkGroupInvocations ||
	    host_threads > limits.maxComputeWorkGroupSize[0] ||
	    shared_bytes > limits.maxComputeSharedMemorySize) {
		EXIT("mesh emulation: mesh stage exceeds host compute limits: threads=%u (max %u) "
		     "shared=%" PRIu64 " bytes (max %u) vertices=%u primitives=%u\n",
		     host_threads, limits.maxComputeWorkGroupInvocations, shared_bytes,
		     limits.maxComputeSharedMemorySize, mesh.max_vertices, mesh.max_primitives);
	}
}

namespace {

// KYTY_MESH_MERGE: emulated mesh stages dispatch through a per-dispatch table, except the
// indirect ones (their fix-up pass sizes the dispatch) and fast launch.
bool MeshMergeApplies(const ShaderVertexInputInfo& info) {
	return MeshMerge::Enabled() && !MeshBoundsCheck::Enabled() && info.logical_stage == ShaderType::Mesh && info.mesh.emulated &&
	       !info.mesh.fast_launch && !info.indirect.enabled;
}

} // namespace

PipelineCache::GraphicsPrograms PipelineCache::GetGraphicsPrograms(
    const HW::VertexShaderInfo& vertex_regs, const HW::PixelShaderInfo& pixel_regs,
    const HW::ShaderRegisters& sh, const HW::Context& context, const HW::UserConfig& user_config,
    std::span<const Prospero::ColorComponentMapping, 8> target_export_mapping, bool pixel_active,
    std::array<ShaderVertexInputInfo, 3>& vertex_info, ShaderPixelInputInfo& pixel_info,
    const ShaderIndirectDrawInfo& indirect) {
	const bool tess_active = user_config.GetPrimType() == Prospero::PrimitiveType::kPatch;
	std::array<ShaderParams, 3> vertex_params;
	vertex_info[0].mesh.emulated = false;
	vertex_info[0].mesh.merge    = false;
	vertex_info[0].mesh.passes   = 1u;
	if (tess_active) {
		vertex_params = PrepareTessellationPrograms(vertex_regs, context, vertex_info);
	} else {
		vertex_params[0] = PrepareProgram(vertex_regs, context, user_config, vertex_info[0]);
		// --gpu-indirect is translated for the plain vertex stage and for emulated mesh stages
		// (not fast launch); the caller falls back to CPU-read arguments for the others.
		auto& stage_info = vertex_info[0];
		bool astro_compat_emulate = false;
		if (stage_info.logical_stage == ShaderType::Mesh) {
			auto& mesh = stage_info.mesh;
			const auto& limits = m_graphics.mesh_shader_properties;
			const uint64_t logical = uint64_t{mesh.threads_num[0]} * mesh.threads_num[1] * mesh.threads_num[2];
			mesh.host_subgroup_size = MeshNativeWorkgroup::Select(logical, mesh.wave_size,
			    m_graphics.subgroup_size, limits.maxMeshWorkGroupInvocations, limits.maxMeshWorkGroupSize[0],
			    m_graphics.mesh_subgroup32_control_enabled);
			// Native multipass is a fallback for excess invocations, not a
			// way to exceed physical output/shared-memory limits.
			if(m_graphics.mesh_shader_enabled && GetMeshPathPolicy()==MeshPathPolicy::Auto &&
			   MeshExceedsNativeHostLimits(m_graphics,mesh) &&
			   mesh.threads_num[1]==1u && mesh.threads_num[2]==1u &&
			   mesh.max_vertices<=limits.maxMeshOutputVertices &&
			   mesh.max_primitives<=limits.maxMeshOutputPrimitives &&
			   (uint64_t(mesh.lds_size_dwords)+mesh.max_vertices+2u)*sizeof(uint32_t)
			     <=limits.maxMeshSharedMemorySize) {
				const auto plan=MeshNativeWorkgroup::SelectPasses(logical,mesh.wave_size,m_graphics.subgroup_size,
				    limits.maxMeshWorkGroupInvocations,limits.maxMeshWorkGroupSize[0],
				    m_graphics.mesh_subgroup32_control_enabled);
				if(plan.passes) {
					mesh.host_subgroup_size=plan.host;
					mesh.passes=plan.passes;
				}
			}
			const bool astro_auto = m_graphics.IsMesaTurnip() && m_graphics.mesh_shader_enabled &&
			    GetMeshPathPolicy() == MeshPathPolicy::Auto && AstroFanValidationEnabled();
			const auto compat = AstroMeshOutputPolicy::Choose(astro_auto, vertex_params[0].hash,
			    logical, mesh.wave_size, mesh.max_vertices, mesh.max_primitives, mesh.passes,
			    mesh.host_subgroup_size, limits.maxMeshWorkGroupInvocations, limits.maxMeshWorkGroupSize[0],
			    m_graphics.mesh_subgroup32_control_enabled);
			if (astro_auto && AstroMeshOutputPolicy::Measured(vertex_params[0].hash,
			    mesh.max_vertices, mesh.max_primitives, mesh.passes)) {
				static std::atomic_bool reported{false};
				if (!reported.exchange(true, std::memory_order_relaxed))
					PipelineCacheLog("[ASTRO_DRIVER_MESH] driver={} shader={:016x} logical={} wave={} old_host={} selected_host={} emulated={} require32={} max_inv={} max_x={} bounds=1",
					    VulkanDriver::DriverCacheIdentity(), vertex_params[0].hash, logical, mesh.wave_size,
					    mesh.host_subgroup_size, compat.host, compat.emulate, m_graphics.mesh_subgroup32_control_enabled,
					    limits.maxMeshWorkGroupInvocations, limits.maxMeshWorkGroupSize[0]);
			}
			mesh.host_subgroup_size = compat.host;
			astro_compat_emulate = compat.emulate;
		}
		const bool auto_mesh_fallback =
		    stage_info.logical_stage == ShaderType::Mesh && m_graphics.mesh_shader_enabled &&
		    GetMeshPathPolicy() == MeshPathPolicy::Auto &&
		    MeshExceedsNativeHostLimits(m_graphics, stage_info.mesh);
		vertex_info[0].mesh.emulated =
		    stage_info.logical_stage == ShaderType::Mesh &&
		    (!m_graphics.mesh_shader_enabled || GetMeshPathPolicy() == MeshPathPolicy::Emulated ||
		     auto_mesh_fallback || astro_compat_emulate);
		if (auto_mesh_fallback) {
			static std::atomic_uint32_t reported {0};
			if (reported.fetch_add(1, std::memory_order_relaxed) < 24) {
				const auto& mesh = stage_info.mesh;
				const auto& host = m_graphics.mesh_shader_properties;
				PipelineCacheLog(
				    "Mesh native limits insufficient: shader=0x{:016x} wave={} subgroup={} "
				    "threads={} host_invocations={} host_x={} require32={} "
				    "requested vertices={} primitives={} LDS={} dwords"
				    " (host max vertices={} primitives={} shared={} bytes); using compute emulation",
				    vertex_params[0].hash, mesh.wave_size, mesh.host_subgroup_size,
				    MeshNativeWorkgroup::Threads(uint64_t{mesh.threads_num[0]} * mesh.threads_num[1] *
				        mesh.threads_num[2], mesh.wave_size, mesh.host_subgroup_size),
				    host.maxMeshWorkGroupInvocations, host.maxMeshWorkGroupSize[0],
				    m_graphics.mesh_subgroup32_control_enabled,
				    mesh.max_vertices, mesh.max_primitives, mesh.lds_size_dwords,
				    host.maxMeshOutputVertices, host.maxMeshOutputPrimitives,
				    host.maxMeshSharedMemorySize);
			}
		}
		stage_info.indirect = {};
		if (stage_info.logical_stage == ShaderType::Vertex ||
		    (stage_info.logical_stage == ShaderType::Mesh && !stage_info.mesh.fast_launch &&
		     (stage_info.mesh.emulated || (indirect.native_mesh &&
		      !stage_info.fetch_embedded && (stage_info.start_instance_sgpr < 0 ||
		       stage_info.start_instance_sgpr == indirect.instance_sgpr))))) {
			vertex_info[0].indirect = indirect;
		}
		vertex_info[0].mesh.merge = !m_graphics.bindless_enabled && MeshMergeApplies(vertex_info[0]);
	}
	const bool mesh_active = vertex_info[0].logical_stage == ShaderType::Mesh;
	const bool object_primitive_id = context.HasObjectPrimitiveIdOutput();
	if (object_primitive_id) {
		// CxObjectIdMode: register source plus a 32-bit pipelined primitive-ID addition.
		EXIT_NOT_IMPLEMENTED(sh.m_paClObjprimIdCntl != 2u || mesh_active || tess_active ||
		                     !pixel_active || (sh.m_vgtDrawPayloadCntl & 8u) == 0 ||
		                     user_config.GetPrimType() != Prospero::PrimitiveType::kTriList);
		const auto& target = context.GetRenderTarget(7);
		EXIT_NOT_IMPLEMENTED(Prospero::ResolveRenderTargetFormat(target.info.format,
		                                                       target.info.channel_type)
		                         .buffer_format != Prospero::BufferFormat::k32UInt);
	}
	bool mesh_emulated = mesh_active && vertex_info[0].mesh.emulated;
	if (mesh_emulated) {
		CheckMeshEmulationLimits(m_graphics, vertex_info[0].mesh);
	} else if (mesh_active) {
		auto& mesh              = vertex_info[0].mesh;
		const auto  logical_threads =
		    mesh.threads_num[0] * mesh.threads_num[1] * mesh.threads_num[2];
		const auto wave_size = std::max(mesh.wave_size, 1u);
		const auto host_threads = ((logical_threads + wave_size - 1u) / wave_size) *
		                          std::min(mesh.host_subgroup_size, wave_size);
		if (MeshExceedsNativeHostLimits(m_graphics, mesh)) {
			EXIT("mesh shader exceeds host limits: threads=%u vertices=%u primitives=%u LDS=%u\n",
			     host_threads, mesh.max_vertices, mesh.max_primitives, mesh.lds_size_dwords);
		}
	}
	ShaderParams pixel_params;
	if (pixel_active) {
		pixel_params      = PrepareProgram(pixel_regs, sh, target_export_mapping, pixel_info);
		pixel_info.object_primitive_id = object_primitive_id;
		for (uint32_t export_index = 0; export_index < 8u; export_index++) {
			const auto slot = ShaderPixelExportTarget(pixel_info.target_shader_mask, export_index);
			if (slot >= 8u || pixel_info.target_output_mode[export_index] == 0u) continue;
			const auto& rt = context.GetRenderTarget(slot);
			const auto target_mask = render_target_mask_slot(context.GetRenderTargetMask(), slot);
			if (rt.base.addr == 0 || target_mask == 0u) continue;
			// Integer MRTs, including 16-bit compressed exports, must use a
			// matching SPIR-V numeric type. PC KytyPS5 26ca609.
			if (rt.info.channel_type == Prospero::ChannelType::kUInt) {
				pixel_info.target_uint_mask |= 1u << export_index;
			} else if (rt.info.channel_type == Prospero::ChannelType::kSInt) {
				pixel_info.target_sint_mask |= 1u << export_index;
			}
			const auto format = Prospero::ResolveRenderTargetFormat(rt.info.format, rt.info.channel_type);
			const bool packed_2101010 = format.buffer_format == Prospero::BufferFormat::k2_10_10_10UNorm;
			if (format.buffer_format != Prospero::BufferFormat::k11_11_10UNorm && !packed_2101010) continue;
			const auto required_mask = packed_2101010 ? 15u : 7u;
			const auto mapping = pixel_info.target_export_mapping[export_index];
			const auto shader_mask = render_target_mask_slot(pixel_info.target_shader_mask, slot);
			const bool blend = context.GetBlendControl(slot).enable && !rt.info.blend_bypass;
			if (blend || (mapping.ApplyMask(target_mask) & required_mask) != required_mask ||
			    (mapping.ApplyMask(shader_mask) & required_mask) != required_mask ||
			    (pixel_info.target_output_mode[export_index] != 9u &&
			     !(packed_2101010 && pixel_info.target_output_mode[export_index] >= 4u &&
			       pixel_info.target_output_mode[export_index] <= 6u))) {
				EXIT("unsupported packed UNorm render-target export: slot=%u export=%u mode=%u "
				     "target_mask=0x%x shader_mask=0x%x mapping=0x%02x blend=%u\n",
				     slot, export_index, pixel_info.target_output_mode[export_index], target_mask,
				     shader_mask, mapping.packed, static_cast<uint32_t>(blend));
			}
			pixel_info.target_packed_unorm_mask |= 1u << export_index;
			if (packed_2101010) pixel_info.target_packed_2101010_mask |= 1u << export_index;
			pixel_info.target_round_mode |= static_cast<uint8_t>(rt.info.round_mode) << export_index;
		}
		if (!mesh_active && !tess_active && Prospero::IsRectList(user_config.GetPrimType())) {
			pixel_info.parameter_mode = ShaderPixelParameterMode::Rectangle;
		} else if (context.GetModeControl().provoking_vtx_last) {
			pixel_info.parameter_mode = ShaderPixelParameterMode::LastVertex;
		} else {
			pixel_info.parameter_mode = ShaderPixelParameterMode::FirstVertex;
		}
		// Only a plain vertex shader can supply unpacked parameter fields (packed varyings).
		pixel_info.packed_varyings_allowed =
		    !mesh_active && !tess_active &&
		    pixel_info.parameter_mode != ShaderPixelParameterMode::Rectangle;
		const auto& blend = context.GetBlendControl(0);
		pixel_info.dual_source_blending =
		    blend.enable && !context.GetRenderTarget(0).info.blend_bypass &&
		    (BlendFactorIsDualSource(blend.color_srcblend) ||
		     BlendFactorIsDualSource(blend.color_destblend) ||
		     (blend.separate_alpha_blend && (BlendFactorIsDualSource(blend.alpha_srcblend) ||
		                                     BlendFactorIsDualSource(blend.alpha_destblend))));
		if (pixel_info.dual_source_blending) {
			// MRT1 supplies blend source #2, not the type of physical target 1.
			pixel_info.target_output_mode[1]    = pixel_info.target_output_mode[0];
			pixel_info.target_export_mapping[1] = pixel_info.target_export_mapping[0];
			pixel_info.target_uint_mask &= ~2u;
			pixel_info.target_sint_mask &= ~2u;
		} else if (blend.enable && !context.GetRenderTarget(0).info.blend_bypass &&
		           pixel_info.target_output_mode[0] != 0 && pixel_info.target_output_mode[0] != 7 &&
		           ((pixel_info.target_uint_mask | pixel_info.target_sint_mask) & 1u) == 0u &&
		           std::all_of(std::begin(pixel_info.target_output_mode) + 1,
		                       std::end(pixel_info.target_output_mode),
		                       [](uint8_t mode) { return mode == 0; })) {
			switch (ClassifyBlendMapping(blend, pixel_info.target_export_mapping[0])) {
				case BlendMappingSupport::SourceAlpha:
					pixel_info.alpha_blend_source = ShaderAlphaBlendSource::SourceAlpha;
					break;
				case BlendMappingSupport::SourceAlphaOne:
					pixel_info.alpha_blend_source = ShaderAlphaBlendSource::SourceAlphaOne;
					break;
				case BlendMappingSupport::SourceAlphaZero:
					pixel_info.alpha_blend_source = ShaderAlphaBlendSource::SourceAlphaZero;
					break;
				default: break;
			}
			if (pixel_info.alpha_blend_source != ShaderAlphaBlendSource::None) {
				pixel_info.dual_source_blending     = true;
				pixel_info.target_output_mode[1]    = pixel_info.target_output_mode[0];
				pixel_info.target_export_mapping[1] = {};
			}
		}
	}
	if (context.GetClipControl().clip_disable) {
		const auto& viewport = context.GetScreenViewport().viewports[0];
		const auto& limits   = m_graphics.GetPhysicalDeviceProperties().limits;
		auto&       clip     = vertex_info[tess_active ? 2u : 0u].clip_space;
		clip.scale[0]        = viewport.xscale;
		clip.scale[1]        = viewport.yscale;
		clip.offset[0]       = viewport.xoffset;
		clip.offset[1]       = viewport.yoffset;
		clip.half_extent[0] =
		    static_cast<float>(std::min(limits.maxViewportDimensions[0], 16384u)) * 0.5f;
		clip.half_extent[1] =
		    static_cast<float>(std::min(limits.maxViewportDimensions[1], 16384u)) * 0.5f;
		clip.enabled = true;
	}
	const auto first_cursor = [&] {
		return mesh_emulated ? ShaderRecompiler::IR::PushData::MeshEmulationDrawDwordCount
		                     : ShaderRecompiler::IR::PushData::GraphicsDrawDwords(
		                           mesh_active, object_primitive_id);
	};
	uint32_t          push_data_cursor = first_cursor();
	GraphicsPrograms  result;
	auto              first_push_data_cursor = push_data_cursor;
	const auto        request = [&] {
	    for(;;) {
		result = {};
		push_data_cursor = first_push_data_cursor;
		// Astro must execute first-use producers as well as recurring draws. Other
		// titles retain the existing asynchronous pickup policy.
		const bool allow_async = m_graphics_readiness.AllowAsyncPrograms();
		if (pixel_active) {
			result.pixel = m_program_cache->Get(pixel_params, pixel_info, push_data_cursor, allow_async);
			result.ready = result.ready && static_cast<bool>(result.pixel);
		}
		for (uint32_t i = 0; i < (tess_active ? 3u : 1u); i++) {
			result.vertex[i] =
			    m_program_cache->Get(vertex_params[i], vertex_info[i], push_data_cursor, allow_async);
			result.ready = result.ready && static_cast<bool>(result.vertex[i]);
		}
		if(!mesh_active || mesh_emulated ||
		   !m_program_cache->MeshPassesRejected(vertex_params[0],vertex_info[0]))break;
		if (vertex_info[0].indirect.native_mesh && vertex_info[0].indirect.enabled) {
		    // Retain the original native shader and return the packet to CPU readback.
		    vertex_info[0].stage={};vertex_info[0].indirect={};
		    // The actual emit/validator/module failure was logged at its source.
		    static std::atomic<uint64_t> native_refusals{0};
		    const auto n = native_refusals.fetch_add(1, std::memory_order_relaxed) + 1;
		    if (n <= 16 || (n & 255u) == 0)
			    Log::WriteToConsoleAndLog(fmt::format("[ASTRO_NATIVE_INDIRECT_REFUSED] shader={:016x} count={} reason=compile_or_validation\n",vertex_params[0].hash,n));
		    first_push_data_cursor=first_cursor();
		    continue;
		}
		// Compilation/validation refused the exact native variant. Do not
		// skip geometry permanently. Rebuild the entire graphics ABI.
		auto& mesh_input=vertex_info[0];
		LogMeshPathChoice(vertex_params[0].hash,pixel_active ? pixel_params.hash : 0,true,"native multipass refused");
		mesh_input.stage={};mesh_input.mesh.emulated=true;
		if(!mesh_input.mesh.fast_launch)mesh_input.indirect=indirect;
		mesh_input.mesh.merge=!m_graphics.bindless_enabled && MeshMergeApplies(mesh_input);
		CheckMeshEmulationLimits(m_graphics,mesh_input.mesh);
		mesh_emulated=true;first_push_data_cursor=first_cursor();
	    }
	};
	request();
	// auto: a pixel shader with emulated barycentrics needs a geometry stage, which only the
	// emulated mesh path has, so such a pipeline switches to it once the pixel shader is known.
	if (mesh_active && !mesh_emulated && pixel_active && result.pixel &&
	    pixel_info.stage.program != nullptr && vertex_info[0].stage.program != nullptr) {
		const auto mesh_hash  = vertex_info[0].stage.program->shader_hash;
		const auto pixel_hash = pixel_info.stage.program->shader_hash;
		if (pixel_info.stage.program->info.barycentric_emulation.enabled &&
		    GetMeshPathPolicy() == MeshPathPolicy::Auto) {
			LogMeshPathChoice(mesh_hash, pixel_hash, true, "pixel shader needs emulated barycentrics");
			auto& mesh_input         = vertex_info[0];
			mesh_input.mesh.emulated = true;
			if (!mesh_input.mesh.fast_launch) {
				mesh_input.indirect = indirect;
			}
			mesh_input.mesh.merge = !m_graphics.bindless_enabled && MeshMergeApplies(mesh_input);
			CheckMeshEmulationLimits(m_graphics, mesh_input.mesh);
			mesh_emulated          = true;
			first_push_data_cursor = first_cursor();
			request();
		} else {
			LogMeshPathChoice(mesh_hash, pixel_hash, false,
			                  vertex_info[0].mesh.passes>1u ? "native multipass" :
			                  GetMeshPathPolicy() == MeshPathPolicy::Native ? "KYTY_MESH_PATH=native"
			                                                               : "auto");
		}
	}
	// A pixel shader whose manual interpolation became packed varyings needs a vertex shader that
	// writes them: once both are known, the vertex shader is requested again with that request.
	if (pixel_active && pixel_info.packed_varyings_allowed && result.pixel && result.vertex[0] &&
	    pixel_info.stage.program != nullptr && vertex_info[0].stage.program != nullptr &&
	    !pixel_info.stage.program->info.packed_varyings.empty()) {
		const auto& varyings = pixel_info.stage.program->info.packed_varyings;
		const auto& vertex   = *vertex_info[0].stage.program;
		bool conflict = varyings.size() > ShaderPackedVaryingRequest::MaxEntries;
		for (const auto& varying: varyings) {
			conflict = conflict || varying.location >= 32u ||
			           ((vertex.param_export_mask >> varying.location) & 1u) != 0 ||
			           varying.location == vertex.info.raster_outputs.layer_viewport_location;
		}
		if (conflict) {
			static std::atomic_uint32_t logged = 0;
			if (logged.fetch_add(1) < 8u) {
				PipelineCacheLog("Packed varyings: VS 0x{:016x} exports a location PS 0x{:016x} "
				                 "needs; using the geometry stage instead",
				                 vertex.shader_hash, pixel_info.stage.program->shader_hash);
			}
			pixel_info.packed_varyings_allowed = false;
		} else {
			auto& packed = vertex_info[0].packed_varyings;
			packed.count = static_cast<uint32_t>(varyings.size());
			for (size_t i = 0; i < varyings.size(); i++) {
				const auto& varying = varyings[i];
				packed.entries[i]   = {
				      .source_location  = varying.source_location,
				      .source_component = varying.source_component,
				      .bit_offset       = varying.bit_offset,
				      .bit_count        = varying.bit_count,
				      .format           = static_cast<uint8_t>(varying.format),
				      .location         = varying.location,
				      .component        = varying.component,
				      .flat             = static_cast<uint8_t>(varying.flat ? 1u : 0u),
				};
			}
		}
		request();
	}
	// A non-ready result after blocking is not a pending compiler job.
	// Preserve the existing refusal/fallback semantics and identify it.
	if (m_graphics_readiness.complete && !result.ready && WalkFan::t_walk_sink == nullptr) {
		static std::atomic_uint32_t refused{0};
		const auto n = refused.fetch_add(1, std::memory_order_relaxed) + 1u;
		if (n <= 16u || (n & (n - 1u)) == 0u)
			PipelineCacheLog("[ASTRO_GRAPHICS_UNREADY] count={} vertex={:016x} pixel={:016x} vertex_ready={} pixel_ready={}",
			                 n, vertex_params[0].hash, pixel_active ? pixel_params.hash : 0ull,
			                 static_cast<bool>(result.vertex[0]), !pixel_active || static_cast<bool>(result.pixel));
	}
	return result;
}

ShaderProgram PipelineCache::GetComputeProgram(const HW::ComputeShaderInfo& regs,
                                               const HW::ShaderRegisters&   sh,
                                               ShaderComputeInputInfo&      input_info, bool* omitted_empty,
                                               bool* exact_small_producer, const ShaderParams* prepared) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Pipeline);
	input_info.host_subgroup_size = m_graphics.SupportsComputeWave64() ? 64u : 32u;
	const auto params = prepared ? *prepared : PrepareProgram(regs, sh, input_info);
    if(exact_small_producer) {
        *exact_small_producer=ExactSmallProducer::MatchesCode(params.hash,params.code) &&
            DsCoherentSrtEnabled() && GuestGpu::IsGpuThread() && !input_info.async_compute &&
            !GpuPipeline::Enabled() && !GpuPipeline::BackIfCreated() &&
            DemonsCausalMatrix::Mode()==DemonsCausalMatrix::Control &&
            !ShaderDump::DsLightingCapture() && !DemonsPrelightTrace::Enabled();
    }
    if (omitted_empty) {
        *omitted_empty = false;
        static const bool omit_empty = DsOptionEnabled("KYTY_DS_OMIT_EMPTY_COMPUTE");
        if (omit_empty && params.hash == DemonsCounterGate::Shader && !input_info.async_compute &&
            DsCoherentSrtEnabled() && GuestGpu::IsGpuThread() && !GpuPipeline::Enabled() &&
            !GpuPipeline::BackIfCreated()) {
            *omitted_empty = DemonsCounterGate::EmptyDispatch<ShaderBufferResource>(
                params.hash, params.code, std::span(params.user_data).first(params.user_data_count),
                Libs::LibKernel::Memory::TryReadCleanShaderResourceRunBacking);
            static thread_local uint64_t skipped = 0, kept = 0;
            ReportShaderTrial("cs_dbdf1d55", *omitted_empty, *omitted_empty ? skipped : kept);
            if (*omitted_empty) return {};
        }
    }
	input_info.lds_storage = input_info.lds_size_dwords * 4u >
	    m_graphics.GetPhysicalDeviceProperties().limits.maxComputeSharedMemorySize;
	uint32_t          push_data_cursor = 0;
	// The dispatch's results feed the game: it waits for its program.
	const auto program = m_program_cache->Get(params, input_info, push_data_cursor, false);
	if (program && ShaderDump::DsLightingCapture()) {
        if(DemonsPrelightTrace::Enabled())ShaderDump::RecordDsProbeGuestCode(params.hash,params.code);
		if (params.hash == 0xf0c482b0b355e9deull || params.hash == 0x3dfe402653925fbfull ||
            params.hash == 0x1ce1a858f62b5a11ull ||
            params.hash == 0xe3daeb1e7426761bull || params.hash == 0xbcbcc6ba1e68c974ull || params.hash == 0xcb3b9c1ea64fe876ull || params.hash == 0xc387ee3c610ed66bull ||
		    params.hash == 0xb89a7139ba15ee52ull || params.hash == DemonsRadianceTrace::MaskWriter ||
		    params.hash == DemonsPcDppPolicy::RayProducer) {
			ShaderDump::RecordDsProbeGuestCode(params.hash, params.code);
			return program;
		}
		const auto& plan = input_info.stage.program->info;
		const auto& resources = *input_info.stage.resources;
		for (size_t i = 0; i < std::min(plan.images.size(), resources.images.size()); ++i) {
			if (!plan.images[i].written) continue;
			const auto desc = DecodeNativeDescriptor<ShaderTextureResource>(resources.images[i]);
			if (!DemonsRadianceTrace::Data(desc.Base40(), 1)) continue;
			ShaderDump::RecordDsProbeGuestCode(params.hash, params.code);
			return program;
		}
		for (size_t i = 0; i < std::min(plan.buffers.size(), resources.buffers.size()); ++i) {
			if (!plan.buffers[i].written) continue;
			const auto desc = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]);
			const auto size = desc.GetSize();
			if (size == DemonsLightingMemoryPolicy::ProbeCoefficientBytes ||
			    DemonsDominantGeometry::CountOverlap(desc.Base48(),size) ||
			    DemonsDominantGeometry::CountInputOverlap(desc.Base48(),size) ||
			    DemonsRadianceTrace::Data(desc.Base48(), size) ||
			    DemonsRadianceTrace::Metadata(desc.Base48(), size)) {
				ShaderDump::RecordDsProbeGuestCode(params.hash, params.code);
				break;
			}
		}
	}
	return program;
}

bool PipelineStaticParameters::operator==(const PipelineStaticParameters& other) const noexcept {
	return std::memcmp(this, &other, sizeof(*this)) == 0;
}

PipelineCache::Pipeline* PipelineCache::GetGraphicsPipeline(
    std::span<const RenderColorInfo> colors, const RenderDepthInfo& depth,
    std::span<const ShaderVertexInputInfo> vertex_info, CommandBuffer& command,
    const ShaderPixelInputInfo* ps_input_info, vk::PrimitiveTopology topology,
    bool primitive_restart_enable, const GraphicsPrograms& programs, bool coverage_replay,
    bool coverage_no_cull) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Pipeline);
	const auto& vs_input_info  = vertex_info.front();
	const auto& vertex_program = programs.vertex[0];
	const auto& pixel_program  = programs.pixel;
	KYTY_PROFILER_BLOCK("PipelineCache::CreatePipeline(Gfx)", profiler::colors::DeepOrangeA200);

	EXIT_IF(colors.size() > RENDER_COLOR_ATTACHMENTS_MAX);
	EXIT_IF(!vertex_program);
	const bool ps_active = ps_input_info != nullptr;
	EXIT_IF(ps_active && !pixel_program);
	const auto color_count = static_cast<uint32_t>(colors.size());

	auto&             ctx = command.GetRegisters();

	const HW::ModeControl& mc = ctx.GetModeControl();

	const auto vs_id = vertex_program.id;
	const auto ps_id = ps_active ? pixel_program.id : 0;

	GraphicsPipelineKey key {};
	for (uint32_t i = 0; i < programs.vertex.size(); i++) {
		key.vertex_shader_ids[i] = programs.vertex[i].id;
	}
	key.ps_shader_id            = ps_id;
	auto& static_params         = key.static_params;
	auto& rendering             = key.rendering;
	rendering.color_count       = 0;
	uint32_t attachment_samples = 0;
	// Based on defektu/KytyPS5 #1035. Prefer the largest sample count,
	// excluding incompatible attachments until mixed-count Vulkan support is safe.
	const bool depth_in_use = depth.desc.view_info.format != vk::Format::eUndefined &&
	                          static_cast<bool>(depth.image_id);
	uint32_t kept_color_count = 0;
	for (uint32_t i = 0; i < color_count; ++i)
		attachment_samples = std::max(attachment_samples, colors[i].desc.info.samples);
	if (depth_in_use)
		attachment_samples = std::max(attachment_samples, depth.desc.info.samples);
	for (uint32_t i = 0; i < color_count; i++) {
		const auto slot = colors[i].target_slot;
		EXIT_IF(slot >= RENDER_COLOR_ATTACHMENTS_MAX);
		rendering.color_count = std::max(rendering.color_count, slot + 1);
		EXIT_IF(!colors[i].image_id || colors[i].desc.view_info.format == vk::Format::eUndefined);
		if (colors[i].desc.info.samples != attachment_samples) {
			static std::atomic<uint32_t> reported {0};
			if (reported.fetch_add(1, std::memory_order_relaxed) < 8)
				LOGF("Pipeline: color attachment %u has %ux, pass has %ux; excluding color\n",
				     slot, colors[i].desc.info.samples, attachment_samples);
			static_params.color_mask[slot] = 0;
			continue;
		}
		++kept_color_count;
		// VK_EXT_color_write_enable toggles the entire attachment. It cannot
		// protect individual components that the guest pixel shader did not export.
		const uint32_t guest_slot_mask = GuestColorWriteMask(
		    ctx.GetRenderTargetMask(), ctx.GetShaderRegisters().m_cbShaderMask, slot);
		// Binding a guest attachment during a depth-only draw must never
		// imply color writes when the pixel shader stage is absent.
		static_params.color_mask[slot] = ps_active
		    ? colors[i].export_mapping.ApplyMask(guest_slot_mask) : 0u;
		if (ps_active &&
		    (colors[i].desc.info.guest_format == Prospero::BufferFormat::k11_11_10UNorm ||
		     colors[i].desc.info.guest_format == Prospero::BufferFormat::k2_10_10_10UNorm)) {
			static_params.color_mask[slot] = guest_slot_mask != 0u ? 1u : 0u;
		}
		if (coverage_replay) static_params.color_mask[slot] = 0;
		rendering.color_formats[slot] = colors[i].desc.view_info.format;
		const auto& rt                        = ctx.GetRenderTarget(colors[i].target_slot);
		const auto& bc                        = ctx.GetBlendControl(colors[i].target_slot);
		auto alpha_source = ShaderAlphaBlendSource::None;
		if (slot == 0 && ps_input_info != nullptr) {
			alpha_source = ps_input_info->alpha_blend_source;
		}
		static_params.blend_enable[slot] = bc.enable && !rt.info.blend_bypass;
		if (static_params.blend_enable[slot] && alpha_source == ShaderAlphaBlendSource::None &&
		    ClassifyBlendMapping(bc, colors[i].export_mapping) != BlendMappingSupport::Direct) {
			static_params.blend_enable[slot] = false;
			static std::atomic_bool warned = false;
			if (!warned.exchange(true, std::memory_order_relaxed)) {
				Log::WriteToConsoleAndLog(fmt::format(
				    "Warning: blending disabled for unsupported color mapping "
				    "(slot={} mapping=0x{:02x} color={}/{} alpha={}/{} separate={}).\n",
				    slot, colors[i].export_mapping.packed, bc.color_srcblend, bc.color_destblend,
				    bc.alpha_srcblend, bc.alpha_destblend, bc.separate_alpha_blend ? 1 : 0));
			}
		}
		if (static_params.blend_enable[slot]) {
			auto blend = bc;
			switch (alpha_source) {
				case ShaderAlphaBlendSource::SourceAlpha:
					blend.color_srcblend  = RemapSourceAlphaFactor(blend.color_srcblend);
					blend.color_destblend = RemapSourceAlphaFactor(blend.color_destblend);
					blend.separate_alpha_blend = false;
					break;
				case ShaderAlphaBlendSource::SourceAlphaOne:
				case ShaderAlphaBlendSource::SourceAlphaZero:
					// The second source carries the mapped source factor; its alpha stays logical Sa.
					blend.color_srcblend = static_cast<uint8_t>(Prospero::BlendFactor::kSrc1Color);
					blend.color_destblend =
					    static_cast<uint8_t>(Prospero::BlendFactor::kOneMinusSrc1Alpha);
					blend.separate_alpha_blend = false;
					break;
				case ShaderAlphaBlendSource::None: break;
			}
			static_params.color_srcblend[slot]       = blend.color_srcblend;
			static_params.color_comb_fcn[slot]       = blend.color_comb_fcn;
			static_params.color_destblend[slot]      = blend.color_destblend;
			static_params.separate_alpha_blend[slot] = blend.separate_alpha_blend;
			if (blend.separate_alpha_blend) {
				static_params.alpha_srcblend[slot]  = blend.alpha_srcblend;
				static_params.alpha_comb_fcn[slot]  = blend.alpha_comb_fcn;
				static_params.alpha_destblend[slot] = blend.alpha_destblend;
			}
		}
	}
	const bool depth_mismatched = depth_in_use && depth.desc.info.samples != attachment_samples;
	if (depth_mismatched) {
		static std::atomic<uint32_t> reported_depth {0};
		if (reported_depth.fetch_add(1, std::memory_order_relaxed) < 8)
			LOGF("Pipeline: depth has %ux, pass has %ux; excluding depth\n",
			     depth.desc.info.samples, attachment_samples);
	}
	const bool with_depth = depth_in_use && !depth_mismatched;
	if (with_depth) {
		const auto aspects       = ImageViewOps::DepthAspectMask(depth.desc.view_info.format);
		rendering.depth_format   = aspects & vk::ImageAspectFlagBits::eDepth
		                               ? depth.desc.view_info.format
		                               : vk::Format::eUndefined;
		rendering.stencil_format = aspects & vk::ImageAspectFlagBits::eStencil
		                               ? depth.desc.view_info.format
		                               : vk::Format::eUndefined;
	}
	if (kept_color_count == 0 && !with_depth) {
		attachment_samples = render_sample_count(ctx.GetAaConfig().msaa_num_samples);
		EXIT_IF(!static_cast<bool>(
		    m_graphics.GetPhysicalDeviceProperties().limits.framebufferNoAttachmentsSampleCounts &
		    vulkan_sample_count(attachment_samples)));
	}
	EXIT_IF(attachment_samples == 0 ||
	        vulkan_sample_count(attachment_samples) == vk::SampleCountFlagBits {});

	if (ps_active && depth.depth_test_enable && ps_input_info->ps_execute_on_noop) {
		static std::atomic<uint32_t> log_count {0};
		if (log_count.fetch_add(1, std::memory_order_relaxed) < 16) {
			LOGF("Pipeline: temporary: accepting EXEC_ON_NOOP with depth test enabled\n");
		}
	}

	const auto& clip_control               = ctx.GetClipControl();
	static_params.negative_one_to_one      = !clip_control.dx_clip_space;
	static_params.depth_clip_enable        = clip_control.IsZClipEnabled();
	static_params.topology                 = topology;
	static_params.primitive_restart_enable = primitive_restart_enable;
	static_params.samples                  = attachment_samples;
	static_params.sample_shading_enable =
	    ps_active && attachment_samples > 1 && ps_input_info->ps_sample_shading;
	if (static_params.sample_shading_enable && !m_graphics.sample_rate_shading_enabled) {
		EXIT("Pipeline: sample-rate shading is required but unsupported by the host\n");
	}
	static_params.alpha_to_coverage_enable = ps_active && ctx.GetShaderRegisters().AlphaToMask();
	const bool rect_list = Prospero::IsRectList(command.GetUserConfig().GetPrimType());
	static_params.cull_back  = !rect_list && mc.cull_back;
	static_params.cull_front = !rect_list && mc.cull_front;
	static_params.face       = mc.face;
	static_params.provoking_vtx_last = mc.provoking_vtx_last;
	static_params.polygon_mode =
	    ResolvePolygonMode(mc, static_params.cull_front, static_params.cull_back);
	if (coverage_replay && coverage_no_cull) {
		static_params.cull_front = false;
		static_params.cull_back = false;
	}

	if (vs_input_info.stage.program->stage != ShaderType::Mesh) {
		EXIT_IF(vs_input_info.buffers_num < 0 ||
		        vs_input_info.buffers_num > ShaderVertexInputInfo::RES_MAX ||
		        vs_input_info.resources_num < 0 ||
		        vs_input_info.resources_num > ShaderVertexInputInfo::RES_MAX);
		key.vertex_input.binding_count   = static_cast<uint8_t>(vs_input_info.buffers_num);
		key.vertex_input.attribute_count = static_cast<uint8_t>(vs_input_info.resources_num);
		for (int binding = 0; binding < vs_input_info.buffers_num; binding++) {
			const auto& buffer = vs_input_info.buffers[binding];
			key.vertex_input.bindings[binding] = {.stride   = buffer.stride,
			                                      .instance = buffer.fetch_index != 0};
		}
		for (int attribute = 0; attribute < vs_input_info.resources_num; attribute++) {
			const auto binding = vs_input_info.resources_dst[attribute].buffer_index;
			EXIT_IF(binding < 0 || binding >= vs_input_info.buffers_num);
			key.vertex_input.attributes[attribute] = {
			    .offset = static_cast<uint32_t>(vs_input_info.resources[attribute].Base48() -
			                                    vs_input_info.buffers[binding].addr),
			    .binding = static_cast<uint8_t>(binding),
			};
		}
	}

	return PollPipeline(m_graphics_pipelines, m_pending_graphics, key, [&] {
		if (graphics_debug_dump_enabled()) {
			ShaderDbgDumpInputInfo(vs_input_info);
			if (ps_active) {
				ShaderDbgDumpInputInfo(*ps_input_info);
			}
			LOGF("PipelineTrace: shader modules VS=%" PRIu64 " module=%p PS=%" PRIu64 " module=%p\n",
			     vs_id, static_cast<void*>(vertex_program.module), ps_id,
			     static_cast<void*>(pixel_program.module));
		}
		LogPipelineTrace("CreatePipelineInternal begin", vs_id, ps_id);
		auto job          = std::make_shared<PipelineJob>();
		job->graphics     = &m_graphics;
		job->driver_cache = coverage_replay ? nullptr : m_driver_cache;
		job->rendering    = key.rendering;
		job->vertex_input = key.vertex_input;
		EXIT_IF(vertex_info.size() > job->vertex_info.size());
		job->vertex_count = static_cast<uint32_t>(vertex_info.size());
		std::copy(vertex_info.begin(), vertex_info.end(), job->vertex_info.begin());
		if (ps_active) {
			job->pixel_info = *ps_input_info;
		}
		job->programs      = programs;
		job->static_params = key.static_params;
		return job;
	}, /*blocking=*/m_graphics_readiness.BlockGraphicsPipeline(coverage_replay),
	   coverage_replay ? nullptr : &command.GetContext().GetCommandScheduler(),
	   /*optional_probe=*/coverage_replay);
}

PipelineCache::Pipeline&
PipelineCache::GetComputePipeline(const ShaderComputeInputInfo& input_info,
                                  const ShaderProgram&          compute_program) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Pipeline);
	KYTY_PROFILER_BLOCK("PipelineCache::CreatePipeline(Compute)", profiler::colors::RedA100);

	EXIT_IF(!compute_program);
	auto* pipeline = PollPipeline(m_compute_pipelines, m_pending_compute, compute_program.id, [&] {
		if (graphics_debug_dump_enabled()) {
			ShaderDbgDumpInputInfo(input_info);
		}
		EXIT_IF(!input_info.stage);
		auto job          = std::make_shared<PipelineJob>();
		job->graphics     = &m_graphics;
		job->driver_cache = m_driver_cache;
		job->compute      = true;
		job->program      = input_info.stage.program;
		job->module       = compute_program.module;
		return job;
	}, /*blocking=*/true);
	EXIT_IF(pipeline == nullptr);
	return *pipeline;
}

PipelineCache::Pipeline*
PipelineCache::TryGetMeshEmulationPipeline(const ShaderVertexInputInfo& mesh_input,
                                           const ShaderProgram&         mesh_program) {
	KYTY_PROFILER_BLOCK("PipelineCache::CreatePipeline(MeshEmulation)", profiler::colors::RedA100);
	EXIT_IF(!mesh_program || !mesh_input.stage ||
	        !mesh_input.stage.program->info.mesh_emulation);
	// Program ids are unique across stages, so emulated mesh programs share the compute map.
	return PollPipeline(m_compute_pipelines, m_pending_compute, mesh_program.id, [&] {
		auto job          = std::make_shared<PipelineJob>();
		job->graphics     = &m_graphics;
		job->driver_cache = m_driver_cache;
		job->compute      = true;
		job->program      = mesh_input.stage.program;
		job->module       = mesh_program.module;
		LOGF("Mesh emulation: compute pipeline MS=0x%016" PRIx64 " threads=%u vertices=%u "
		     "primitives=%u\n",
		     mesh_input.stage.program->shader_hash, mesh_input.mesh.threads_num[0],
		     mesh_input.mesh.max_vertices, mesh_input.mesh.max_primitives);
		return job;
	}, /*blocking=*/m_graphics_readiness.BlockEmulatedMeshPipeline());
}

PipelineCache::Pipeline&
PipelineCache::GetMeshEmulationPipeline(const ShaderVertexInputInfo& mesh_input,
                                        const ShaderProgram&         mesh_program) {
	EXIT_IF(!mesh_program || !mesh_input.stage ||
	        !mesh_input.stage.program->info.mesh_emulation);
	auto* pipeline = PollPipeline(m_compute_pipelines, m_pending_compute, mesh_program.id, [&] {
		auto job          = std::make_shared<PipelineJob>();
		job->graphics     = &m_graphics;
		job->driver_cache = m_driver_cache;
		job->compute      = true;
		job->program      = mesh_input.stage.program;
		job->module       = mesh_program.module;
		return job;
	}, /*blocking=*/true);
	EXIT_IF(pipeline == nullptr);
	return *pipeline;
}

} // namespace Libs::Graphics
