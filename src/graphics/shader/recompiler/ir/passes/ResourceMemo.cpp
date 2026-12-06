#include "graphics/shader/recompiler/ir/passes/ResourceMemo.h"
#include "common/ufcPureSrtStats.h"
#include "graphics/host_gpu/renderer/ufcPerf.h"
#include "common/srtArithmeticPolicy.h"
#include "graphics/shader/recompiler/ir/passes/ExactMemoKey.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMemoRebase.h"
#include "graphics/host_gpu/renderer/demonsCausalMatrix.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <cstring>

namespace Libs::Graphics::ShaderRecompiler::IR {

namespace {

std::atomic<bool> g_enabled {false};

// Counters of the GPU thread's memos (relaxed: read once a second for the perf log).
std::atomic<uint64_t> g_hits {0};
std::atomic<uint64_t> g_misses {0};
std::atomic<uint64_t> g_stale {0};
std::atomic<uint64_t> g_uncached {0};
std::atomic<uint64_t> g_evicted {0};
std::atomic<uint64_t> g_rebased {0};     // hits whose value sources changed (bases patched)
std::atomic<uint64_t> g_rebase_fail {0}; // hits that could not be rebased: walked
std::atomic<bool>     g_rebase {true};
std::atomic<uint64_t> g_admission_skips{0}, g_cooldown_skips{0}, g_cooldown_hits{0};
std::atomic<uint64_t> g_retained{0};

// KYTY_SRT_MEMO_TRACE: per differing key word (user data 0..63, 64 = shader base, 65 = dispatch
// inputs, 66 = user-data size) how many misses differed there from the closest entry.
constexpr size_t TraceSlots = 67;
std::array<std::atomic<uint64_t>, TraceSlots> g_trace_words {};
std::array<std::atomic<uint64_t>, 5>          g_trace_distance {}; // 1, 2, 3, 4-7, 8+ words
// Walks that a content-keyed memo could have answered (KYTY_SRT_MEMO_TRACE): walks whose read
// bytes (kinds, sizes and values, not addresses) equal an earlier walk of the same source, and of
// those, how many also produced the same resources.
std::atomic<uint64_t> g_trace_walks {0};
std::atomic<uint64_t> g_trace_same_content {0};
std::atomic<uint64_t> g_trace_same_content_result {0};
std::atomic<uint64_t> g_trace_same_result {0};
// ...walks whose whole log (addresses too) equals an earlier walk's: the differing key words fed
// only descriptor values, not addresses or branches.
std::atomic<uint64_t> g_trace_same_log {0};
// ...of those, results equal once buffer/image base addresses are masked (rebasable by patching).
std::atomic<uint64_t> g_trace_same_log_masked {0};

uint64_t HashBytes(uint64_t hash, const void* data, size_t size) {
	const auto* bytes = static_cast<const uint8_t*>(data);
	for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 0x100000001b3ull;
	return hash;
}

uint64_t ContentHash(const SrtReadLog& log) {
	uint64_t hash = 0xcbf29ce484222325ull;
	for (const auto& entry: log.entries) {
		const uint32_t shape[2] = {static_cast<uint32_t>(entry.kind) | (entry.ok ? 0x100u : 0u), entry.bytes};
		hash = HashBytes(hash, shape, sizeof(shape));
	}
	return HashBytes(hash, log.values.data(), log.values.size());
}

uint64_t LogHash(const SrtReadLog& log) {
	uint64_t hash = ContentHash(log);
	for (const auto& entry: log.entries) hash = HashBytes(hash, &entry.address, sizeof(entry.address));
	return hash;
}

// Result hash without V# / T# base addresses (buffer dword0 + dword1[15:0], image dword0 +
// dword1[7:0]) and without the user-data copy.
uint64_t MaskedResultHash(const ResourceSnapshot& snapshot) {
	uint64_t hash = 0xcbf29ce484222325ull;
	for (auto value: snapshot.buffers) {
		value.dwords[0] = 0;
		value.dwords[1] &= ~0xffffu;
		hash = HashBytes(hash, value.dwords.data(), value.dword_count * 4u);
	}
	hash = HashBytes(hash, "|", 1);
	for (auto value: snapshot.images) {
		value.dwords[0] = 0;
		value.dwords[1] &= ~0xffu;
		hash = HashBytes(hash, value.dwords.data(), value.dword_count * 4u);
	}
	hash = HashBytes(hash, "|", 1);
	for (const auto& value: snapshot.samplers) hash = HashBytes(hash, value.dwords.data(), value.dword_count * 4u);
	return HashBytes(hash, snapshot.flattened_srt.data(), snapshot.flattened_srt.size() * 4u);
}

uint64_t ResultHash(const ResourceSnapshot& snapshot) {
	uint64_t hash = 0xcbf29ce484222325ull;
	for (const auto* list: {&snapshot.buffers, &snapshot.images, &snapshot.samplers}) {
		for (const auto& value: *list) hash = HashBytes(hash, value.dwords.data(), value.dword_count * 4u);
		hash = HashBytes(hash, "|", 1);
	}
	return HashBytes(hash, snapshot.flattened_srt.data(), snapshot.flattened_srt.size() * 4u);
}
bool TraceEnabled() {
	static const bool enabled = [] {
		const char* value = std::getenv("KYTY_SRT_MEMO_TRACE");
		return value != nullptr && value[0] == '1';
	}();
	return enabled;
}

void Bump(std::atomic<uint64_t>& counter) {
	counter.store(counter.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
}

// Results kept per shader source (KYTY_SRT_MEMO_SLOTS / live knob memo_slots, default 256).
std::atomic<size_t> g_max_entries {0};

size_t MaxEntries() {
	const auto slots = g_max_entries.load(std::memory_order_relaxed);
	return slots != 0 ? slots : ResourceMemo::SlotsStartValue();
}

uint64_t HashWords(const std::vector<uint32_t>& words) {
	uint64_t hash = 0xcbf29ce484222325ull;
	for (const auto word: words) {
		hash = (hash ^ word) * 0x100000001b3ull;
		hash ^= hash >> 29u;
	}
	return hash;
}

} // namespace

void ResourceMemo::SetEnabled(bool enabled) {
	g_enabled.store(enabled, std::memory_order_relaxed);
}

bool ResourceMemo::Enabled() {
	return g_enabled.load(std::memory_order_relaxed);
}

size_t ResourceMemo::SlotsStartValue() {
	static const size_t slots = [] {
		const char* value = std::getenv("KYTY_SRT_MEMO_SLOTS");
		return value != nullptr ? static_cast<size_t>(std::strtoul(value, nullptr, 10)) : size_t {256};
	}();
	return std::clamp<size_t>(slots, 1, 1024);
}

void ResourceMemo::SetSlots(size_t slots) {
	g_max_entries.store(std::clamp<size_t>(slots, 1, 1024), std::memory_order_relaxed);
}

void ResourceMemo::SetRebase(bool enabled) {
	g_rebase.store(enabled, std::memory_order_relaxed);
}

bool ResourceMemo::RebaseStartValue() {
	const char* value = std::getenv("KYTY_SRT_MEMO_REBASE");
	return value == nullptr || value[0] != '0';
}

ResourceMemo::Stats ResourceMemo::TakeStats() {
	return {.hits     = g_hits.exchange(0, std::memory_order_relaxed),
	        .misses   = g_misses.exchange(0, std::memory_order_relaxed),
	        .stale    = g_stale.exchange(0, std::memory_order_relaxed),
	        .uncached = g_uncached.exchange(0, std::memory_order_relaxed),
	        .evicted  = g_evicted.exchange(0, std::memory_order_relaxed),
	        .rebased  = g_rebased.exchange(0, std::memory_order_relaxed),
	        .rebase_fail = g_rebase_fail.exchange(0, std::memory_order_relaxed),
	        .admission_skips = g_admission_skips.exchange(0, std::memory_order_relaxed),
	        .cooldown_skips = g_cooldown_skips.exchange(0, std::memory_order_relaxed),
	        .cooldown_hits = g_cooldown_hits.exchange(0, std::memory_order_relaxed),
	        .retained = g_retained.exchange(0, std::memory_order_relaxed)};
}

std::string ResourceMemo::TakeMissReport() {
	if (!TraceEnabled()) return {};
	std::array<std::pair<uint64_t, size_t>, TraceSlots> counts {};
	uint64_t total = 0;
	for (size_t i = 0; i < TraceSlots; ++i) {
		counts[i] = {g_trace_words[i].exchange(0, std::memory_order_relaxed), i};
		total += counts[i].first;
	}
	if (total == 0) return {};
	std::ranges::sort(counts, std::greater {});
	std::string report = "diff words:";
	char        part[48];
	for (size_t i = 0; i < 8 && counts[i].first != 0; ++i) {
		const auto slot = counts[i].second;
		if (slot < 64) std::snprintf(part, sizeof(part), " ud%zu=%llu", slot, static_cast<unsigned long long>(counts[i].first));
		else std::snprintf(part, sizeof(part), " %s=%llu", slot == 64 ? "base" : slot == 65 ? "dispatch" : "size",
		                   static_cast<unsigned long long>(counts[i].first));
		report += part;
	}
	const auto walks = g_trace_walks.exchange(0, std::memory_order_relaxed);
	std::snprintf(part, sizeof(part), " | walks=%llu", static_cast<unsigned long long>(walks));
	report += part;
	std::snprintf(part, sizeof(part), " same_content=%llu",
	              static_cast<unsigned long long>(g_trace_same_content.exchange(0, std::memory_order_relaxed)));
	report += part;
	std::snprintf(part, sizeof(part), " +same_result=%llu",
	              static_cast<unsigned long long>(g_trace_same_content_result.exchange(0, std::memory_order_relaxed)));
	report += part;
	std::snprintf(part, sizeof(part), " same_result=%llu",
	              static_cast<unsigned long long>(g_trace_same_result.exchange(0, std::memory_order_relaxed)));
	report += part;
	std::snprintf(part, sizeof(part), " same_log=%llu",
	              static_cast<unsigned long long>(g_trace_same_log.exchange(0, std::memory_order_relaxed)));
	report += part;
	std::snprintf(part, sizeof(part), " +masked_result=%llu",
	              static_cast<unsigned long long>(g_trace_same_log_masked.exchange(0, std::memory_order_relaxed)));
	report += part;
	report += " | closest differs in";
	const char* names[] = {"1", "2", "3", "4-7", "8+"};
	for (size_t i = 0; i < g_trace_distance.size(); ++i) {
		std::snprintf(part, sizeof(part), " %s:%llu", names[i],
		              static_cast<unsigned long long>(g_trace_distance[i].exchange(0, std::memory_order_relaxed)));
		report += part;
	}
	return report;
}

void ResourceMemo::TraceContent(const ResourceSnapshot& snapshot) {
	g_trace_walks.fetch_add(1, std::memory_order_relaxed);
	const auto content = ContentHash(m_log);
	const auto result  = ResultHash(snapshot);
	if (m_trace_content.size() > 8192) m_trace_content.clear();
	if (m_trace_results.size() > 8192) m_trace_results.clear();
	if (const auto found = m_trace_content.find(content); found != m_trace_content.end()) {
		g_trace_same_content.fetch_add(1, std::memory_order_relaxed);
		if (found->second == result) g_trace_same_content_result.fetch_add(1, std::memory_order_relaxed);
	}
	if (!m_trace_results.insert(result).second) g_trace_same_result.fetch_add(1, std::memory_order_relaxed);
	if (m_trace_logs.size() > 8192) m_trace_logs.clear();
	const auto masked = MaskedResultHash(snapshot);
	if (const auto [it, inserted] = m_trace_logs.try_emplace(LogHash(m_log), masked); !inserted) {
		g_trace_same_log.fetch_add(1, std::memory_order_relaxed);
		if (it->second == masked) g_trace_same_log_masked.fetch_add(1, std::memory_order_relaxed);
		it->second = masked;
	}
	m_trace_content[content] = result;
}

void ResourceMemo::TraceMiss() const {
	// Key layout (BuildKey): size, the masked user-data words in index order, base (2), dispatch.
	std::vector<size_t> slots;
	slots.push_back(66);
	for (size_t word = 0; word < m_user_data_words.size(); ++word) {
		for (auto bits = m_user_data_words[word]; bits != 0u; bits &= bits - 1u) {
			const auto index = word * 64u + static_cast<size_t>(std::countr_zero(bits));
			if (m_classes.IsValueWord(index)) continue;
			slots.push_back(std::min<size_t>(index, 63u));
		}
	}
	slots.push_back(64);
	slots.push_back(64);
	const Entry* closest = nullptr;
	size_t       best    = SIZE_MAX;
	for (const auto& entry: m_entries) {
		if (entry.key.size() != m_key.size()) continue; // also skips forgotten entries
		size_t differ = 0;
		for (size_t i = 0; i < m_key.size(); ++i) differ += entry.key[i] != m_key[i] ? 1u : 0u;
		if (differ < best) {
			best    = differ;
			closest = &entry;
		}
	}
	if (closest == nullptr) return;
	for (size_t i = 0; i < m_key.size(); ++i) {
		if (closest->key[i] == m_key[i]) continue;
		const auto slot = i < slots.size() ? slots[i] : 65u;
		g_trace_words[slot].fetch_add(1, std::memory_order_relaxed);
	}
	const size_t bucket = best <= 3 ? best - 1 : best < 8 ? 3 : 4;
	if (best != 0) g_trace_distance[bucket].fetch_add(1, std::memory_order_relaxed);
}

void ResourceMemo::BuildKey(const SrtRuntime& runtime) {
	m_key.clear();
	m_key.push_back(static_cast<uint32_t>(runtime.user_data.size()));
	if (m_exact) m_key.insert(m_key.end(), runtime.user_data.begin(), runtime.user_data.end());
	else for (size_t word = 0; word < m_user_data_words.size(); ++word) {
		for (auto bits = m_user_data_words[word]; bits != 0u; bits &= bits - 1u) {
			const auto index = word * 64u + static_cast<size_t>(std::countr_zero(bits));
			if (m_classes.IsValueWord(index)) continue; // rebased on a hit instead
			m_key.push_back(index < runtime.user_data.size() ? runtime.user_data[index] : 0u);
		}
	}
	m_key.push_back(static_cast<uint32_t>(runtime.shader_base));
	m_key.push_back(static_cast<uint32_t>(runtime.shader_base >> 32u));
	m_key.push_back(static_cast<uint32_t>(runtime.indirect_args_address));
	m_key.push_back(static_cast<uint32_t>(runtime.indirect_args_address >> 32u));
	m_key.push_back(static_cast<uint32_t>(runtime.workgroup_counts.size()));
	m_key.insert(m_key.end(), runtime.workgroup_counts.begin(), runtime.workgroup_counts.end());
	m_hash = HashWords(m_key);
}

uint32_t ResourceMemo::Victim() {
	// Exact-mode invalidated entries keep their reusable vector capacity.
	// Fill a vacant slot before evicting a live entry.
	if (m_exact) {
		for (uint32_t i = 0; i < m_entries.size(); ++i)
			if (m_entries[i].key.empty()) return i;
	}
	if (m_entries.size() < (m_exact ? std::min<size_t>(8, MaxEntries()) : MaxEntries())) {
		m_entries.emplace_back();
		return static_cast<uint32_t>(m_entries.size() - 1u);
	}
	// Clock (second chance): an entry hit since the hand last passed it stays one more round.
	Bump(g_evicted);
	for (;;) {
		if (m_hand >= m_entries.size()) m_hand = 0;
		auto& entry = m_entries[m_hand];
		const auto index = m_hand++;
		if (entry.referenced) {
			entry.referenced = false;
			continue;
		}
		Forget(index);
		return index;
	}
}

void ResourceMemo::Forget(uint32_t index) {
	auto& entry = m_entries[index];
	if (const auto found = m_index.find(entry.hash); found != m_index.end() && found->second == index) {
		m_index.erase(found);
	}
	entry.key.clear();
	entry.observed_key.Clear();
	if (m_observed_last_slot == index) m_observed_last_slot = NoSlot;
	entry.referenced = false;
	entry.clean_retry = 0;
	entry.clean_refusals = 0;
}

// Restrict the path to serial, ordinary graphics/resource walks. The read log
// records ordinary reads, strict reads, branches, host reads and mapped probes.
// A nonempty or incomplete log is never cached. No memory version assumption,
// rebase, skipped GPU readback, or speculative thread is involved.
bool ResourceMemo::MaterializePure(const ResourcePlan& plan, const SrtRuntime& runtime,
                                  ResourceSnapshot& snapshot, ResourceSpecialization& specialization) {
    m_retained_slot = NoSlot;
    if (m_pure_plan != &plan) {
        m_pure_plan = &plan;
        m_pure_entries.clear();
        m_pure_hand = m_pure_cooldown = m_pure_misses = 0;
    }
    const auto direct = [&] { return MaterializeResources(plan, runtime, snapshot, specialization); };
    if (!plan.resource_tracking_complete || !plan.srt_plan_complete || !plan.source_reads.empty() ||
        runtime.read_clean_memory || runtime.read_scalar_run || runtime.read_clean_run ||
        runtime.compare_clean_batch || runtime.read_completed_ordinary || runtime.capture_native_srt ||
        runtime.capture_mixed_srt || runtime.can_native_word || runtime.native_words ||
        runtime.get_producer_sampler_mirror || runtime.producer_sampler_uses ||
        runtime.current_resource_branch || runtime.allow_write_descriptor_gate ||
        runtime.elide_invariant_guards || runtime.preserve_guard_specialization_reads ||
        DemonsCausalMatrix::Mode() == DemonsCausalMatrix::Trace || SrtThreadReaderActive())
        return direct();
    uint64_t mask = UINT64_MAX;
    if (runtime.user_data.size() < 64u) {
        const auto present = (uint64_t{1} << runtime.user_data.size()) - 1u;
        const auto used = plan.resource_user_data_mask & present;
        if (used != present) mask = used;
    }
    const ExactMemoKey key{runtime.user_data, runtime.shader_base, runtime.indirect_args_address,
        runtime.workgroup_counts, mask, runtime.skip_uniform_fill ? 1u : 0u};
    for (const auto& entry : m_pure_entries) {
        if (!key.Matches(entry.key)) continue;
        snapshot = entry.snapshot;
        specialization = entry.specialization;
        // The result also carries raw SGPRs used by the actual guest shader.
        snapshot.user_data.assign(runtime.user_data.begin(), runtime.user_data.end());
        m_pure_misses = 0;
        ::Common::UfcPureSrtStats::Hit();
        return true;
    }
    if (m_pure_cooldown) {
        --m_pure_cooldown;
        return direct();
    }
    SrtReadLog log;
    log.max_value_bytes = 64;
    log.capture_exact_user_data = true;
    std::vector<uint32_t> saved_key;
    key.Assign(saved_key);
    bool ok;
    {
        const ScopedSrtReadLog scope(log, runtime, true);
        ok = MaterializeResources(plan, scope.Runtime(), snapshot, specialization);
    }
    ::Common::UfcPureSrtStats::Walk();
    const bool eligible = ok && log.complete && log.entries.empty() && !snapshot.native_srt &&
        (log.exact_user_data_mask & ~mask) == 0;
    if (eligible) {
        PureEntry next{std::move(saved_key), snapshot, specialization};
        if (m_pure_entries.size() < 4u) m_pure_entries.push_back(std::move(next));
        else {
            m_pure_entries[m_pure_hand] = std::move(next);
            m_pure_hand = (m_pure_hand + 1u) % 4u;
        }
    }
    // Bound the cost of unique SGPR keys or memory-dependent shaders.
    if (!eligible || ++m_pure_misses >= 8u) {
        m_pure_cooldown = 128u;
        m_pure_misses = 0;
    }
    return ok;
}

std::pair<uint64_t, uint64_t> ResourceMemo::TakePureStats() {
    return ::Common::UfcPureSrtStats::Take();
}

bool ResourceMemo::Materialize(const ResourcePlan& plan, const SrtRuntime& runtime,
                               ResourceSnapshot& snapshot, ResourceSpecialization& specialization,
                               Output output) {
	namespace Perf=::Libs::Graphics::UfcPerf;
	Perf::StageScope scope(Perf::Stage::SrtMemo);
	const auto last_output = std::exchange(m_retained_slot, NoSlot);
	static const bool ufc_pure = [] {
		const char* title = std::getenv("KYTY_UFC6_PERF");
		const char* setting = std::getenv("KYTY_UFC6_PURE_SRT");
		return title && std::strcmp(title, "1") == 0 && (!setting || std::strcmp(setting, "0") != 0);
	}();
	const bool local_exact = runtime.local_exact_memo && runtime.read_clean_memory &&
	    plan.resource_tracking_complete && plan.srt_plan_complete;
	const auto note=[&](Perf::FastPath path){if(local_exact)Perf::NoteFastPath(path);};
	if (local_exact) ::Common::UfcPureSrtStats::ExactAttempt();
	if (!Enabled() && !local_exact && ufc_pure) return MaterializePure(plan, runtime, snapshot, specialization);
	// Linked call sources read their code through source_reads, outside the log.
	// F needs the actual address-to-value read log for this draw; rebasing a
	// previous snapshot would preserve values but make its addresses stale.
	if ((!Enabled() && !local_exact) || !plan.source_reads.empty() || DemonsCausalMatrix::Mode()==DemonsCausalMatrix::Trace) {
		Bump(g_uncached);
		return MaterializeResources(plan, runtime, snapshot, specialization);
	}
	// Rebase on/off changes the key layout: start over when it flips.
	const bool exact = runtime.read_clean_memory != nullptr;
	const bool retain = exact && output == Output::Retain;
	const bool rebase = !exact && g_rebase.load(std::memory_order_relaxed);
	static const bool exact_buffer_rebase = [] {
		const char* v = std::getenv("KYTY_DS_SRT_EXACT_BUFFER_REBASE");
		return v && v[0] == '1' && v[1] == '\0';
	}();
	static const bool exact_root_replay = [] {
		const char* v = std::getenv("KYTY_DS_SRT_ROOT_REPLAY");
		return v && v[0] == '1' && v[1] == '\0';
	}();
	static const bool observed_user_data = [] {
		const char* v = std::getenv("KYTY_DS_SRT_OBSERVED_USER_DATA");
		return v && v[0] == '1' && v[1] == '\0';
	}();
	if (!m_classified || rebase != m_rebase || exact != m_exact) {
		m_classes    = rebase ? ClassifyUserData(plan) : UserDataClasses {};
		if (exact && exact_buffer_rebase) m_exact_buffer_bases.Compile(plan);
		if (exact && exact_root_replay) m_exact_root.Compile(plan);
		m_classified = true;
		m_rebase     = rebase;
		m_exact      = exact;
		m_exact_attempts = m_exact_hits = m_exact_cooldown = 0;
		m_exact_admission.ResetPolicy();
		m_native_backoff.Reset();
		m_has_observed_keys = false;
		m_observed_last_slot = NoSlot;
		m_entries.clear();
		m_index.clear();
		m_hand = 0;
	}
	const bool native_backoff=exact && runtime.measured_indirect_runs && runtime.capture_mixed_srt;
	if(m_native_backoff.Skip(native_backoff,m_index.empty())) {
		Bump(g_cooldown_skips); note(Perf::FastPath::SrtMemoCooldown);
		Bump(g_uncached);
		return MaterializeResources(plan,runtime,snapshot,specialization);
	}
	// Recover the serial 789 path: full user-data key and bounded eight slots.
	// During backoff retain any useful entries; don't log or insert new misses.
	bool collect = true;
	if (exact) {
		if (m_exact_attempts == 64) {
			m_exact_admission.FinishWindow(true, m_exact_hits);
			if (m_exact_hits < 16) {
				// UFC cold plans with zero hits take the ordinary exact walk longer;
				// periodically retry; never penalize a window with any useful entry.
				m_exact_cooldown = ::Common::SrtArithmeticPolicy::ColdCooldown(local_exact, m_exact_hits);
				if (m_exact_hits == 0) {
					m_entries.clear(); m_index.clear(); m_hand = 0;
					m_exact_admission.Reset();
					m_has_observed_keys = false;
					m_observed_last_slot = NoSlot;
				}
			}
			m_exact_attempts = m_exact_hits = 0;
		}
		if (m_exact_cooldown != 0) {
			--m_exact_cooldown;
			collect = false;
			if (m_index.empty()) {
				Bump(g_cooldown_skips); note(Perf::FastPath::SrtMemoCooldown);
				Bump(g_uncached);
				return MaterializeResources(plan, runtime, snapshot, specialization);
			}
		} else {
			++m_exact_attempts;
		}
	}
	uint64_t user_data_mask = UINT64_MAX;
	if (exact && runtime.project_exact_user_data && runtime.read_memory != nullptr &&
	    runtime.user_data.size() < 64u) {
		const auto present = (uint64_t{1} << runtime.user_data.size()) - 1u;
		const auto used = plan.resource_user_data_mask & present;
		if (used != present) user_data_mask = used;
	}
	const auto root_base = exact && exact_root_replay && runtime.project_exact_user_data &&
	    runtime.read_memory != nullptr && runtime.compare_clean_batch != nullptr
	    ? m_exact_root.Base(runtime.user_data) : uint64_t{0};
	const bool root_rebase = root_base != 0;
	const bool base_rebase = !root_rebase && exact && exact_buffer_rebase && runtime.project_exact_user_data &&
	    runtime.read_memory != nullptr && m_exact_buffer_bases.EnabledFor(runtime.user_data);
	if (base_rebase || root_rebase) {
		const auto present = (uint64_t{1} << runtime.user_data.size()) - 1u;
		user_data_mask = (user_data_mask & present) &
		    ~(root_rebase ? m_exact_root.Mask() : m_exact_buffer_bases.Mask());
	}
	// Don't replay a snapshot/validation log made with a different host-only
	// fill or control-dependency policy (direct and indirect can share a shader).
	const uint32_t materialize_policy =
	    (runtime.CanElideInvariantGuards(plan.capture_specialization_reads) &&
	     !plan.control_flow.empty() ? 1u : 0u) |
	    (runtime.skip_uniform_fill && plan.uniform_fill.fill.words ? 2u : 0u) |
	    (base_rebase ? 4u : 0u) | (root_rebase ? 8u : 0u);
	const ExactMemoKey exact_key {runtime.user_data, runtime.shader_base,
	                             plan.resource_uses_dispatch_counts ? runtime.indirect_args_address : 0u,
	                             plan.resource_uses_dispatch_counts ? runtime.workgroup_counts : std::span<const uint32_t>{},
	                             user_data_mask, materialize_policy};
	// The projected-key contract guarantees stable, caller-owned SGPRs.
	// Do not combine this proof with either address-rebasing policy.
	const bool observed_mode = observed_user_data && exact && !root_rebase && !base_rebase &&
	    runtime.project_exact_user_data && runtime.read_memory && runtime.mapped &&
	    runtime.user_data.size() < 64 && !runtime.native_words &&
	    !runtime.current_resource_branch && plan.resource_tracking_complete &&
	    plan.srt_plan_complete && plan.shader_hash != 0xbcbcc6ba1e68c974ull;
	uint32_t slot = NoSlot;
	bool observed_hit = false;
	bool matches_retained_key = retain && last_output < m_entries.size() &&
	                                  exact_key.Matches(m_entries[last_output].key);
	if (matches_retained_key) {
		slot = last_output;
		m_hash = m_entries[slot].hash;
	} else {
		if (exact) m_hash = exact_key.Hash();
		else BuildKey(runtime);
		if (const auto found = m_index.find(m_hash); found != m_index.end() &&
		    (exact ? exact_key.Matches(m_entries[found->second].key)
		           : m_entries[found->second].key == m_key)) {
			slot = found->second;
		}
	}
	if (slot == NoSlot && observed_mode && m_has_observed_keys) {
		const auto matches_observed = [&](uint32_t i) {
			return i < m_entries.size() && !m_entries[i].key.empty() &&
			       m_entries[i].observed_key.Matches(exact_key);
		};
		// At most eight existing exact slots; no larger memo or new hash map.
		if (matches_observed(m_observed_last_slot)) slot = m_observed_last_slot;
		else for (uint32_t i = 0; i < m_entries.size(); ++i) {
			if (i != m_observed_last_slot && matches_observed(i)) { slot = i; break; }
		}
		if (slot != NoSlot) {
			observed_hit = true;
			matches_retained_key = retain && last_output == slot;
		}
	}
	if (slot != NoSlot) {
		auto& entry = m_entries[slot];
		if (entry.clean_retry != 0) {
			--entry.clean_retry;
			Bump(g_uncached);
			return MaterializeResources(plan, runtime, snapshot, specialization);
		}
		// Compile validation only on the first matching key that reads memory.
		const bool memory_free = entry.log.complete && entry.log.entries.empty();
		if (!memory_free && exact && (root_rebase || runtime.read_clean_run != nullptr) && !entry.clean_replay.compiled)
			entry.clean_replay.Compile(entry.log);
		bool refused = false;
		const bool bases_valid = !base_rebase ||
		    m_exact_buffer_bases.Validate(entry.snapshot, runtime.user_data);
		bool log_matches = false;
		const bool relocated = root_rebase && entry.root_base != root_base;
		if (bases_valid) {
			if (relocated) {
				// Only the pure batch callback can validate a shifted log. Never
				// fall through to the old addresses on a refusal or mismatch.
				if (m_exact_root.Relocate(entry.clean_replay.batch, entry.root_base, root_base, m_relocated_batch)) {
					const auto result = runtime.compare_clean_batch(m_relocated_batch, entry.log.values);
					log_matches = result == ::Common::SrtBatchCompare::Result::Equal;
					refused = result == ::Common::SrtBatchCompare::Result::Refused;
				}
			} else {
				log_matches = memory_free || SrtReadLogMatches(entry.log, runtime, &entry.clean_replay,
				                                             (exact_key.IsProjected() || observed_hit) ? &refused : nullptr);
			}
		}
		if (log_matches) {
			entry.clean_refusals = 0;
			if (!matches_retained_key) {
				snapshot       = entry.snapshot;
				specialization = entry.specialization;
			}
			// The snapshot carries all user data, including words the walk did not read.
			if (!exact || exact_key.IsProjected() || observed_user_data)
				snapshot.user_data.assign(runtime.user_data.begin(), runtime.user_data.end());
			const auto rebased = base_rebase
			    ? (m_exact_buffer_bases.Apply(snapshot, runtime.user_data) ? RebaseResult::Patched : RebaseResult::Same)
			    : exact ? (relocated ? RebaseResult::Patched : RebaseResult::Same) : Rebase(plan, runtime, entry, snapshot);
			if (rebased != RebaseResult::Failed) {
				if (retain) m_retained_slot = slot;
				if (observed_hit) m_observed_last_slot = slot;
				if (matches_retained_key) Bump(g_retained);
				entry.referenced = true;
				Bump(g_hits);
				if (local_exact) ::Common::UfcPureSrtStats::ExactHit();
				note(Perf::FastPath::SrtMemoHit);
				if (exact) {
					if (collect) ++m_exact_hits;
					else Bump(g_cooldown_hits);
				}
				if (rebased == RebaseResult::Patched) Bump(g_rebased);
				return true;
			}
			Bump(g_rebase_fail);
		} else {
			Bump(g_stale); note(Perf::FastPath::SrtMemoStale);
			if (refused) {
				note(Perf::FastPath::SrtMemoRefusal);
				// Projecting the key can expose a dirty entry on every draw.
				// Retry a one-off refusal on the next draw. Back off only
				// after repeated refusals of this key, up to 31 opportunities.
				entry.clean_retry = (1u << entry.clean_refusals) - 1u;
				if (entry.clean_refusals < 5u) ++entry.clean_refusals;
				return MaterializeResources(plan, runtime, snapshot, specialization);
			}
		}
		// An observed-key match may have a different full static hash.
		// A failed validation cannot replace that entry under the new hash.
		if (observed_hit) slot = NoSlot;
	} else {
		if (exact && !collect) {
			Bump(g_cooldown_skips); note(Perf::FastPath::SrtMemoCooldown);
			Bump(g_uncached);
			return MaterializeResources(plan, runtime, snapshot, specialization);
		}
		const bool full = m_index.size() >= std::min<size_t>(8, MaxEntries());
		if (exact && m_exact_admission.RequireRepeat(true, full) &&
		    !m_exact_admission.Observe(m_hash)) {
			if (local_exact && !full) ::Common::UfcPureSrtStats::ColdSkip();
			Bump(g_admission_skips); note(Perf::FastPath::SrtMemoAdmission);
			Bump(g_uncached);
			return MaterializeResources(plan, runtime, snapshot, specialization);
		}
		Bump(g_misses); note(Perf::FastPath::SrtMemoKeyMiss);
		if (!exact && TraceEnabled() && !m_entries.empty()) TraceMiss();
	}
	if (exact && !collect) {
		// A stale/rebase-failed entry is already counted as such, not again
		// as uncached. Discard it; do not collect new logs in cooldown.
		if (slot != NoSlot) Forget(slot);
		Bump(g_cooldown_skips); note(Perf::FastPath::SrtMemoCooldown);
		return MaterializeResources(plan, runtime, snapshot, specialization);
	}
	// Capture a new key before the first reader, as BuildKey did. For a
	// matching but stale entry its stored key is already that exact snapshot;
	// do not rebuild it from inputs a validation/materialization callback may
	// have changed. Hits and rejected misses never need a temporary key copy.
	const bool keep_exact_key = exact && slot != NoSlot;
	if (exact && !keep_exact_key) exact_key.Assign(m_key);
	bool ok = false;
	{
		m_log.max_value_bytes = exact ? 4096 : SrtReadLog::MaxValueBytes;
		m_log.capture_exact_user_data = observed_mode;
		const ScopedSrtReadLog scope(m_log, runtime, exact);
		ok = MaterializeResources(plan, scope.Runtime(), snapshot, specialization);
	}
	if (!ok) return false;
	m_native_backoff.Observe(native_backoff,m_index.empty(),bool(snapshot.native_srt));
	if (snapshot.native_srt || !m_log.complete || (root_rebase && !m_exact_root.LogEligible(m_log, snapshot, root_base))) {
		note(Perf::FastPath::SrtMemoCaptureRejected);
		if (slot != NoSlot) Forget(slot);
		return true;
	}
	note(Perf::FastPath::SrtMemoCaptured);
	if (TraceEnabled()) TraceContent(snapshot);
	// Keys hold the union of the words read so far: a walk that read a new word starts over.
	bool grew = false;
	if (m_user_data_words.size() < m_log.user_data_words.size()) {
		m_user_data_words.resize(m_log.user_data_words.size(), 0u);
	}
	for (size_t i = 0; i < m_log.user_data_words.size(); ++i) {
		grew |= (m_log.user_data_words[i] & ~m_user_data_words[i]) != 0u;
		m_user_data_words[i] |= m_log.user_data_words[i];
	}
	if (grew && !exact) {
		m_entries.clear();
		m_index.clear();
		m_hand = 0;
		slot   = NoSlot;
		BuildKey(runtime);
	}
	if (slot == NoSlot) {
		slot = Victim();
		// A different key with the same hash loses its index entry (it can no longer be found).
		if (const auto found = m_index.find(m_hash); found != m_index.end()) Forget(found->second);
		m_index[m_hash] = slot;
	}
	auto& entry = m_entries[slot];
	entry.hash  = m_hash;
	entry.root_base = root_base;
	if (!keep_exact_key) entry.key = m_key;
	// Changed bytes can keep precisely the same ordered access structure.
    // Reuse only that structure; the swapped log contains all current values.
    const bool same_read_shape = entry.clean_replay.SameShape(entry.log, m_log);
	std::swap(entry.log, m_log);
	if (!same_read_shape) entry.clean_replay.Clear();
	entry.snapshot       = snapshot;
	// An exact projected hit always emits user data from the current draw.
	if (exact_key.IsProjected()) entry.snapshot.user_data.clear();
	entry.specialization = specialization;
	entry.observed_key.Clear();
	if (observed_mode && entry.log.capture_exact_user_data && !snapshot.native_srt &&
	    !snapshot.ds_transition_descriptor.captured) {
		entry.observed_key.Compile(exact_key, entry.key, entry.log.exact_user_data_mask);
		if (entry.observed_key.Valid()) {
			m_has_observed_keys = true;
			m_observed_last_slot = slot;
		}
	}
	entry.referenced     = false;
	entry.clean_refusals = 0;
	if (retain) m_retained_slot = slot;
	if (!m_classes.Empty()) {
		// The raw values of the value sources this walk produced, to rebase from on a hit.
		entry.value_active.assign(plan.active_sources().begin(), plan.active_sources().end());
		if (!EvaluateValueSources(plan, runtime, m_classes.value_sources, entry.value_active, entry.value_raw)) {
			Forget(slot);
		}
	}
	return true;
}

ResourceMemo::RebaseResult ResourceMemo::Rebase(const ResourcePlan& plan, const SrtRuntime& runtime,
                                                const Entry& entry, ResourceSnapshot& snapshot) {
	if (m_classes.Empty()) return RebaseResult::Same;
	if (!EvaluateValueSources(plan, runtime, m_classes.value_sources, entry.value_active, m_current)) {
		return RebaseResult::Failed; // counted as rebase_fail; rare (the reads were just validated)
	}
	if (m_current == entry.value_raw) return RebaseResult::Same;
	return RebaseSnapshot(plan, m_classes.value_sources, entry.value_raw, m_current, snapshot)
	           ? RebaseResult::Patched
	           : RebaseResult::Failed;
}

} // namespace Libs::Graphics::ShaderRecompiler::IR
