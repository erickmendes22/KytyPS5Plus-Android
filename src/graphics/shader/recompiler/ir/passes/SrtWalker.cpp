#include "kernel/addressFold.h"
#include "graphics/host_gpu/renderer/ufcPerf.h"
#include "graphics/shader/recompiler/ir/passes/SrtWalker.h"
#include "graphics/shader/recompiler/ir/passes/srtInvariantGuards.h"
#include "graphics/host_gpu/renderer/demonsMixedSrtCopy.h"
#include "graphics/host_gpu/renderer/demonsSrtHotPolicy.h"
#include "graphics/shader/recompiler/ir/passes/SrtCleanReplay.h"

#include "common/abi.h"
#include "common/assert.h"
#include "common/hostArch.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"
#include "graphics/shader/demonsPcRenderParity.h"

#if KYTY_HOST_X86
#include <xbyak/xbyak.h>
#endif

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <map>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace Libs::Graphics::ShaderRecompiler::IR {

namespace {

// Guest memory starts at HOST_SYSTEM_MANAGED_MIN (memoryAddressSpace.inc), so a table pointer or an
// ordinary read below it comes from a null table pointer. The walker reaches such reads when it
// follows both sides of a branch it cannot decide, so read zero there instead of faulting the host.
constexpr uint64_t GUEST_MEMORY_MIN = 0x40000;

bool ExtendedScalarRunsEnabled() {
    // Optional captures and nested runs can spend extra time on refused proofs.
    // Keep their admission off until a device capture validates their net cost.
    static const bool enabled = [] {
        const char* value = std::getenv("KYTY_DS_SRT_EXTENDED_BATCH");
        return value != nullptr && value[0] == '1' && value[1] == '\0';
    }();
    return enabled;
}

} // namespace

const char*& SpecializationTraceSite() {
	thread_local const char* site = nullptr;
	return site;
}

namespace {

std::atomic<SrtHostRead> g_host_read {nullptr};

// The read log of the materialization running on this thread (ScopedSrtReadLog), and the
// runtime whose readers the logging wrappers forward to.
thread_local SrtReadLog*       t_read_log    = nullptr;
thread_local const SrtRuntime* t_read_source = nullptr;

constexpr uint32_t NoEntry  = UINT32_MAX;
constexpr uint64_t LogPage  = 4096;

// Appends one access, or extends the last successful access of the same kind when this one
// continues it on the same 4 KiB page (one re-read per table row instead of one per dword).
void LogAccess(SrtReadLog::Kind kind, uint64_t address, const void* data, size_t bytes, bool ok) {
	auto* log = t_read_log;
	if (log == nullptr || !log->complete) return;
	const bool has_values = ok && kind != SrtReadLog::Kind::Mapped;
	// Exact replay can never validate failed/host reads or oversized scalar
	// accesses. A replay can opt in to checking unmapped reads that returned zero.
	if (!log->merge_adjacent &&
	    ((!ok && !(kind == SrtReadLog::Kind::Mapped && log->capture_unmapped)) ||
	     kind == SrtReadLog::Kind::Host || address > UINT64_MAX - bytes ||
	     (has_values && (bytes > 64 || (bytes & 3u) != 0)))) {
		log->complete = false;
		return;
	}
	if (bytes == 0 || bytes > UINT32_MAX ||
	    (!log->merge_adjacent && log->entries.size() >= 1024) ||
	    (has_values && log->values.size() + bytes > log->max_value_bytes)) {
		log->complete = false;
		return;
	}
	auto& last = log->last_entry[static_cast<size_t>(kind)];
	if (log->merge_adjacent && ok && last != NoEntry) {
		auto& entry = log->entries[last];
		const bool contiguous = entry.ok && entry.address + entry.bytes == address &&
		                        entry.address / LogPage == (address + bytes - 1) / LogPage;
		const bool values_at_end = !has_values || entry.value_offset + entry.bytes == log->values.size();
		if (contiguous && values_at_end) {
			if (has_values) {
				const auto* begin = static_cast<const uint8_t*>(data);
				log->values.insert(log->values.end(), begin, begin + bytes);
			}
			entry.bytes += static_cast<uint32_t>(bytes);
			return;
		}
	}
	SrtReadLog::Entry entry {.address = address, .bytes = static_cast<uint32_t>(bytes),
	                         .value_offset = static_cast<uint32_t>(log->values.size()), .kind = kind, .ok = ok};
	if (has_values) {
		const auto* begin = static_cast<const uint8_t*>(data);
		log->values.insert(log->values.end(), begin, begin + bytes);
	}
	last = static_cast<uint32_t>(log->entries.size());
	log->entries.push_back(entry);
}

thread_local SrtThreadReader t_thread_reader   = nullptr;
thread_local void*           t_thread_userdata = nullptr;
thread_local bool            t_thread_failed   = false;

void HostReadUnlogged(uint64_t address, void* data, size_t size) {
	if (t_thread_reader != nullptr) {
		if (!t_thread_reader(t_thread_userdata, address, data, size)) {
			std::memset(data, 0, size);
			t_thread_failed = true;
		}
		return;
	}
	if (const auto read = g_host_read.load(std::memory_order_relaxed); read != nullptr) {
		read(address, data, size);
	} else {
		std::memcpy(data, reinterpret_cast<const void*>(address), size);
	}
}

void HostRead(uint64_t address, void* data, size_t size) {
	HostReadUnlogged(address, data, size);
	if (t_read_log != nullptr) LogAccess(SrtReadLog::Kind::Host, address, data, size, true);
}

void NoteUserDataRead(size_t index) {
	if (!t_read_log) return;
	if (t_read_log->merge_adjacent) {
		t_read_log->NoteUserData(index);
	} else if (t_read_log->capture_exact_user_data) {
		if (index >= 64) t_read_log->complete = false;
		else t_read_log->exact_user_data_mask |= uint64_t{1} << index;
	}
}

bool LoggedSpecRead(void* userdata, uint64_t address, std::span<uint32_t> values) {
	EXIT_IF(t_read_source == nullptr);
	const bool ok = t_read_source->read_specialization_memory(userdata, address, values);
	LogAccess(SrtReadLog::Kind::Spec, address, values.data(), values.size_bytes(), ok);
	return ok;
}

bool LoggedOrdinaryRead(void* userdata, uint64_t address, std::span<uint32_t> values) {
	EXIT_IF(t_read_source == nullptr);
	const bool ok = t_read_source->read_memory(userdata, address, values);
	LogAccess(SrtReadLog::Kind::Ordinary, address, values.data(), values.size_bytes(), ok);
	return ok;
}

bool LoggedBranchRead(void* userdata, uint64_t address, std::span<uint32_t> values) {
	EXIT_IF(t_read_source == nullptr);
	const bool ok = t_read_source->read_branch_memory(userdata, address, values);
	LogAccess(SrtReadLog::Kind::Branch, address, values.data(), values.size_bytes(), ok);
	return ok;
}

bool LoggedMapped(uint64_t address, uint64_t size) {
	EXIT_IF(t_read_source == nullptr);
	const bool ok = t_read_source->mapped(address, size);
	LogAccess(SrtReadLog::Kind::Mapped, address, nullptr, size, ok);
	return ok;
}

} // namespace

ScopedSrtThreadReader::ScopedSrtThreadReader(SrtThreadReader reader, void* userdata)
    : m_previous_reader(t_thread_reader), m_previous_userdata(t_thread_userdata), m_previous_failed(t_thread_failed) {
	t_thread_reader   = reader;
	t_thread_userdata = userdata;
	t_thread_failed   = false;
}

ScopedSrtThreadReader::~ScopedSrtThreadReader() {
	t_thread_reader   = m_previous_reader;
	t_thread_userdata = m_previous_userdata;
	t_thread_failed   = m_previous_failed;
}

bool SrtThreadReaderActive() {
	return t_thread_reader != nullptr;
}

bool ScopedSrtThreadReader::Failed() const {
	return t_thread_failed;
}

void SrtReadLog::Clear() {
	entries.clear();
	values.clear();
    producer_samplers.clear();
	user_data_words.clear();
	exact_user_data_mask = 0;
	last_entry.fill(NoEntry);
	complete = true;
}

void SrtReadLog::NoteUserData(size_t index) {
	const auto word = index / 64u;
	if (word >= user_data_words.size()) user_data_words.resize(word + 1u, 0u);
	user_data_words[word] |= uint64_t {1} << (index % 64u);
}

ScopedSrtReadLog::ScopedSrtReadLog(SrtReadLog& log, const SrtRuntime& source, bool record_ordinary)
    : m_previous_log(t_read_log), m_previous_source(t_read_source), m_source(source), m_record_ordinary(record_ordinary) {
	log.Clear();
	log.merge_adjacent = source.read_clean_memory == nullptr;
	// An ordinary reader of the caller's would be an unlogged input.
	if (source.read_memory != nullptr && !record_ordinary) log.complete = false;
	t_read_log    = &log;
	t_read_source = &m_source;
}

ScopedSrtReadLog::~ScopedSrtReadLog() {
	t_read_log    = m_previous_log;
	t_read_source = m_previous_source;
}

SrtRuntime ScopedSrtReadLog::Runtime() const {
	auto runtime = m_source;
	if (m_record_ordinary && runtime.read_memory != nullptr) runtime.read_memory = LoggedOrdinaryRead;
	if (runtime.read_specialization_memory != nullptr) runtime.read_specialization_memory = LoggedSpecRead;
	if (runtime.read_branch_memory != nullptr) runtime.read_branch_memory = LoggedBranchRead;
	if (runtime.mapped != nullptr) runtime.mapped = LoggedMapped;
	return runtime;
}

bool SrtReadLogMatches(const SrtReadLog& log, const SrtRuntime& runtime,
                       const CleanSrtReplayPlan* compiled, bool* clean_read_refused) {
	if (!log.complete || (log.capture_unmapped && !runtime.mapped)) return false;
    // Check the current certified singleton, not the producer's output via
    // a dirty backing reader. Keep independent CPU reads in the ordinary
    // compiled batch. Missing/changed certificates never reuse stale values.
    if (!log.producer_samplers.empty()) {
        if (!runtime.read_clean_memory || !runtime.mapped || log.merge_adjacent) return false;
        thread_local ProducerSamplerDomain::Samplers candidates;
        for (const auto& witness : log.producer_samplers) {
            if (!witness.Matches(runtime.mapped,
                    [&](uint64_t address, auto& output) {
                        return runtime.get_producer_sampler_mirror &&
                            runtime.get_producer_sampler_mirror(address, output);
                    }, [&](uint64_t address, auto& output) {
                        return runtime.read_clean_memory(runtime.userdata, address, output);
                    }, candidates)) return false;
        }
    }
	if (runtime.read_clean_memory != nullptr) {
		bool refused_for_replay = false;
		auto* refusal = clean_read_refused;
		if (runtime.read_completed_ordinary != nullptr) {
			if (refusal == nullptr) refusal = &refused_for_replay;
			*refusal = false;
		}
		const auto read = [&](uint64_t address, std::span<uint32_t> words) {
			const bool ok = runtime.read_clean_memory(runtime.userdata, address, words);
			if (!ok && refusal) *refusal = true;
			return ok;
		};
		const auto mapped = [&](uint64_t address, uint64_t bytes) {
			return runtime.mapped != nullptr && runtime.mapped(address, bytes);
		};
		if(compiled&&compiled->batch.valid&&runtime.compare_clean_batch&&compiled->batch_retry.Ready()){
			using Result=::Common::SrtBatchCompare::Result;
			using namespace ::Libs::Graphics::UfcPerf;
			const auto result=runtime.compare_clean_batch(compiled->batch,log.values);
			if(result!=Result::Refused){
				compiled->batch_retry.Success();
				NoteFastPath(FastPath::SrtBatchComparisons);
				NoteFastPath(FastPath::SrtBatchParts,compiled->batch.source_parts);
				NoteFastPath(FastPath::SrtBatchGroups,compiled->batch.groups.size());
				return result==Result::Equal;
			}
			compiled->batch_retry.Failure();
			NoteFastPath(FastPath::SrtBatchRefused);
		}
		bool matches = false;
		if (compiled != nullptr && compiled->valid && runtime.read_clean_run != nullptr) {
			matches = MatchCompiledCleanSrtLog(log, *compiled, read, mapped,
			    [&](uint64_t address, std::span<uint32_t> words) {
				    using namespace ::Libs::Graphics::UfcPerf;
				    NoteFastPath(FastPath::MemoWideAttempts);
				    const bool ok = runtime.read_clean_run(runtime.userdata, address, words);
				    if (ok) {
					    NoteFastPath(FastPath::MemoWideReads);
					    NoteFastPath(FastPath::MemoWideWords, words.size());
				    }
				    return ok;
			    });
		} else {
			matches = MatchCleanSrtLog(log, read, mapped);
		}
		if (matches || runtime.read_completed_ordinary == nullptr || !*refusal) return matches;

		// A clean union may span clean backing and completed native bytes. Retry
		// the exact original ranges in order, and only use the completed reader
		// for ordinary scalar values. Both readers must be non-publishing.
		*refusal = false;
		if (log.merge_adjacent) return false;
		std::array<uint32_t, 16> words;
		using Kind = SrtReadLog::Kind;
		for (const auto& entry: log.entries) {
			if (!entry.ok || entry.bytes == 0 || entry.address > UINT64_MAX - entry.bytes) return false;
			if (entry.kind == Kind::Mapped) {
				if (!mapped(entry.address, entry.bytes)) return false;
				continue;
			}
			if ((entry.kind != Kind::Ordinary && entry.kind != Kind::Spec && entry.kind != Kind::Branch) ||
			    entry.bytes > sizeof(words) || (entry.bytes & 3u) != 0 ||
			    entry.value_offset > log.values.size() || entry.bytes > log.values.size() - entry.value_offset)
				return false;
			const auto target = std::span(words).first(entry.bytes / 4);
			if (!runtime.read_clean_memory(runtime.userdata, entry.address, target)) {
				if (entry.kind != Kind::Ordinary ||
				    !runtime.read_completed_ordinary(runtime.userdata, entry.address, target)) {
					*refusal = true;
					return false;
				}
				::Libs::Graphics::UfcPerf::NoteFastPath(::Libs::Graphics::UfcPerf::FastPath::MemoCompletedRead);
			}
			if (std::memcmp(words.data(), log.values.data() + entry.value_offset, entry.bytes) != 0) return false;
		}
		return true;
	}
	thread_local std::vector<uint32_t> scratch;
	for (const auto& entry: log.entries) {
		if (entry.kind == SrtReadLog::Kind::Mapped) {
			if (runtime.mapped == nullptr || runtime.mapped(entry.address, entry.bytes) != entry.ok) return false;
			continue;
		}
		scratch.resize((entry.bytes + 3u) / 4u);
		bool ok = true;
		switch (entry.kind) {
			case SrtReadLog::Kind::Host: HostReadUnlogged(entry.address, scratch.data(), entry.bytes); break;
			case SrtReadLog::Kind::Spec:
				if (runtime.read_specialization_memory == nullptr || (entry.bytes & 3u) != 0u) return false;
				ok = runtime.read_specialization_memory(runtime.userdata, entry.address,
				                                        std::span(scratch).first(entry.bytes / 4u));
				break;
			case SrtReadLog::Kind::Branch:
				if (runtime.read_branch_memory == nullptr || (entry.bytes & 3u) != 0u) return false;
				ok = runtime.read_branch_memory(runtime.userdata, entry.address,
				                                std::span(scratch).first(entry.bytes / 4u));
				break;
			case SrtReadLog::Kind::Ordinary:
				if (runtime.read_memory == nullptr || (entry.bytes & 3u) != 0u) return false;
				ok = runtime.read_memory(runtime.userdata, entry.address,
				                         std::span(scratch).first(entry.bytes / 4u));
				break;
			case SrtReadLog::Kind::Mapped: break;
		}
		if (ok != entry.ok) return false;
		if (ok && std::memcmp(scratch.data(), log.values.data() + entry.value_offset, entry.bytes) != 0) {
			return false;
		}
	}
	return true;
}

void SetSrtHostRead(SrtHostRead read) {
	g_host_read.store(read, std::memory_order_relaxed);
}

SrtRuntime SrtReadCapture::ObservedRuntime() {
	auto runtime = m_source;
	runtime.userdata = this;
	const bool extended = ExtendedScalarRunsEnabled();
	runtime.read_scalar_run = extended && m_source.read_scalar_run != nullptr ? ReadScalarRun : nullptr;
	runtime.read_clean_run = extended && m_source.read_clean_run != nullptr ? ReadCleanRun : nullptr;
	runtime.read_specialization_memory = m_source.read_specialization_memory != nullptr
	                                         ? ReadStrict : nullptr;
	runtime.read_memory = ReadOrdinary;
	runtime.read_branch_memory = m_source.read_branch_memory != nullptr ? ReadBranch : nullptr;
	return runtime;
}

bool SrtReadCapture::ReadStrict(void* userdata, uint64_t address, std::span<uint32_t> values) {
	auto& capture = *static_cast<SrtReadCapture*>(userdata);
	if (!capture.m_source.read_specialization_memory(capture.m_source.userdata, address, values)) {
		return false;
	}
	capture.m_ranges.emplace_back(address, values.size_bytes());
	return true;
}

bool SrtReadCapture::ReadBranch(void* userdata, uint64_t address, std::span<uint32_t> values) {
	auto& capture = *static_cast<SrtReadCapture*>(userdata);
	if (!capture.m_source.read_branch_memory(capture.m_source.userdata, address, values)) {
		return false;
	}
	capture.m_ranges.emplace_back(address, values.size_bytes());
	return true;
}

bool SrtReadCapture::ReadOrdinary(void* userdata, uint64_t address, std::span<uint32_t> values) {
	auto& capture = *static_cast<SrtReadCapture*>(userdata);
	if (capture.m_source.read_memory != nullptr) {
		if (!capture.m_source.read_memory(capture.m_source.userdata, address, values)) return false;
	} else if (address < GUEST_MEMORY_MIN) {
		std::ranges::fill(values, 0u);
		return true;
	} else {
		HostRead(address, values.data(), values.size_bytes());
	}
	capture.m_ranges.emplace_back(address, values.size_bytes());
	return true;
}

bool SrtReadCapture::ReadsHostMemory(const SrtRuntime& runtime) {
	return runtime.read_memory == ReadOrdinary &&
	       static_cast<const SrtReadCapture*>(runtime.userdata)->m_source.read_memory == nullptr;
}

bool SrtReadCapture::ReadScalarRun(void* userdata, uint64_t address, std::span<uint32_t> values) {
	auto& capture = *static_cast<SrtReadCapture*>(userdata);
	return capture.m_source.read_scalar_run(capture.m_source.userdata, address, values);
}

bool SrtReadCapture::ReadCleanRun(void* userdata, uint64_t address, std::span<uint32_t> values) {
	auto& capture = *static_cast<SrtReadCapture*>(userdata);
	return capture.m_source.read_clean_run(capture.m_source.userdata, address, values);
}

bool SrtReadCapture::CanBatchOrdinaryReads(const SrtRuntime& runtime) {
	if (t_read_log == nullptr) return true;
	if (runtime.read_memory == LoggedOrdinaryRead) {
		if (t_read_source == nullptr) return false;
		const auto* source = t_read_source;
		while (source->read_memory == ReadOrdinary)
			source = &static_cast<const SrtReadCapture*>(source->userdata)->m_source;
		// A capture of HostRead contributes Kind::Host as well as the outer
		// ordinary wrapper. A synthesized ordinary log cannot replace it.
		return source->read_memory != nullptr && source->read_memory != LoggedOrdinaryRead;
	}
	if (runtime.read_memory != ReadOrdinary) return false;
	return CanBatchOrdinaryReads(static_cast<const SrtReadCapture*>(runtime.userdata)->m_source);
}

bool SrtReadCapture::CapturesOrdinaryReads(const SrtRuntime& runtime) {
	if (runtime.read_memory == LoggedOrdinaryRead && t_read_source != nullptr)
		return CapturesOrdinaryReads(*t_read_source);
	return runtime.read_memory == ReadOrdinary;
}

void SrtReadCapture::ObserveOrdinaryRead(const SrtRuntime& runtime, uint64_t address, size_t bytes) {
	if (runtime.read_memory == LoggedOrdinaryRead && t_read_source != nullptr) {
		ObserveOrdinaryRead(*t_read_source, address, bytes);
		return;
	}
	if (runtime.read_memory != ReadOrdinary) return;
	auto& capture = *static_cast<SrtReadCapture*>(runtime.userdata);
	ObserveOrdinaryRead(capture.m_source, address, bytes);
	capture.m_ranges.emplace_back(address, bytes);
}

SrtRuntime CleanRuntime(SrtRuntime runtime) {
	runtime.read_scalar_run = nullptr;
	runtime.read_clean_run = nullptr;
	runtime.read_memory = runtime.read_specialization_memory != nullptr
	                          ? runtime.read_specialization_memory
	                          : +[](void*, uint64_t, std::span<uint32_t>) { return false; };
	return runtime;
}

SrtRuntime BranchRuntime(SrtRuntime runtime) {
	runtime.read_scalar_run = nullptr;
	runtime.read_clean_run = nullptr;
	EXIT_IF(runtime.read_branch_memory == nullptr);
	runtime.read_memory                = runtime.read_branch_memory;
	runtime.read_specialization_memory = runtime.read_branch_memory;
	return runtime;
}

namespace {

constexpr uint64_t AddressMask = 0x0000ffffffffffffull;

bool AddSignedAddress(uint64_t base, int64_t offset, uint64_t& result) {
	if (base > AddressMask) {
		return false;
	}
	if (offset < 0) {
		const auto magnitude = uint64_t {0} - static_cast<uint64_t>(offset);
		if (magnitude > base) {
			return false;
		}
		result = base - magnitude;
		return true;
	}
	const auto magnitude = static_cast<uint64_t>(offset);
	if (magnitude > AddressMask - base) {
		return false;
	}
	result = base + magnitude;
	return true;
}

bool IsRawRead(const ResourcePlan& values, const Inst& inst) {
	const auto op = inst.GetOpcode();
	if (op != ValueOpcode::LoadAddressU32 && op != ValueOpcode::ReadConstBuffer &&
	    op != ValueOpcode::LoadBufferU32) {
		return false;
	}
	const auto index = inst.Flags<MemoryFlags>().index;
	if (index >= values.memory_info.size()) {
		return false;
	}
	const auto& memory = values.memory_info[index];
	if (op != ValueOpcode::LoadBufferU32) {
		return (op == ValueOpcode::LoadAddressU32 && memory.kind == ResourceKind::ScalarAddress) ||
		       (op == ValueOpcode::ReadConstBuffer && memory.kind == ResourceKind::ScalarBuffer);
	}
	if (inst.NumArgs() != 5u || memory.kind != ResourceKind::Buffer || memory.typed ||
	    memory.formatted || memory.coherent || memory.data_bits != 32u ||
	    memory.data_dwords != 1u || memory.idxen || memory.offen || memory.offset != 0u ||
	    inst.Arg(4).GetType() != Type::U1) {
		return false;
	}
	for (uint32_t arg = 1; arg <= 3; ++arg) {
		if (inst.Arg(arg).Resolve() != Value(0u)) return false;
	}
	return true;
}

bool IsDescriptorHandle(ValueOpcode opcode) {
	switch (opcode) {
		case ValueOpcode::GetBufferResource:
		case ValueOpcode::GetAddressResource:
		case ValueOpcode::GetImageResource:
		case ValueOpcode::GetSamplerResource: return true;
		default: return false;
	}
}

bool IsRuntimeSelect(ValueOpcode op) {
	return op == ValueOpcode::SelectU1 || op == ValueOpcode::SelectU32 ||
	       op == ValueOpcode::SelectF32;
}

bool IsRuntimeUniformOp(ValueOpcode op) {
	switch (op) {
		case ValueOpcode::ConditionRef:
		case ValueOpcode::BitCastU32F32:
		case ValueOpcode::BitCastF32U32:
		case ValueOpcode::ConvertU32F32:
		case ValueOpcode::ConvertF32U32:
		case ValueOpcode::CompositeConstructU64:
		case ValueOpcode::CompositeExtractU64:
		case ValueOpcode::CompositeConstructU32x2:
		case ValueOpcode::CompositeExtractU32x2:
		case ValueOpcode::BitFieldInsert:
		case ValueOpcode::BitFieldUExtract:
		case ValueOpcode::BitFieldSExtract:
		case ValueOpcode::IAdd32:
		case ValueOpcode::IAdd64:
		case ValueOpcode::IAddCarry32:
		case ValueOpcode::ISub32:
		case ValueOpcode::ISub64:
		case ValueOpcode::IMul32:
		case ValueOpcode::IMul64:
		case ValueOpcode::UMulHi:
		case ValueOpcode::UMin32:
		case ValueOpcode::UMax32:
		case ValueOpcode::ShiftLeftLogical32:
		case ValueOpcode::ShiftLeftLogical64:
		case ValueOpcode::ShiftRightLogical32:
		case ValueOpcode::ShiftRightLogical64:
		case ValueOpcode::ShiftRightArithmetic32:
		case ValueOpcode::ShiftRightArithmetic64:
		case ValueOpcode::BitwiseAnd32:
		case ValueOpcode::BitwiseAnd64:
		case ValueOpcode::BitwiseOr32:
		case ValueOpcode::BitwiseXor32:
		case ValueOpcode::BitwiseNot32:
		case ValueOpcode::SelectU1:
		case ValueOpcode::SelectU32:
		case ValueOpcode::SelectF32:
		case ValueOpcode::ULessThan32:
		case ValueOpcode::ULessThanEqual32:
		case ValueOpcode::IEqual32:
		case ValueOpcode::IEqual64:
		case ValueOpcode::UGreaterThan32:
		case ValueOpcode::SGreaterThanEqual32:
		case ValueOpcode::INotEqual32:
		case ValueOpcode::INotEqual64:
		case ValueOpcode::LogicalOr:
		case ValueOpcode::LogicalAnd:
		case ValueOpcode::LogicalXor:
		case ValueOpcode::LogicalNot:
		case ValueOpcode::FPOrdLessThanEqual32:
		case ValueOpcode::FPOrdGreaterThanEqual32:
		case ValueOpcode::FPIsNan32:
		case ValueOpcode::FPMul32:
		case ValueOpcode::FPRecipIFlag32:
		case ValueOpcode::FPTrunc32: return true;
		default: return false;
	}
}

class RuntimeValidator {
public:
	explicit RuntimeValidator(const ResourcePlan& program, RuntimeValueType type,
	                          bool wave_uniform = false)
	    : m_program(program), m_type(type), m_wave_uniform(wave_uniform) {}

	bool Run(Value value) { return Validate(value); }

private:
	bool ValidateArguments(const Inst& inst, bool require_uniform) {
		for (size_t index = 0; index < inst.NumArgs(); index++) {
			if (!Validate(inst.Arg(index), require_uniform)) return false;
		}
		return true;
	}

	bool Validate(Value value, bool require_uniform = true) {
		value = value.Resolve();
		// Host floating-point evaluation does not model shader rounding/denormal modes.
		if (m_type != RuntimeValueType::Any &&
		    TypesOverlap(value.GetType(), Type::F16 | Type::F32 | Type::F32x2)) {
			return false;
		}
		const auto* inst = value.TryInstruction();
		if (inst == nullptr) {
			if (!require_uniform) return true;
			switch (value.GetType()) {
				case Type::U1:
				case Type::U8:
				case Type::U16:
				case Type::U32:
				case Type::U64:
				case Type::F32: return true;
				default: return false;
			}
		}
		if (require_uniform && !m_active_mask.IsEmpty() && value == m_active_mask) return true;
		// Integer-only dependency checks do not depend on the active EXEC mask.
		if (!require_uniform && m_validated_dependencies.contains(inst)) return true;
		if (!m_visiting.insert(inst).second) {
			return !require_uniform;
		}
		const auto finish = [&](bool valid) {
			m_visiting.erase(inst);
			if (valid && !require_uniform) m_validated_dependencies.insert(inst);
			return valid;
		};
		const auto op = inst->GetOpcode();
		if (m_type == RuntimeValueType::ImmutableInteger &&
		    (op == ValueOpcode::ReadConst || BufferAccessOf(op) != BufferAccess::None ||
		     AddressOpcodeInfoOf(op).access != AddressAccess::None ||
		     ImageOpcodeInfoOf(op).access != ImageAccess::None ||
		     SharedAccessOf(op) != SharedAccess::None)) {
			return finish(false);
		}
		if (op == ValueOpcode::ReadConst) {
			const auto slot = inst->NumArgs() == 2 ? inst->Arg(1).Resolve() : Value {};
			if (inst->NumArgs() != 2 || inst->Arg(0).Resolve().TryInstruction() == nullptr ||
			    inst->Arg(0).Resolve().TryInstruction()->GetOpcode() !=
			        ValueOpcode::GetSrtResource ||
			    !slot.IsImmediate() || slot.GetType() != Type::U32 ||
			    slot.U32() >= m_program.srt_reads.size()) {
				return finish(false);
			}
			if (m_type != RuntimeValueType::Any) {
				const auto active_mask = m_active_mask;
				m_active_mask          = {};
				const bool valid       = Validate(m_program.srt_reads[slot.U32()].value);
				m_active_mask          = active_mask;
				if (!valid) return finish(false);
			}
		}
		if (!require_uniform) return finish(ValidateArguments(*inst, false));
		if (!m_active_mask.IsEmpty() && IsRuntimeSelect(op) && inst->NumArgs() == 3 &&
		    inst->Arg(0).Resolve() == m_active_mask) {
			// Empty EXEC reads lane zero, so ignored operands still require integer types.
			if (m_type != RuntimeValueType::Any && !Validate(inst->Arg(2), false)) {
				return finish(false);
			}
			return finish(Validate(inst->Arg(1)));
		}
		if (op == ValueOpcode::UndefU1 || op == ValueOpcode::UndefU8 ||
		    op == ValueOpcode::UndefU16 || op == ValueOpcode::UndefU32 ||
		    op == ValueOpcode::UndefU64 || op == ValueOpcode::Void) {
			return finish(false);
		}
		if (op == ValueOpcode::GetUserData) {
			if (inst->NumArgs() != 1 || inst->Arg(0).GetType() != Type::ScalarReg) {
				return finish(false);
			}
			const auto reg = RegIndex(inst->Arg(0).ScalarRegister());
			if (reg < m_program.user_data_base ||
			    reg - m_program.user_data_base >= m_program.user_data_count) {
				return finish(false);
			}
			return finish(true);
		}
		if (op == ValueOpcode::GetShaderBase) {
			if (inst->NumArgs() != 0) {
				return finish(false);
			}
			return finish(true);
		}
		if (m_wave_uniform && op == ValueOpcode::GetBuiltin) {
			const auto axis = inst->NumArgs() == 2u ? inst->Arg(1).Resolve() : Value {};
			return finish(m_program.stage == ShaderType::Compute && inst->NumArgs() == 2u &&
			              inst->Arg(0) == Value(static_cast<uint32_t>(StageInputKind::WorkgroupId)) &&
			              axis.IsImmediate() && axis.GetType() == Type::U32 && axis.U32() < 3u);
		}
		if (op == ValueOpcode::Phi) {
			if (m_type != RuntimeValueType::Any && !ValidateArguments(*inst, false)) {
				return finish(false);
			}
			const auto invariant = ResolveInvariantPhi(m_program, value);
			if (invariant.IsEmpty()) {
				return finish(false);
			}
			return finish(Validate(invariant));
		}
		if (op == ValueOpcode::ReadFirstLane) {
			if (inst->NumArgs() != 2 || inst->Arg(0).GetType() != Type::U32 ||
			    inst->Arg(1).GetType() != Type::U1) {
				return finish(false);
			}
			if (m_type != RuntimeValueType::Any && !Validate(inst->Arg(1), false)) {
				return finish(false);
			}
			const auto active_mask = m_active_mask;
			m_active_mask          = inst->Arg(1).Resolve();
			const bool valid       = Validate(inst->Arg(0));
			m_active_mask          = active_mask;
			return finish(valid);
		}
		if (op == ValueOpcode::GetSrtResource) {
			if (inst->NumArgs() != 0) {
				return finish(false);
			}
			return finish(true);
		}
		if (op == ValueOpcode::LoadAddressU32 || op == ValueOpcode::ReadConstBuffer ||
		    op == ValueOpcode::LoadBufferU32) {
			const auto  expected = op == ValueOpcode::LoadAddressU32
			                           ? ValueOpcode::GetAddressResource
			                           : ValueOpcode::GetBufferResource;
			const auto* handle = inst->NumArgs() != 0 ? inst->Arg(0).ResolveInstruction() : nullptr;
			if (!IsRawRead(m_program, *inst) || handle == nullptr ||
			    handle->GetOpcode() != expected) {
				return finish(false);
			}
			if (op == ValueOpcode::LoadBufferU32) {
				const auto guard = inst->Arg(4).Resolve();
				return finish(Validate(inst->Arg(0)) &&
				              ((!m_active_mask.IsEmpty() && guard == m_active_mask) || Validate(guard)));
			}
		} else if (op == ValueOpcode::CompositeExtractU64) {
			const auto index = inst->NumArgs() == 2 ? inst->Arg(1).Resolve() : Value {};
			if (!index.IsImmediate() || index.GetType() != Type::U32 || index.U32() >= 2u) {
				return finish(false);
			}
		} else if (op == ValueOpcode::CompositeExtractU32x2) {
			const auto* source = inst->NumArgs() == 2 ? inst->Arg(0).ResolveInstruction() : nullptr;
			const auto  index  = inst->NumArgs() == 2 ? inst->Arg(1).Resolve() : Value {};
			if (source == nullptr || !index.IsImmediate() || index.GetType() != Type::U32 ||
			    index.U32() >= 2u ||
			    (source->GetOpcode() != ValueOpcode::CompositeConstructU32x2 &&
			     source->GetOpcode() != ValueOpcode::IAddCarry32)) {
				return finish(false);
			}
		}
		if (IsDescriptorHandle(op)) {
			size_t expected = 4u;
			if (op == ValueOpcode::GetImageResource) {
				expected = 8u;
			} else if (op == ValueOpcode::GetAddressResource) {
				expected = 2u;
			}
			if (inst->NumArgs() != expected) {
				return finish(false);
			}
		} else if (op != ValueOpcode::ReadConst && op != ValueOpcode::ReadConstBuffer &&
		           op != ValueOpcode::LoadAddressU32 && !IsRuntimeUniformOp(op)) {
			return finish(false);
		}
		return finish(ValidateArguments(*inst, true));
	}

	const ResourcePlan&             m_program;
	RuntimeValueType                m_type;
	bool                            m_wave_uniform;
	Value                           m_active_mask;
	std::unordered_set<const Inst*> m_visiting;
	std::unordered_set<const Inst*> m_validated_dependencies;
};


} // namespace

#if !KYTY_HOST_X86
namespace {

// Mirrors the generated x86 walker: copies one table level in offset order (seeding the evaluator
// memo for each read), then descends through that level's child pointers.
bool RunSrtWalkLevel(const SrtWalkLevel& level, const uint8_t* parent, uint32_t* flat,
                     ResourcePlan::EvaluationContext::Entry* entries, uint64_t generation,
                     bool parent_is_guest, SrtAddressProbe mapped) {
	uint64_t pointer = 0;
	if (parent_is_guest) {
		// Reject a null or unmapped child pointer before dereferencing it. Earlier
		// the host could read nullptr+0x18 *before* checking the child table base.
		uint64_t ptr_address = 0;
		if (!AddSignedAddress(reinterpret_cast<uint64_t>(parent), level.pointer_offset, ptr_address) ||
		    ptr_address < GUEST_MEMORY_MIN ||
		    (mapped != nullptr && !mapped(ptr_address, sizeof(pointer)))) return false;
		HostRead(ptr_address, &pointer, sizeof(pointer));
	} else {
		std::memcpy(&pointer, parent + level.pointer_offset, sizeof(pointer));
	}
	const uint64_t base = pointer & (AddressMask & ~uint64_t {3});
	// Tables below guest memory and underflowing reads fall back to the interpreted walk.
	if (base < GUEST_MEMORY_MIN + static_cast<uint64_t>(-std::min<int64_t>(level.first, 0))) return false;
	if (level.last > 0 && base > AddressMask - static_cast<uint64_t>(level.last)) return false;
	const auto* table = reinterpret_cast<const uint8_t*>(base);
	for (const auto& read: level.reads) {
		uint32_t value = 0;
		uint64_t address = 0;
		if (!AddSignedAddress(base, read.offset, address) || address < GUEST_MEMORY_MIN ||
		    (mapped != nullptr && !mapped(address, sizeof(value)))) return false;
		HostRead(address, &value, sizeof(value));
		flat[read.flat_offset]                = value;
		entries[read.entry_index].value      = value;
		entries[read.entry_index].generation = generation;
	}
	for (const auto& child: level.children) {
		if (!RunSrtWalkLevel(child, table, flat, entries, generation, true, mapped)) return false;
	}
	return true;
}

bool RunSrtWalkProgram(const SrtWalkProgram& walk, const uint32_t* user_data, uint32_t* flat,
                       ResourcePlan::EvaluationContext::Entry* entries, uint64_t generation,
                       size_t user_data_size, SrtAddressProbe mapped) {
	if (user_data_size < walk.user_data_count) return false;
	for (const auto& root: walk.roots) {
		// The root pointer is the 64-bit user-data pair at its byte offset.
		if (root.pointer_offset < 0 || static_cast<size_t>(root.pointer_offset) + 8u > user_data_size * 4u) {
			if (t_read_log != nullptr) t_read_log->complete = false;
			return false; // Earlier continued into an out-of-bounds root memcpy.
		}
		NoteUserDataRead(static_cast<size_t>(root.pointer_offset) / 4u);
		NoteUserDataRead((static_cast<size_t>(root.pointer_offset) + 7u) / 4u);
		if (!RunSrtWalkLevel(root, reinterpret_cast<const uint8_t*>(user_data), flat, entries, generation,
		                     false, mapped)) {
			return false;
		}
	}
	return true;
}

} // namespace
#endif

namespace {

uint8_t ArithmeticArity(ValueOpcode opcode) {
	// Every operand of these operations is evaluated left-to-right, exactly once.
	// LogicalAnd/Or and ULessThan[Equal] deliberately stay outside: the Android
	// evaluator short-circuits them, sometimes in a different operand order.
	switch (opcode) {
		case ValueOpcode::BitCastU32F32:
		case ValueOpcode::BitCastF32U32:
		case ValueOpcode::BitwiseNot32:
		case ValueOpcode::LogicalNot:
		case ValueOpcode::ConditionRef: return 1;
		case ValueOpcode::CompositeConstructU64:
		case ValueOpcode::IAdd32:
		case ValueOpcode::IAdd64:
		case ValueOpcode::ISub32:
		case ValueOpcode::ISub64:
		case ValueOpcode::IMul32:
		case ValueOpcode::IMul64:
		case ValueOpcode::UMulHi:
		case ValueOpcode::UMin32:
		case ValueOpcode::UMax32:
		case ValueOpcode::BitwiseAnd32:
		case ValueOpcode::BitwiseAnd64:
		case ValueOpcode::BitwiseOr32:
		case ValueOpcode::BitwiseXor32:
		case ValueOpcode::ShiftLeftLogical32:
		case ValueOpcode::ShiftLeftLogical64:
		case ValueOpcode::ShiftRightLogical32:
		case ValueOpcode::ShiftRightLogical64:
		case ValueOpcode::ShiftRightArithmetic32:
		case ValueOpcode::ShiftRightArithmetic64:
		case ValueOpcode::IEqual32:
		case ValueOpcode::IEqual64:
		case ValueOpcode::INotEqual32:
		case ValueOpcode::INotEqual64:
		case ValueOpcode::UGreaterThan32:
		case ValueOpcode::SGreaterThanEqual32:
		case ValueOpcode::LogicalXor: return 2;
		case ValueOpcode::BitFieldUExtract:
		case ValueOpcode::BitFieldSExtract: return 3;
		case ValueOpcode::BitFieldInsert: return 4;
		default: return 0;
	}
}

} // namespace

namespace {

void CompileSrtProgram(ResourcePlan& program, bool scalar) {
	using Arithmetic = SrtArithmeticProgram;
	using Kind = Arithmetic::Node::Kind;
	program.srt_arithmetic = {};
	if (program.evaluation_value_count > Arithmetic::MaxSlots ||
	    program.value_storage.size() > Arithmetic::MaxSlots) return;
	Arithmetic compiled;
	std::vector<uint16_t> indices(program.evaluation_value_count, Arithmetic::NoNode);
	std::vector<uint8_t> direct_flat(scalar ? program.evaluation_value_count : 0);
	if (scalar) for (const auto& direct: program.srt_direct_reads)
		if (direct.inst && direct.result_slot < direct_flat.size()) direct_flat[direct.result_slot] = 1;
	size_t potential = 0, operations = 0;
	bool has_nested_read = false;
	for (const auto& inst: program.value_storage) {
		const auto op = inst.GetOpcode();
		if (ArithmeticArity(op) != 0 && ArithmeticArity(op) == inst.NumArgs()) {
			++operations; ++potential;
		} else if (scalar && (op == ValueOpcode::CompositeExtractU64 || op == ValueOpcode::CompositeExtractU32x2)) {
			++operations; ++potential;
		} else if (scalar && (op == ValueOpcode::GetUserData || op == ValueOpcode::GetShaderBase)) {
			++potential;
		} else if (scalar && op == ValueOpcode::LoadAddressU32 &&
		           inst.EvaluationIndex(program.evaluation_value_count) < direct_flat.size() &&
		           !direct_flat[inst.EvaluationIndex(program.evaluation_value_count)] &&
		           IsRawRead(program, inst) && inst.Flags<SrtReadFlags>().clean == 0u) {
			++potential; has_nested_read = true;
		}
	}
	if (!has_nested_read && operations < 2) return;
	if (potential > Arithmetic::MaxNodes) {
		// Extra scalar/UD nodes must never evict a pure program that 802 could
		// retain. Reject only the extension, before any runtime reader is called.
		if (scalar) CompileSrtProgram(program, false);
		return;
	}
	compiled.nodes.reserve(potential);
	std::unordered_map<const Inst*, uint32_t> owned;
	owned.reserve(program.value_storage.size());
	for (const auto& inst: program.value_storage) {
		const auto slot = inst.EvaluationIndex(program.evaluation_value_count);
		if (slot >= indices.size()) return;
		owned.emplace(&inst, slot);
	}
	// Decode only structure. Address operands remain live and are evaluated in
	// precisely the old reader order (low, high, offset). No memory probe or
	// condition is evaluated here, and no guest value survives a refresh.
	for (const auto& inst: program.value_storage) {
		Arithmetic::Node node;
		node.instruction = &inst;
		node.memo = owned.at(&inst);
		node.arity = ArithmeticArity(inst.GetOpcode());
		std::array<Value, 4> args;
		if (node.arity != 0 && node.arity == inst.NumArgs()) {
			for (uint8_t i = 0; i < node.arity; ++i) args[i] = inst.Arg(i);
			node.benefit = 1;
		} else if (scalar && inst.GetOpcode() == ValueOpcode::GetUserData && inst.NumArgs() == 1 &&
		           inst.Arg(0).GetType() == Type::ScalarReg) {
			node.kind = Kind::UserData;
			node.arity = 0;
			node.operands[0].immediate = RegIndex(inst.Arg(0).ScalarRegister());
		} else if (scalar && inst.GetOpcode() == ValueOpcode::GetShaderBase && inst.NumArgs() == 0) {
			node.kind = Kind::ShaderBase;
			node.arity = 0;
		} else if (scalar && inst.GetOpcode() == ValueOpcode::LoadAddressU32 && inst.NumArgs() >= 2 &&
		           IsRawRead(program, inst) && inst.Flags<SrtReadFlags>().clean == 0u) {
			// RefreshFlatBuffer already decodes these roots directly (and may batch
			// them). Retaining a second recipe for that path only adds cold work.
			if (direct_flat[node.memo]) continue;
			const auto* handle = inst.Arg(0).ResolveInstruction();
			if (!handle || handle->GetOpcode() != ValueOpcode::GetAddressResource ||
			    handle->NumArgs() != 2) continue;
			node.kind = Kind::AddressRead;
			node.arity = 3;
			node.benefit = 2;
			args = {handle->Arg(0), handle->Arg(1), inst.Arg(1), Value{}};
			node.operands[3].immediate = static_cast<uint64_t>(
			    static_cast<int64_t>(static_cast<int32_t>(
			        program.memory_info[inst.Flags<SrtReadFlags>().index].offset)) & ~int64_t{3});
		} else if (scalar && (inst.GetOpcode() == ValueOpcode::CompositeExtractU64 ||
		            inst.GetOpcode() == ValueOpcode::CompositeExtractU32x2) && inst.NumArgs() == 2) {
			const auto component = inst.Arg(1).Resolve();
			if (!component.IsImmediate() || component.GetType() != Type::U32 || component.U32() >= 2) continue;
			node.benefit = 1;
			node.operands[2].immediate = component.U32();
			if (inst.GetOpcode() == ValueOpcode::CompositeExtractU64) {
				node.kind = Kind::PackedExtract;
				node.arity = 1;
				args[0] = inst.Arg(0);
			} else {
				const auto* source = inst.Arg(0).ResolveInstruction();
				if (!source || source->NumArgs() != 2) continue;
				if (source->GetOpcode() == ValueOpcode::CompositeConstructU32x2) {
					node.kind = Kind::Alias;
					node.arity = 1;
					args[0] = source->Arg(component.U32());
				} else if (source->GetOpcode() == ValueOpcode::IAddCarry32) {
					node.kind = Kind::CarryExtract;
					node.arity = 2;
					args[0] = source->Arg(0);
					args[1] = source->Arg(1);
				} else continue;
			}
		} else continue;
		// Decode each operand while its structural recipe is still on the stack;
		// keep no temporary graph or second vector of Value objects.
		bool valid = true;
		for (uint8_t i = 0; i < node.arity; ++i) {
			const auto value = args[i].Resolve();
			auto& operand = node.operands[i];
			if (value.IsImmediate()) {
				switch (value.GetType()) {
					case Type::U1: operand.immediate = value.U1(); break;
					case Type::U8: operand.immediate = value.U8(); break;
					case Type::U16: operand.immediate = value.U16(); break;
					case Type::U32: operand.immediate = value.U32(); break;
					case Type::U64: operand.immediate = value.U64(); break;
					case Type::F32: operand.immediate = std::bit_cast<uint32_t>(value.F32Value()); break;
					default: valid = false; break;
				}
			} else {
				const auto* input = value.TryInstruction();
				if (input == nullptr || !owned.contains(input)) { valid = false; break; }
				operand.instruction = input;
				operand.node = Arithmetic::Boundary;
			}
		}
		if (!valid) continue;
		if (compiled.nodes.size() >= Arithmetic::MaxNodes) return;
		indices[node.memo] = static_cast<uint16_t>(compiled.nodes.size());
		compiled.nodes.push_back(node);
	}
	for (auto& node: compiled.nodes) {
		for (uint8_t i = 0; i < node.arity; ++i) {
			auto& operand = node.operands[i];
			if (operand.node != Arithmetic::Boundary) continue;
			const auto index = indices[owned.at(operand.instruction)];
			if (index != Arithmetic::NoNode) operand.node = index;
		}
	}
	std::vector<uint8_t> states(compiled.nodes.size());
	const auto depth = [&](auto&& self, uint16_t index) -> uint8_t {
		auto& node = compiled.nodes[index];
		if (states[index] == 1) return Arithmetic::MaxDepth + 1;
		if (states[index] == 2) return node.depth;
		states[index] = 1;
		uint8_t result = node.kind != Kind::Invalid ? 1 : 0;
		if (result != 0) for (uint8_t i = 0; i < node.arity; ++i) {
			const auto child = node.operands[i].node;
			if (child >= compiled.nodes.size()) continue;
			const auto child_depth = self(self, child);
			result = std::max<uint8_t>(result, std::min<unsigned>(Arithmetic::MaxDepth + 1, child_depth + 1));
			node.benefit = std::min<unsigned>(2, node.benefit + compiled.nodes[child].benefit);
		}
		states[index] = 2;
		return node.depth = result;
	};
	for (uint16_t i = 0; i < compiled.nodes.size(); ++i) (void)depth(depth, i);
	compiled.roots.assign(indices.size(), Arithmetic::NoNode);
	bool any = false;
	for (uint16_t i = 0; i < compiled.nodes.size(); ++i) {
		auto& node = compiled.nodes[i];
		for (auto& operand: node.operands) {
			if (operand.node < compiled.nodes.size()) {
				const auto& child = compiled.nodes[operand.node];
				if (child.depth == 0 || child.depth > Arithmetic::MaxDepth) operand.node = Arithmetic::Boundary;
			}
		}
		if (node.benefit >= 2 && node.depth != 0 && node.depth <= Arithmetic::MaxDepth) {
			compiled.roots[node.memo] = i;
			any = true;
		}
	}
	if (any) program.srt_arithmetic = std::move(compiled);
}

} // namespace

void CompileSrtArithmeticProgram(ResourcePlan& program) {
	CompileSrtProgram(program, true);
}

ResourcePlan::DirectAddressRead DecodeDirectSrtRead(const ResourcePlan& program, const Inst* inst) {
	if (!inst || inst->GetOpcode() != ValueOpcode::LoadAddressU32 ||
	    inst->NumArgs() < 2 || !IsRawRead(program, *inst)) return {};
	const auto* handle = inst->Arg(0).ResolveInstruction();
	const auto offset = inst->Arg(1).Resolve();
	if (!handle || handle->GetOpcode() != ValueOpcode::GetAddressResource ||
	    handle->NumArgs() != 2 || !offset.IsImmediate() || offset.GetType() != Type::U32) return {};
	const auto& mem = program.memory_info[inst->Flags<SrtReadFlags>().index];
	const auto relative = (static_cast<int64_t>(static_cast<int32_t>(mem.offset)) & ~int64_t{3}) +
	                      static_cast<int64_t>(offset.U32() & ~3u);
	return {inst, handle->Arg(0), handle->Arg(1), relative};
}

void CompileSrtWalker(ResourcePlan& program) {
	// Decode immutable operands once. Unlike the native host-only walk below,
	// this also works with a coherent callback and preserves SRT slot order.
	program.srt_direct_reads.clear();
	program.srt_has_nested_address = false;
	for (size_t slot = 0; slot < program.srt_reads.size(); ++slot) {
		const auto* inst = program.srt_reads[slot].value.ResolveInstruction();
		if (!inst || inst->Flags<SrtReadFlags>().clean != 0) continue;
		const auto decoded = DecodeDirectSrtRead(program, inst);
		if (!decoded.inst) continue;
		if (program.srt_direct_reads.empty()) program.srt_direct_reads.resize(program.srt_reads.size());
		auto& direct = program.srt_direct_reads[slot];
		direct = decoded;
		const auto* lo = direct.low.Resolve().TryInstruction();
		const auto* hi = direct.high.Resolve().TryInstruction();
		program.srt_has_nested_address |= (lo && lo->GetOpcode() == ValueOpcode::LoadAddressU32) ||
		                                 (hi && hi->GetOpcode() == ValueOpcode::LoadAddressU32);
		direct.result_slot = inst->EvaluationIndex(program.evaluation_value_count);
		if (lo) direct.low_slot = lo->EvaluationIndex(program.evaluation_value_count);
		if (hi) direct.high_slot = hi->EvaluationIndex(program.evaluation_value_count);
		if (lo && hi && lo->GetOpcode() == ValueOpcode::GetUserData &&
		    hi->GetOpcode() == ValueOpcode::GetUserData && lo->NumArgs() == 1 && hi->NumArgs() == 1 &&
		    lo->Arg(0).GetType() == Type::ScalarReg && hi->Arg(0).GetType() == Type::ScalarReg) {
			const auto reg = RegIndex(lo->Arg(0).ScalarRegister());
			if (reg >= program.user_data_base && RegIndex(hi->Arg(0).ScalarRegister()) == reg + 1u)
				direct.user_pair = reg - program.user_data_base;
		}
	}
	const bool extended = ExtendedScalarRunsEnabled();
	const auto same_base = [extended](const auto& first, const auto& next) {
		if (first.inst == nullptr || next.inst == nullptr) return false;
		if (first.user_pair != UINT32_MAX && first.user_pair == next.user_pair) return true;
		// Equal memo indices denote the same retained low/high instructions,
		// not merely addresses that happened to match in an earlier refresh.
		return extended && first.low_slot != UINT32_MAX && first.high_slot != UINT32_MAX &&
		       first.low_slot == next.low_slot && first.high_slot == next.high_slot;
	};
	for (size_t i = program.srt_direct_reads.size(); i > 1; --i) {
		auto& prev = program.srt_direct_reads[i - 2];
		const auto& next = program.srt_direct_reads[i - 1];
		if (same_base(prev, next) &&
		    prev.relative + 4 == next.relative)
			prev.run_length = std::min<unsigned>(16, 1u + next.run_length);
	}
	// Decode only structural adjacency. The pure reader must prove ownership
	// of the complete interval at execution time, including every unused gap.
	// Bound both scan work and read amplification; this is never a page cache.
	for (size_t i = 0; i < program.srt_direct_reads.size(); ++i) {
		auto& first = program.srt_direct_reads[i];
		if (first.inst == nullptr || (first.user_pair == UINT32_MAX &&
		    (!extended || first.low_slot == UINT32_MAX || first.high_slot == UINT32_MAX))) continue;
		int64_t previous = first.relative;
		const auto end = std::min(program.srt_direct_reads.size(), i + 128u);
		for (size_t j = i + 1; j < end; ++j) {
			const auto& next = program.srt_direct_reads[j];
			if (!same_base(first, next) || next.relative < previous + 4 ||
			    next.relative - previous > 64 || next.relative - first.relative > 4092) break;
			++first.clean_run_length;
			previous = next.relative;
		}
	}
	if (!program.resource_tracking_complete || !program.srt_plan_complete ||
	    program.capture_specialization_reads || !program.control_flow.empty() ||
	    program.srt_reads.empty()) return;

	using Reads = std::map<int32_t, const SrtRead*>;
	std::map<uint32_t, Reads> roots;
	std::unordered_map<const Inst*, Reads> pointer_uses;
	std::unordered_map<const Inst*, int32_t> offsets;
	for (const auto& read: program.srt_reads) {
		const auto* inst = read.value.Resolve().TryInstruction();
		if (inst == nullptr || inst->GetOpcode() != ValueOpcode::LoadAddressU32 ||
		    inst->NumArgs() < 2 || !IsRawRead(program, *inst) ||
		    read.flat_offset >= program.srt_reads.size()) return;
		const auto offset = inst->Arg(1).Resolve();
		if (!offset.IsImmediate() || offset.GetType() != Type::U32) return;
		const auto& memory = program.memory_info[inst->Flags<SrtReadFlags>().index];
		const auto relative =
		    (static_cast<int64_t>(static_cast<int32_t>(memory.offset)) & ~int64_t {3}) +
		    static_cast<int64_t>(offset.U32() & ~3u);
		if (relative < INT32_MIN || relative > INT32_MAX ||
		    !offsets.emplace(inst, static_cast<int32_t>(relative)).second) return;
	}
	uint32_t user_data_count = 0;
	for (const auto& read: program.srt_reads) {
		const auto* inst = read.value.ResolveInstruction();
		const auto* handle = inst->Arg(0).Resolve().TryInstruction();
		if (handle == nullptr || handle->GetOpcode() != ValueOpcode::GetAddressResource ||
		    handle->NumArgs() != 2) return;
		const auto* low = handle->Arg(0).Resolve().TryInstruction();
		const auto* high = handle->Arg(1).Resolve().TryInstruction();
		if (low == nullptr || high == nullptr) return;
		Reads* uses = nullptr;
		if (low->GetOpcode() == ValueOpcode::GetUserData &&
		    high->GetOpcode() == ValueOpcode::GetUserData && low->NumArgs() == 1 &&
		    high->NumArgs() == 1 && low->Arg(0).GetType() == Type::ScalarReg &&
		    high->Arg(0).GetType() == Type::ScalarReg) {
			const auto reg = RegIndex(low->Arg(0).ScalarRegister());
			if (reg < program.user_data_base ||
			    RegIndex(high->Arg(0).ScalarRegister()) != reg + 1u) return;
			const auto base = reg - program.user_data_base;
			user_data_count = std::max(user_data_count, base + 2u);
			uses = &roots[base];
		} else {
			const auto lo = offsets.find(low);
			const auto hi = offsets.find(high);
			if (lo == offsets.end() || hi == offsets.end() ||
			    static_cast<int64_t>(lo->second) + 4 != hi->second ||
			    !EquivalentValue(program, low->Arg(0), high->Arg(0))) return;
			uses = &pointer_uses[low];
		}
		if (!uses->emplace(offsets.at(inst), &read).second) return;
	}
	std::unordered_set<const Inst*> visited;
	const auto reachable = [&](auto&& self, const Reads& reads) -> bool {
		for (const auto& [offset, read]: reads) {
			const auto* inst = read->value.ResolveInstruction();
			const auto child = pointer_uses.find(inst);
			if (child != pointer_uses.end() &&
			    (!visited.insert(inst).second || !self(self, child->second))) return false;
		}
		return true;
	};
	for (const auto& [reg, reads]: roots) {
		if (!reachable(reachable, reads)) return;
	}
	if (visited.size() != pointer_uses.size()) return;

#if KYTY_HOST_X86
	program.srt_code = std::make_unique<Xbyak::CodeGenerator>(4096, Xbyak::AutoGrow);
	auto& code = *program.srt_code;
	Xbyak::Label failed, finished;
	code.push(code.rbp);
	code.mov(code.rbp, code.rsp);
	code.cmp(code.r8, user_data_count);
	code.jb(failed, Xbyak::CodeGenerator::T_NEAR);
	code.mov(code.r9, AddressMask & ~uint64_t {3});
	// Follow shadPS4's VisitPointer: copy one table level in offset order, then
	// descend through its child pointers. Seed the descriptor evaluator's memo.
	const auto visit = [&](auto&& self, int32_t pointer_offset, const Reads& reads) -> void {
		code.push(code.rdi);
		code.mov(code.rdi, code.qword[code.rdi + pointer_offset]);
		code.and_(code.rdi, code.r9);
		const auto first = reads.begin()->first;
		const auto last = reads.rbegin()->first;
		// Tables below guest memory and underflowing reads fall back to the interpreted walk.
		code.mov(code.r10, GUEST_MEMORY_MIN + static_cast<uint64_t>(-std::min<int64_t>(first, 0)));
		code.cmp(code.rdi, code.r10);
		code.jb(failed, Xbyak::CodeGenerator::T_NEAR);
		if (last > 0) {
			code.mov(code.r10, AddressMask - last);
			code.cmp(code.rdi, code.r10);
			code.ja(failed, Xbyak::CodeGenerator::T_NEAR);
		}
		for (const auto& [offset, read]: reads) {
			const auto index = read->value.ResolveInstruction()->EvaluationIndex(program.evaluation_value_count);
			using Entry = ResourcePlan::EvaluationContext::Entry;
			const auto slot = code.rdx + index * sizeof(Entry);
			code.mov(code.r10d, code.dword[code.rdi + offset]);
			code.mov(code.dword[code.rsi + read->flat_offset * sizeof(uint32_t)], code.r10d);
			code.mov(code.qword[slot + offsetof(Entry, value)], code.r10);
			code.mov(code.qword[slot + offsetof(Entry, generation)], code.rcx);
		}
		for (const auto& [offset, read]: reads) {
			const auto child = pointer_uses.find(read->value.ResolveInstruction());
			if (child == pointer_uses.end()) continue;
			self(self, offset, child->second);
		}
		code.pop(code.rdi);
	};
	for (const auto& [reg, reads]: roots) {
		visit(visit, reg * sizeof(uint32_t), reads);
	}
	code.mov(code.eax, 1);
	code.jmp(finished, Xbyak::CodeGenerator::T_NEAR);
	code.L(failed);
	code.xor_(code.eax, code.eax);
	code.L(finished);
	code.mov(code.rsp, code.rbp);
	code.pop(code.rbp);
	code.ret();
	code.readyRE();
	EXIT_IF(Xbyak::GetError() != 0);
#else
	// Interpretable form of the same walk: identical level order, bounds and copies.
	auto walk = std::make_unique<SrtWalkProgram>();
	walk->user_data_count = user_data_count;
	const auto build = [&](auto&& self, int32_t pointer_offset, const Reads& reads) -> SrtWalkLevel {
		SrtWalkLevel level;
		level.pointer_offset = pointer_offset;
		level.first          = reads.begin()->first;
		level.last           = reads.rbegin()->first;
		for (const auto& [offset, read]: reads) {
			level.reads.push_back({offset, read->flat_offset,
			    read->value.ResolveInstruction()->EvaluationIndex(program.evaluation_value_count)});
		}
		for (const auto& [offset, read]: reads) {
			const auto child = pointer_uses.find(read->value.ResolveInstruction());
			if (child == pointer_uses.end()) continue;
			level.children.push_back(self(self, offset, child->second));
		}
		return level;
	};
	for (const auto& [reg, reads]: roots) {
		walk->roots.push_back(build(build, static_cast<int32_t>(reg * sizeof(uint32_t)), reads));
	}
	program.srt_code = std::move(walk);
#endif
}

SrtWalker::SrtWalker(const ResourcePlan& program, const SrtRuntime& runtime,
                     SrtWalker* clean_evaluator)
    : SrtWalker(program, program.scratch, runtime, clean_evaluator) {}

// The renderer installs read_clean_memory for the exact coherent DS path in
// control mode on the GPU thread. It scopes this optimization; it does not make
// any reader pure. Compiled scalar addresses call the original reader in order.
SrtWalker::SrtWalker(const ResourcePlan& program, ResourcePlan::Scratch& scratch, const SrtRuntime& runtime,
                     SrtWalker* clean_evaluator)
    : m_program(program), m_scratch(scratch), m_runtime(runtime), m_clean_evaluator(clean_evaluator),
      m_session(this),
      m_read_policy(clean_evaluator != nullptr ? 2u : 0u), m_context(AcquireContext()),
      m_arithmetic(runtime.read_clean_memory != nullptr && !program.srt_arithmetic.nodes.empty()
                       ? &program.srt_arithmetic : nullptr),
      m_arithmetic_budget(clean_evaluator != nullptr ? clean_evaluator->m_arithmetic_budget
                                                   : &m_arithmetic_depth) {}

SrtWalker::SrtWalker(SrtWalker& parent, Value active_mask, bool clean,
                     SrtWalker* clean_evaluator)
    : m_program(parent.m_program), m_scratch(parent.m_scratch),
      m_runtime(clean ? CleanRuntime(parent.m_runtime) : parent.m_runtime),
      m_clean_evaluator(clean_evaluator), m_active_mask(active_mask.Resolve()),
      m_reachable_blocks(parent.m_reachable_blocks), m_session(parent.m_session),
      m_read_policy((parent.m_read_policy & 1u) | (clean ? 1u : 0u) |
                    (clean_evaluator != nullptr ? 2u : 0u)), m_context(AcquireContext()),
      m_arithmetic(m_active_mask.IsEmpty() ? parent.m_arithmetic : nullptr),
      m_arithmetic_budget(parent.m_arithmetic_budget) {}

SrtWalker::~SrtWalker() {
	if (m_session != this) return;
	for (auto& context: m_scratch.evaluation_contexts)
		if (context.session == this) context.session = nullptr;
}

bool SrtWalker::Evaluate(Value value, uint32_t& result) {
	uint64_t wide = 0;
	if (!EvaluateWide(value, wide)) {
		return false;
	}
	result = static_cast<uint32_t>(wide);
	return true;
}

ResourcePlan::EvaluationContext& SrtWalker::AcquireContext() {
	ResourcePlan::EvaluationContext* unused = nullptr;
	for (auto& context: m_scratch.evaluation_contexts) {
		if (context.session == m_session && context.active_mask == m_active_mask &&
		    context.read_policy == m_read_policy) return context;
		if (context.session == nullptr && unused == nullptr) unused = &context;
	}
	auto& context = unused != nullptr ? *unused : m_scratch.evaluation_contexts.emplace_back();
	context.session = m_session;
	context.active_mask = m_active_mask;
	context.read_policy = m_read_policy;
	context.generation += 4;
	return context;
}

void SrtWalker::ResetUnknowns() {
	for (auto& context: m_scratch.evaluation_contexts) {
		if (context.session == m_session) ++context.unknown_epoch;
	}
}

float SrtWalker::Float32(uint64_t bits) {
	return std::bit_cast<float>(static_cast<uint32_t>(bits));
}

bool SrtWalker::EvaluateWide(Value value, uint64_t& result,
                             const ResourcePlan::DirectAddressRead* direct) {
	const Inst* inst;
	uint32_t index;
	if (direct && m_runtime.read_clean_memory && m_active_mask.IsEmpty()) {
		// The caller supplied this exact flat slot from the immutable plan.
		inst = direct->inst;
		index = direct->result_slot;
	} else {
		value = value.Resolve();
		if (value.IsImmediate()) {
			switch (value.GetType()) {
				case Type::U1: result = value.U1(); return true;
				case Type::U8: result = value.U8(); return true;
				case Type::U16: result = value.U16(); return true;
				case Type::U32: result = value.U32(); return true;
				case Type::U64: result = value.U64(); return true;
				case Type::F32: result = std::bit_cast<uint32_t>(value.F32Value()); return true;
				default: return false;
			}
		}
		if (!m_active_mask.IsEmpty() && value == m_active_mask) {
			result = 1u;
			return true;
		}
		inst = value.TryInstruction();
		if (inst == nullptr) {
			return false;
		}
		if (!m_active_mask.IsEmpty() && IsRuntimeSelect(inst->GetOpcode()) &&
		    inst->NumArgs() == 3 && inst->Arg(0).Resolve() == m_active_mask) {
			return EvaluateWide(inst->Arg(1), result);
		}
		index = inst->EvaluationIndex(m_program.evaluation_value_count);
	}
	return EvaluateSlot(index, result, [&](uint64_t& out) {
		// Decide before executing any operand. Crossing the stack budget uses the
		// original evaluator with the same memo; no completed prefix is restarted.
		const auto arithmetic = m_arithmetic != nullptr && *m_arithmetic_budget < SrtArithmeticProgram::MaxReentry
		    ? m_arithmetic->Root(index) : SrtArithmeticProgram::NoNode;
		return direct != nullptr && direct->inst == inst && m_active_mask.IsEmpty()
		    ? EvaluateDirectAddress(*direct, out)
		    : arithmetic != SrtArithmeticProgram::NoNode ? EvaluateArithmetic(arithmetic, out)
		                                                : EvaluateInst(*inst, out);
	});
}

template<class Compute>
bool SrtWalker::EvaluateSlot(uint32_t index, uint64_t& result, Compute&& compute) {
	if (index >= m_context.values.size()) {
		m_context.values.resize(m_program.evaluation_value_count);
	}
	if (m_context.values[index].generation == m_context.generation) {
		result = m_context.values[index].value;
		return true;
	}
	// Visiting and completed-unknown entries both stop repeated evaluation in this
	// context. Only completed unknowns are retried when reachability becomes tighter.
	if (m_context.values[index].generation == (m_context.generation | 1u) ||
	    (m_context.values[index].generation == (m_context.generation | 2u) &&
	     m_context.values[index].value == m_context.unknown_epoch)) {
		return false;
	}
	m_context.values[index].generation = m_context.generation | 1u;
	uint64_t out = 0;
	const bool evaluated = compute(out);
	// Recursive evaluation may grow the dense memo vector.
	auto& memo = m_context.values[index];
	if (!evaluated) {
		// An unknown has no result; use its value slot to record the retry epoch.
		memo.value = m_context.unknown_epoch;
		memo.generation = m_context.generation | 2u;
		return false;
	}
	memo.value      = out;
	memo.generation = m_context.generation;
	result = out;
	return true;
}

bool SrtWalker::Arg(const Inst& inst, size_t index, uint64_t& result) {
	return EvaluateWide(inst.Arg(index), result);
}

bool SrtWalker::EvaluatePhi(const Inst& inst, uint64_t& result) {
	if (const auto control = m_program.control_phi_predecessors.find(&inst);
	    control != m_program.control_phi_predecessors.end()) {
		bool found = false;
		for (size_t index = 0; index < inst.NumArgs(); ++index) {
			if (m_reachable_blocks != nullptr &&
			    !m_reachable_blocks->at(control->second[index])) continue;
			uint64_t incoming = 0;
			if (!Arg(inst, index, incoming) || (found && incoming != result)) return false;
			result = incoming;
			found = true;
		}
		return found;
	}
	const auto value = ResolveInvariantPhi(m_program, Value(const_cast<Inst*>(&inst)));
	return !value.IsEmpty() && EvaluateWide(value, result);
}

bool SrtWalker::EvaluateExtract(const Inst& inst, uint64_t& result) {
	const auto index = inst.Arg(1).Resolve();
	if (!index.IsImmediate() || index.GetType() != Type::U32) {
		return false;
	}
	const auto component = index.U32();
	if (component >= 2u) {
		return false;
	}
	if (inst.GetOpcode() == ValueOpcode::CompositeExtractU64) {
		uint64_t packed = 0;
		if (!Arg(inst, 0, packed)) {
			return false;
		}
		result = static_cast<uint32_t>(packed >> (component * 32u));
		return true;
	}
	const auto* source = inst.Arg(0).ResolveInstruction();
	if (source == nullptr) {
		return false;
	}
	if (source->GetOpcode() == ValueOpcode::CompositeConstructU32x2) {
		return EvaluateWide(source->Arg(component), result);
	}
	if (source->GetOpcode() == ValueOpcode::IAddCarry32) {
		uint64_t lhs = 0;
		uint64_t rhs = 0;
		if (!Arg(*source, 0, lhs) || !Arg(*source, 1, rhs)) {
			return false;
		}
		const auto sum =
		    static_cast<uint64_t>(static_cast<uint32_t>(lhs)) + static_cast<uint32_t>(rhs);
		result =
		    component == 0u ? static_cast<uint32_t>(sum) : static_cast<uint32_t>(sum >> 32u);
		return true;
	}
	return false;
}

bool SrtWalker::EvaluateRawRead(const Inst& inst, uint64_t& result) {
	const auto flags = inst.Flags<SrtReadFlags>();
	if (flags.index >= m_program.memory_info.size()) {
		return false;
	}
	const auto& mem    = m_program.memory_info[flags.index];
	const bool vector = inst.GetOpcode() == ValueOpcode::LoadBufferU32;
	const auto guard = vector ? inst.Arg(4).Resolve() : Value {};
	if (vector && (guard.IsImmediate() || guard != m_active_mask)) {
		uint64_t enabled = 0;
		if (!Arg(inst, 4, enabled)) return false;
		if (enabled == 0u) {
			result = 0u;
			return true;
		}
	}
	const auto* handle = inst.Arg(0).ResolveInstruction();
	if (handle == nullptr) {
		return false;
	}
	uint64_t low    = 0;
	uint64_t high   = 0;
	uint64_t offset = 0;
	if (!Arg(*handle, 0, low) || !Arg(*handle, 1, high) || !Arg(inst, 1, offset)) {
		return false;
	}
	const auto base      = ((high << 32u) | static_cast<uint32_t>(low)) & AddressMask;
	const auto immediate = static_cast<int64_t>(static_cast<int32_t>(mem.offset));
	uint64_t   address   = 0;
	if (inst.GetOpcode() == ValueOpcode::ReadConstBuffer || vector) {
		uint64_t records = 0;
		uint64_t word3   = 0;
		if (handle->NumArgs() != 4u || !Arg(*handle, 2, records) || !Arg(*handle, 3, word3)) {
			return false;
		}
		if (immediate < 0) {
			return false;
		}
		// RDNA2 scalar loads add their two byte offsets *before* discarding
		// the low address bits. Rounding each operand individually loses the
		// carry (e.g. a SRT table word at dynamic 1 + immediate 3 is at +4).
		// Keep the host SRT walker in agreement with the shader-side BDA path.
		const uint64_t raw_offset = static_cast<uint64_t>(immediate) +
		                            static_cast<uint32_t>(offset);
		const uint64_t byte_offset = raw_offset & ~uint64_t {3};
		const auto stride  = (static_cast<uint32_t>(high) >> 16u) & 0x3fffu;
		if (vector) {
			// Only the uniform, unswizzled structured DWORD address is evaluated on the host.
			if ((high & (1u << 31u)) != 0u || (word3 & ((1u << 23u) | 0xf0000000u)) != 0u)
				return false;
			if (stride == 0u || records == 0u || ((word3 >> 12u) & 0x7fu) == 0u) {
				result = 0u;
				return true;
			}
		}
		const auto size = stride == 0u
		                      ? static_cast<uint64_t>(static_cast<uint32_t>(records))
		                      : static_cast<uint64_t>(stride) * static_cast<uint32_t>(records);
		if (byte_offset > size || size - byte_offset < sizeof(uint32_t)) {
			result = 0u;
			return true;
		}
		address = ((base & ~uint64_t {3}) + raw_offset) & ~uint64_t {3};
	} else {
		const auto relative = (immediate & ~int64_t {3}) +
		                      static_cast<int64_t>(static_cast<uint32_t>(offset) & ~3u);
		if (!AddSignedAddress(base & ~uint64_t {3}, relative, address)) {
			return false;
		}
	}
	return ReadRawAddress(base, address, vector, result);
}

bool SrtWalker::EvaluateDirectAddress(const ResourcePlan::DirectAddressRead& direct, uint64_t& result) {
	uint64_t low = 0, high = 0, address = 0;
	// The ordinary evaluator still supplies live operands, including the same
	// memo and read-log behaviour. Only static decoding was eliminated.
	if (m_runtime.read_clean_memory && direct.user_pair != UINT32_MAX &&
	    size_t(direct.user_pair) + 1 < m_runtime.user_data.size()) {
		const auto first = direct.user_pair;
		low = m_runtime.user_data[first];
		high = m_runtime.user_data[first + 1];
		NoteUserDataRead(first);
		NoteUserDataRead(first + 1);
	} else if (m_runtime.read_clean_memory && direct.low_slot < m_context.values.size() &&
	           direct.high_slot < m_context.values.size() &&
	           m_context.values[direct.low_slot].generation == m_context.generation &&
	           m_context.values[direct.high_slot].generation == m_context.generation) {
		// Both pointer halves were already evaluated under this walk's current
		// reader policy. Reuse the slots, even when the table moved this draw.
		low = m_context.values[direct.low_slot].value;
		high = m_context.values[direct.high_slot].value;
	} else if (!EvaluateWide(direct.low, low) || !EvaluateWide(direct.high, high)) {
		return false;
	}
	const auto base = ((high << 32u) | static_cast<uint32_t>(low)) & AddressMask;
	if (!AddSignedAddress(base & ~uint64_t {3}, direct.relative, address)) return false;
	return ReadRawAddress(base, address, false, result);
}

bool SrtWalker::CurrentDirectBase(const ResourcePlan::DirectAddressRead& direct, uint64_t& base) const {
	uint64_t low = 0, high = 0;
	if (direct.user_pair != UINT32_MAX && size_t(direct.user_pair) + 1u < m_runtime.user_data.size()) {
		low = m_runtime.user_data[direct.user_pair];
		high = m_runtime.user_data[direct.user_pair + 1u];
	} else {
		// Do not evaluate a pointer to enable batching. Both halves must already
		// be completed in this precise context and generation. Unknown, visiting,
		// stale and another EXEC/reader context retain the original scalar path.
		if (!m_active_mask.IsEmpty() || direct.low_slot >= m_context.values.size() ||
		    direct.high_slot >= m_context.values.size()) return false;
		const auto& lo = m_context.values[direct.low_slot];
		const auto& hi = m_context.values[direct.high_slot];
		if (lo.generation != m_context.generation || hi.generation != m_context.generation) return false;
		low = lo.value;
		high = hi.value;
	}
	base = ((high << 32u) | static_cast<uint32_t>(low)) & AddressMask;
	return true;
}

bool SrtWalker::ReadRawAddress(uint64_t base, uint64_t address, bool vector, uint64_t& result) {
	uint32_t word = 0;
	if (m_runtime.mapped != nullptr && !m_runtime.mapped(address, sizeof(word))) {
		result = 0u;
		return true;
	}
	const auto reader = vector ? m_runtime.read_specialization_memory : m_runtime.read_memory;
	// A host-memory read through a table below guest memory reads zero, whatever its offset.
	if (!vector && base < GUEST_MEMORY_MIN &&
	    (reader == nullptr || SrtReadCapture::ReadsHostMemory(m_runtime))) {
		result = 0;
		return true;
	}
	if (reader != nullptr) {
		if (!reader(m_runtime.userdata, address, {&word, 1})) {
			return false;
		}
	} else {
		if (vector) return false;
		if (address >= GUEST_MEMORY_MIN) {
			HostRead(address, &word, sizeof(word));
		}
	}
	result = word;
	return true;
}

template<class ReadOperand>
bool SrtWalker::EvaluateInstWithOperands(const Inst& inst, uint64_t& result, ReadOperand&& arg) {
	uint64_t   a       = 0;
	uint64_t   b       = 0;
	uint64_t   c       = 0;
	const auto binary  = [&]() { return arg(0, a) && arg(1, b); };
	const auto ternary = [&]() {
		return arg(0, a) && arg(1, b) && arg(2, c);
	};
	switch (inst.GetOpcode()) {
		case ValueOpcode::GetUserData: {
			const auto reg = RegIndex(inst.Arg(0).ScalarRegister());
			if (reg < m_program.user_data_base ||
			    reg - m_program.user_data_base >= m_runtime.user_data.size()) {
				return false;
			}
			result = m_runtime.user_data[reg - m_program.user_data_base];
			NoteUserDataRead(reg - m_program.user_data_base);
			return true;
		}
		case ValueOpcode::GetShaderBase: result = m_runtime.shader_base; return true;
		case ValueOpcode::Phi: return EvaluatePhi(inst, result);
		case ValueOpcode::ReadFirstLane: {
			if (!m_active_mask.IsEmpty() && inst.Arg(1).Resolve() == m_active_mask) {
				return EvaluateWide(inst.Arg(0), result);
			}
			SrtWalker clean_active(*this, inst.Arg(1), true);
			SrtWalker active(*this, inst.Arg(1), false, &clean_active);
			return active.EvaluateWide(inst.Arg(0), result);
		}
		case ValueOpcode::BitCastU32F32:
		case ValueOpcode::BitCastF32U32: return arg(0, result);
		case ValueOpcode::CompositeExtractU64:
		case ValueOpcode::CompositeExtractU32x2: return EvaluateExtract(inst, result);
		case ValueOpcode::CompositeConstructU64:
			if (!binary()) {
				return false;
			}
			result = static_cast<uint32_t>(a) |
			         (static_cast<uint64_t>(static_cast<uint32_t>(b)) << 32u);
			return true;
		case ValueOpcode::LoadAddressU32:
		case ValueOpcode::ReadConstBuffer:
		case ValueOpcode::LoadBufferU32:
			if (IsRawRead(m_program, inst)) {
				if (m_clean_evaluator != nullptr &&
				    (inst.Flags<SrtReadFlags>().clean != 0u ||
				     (inst.GetOpcode() == ValueOpcode::LoadBufferU32 &&
				      m_clean_evaluator->m_active_mask == m_active_mask))) {
					return m_clean_evaluator->EvaluateWide(Value(const_cast<Inst*>(&inst)), result);
				}
				return EvaluateRawRead(inst, result);
			}
			break;
		case ValueOpcode::IAdd32:
			if (binary()) {
				result = static_cast<uint32_t>(a + b);
				return true;
			}
			return false;
		case ValueOpcode::IAdd64:
			if (binary()) {
				result = a + b;
				return true;
			}
			return false;
		case ValueOpcode::ISub32:
			if (binary()) {
				result = static_cast<uint32_t>(a - b);
				return true;
			}
			return false;
		case ValueOpcode::ISub64:
			if (binary()) {
				result = a - b;
				return true;
			}
			return false;
		case ValueOpcode::IMul32:
			if (binary()) {
				result = static_cast<uint32_t>(a * b);
				return true;
			}
			return false;
		case ValueOpcode::IMul64:
			if (binary()) {
				result = a * b;
				return true;
			}
			return false;
		case ValueOpcode::UMulHi:
			if (binary()) {
				result = (static_cast<uint64_t>(static_cast<uint32_t>(a)) * static_cast<uint32_t>(b)) >> 32u;
				return true;
			}
			return false;
		case ValueOpcode::UMin32:
		case ValueOpcode::UMax32:
			if (binary()) {
				result = inst.GetOpcode() == ValueOpcode::UMin32
				    ? std::min(static_cast<uint32_t>(a), static_cast<uint32_t>(b))
				    : std::max(static_cast<uint32_t>(a), static_cast<uint32_t>(b));
				return true;
			}
			return false;
		case ValueOpcode::ConvertF32U32:
			if (arg(0, a)) {
				result = std::bit_cast<uint32_t>(static_cast<float>(static_cast<uint32_t>(a)));
				return true;
			}
			return false;
		case ValueOpcode::ConvertU32F32:
			if (arg(0, a)) {
				const auto value = Float32(a);
				if (!std::isfinite(value) || value < 0.0f ||
				    static_cast<double>(value) > UINT32_MAX) {
					return false;
				}
				result = static_cast<uint32_t>(value);
				return true;
			}
			return false;
		case ValueOpcode::FPMul32:
			if (binary()) {
				result = std::bit_cast<uint32_t>(Float32(a) * Float32(b));
				return true;
			}
			return false;
		case ValueOpcode::FPTrunc32:
			if (arg(0, a)) {
				result = std::bit_cast<uint32_t>(std::trunc(Float32(a)));
				return true;
			}
			return false;
		case ValueOpcode::FPRecipIFlag32:
			if (arg(0, a)) {
				const auto exponent = (a >> 23u) & 0xffu;
				// Normal positive powers of two have exact normal reciprocals in every FP mode.
				if ((a & 0x807fffffu) != 0u || exponent == 0u || exponent >= 254u) return false;
				result = (254u - exponent) << 23u;
				return true;
			}
			return false;
		case ValueOpcode::FPIsNan32:
			if (arg(0, a)) {
				result = std::isnan(Float32(a));
				return true;
			}
			return false;
		case ValueOpcode::FPOrdLessThanEqual32:
		case ValueOpcode::FPOrdGreaterThanEqual32:
			if (binary()) {
				const auto operand = [&](uint64_t bits) {
					if (inst.Flags<FPCompareFlags>().flush_input_denorms &&
					    (bits & 0x7fffffffu) < 0x00800000u) {
						bits &= 0x80000000u;
					}
					return Float32(bits);
				};
				result = inst.GetOpcode() == ValueOpcode::FPOrdLessThanEqual32
				             ? operand(a) <= operand(b)
				             : operand(a) >= operand(b);
				return true;
			}
			return false;
		case ValueOpcode::BitwiseAnd32:
			if (binary()) {
				result = static_cast<uint32_t>(a & b);
				return true;
			}
			return false;
		case ValueOpcode::BitwiseAnd64:
			if (binary()) {
				result = a & b;
				return true;
			}
			return false;
		case ValueOpcode::BitwiseOr32:
			if (binary()) {
				result = static_cast<uint32_t>(a | b);
				return true;
			}
			return false;
		case ValueOpcode::BitwiseXor32:
			if (binary()) {
				result = static_cast<uint32_t>(a ^ b);
				return true;
			}
			return false;
		case ValueOpcode::BitwiseNot32:
			if (arg(0, a)) {
				result = ~static_cast<uint32_t>(a);
				return true;
			}
			return false;
		case ValueOpcode::ShiftLeftLogical32:
			if (binary()) {
				result = static_cast<uint32_t>(a) << (b & 31u);
				return true;
			}
			return false;
		case ValueOpcode::ShiftLeftLogical64:
			if (binary()) {
				result = a << (b & 63u);
				return true;
			}
			return false;
		case ValueOpcode::ShiftRightLogical32:
			if (binary()) {
				result = static_cast<uint32_t>(a) >> (b & 31u);
				return true;
			}
			return false;
		case ValueOpcode::ShiftRightLogical64:
			if (binary()) {
				result = a >> (b & 63u);
				return true;
			}
			return false;
		case ValueOpcode::ShiftRightArithmetic32:
			if (binary()) {
				result = static_cast<uint32_t>(
				    std::bit_cast<int32_t>(static_cast<uint32_t>(a)) >> (b & 31u));
				return true;
			}
			return false;
		case ValueOpcode::ShiftRightArithmetic64:
			if (binary()) {
				result = static_cast<uint64_t>(std::bit_cast<int64_t>(a) >> (b & 63u));
				return true;
			}
			return false;
		case ValueOpcode::BitFieldUExtract:
			if (ternary()) {
				const auto offset = static_cast<uint32_t>(b);
				const auto width  = static_cast<uint32_t>(c);
				if (offset > 32u || width > 32u - offset) {
					return false;
				}
				const auto mask = width == 32u  ? UINT32_MAX
				                  : width == 0u ? 0u
				                                : (uint32_t {1} << width) - 1u;
				result = width == 0u ? 0u : (static_cast<uint32_t>(a) >> offset) & mask;
				return true;
			}
			return false;
		case ValueOpcode::BitFieldSExtract:
			if (ternary()) {
				const auto offset = static_cast<uint32_t>(b);
				const auto width  = static_cast<uint32_t>(c);
				if (offset > 32u || width > 32u - offset) {
					return false;
				}
				if (width == 0u) {
					result = 0;
					return true;
				}
				const auto mask = width == 32u ? UINT32_MAX : (uint32_t {1} << width) - 1u;
				auto       bits = (static_cast<uint32_t>(a) >> offset) & mask;
				if (width < 32u && (bits & (uint32_t {1} << (width - 1u))) != 0u) {
					bits |= ~mask;
				}
				result = bits;
				return true;
			}
			return false;
		case ValueOpcode::BitFieldInsert: {
			uint64_t d = 0;
			if (!ternary() || !arg(3, d)) {
				return false;
			}
			const auto offset = static_cast<uint32_t>(c);
			const auto width  = static_cast<uint32_t>(d);
			if (offset > 32u || width > 32u - offset) {
				return false;
			}
			if (width == 0u) {
				result = static_cast<uint32_t>(a);
				return true;
			}
			const auto mask =
			    width == 32u ? UINT32_MAX : ((uint32_t {1} << width) - 1u) << offset;
			result = (static_cast<uint32_t>(a) & ~mask) |
			         ((static_cast<uint32_t>(b) << offset) & mask);
			return true;
		}
		case ValueOpcode::SelectU32:
		case ValueOpcode::SelectU1:
		case ValueOpcode::SelectF32: {
			auto& predicate = m_clean_evaluator != nullptr ? *m_clean_evaluator : *this;
			if (predicate.EvaluateWide(inst.Arg(0), a)) {
				return arg(a != 0u ? 1u : 2u, result);
			}
			return false;
		}
		case ValueOpcode::IEqual32:
			if (binary()) {
				result = static_cast<uint32_t>(a) == static_cast<uint32_t>(b);
				return true;
			}
			return false;
		case ValueOpcode::INotEqual32:
			if (binary()) {
				result = static_cast<uint32_t>(a) != static_cast<uint32_t>(b);
				return true;
			}
			return false;
		case ValueOpcode::IEqual64:
		case ValueOpcode::INotEqual64:
			if (!binary()) return false;
			result = inst.GetOpcode() == ValueOpcode::IEqual64 ? a == b : a != b;
			return true;
		case ValueOpcode::ULessThan32:
			// No U32 is below zero, including an unknown loop-carried value.
			if (!arg(1, b)) return false;
			if (static_cast<uint32_t>(b) == 0u) {
				result = 0u;
				return true;
			}
			if (arg(0, a)) {
				result = static_cast<uint32_t>(a) < static_cast<uint32_t>(b);
				return true;
			}
			return false;
		case ValueOpcode::ULessThanEqual32:
			// A zero lower bound accepts every U32, including a varying lane value.
			if (!arg(0, a)) return false;
			if (a == 0u) {
				result = 1u;
				return true;
			}
			if (arg(1, b)) {
				result = static_cast<uint32_t>(a) <= static_cast<uint32_t>(b);
				return true;
			}
			return false;
		case ValueOpcode::UGreaterThan32:
			if (binary()) {
				result = static_cast<uint32_t>(a) > static_cast<uint32_t>(b);
				return true;
			}
			return false;
		case ValueOpcode::SGreaterThanEqual32:
			if (binary()) {
				result = std::bit_cast<int32_t>(static_cast<uint32_t>(a)) >=
				         std::bit_cast<int32_t>(static_cast<uint32_t>(b));
				return true;
			}
			return false;
		case ValueOpcode::LogicalAnd: {
			const bool left = arg(0, a);
			if (left && a == 0u) {
				result = 0u;
				return true;
			}
			if (arg(1, b) && (b == 0u || left)) {
				result = b != 0u;
				return true;
			}
			if (!left) {
				// Only lanes satisfying the left EXEC factor can make the conjunction
				// true. Use a separate memo so this assumption cannot escape its RHS.
				SrtWalker active(m_clean_evaluator != nullptr ? *m_clean_evaluator : *this,
				                 inst.Arg(0));
				if (active.EvaluateWide(inst.Arg(1), b) && b == 0u) {
					result = 0u;
					return true;
				}
			}
			return false;
		}
		case ValueOpcode::LogicalOr: {
			const bool left = arg(0, a);
			if (left && a != 0u) {
				result = 1u;
				return true;
			}
			if (!arg(1, b) || (b == 0u && !left)) return false;
			result = b != 0u;
			return true;
		}
		case ValueOpcode::LogicalXor:
			if (binary()) {
				result = (a != 0u) != (b != 0u);
				return true;
			}
			return false;
		case ValueOpcode::ConditionRef: return arg(0, result);
		case ValueOpcode::LogicalNot:
			if (arg(0, a)) {
				result = a == 0u;
				return true;
			}
			return false;
		case ValueOpcode::UndefU1:
		case ValueOpcode::UndefU8:
		case ValueOpcode::UndefU16:
		case ValueOpcode::UndefU32:
		case ValueOpcode::UndefU64: return false;
		default: break;
	}
	return false;
}

bool SrtWalker::EvaluateInst(const Inst& inst, uint64_t& result) {
	::Libs::Graphics::UfcPerf::NoteFastPath(::Libs::Graphics::UfcPerf::FastPath::SrtGeneric);
	return EvaluateInstWithOperands(inst, result, [&](size_t index, uint64_t& value) {
		return Arg(inst, index, value);
	});
}

bool SrtWalker::EvaluateArithmetic(uint16_t root, uint64_t& result) {
	::Libs::Graphics::UfcPerf::NoteFastPath(::Libs::Graphics::UfcPerf::FastPath::SrtProgram);
	using Arithmetic = SrtArithmeticProgram;
	struct DepthScope {
		uint8_t& depth;
		uint8_t previous;
		~DepthScope() { depth = previous; }
	} stack_budget {*m_arithmetic_budget, *m_arithmetic_budget};
	++*m_arithmetic_budget;
	struct Frame {
		const Arithmetic::Node* node;
		std::array<uint64_t, 4> operands;
		uint8_t next;
	};
	// Each invocation owns its stack: a boundary may reenter through a select,
	// raw-read address or clean walker. No scratch/vector reference spans it.
	std::array<Frame, Arithmetic::MaxDepth> frames;
	uint32_t depth = 1;
	frames[0].node = &m_arithmetic->nodes[root];
	frames[0].next = 0;
	const auto fail = [&] {
		// Keep the already completed prefix, including all reader results. The
		// remaining ancestors become unknown exactly as recursive unwinding does.
		for (uint32_t i = 0; i < depth; ++i) {
			auto& memo = m_context.values[frames[i].node->memo];
			memo.value = m_context.unknown_epoch;
			memo.generation = m_context.generation | 2u;
		}
		return false;
	};
	for (;;) {
		auto& frame = frames[depth - 1];
		const auto& node = *frame.node;
		if (frame.next == node.arity) {
			uint64_t value = 0;
			using Kind = Arithmetic::Node::Kind;
			switch (node.kind) {
				case Kind::Arithmetic:
					if (!EvaluateInstWithOperands(*node.instruction, value,
					        [&](size_t index, uint64_t& out) {
						        out = frame.operands[index];
						        return true;
					        })) return fail();
					break;
				case Kind::UserData: {
					const auto reg = node.operands[0].immediate;
					if (reg < m_program.user_data_base || reg - m_program.user_data_base >= m_runtime.user_data.size())
						return fail();
					value = m_runtime.user_data[reg - m_program.user_data_base];
					NoteUserDataRead(reg - m_program.user_data_base);
					break;
				}
				case Kind::ShaderBase: value = m_runtime.shader_base; break;
				case Kind::AddressRead: {
					::Libs::Graphics::UfcPerf::NoteFastPath(::Libs::Graphics::UfcPerf::FastPath::SrtRecipeRead);
					const uint64_t base = ((frame.operands[1] << 32u) |
					                      static_cast<uint32_t>(frame.operands[0])) & AddressMask;
					const auto relative = std::bit_cast<int64_t>(node.operands[3].immediate) +
					    static_cast<int64_t>(static_cast<uint32_t>(frame.operands[2]) & ~3u);
					uint64_t address = 0;
					if (!AddSignedAddress(base & ~uint64_t{3}, relative, address) ||
					    !ReadRawAddress(base, address, false, value)) return fail();
					break;
				}
				case Kind::PackedExtract:
					value = static_cast<uint32_t>(frame.operands[0] >> (node.operands[2].immediate * 32u));
					break;
				case Kind::CarryExtract:
					value = static_cast<uint32_t>((uint64_t(static_cast<uint32_t>(frame.operands[0])) +
					    static_cast<uint32_t>(frame.operands[1])) >> (node.operands[2].immediate * 32u));
					break;
				case Kind::Alias: value = frame.operands[0]; break;
				default: return fail();
			}
			// EvaluateWide owns the root's visiting/completion transition.
			if (depth == 1) { result = value; return true; }
			auto& memo = m_context.values[node.memo];
			memo.value = value;
			memo.generation = m_context.generation;
			--depth;
			auto& parent = frames[depth - 1];
			parent.operands[parent.next++] = value;
			continue;
		}
		const auto& operand = node.operands[frame.next];
		if (operand.node == Arithmetic::Immediate) {
			frame.operands[frame.next++] = operand.immediate;
			continue;
		}
		if (operand.node == Arithmetic::Boundary) {
			uint64_t value = 0;
			if (!EvaluateWide(Value(const_cast<Inst*>(operand.instruction)), value)) return fail();
			frame.operands[frame.next++] = value;
			continue;
		}
		const auto& child = m_arithmetic->nodes[operand.node];
		auto& memo = m_context.values[child.memo];
		if (memo.generation == m_context.generation) {
			// A shared/warm node skips its entire subtree, including callbacks.
			frame.operands[frame.next++] = memo.value;
			continue;
		}
		if (memo.generation == (m_context.generation | 1u) ||
		    (memo.generation == (m_context.generation | 2u) && memo.value == m_context.unknown_epoch))
			return fail();
		memo.generation = m_context.generation | 1u;
		// Compilation proved this entire compiled region fits MaxDepth before any
		// callback can run. Unsupported/deeper children are ordinary boundaries.
		frames[depth].node = &child;
		frames[depth].next = 0;
		++depth;
	}
}

bool SrtWalker::EvaluateDescriptor(uint32_t source, DescriptorValue& result) {
	if (source >= m_program.descriptor_sources.size()) {
		return false;
	}
	const auto& descriptor = m_program.descriptor_sources[source];
	result = {};
	result.dword_count = descriptor.dword_count;
	// Flat refresh and descriptor assembly often consume the same IR results.
	// Replay the word-to-memo mapping only within this evaluation generation.
	// A cold or unknown word still executes the original reader, in order.
	if (m_runtime.read_clean_memory && m_active_mask.IsEmpty() &&
	    &m_scratch == &m_program.scratch && m_program.descriptor_sources.size() <= 4096) {
		if (!m_scratch.serial_path) m_scratch.serial_path = std::make_unique<SrtPathReplay>();
		auto& recipes = m_scratch.serial_path->descriptors;
		if (recipes.size() <= source) recipes.resize(source + 1);
		auto& recipe = recipes[source];
		if (!recipe.recorded) {
			for (uint32_t i = 0; i < descriptor.dword_count; ++i) {
				const auto value = descriptor.dwords[i].Resolve();
				if (value.IsImmediate() && value.GetType() == Type::U32) {
					recipe.constants |= uint8_t(1u << i);
					recipe.operands[i] = value.U32();
				} else {
					const auto* inst = value.TryInstruction();
					recipe.operands[i] = inst ? inst->EvaluationIndex(m_program.evaluation_value_count) : UINT32_MAX;
				}
			}
			recipe.recorded = true;
		}
		for (uint32_t i = 0; i < descriptor.dword_count; ++i) {
			const auto index = recipe.operands[i];
			if ((recipe.constants & (1u << i)) != 0) {
				result.dwords[i] = index;
				continue;
			}
			if (index < m_context.values.size() &&
			    m_context.values[index].generation == m_context.generation) {
				result.dwords[i] = static_cast<uint32_t>(m_context.values[index].value);
			} else if (!Evaluate(descriptor.dwords[i], result.dwords[i])) {
				return false;
			}
		}
		return true;
	}
	for (uint32_t index = 0; index < descriptor.dword_count; ++index) {
		if (!Evaluate(descriptor.dwords[index], result.dwords[index])) {
			return false;
		}
	}
	return true;
}

bool SrtWalker::ResolveDirectAddress(const ResourcePlan::DirectAddressRead& read, uint64_t& address) {
	if (!read.inst) return false;
	uint64_t base = 0, low = 0, high = 0;
	if (!CurrentDirectBase(read, base)) {
		if (!EvaluateWide(read.low, low) || !EvaluateWide(read.high, high)) return false;
		base = ((high << 32) | static_cast<uint32_t>(low)) & AddressMask;
	}
	return base >= GUEST_MEMORY_MIN && AddSignedAddress(base & ~uint64_t{3}, read.relative, address);
}


// Keep the large temporary interval outside the ordinary refresh stack frame.
size_t SrtWalker::RefreshCleanRun(std::vector<uint32_t>& flat, uint32_t slot,
                                size_t count, size_t& attempted) {
	const auto& first = m_program.srt_direct_reads[slot];
	uint64_t base = 0;
	if (first.clean_run_length > first.run_length && CurrentDirectBase(first, base)) {
		uint64_t address = 0;
		if (base >= GUEST_MEMORY_MIN &&
		    AddSignedAddress(base & ~uint64_t{3}, first.relative, address)) {
			size_t batch = 0;
			uint64_t bytes = 0;
			const size_t limit = std::min<size_t>(first.clean_run_length, count);
			for (; batch < limit; ++batch) {
				const auto& read = m_program.srt_direct_reads[slot + batch];
				const auto extent = uint64_t(read.relative - first.relative) + 4u;
				const auto index = read.result_slot;
				if (extent > 4096u - (address & 4095u) ||
				    m_program.srt_reads[slot + batch].flat_offset >= flat.size() ||
				    (index < m_context.values.size() &&
				     (m_context.values[index].generation & ~uint64_t{3}) == m_context.generation)) break;
				bytes = extent;
			}
            bool native_overlap = false;
            if (batch >= 2 && m_runtime.live_srt &&
                ProducerSamplerDomain::LiveProducerProbe<ProducerSamplerDomain::LiveTable, 4>::Intersects(
                    m_runtime.live_srt->probe.ranges, address, bytes, Kernel::AddressFold::FoldSpan)) {
                for (size_t j = 0; j < batch && slot + j < m_program.srt_native_leaf_slots.size(); ++j) {
                    if (!m_program.srt_native_leaf_slots[slot + j]) continue;
                    const auto offset = uint64_t(m_program.srt_direct_reads[slot + j].relative - first.relative);
                    if (ProducerSamplerDomain::LiveProducerProbe<ProducerSamplerDomain::LiveTable, 4>::Intersects(
                        m_runtime.live_srt->probe.ranges, address + offset, 4u, Kernel::AddressFold::FoldSpan)) {
                        native_overlap = true;
                        break;
                    }
                }
            }
			// A logged proof is not itself a guest access. Log the original
			// fields below, preserving their order and excluding the gaps.
			const auto mapped = m_runtime.mapped == LoggedMapped && t_read_source
			    ? t_read_source->mapped : m_runtime.mapped;
			std::array<uint32_t, 1024> words;
			if (batch >= 2) ::Libs::Graphics::UfcPerf::NoteFastPath(
			    ::Libs::Graphics::UfcPerf::FastPath::SrtMissWideAttempts);
			if (batch >= 2 && SrtReadCapture::CanBatchOrdinaryReads(m_runtime) &&
                !native_overlap &&
			    mapped && mapped(address, bytes) &&
			    m_runtime.read_clean_run(m_runtime.userdata, address, {words.data(), bytes / 4u})) {
				::Libs::Graphics::UfcPerf::NoteFastPath(::Libs::Graphics::UfcPerf::FastPath::SrtMissWideReads);
				::Libs::Graphics::UfcPerf::NoteFastPath(::Libs::Graphics::UfcPerf::FastPath::SrtMissWideWords, bytes / 4u);
				::Libs::Graphics::UfcPerf::NoteFastPath(::Libs::Graphics::UfcPerf::FastPath::SrtMissWideFields, batch);
				m_context.values.resize(m_program.evaluation_value_count);
				if (first.user_pair != UINT32_MAX) {
					NoteUserDataRead(first.user_pair);
					NoteUserDataRead(first.user_pair + 1u);
				}
				const bool captured = SrtReadCapture::CapturesOrdinaryReads(m_runtime);
				if (captured) ::Libs::Graphics::UfcPerf::NoteFastPath(
				    ::Libs::Graphics::UfcPerf::FastPath::SrtCapturedFields, batch);
				if (first.user_pair == UINT32_MAX) ::Libs::Graphics::UfcPerf::NoteFastPath(
				    ::Libs::Graphics::UfcPerf::FastPath::SrtNestedFields, batch);
				for (size_t j = 0; j < batch; ++j) {
					const auto& read = m_program.srt_direct_reads[slot + j];
					const auto offset = uint64_t(read.relative - first.relative);
					const uint32_t word = words[offset / 4u];
					if (captured) SrtReadCapture::ObserveOrdinaryRead(m_runtime, address + offset, sizeof(word));
					m_context.values[read.result_slot] = {word, m_context.generation};
					flat[m_program.srt_reads[slot + j].flat_offset] = word;
				}
				if (t_read_log) {
					const bool scalar_log = captured || first.user_pair == UINT32_MAX;
					// Preserve the old narrow reader's <=64-byte access
					// groups. Splitting every contiguous field into its
					// own entry would overflow the exact-log entry budget.
					for (size_t j = 0; j < batch;) {
						const auto relative = m_program.srt_direct_reads[slot + j].relative;
						size_t n = 1;
						while (!scalar_log && n < 16 && j + n < batch &&
						       m_program.srt_direct_reads[slot + j + n].relative == relative + int64_t(n * 4u)) ++n;
						const auto offset = uint64_t(relative - first.relative);
						LogAccess(SrtReadLog::Kind::Mapped, address + offset, nullptr, n * 4u, true);
						LogAccess(SrtReadLog::Kind::Ordinary, address + offset, words.data() + offset / 4u, n * 4u, true);
						j += n;
					}
				}
				return batch;
			}
			// Do not retry the refused broad proof at every field. The
			// original narrow runs and ordinary reads remain available.
			attempted = batch;
		}
	}
	return 0;
}

std::shared_ptr<const NativeSrtSnapshot> SrtWalker::CaptureNativeSrt() const {
	if (!m_program.srt_native_snapshot || m_runtime.capture_native_srt == nullptr) return {};
	const auto& first = m_program.srt_direct_reads.front();
	uint64_t base = 0, address = 0;
	if (!CurrentDirectBase(first, base) || base < GUEST_MEMORY_MIN ||
	    !AddSignedAddress(base & ~uint64_t {3}, first.relative, address)) return {};
	const auto bytes = m_program.srt_reads.size() * sizeof(uint32_t);
	if (bytes - 1 > AddressMask - address || !m_runtime.mapped || !m_runtime.mapped(address, bytes)) return {};
	auto native = m_runtime.capture_native_srt(address, bytes);
	if (native && t_read_log != nullptr) t_read_log->complete = false;
	return native;
}

bool SrtWalker::RefreshFlatBuffer(std::vector<uint32_t>& flat) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::SrtWalk);
	if (!m_program.srt_plan_complete) return false;
	// The x86 code walker reads memory itself, past a thread reader (ScopedSrtThreadReader).
	if (m_program.srt_code && m_runtime.read_memory == nullptr && (!KYTY_HOST_X86 || t_thread_reader == nullptr)) {
		flat.resize(m_program.srt_reads.size());
		m_scratch.active_sources.clear();
		m_context.values.resize(m_program.evaluation_value_count);
#if KYTY_HOST_X86
		// The generated walker reads guest memory itself, past the read log.
		if (t_read_log != nullptr) t_read_log->complete = false;
		using Walker = bool KYTY_SYSV_ABI (*)(const uint32_t*, uint32_t*,
		    ResourcePlan::EvaluationContext::Entry*, uint64_t, size_t);
		if (m_program.srt_code->getCode<Walker>()(m_runtime.user_data.data(), flat.data(),
		                                          m_context.values.data(), m_context.generation,
		                                          m_runtime.user_data.size())) {
			return true;
		}
#else
		if (RunSrtWalkProgram(*m_program.srt_code, m_runtime.user_data.data(), flat.data(),
		                      m_context.values.data(), m_context.generation,
		                      m_runtime.user_data.size(), m_runtime.mapped)) {
			return true;
		}
#endif
		// A table the native walk rejects (e.g. a null pointer) falls back to the evaluator.
	}
	static const bool ordered_flat = [] {
		const char* v = std::getenv("KYTY_DS_SRT_ORDERED_FLAT");
		return v && v[0] == '1' && v[1] == '\0';
	}();
	// Direct-only plans already batch cheaply. Keep the separate dispatch
	// for the nested tables that benefit when their individual reads run.
	const bool use_coherent_slots = ordered_flat && m_program.srt_has_nested_address &&
	                                m_runtime.read_clean_memory != nullptr &&
	                                m_runtime.read_memory != nullptr && m_active_mask.IsEmpty();
	const auto is_producer_word = [&](uint32_t slot) {
        return m_runtime.producer_sampler_uses && m_runtime.get_producer_sampler_mirror &&
            slot < m_program.producer_sampler_slot_owner.size() &&
            m_program.producer_sampler_slot_owner[slot]!=UINT32_MAX;
    };
	const auto refresh = [&](uint32_t slot) {
		if (slot >= m_program.srt_reads.size()) return false;
		const auto& read = m_program.srt_reads[slot];
		bool clean;
		if (m_program.srt_clean_slots.size() == m_program.srt_reads.size()) {
			clean = m_program.srt_clean_slots[slot] != 0;
		} else {
			const auto* inst = read.value.ResolveInstruction();
			clean = inst != nullptr && inst->Flags<SrtReadFlags>().clean != 0u;
		}
		if (clean && (m_clean_evaluator == nullptr || m_runtime.read_specialization_memory == nullptr))
			return false;
		auto& evaluator = clean ? *m_clean_evaluator : *this;
		const ScopedSpecializationSite site(clean ? "srt-clean" : "srt");
		if (read.flat_offset >= flat.size()) return false;
        if (!clean && m_runtime.live_srt &&
            slot < m_program.srt_native_leaf_slots.size() && m_program.srt_native_leaf_slots[slot]) {
            const auto direct = slot < m_program.srt_direct_reads.size() &&
                                 m_program.srt_direct_reads[slot].inst
                ? m_program.srt_direct_reads[slot]
                : DecodeDirectSrtRead(m_program, read.value.ResolveInstruction());
            uint64_t address = 0;
            auto& live = *m_runtime.live_srt;
            const bool resolved = evaluator.ResolveDirectAddress(direct, address) &&
                                  address % sizeof(uint32_t) == 0;
            if (resolved && !live.table.writer) {
                ProducerSamplerDomain::LiveTable candidate;
                if (live.probe.Lookup(address, sizeof(uint32_t), candidate,
                                     Kernel::AddressFold::FoldSpan, m_runtime.get_live_scalar_table))
                    live.table = candidate;
            }
            if (resolved && live.table.Contains(address, sizeof(uint32_t))) {
                if (direct.user_pair != UINT32_MAX) {
                    NoteUserDataRead(direct.user_pair);
                    NoteUserDataRead(direct.user_pair + 1u);
                }
                if (live.slots.empty()) live.slots.assign(m_program.srt_reads.size(), UINT32_MAX);
                if (read.flat_offset >= live.slots.size()) return false;
                if (t_read_log && !m_runtime.retained_live_scalar)
                    t_read_log->complete = false;
                live.slots[read.flat_offset] = static_cast<uint32_t>((address - live.table.address) / 4);
                flat[read.flat_offset] = 0;
                return true;
            }
        }
        if(!clean && is_producer_word(slot)) {
            const auto sampler=m_program.producer_sampler_slot_owner[slot];
            auto& use=m_runtime.producer_sampler_uses->at(sampler);
            if(!use.examined) {
                use.examined=true;
                const auto first=m_program.producer_sampler_slots[sampler][0];
                const auto& direct=m_program.srt_direct_reads[first];
                uint64_t base=0,lo=0,hi=0,address=0;
                bool have_base=CurrentDirectBase(direct,base);
                if(!have_base && EvaluateWide(direct.low,lo) && EvaluateWide(direct.high,hi)) {
                    base=((hi<<32u)|static_cast<uint32_t>(lo))&AddressMask;
                    have_base=true;
                }
                // The singleton witness checks its own mapping during exact
                // replay. Do not insert an orphan map into the CPU batch log.
                const bool exact_log = t_read_log && !t_read_log->merge_adjacent;
                const auto mapped = exact_log && m_runtime.mapped == LoggedMapped && t_read_source
                    ? t_read_source->mapped : m_runtime.mapped;
                if(have_base && base>=GUEST_MEMORY_MIN &&
                    AddSignedAddress(base&~uint64_t{3},direct.relative,address) &&
                    mapped && mapped(address,16) &&
                    m_runtime.get_producer_sampler_mirror(address,use.descriptors)) {
                    use.address=address;
                    if (direct.user_pair != UINT32_MAX) {
                        NoteUserDataRead(direct.user_pair);
                        NoteUserDataRead(direct.user_pair + 1u);
                    }
                    if (use.descriptors.size() == 1) {
                        const auto& words = use.descriptors.front();
                        SrtReadCapture::ObserveOrdinaryRead(m_runtime, address, sizeof(words));
                        if (exact_log) {
                            if (t_read_log->producer_samplers.size() >= 64) t_read_log->complete=false;
                            else if (t_read_log->complete)
                                t_read_log->producer_samplers.push_back({address, words});
                        } else {
                            LogAccess(SrtReadLog::Kind::Ordinary, address, words.data(), sizeof(words), true);
                        }
                    }
                } else use.descriptors.clear();
            }
            if (use.descriptors.size() == 1) {
                const auto& slots = m_program.producer_sampler_slots[sampler];
                const auto word = std::ranges::find(slots, slot) - slots.begin();
                flat[read.flat_offset] = use.descriptors.front()[word];
                return true;
            }
            if(use.descriptors.size() > 1) {
                // The host graph proved these words have no CPU consumer.
                // The specialized shader reads them from the native producer.
                // A value-less native binding must never enter CPU memo replay.
                if(t_read_log)t_read_log->complete=false;
                flat[read.flat_offset]=0;
                return true;
            }
        }
		if (!clean && m_runtime.native_words && m_runtime.can_native_word &&
		    slot < m_program.srt_native_leaf_slots.size() && m_program.srt_native_leaf_slots[slot]) {
			const auto& direct=m_program.srt_direct_reads[slot];
			uint64_t base=0,address=0,lo=0,hi=0;
			bool have_base=CurrentDirectBase(direct,base);
			if(!have_base && EvaluateWide(direct.low,lo) && EvaluateWide(direct.high,hi)) {
				base=((hi<<32u)|static_cast<uint32_t>(lo))&AddressMask;have_base=true;
			}
			if(have_base && base>=GUEST_MEMORY_MIN &&
			   AddSignedAddress(base&~uint64_t{3},direct.relative,address) &&
			   m_runtime.mapped && m_runtime.mapped(address,4) && m_runtime.can_native_word(address)) {
				auto& words=*m_runtime.native_words;
				const auto prior=std::ranges::find_if(words,[&](const auto& w){return w.slot==slot;});
				if(prior!=words.end()) {if(prior->address!=address)return false;}
				else if(words.size()==DemonsMixedSrt::MaxWords) {
                    // The real snapshot capacity is exhausted. Read this leaf
                    // in its original position, rather than abandoning the walk.
                    if(!m_runtime.capture_mixed_srt)return false;
                    return evaluator.EvaluateWide(read.value,base,&direct) &&
                        (flat[read.flat_offset]=static_cast<uint32_t>(base),true);
                } else words.push_back({address,slot});
                // A native snapshot never constitutes a CPU value witness.
                if(t_read_log)t_read_log->complete=false;
				SrtReadCapture::ObserveOrdinaryRead(m_runtime,address,4);
				flat[read.flat_offset]=0; // staging only; must be replaced by GPU copy
				return true;
			}
		}
		if (!clean && m_program.srt_direct_reads.size() == m_program.srt_reads.size()) {
			const auto& direct = m_program.srt_direct_reads[slot];
			if (direct.inst != nullptr) {
				uint64_t wide = 0;
				// Execute the predecoded slot at its original position. It
				// still uses the ordinary mapping/ownership reader, including
				// any required publication and zero/failure semantics.
				const bool ok = use_coherent_slots
				    ? EvaluateSlot(direct.result_slot, wide, [&](uint64_t& out) {
				        return EvaluateDirectAddress(direct, out);
				      })
				    : evaluator.EvaluateWide(read.value, wide, &direct);
				if (!ok) return false;
				flat[read.flat_offset] = static_cast<uint32_t>(wide);
				return true;
			}
		}
		if (clean && m_program.shader_hash == DemonsSrtHot::DispatchReadShader) {
			const auto before = DemonsSrtHot::dispatch_read_reports;
			const bool evaluated = evaluator.Evaluate(read.value, flat[read.flat_offset]);
			if (evaluated && DemonsSrtHot::dispatch_read_reports == before + 1)
				DemonsSrtHot::dispatch_read.flat_slot = read.flat_offset;
			return evaluated;
		}
		return evaluator.Evaluate(read.value, flat[read.flat_offset]);
	};
	// Only batch consecutive, reachable ordinary reads. Capture observers keep
	// the original semantic ranges; strict readers retain their callbacks.
	// A failed proof changes no memo or descriptor.
	const auto refresh_sequence = [&](size_t count, auto slot_at) {
		size_t scalar_until = 0;
		size_t clean_until = 0;
		for (size_t i = 0; i < count;) {
			const uint32_t slot = slot_at(i);
            if(is_producer_word(slot)) {
                if(!refresh(slot))return false;
                ++i;
                continue;
            }
			if (i >= clean_until && m_runtime.read_clean_run && m_runtime.mapped &&
			    slot < m_program.srt_direct_reads.size()) {
				const auto& first = m_program.srt_direct_reads[slot];
				if (first.clean_run_length > first.run_length) {
					const auto bound = std::min<size_t>(first.clean_run_length, count - i);
					size_t consecutive = 0;
					while (consecutive < bound && slot_at(i + consecutive) == slot + consecutive && !is_producer_word(slot+static_cast<uint32_t>(consecutive))) ++consecutive;
					size_t attempted = 0;
					const auto refreshed = RefreshCleanRun(flat, slot, consecutive, attempted);
					clean_until = i + attempted;
					if (refreshed != 0) { i += refreshed; continue; }
				}
			}
			size_t batch = 0;
			if (i >= scalar_until && m_runtime.read_scalar_run && slot < m_program.srt_direct_reads.size()) {
				const auto& first = m_program.srt_direct_reads[slot];
				uint64_t base = 0;
				if (first.run_length > 1 && CurrentDirectBase(first, base)) {
					uint64_t addr = 0;
					if (base >= GUEST_MEMORY_MIN && AddSignedAddress(base & ~uint64_t{3}, first.relative, addr)) {
						const auto limit = std::min<size_t>({first.run_length, count - i,
						                                    (4096 - (addr & 4095)) / 4});
						for (; batch < limit && slot_at(i + batch) == slot + batch && !is_producer_word(slot+static_cast<uint32_t>(batch)); ++batch) {
							const auto index = m_program.srt_direct_reads[slot + batch].result_slot;
							if (m_program.srt_reads[slot + batch].flat_offset >= flat.size() ||
							    (index < m_context.values.size() &&
							     (m_context.values[index].generation & ~uint64_t{3}) == m_context.generation))
								break;
						}
                        bool native_overlap = false;
                        if (batch >= 2 && m_runtime.live_srt &&
                            ProducerSamplerDomain::LiveProducerProbe<ProducerSamplerDomain::LiveTable, 4>::Intersects(
                                m_runtime.live_srt->probe.ranges, addr, batch * 4u, Kernel::AddressFold::FoldSpan)) {
                            for (size_t j = 0; j < batch && slot + j < m_program.srt_native_leaf_slots.size(); ++j) {
                                if (m_program.srt_native_leaf_slots[slot + j] &&
                                    ProducerSamplerDomain::LiveProducerProbe<ProducerSamplerDomain::LiveTable, 4>::Intersects(
                                        m_runtime.live_srt->probe.ranges, addr + j * 4u, 4u, Kernel::AddressFold::FoldSpan)) {
                                    native_overlap = true;
                                    break;
                                }
                            }
                        }
						std::array<uint32_t, 16> words;
						if (batch >= 2 && SrtReadCapture::CanBatchOrdinaryReads(m_runtime) &&
                            !native_overlap &&
						    m_runtime.read_scalar_run(m_runtime.userdata, addr, {words.data(), batch})) {
							m_context.values.resize(m_program.evaluation_value_count);
							if (first.user_pair != UINT32_MAX) {
								NoteUserDataRead(first.user_pair);
								NoteUserDataRead(first.user_pair + 1u);
							}
							const bool captured = SrtReadCapture::CapturesOrdinaryReads(m_runtime);
							if (captured) ::Libs::Graphics::UfcPerf::NoteFastPath(
							    ::Libs::Graphics::UfcPerf::FastPath::SrtCapturedFields, batch);
							if (first.user_pair == UINT32_MAX) ::Libs::Graphics::UfcPerf::NoteFastPath(
							    ::Libs::Graphics::UfcPerf::FastPath::SrtNestedFields, batch);
							for (size_t j = 0; j < batch; ++j) {
								const auto index = m_program.srt_direct_reads[slot + j].result_slot;
								if (captured) SrtReadCapture::ObserveOrdinaryRead(m_runtime, addr + j * 4u, sizeof(uint32_t));
								m_context.values[index] = {words[j], m_context.generation};
								flat[m_program.srt_reads[slot + j].flat_offset] = words[j];
							}
							if (t_read_log) {
								if (captured || first.user_pair == UINT32_MAX) {
									// Captured refresh used one DWORD per callback before
									// batching. Keep its log and admission budget unchanged.
									for (size_t j = 0; j < batch; ++j) {
										LogAccess(SrtReadLog::Kind::Mapped, addr + j * 4u, nullptr, 4u, true);
										LogAccess(SrtReadLog::Kind::Ordinary, addr + j * 4u, words.data() + j, 4u, true);
									}
								} else {
									LogAccess(SrtReadLog::Kind::Mapped, addr, nullptr, batch * 4, true);
									LogAccess(SrtReadLog::Kind::Ordinary, addr, words.data(), batch * 4, true);
								}
							}
							i += batch;
							continue;
						}
						// A refused ownership proof falls back once for this run.
						scalar_until = i + batch;
					}
				}
			}
			if (!refresh(slot)) return false;
			++i;
		}
		return true;
	};
	auto& active = m_scratch.active_sources;
	if (m_program.control_flow.empty()) {
		active.clear();
		flat.resize(m_program.srt_reads.size());
		return refresh_sequence(m_program.srt_reads.size(), [](size_t i) { return uint32_t(i); });
	}
	// PC U59 determines active sources with the strict walker before a separate flat refresh.
	// Keep this parity experiment confined to the relight program with verified descriptor provenance.
	const bool pc_relight = m_program.shader_hash == 0xbcbcc6ba1e68c974ull &&
	    DemonsPcRenderParity::Enabled() && m_runtime.read_specialization_memory != nullptr &&
	    m_clean_evaluator != nullptr;
	auto& visited = m_scratch.visited_blocks;
	auto& reachable = m_scratch.reachable_blocks;
	auto& pending = m_scratch.pending_blocks;
	visited.assign(m_program.control_flow.size(), 1u);
	ResetUnknowns();
	m_reachable_blocks = pc_relight ? nullptr : &visited;
	if (m_clean_evaluator != nullptr) {
		m_clean_evaluator->ResetUnknowns();
		m_clean_evaluator->m_reachable_blocks = pc_relight ? nullptr : &visited;
	}
	// Block conditions get their own walker (and memo context) that never waits for the GPU:
	// a uniform branch on a GPU-written count (Astro Bot's indirect computes) otherwise submits
	// the open command buffer and waits for it on every dispatch. A condition it cannot read
	// stays unknown here only; the descriptor evaluation below still reads the same values
	// through the strict reader.
	std::optional<SrtWalker> branch;
	if (!pc_relight && m_runtime.read_branch_memory != nullptr) {
		// On this walk's scratch: the plan's own scratch belongs to the GPU thread, and walks of one
		// plan run concurrently on fan-out workers (c17_drain1 / c17_fan3a crashed in ResetUnknowns).
		branch.emplace(m_program, m_scratch, BranchRuntime(m_runtime));
		branch->m_reachable_blocks = &visited;
	}
	auto& predicate = branch.has_value()          ? *branch
	                  : m_clean_evaluator != nullptr ? *m_clean_evaluator
	                                               : *this;
	// Exact DS readers run on the owner thread. A plan's private scratch lives
	// with its immutable graph. Phi fixed points and PC relight keep their walker.
	if (m_runtime.read_clean_memory && &m_scratch == &m_program.scratch &&
	    !pc_relight && m_program.control_phi_predecessors.empty() &&
	    m_program.control_flow.size() <= 4096 && m_program.srt_reads.size() <= 4096 &&
	    m_program.sources_outside_blocks.size() == m_program.descriptor_sources.size()) {
		if (!m_scratch.serial_path) m_scratch.serial_path = std::make_unique<SrtPathReplay>();
		auto& path = *m_scratch.serial_path;
		const bool elide_guards =
		    m_runtime.CanElideInvariantGuards(m_program.capture_specialization_reads);
		if (elide_guards && !path.invariant_guards_compiled) {
			path.invariant_guards = CompileInvariantSrtGuards(m_program.control_flow);
			// The captured 24-block dbdf plan has 11 guards. Exhaustive offline
			// replay found only the three guards already proven by the frontier.
			path.invariant_guards_compiled = true;
		}
		const bool hit = path.Update(m_program.control_flow, [&](uint32_t index) {
			// The two choices reach identical resource-bearing blocks and slots.
			// Phi fixed points and PC relight were excluded by the enclosing guard.
			// The guest shader still evaluates and executes its actual condition.
			if (elide_guards && !path.invariant_guards.empty() &&
			    path.invariant_guards[index]) {
				::Libs::Graphics::UfcPerf::NoteFastPath(::Libs::Graphics::UfcPerf::FastPath::InvariantGuardElided);
				return 0;
			}
			const ScopedSpecializationSite site("branch");
			if(m_runtime.current_resource_branch)*m_runtime.current_resource_branch=index;
			uint32_t value = 0;
			if ((m_runtime.read_specialization_memory || !m_program.capture_specialization_reads) &&
			    predicate.Evaluate(m_program.control_flow[index].condition, value))
				return value != 0u ? 0 : 1;
			return -1;
		}, pending);
		if (!hit) {
			path.active = m_program.sources_outside_blocks;
			path.slots.clear();
			for (size_t i = 0; i < path.reached.size(); ++i) {
				if (!path.reached[i]) continue;
				const auto& block = m_program.control_flow[i];
				for (auto source: block.sources) path.active[source] = 1;
				path.slots.insert(path.slots.end(), block.srt_reads.begin(), block.srt_reads.end());
			}
		}
		visited = path.reached;
		active = path.active;
		flat.assign(m_program.srt_reads.size(), 0u);
		return refresh_sequence(path.slots.size(), [&](size_t i) { return path.slots[i]; });
	}
	for (;;) {
		reachable.assign(m_program.control_flow.size(), 0u);
		pending.clear();
		pending.push_back(0u);
		while (!pending.empty()) {
			const auto index = pending.back();
			pending.pop_back();
			if (reachable.at(index)) continue;
			reachable[index] = 1u;
			const auto& block = m_program.control_flow[index];
			uint32_t condition = 0;
			const ScopedSpecializationSite site("branch");
			if(m_runtime.current_resource_branch)*m_runtime.current_resource_branch=index;
			if (!block.condition.IsEmpty() &&
			    (m_runtime.read_specialization_memory != nullptr || !m_program.capture_specialization_reads) &&
			    predicate.Evaluate(block.condition, condition)) {
				pending.push_back(block.successors[condition != 0u ? 0u : 1u]);
			} else {
				pending.insert(pending.end(), block.successors.begin(), block.successors.end());
			}
		}
		if (reachable == visited) break;
		visited.swap(reachable);
		if (pc_relight || m_program.control_phi_predecessors.empty()) break;
		// Only unknown values need another evaluation: successful Phi facts remain
		// true as their possible predecessors shrink. Keep uniform-read memos stable.
		ResetUnknowns();
		if (m_clean_evaluator != nullptr) m_clean_evaluator->ResetUnknowns();
		if (branch.has_value()) branch->ResetUnknowns();
	}
	flat.assign(m_program.srt_reads.size(), 0u);
	if (m_program.sources_outside_blocks.size() == m_program.descriptor_sources.size()) {
		active = m_program.sources_outside_blocks;
	} else {
		active.assign(m_program.descriptor_sources.size(), 1u);
		for (const auto& block: m_program.control_flow)
			for (const auto source: block.sources) active.at(source) = 0u;
	}
	for (uint32_t index = 0; index < visited.size(); ++index) {
		if (!visited[index]) continue;
		for (const auto source: m_program.control_flow[index].sources) active[source] = 1u;
	}
	if (pc_relight) {
		bool complete = true;
		for (uint32_t slot = 0; slot < m_program.srt_reads.size(); ++slot) {
			if (!refresh(slot)) { complete = false; break; }
		}
		static std::atomic_uint32_t reports {0};
		if (reports.fetch_add(1, std::memory_order_relaxed) < 24u)
			std::printf("[DS_SRT_PC_WALK] source3_active=%d full_refresh=%d\n",
			    int(active.size() > 3 && active[3]), int(complete));
		if (complete) return true;
		// Retain the Android reachable-read fallback for unsupported inactive reads.
		// Do not replace a descriptor with arbitrary words or change the guest condition.
		flat.assign(m_program.srt_reads.size(), 0u);
		m_reachable_blocks = &visited;
		m_clean_evaluator->m_reachable_blocks = &visited;
		ResetUnknowns();
		m_clean_evaluator->ResetUnknowns();
	}
	for (uint32_t index = 0; index < visited.size(); ++index) {
		if (!visited[index]) continue;
		const auto& slots = m_program.control_flow[index].srt_reads;
		if (!refresh_sequence(slots.size(), [&](size_t i) { return slots[i]; })) return false;
	}
	return true;
}

bool ValidateRuntimeValue(const ResourcePlan& program, Value value, RuntimeValueType type) {
	return RuntimeValidator(program, type).Run(value);
}

bool ValidateWaveUniformValue(const ResourcePlan& program, Value value) {
	return RuntimeValidator(program, RuntimeValueType::Any, true).Run(value);
}


} // namespace Libs::Graphics::ShaderRecompiler::IR
