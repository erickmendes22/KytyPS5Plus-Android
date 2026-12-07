#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/priorityBackingWrite.h"
#include "graphics/host_gpu/renderer/submitStats.h"
#include "graphics/host_gpu/renderer/ufcPerf.h"
#include <chrono>

#include "common/assert.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/perfWaits.h"
#include "common/profiler.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/gpuFatal.h"
#include "kernel/addressFold.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <optional>

namespace Libs::Graphics {

static thread_local CommandScheduler* g_deferred_callback_scheduler = nullptr;

namespace {

void ReportVulkanFatal(const char* what, vk::Result result, uint64_t tick, uint32_t debug_op,
                       uint64_t debug_submit, uint32_t arg0, uint32_t arg1, uint32_t arg2,
                       uint32_t arg3, uint64_t arg4) {
	LOGF("%s failed: %s (%d), tick=%" PRIu64 " debug_op=%u debug_submit=%" PRIu64
	     " args=%u,%u,%u,%u,0x%016" PRIx64 "\n",
	     what, vk::to_string(result).c_str(), static_cast<int>(result), tick, debug_op,
	     debug_submit, arg0, arg1, arg2, arg3, arg4);
	std::printf("%s failed: %s (%d), tick=%" PRIu64 " debug_op=%u debug_submit=%" PRIu64
	            " args=%u,%u,%u,%u,0x%016" PRIx64 "\n",
	            what, vk::to_string(result).c_str(), static_cast<int>(result), tick, debug_op,
	            debug_submit, arg0, arg1, arg2, arg3, arg4);
	std::fflush(stdout);
}

} // namespace

CommandScheduler::CommandPool::CommandPool(GraphicContext& graphics, MasterSemaphore& master,
                                           vk::CommandBufferLevel level, size_t grow_step)
    : m_graphics(graphics), m_master(master), m_level(level), m_grow_step(grow_step) {
	EXIT_IF(graphics.queue_family == static_cast<uint32_t>(-1));
	vk::CommandPoolCreateInfo create {};
	create.queueFamilyIndex = graphics.queue_family;
	create.flags            = vk::CommandPoolCreateFlagBits::eTransient |
	                          vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
	const auto result       = graphics.device.createCommandPool(&create, nullptr, &m_pool);
	EXIT_NOT_IMPLEMENTED(result != vk::Result::eSuccess || m_pool == nullptr);
}

CommandScheduler::CommandPool::~CommandPool() {
	m_graphics.device.destroyCommandPool(m_pool, nullptr);
}

size_t CommandScheduler::CommandPool::Grow() {
	const auto first = m_ticks.size();
	m_ticks.resize(first + m_grow_step);
	m_buffers.resize(first + m_grow_step);

	vk::CommandBufferAllocateInfo allocate {};
	allocate.commandPool        = m_pool;
	allocate.level              = m_level;
	allocate.commandBufferCount = static_cast<uint32_t>(m_grow_step);
	EXIT_IF(m_graphics.device.allocateCommandBuffers(&allocate, m_buffers.data() + first) !=
	        vk::Result::eSuccess);
	return first;
}

vk::CommandBuffer CommandScheduler::CommandPool::Commit() {
	auto       gpu_tick = m_master.KnownGpuTick();
	const auto search   = [this, &gpu_tick](size_t begin, size_t end) -> std::optional<size_t> {
		for (size_t index = begin; index < end; ++index) {
			if (gpu_tick >= m_ticks[index]) {
				m_ticks[index] = m_master.CurrentTick();
				return index;
			}
		}
		return std::nullopt;
	};

	// The hint may wrap. Exhaust slots already proved complete before
	// querying the Vulkan timeline for more recent completions.
	const auto search_pool = [&]() {
		auto slot = search(m_hint, m_ticks.size());
		return slot ? slot : search(0, m_hint);
	};
	auto found = search_pool();
	if (!found) {
		m_master.Refresh();
		const auto refreshed = m_master.KnownGpuTick();
		if (refreshed > gpu_tick) {
			gpu_tick = refreshed;
			found = search_pool();
		}
	}
	if (!found) {
		found           = Grow();
		m_ticks[*found] = m_master.CurrentTick();
	}

	m_hint = (*found + 1) % m_ticks.size();
	return m_buffers[*found];
}

bool CommandScheduler::InDeferredOperation() noexcept {
	return g_deferred_callback_scheduler != nullptr;
}

CommandScheduler::CommandScheduler(RenderContext& context, GraphicContext& graphics,
                                   bool threaded_submit)
    : m_master(graphics), m_context(context), m_graphics(graphics), m_gpu_timer(graphics, m_master),
      m_command_pool(graphics, m_master),
      m_pass_pool(graphics, m_master, vk::CommandBufferLevel::eSecondary, 64), m_command(*this),
      m_priority_thread([this](std::stop_token stop) { PriorityOperationsThread(stop); }) {
	if (threaded_submit) {
		m_submit_thread = std::jthread([this](const std::stop_token& stop) { SubmitThread(stop); });
	}
	// DS uses an elevated idle threshold. As in the PC CP, allow four times
	// that work before an optional flush interrupts an open graphics pass.
	m_protect_render_pass = SubmitStats::IdleMinWorkDefault() >= 32u;
	const char* inline_wait = std::getenv("KYTY_DS_INLINE_WAIT_SUBMIT");
	m_inline_wait_submit = inline_wait && inline_wait[0] == '1' && inline_wait[1] == '\0';
	m_host_visible_writes = Config::TargetedReadbackEnabled();
	if (Config::TimelineTrackerEnabled()) {
		m_master.StartTracker();
	}
}

CommandScheduler::~CommandScheduler() {
	Shutdown();
}

void CommandScheduler::Shutdown() {
	{
		std::unique_lock lock(m_operation_mutex);
		if (m_operation_state == OperationState::Closed) {
			return;
		}
		if (g_deferred_callback_scheduler == this) {
			EXIT_IF(m_operation_state == OperationState::Open);
			// A priority callback cannot join its own runner, while a normal callback can be
			// executing inside the shutdown owner's final PopPendingOperations. The owning
			// thread will finish shutdown after this callback returns.
			return;
		}
		if (m_operation_state == OperationState::Draining) {
			m_operation_available.wait(
			    lock, [this] { return m_operation_state == OperationState::Closed; });
			return;
		}
		m_operation_state = OperationState::Draining;
	}
	if (!m_command.IsInvalid()) {
		Submit();
	}
	m_master.Wait(CurrentTick() - 1);
	StopSubmitThread();
	m_master.StopTracker();
	PopPendingOperations();
	DrainPriorityOperations();
	m_priority_thread.request_stop();
	m_operation_available.notify_all();
	if (m_priority_thread.joinable()) {
		m_priority_thread.join();
	}
	{
		std::lock_guard lock(m_operation_mutex);
		EXIT_IF(!m_pending_operations.empty() || !m_priority_operations.empty() ||
		        m_priority_active);
		m_operation_state = OperationState::Closed;
	}
	m_operation_available.notify_all();
}

void CommandScheduler::Begin(HW::Context& registers, HW::UserConfig& user_config,
                             HW::Shader& shaders) {
	{
		std::lock_guard lock(m_operation_mutex);
		EXIT_IF(m_operation_state != OperationState::Open);
	}
	m_command.Bind(registers, user_config, shaders);

	if (m_command.IsInvalid()) {
		BeginNext();
	}
}

void CommandScheduler::BeginRendering(const RenderState& state) {
	Current().BeginRendering(state);
}

void CommandScheduler::EndRendering(PassEnd reason) {
	if (Active() && !m_command.IsInvalid()) {
		Current().EndRendering(reason);
	}
}

bool CommandScheduler::CanHoistBarrier(uint64_t image_pass_serial) const noexcept {
	return Active() && !m_command.IsInvalid() && m_command.IsRendering() &&
	       m_command.HoistsBarriers() && m_command.PassSerial() != image_pass_serial;
}

void CommandScheduler::Flush() {
	SubmitStats::NoteCaller(__builtin_return_address(0));
	SubmitInfo submit;
	Submit(submit);
	BeginNext();
}

void CommandScheduler::Flush(SubmitInfo& submit) {
	SubmitStats::NoteCaller(__builtin_return_address(0));
	Submit(submit);
	BeginNext();
}

void CommandScheduler::FlushAndWait() {
	const UfcPerf::AttributedScoped measured(UfcPerf::Site::TimelineWait,
	    {UfcPerf::AttributeWait(Common::PerfStats::CurrentWaitSite(), UfcPerf::WaitCause::Flush)});
	SubmitStats::NoteCaller(__builtin_return_address(0));
	const Common::PerfStats::ScopedWaitSite site(Common::PerfStats::Wait::SemFlush);
	const auto tick = SubmitInternal({}, true);
	m_master.Wait(tick);
	BeginNext();
}

void CommandScheduler::Finish() {
	const UfcPerf::AttributedScoped measured(UfcPerf::Site::Finish,
	    {UfcPerf::AttributeWait(Common::PerfStats::CurrentWaitSite(), UfcPerf::WaitCause::Finish)});
	const Common::PerfStats::ScopedWaitSite site(Common::PerfStats::Wait::SemFinish);
	CheckActive();
	if (!m_command.IsInvalid()) {
		SubmitStats::NoteCaller(__builtin_return_address(0));
		SubmitInternal({}, true);
	}
	m_master.Wait(CurrentTick() - 1);
	BeginNext();
	PopPendingOperations();
}

void CommandScheduler::Wait(uint64_t tick) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Wait);
	UfcPerf::AttributedScoped measured(UfcPerf::Site::TimelineWait,
	    {UfcPerf::AttributeWait(Common::PerfStats::CurrentWaitSite())});
	EXIT_IF(tick > CurrentTick());
	if (tick == CurrentTick()) {
		CheckActive();
		measured.NoteCurrentTickSubmit();
		// A stream-buffer wrap can wait while a draw is being prepared through a reference to
		// Current(). The wrapper stays stable while its pooled Vulkan buffer is retired. Deferred
		// resources are released only at the next GPU operation boundary.
		const auto submitted_tick = SubmitInternal({}, true);
		EXIT_IF(submitted_tick != tick);
		const Common::PerfStats::ScopedWaitSite site(
		    Common::PerfStats::CurrentWaitSite() == Common::PerfStats::Wait::SemOther
		        ? Common::PerfStats::Wait::SemFlush
		        : Common::PerfStats::CurrentWaitSite());
		m_master.Wait(tick);
		BeginNext();
	} else {
		m_master.Wait(tick);
	}
}

void CommandScheduler::PopPendingOperations() {
	// Runs per draw and dispatch: query the timeline only when the oldest operation belongs to a
	// submitted command buffer not yet known to be complete. The query is a kernel call on some
	// drivers (Turnip on KGSL walks its emulated timeline).
	{
		std::lock_guard lock(m_operation_mutex);
		if (m_pending_operations.empty()) {
			return;
		}
		const auto tick = m_pending_operations.front().tick;
		if (tick >= CurrentTick()) {
			return;
		}
		if (!m_master.IsFree(tick)) {
			m_master.Refresh();
		}
	}
	for (;;) {
		PendingOperation operation;
		{
			std::lock_guard lock(m_operation_mutex);
			if (m_pending_operations.empty() ||
			    !m_master.IsFree(m_pending_operations.front().tick)) {
				return;
			}
			operation = std::move(m_pending_operations.front());
			m_pending_operations.pop();
		}
		WaitPriorityOperations(operation.tick);
		RunOperation(std::move(operation.callback));
	}
}

void CommandScheduler::PopDrawOperations() {
	// Backport of the nonblocking draw-path pop in Jetsku/KytyPS5 291b140c66.
	// With a GPU-complete operation at the head, a priority callback of that
	// tick (guest backing publication) must execute FIRST. Postpone regular
	// resource cleanup instead of blocking the entire PM4 recording thread.
	// All explicit Finish/Wait/drain paths continue through PopPendingOperations.
	static const bool enabled = [] {
		const char* value = std::getenv("KYTY_UFC6_PENDING_NOWAIT");
		return value != nullptr && value[0] == '1' && value[1] == '\0';
	}();
	if (!enabled) {
		PopPendingOperations();
		return;
	}
	{
		std::lock_guard lock(m_operation_mutex);
		if (m_pending_operations.empty()) return;
		const auto tick = m_pending_operations.front().tick;
		if (tick >= CurrentTick()) return;
		if (!m_master.IsFree(tick)) m_master.Refresh();
	}
	for (;;) {
		PendingOperation operation;
		{
			std::lock_guard lock(m_operation_mutex);
			if (m_pending_operations.empty() ||
			    !m_master.IsFree(m_pending_operations.front().tick)) {
				return;
			}
			const auto tick = m_pending_operations.front().tick;
			if ((m_priority_active && m_priority_active_tick <= tick) ||
			    (!m_priority_operations.empty() &&
			     m_priority_operations.front().tick <= tick)) {
				UfcPerf::NotePendingDeferred();
				return;
			}
			operation = std::move(m_pending_operations.front());
			m_pending_operations.pop();
		}
		RunOperation(std::move(operation.callback));
	}
}

void CommandScheduler::DeferOperation(Common::UniqueFunction<void>&& operation) {
	QueueOperation(std::move(operation));
}

void CommandScheduler::DeferPriorityOperation(Common::UniqueFunction<void>&& operation) {
	// An unclassified priority callback may publish guest memory anywhere.
	QueueOperation(std::move(operation), BackingWriteRange {0, UINT64_MAX});
}

void CommandScheduler::DeferPriorityNotification(Common::UniqueFunction<void>&& operation) {
	QueueOperation(std::move(operation), BackingWriteRange {});
}

void CommandScheduler::DeferPriorityBackingWrite(Common::UniqueFunction<void>&& operation,
                                                 uint64_t address, uint64_t size) {
	uint64_t start = 0;
	if (!Kernel::AddressFold::FoldSpan(address, size, &start) || start > UINT64_MAX - size) {
		DeferPriorityOperation(std::move(operation));
		return;
	}
	QueueOperation(std::move(operation), BackingWriteRange {start, start + size});
}

bool CommandScheduler::HasOutstandingPriorityBackingWrite(uint64_t address, uint64_t size) {
	if (!HasOutstandingPriorityOperations()) return false;
	uint64_t start = 0;
	if (!Kernel::AddressFold::FoldSpan(address, size, &start) || start > UINT64_MAX - size) return true;
	const auto end = start + size;
	const auto overlaps = [start, end](BackingWriteRange write) {
		return PriorityBackingWrite::Overlaps(start, end, write.begin, write.end);
	};
	std::lock_guard lock(m_operation_mutex);
	return (m_priority_active && overlaps(m_priority_active_backing)) ||
	    std::ranges::any_of(m_priority_operations, [&](const PriorityOperation& queued) {
		    return overlaps(queued.backing);
	    });
}

void CommandScheduler::QueueOperation(Common::UniqueFunction<void>&& operation,
                                      std::optional<BackingWriteRange> priority) {
	CheckActive();
	EXIT_IF(!operation);
	std::unique_lock lock(m_operation_mutex);
	if (m_operation_state == OperationState::Open) {
		if (priority) {
			m_priority_operations.push_back({{std::move(operation), CurrentTick()}, *priority});
			m_priority_outstanding.fetch_add(1, std::memory_order_release);
		} else {
			m_pending_operations.push({std::move(operation), CurrentTick()});
		}
		lock.unlock();
		if (priority) {
			m_operation_available.notify_one();
		}
		return;
	}
	if (g_deferred_callback_scheduler != this) {
		m_operation_available.wait(lock,
		                           [this] { return m_operation_state == OperationState::Closed; });
	}
	lock.unlock();
	operation();
}

bool CommandScheduler::HasPendingPriorityOperations() {
	std::lock_guard lock(m_operation_mutex);
	return !m_priority_operations.empty() || m_priority_active;
}

void CommandScheduler::PriorityOperationsThread(std::stop_token stop) {
	while (!stop.stop_requested()) {
		PriorityOperation operation;
		{
			std::unique_lock lock(m_operation_mutex);
			m_operation_available.wait(lock, [this, &stop] {
				return stop.stop_requested() || !m_priority_operations.empty();
			});
			if (stop.stop_requested()) {
				return;
			}
			operation = std::move(m_priority_operations.front());
			m_priority_operations.pop_front();
			m_priority_active      = true;
			m_priority_active_tick = operation.tick;
			m_priority_active_backing = operation.backing;
		}
		{
			const Common::PerfStats::ScopedWaitSite site(Common::PerfStats::Wait::SemPriority);
			m_master.Wait(operation.tick);
		}
		if (!stop.stop_requested()) {
			RunOperation(std::move(operation.callback));
		}
		{
			std::lock_guard lock(m_operation_mutex);
			m_priority_active      = false;
			m_priority_active_tick = 0;
			m_priority_outstanding.fetch_sub(1, std::memory_order_release);
		}
		m_operation_available.notify_all();
	}
}

void CommandScheduler::DrainPriorityOperations() {
	EXIT_IF(g_deferred_callback_scheduler == this);
	std::unique_lock lock(m_operation_mutex);
	m_operation_available.wait(
	    lock, [this] { return m_priority_operations.empty() && !m_priority_active; });
}

void CommandScheduler::WaitPriorityOperations(uint64_t tick) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Wait);
	EXIT_IF(g_deferred_callback_scheduler == this);
	if (m_priority_outstanding.load(std::memory_order_acquire) == 0) return;
	const UfcPerf::AttributedScoped measured(UfcPerf::Site::PriorityWait,
	    {UfcPerf::AttributeWait(Common::PerfStats::CurrentWaitSite())});
	const Common::PerfStats::ScopedWait timing(Common::PerfStats::Wait::GpuPriority);
	std::unique_lock lock(m_operation_mutex);
	m_operation_available.wait(lock, [this, tick] {
		const bool active_before_or_at = m_priority_active && m_priority_active_tick <= tick;
		const bool queued_before_or_at =
		    !m_priority_operations.empty() && m_priority_operations.front().tick <= tick;
		return !active_before_or_at && !queued_before_or_at;
	});
}

void CommandScheduler::RunOperation(Common::UniqueFunction<void>&& operation) {
	auto* previous                = g_deferred_callback_scheduler;
	g_deferred_callback_scheduler = this;
	operation();
	g_deferred_callback_scheduler = previous;
}

bool CommandScheduler::IsFree(uint64_t tick) {
	if (m_master.IsFree(tick)) {
		return true;
	}
	// Submit allocates a tick before handing its signal to the driver. The
	// current (or a future) tick cannot have completed, so querying the timeline
	// cannot make this readiness test succeed. Explicit Wait still submits it.
	if (tick >= m_master.CurrentTick()) {
		return false;
	}
	m_master.Refresh();
	return m_master.IsFree(tick);
}

void CommandScheduler::CheckActive() const {
	EXIT_IF(!Active());
}

CommandBuffer& CommandScheduler::Current() {
	// Active (registers bound) as before, or a begun command buffer without registers: the
	// BufferCache constructor zero-fills the BDA and fault tables before any register state exists
	// (upstream 4644c529). The record pipeline reaches Current() while active between submits.
	EXIT_IF(!Active() && m_command.IsInvalid());
	return m_command;
}

CommandBuffer& CommandScheduler::BeginCommand() {
	EXIT_IF(!m_command.IsInvalid());
	m_command.m_buffer = m_command_pool.Commit();
	m_command.Begin();
	m_gpu_timer.Begin(m_command.m_buffer);
	m_dynamic_state.Invalidate();
	return m_command;
}

uint64_t CommandScheduler::Submit(SubmitInfo submit) {
	return SubmitInternal(submit, false);
}

uint64_t CommandScheduler::SubmitInternal(SubmitInfo submit, bool wait_immediately) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Flush);
	EXIT_IF(m_command.IsInvalid());
	EXIT_IF(submit.num_wait_semaphores > SubmitInfo::MaxSemaphores ||
	        submit.num_signal_semaphores >= SubmitInfo::MaxSemaphores);

	m_command.EndRendering(PassEnd::Submit);
	if (m_host_visible_writes) {
		// --targeted-readback reads GPU results straight from host-visible buffer memory once
		// the writer's tick completes: make this command buffer's writes available to the host.
		vk::MemoryBarrier2 barrier {};
		barrier.srcStageMask  = vk::PipelineStageFlagBits2::eAllCommands;
		barrier.srcAccessMask = vk::AccessFlagBits2::eMemoryWrite;
		barrier.dstStageMask  = vk::PipelineStageFlagBits2::eHost;
		barrier.dstAccessMask = vk::AccessFlagBits2::eHostRead;
		vk::DependencyInfo dependency {};
		dependency.memoryBarrierCount = 1;
		dependency.pMemoryBarriers    = &barrier;
		m_command.m_buffer.pipelineBarrier2(dependency);
	}
	m_gpu_timer.End(m_command.m_buffer);
	m_command.End();
	EXIT_IF(m_graphics.queue == nullptr);

	// Ticks are allocated here, in recording order; the submit thread hands them to the driver
	// in the same order.
	const bool    external_semaphores = submit.num_wait_semaphores != 0 || submit.num_signal_semaphores != 0;
	PendingSubmit pending;
	pending.tick = m_master.NextTick();
	submit.AddSignal(m_master.Handle(), pending.tick);
	pending.info            = submit;
	pending.buffer          = m_command.m_buffer;
	pending.debug_op        = m_command.m_debug_op;
	pending.debug_submit_id = m_command.m_debug_submit_id;
	pending.debug_arg0      = m_command.m_debug_arg0;
	pending.debug_arg1      = m_command.m_debug_arg1;
	pending.debug_arg2      = m_command.m_debug_arg2;
	pending.debug_arg3      = m_command.m_debug_arg3;
	pending.debug_arg4      = m_command.m_debug_arg4;
	pending.work            = m_work_since_submit;
	if (m_command.CrashCaptureEnabled())
		pending.crash_ops = std::make_shared<AstroCrashEvidence::Ops>(m_command.m_crash_ops);

	SubmitPending(pending, external_semaphores, wait_immediately);
	m_gpu_timer.Submitted(pending.tick);

	m_command.m_buffer  = nullptr;
	m_work_since_submit = 0;
	return pending.tick;
}

void CommandScheduler::SubmitPending(const PendingSubmit& pending, bool external_semaphores,
                                     bool wait_immediately) {
	if (m_submit_thread.joinable() && !external_semaphores) {
		const bool can_inline = wait_immediately && m_inline_wait_submit;
		bool direct = false;
		{
			const std::lock_guard lock(m_submit_mutex);
			direct = can_inline && m_submit_queue.empty() && !m_submit_active;
			if (!direct) m_submit_queue.push(pending);
		}
		if (can_inline) UfcPerf::NoteWaitSubmit(direct);
		if (!direct) {
			m_submit_available.notify_one();
			return;
		}
		// The queue and worker were idle. Only the recorder can enqueue
		// more work, and it submits this tick before doing so.
	} else {
		// Binary semaphores must be signalled in submission order with their waits (present).
		DrainSubmitThread();
	}
	QueueSubmit(pending);
}

void CommandScheduler::QueueSubmit(const PendingSubmit& pending) {
	QueueSubmitBatch(std::span {&pending, size_t {1}});
}

void CommandScheduler::QueueSubmitBatch(std::span<const PendingSubmit> batch) {
	// A single Vulkan queue.submit(count, infos) retains the ordering of every
	// independent VkSubmitInfo, command buffer and timeline signal. This reduces
	// host driver entry overhead ONLY when the submit thread has a backlog.
	// Never merge different ticks into one VkSubmitInfo or move external
	// presentation semaphores into this path: that would break guest completion.
	constexpr size_t MaxBatch = 8;
	EXIT_IF(batch.empty() || batch.size() > MaxBatch);
	std::array<vk::TimelineSemaphoreSubmitInfo, MaxBatch> timeline {};
	std::array<vk::SubmitInfo, MaxBatch> infos {};
	for (size_t i = 0; i < batch.size(); ++i) {
		const auto& pending = batch[i];
		const auto& submit = pending.info;
		UfcPerf::NoteSubmit(pending.work);
		timeline[i].waitSemaphoreValueCount   = submit.num_wait_semaphores;
		timeline[i].pWaitSemaphoreValues      = submit.wait_ticks.data();
		timeline[i].signalSemaphoreValueCount = submit.num_signal_semaphores;
		timeline[i].pSignalSemaphoreValues    = submit.signal_ticks.data();
		auto& info                  = infos[i];
		info.pNext                 = &timeline[i];
		info.waitSemaphoreCount    = submit.num_wait_semaphores;
		info.pWaitSemaphores       = submit.wait_semaphores.data();
		info.pWaitDstStageMask     = submit.wait_stages.data();
		info.commandBufferCount    = 1;
		info.pCommandBuffers       = &pending.buffer;
		info.signalSemaphoreCount  = submit.num_signal_semaphores;
		info.pSignalSemaphores     = submit.signal_semaphores.data();
	}
	UfcPerf::NoteBatch(static_cast<uint32_t>(batch.size()));

	vk::Result result;
	{
		Common::LockGuard                   lock(m_graphics.queue_mutex);
		const Common::PerfStats::ScopedWait timing(Common::PerfStats::Wait::QueueSubmit);
		const auto submit_start = std::chrono::steady_clock::now();
		{
			const UfcPerf::Scoped measured(UfcPerf::Site::VkQueueSubmit);
			result = m_graphics.queue.submit(static_cast<uint32_t>(batch.size()), infos.data(), nullptr);
		}
		const auto elapsed = static_cast<uint64_t>(
		    std::chrono::duration_cast<std::chrono::nanoseconds>(
		        std::chrono::steady_clock::now() - submit_start).count());
		// Existing work-bucket accounting is per recorded command buffer;
		// divide the one driver call's total rather than counting it N times.
		for (const auto& pending: batch) {
			SubmitStats::NoteSubmit(pending.work, elapsed / batch.size());
			Common::PerfStats::Count(Common::PerfStats::Counter::Submits);
			if (pending.crash_ops) {
				if (!m_crash_history)
					m_crash_history = std::make_unique<AstroCrashEvidence::History>();
				m_crash_history->Push({pending.tick, pending.debug_submit_id, pending.debug_arg4,
				    pending.debug_op, pending.debug_arg0, pending.debug_arg1, pending.debug_arg2,
				    pending.debug_arg3, pending.work, static_cast<int32_t>(result), *pending.crash_ops});
			}
		}
		if (m_crash_history && result != vk::Result::eSuccess) {
			const auto completed = m_master.KnownGpuTick();
			const auto& history = *m_crash_history;
			std::fprintf(stderr, "[ASTRO_GPU_FAULT_WINDOW] scheduler=%p known_completed=%llu accepted_before=%llu batch=%zu retained=%zu missing_after_completed=%d scope=recorded_draw_dispatch_not_all_gpu_ops\n",
			    static_cast<void*>(this), static_cast<unsigned long long>(completed),
			    static_cast<unsigned long long>(m_master.SubmittedTick()), batch.size(),
			    history.Size(), int(AstroCrashEvidence::MissingAfter(history, completed)));
			for (size_t i = 0; i < history.Size(); ++i) {
				const auto& s = history.At(i);
				// Retain a short completed control and the entire retained unresolved window.
				if (s.tick < completed && completed - s.tick > 2) continue;
				std::fprintf(stderr, "[ASTRO_GPU_FAULT_SUBMIT] tick=%llu known_complete=%d result=%d work=%u last_tag=%u submit=%llu args=%u,%u,%u,%u,%016llx operations=%llu retained=%zu truncated=%d\n",
				    static_cast<unsigned long long>(s.tick), int(s.tick <= completed), s.result, s.work, s.op,
				    static_cast<unsigned long long>(s.submit), s.arg0, s.arg1, s.arg2, s.arg3,
				    static_cast<unsigned long long>(s.arg4),
				    static_cast<unsigned long long>(s.ops.Total()), s.ops.Size(), int(s.ops.Truncated()));
				for (size_t j = 0; j < s.ops.Size(); ++j) {
					const auto& op = s.ops.At(j);
					std::fprintf(stderr, "[ASTRO_GPU_FAULT_OP] tick=%llu ordinal=%llu submit=%llu kind=%u shader=%016llx ps=%016llx guest_args=%016llx xyz=%u,%u,%u path=%u\n",
					    static_cast<unsigned long long>(s.tick),
					    static_cast<unsigned long long>(s.ops.Total() - s.ops.Size() + j),
					    static_cast<unsigned long long>(op.submit), static_cast<unsigned>(op.kind),
					    static_cast<unsigned long long>(op.shader), static_cast<unsigned long long>(op.pixel),
					    static_cast<unsigned long long>(op.args_address), op.x, op.y, op.z, op.path);
				}
			}
			std::fflush(stderr);
		}
	}

	if (result != vk::Result::eSuccess) {
		const auto& first = batch.front();
		ReportVulkanFatal("vkQueueSubmit", result, first.tick, first.debug_op,
		                  first.debug_submit_id, first.debug_arg0, first.debug_arg1,
		                  first.debug_arg2, first.debug_arg3, first.debug_arg4);
	}
	if (GpuFatalTestDue()) result = vk::Result::eErrorDeviceLost;
	CheckGpuResult("vkQueueSubmit", result);
	// One successful Vulkan submit call accepted every ordered timeline
	// signal in the batch. The submitted watermark is monotonic, so the
	// last tick proves all earlier ticks were handed to vkQueueSubmit.
	// This avoids N mutex acquisitions and condition-variable broadcasts.
	m_master.MarkSubmitted(batch.back().tick);
}

void CommandScheduler::SubmitThread(const std::stop_token& stop) {
	KYTY_PROFILER_THREAD("Thread_Submit");
	// Both opted-in titles can batch ALREADY-QUEUED submissions without
	// waiting for more. Preserve individual timeline signals and external waits.
	static const bool ufc6_batch = [] {
		const char* v = std::getenv("KYTY_UFC6_SUBMIT_BATCH");
		const char* ds = std::getenv("KYTY_DS_SUBMIT_BATCH");
		return (v && v[0] == '1' && v[1] == '\0') ||
		       (ds && ds[0] == '1' && ds[1] == '\0');
	}();
	for (;;) {
		std::array<PendingSubmit, 8> ready {};
		size_t count = 0;
		{
			std::unique_lock lock(m_submit_mutex);
			m_submit_available.wait(lock, [this, &stop] {
				return stop.stop_requested() || !m_submit_queue.empty();
			});
			if (m_submit_queue.empty()) {
				// Stop only once everything queued has been submitted.
				return;
			}
			const auto limit = ufc6_batch ? ready.size() : size_t {1};
			while (!m_submit_queue.empty() && count < limit) {
				ready[count++] = m_submit_queue.front();
				m_submit_queue.pop();
			}
			m_submit_active = true;
		}
		QueueSubmitBatch(std::span {ready}.first(count));
		{
			const std::lock_guard lock(m_submit_mutex);
			m_submit_active = false;
		}
		m_submit_drained.notify_all();
	}
}

void CommandScheduler::DrainSubmitThread() {
	const UfcPerf::Scoped measured(UfcPerf::Site::SubmitDrain);
	if (!m_submit_thread.joinable()) {
		return;
	}
	std::unique_lock lock(m_submit_mutex);
	m_submit_drained.wait(lock, [this] { return m_submit_queue.empty() && !m_submit_active; });
}

void CommandScheduler::StopSubmitThread() {
	if (!m_submit_thread.joinable()) {
		return;
	}
	DrainSubmitThread();
	m_submit_thread.request_stop();
	m_submit_available.notify_all();
	m_submit_thread.join();
}

void CommandScheduler::BeginNext() {
	CheckActive();
	BeginCommand();
}

} // namespace Libs::Graphics
