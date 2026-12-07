#include "loader/gamePatch.h"
#include "loader/astroPatchIdentity.h"
#include "loader/demonsSoulsIdle.h"
#include "loader/guestHostFunction.h"
#include "graphics/host_gpu/hostMemory.h"
#include "loader/ufc6EffectPatch.h"

#include "common/assert.h"
#include "common/stringUtils.h"
#include "common/virtualMemory.h"
#include "kernel/memory.h"
#include "loader/elf.h"
#include "loader/runtimeLinker.h"
#include "loader/systemContent.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

namespace Loader::GamePatch {

namespace {

constexpr uint64_t kPageSize = 0x4000;

struct Write {
	uint64_t             source_address = 0;
	uint64_t             target_address = 0;
	std::vector<uint8_t> off;
	std::vector<uint8_t> on;
};

struct Plan {
	std::string              title_id;
	std::string              version;
	std::string              process;
	std::vector<Write>       writes;
	std::vector<std::string> mod_names;
	std::vector<uint64_t>    cave_pages;
};

using Json = nlohmann::json;

std::unique_ptr<Plan> g_pending_plan;
std::vector<uint64_t> g_applied_cave_pages;

// Versioned, bounded #940 camera acquisition. Guest owns one sampled
// transaction until this callback returns; no asynchronous guest-memory reads.
constexpr uint64_t kCameraTraceDataOffset = 0x08008000ull;
constexpr size_t kCameraTraceHeader = 64;
constexpr size_t kCameraTraceStride = 320;
constexpr size_t kCameraTraceSize = kCameraTraceHeader + 8 * kCameraTraceStride;
constexpr std::array<uint8_t, 8> kCameraTraceMagic {'D','S','C','A','M','9','4','0'};
std::mutex g_camera_trace_mutex;
uint64_t g_camera_trace_address = 0;

static void KYTY_SYSV_ABI ReportCameraTrace(uint64_t address) {
	std::lock_guard lock(g_camera_trace_mutex);
	if (address == 0 || address != g_camera_trace_address ||
	    !Libs::Graphics::HostMemoryRangeIsReadable(address, kCameraTraceSize)) return;
	std::array<uint8_t, kCameraTraceSize> bytes {};
	std::memcpy(bytes.data(), reinterpret_cast<const void*>(address), bytes.size());
	if (!std::equal(kCameraTraceMagic.begin(), kCameraTraceMagic.end(), bytes.begin())) return;
	auto word = [&](size_t offset) {
		uint64_t value = 0;
		std::memcpy(&value, bytes.data()+offset, sizeof(value));
		return static_cast<unsigned long long>(value);
	};
	const auto context = word(24), seq = word(32), mask = word(40), object = word(48);
	if (!context || !object || !seq || (mask & ~255ull) || !(mask & 128)) return;
	const auto now = static_cast<unsigned long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
	constexpr char digits[] = "0123456789abcdef";
	std::array<char, 2*kCameraTraceStride+1> hex {};
	for (unsigned stage=0; stage<8; ++stage) {
		if (!(mask & (1ull << stage))) continue;
		const auto* src = bytes.data()+kCameraTraceHeader+stage*kCameraTraceStride;
		for (size_t i=0; i<kCameraTraceStride; ++i) {
			hex[2*i]=digits[src[i]>>4]; hex[2*i+1]=digits[src[i]&15];
		}
		std::printf("[DS_CAMERA940] seq=%llu ms=%llu ctx=%llx obj=%llx mask=%02llx stage=%u data=%s\n",
		            seq, now, context, object, mask, stage, hex.data());
	}
	std::fflush(stdout);
}

bool IsCameraTraceData(const Write& write) {
	return write.source_address == kCameraTraceDataOffset &&
	    write.on.size() == kCameraTraceSize &&
	    std::equal(kCameraTraceMagic.begin(), kCameraTraceMagic.end(), write.on.begin());
}

void BindCameraTrace(const Write& write) {
	if (!IsCameraTraceData(write)) return;
	const auto address = write.target_address;
	const uint64_t callback = GuestHost::AddressOf<&ReportCameraTrace>("DS camera causal sample 940");
	if (!callback) return;
	std::lock_guard lock(g_camera_trace_mutex);
	std::memcpy(reinterpret_cast<void*>(address+8), &callback, sizeof(callback));
	g_camera_trace_address = address;
	std::printf("[DS_CAMERA940] installed: 1/16 updates, same-context eight-stage raw snapshots; camera selector certified from #940 live trace\n");
}


bool Fail(std::string* error, std::string message) {
	*error = std::move(message);
	return false;
}

bool ParseBytes(const std::string& text, std::vector<uint8_t>* bytes) {
	if (text.empty() || (text.size() % 2) != 0) {
		return false;
	}

	bytes->resize(text.size() / 2);
	for (size_t index = 0; index < bytes->size(); index++) {
		(*bytes)[index] = static_cast<uint8_t>(std::stoul(text.substr(index * 2, 2), nullptr, 16));
	}
	return true;
}

bool LoadPlan(const std::filesystem::path& path, Plan* plan, std::string* error) {
	std::ifstream file(path, std::ios::binary);
	if (!file) {
		return Fail(error, "could not read cheat file");
	}

	const auto root = Json::parse(file, nullptr, false);
	if (!root.is_object() || !root.contains("id") || !root.contains("version") ||
	    !root.contains("process") || !root.contains("mods")) {
		return Fail(error, "expected a GoldHEN-style mods JSON file");
	}
	plan->title_id = root["id"].get<std::string>();
	plan->version  = root["version"].get<std::string>();
	plan->process  = root["process"].get<std::string>();

	for (const auto& mod: root["mods"]) {
		if (!mod.value("enabled", true)) {
			continue;
		}
		const auto name = mod["name"].get<std::string>();
		plan->mod_names.push_back(name);
		for (const auto& entry: mod["memory"]) {
			Write write;
			write.source_address = std::stoull(entry["offset"].get<std::string>(), nullptr, 16);
			if (!ParseBytes(entry["off"].get<std::string>(), &write.off) ||
			    !ParseBytes(entry["on"].get<std::string>(), &write.on) ||
			    write.off.size() != write.on.size()) {
				return Fail(error, "invalid mod memory bytes");
			}
			plan->writes.push_back(std::move(write));
		}
	}
	return true;
}

// Never treat a signature sentinel as a general version bypass.
bool IsSignatureCheckedUfc6CrowdPatch(const Plan& plan) {
    return Ufc6Effects::Validate(plan.title_id, plan.process, plan.version, plan.mod_names.size(), plan.writes);
}

bool ValidateGame(const Plan& plan, const Program* main_program, std::string* error) {
	if (main_program == nullptr || main_program->base_vaddr == 0) {
		return Fail(error, "main executable is not loaded");
	}
	std::string title_id;
	std::string version;
	if (!SystemContentParamSfoGetString("TITLE_ID", &title_id) ||
	    !SystemContentParamSfoGetString("APP_VER", &version) ||
	    !Common::EqualNoCase(main_program->file_name.filename().string(), plan.process) ||
	    !Common::EqualNoCase(title_id, plan.title_id) ||
	    (version != plan.version && !IsSignatureCheckedUfc6CrowdPatch(plan))) {
		return Fail(error, "cheat file does not match the loaded game");
	}
	return true;
}

void Translate(const Program& program, uint64_t source_base, uint64_t source_address,
               uint64_t* target_address) {
	if (source_address >= source_base) {
		*target_address = program.base_vaddr + source_address - source_base;
		return;
	}
	*target_address = program.base_vaddr - (source_base - source_address);
}

bool IsInsideProgram(const Program& program, uint64_t address, size_t size) {
	return size != 0 && address >= program.base_vaddr &&
	       address + size <= program.base_vaddr + program.mapped_size;
}

bool IsZero(const std::vector<uint8_t>& bytes) {
	return std::all_of(bytes.begin(), bytes.end(), [](uint8_t byte) { return byte == 0; });
}

bool TranslateAndValidate(Plan* plan, const Program& program, uint64_t source_base) {
	for (auto& write: plan->writes) {
		Translate(program, source_base, write.source_address, &write.target_address);
		// The DS camera helper must be in a separately allocated executable page.
		// Refuse even an otherwise matching module if its reserved span grew.
		if (plan->title_id == "PPSA01341" && IsZero(write.off)) {
			// Reserve the complete idle-worker page, including the legacy
			// camera location. The new camera page must remain external.
			if (write.source_address >= DemonsSoulsIdle::CaveOffset &&
			    write.source_address < DemonsSoulsIdle::CameraCaveOffset) return false;
			if (write.source_address == DemonsSoulsIdle::CameraCaveOffset &&
			    (write.off.size() > DemonsSoulsIdle::CaveSize ||
			     source_base != 0 || program.mapped_size > DemonsSoulsIdle::CameraCaveOffset)) return false;
			if (write.source_address == kCameraTraceDataOffset &&
			    (!IsCameraTraceData(write) || source_base != 0 ||
			     program.mapped_size > kCameraTraceDataOffset)) return false;
		}
		if (!IsZero(write.off) &&
		    (!IsInsideProgram(program, write.target_address, write.off.size()) ||
		     std::memcmp(reinterpret_cast<const void*>(write.target_address), write.off.data(),
		                 write.off.size()) != 0)) {
			return false;
		}
	}
	return true;
}

bool Matches(Plan* plan, const Program& program, uint64_t* source_base) {
	const auto anchor = std::find_if(plan->writes.begin(), plan->writes.end(),
	                                 [](const Write& write) { return !IsZero(write.off); });
	if (anchor == plan->writes.end() || program.mapped_size < anchor->off.size()) {
		return false;
	}

	const auto* ehdr = program.elf->GetEhdr();
	const auto* phdr = program.elf->GetPhdr();
	for (Elf64_Half index = 0; index < ehdr->e_phnum; index++) {
		const auto& segment = phdr[index];
		if ((segment.p_type != PT_LOAD && segment.p_type != PT_OS_RELRO) ||
		    segment.p_filesz < anchor->off.size()) {
			continue;
		}

		const auto* begin = reinterpret_cast<const uint8_t*>(program.base_vaddr + segment.p_vaddr);
		const auto* end   = begin + segment.p_filesz;
		for (auto* current = begin; current < end;) {
			const auto* found = std::search(current, end, anchor->off.begin(), anchor->off.end());
			if (found == end) {
				break;
			}
			const auto rva = static_cast<uint64_t>(found - begin) + segment.p_vaddr;
			if (anchor->source_address >= rva) {
				*source_base = anchor->source_address - rva;
				if (TranslateAndValidate(plan, program, *source_base)) {
					return true;
				}
			}
			current = found + 1;
		}
	}
	return false;
}

void ReleaseCaves(std::vector<uint64_t>* cave_pages) {
	for (auto page = cave_pages->rbegin(); page != cave_pages->rend(); ++page) {
		EXIT_IF(!Libs::LibKernel::Memory::FreeGuestMemory(*page, kPageSize));
	}
	cave_pages->clear();
}

bool AllocateCave(Plan* plan, const Program& program, std::string* error) {
	std::vector<uint64_t> pages;
	for (const auto& write: plan->writes) {
		if (IsInsideProgram(program, write.target_address, write.off.size())) {
			continue;
		}
		if (!IsZero(write.off)) {
			return Fail(error, "non-zero write is outside the matched module");
		}

		const auto write_end = write.target_address + write.off.size();
		for (auto page = write.target_address & ~(kPageSize - 1); page < write_end;
		     page += kPageSize) {
			if (std::find(pages.begin(), pages.end(), page) == pages.end()) {
				pages.push_back(page);
			}
		}
	}

	for (const auto page: pages) {
		const bool trace_data = plan->title_id == "PPSA01341" &&
		    std::any_of(plan->writes.begin(), plan->writes.end(), [&](const Write& w) {
		        return IsCameraTraceData(w) && w.target_address == page;
		    });
		const auto allocated = Libs::LibKernel::Memory::AllocateRuntimeMemory(
		    page, kPageSize, trace_data ? Common::VirtualMemory::Mode::ReadWrite :
		        Common::VirtualMemory::Mode::ExecuteReadWrite,
		    trace_data ? "ds_camera_trace_data" : "game_cheat_code_cave", true);
		if (allocated != page) {
			if (allocated != 0) {
				Libs::LibKernel::Memory::FreeGuestMemory(allocated, kPageSize);
			}
			ReleaseCaves(&plan->cave_pages);
			return Fail(error, "could not allocate code-cave page");
		}
		plan->cave_pages.push_back(page);
	}
	return true;
}

bool ApplyWrites(Plan* plan, const Program& program, std::string* error) {
	if (!AllocateCave(plan, program, error)) {
		return false;
	}

	for (int external = 1; external >= 0; external--) {
		for (const auto& write: plan->writes) {
			if (static_cast<int>(
			        !IsInsideProgram(program, write.target_address, write.on.size())) != external) {
				continue;
			}
			std::memcpy(reinterpret_cast<void*>(write.target_address), write.on.data(),
			            write.on.size());
			if (external && plan->title_id == "PPSA01341" && IsCameraTraceData(write)) {
				BindCameraTrace(write);
				continue; // data page is not executable
			}
			if (!Common::VirtualMemory::FlushInstructionCache(write.target_address,
			                                                  write.on.size())) {
				return Fail(error, "could not finalize cheat write");
			}
		}
	}
	return true;
}

} // namespace

bool Apply(const std::filesystem::path& plan_path, Program* main_program,
           const std::vector<Program*>& programs) {
	Plan        plan;
	std::string error;
	if (!LoadPlan(plan_path, &plan, &error) || !ValidateGame(plan, main_program, &error)) {
		::printf("Game cheat error: %s\n", error.c_str());
		return false;
	}
	if (plan.writes.empty()) {
		return true;
	}

	g_pending_plan = std::make_unique<Plan>(std::move(plan));
	for (auto* program: programs) {
		if (!ApplyPending(program)) {
			return false;
		}
		if (g_pending_plan == nullptr) {
			return true;
		}
	}
	::printf("Game cheat: waiting for the matching module\n");
	return true;
}

bool ApplyPending(Program* program) {
	uint64_t source_base = 0;
	if (g_pending_plan == nullptr || program == nullptr || program->elf == nullptr ||
	    !Matches(g_pending_plan.get(), *program, &source_base)) {
		return true;
	}
	::printf("Game cheat: matched %s with source base 0x%llx\n",
	         program->file_name.filename().string().c_str(),
	         static_cast<unsigned long long>(source_base));

	std::string error;
	if (!ApplyWrites(g_pending_plan.get(), *program, &error)) {
		ReleaseCaves(&g_pending_plan->cave_pages);
		g_pending_plan.reset();
		::printf("Game cheat error: %s\n", error.c_str());
		return false;
	}

	for (const auto& name: g_pending_plan->mod_names) {
		::printf("Successfully applied cheat: %s\n", name.c_str());
	}
	if (g_pending_plan->title_id == "PPSA21564") {
		const bool non_tiled = Loader::AstroPatchIdentity::ContainsNonTiled(
		    g_pending_plan->title_id, g_pending_plan->version, g_pending_plan->writes);
		Loader::AstroPatchIdentity::non_tiled_applied.store(non_tiled, std::memory_order_release);
		::printf("[ASTRO_PASS_POLICY] non_tiled=%u same_layout_reopen_sync=%u\n", unsigned(non_tiled), unsigned(non_tiled));
		::printf("[ASTRO_PATCH_ID] mods=%zu writes=%zu enabled_writes_fnv64=%016llx\n",
		         g_pending_plan->mod_names.size(), g_pending_plan->writes.size(),
		         static_cast<unsigned long long>(Loader::AstroPatchIdentity::Fingerprint(g_pending_plan->writes)));
	}
	g_applied_cave_pages = std::move(g_pending_plan->cave_pages);
	g_pending_plan.reset();
	return true;
}

void Clear() {
	Loader::AstroPatchIdentity::ResetNonTiled();
	{ std::lock_guard lock(g_camera_trace_mutex); g_camera_trace_address = 0; }
	if (g_pending_plan != nullptr) {
		ReleaseCaves(&g_pending_plan->cave_pages);
	}
	g_pending_plan.reset();
	ReleaseCaves(&g_applied_cave_pages);
}

} // namespace Loader::GamePatch
