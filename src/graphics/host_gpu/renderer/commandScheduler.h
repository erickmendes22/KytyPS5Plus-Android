#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COMMANDSCHEDULER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COMMANDSCHEDULER_H_

#include "common/common.h"
#include "common/uniqueFunction.h"
#include "graphics/host_gpu/renderer/dynamicState.h"
#include "graphics/host_gpu/renderer/gpuTimer.h"
#include "graphics/host_gpu/renderer/masterSemaphore.h"
#include "graphics/host_gpu/renderer/render.h"

#include <array>
#include <memory>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <queue>
#include <span>
#include <thread>
#include <vector>

namespace Libs::Graphics {

class CommandScheduler {
public:
	// threaded_submit (--submit-thread): vkQueueSubmit runs on a submit thread so the recording
	// thread keeps translating while the driver queues the previous command buffer. Submissions
	// that wait on or signal other semaphores (presentation) stay synchronous and ordered.
	CommandScheduler(RenderContext& context, GraphicContext& graphics,
	                 bool threaded_submit = false);
	~CommandScheduler();
	KYTY_CLASS_NO_COPY(CommandScheduler);

	void           Begin(HW::Context& registers, HW::UserConfig& user_config, HW::Shader& shaders);
	void           BeginRendering(const RenderState& state);
	void           EndRendering(PassEnd reason = PassEnd::Other);
	// Whether an image barrier may be recorded ahead of the open render pass instead of ending
	// it: the pass is deferred and the image (last used in pass `image_pass_serial`) is not used
	// by the open pass.
	[[nodiscard]] bool CanHoistBarrier(uint64_t image_pass_serial) const noexcept;
	void           Flush();
	void           Flush(SubmitInfo& submit);
	void           FlushAndWait();
	void           Finish();
	CommandBuffer& BeginCommand();
	uint64_t       Submit(SubmitInfo submit = {});
	// Deferred callbacks can observe an externally owned drain, but cannot initiate shutdown:
	// the priority runner cannot join itself.
	void                      Shutdown();
	void                      Wait(uint64_t tick);
	void                      PopPendingOperations();
	// During draw/dispatch preparation, opportunistic completion callbacks must
	// never wait for the priority runner. Explicit waits and final drains still do.
	void                      PopDrawOperations();
	void                      DrainPriorityOperations();
	void                      WaitPriorityOperations(uint64_t tick);
	// Guest-memory completions use the priority queue; normal callbacks maintain GPU resources.
	void                      DeferOperation(Common::UniqueFunction<void>&& operation);
	void                      DeferPriorityOperation(Common::UniqueFunction<void>&& operation);
	// Signals completion without writing guest backing memory.
	void                      DeferPriorityNotification(Common::UniqueFunction<void>&& operation);
	void                      DeferPriorityBackingWrite(Common::UniqueFunction<void>&& operation,
	                                                     uint64_t address, uint64_t size);
	// Query from the sole command recorder. Both queued and in-flight backing writes count.
	[[nodiscard]] bool        HasOutstandingPriorityBackingWrite(uint64_t address, uint64_t size);
	[[nodiscard]] bool        HasPendingPriorityOperations();
	// GPU-thread-only empty-queue proof: new callbacks are queued by this thread,
	// and the priority runner decrements only after its backing writes complete.
	[[nodiscard]] bool HasOutstandingPriorityOperations() const noexcept {
		return m_priority_outstanding.load(std::memory_order_acquire) != 0;
	}
	// --idle-submit: draws and dispatches recorded into the open command buffer.
	void NoteWork() noexcept { m_work_since_submit++; }
	// The GPU has completed every command buffer handed to it, so it idles until the open one is
	// submitted, and the open one already holds at least `min_work` draws/dispatches.
	[[nodiscard]] bool GpuStarved(uint32_t min_work) const noexcept {
		return m_work_since_submit >= min_work && !m_command.IsInvalid() &&
		       (!m_protect_render_pass || !m_command.IsRendering() || m_work_since_submit / 4u >= min_work) &&
		       m_master.KnownGpuTick() + 1 >= m_master.CurrentTick();
	}
	[[nodiscard]] static bool InDeferredOperation() noexcept;

	[[nodiscard]] bool Active() const noexcept { return m_command.m_registers != nullptr; }
	void                           CheckActive() const;
	CommandBuffer&                 Current();
	[[nodiscard]] uint64_t         CurrentTick() const noexcept { return m_master.CurrentTick(); }
	[[nodiscard]] bool             IsFree(uint64_t tick);
	[[nodiscard]] MasterSemaphore& GetMasterSemaphore() noexcept { return m_master; }
	[[nodiscard]] DynamicState&    GetDynamicState() noexcept { return m_dynamic_state; }
	// A free secondary command buffer for one deferred render pass (CommandBuffer owns it).
	[[nodiscard]] vk::CommandBuffer CommitPassBuffer() { return m_pass_pool.Commit(); }
	[[nodiscard]] GpuTimer&        Timer() noexcept { return m_gpu_timer; }
	[[nodiscard]] RenderContext&   Context() const noexcept { return m_context; }
	[[nodiscard]] GraphicContext&  Graphics() const noexcept { return m_graphics; }

private:
	class CommandPool {
	public:
		CommandPool(GraphicContext& graphics, MasterSemaphore& master,
		            vk::CommandBufferLevel level = vk::CommandBufferLevel::ePrimary,
		            size_t grow_step = 4);
		~CommandPool();
		KYTY_CLASS_NO_COPY(CommandPool);

		vk::CommandBuffer Commit();

	private:
		size_t Grow();

		GraphicContext&                m_graphics;
		MasterSemaphore&               m_master;
		vk::CommandBufferLevel         m_level;
		size_t                         m_grow_step;
		vk::CommandPool                m_pool = nullptr;
		std::vector<vk::CommandBuffer> m_buffers;
		std::vector<uint64_t>          m_ticks;
		size_t                         m_hint = 0;
	};

	enum class OperationState { Open, Draining, Closed };

	struct PendingOperation {
		Common::UniqueFunction<void> callback;
		uint64_t                     tick = 0;
	};
	struct BackingWriteRange {
		uint64_t begin = 0, end = 0;
	};
	struct PriorityOperation : PendingOperation {
		BackingWriteRange backing;
	};

	// One ended command buffer waiting for vkQueueSubmit (debug fields for a failure report).
	struct PendingSubmit {
		SubmitInfo        info;
		vk::CommandBuffer buffer = nullptr;
		uint64_t          tick   = 0;
		uint32_t          debug_op {0};
		uint64_t          debug_submit_id {0};
		uint32_t          debug_arg0 {0}, debug_arg1 {0}, debug_arg2 {0}, debug_arg3 {0};
		uint64_t          debug_arg4 {0};
		uint32_t          work {0}; // draws + dispatches (KYTY_SUBMIT_STATS)
		std::shared_ptr<const AstroCrashEvidence::Ops> crash_ops;
	};

	void BeginNext();
	uint64_t SubmitInternal(SubmitInfo submit, bool wait_immediately);
	// Called by the single command recorder, after allocating the next tick.
	void SubmitPending(const PendingSubmit& pending, bool external_semaphores, bool wait_immediately);
	void QueueSubmit(const PendingSubmit& pending);
	// Vulkan submitCount batches queue-ordered, timeline-signalling submits in one
	// driver call; still retains a separate VkSubmitInfo per command buffer/tick.
	void QueueSubmitBatch(std::span<const PendingSubmit> pending);
	void SubmitThread(const std::stop_token& stop);
	void DrainSubmitThread();
	void StopSubmitThread();
	void PriorityOperationsThread(std::stop_token stop);
	void QueueOperation(Common::UniqueFunction<void>&& operation,
	                    std::optional<BackingWriteRange> priority = std::nullopt);
	void RunOperation(Common::UniqueFunction<void>&& operation);

	MasterSemaphore              m_master;
	RenderContext&               m_context;
	GraphicContext&              m_graphics;
	GpuTimer                     m_gpu_timer;
	CommandPool                  m_command_pool;
	CommandPool                  m_pass_pool;
	CommandBuffer                m_command;
	DynamicState                 m_dynamic_state;
	std::queue<PendingOperation> m_pending_operations;
	std::deque<PriorityOperation> m_priority_operations;
	std::mutex                   m_operation_mutex;
	std::condition_variable      m_operation_available;
	// Counts queued and active priority callbacks until their publication completes.
	std::atomic<uint64_t>        m_priority_outstanding {0};
	std::jthread                 m_priority_thread;
	// Accessed under the existing graphics queue mutex; only allocated on affected drivers.
	std::unique_ptr<AstroCrashEvidence::History> m_crash_history;
	std::queue<PendingSubmit>    m_submit_queue;
	std::mutex                   m_submit_mutex;
	std::condition_variable      m_submit_available;
	std::condition_variable      m_submit_drained;
	bool                         m_submit_active        = false;
	std::jthread                 m_submit_thread;
	bool                         m_priority_active      = false;
	uint64_t                     m_priority_active_tick = 0;
	BackingWriteRange            m_priority_active_backing;
	OperationState               m_operation_state      = OperationState::Open;
	bool                         m_host_visible_writes  = false;
	bool                         m_protect_render_pass = false;
	bool                         m_inline_wait_submit  = false;
	uint32_t                     m_work_since_submit    = 0;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COMMANDSCHEDULER_H_
