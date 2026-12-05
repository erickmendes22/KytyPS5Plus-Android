#pragma once
#include "common/perfStats.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>
namespace Common::RecordShadowStats {
enum Stat : uint32_t {
	PipelineIssued,
	PipelineSkipped,
	PushIssued,
	PushSkipped,
	VertexIssued,
	VertexSkipped,
	IndexIssued,
	IndexSkipped,
	Resets,
	PushDescDraws,
	SetDraws,
	DescWrites,
	Count
};

// Written by the thread that records draws; read and cleared by the once-a-second reporter.
inline std::array<std::atomic<uint64_t>, Count> g_stats {};

inline void Add(Stat stat) {
	if (!Common::PerfStats::Enabled()) {
		return;
	}
	g_stats[stat].fetch_add(1, std::memory_order_relaxed);
}

inline void Append(std::string& out, double per_frame) {
	std::array<double, Count> v {};
	uint64_t                  any = 0;
	for (uint32_t i = 0; i < Count; i++) {
		const auto n = g_stats[i].exchange(0, std::memory_order_relaxed);
		any += n;
		v[i] = static_cast<double>(n) * per_frame;
	}
	if (any == 0) {
		return;
	}
	char part[256];
	std::snprintf(part, sizeof(part),
	              " shadow: pipe=%.0f/%.0f push=%.0f/%.0f vtx=%.0f/%.0f idx=%.0f/%.0f resets=%.1f desc: push_draws=%.0f set_draws=%.0f writes=%.0f",
	              v[PipelineSkipped], v[PipelineSkipped] + v[PipelineIssued], v[PushSkipped],
	              v[PushSkipped] + v[PushIssued], v[VertexSkipped], v[VertexSkipped] + v[VertexIssued],
	              v[IndexSkipped], v[IndexSkipped] + v[IndexIssued], v[Resets], v[PushDescDraws], v[SetDraws], v[DescWrites]);
	out += part;
}


} // namespace Common::RecordShadowStats
