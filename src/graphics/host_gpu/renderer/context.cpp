#include "common/assert.h"
#include "common/common.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/perfWaits.h"
#include "common/profiler.h"
#include "graphics/host_gpu/gpuFatal.h"
#include "common/threads.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/colorRenderTarget.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/depthRenderTarget.h"
#include "graphics/host_gpu/renderer/gpuTimer.h"
#include "graphics/host_gpu/renderer/image/imageView.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/astroAttachmentReopen.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <array>
#include <bit>
#include <cstring>
#include <cstdlib>
#include "graphics/host_gpu/renderer/ufcPerf.h"
#include "graphics/presentation/window/vulkanDriver.h"
namespace Libs::Graphics {

CommandBuffer::CommandBuffer(CommandScheduler& scheduler)
    : m_context(scheduler.Context()), m_graphics(scheduler.Graphics()), m_scheduler(scheduler),
      m_hoist_barriers(RenderPassMode(scheduler.Graphics()) != 0 && Config::GetLayoutMode() >= 2),
      m_timer(scheduler.Timer()) {}

uint32_t CommandBuffer::RenderPassMode(const GraphicContext& graphics) {
	static const uint32_t mode = [&graphics] {
		const auto configured = Config::GetRenderPassMode();
		// Auto: immediate passes. Deferred passes (secondary command buffers) were measured
		// slower on Turnip v32 (Astro Bot intro: the hot 1080p single-draw pass went from
		// 3.3 ms to 9.2 ms each), so modes 1/2 stay opt-in.
		const auto resolved = configured == Config::RENDER_PASS_MODE_AUTO ? 0u : configured;
		LOGF("Render pass mode: %u%s (vendor 0x%04x), layout mode %u\n", resolved,
		     configured == Config::RENDER_PASS_MODE_AUTO ? " (auto)" : "",
		     graphics.GetPhysicalDeviceProperties().vendorID, Config::GetLayoutMode());
		return resolved;
	}();
	return mode;
}

void CommandBuffer::MarkGpu(const char* kind, uint64_t hash) const {
	if (m_timer.Enabled()) {
		m_timer.Mark(Handle(), kind, hash);
	}
}

void CommandBuffer::MarkGpu(const char* kind, uint64_t hash, const GpuPassInfo& info) const {
	// Inside a deferred pass the primary buffer runs before the pass's draws; no marks there.
	if (m_timer.Enabled() && m_pass_buffer == nullptr) {
		m_timer.Mark(Handle(), kind, hash, info);
	}
}

bool CommandBuffer::IsInvalid() const {
	return m_buffer == nullptr;
}

vk::CommandBuffer CommandBuffer::Handle() const {
	EXIT_IF(IsInvalid());
	return m_buffer;
}

vk::CommandBuffer CommandBuffer::PassHandle() const {
	if (!m_rendering) {
		EXIT("render pass commands recorded outside an open render pass\n");
	}
	return m_pass_buffer != nullptr ? m_pass_buffer : Handle();
}

bool CommandBuffer::DefersRenderPasses() const {
	static const bool deferred = RenderPassMode(m_graphics) != 0;
	return deferred;
}

// Inspired by upstream tarek369/KytyPS5-Android 3f5c464 (Jetsku state shadow).
// Track only graphics pipeline state within the current pass command buffer.
void CommandBuffer::BindGraphicsPipeline(vk::Pipeline pipeline) const {
	static const bool enabled = [] {
		const char* value = std::getenv("KYTY_DS_PIPE_STATE");
		return value && value[0] == '1' && value[1] == '\0';
	}();
	const bool shadow = enabled || (RecordShadow::Mask() & RecordShadowModel::Pipeline) != 0;
	const bool skip = shadow && m_pass_pipeline == pipeline;
	if (!skip) PassHandle().bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
	m_pass_pipeline = pipeline;
	if (shadow) UfcPerf::NoteStateBind(skip);
}

void CommandBuffer::Begin() {
	// Vulkan binary identity is established before a command buffer can begin.
	static const bool capture = AstroCrashEvidence::EnabledFor(
	    UfcPerf::AstroEnabled(), VulkanDriver::DriverCacheIdentity());
	m_crash_enabled = capture;
	if (capture) {
		SetDebugInfo(static_cast<uint32_t>(CommandBufferDebugOp::Unknown), 0);
		m_crash_ops.Clear();
	}
	m_record_shadow.Reset();
	m_pass_pipeline = nullptr;
	EXIT_IF(m_rendering || IsInvalid());
	auto buffer = Handle();

	vk::CommandBufferBeginInfo begin_info {};
	begin_info.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;

	auto result = buffer.begin(&begin_info);

	CheckGpuResult("vkBeginCommandBuffer", result);
}

void CommandBuffer::End() const {
	EndRendering(PassEnd::Submit);
	auto buffer = Handle();

	auto result = buffer.end();

	CheckGpuResult("vkEndCommandBuffer", result);
}

void CommandBuffer::SetDebugInfo(uint32_t op, uint64_t submit_id, uint32_t arg0, uint32_t arg1,
                                 uint32_t arg2, uint32_t arg3, uint64_t arg4) {
	m_debug_op        = op;
	m_debug_submit_id = submit_id;
	m_debug_arg0      = arg0;
	m_debug_arg1      = arg1;
	m_debug_arg2      = arg2;
	m_debug_arg3      = arg3;
	m_debug_arg4      = arg4;
}

// Same targets and geometry; the load ops only matter when the pass begins (KYTY_RP_OPS gives
// the first draw of a pass a loadOp CLEAR that later draws of the pass do not repeat).
static bool SamePass(const RenderState& open, const RenderState& next) {
	if (open == next) return true;
	auto a = open;
	auto b = next;
	for (auto* s: {&a, &b}) {
		AstroAttachmentReopen::IgnoreScope(*s);
		for (auto& c: s->color_attachments) {
			c.is_clear    = false;
			c.clear_value = {};
		}
	}
	return a == b;
}

void CommandBuffer::BeginRendering(const RenderState& state) const {
	if (m_rendering && SamePass(m_render_state, state)) {
		return;
	}
	EXIT_IF(state.width == 0 || state.height == 0 || state.num_layers == 0 ||
	        state.num_color_attachments > RENDER_COLOR_ATTACHMENTS_MAX);
	if (m_rendering) {
		// (Not unconditionally: opening a pass is not "something else recorded", PrimaryEpoch.)
		EndRendering(PassEnd::State);
	}
	MarkGpu("misc");
	if (DefersRenderPasses()) {
		BeginPassBuffer(state);
	} else {
		RecordBeginRendering(state, false);
	}
	m_render_state = state;
	m_rendering    = true;
	m_pass_serial++;
	m_record_shadow.Reset();
	m_pass_pipeline = nullptr;
}

void CommandBuffer::BeginPassBuffer(const RenderState& state) const {
	EXIT_IF(m_pass_buffer != nullptr);
	std::array<vk::Format, RENDER_COLOR_ATTACHMENTS_MAX> formats {};
	for (uint32_t i = 0; i < state.num_color_attachments; i++) {
		formats[i] = state.color_attachments[i].format;
	}
	vk::CommandBufferInheritanceRenderingInfo rendering {};
	rendering.colorAttachmentCount    = state.num_color_attachments;
	rendering.pColorAttachmentFormats = formats.data();
	rendering.depthAttachmentFormat   = state.depth_format;
	rendering.stencilAttachmentFormat = state.stencil_format;
	rendering.rasterizationSamples    = vulkan_sample_count(state.samples);
	EXIT_IF(rendering.rasterizationSamples == vk::SampleCountFlagBits {});
	vk::CommandBufferInheritanceInfo inheritance {};
	inheritance.pNext = &rendering;
	vk::CommandBufferBeginInfo begin {};
	begin.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit |
	              vk::CommandBufferUsageFlagBits::eRenderPassContinue;
	begin.pInheritanceInfo = &inheritance;
	m_pass_buffer          = m_scheduler.CommitPassBuffer();
	EXIT_IF(m_pass_buffer == nullptr);
	const auto result = m_pass_buffer.begin(&begin);
	EXIT_NOT_IMPLEMENTED(result != vk::Result::eSuccess);
	// Dynamic state does not carry into a secondary command buffer.
	m_scheduler.GetDynamicState().Invalidate();
}

void CommandBuffer::RecordBeginRendering(const RenderState& state, bool secondary) const {
	std::array<vk::RenderingAttachmentInfo, RENDER_COLOR_ATTACHMENTS_MAX> colors {};
	for (uint32_t i = 0; i < state.num_color_attachments; i++) {
		const auto& attachment = state.color_attachments[i];
		colors[i].imageView    = attachment.image_view;
		colors[i].imageLayout  = attachment.image_layout;
		colors[i].loadOp =
		    attachment.is_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad;
		colors[i].storeOp                 = vk::AttachmentStoreOp::eStore;
		colors[i].clearValue.color.uint32 = attachment.clear_value;
	}

	const auto&                 depth_stencil = state.depth_stencil_attachment;
	vk::RenderingAttachmentInfo depth {};
	depth.imageView   = depth_stencil.image_view;
	depth.imageLayout = depth_stencil.image_layout;
	depth.loadOp =
	    depth_stencil.depth_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad;
	depth.storeOp                       = vk::AttachmentStoreOp::eStore;
	depth.clearValue.depthStencil.depth = std::bit_cast<float>(depth_stencil.clear_value[0]);

	vk::RenderingAttachmentInfo stencil {};
	stencil.imageView   = depth_stencil.image_view;
	stencil.imageLayout = depth_stencil.image_layout;
	stencil.loadOp =
	    depth_stencil.stencil_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad;
	stencil.storeOp                         = vk::AttachmentStoreOp::eStore;
	stencil.clearValue.depthStencil.stencil = depth_stencil.clear_value[1];

	vk::RenderingInfo rendering {};
	rendering.renderArea.extent    = {state.width, state.height};
	rendering.layerCount           = state.num_layers;
	rendering.colorAttachmentCount = state.num_color_attachments;
	rendering.pColorAttachments    = colors.data();
	rendering.pDepthAttachment     = depth_stencil.has_depth ? &depth : nullptr;
	rendering.pStencilAttachment   = depth_stencil.has_stencil ? &stencil : nullptr;
	if (secondary) {
		rendering.flags = vk::RenderingFlagBits::eContentsSecondaryCommandBuffers;
	}
	// Same-layout transitions avoid splitting an open pass, but a different
	// dynamic-rendering scope needs an explicit attachment memory dependency.
	if (const auto access = state.astro_reopen_access; access) {
		constexpr auto writes = vk::AccessFlagBits2::eColorAttachmentWrite |
		                        vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
		vk::PipelineStageFlags2 stages {};
		if (access & vk::AccessFlagBits2::eColorAttachmentWrite)
			stages |= vk::PipelineStageFlagBits2::eColorAttachmentOutput;
		if (access & vk::AccessFlagBits2::eDepthStencilAttachmentWrite)
			stages |= vk::PipelineStageFlagBits2::eEarlyFragmentTests |
			          vk::PipelineStageFlagBits2::eLateFragmentTests;
		if (access & vk::AccessFlagBits2::eShaderRead)
			stages |= vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader;
		vk::MemoryBarrier2 barrier {};
		barrier.srcStageMask = stages;
		barrier.srcAccessMask = access & writes;
		barrier.dstStageMask = stages;
		barrier.dstAccessMask = access;
		vk::DependencyInfo dependency {};
		dependency.memoryBarrierCount = 1;
		dependency.pMemoryBarriers = &barrier;
		Handle().pipelineBarrier2(dependency);
		static std::atomic_uint64_t count{0};
		const auto n = count.fetch_add(1,std::memory_order_relaxed)+1;
		if (n <= 16 || (n & (n-1)) == 0)
			std::printf("[ASTRO_PASS_REOPEN] count=%llu extent=%ux%u access=0x%llx stages=0x%llx\n",
			    static_cast<unsigned long long>(n), state.width, state.height,
			    static_cast<unsigned long long>(static_cast<VkAccessFlags2>(access)),
			    static_cast<unsigned long long>(static_cast<VkPipelineStageFlags2>(stages)));
	}
	Handle().beginRendering(rendering);
	// Compare the complete admitted scope, not just an image stamp. Another
	// attachment can mask the old omission by contributing the same access.
	const auto& evidence = state.astro_reopen_evidence;
	if (evidence.ranges) {
		static std::atomic_uint64_t scopes{0}, mixed_scopes{0}, added_scopes{0};
		const auto n = scopes.fetch_add(1, std::memory_order_relaxed) + 1;
		const auto access = static_cast<uint64_t>(static_cast<VkAccessFlags2>(state.astro_reopen_access));
		const auto added = evidence.Added(access);
		const auto mixed = evidence.mixed
		    ? mixed_scopes.fetch_add(1, std::memory_order_relaxed) + 1 : 0;
		const auto changed = added
		    ? added_scopes.fetch_add(1, std::memory_order_relaxed) + 1 : 0;
		const auto sample = [](uint64_t v) { return v && (v <= 16 || (v & (v - 1)) == 0); };
		if (sample(n) || sample(mixed) || sample(changed)) {
			const auto& w = evidence.sample;
			std::printf("[ASTRO_PASS_COVERAGE] scopes=%llu mixed_total=%llu changed_total=%llu "
			            "frame=%llu acquire_tick=%llu shader=0x%llx address=0x%llx version_at_acquire=%llu "
			            "base_mip=%u levels=%u base_layer=%u layers=%u selected=%u barriered=%u "
			            "ranges=%u multi=%u mixed=%u old_scope=0x%llx new_scope=0x%llx added=0x%llx "
			            "recorded=1 secondary=%u\n",
			    static_cast<unsigned long long>(n),
			    static_cast<unsigned long long>(mixed_scopes.load(std::memory_order_relaxed)),
			    static_cast<unsigned long long>(added_scopes.load(std::memory_order_relaxed)),
			    static_cast<unsigned long long>(w.frame), static_cast<unsigned long long>(w.tick),
			    static_cast<unsigned long long>(w.shader), static_cast<unsigned long long>(w.address),
			    static_cast<unsigned long long>(w.version),
			    w.base_level, w.levels, w.base_layer, w.layers, w.selected, w.barriered,
			    evidence.ranges, evidence.multi, evidence.mixed,
			    static_cast<unsigned long long>(evidence.old_access),
			    static_cast<unsigned long long>(access), static_cast<unsigned long long>(added),
			    static_cast<unsigned>(secondary));
		}
	}
	Common::PerfStats::Count(Common::PerfStats::Counter::RenderPasses);
}

// KYTY_PASS_BARRIER=1 (opt-in): orders every finished render pass before everything recorded
// after it (later passes, compute dispatches incl. emulated mesh stages and indirect fix-ups,
// copies), like the fenced pass breadcrumbs of round 5 without the fill. Not proven to cure the
// crash-landing device loss: the narrower graphics -> compute variant still lost it (r6_c2_fix),
// and the one run of this form was cut by the thermal guard.
// KYTY_PASS_BARRIER=2: the barrier of a fenced pass breadcrumb instead (all earlier work, any
// write, made visible to everything including the host: on Turnip a full wait for idle plus a
// cache flush and invalidate), again without the fill.
void CommandBuffer::OrderPassBeforeLaterWork() const {
	static const int mode = [] {
		const char* value = std::getenv("KYTY_PASS_BARRIER");
		if (value == nullptr || value[0] == '\0' || value[0] == '0') {
			return 0;
		}
		return value[0] == '2' ? 2 : 1;
	}();
	if (mode == 0) {
		return;
	}
	if (mode == 2) {
		vk::MemoryBarrier full {};
		full.srcAccessMask = vk::AccessFlagBits::eMemoryWrite;
		full.dstAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite |
		                     vk::AccessFlagBits::eHostRead;
		Handle().pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
		                         vk::PipelineStageFlagBits::eAllCommands |
		                             vk::PipelineStageFlagBits::eHost,
		                         {}, 1, &full, 0, nullptr, 0, nullptr);
		Common::PerfStats::Count(Common::PerfStats::Counter::GraphicsComputeBarriers);
		return;
	}
	vk::MemoryBarrier barrier {};
	barrier.srcAccessMask = vk::AccessFlagBits::eShaderWrite |
	                        vk::AccessFlagBits::eColorAttachmentWrite |
	                        vk::AccessFlagBits::eDepthStencilAttachmentWrite;
	barrier.dstAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite;
	Handle().pipelineBarrier(vk::PipelineStageFlagBits::eAllGraphics,
	                         vk::PipelineStageFlagBits::eAllCommands, {}, 1, &barrier, 0, nullptr,
	                         0, nullptr);
	Common::PerfStats::Count(Common::PerfStats::Counter::GraphicsComputeBarriers);
}

void CommandBuffer::EndRendering(PassEnd reason) const {
	if (m_rendering || (reason != PassEnd::State && reason != PassEnd::Attach)) {
		m_primary_epoch++;
		m_epoch_reason = reason;
	}
	if (!m_rendering) {
		return;
	}
	if (m_pass_draws != 0 && Common::PerfStats::Enabled()) {
		using Common::PerfStats::Counter;
		static constexpr std::array kReasonCounters {
		    Counter::PassEndState,  Counter::PassEndTransit,     Counter::PassEndAttach,
		    Counter::PassEndImageCopy, Counter::PassEndBuffer,   Counter::PassEndCompute,
		    Counter::PassEndShaderWrite, Counter::PassEndSubmit, Counter::PassEndOther};
		static_assert(kReasonCounters.size() == static_cast<size_t>(PassEnd::Other) + 1);
		Common::PerfStats::Count(kReasonCounters[static_cast<size_t>(reason)]);
	}
	if (m_pass_buffer != nullptr) {
		EXIT_NOT_IMPLEMENTED(m_pass_buffer.end() != vk::Result::eSuccess);
		RecordBeginRendering(m_render_state, true);
		Handle().executeCommands(1, &m_pass_buffer);
		m_pass_buffer = nullptr;
	}
	Handle().endRendering();
	if (m_timer.Enabled()) {
		m_timer.Mark(Handle(), "pass", m_pass_shader,
		             {.width   = m_render_state.width,
		              .height  = m_render_state.height,
		              .colors  = m_render_state.num_color_attachments,
		              .depth   = m_render_state.depth_stencil_attachment.image_view != nullptr,
		              .draws   = m_pass_draws,
		              .indices = m_pass_indices,
                      .aux = m_pass_aux});
	}
	m_pass_shader  = 0;
    m_pass_aux=0;
	m_pass_draws   = 0;
	m_pass_indices = 0;
	m_record_shadow.Reset();
	m_pass_pipeline = nullptr;
	m_rendering    = false;
	m_render_state = {};
	OrderPassBeforeLaterWork();
}

} // namespace Libs::Graphics
