#include "common/recordShadowStats.h"
#include "graphics/host_gpu/renderer/recordShadow.h"

#include "common/perfStats.h"
#include "graphics/host_gpu/renderer/liveKnobs.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace Libs::Graphics {

namespace {

using namespace Common::RecordShadowStats;

} // namespace

uint32_t RecordShadow::Mask() {
	static const int64_t env = [] {
		const char* value = std::getenv("KYTY_STATE_SHADOW");
		#if defined(__ANDROID__)
		constexpr int64_t default_mask = 7;
#else
		constexpr int64_t default_mask = 0;
#endif
		return value != nullptr ? static_cast<int64_t>(std::strtoul(value, nullptr, 0)) : default_mask;
	}();
	return static_cast<uint32_t>(LiveKnobs::Int("state-shadow", env));
}

namespace {

template <typename T>
uint64_t HandleBits(T handle) {
	return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(static_cast<typename T::CType>(handle)));
}

} // namespace

void RecordShadow::BeginDraw(vk::CommandBuffer command, uint64_t pass_serial,
                             vk::PipelineLayout layout, uint32_t mask) {
	if (m_model.BeginDraw(HandleBits(command), pass_serial, HandleBits(layout), mask)) {
		Add(Resets);
	}
}

void RecordShadow::BindGraphicsPipeline(vk::CommandBuffer command, vk::Pipeline pipeline) {
	if (m_model.RedundantPipeline(HandleBits(pipeline))) {
		Add(PipelineSkipped);
		return;
	}
	Add(PipelineIssued);
	command.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
}

void RecordShadow::PushConstants(vk::CommandBuffer command, vk::PipelineLayout layout,
                                 vk::ShaderStageFlags stages, uint32_t size, const void* data) {
	if (m_model.RedundantPush(HandleBits(layout), static_cast<uint32_t>(VkShaderStageFlags(stages)),
	                          size, data)) {
		Add(PushSkipped);
		return;
	}
	Add(PushIssued);
	command.pushConstants(layout, stages, 0, size, data);
}

void RecordShadow::BindVertexBuffers(vk::CommandBuffer command, uint32_t count,
                                     const vk::Buffer* buffers, const vk::DeviceSize* offsets,
                                     const vk::DeviceSize* sizes) {
	std::array<uint64_t, RecordShadowModel::kMaxVertexSlots> ids {};
	std::array<uint64_t, RecordShadowModel::kMaxVertexSlots> offs {};
	std::array<uint64_t, RecordShadowModel::kMaxVertexSlots> lens {};
	const auto used = std::min<uint32_t>(count, RecordShadowModel::kMaxVertexSlots);
	for (uint32_t i = 0; i < used; i++) {
		ids[i]  = HandleBits(buffers[i]);
		offs[i] = offsets[i];
		lens[i] = sizes[i];
	}
	if (m_model.RedundantVertex(count, ids.data(), offs.data(), lens.data())) {
		Add(VertexSkipped);
		return;
	}
	Add(VertexIssued);
	command.bindVertexBuffers2(0, count, buffers, offsets, sizes, nullptr);
}

void RecordShadow::BindIndexBuffer(vk::CommandBuffer command, vk::Buffer buffer,
                                   vk::DeviceSize offset, vk::IndexType type) {
	if (m_model.RedundantIndex(HandleBits(buffer), offset, static_cast<uint32_t>(type))) {
		Add(IndexSkipped);
		return;
	}
	Add(IndexIssued);
	command.bindIndexBuffer(buffer, offset, type);
}

void RecordShadow::NoteDescriptors(bool push_descriptors, uint32_t writes) {
	Add(push_descriptors ? PushDescDraws : SetDraws);
	if (Common::PerfStats::Enabled()) {
		g_stats[DescWrites].fetch_add(writes, std::memory_order_relaxed);
	}
}

void RecordShadow::Append(std::string& out, double per_frame) { Common::RecordShadowStats::Append(out, per_frame); }

} // namespace Libs::Graphics
