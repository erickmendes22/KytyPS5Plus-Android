#include "common/PerformanceAdmission.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/guest_gpu/processWatchdog.h"
#include "graphics/host_gpu/renderer/gpuPipeline.h"
#include "graphics/host_gpu/renderer/gpuPipelineItems.h"
#include "graphics/host_gpu/renderer/pipeline/walkFan.h"
#include "graphics/host_gpu/renderer/pipeline/walkReader.h"
#include "graphics/host_gpu/renderer/pipelineProbe.h"
#include "graphics/host_gpu/renderer/cache/streamDefaults.h"
#include "graphics/host_gpu/renderer/ufcPerf.h"
#include "graphics/host_gpu/renderer/demonsIndirectWitness.h"
#include "graphics/host_gpu/renderer/demonsP8Capture.h"
#include "graphics/host_gpu/renderer/demonsDominantGeometry.h"
#include "graphics/host_gpu/renderer/demonsQueueProbe.h"

#include "common/assert.h"
#include "common/guestTrace.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/perfWaits.h"
#include "common/profiler.h"
#include "common/stringUtils.h"
#include "common/threads.h"
#include "graphics/guest_gpu/command_processor/commandProcessor.h"
#include "graphics/guest_gpu/command_processor/frontOnlyPackets.h"
#include "graphics/guest_gpu/command_processor/pm4Dispatch.h"
#include "graphics/guest_gpu/hardwareContext.h"
#include "graphics/guest_gpu/pm4.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/renderer/sync.h"
#include "graphics/presentation/videoOut.h"
#include "graphics/presentation/window.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMemo.h"
#include "graphics/shader/shader.h"
#include "kernel/memory.h"
#include "graphics/guest_gpu/command_processor/demonsMatrixCpRead.h"
#include "graphics/guest_gpu/command_processor/demons038Policy.h"
#include "kernel/threadPlacement.h"
#include "graphics/host_gpu/renderer/liveKnobs.h"
#include "graphics/host_gpu/renderer/submitStats.h"
#include "libs/agc.h"
#include "libs/errno.h"
#include "loader/systemContent.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <semaphore>
#include <string>
#include <thread>
#include <vector>
#include <fmt/format.h>

namespace Libs::Graphics {

static thread_local CommandProcessor* g_current_processor = nullptr;
static thread_local Pm4Execution*     g_current_execution = nullptr;
static thread_local bool              g_gpu_thread        = false;
static thread_local GuestGpu*         g_gpu_state         = nullptr;

struct DrawIndirectArgs {
	uint32_t vertex_count_per_instance;
	uint32_t instance_count;
	uint32_t start_vertex_location;
	uint32_t start_instance_location;
};

struct DrawIndexedIndirectArgs {
	uint32_t index_count_per_instance;
	uint32_t instance_count;
	uint32_t start_index_location;
	uint32_t base_vertex_location;
	uint32_t start_instance_location;
};

static bool GraphicsRunDebugDumpEnabled() {
	return Config::GraphicsDebugDumpEnabled() &&
	       Config::GetPrintfDirection() != Config::LogDirection::Silent;
}

GuestGpu::GuestGpu(RenderContext& renderer): m_renderer(renderer) {
    EXIT_NOT_IMPLEMENTED(!Common::Thread::IsMainThread());
    const char* strict_frame = std::getenv("KYTY_DS_STRICT_FRAME");
    m_strict_frame_order = strict_frame != nullptr && std::strcmp(strict_frame, "1") == 0;
    m_ds_frame_trace = m_strict_frame_order || Common::GuestTrace::Enabled();
    if (m_ds_frame_trace) {
        ::printf("[DS_SYNC] strict_cross_queue_frame=%d frames_in_flight=%u max_boundary_wait_ms=400\n",
             m_strict_frame_order ? 1 : 0, Config::GetGpuFramesInFlight());
    }
	if (const auto frames = Config::GetGpuFramesInFlight(); frames != 0) {
		m_suspend_point_ready = std::make_shared<SuspendSemaphore>(frames);
	}
	GraphicsInitJmpTables();
	m_gfx_cp = std::make_unique<CommandProcessor>(renderer, 0);
	m_gfx_cp->Reset();
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, kThreadStackBytes);
	EXIT_IF(pthread_create(&m_thread, &attr,
	                       [](void* self) -> void* {
		                       ThreadRun(self);
		                       return nullptr;
	                       },
	                       this) != 0);
	pthread_attr_destroy(&attr);
	m_thread_started = true;
}

GuestGpu::~GuestGpu() {
	Shutdown();
}

void GuestGpu::Shutdown() {
	std::lock_guard shutdown_lock(m_shutdown_mutex);
	if (m_shutdown_complete) {
		return;
	}
	{
		Common::LockGuard lock(m_queue_mutex);
		m_accepting = false;
		m_stopping  = true;
		m_work_available.SignalAll();
        m_done_progress.SignalAll();
	}
	if (m_thread_started) {
		m_thread_started = false;
		pthread_join(m_thread, nullptr);
	}
	m_shutdown_complete = true;
}

bool GuestGpu::IsStopping() {
	Common::LockGuard lock(m_queue_mutex);
	return m_stopping;
}

void GuestGpu::SendCommand(Common::UniqueFunction<void>&& command) {
	EXIT_IF(!command);
	if (IsGpuThread()) {
		command();
		return;
	}
	Common::LockGuard lock(m_queue_mutex);
	EXIT_IF(!m_accepting);
	m_commands.push_back(std::move(command));
	m_pending_commands.fetch_add(1, std::memory_order_release);
	m_work_available.Signal();
}

void GuestGpu::ProcessCommands() {
	EXIT_IF(!IsGpuThread());
	if (m_pending_commands.load(std::memory_order_acquire) != 0) {
		GpuPipeline::DrainForFront(GpuPipeline::DrainCause::SyncCommand); // sync commands read back what queued jobs record
	}
	while (m_pending_commands.load(std::memory_order_acquire) != 0) {
		Common::UniqueFunction<void> command;
		{
			Common::LockGuard lock(m_queue_mutex);
			EXIT_IF(m_commands.empty());
			command = std::move(m_commands.front());
			m_commands.pop_front();
			EXIT_IF(m_pending_commands.fetch_sub(1, std::memory_order_acq_rel) == 0);
		}
		const Common::PerfStats::ScopedWait wait_timing(Common::PerfStats::Wait::GpuSyncCommand);
		PipelineProbe::OnDrain(PipelineProbe::Drain::SyncCommand);
		command();
	}
}

void GuestGpu::SendCommandSync(Common::UniqueFunction<void>&& command) {
	EXIT_IF(!command);
	if (IsGpuThread()) {
		command();
		return;
	}
	std::binary_semaphore done {0};
	SendCommand([operation = std::move(command), &done]() mutable {
		operation();
		done.release();
	});
	const Common::PerfStats::ScopedWait wait_timing(Common::PerfStats::Wait::GuestSyncCommand);
	done.acquire();
}

void GuestGpu::Submit(std::span<const uint32_t> draw_commands,
                      std::span<const uint32_t> constant_commands) {
    if (draw_commands.empty()) {
        return;
    }
    std::unique_lock<std::mutex> frame_lock(m_frame_order_mutex, std::defer_lock);
    if (m_strict_frame_order && !IsGpuThread()) frame_lock.lock();
    const bool pc_parity = m_ds_prefix_mode.load(std::memory_order_acquire);
    std::unique_lock<std::mutex> producer_lock(m_submission_mutex, std::defer_lock);
    if (pc_parity) producer_lock.lock();
	Submission submission;
    submission.reset_processor = pc_parity && m_ds_frame_policy.ConsumeGraphicsReset();
	submission.type              = SubmissionType::Graphics;
	submission.queue_id          = 0;
	submission.commands          = draw_commands;
	submission.constant_commands = constant_commands;
	Enqueue(std::move(submission));
}

void GuestGpu::SubmitCompute(uint32_t queue, std::span<const uint32_t> commands) {
    EXIT_IF(commands.empty());
    std::unique_lock<std::mutex> frame_lock(m_frame_order_mutex, std::defer_lock);
    if (m_strict_frame_order && !IsGpuThread()) frame_lock.lock();
    std::unique_lock<std::mutex> producer_lock(m_submission_mutex, std::defer_lock);
    if (m_ds_prefix_mode.load(std::memory_order_acquire)) producer_lock.lock();

	EXIT_NOT_IMPLEMENTED(queue < ComputeQueueBase || queue >= ComputeQueueBase + ComputeQueueCount);

	const auto compute_queue = queue - ComputeQueueBase;
	Submission submission;
	submission.type     = SubmissionType::Compute;
	submission.queue_id = 1 + compute_queue;
	submission.commands = commands;
	Enqueue(std::move(submission));
}

void GuestGpu::SubmitFlipPreparation(uint64_t request_id) {
    std::unique_lock<std::mutex> frame_lock(m_frame_order_mutex, std::defer_lock);
    if (m_strict_frame_order && !IsGpuThread()) frame_lock.lock();
    const bool pc_parity = m_ds_prefix_mode.load(std::memory_order_acquire);
    std::unique_lock<std::mutex> producer_lock(m_submission_mutex, std::defer_lock);
    if (pc_parity) producer_lock.lock();
    Submission submission;
    submission.reset_processor = pc_parity && m_ds_frame_policy.ConsumeGraphicsReset();
	submission.type            = SubmissionType::FlipPreparation;
	submission.queue_id        = 0;
	submission.flip_request_id = request_id;
	Enqueue(std::move(submission));
}

// Restores the PC fork's guest-frame boundary on PPSA01341. Never holds the
// producer-order mutex while waiting for a native GPU semaphore: that GPU work
// may itself need other guest threads to publish submissions.
bool GuestGpu::DrainFrameQueuesForGuestBoundary() {
    using Clock = std::chrono::steady_clock;
    const auto begin = Clock::now();
    const auto deadline = begin + std::chrono::milliseconds(400);
    bool complete = false;
    uint32_t remaining = 0, blocked = 0, depth0 = 0, commands = 0;
    bool processing = false;
    {
        Common::LockGuard lock(m_queue_mutex);
        while (m_processing || !m_commands.empty() || m_submission_count != 0) {
            if (Clock::now() >= deadline) break;
            m_idle.WaitFor(&m_queue_mutex, 10000);
        }
        complete = !m_processing && m_commands.empty() && m_submission_count == 0;
        if (!complete) {
            remaining = m_submission_count;
            depth0 = static_cast<uint32_t>(m_queues[0].size());
            commands = static_cast<uint32_t>(m_commands.size());
            processing = m_processing;
            for (const auto& queue: m_queues) {
                if (!queue.empty() && queue.front().blocked) blocked++;
            }
        }
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - begin).count();
    if (!complete) {
        static std::atomic<uint32_t> stalls {0};
        const auto sample = stalls.fetch_add(1, std::memory_order_relaxed);
        if (sample < 32 || sample % 64 == 0) {
            ::printf("[DS_SYNC] frame_drain_timeout_ms=%lld pending=%u gfx_queue=%u blocked_queues=%u commands=%u processing=%d\n",
                 static_cast<long long>(elapsed), remaining, depth0, blocked, commands, processing ? 1 : 0);
        }
    } else if (elapsed > 75 && m_ds_frame_trace) {
        ::printf("[DS_SYNC] frame_drain_slow_ms=%lld completed_frames=%d\n",
             static_cast<long long>(elapsed), m_done_num.load());
    }
    return complete;
}

void GuestGpu::SuspendPoint() {
    EXIT_IF(IsGpuThread() || CommandScheduler::InDeferredOperation());
    // The title SFO is not available in the GuestGpu constructor. Detect at
    // the first actual guest frame boundary; this is a one-way mode switch.
    // Limit the PC parity fix to Demon's Souls rather than changing other titles.
    if (!m_ds_title_checked.load(std::memory_order_acquire)) {
        std::string title;
        // SFO may not be populated on the first frame; only latch a
        // successful lookup. Failure leaves subsequent frames free to retry.
        if (Loader::SystemContentParamSfoGetString("TITLE_ID", &title)) {
            // On the 09:12:20 device test, PC prefix ordering moved the last
            // suspend point 78 -> 80 but did not restore any flips after the
            // cutscene. Do not combine this ineffective experimental policy
            // with the new Bluepoint idle worker path by default.
            const char* pc_boundary = std::getenv("KYTY_DS_PC_BOUNDARY");
            if (title == "PPSA01341" && pc_boundary != nullptr &&
                pc_boundary[0] == '1' && pc_boundary[1] == '\0') {
                m_ds_prefix_mode.store(true, std::memory_order_release);
                ::printf("[DS_BOUNDARY] PPSA01341: PC bounded submission-prefix ordering active; "
                         "reset graphics at next submission, not inside suspend point\\n");
            }
            const char* fence_env = std::getenv("KYTY_DS_QUEUE_FRAME_FENCE");
            if (title == "PPSA01341" && fence_env != nullptr && fence_env[0] == '1' &&
                fence_env[1] == '\0') {
                m_ds_frame_fence.store(true, std::memory_order_release);
                ::printf("[DS_QUEUE_FRAME_FENCE] enabled=1; later-frame submissions wait on prior queues\n");
            }
            m_ds_title_checked.store(true, std::memory_order_release);
        }
    }
    if (m_ds_prefix_mode.load(std::memory_order_acquire)) {
        uint64_t wait_target = 0;
        {
            // All graphics/compute/flip producers take this admission lock.
            // The GPU thread continues processing without holding it.
            std::lock_guard<std::mutex> admission(m_submission_mutex);
            {
                Common::LockGuard lock(m_queue_mutex);
                wait_target = m_ds_frame_policy.EndFrame();
            }
            Submission boundary;
            boundary.type = SubmissionType::SuspendPoint;
            Enqueue(std::move(boundary));
            m_done_num++;
        }
        if (wait_target != 0) {
            Common::LockGuard lock(m_queue_mutex);
            // Waiting for the *previous* boundary allows a full next frame to
            // supply dependencies, just like Jetsku/KytyPS5's bounded Done().
            auto previous_done = [this, wait_target] {
                return m_stopping || m_ds_in_flight.empty() ||
                       *m_ds_in_flight.begin() > wait_target;
            };
            while (!previous_done()) {
                m_done_progress.WaitFor(&m_queue_mutex, 2000000);
                if (!previous_done()) {
                    ::printf("[DS_BOUNDARY] waiting for earlier submission <=%llu; "
                             "oldest=%llu pending=%zu\\n",
                             static_cast<unsigned long long>(wait_target),
                             static_cast<unsigned long long>(*m_ds_in_flight.begin()),
                             m_ds_in_flight.size());
                }
            }
        }
        return;
    }
    // The GPU completion wait must not hold the producer or command-queue locks.
    // This preserves the existing semaphore and its exact number of permits.
    if (m_suspend_point_ready != nullptr) {
        const Common::PerfStats::ScopedWait wait_timing(Common::PerfStats::Wait::GuestSuspendPoint);
        if (m_ds_frame_trace) {
            while (!m_suspend_point_ready->try_acquire_for(std::chrono::seconds(2))) {
                uint32_t pending = 0, pending_commands = 0, blocked = 0;
                bool processing = false;
                {
                    Common::LockGuard lock(m_queue_mutex);
                    pending = m_submission_count;
                    pending_commands = static_cast<uint32_t>(m_commands.size());
                    processing = m_processing;
                    for (const auto& queue: m_queues) {
                        if (!queue.empty() && queue.front().blocked) ++blocked;
                    }
                }
                ::printf("[DS_SYNC] gpu_completion_wait_over_2s frame=%d pending=%u blocked_queues=%u commands=%u processing=%d\n",
                     m_done_num.load(), pending, blocked, pending_commands, processing ? 1 : 0);
            }
        } else {
            m_suspend_point_ready->acquire();
        }
    }
    std::unique_lock<std::mutex> frame_lock(m_frame_order_mutex, std::defer_lock);
    if (m_strict_frame_order) {
        frame_lock.lock();
        // PC default waits until all graphics+compute guest queues drain before
        // publishing the boundary. Cap the wait: a guest wait-reg-mem may depend
        // on another CPU thread/frame and must not permanently deadlock boot.
        DrainFrameQueuesForGuestBoundary();
    }
    Submission submission;
    submission.type = SubmissionType::SuspendPoint;
    Enqueue(std::move(submission));
    m_done_num++;
}

void GuestGpu::DumpQueueDiagnostics() {
    if (!m_queue_mutex.TryLock()) {
        ::printf("[DS_QUEUE] queue mutex busy\n");
        return;
    }
    ::printf("[DS_QUEUE] pending=%u host_commands=%zu processing=%d frame=%d\n",
        m_submission_count, m_commands.size(), m_processing ? 1 : 0, m_done_num.load());
    for (uint32_t i = 0; i < m_queues.size(); ++i) {
        if (m_queues[i].empty()) continue;
        const auto& front = m_queues[i].front();
        ::printf("[DS_QUEUE] queue=%u depth=%zu type=%u started=%d blocked=%d graphics_done=%d constant_done=%d words=%zu flip=%llu\n",
            i, m_queues[i].size(), static_cast<unsigned>(front.type), front.started,
            front.blocked, front.command_complete, front.constant_complete,
            front.commands.size(), static_cast<unsigned long long>(front.flip_request_id));
    }
    m_queue_mutex.Unlock();
}

int GuestGpu::GetFrameNum() const {
	return m_done_num;
}

CommandProcessor& GuestGpu::GetProcessor(uint32_t queue_id) {
	EXIT_IF(queue_id >= QueueCount);
	if (queue_id == 0) {
		return *m_gfx_cp;
	}
	auto& processor = m_compute_cp[queue_id - 1];
	if (processor == nullptr) {
		processor = std::make_unique<CommandProcessor>(m_renderer, ComputeQueueBase + queue_id - 1);
	}
	return *processor;
}

void CommandProcessor::Reset() {
	m_sh_ctx.Reset();
	m_ucfg.Reset();
	m_ctx.Reset();
	m_saved_ctx.Reset();
	m_context_state_pushed             = false;
	m_index_type_and_size              = 0;
	m_index_buffer_size                = 0;
	m_index_base_addr                  = 0;
	m_num_instances                    = 1;
	m_pending_instances                = {};
	m_predicate_skip                   = false;
	m_user_data_marker                 = HW::UserSgprType::Unknown;
	m_draw_indirect_args_base_addr     = 0;
	m_dispatch_indirect_args_base_addr = 0;

	std::memset(m_const_ram, 0, sizeof(m_const_ram));
}

void CommandProcessor::ApplyContextStateOperation(ContextStateOperation operation) {
	const auto op = static_cast<uint32_t>(operation);
	if (!FrontOnlyPackets::ApplyContextState(op, m_ctx, m_saved_ctx, m_context_state_pushed)) {
		EXIT("bad context state operation %u (pushed=%d)\n", op, m_context_state_pushed ? 1 : 0);
	}
}

void CommandProcessor::BufferInit() {
	GetScheduler().Begin(m_ctx, m_ucfg, m_sh_ctx);
}

void CommandProcessor::BufferFlush() {
	m_interrupt_pending_ns = 0;
	GetScheduler().Flush();
}

void CommandProcessor::FlushForInterrupt() {
	const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
	                     std::chrono::steady_clock::now().time_since_epoch())
	                     .count();
	const auto flush_ns =
	    Config::SubmitCoalesceEnabled() ? SubmitStats::InterruptFlushNs(kInterruptFlushCoalesceNs) : kInterruptFlushNs;
	if (m_interrupt_pending_ns == 0) {
		m_interrupt_pending_ns = now;
	} else if (now - m_interrupt_pending_ns >= flush_ns) {
		BufferFlush();
	}
}

void CommandProcessor::BufferWait() {
	BufferInit();
	GetScheduler().Finish();
}

void CommandProcessor::ResetDeCe() {
	m_de_count    = 0;
	m_ce_count    = 0;
	m_ce_complete = false;
}

void CommandProcessor::WaitCe() {
	if (m_ce_count <= m_de_count && !m_ce_complete) {
		SuspendPm4();
	}
}

void CommandProcessor::WaitDeDiff(uint32_t diff) {
	EXIT_IF(m_de_count > m_ce_count);
	if (m_ce_count - m_de_count >= diff) {
		SuspendPm4();
	}
}

void CommandProcessor::WaitForRewind(bool valid) {
	if (!valid) {
		SuspendPm4();
	}
}

void CommandProcessor::IncrementDe() {
	m_de_count++;
}

void CommandProcessor::IncrementCe() {
	m_ce_count++;
}

void CommandProcessor::WriteConstRam(uint32_t offset, const uint32_t* src, uint32_t dw_num) {
	memcpy(m_const_ram + offset / 4, src, static_cast<size_t>(dw_num) * 4);
}

void CommandProcessor::DumpConstRam(uint32_t* dst, uint32_t offset, uint32_t dw_num) {
	const auto address=Kernel::AddressFold::Fold(reinterpret_cast<uint64_t>(dst));
	const uint64_t bytes=static_cast<uint64_t>(dw_num)*4;
	if(DemonsIndirectWitness::Matches(address,bytes)){
		DemonsIndirectWitness::Mutation(address,bytes,"dump_const_ram");
		DemonsIndirectWitness::Record({{"kind","producer"},{"phase","before"},{"path","dump_const_ram"},
		    {"address",address},{"bytes",bytes},{"const_offset",offset},{"submit",m_submit_id}});
	}
	memcpy(dst, m_const_ram + offset / 4, static_cast<size_t>(dw_num) * 4);
	DemonsIndirectWitness::Signal(DemonsIndirectWitness::SignalKind::WriteBacking,address,bytes,true,0,m_const_ram+offset/4);
}

bool TestWaitRegMemValue(uint64_t value, uint64_t ref, uint64_t mask, uint32_t func) {
	switch (func) {
		case 0: return true;
		case 1: return (value & mask) < ref;
		case 2: return (value & mask) <= ref;
		case 3: return (value & mask) == ref;
		case 4: return (value & mask) != ref;
		case 5: return (value & mask) >= ref;
		case 6: return (value & mask) > ref;
		default: EXIT("unknown wait compare function: %" PRIu32 "\n", func);
	}

	return false;
}

template <typename T>
void CommandProcessor::WaitRegMem(uint32_t func, const T* addr, T ref, T mask, uint32_t poll,
                                  uint32_t wait_op) {
	EXIT_IF(addr == nullptr);
	if ((wait_op & ~1u) != 0) {
		EXIT("unsupported wait_reg_mem operation: 0x%08" PRIx32 "\n", wait_op);
	}

	(void)poll;
	if (!TestWaitRegMemValue(*addr, ref, mask, func)) {
		PipelineProbe::OnWaitRegMemBlocked();
		SuspendPm4();
	}
}

template void CommandProcessor::WaitRegMem<uint32_t>(uint32_t, const uint32_t*, uint32_t, uint32_t,
                                                     uint32_t, uint32_t);
template void CommandProcessor::WaitRegMem<uint64_t>(uint32_t, const uint64_t*, uint64_t, uint64_t,
                                                     uint32_t, uint32_t);

void CommandProcessor::WriteData(uint32_t* dst, const uint32_t* src, uint32_t dw_num,
                                 uint32_t write_control) {
	const uint32_t dst_sel = ((write_control >> 30u) & 0x1u) | ((write_control >> 7u) & 0x1eu);
	const bool     write_one_address = ((write_control >> 16u) & 0x1u) != 0;

	switch (dst_sel) {
		case 0:
		case 2:
		case 4:
		case 5:
		case 6: break;
		default: EXIT("unsupported writeData destination selector 0x%02" PRIx32 "\n", dst_sel);
	}
	if (dw_num == 0) {
		return;
	}

	// Completion labels can be reused immediately; memcpy may write a destination twice.
	const auto ds_address=Kernel::AddressFold::Fold(reinterpret_cast<uint64_t>(dst));
	const uint64_t ds_bytes=write_one_address?4:static_cast<uint64_t>(dw_num)*4;
	const bool ds_write=DemonsIndirectWitness::Matches(ds_address,ds_bytes);
	if(ds_write)DemonsIndirectWitness::Mutation(ds_address,ds_bytes,"write_data");
	auto* output = static_cast<volatile uint32_t*>(dst);
	for (uint32_t i = 0; i < dw_num; i++) {
		const auto value=src[i];
		*output = value;
		if(ds_write)DemonsIndirectWitness::Signal(DemonsIndirectWitness::SignalKind::WriteBacking,
		    Kernel::AddressFold::Fold(reinterpret_cast<uint64_t>(output)),4,true,i,&value);
		output += !write_one_address;
	}
	if(ds_write)DemonsIndirectWitness::Record({{"kind","producer"},{"phase","after"},{"path","write_data"},
	    {"address",ds_address},{"bytes",ds_bytes},{"dwords",dw_num},{"write_one_address",write_one_address},{"submit",m_submit_id}});
}

void CommandProcessor::WriteReferenceClock(uint64_t dst_address, uint32_t num_bytes) {
	if (dst_address == 0 || (num_bytes != sizeof(uint32_t) && num_bytes != sizeof(uint64_t)) ||
	    (dst_address & (num_bytes - 1u)) != 0) {
		EXIT("invalid reference-clock copy, dst=0x%016" PRIx64 " size=%u\n", dst_address,
		     num_bytes);
	}
	const auto value = Sync::ReadReferenceClock();
	std::memcpy(reinterpret_cast<void*>(dst_address), &value, num_bytes);
	static std::atomic<uint32_t> clock_log_count {0};
	if (clock_log_count.fetch_add(1) < 64) {
		LOGF("\t copy_data reference clock: dst=0x%016" PRIx64 " value=0x%016" PRIx64
		     " size=%u\n",
		     dst_address, value, num_bytes);
	}
}

void CommandProcessor::DmaData(uint8_t engine, uint8_t dst_sel, uint8_t dst_cache_policy,
                               uint64_t dst_address_or_offset, uint8_t src_sel,
                               uint8_t  src_cache_policy,
                               uint64_t src_address_or_offset_or_immediate, uint32_t num_bytes,
                               uint8_t wait_for_previous, uint8_t write_confirm,
                               uint8_t block_engine) {
	EXIT_NOT_IMPLEMENTED(engine > 1);
	if (num_bytes == 0) {
		return;
	}
	EXIT_NOT_IMPLEMENTED(dst_cache_policy > 3);
	EXIT_NOT_IMPLEMENTED(src_cache_policy > 3);
	EXIT_NOT_IMPLEMENTED(wait_for_previous > 1);
	EXIT_NOT_IMPLEMENTED(write_confirm > 1);
	EXIT_NOT_IMPLEMENTED(block_engine > 1);
	auto decode_gds = [](uint8_t selector, bool& is_gds) {
		switch (selector) {
			case 0:
			case 3: is_gds = false; return true;
			case 1: is_gds = true; return true;
			default: return false;
		}
	};
	if (dst_sel == 2) {
		// kNowhere discards the GL2 prefetch destination without a guest-visible write.
		if (src_sel != 3) {
			EXIT("unsupported dmaData nowhere source selector 0x%02" PRIx8 "\n", src_sel);
		}
		return;
	}
	bool dst_gds = false;
	if (!decode_gds(dst_sel, dst_gds)) {
		EXIT("unsupported dmaData destination selector 0x%02" PRIx8 "\n", dst_sel);
	}
	auto&      buffer_cache = m_renderer.GetBufferCache();
	const bool idle_submit  = Config::IdleSubmitEnabled();
	// Small enough to refill an idle GPU quickly, large enough that a submit's fixed cost
	// (a few ms of driver time on Turnip/KGSL, on the submit thread) stays amortised.
	const uint32_t kIdleSubmitMinWork = SubmitStats::IdleMinWork();
	if (src_sel == 2) {
		buffer_cache.FillBuffer(
		    dst_address_or_offset, num_bytes,
		    static_cast<uint32_t>(src_address_or_offset_or_immediate & 0xffffffffu), dst_gds);
		return;
	}
	bool src_gds = false;
	if (!decode_gds(src_sel, src_gds)) {
		EXIT("unsupported dmaData source selector 0x%02" PRIx8 "\n", src_sel);
	}
	if (src_gds && dst_gds) {
		EXIT("unsupported dmaData GDS-to-GDS copy\n");
	}
	buffer_cache.CopyBuffer(dst_address_or_offset, src_address_or_offset_or_immediate, num_bytes,
	                        dst_gds, src_gds);
}

void GuestGpu::Enqueue(Submission submission) {
	EXIT_IF(submission.queue_id >= QueueCount);
	Common::LockGuard lock(m_queue_mutex);
	EXIT_IF(!m_accepting);
    if (m_ds_prefix_mode.load(std::memory_order_acquire)) {
        submission.sequence = m_ds_frame_policy.Admit();
        m_ds_in_flight.insert(submission.sequence);
    } else if (m_ds_frame_fence.load(std::memory_order_acquire)) {
        submission.sequence = m_ds_frame_policy.Admit();
        submission.frame_fence = m_ds_frame_boundary;
        m_ds_in_flight.insert(submission.sequence);
        if (submission.type == SubmissionType::SuspendPoint) {
            m_ds_frame_boundary = submission.sequence;
        }
    }
	m_queues[submission.queue_id].push_back(std::move(submission));
	m_submission_count++;
	m_work_available.Signal();
}

bool GuestGpu::TryDeferFlush() {
	if (!Config::SubmitCoalesceEnabled()) {
		return false;
	}
	const auto tick = m_renderer.GetCommandScheduler().CurrentTick();
	if (m_deferred_tick != tick) {
		// Something else (a flip, a download) ended the command buffer since: a new batch.
		m_deferred_count = 0;
	}
	if (m_deferred_count >= SubmitStats::CoalesceMax()) {
		return false;
	}
	{
		Common::LockGuard lock(m_queue_mutex);
		if (m_queues[0].empty() || m_queues[0].front().blocked) {
			return false;
		}
	}
	m_flush_deferred = true;
	m_deferred_tick  = tick;
	m_deferred_count++;
	return true;
}

void GuestGpu::FlushDeferred() {
	if (!m_flush_deferred) {
		return;
	}
	m_flush_deferred = false;
	m_deferred_count = 0;
	if (m_renderer.GetCommandScheduler().CurrentTick() != m_deferred_tick) {
		return;
	}
	m_gfx_cp->BufferInit();
	m_gfx_cp->BufferFlush();
}

// Cross-queue frame ordering: a later guest frame can start only after the
// previous boundary's submissions have completed. A bounded 2-second fallback
// prevents a deadlock if the guest waits on a later frame's CPU producer.
static uint64_t GuestQueueNowNs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool GuestGpu::FrameFencePassed(const Submission& submission) const {
    return submission.frame_fence == 0 || submission.started || m_ds_in_flight.empty() ||
           *m_ds_in_flight.begin() > submission.frame_fence ||
           (submission.fence_hold_ns != 0 &&
            GuestQueueNowNs() - submission.fence_hold_ns > 2'000'000'000ull);
}

bool GuestGpu::HasRunnableWork() {
	Common::LockGuard lock(m_queue_mutex);
	if (!m_commands.empty()) {
		return true;
	}
	for (const auto& queue: m_queues) {
		if (!queue.empty() && !queue.front().blocked &&
            FrameFencePassed(queue.front())) {
			return true;
		}
	}
	return false;
}

void GuestGpu::WaitForIdle() {
	EXIT_IF(IsGpuThread() || CommandScheduler::InDeferredOperation());
	const Common::PerfStats::ScopedWait wait_timing(Common::PerfStats::Wait::GuestIdle);
	Common::LockGuard lock(m_queue_mutex);
	while (m_processing || !m_commands.empty() || m_submission_count != 0) {
		m_idle.Wait(&m_queue_mutex);
	}
}

// KYTY_SRT_MEMO / live knob srt_memo, and with --perf-stats one "[perf-memo]" line a second.
static void PollSrtMemo() {
	using ShaderRecompiler::IR::ResourceMemo;
	// KYTY_SRT_MEMO=auto: the memo only while the walk fan-out is off. With the fan-out on, a memo
	// sends every walk back to the recorder (PipelineCache SubmitWalk), which costs Astro ~25%
	// (g1_astro_def); with it off (PPSA28855) the memo saves 2-5%.
	// Unset: auto on Android, off elsewhere (streamDefaults.h).
	using MemoMode = Libs::Graphics::StreamDefaults::MemoMode;
	static const MemoMode mode = Libs::Graphics::StreamDefaults::SrtMemo(std::getenv("KYTY_SRT_MEMO"),
	                                                                    Libs::Graphics::StreamDefaults::kAndroid);
	const bool start = mode == MemoMode::On || (mode == MemoMode::Auto && !WalkFan::LastEnabled());
	ResourceMemo::SetEnabled(LiveKnobs::Int("srt_memo", start ? 1 : 0) != 0);
	static const bool rebase_start = ResourceMemo::RebaseStartValue();
	ResourceMemo::SetRebase(LiveKnobs::Int("memo_rebase", rebase_start ? 1 : 0) != 0);
	ResourceMemo::SetSlots(static_cast<size_t>(
	    std::max<int64_t>(LiveKnobs::Int("memo_slots", static_cast<int64_t>(ResourceMemo::SlotsStartValue())), 1)));
	static const bool ds_perf = [] {
	    const char* v = std::getenv("KYTY_DS_PERF");
	    return v && v[0] == '1' && v[1] == '\0';
	}();
	if (!Common::PerfStats::Enabled() && !ds_perf) return;
	static int64_t last_ns = 0;
	const auto     now_ns  = Common::PerfStats::Detail::MonotonicNs();
	if (now_ns - last_ns < 1'000'000'000) return;
	last_ns          = now_ns;
	const auto stats = ResourceMemo::TakeStats();
	char       line[256];
	std::snprintf(line, sizeof(line),
	              "[perf-memo] per second: on=%d hits=%llu misses=%llu stale=%llu uncached=%llu evicted=%llu rebased=%llu rebase_fail=%llu",
	              ResourceMemo::Enabled() ? 1 : 0, static_cast<unsigned long long>(stats.hits),
	              static_cast<unsigned long long>(stats.misses), static_cast<unsigned long long>(stats.stale),
	              static_cast<unsigned long long>(stats.uncached), static_cast<unsigned long long>(stats.evicted),
	              static_cast<unsigned long long>(stats.rebased), static_cast<unsigned long long>(stats.rebase_fail));
	if (ds_perf) Log::WriteToConsoleAndLog(std::string(line) + "\n");
	else Common::PerfStats::EmitLine(line);
	if (ds_perf) {
		std::snprintf(line, sizeof(line), "[DS_MEMO_ADMISSION] skips=%llu cooldown_skips=%llu cooldown_hits=%llu retained=%llu",
		    static_cast<unsigned long long>(stats.admission_skips), static_cast<unsigned long long>(stats.cooldown_skips),
		    static_cast<unsigned long long>(stats.cooldown_hits), static_cast<unsigned long long>(stats.retained));
		Log::WriteToConsoleAndLog(std::string(line) + "\n");
	}
	if (stats.rebase_fail != 0) {
		const auto why = ShaderRecompiler::IR::TakeRebaseFailures();
		std::snprintf(line, sizeof(line),
		              "[perf-memo] rebase_fail by reason: normalized=%llu not_base=%llu null=%llu uniform=%llu sampler=%llu",
		              static_cast<unsigned long long>(why[0]), static_cast<unsigned long long>(why[1]),
		              static_cast<unsigned long long>(why[2]), static_cast<unsigned long long>(why[3]),
		              static_cast<unsigned long long>(why[4]));
		if (ds_perf) Log::WriteToConsoleAndLog(std::string(line) + "\n");
		else Common::PerfStats::EmitLine(line);
	}
	if (!Common::PerfStats::Enabled()) return;
	if (const auto report = ResourceMemo::TakeMissReport(); !report.empty()) {
		Common::PerfStats::EmitLine("[perf-memo] misses " + report);
	}
}

void GuestGpu::ThreadRun(void* data) {
	auto* gpu = static_cast<GuestGpu*>(data);
	EXIT_IF(gpu == nullptr);
	KYTY_PROFILER_THREAD("Thread_Gpu");
	g_gpu_thread = true;
	g_gpu_state  = gpu;
	Common::PerfStats::SetGpuThread();
	Common::PerfStats::SampleThisThreadWallClock();
	Kernel::ThreadPlacement::RegisterCurrentThread(Kernel::ThreadPlacement::Role::GpuCommand, "gpu");
	ProcessWatchdog::Start();

	for (;;) {
		Submission                   submission;
		Common::UniqueFunction<void> command;
		bool                         has_submission = false;
		bool                         should_stop    = false;
		// --submit-coalesce: a deferred command-buffer end is submitted before the thread would
		// idle or wait for blocked submissions, so no guest wait depends on it.
		Kernel::ThreadPlacement::Poll(LiveKnobs::Int("cpu_place", -1));
		{
			static const bool range_cache_start = LibKernel::Memory::RangeCacheStartValue();
			LibKernel::Memory::SetRangeCacheEnabled(LiveKnobs::Int("range_cache", range_cache_start ? 1 : 0) != 0);
			static const bool srt_reads_start = LibKernel::Memory::SrtPreciseReadsStartValue();
			LibKernel::Memory::SetSrtPreciseReads(LiveKnobs::Int("srt_reads", srt_reads_start ? 1 : 0) != 0);
			PollSrtMemo();
			static const bool guest_rb_start = BufferCache::GuestReadWaitStartValue();
			BufferCache::SetGuestReadWait(LiveKnobs::Int("guest_rb", guest_rb_start ? 1 : 0) != 0);
		}
		if (gpu->m_flush_deferred && !gpu->HasRunnableWork()) {
			gpu->FlushDeferred();
		}
		{
			Common::LockGuard lock(gpu->m_queue_mutex);
			while (gpu->m_commands.empty() && gpu->m_submission_count == 0 && !gpu->m_stopping) {
				gpu->m_processing = false;
				gpu->m_idle.Signal();
				const Common::PerfStats::ScopedWait wait_timing(Common::PerfStats::Wait::GpuIdle);
				gpu->m_work_available.Wait(&gpu->m_queue_mutex);
			}
			if (gpu->m_stopping && gpu->m_commands.empty() && gpu->m_submission_count == 0) {
				gpu->m_processing = false;
				gpu->m_idle.SignalAll();
				should_stop = true;
			} else if (!gpu->m_commands.empty()) {
				command = std::move(gpu->m_commands.front());
				gpu->m_commands.pop_front();
				EXIT_IF(gpu->m_pending_commands.fetch_sub(1, std::memory_order_acq_rel) == 0);
				gpu->m_processing = true;
			} else {
				int selected_queue = -1;
				for (uint32_t offset = 0; offset < QueueCount; offset++) {
					const auto id = (gpu->m_next_queue + offset) % QueueCount;
					auto& q = gpu->m_queues[id];
					if (q.empty() || q.front().blocked) continue;
					if (!gpu->FrameFencePassed(q.front())) {
						if (q.front().fence_hold_ns == 0) q.front().fence_hold_ns = GuestQueueNowNs();
						continue;
					}
					if (q.front().fence_hold_ns != 0 &&
					    GuestQueueNowNs() - q.front().fence_hold_ns >= 2'000'000'000ull) {
						static std::atomic<uint32_t> reported {0};
						if (reported.fetch_add(1, std::memory_order_relaxed) < 16) {
							::printf("[DS_QUEUE_FRAME_FENCE] timeout_fallback queue=%u "
							         "older_seq=%llu submission=%llu\n", id,
							         static_cast<unsigned long long>(q.front().frame_fence),
							         static_cast<unsigned long long>(q.front().sequence));
						}
					}
					selected_queue = static_cast<int>(id);
					break;
				}
				if (selected_queue < 0) {
					gpu->m_processing = false;
					{
						const Common::PerfStats::ScopedWait wait_timing(Common::PerfStats::Wait::GpuBlocked);
						const UfcPerf::Scoped measured(UfcPerf::Site::GpuQueueBlocked);
						gpu->m_work_available.WaitFor(&gpu->m_queue_mutex, 100);
					}
					for (auto& queue: gpu->m_queues) {
						if (!queue.empty()) {
							queue.front().blocked = false;
						}
					}
					continue;
				}
				auto& queue = gpu->m_queues[static_cast<uint32_t>(selected_queue)];
				submission  = std::move(queue.front());
				queue.pop_front();
				gpu->m_submission_count--;
				gpu->m_next_queue = (static_cast<uint32_t>(selected_queue) + 1) % QueueCount;
				gpu->m_processing = true;
				has_submission    = true;
			}
		}
		if (should_stop) {
			gpu->m_gfx_cp->BufferWait();
			g_gpu_state  = nullptr;
			g_gpu_thread = false;
			return;
		}

		if (command) {
			EXIT_IF(g_current_processor != nullptr);
			{
				const Common::PerfStats::ScopedWait wait_timing(Common::PerfStats::Wait::GpuSyncCommand);
				ProcessWatchdog::SetPhase(ProcessWatchdog::Phase::SyncCommand);
				command();
				ProcessWatchdog::SetPhase(ProcessWatchdog::Phase::Idle);
			}

			Common::LockGuard lock(gpu->m_queue_mutex);
			gpu->m_processing = false;
			if (gpu->m_commands.empty() && gpu->m_submission_count == 0) {
				gpu->m_idle.SignalAll();
			}
			continue;
		}

		EXIT_IF(!has_submission);
		bool complete = false;
		{
			const Common::PerfStats::ScopedWait process_timing(Common::PerfStats::Wait::GpuProcess);
			const UfcPerf::Scoped measured(UfcPerf::Site::Pm4);
			const auto cpu_before = UfcPerf::ThreadCpuNs();
			ProcessWatchdog::BeginProcess();
			complete = gpu->Process(submission);
			ProcessWatchdog::EndProcess();
			if (cpu_before) {
			    const auto after = UfcPerf::ThreadCpuNs();
			    if (after >= cpu_before) UfcPerf::Add(UfcPerf::Site::Pm4ThreadCpu, after - cpu_before);
			}
		}
		UfcPerf::ReportMaybe();

		Common::LockGuard lock(gpu->m_queue_mutex);
		if (!complete) {
			submission.blocked = true;
			gpu->m_queues[submission.queue_id].push_front(std::move(submission));
			gpu->m_submission_count++;
		} else {
            if (submission.sequence != 0) {
                EXIT_IF(gpu->m_ds_in_flight.erase(submission.sequence) != 1);
                gpu->m_done_progress.SignalAll();
            }
			for (auto& queue: gpu->m_queues) {
				if (!queue.empty()) {
					queue.front().blocked = false;
				}
			}
		}
		gpu->m_processing = false;
		if (gpu->m_commands.empty() && gpu->m_submission_count == 0) {
			gpu->m_idle.SignalAll();
		}
	}
}

bool GuestGpu::Process(Submission& submission) {
	const bool first_slice = !submission.started;
	auto&      cp          = GetProcessor(submission.queue_id);

	if (first_slice) {
		submission.started = true;
        if (submission.reset_processor) cp.Reset();
		cp.SetSubmitId(++m_submit_id);
		cp.ResetDeCe();
		cp.SetFlip({});
	}

	cp.BufferInit();
	bool complete = true;

	switch (submission.type) {
		case SubmissionType::Graphics: {
			bool progressed = false;
			submission.constant_complete |= submission.constant_commands.empty();
			for (;;) {
				bool round_progress = false;
				if (!submission.constant_complete) {
					submission.constant_complete =
					    cp.Process(submission.constant_execution, submission.constant_commands) ==
					    Pm4ProcessResult::Complete;
					round_progress |= submission.constant_execution.MadeProgress();
				}
				cp.SetCeComplete(submission.constant_complete);
				if (!submission.command_complete) {
					submission.command_complete =
					    cp.Process(submission.command_execution, submission.commands) ==
					    Pm4ProcessResult::Complete;
					round_progress |= submission.command_execution.MadeProgress();
				}
				progressed |= round_progress;
				complete = submission.command_complete && submission.constant_complete;
				if (complete || !round_progress) {
					break;
				}
			}
			if (progressed && !TryDeferFlush()) {
				cp.BufferFlush();
				m_flush_deferred = false;
				m_deferred_count = 0;
			}
			break;
		}
		case SubmissionType::Compute: {
			const auto      num_dw = static_cast<uint32_t>(submission.commands.size());
			const auto*     buffer = submission.commands.data();
			static uint32_t compute_batch_log_count = 0;
			if (first_slice && num_dw <= 128 && compute_batch_log_count++ < 32) {
				LOGF("compute direct batch: data=0x%016" PRIx64 ", num_dw=%" PRIu32 "\n",
				     reinterpret_cast<uint64_t>(buffer), num_dw);
				for (uint32_t i = 0; i < std::min<uint32_t>(num_dw, 16); i++) {
					LOGF("\t compute[%02" PRIu32 "] = 0x%08" PRIx32 "\n", i, buffer[i]);
				}
			}
			if (first_slice) {
				GraphicsDbgDumpDcb("cc", num_dw, buffer);
			}
			complete = cp.Process(submission.command_execution, submission.commands) ==
			           Pm4ProcessResult::Complete;
			if (submission.command_execution.MadeProgress()) {
				cp.BufferFlush();
			}
			break;
		}
		case SubmissionType::FlipPreparation:
			cp.PrepareCpuFlip(submission.flip_request_id);
			break;
		case SubmissionType::SuspendPoint:
			// Age caches at the frame boundary, not once per command list.
			m_renderer.RunGarbageCollector();
			if (m_suspend_point_ready != nullptr &&
                !m_ds_prefix_mode.load(std::memory_order_acquire)) {
				m_renderer.GetCommandScheduler().DeferPriorityNotification(
				    [ready = m_suspend_point_ready] { ready->release(); });
			}
			cp.BufferFlush();
            // The PC model resets only at the *next* graphics/flip admission.
            if (!m_ds_prefix_mode.load(std::memory_order_acquire)) cp.Reset();
			break;
	}

	return complete;
}

Pm4ProcessResult CommandProcessor::Process(Pm4Execution&             execution,
                                           std::span<const uint32_t> commands) {
	KYTY_PROFILER_BLOCK("CommandProcessor::Process");
	EXIT_IF(g_current_execution != nullptr);
	EXIT_IF(commands.size() > UINT32_MAX);
	if (execution.m_buffer_stack.empty() && !commands.empty()) {
		execution.m_buffer_stack.push_back({commands});
	}
	execution.m_suspended     = false;
	execution.m_made_progress = false;

	struct ExecutionScope {
		ExecutionScope(CommandProcessor& processor, Pm4Execution& execution)
		    : previous_processor(g_current_processor), previous_execution(g_current_execution) {
			g_current_processor = &processor;
			g_current_execution = &execution;
		}
		~ExecutionScope() {
			g_current_processor = previous_processor;
			g_current_execution = previous_execution;
		}

		CommandProcessor* previous_processor;
		Pm4Execution*     previous_execution;
	} execution_scope(*this, execution);

	ProcessPm4(execution);
	return execution.m_buffer_stack.empty() ? Pm4ProcessResult::Complete
	                                        : Pm4ProcessResult::Blocked;
}

void CommandProcessor::ProcessIndirectBuffer(std::span<const uint32_t> commands, bool chain) {
	EXIT_IF(g_current_execution == nullptr);
	EXIT_IF(!g_current_execution->m_next_buffer.empty());
	g_current_execution->m_next_buffer = commands;
	g_current_execution->m_chain       = chain;
}

void CommandProcessor::SuspendPm4() {
	EXIT_IF(g_current_execution == nullptr);
	g_current_execution->m_suspended = true;
}

// KYTY_DRAIN_LITE (default on with Mesa Turnip, =0 opts out, =1 forces it on): the front-only
// packets (frontOnlyPackets.h: PM4 markers, ACQUIRE_MEM, R_CONTEXT_STATE) no longer drain the
// record thread (c17_drain2: front 80.5 -> 79.2 ms/frame, fps +1%). With KYTY_LIVE_KNOBS=1 the
// live key drain_lite=0/1 overrides it per guest submission (in-run A/B).
static bool DrainLiteEnabled(bool turnip) {
	static const bool default_on = [turnip] {
		const char* value = std::getenv("KYTY_DRAIN_LITE");
		const bool  on    = value != nullptr && value[0] != '\0' ? std::strcmp(value, "0") != 0 : turnip;
		LOGF("KYTY_DRAIN_LITE: front-only packets %s the record thread\n", on ? "skip draining" : "drain");
		return on;
	}();
	return LiveKnobs::Int("drain_lite", default_on ? 1 : 0) != 0;
}

void CommandProcessor::ProcessPm4(Pm4Execution& execution) {
	auto&      buffer_cache = m_renderer.GetBufferCache();
	const bool idle_submit  = Config::IdleSubmitEnabled();
	// Small enough to refill an idle GPU quickly, large enough that a submit's fixed cost
	// (a few ms of driver time on Turnip/KGSL, on the submit thread) stays amortised.
	const uint32_t kIdleSubmitMinWork = SubmitStats::IdleMinWork();
	// KYTY_GPU_PIPELINE: draws and dispatches are recorded by the record thread; every other packet
	// drains it first (gpuPipeline.h), and so does leaving this function.
	m_fan_on     = WalkFan::Enabled();
	UfcPerf::NoteFan(m_fan_on);
	m_pipe_on    = m_fan_on || GpuPipeline::Enabled();
	UfcPerf::NotePipeline(m_pipe_on);
	m_drain_lite = m_pipe_on && DrainLiteEnabled(m_renderer.GetGraphics().IsMesaTurnip());
	Kernel::ThreadPlacement::NotePipelined(m_pipe_on); // KYTY_CPU_PLACE split mode follows the pipeline
	if (m_pipe_on) {
		GpuPipeline::InstallReportSection();
	}
	if (m_fan_on) {
		// KYTY_GPU_FAN: workers walk with the fault-free reader; the recorder notes GPU writes.
		static const WalkFan::WalkContext context {.memory  = WalkReader::GuestMemory(),
		                                           .journal = &WalkFan::Journal()};
		if (WalkFan::Context() == nullptr) {
			WalkFan::SetJournalActive();
			buffer_cache.SetWalkJournal(&WalkFan::Journal());
			WalkFan::SetContext(&context);
		}
		WalkFan::PollWorkers();
		PublishWalkView();
	}
	while (!execution.m_buffer_stack.empty()) {
		// Every GPU write the previous packet acquired is recorded by now: give those writes
		// their command buffer's tick before anything (a sync command) reads them back.
		// (Pipelined: the record thread does both after each job.)
		if (!m_pipe_on) {
			buffer_cache.StampPendingWrites();
			if (buffer_cache.ShouldLeadReadbackSubmit()) {
				// Submit early at the existing safe boundary, without waiting.
				// All mandatory consumer waits and barriers remain unchanged.
				UfcPerf::NoteReadbackLeadSubmit();
				BufferFlush();
			} else if (idle_submit && GetScheduler().Active() &&
			    GetScheduler().GpuStarved(kIdleSubmitMinWork)) {
				Common::PerfStats::Count(Common::PerfStats::Counter::IdleSubmits);
			UfcPerf::NoteIdleSubmit();
				BufferFlush();
			}
		}
		if (g_gpu_state != nullptr) {
			g_gpu_state->ProcessCommands();
		}
		auto& cursor = execution.m_buffer_stack.back();
		EXIT_IF(cursor.offset_dw > cursor.commands.size());
		if (cursor.offset_dw == cursor.commands.size()) {
			execution.m_buffer_stack.pop_back();
			continue;
		}

		const auto* const packet        = cursor.commands.data() + cursor.offset_dw;
		const auto        total_dw      = static_cast<uint32_t>(cursor.commands.size());
		const auto        remaining_dw  = total_dw - cursor.offset_dw;
		const auto        packet_header = packet[0];
		const auto        opcode        = (packet_header >> 8u) & 0xffu;
		EXIT_NOT_IMPLEMENTED(remaining_dw > total_dw);
        if (opcode==Pm4::IT_DISPATCH_DIRECT && remaining_dw>=5 &&
            packet[1]==44 && packet[2]==1 && packet[3]==1 && DemonsP8Capture::available.load() &&
            Pm4::PacketSizeDw(packet_header)==5)
            DemonsP8Capture::RememberCountCommands(m_submit_id,cursor.offset_dw,cursor.commands);
        const bool count_dispatch=(opcode==Pm4::IT_DISPATCH_DIRECT || opcode==Pm4::IT_DISPATCH_INDIRECT) &&
            DemonsP8Capture::available.load();
        const bool p8_census=DemonsP8Capture::EvidenceFrame(m_renderer.GetGpu().GetFrameNum());
        const uint32_t p8_declared=p8_census?Pm4::PacketSizeDw(packet_header):0;
        const uint64_t p8_packet=p8_census?DemonsP8Capture::RecordGuestPacket(
            m_renderer.GetGpu().GetFrameNum(),m_submit_id,reinterpret_cast<uint64_t>(this),
            reinterpret_cast<uint64_t>(packet),cursor.offset_dw,
            static_cast<uint32_t>(execution.m_buffer_stack.size()),
            std::span<const uint32_t>(packet,std::min(std::max(1u,p8_declared),remaining_dw)),p8_declared):0;
        const DemonsP8Capture::PacketScope p8_scope(p8_packet);

		if (packet_header == 0x80000000u || Pm4::PacketSizeDw(packet_header) == 1u) {
            DemonsP8Capture::RecordPacketOutcome(p8_packet,"filler",1);
			cursor.offset_dw++;
			execution.m_made_progress = true;
			continue;
		}

		if (remaining_dw < 2) {
			// A single dword is too short for any packet: a type-0/type-3 header with no body,
			// or a type-2 NOP carrying a count, which is filler and not a length. Games really do
			// leave one word behind the last real packet: consume it and the buffer is done.
			static std::atomic<uint32_t> tail_log_count {0};
			if (tail_log_count.fetch_add(1, std::memory_order_relaxed) < 16) {
				LOGF("CP: trailing dword 0x%08" PRIx32 " at offset=0x%05" PRIx32 "\n", packet[0],
				     total_dw - remaining_dw);
			}
			DemonsP8Capture::RecordPacketOutcome(p8_packet,"tail",1);
			cursor.offset_dw++;
			execution.m_made_progress = true;
			continue;
		}

		if (GraphicsRunDebugDumpEnabled()) {
			LOGF("CP packet: offset=0x%05" PRIx32 " cmd_id=0x%08" PRIx32 " op=0x%02" PRIx32
			     " len=%" PRIu32 "\n",
			     total_dw - remaining_dw, packet_header, opcode, KYTY_PM4_LEN(packet_header));
		}

		if ((packet_header & 1u) != 0 && ShouldSkipPredicatedPackets()) {
			auto packet_dw = KYTY_PM4_LEN(packet_header);
			EXIT_NOT_IMPLEMENTED(packet_dw == 0 || packet_dw > remaining_dw);
			static std::atomic<uint32_t> skip_log_count {0};
			if (skip_log_count.fetch_add(1) < 2048) {
				LOGF("\t predicated skip: op=0x%02" PRIx32 ", r=0x%02" PRIx32 ", len=%" PRIu32
				     ", packet=0x%016" PRIx64 ", cmd_id=0x%08" PRIx32 "\n",
				     opcode, KYTY_PM4_R(packet_header), packet_dw,
				     reinterpret_cast<uint64_t>(packet), packet_header);
			}
			if (opcode == Pm4::IT_NOP && KYTY_PM4_R(packet_header) == Pm4::R_RELEASE_MEM &&
			    packet_dw >= 7) {
				static std::atomic<uint32_t> log_count {0};
				if (log_count.fetch_add(1) < 128) {
					const auto dst = packet[3] | (static_cast<uint64_t>(packet[4]) << 32u);
					const auto val = packet[5] | (static_cast<uint64_t>(packet[6]) << 32u);
					LOGF("\t predicated skip: R_RELEASE_MEM dst=0x%016" PRIx64
					     ", value=0x%016" PRIx64 ", action=0x%08" PRIx32
					     ", gcr/data/int=0x%08" PRIx32 "\n",
					     dst, val, packet[1], packet[2]);
				}
			}
			if(count_dispatch) DemonsP8Capture::CountDispatchOffset(m_submit_id,
                reinterpret_cast<uint64_t>(cursor.commands.data()),cursor.offset_dw,GetShCtx().GetCs().cs_regs.data_addr,true);
            DemonsP8Capture::RecordPacketOutcome(p8_packet,"predicated_skip",packet_dw);
			cursor.offset_dw += packet_dw;
			execution.m_made_progress = true;
			continue;
		}

		auto handler = g_cp_op_func[opcode];

		if (handler == nullptr) {
			const auto offset = total_dw - remaining_dw;
			LOGF("unknown PM4 packet: data=0x%016" PRIx64 ", num_dw=%" PRIu32
			     ", offset=0x%05" PRIx32 ", current=0x%016" PRIx64 "\n",
			     reinterpret_cast<uint64_t>(packet - offset), total_dw, offset,
			     reinterpret_cast<uint64_t>(packet));
			const auto  dump_begin = (offset > 8 ? offset - 8 : 0);
			const auto  dump_end   = std::min<uint32_t>(total_dw, offset + 16);
			auto* const base       = packet - offset;
			for (uint32_t i = dump_begin; i < dump_end; i++) {
				LOGF("\t%05" PRIx32 "%s %08" PRIx32 "\n", i, (i == offset ? ":" : " "), base[i]);
			}
			EXIT("unknown op\n\t%05" PRIx32 ":\n\tcmd_id = %08" PRIx32 "\n",
			     total_dw - remaining_dw, packet_header);
		}

		const bool inline_packet =
		    m_pipe_on && !FrontOnlyPackets::IsPipelined(opcode, KYTY_PM4_R(packet_header), m_drain_lite);
		if (inline_packet) {
			// The record thread is idle from here until the next queued item: stamp what it and
			// the previous inline packet acquired, as the unpipelined loop does per packet.
			GpuPipeline::DrainForFront(GpuPipeline::DrainCause::Packet,
			                           opcode == Pm4::IT_NOP ? 256u + (KYTY_PM4_R(packet_header) & 0xffu) : opcode);
			buffer_cache.StampPendingWrites();
		}
		Common::PerfStats::SetPm4Opcode(
		    opcode == Pm4::IT_NOP ? opcode | (KYTY_PM4_R(packet_header) << 8u) : opcode);
		ProcessWatchdog::OnPacket(cursor.commands.data(), cursor.offset_dw, total_dw,
		                          static_cast<uint32_t>(execution.m_buffer_stack.size()),
		                          opcode == Pm4::IT_NOP ? opcode | ((KYTY_PM4_R(packet_header) & 0xffu) << 8u) : opcode);
		ProcessWatchdog::SetPhase(ProcessWatchdog::Phase::Handler);
		// Scope elapsed handler time separately from the owner's sampled thread CPU.
		if(count_dispatch) DemonsP8Capture::CountDispatchOffset(m_submit_id,
            reinterpret_cast<uint64_t>(cursor.commands.data()),cursor.offset_dw,GetShCtx().GetCs().cs_regs.data_addr,false);
        const bool pm4_sample = UfcPerf::SamplePm4Handler();
		const auto pm4_start = pm4_sample ? std::chrono::steady_clock::now()
		                                  : std::chrono::steady_clock::time_point {};
		const auto run_packet = [&] { return handler(*this, packet_header & ~1u, packet + 1, remaining_dw, total_dw) + 1; };
		const auto packet_dw = pm4_sample ? [&] {
			const UfcPerf::PacketSample sample(static_cast<uint8_t>(opcode));
			return run_packet();
		}() : run_packet();
		if (pm4_sample) {
			const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
			    std::chrono::steady_clock::now() - pm4_start).count();
			UfcPerf::NotePm4Handler(opcode, static_cast<uint64_t>(ns));
		}
		ProcessWatchdog::SetPhase(ProcessWatchdog::Phase::Process);
		Common::PerfStats::SetPm4Opcode(0);
		EXIT_IF(packet_dw > remaining_dw);
        if(p8_packet){
            const uint32_t skip_begin=std::min(p8_declared,packet_dw);
            const bool conditional=opcode==Pm4::IT_COND_EXEC&&packet_dw>skip_begin;
            DemonsP8Capture::RecordPacketOutcome(p8_packet,execution.m_suspended?"suspended":
                conditional?"conditional_skip":"executed",packet_dw,
                conditional?std::span<const uint32_t>(packet+skip_begin,packet_dw-skip_begin):
                    std::span<const uint32_t>{});
        }
		if (inline_packet && GpuPipeline::Back().Idle()) {
			// What the inline packet wrote is in the next jobs' view. If its handler queued items
			// (indirect draws/dispatches), the record thread publishes after each of them instead.
			PublishWalkView();
		}
		if (execution.m_suspended) {
			GpuPipeline::DrainForFront(GpuPipeline::DrainCause::Suspend);
			buffer_cache.StampPendingWrites();
			return;
		}
		cursor.offset_dw += packet_dw;
		execution.m_made_progress = true;
		if (!execution.m_next_buffer.empty()) {
			ProcessWatchdog::OnIbSwitch();
			// Chains and taken branches reuse the fetcher; only calls retain a return cursor.
			if (execution.m_chain) {
				cursor = {execution.m_next_buffer};
			} else {
				execution.m_buffer_stack.push_back({execution.m_next_buffer});
			}
			execution.m_next_buffer = {};
		}
	}
	GpuPipeline::DrainForFront(GpuPipeline::DrainCause::EndOfStream);
	buffer_cache.StampPendingWrites();
	if (m_fan_on) {
		// Every job of this stream is consumed: no live view is older than the one published now.
		PublishWalkView();
		if (const auto view = WalkFan::Publisher().Current(); view != nullptr) {
			WalkFan::Journal().Trim(view->generation);
		}
	}
}

// KYTY_GPU_FAN: publishes BufferCache's GPU-modified ranges for the walk jobs submitted next.
// Called where the record thread is idle (the front after a drain) or on the record thread.
void CommandProcessor::PublishWalkView() {
	if (m_fan_on) {
		m_renderer.GetBufferCache().PublishWalkView(WalkFan::Publisher());
	}
}

void CommandProcessor::SetIndexType(uint32_t index_type_and_size) {
	m_index_type_and_size = index_type_and_size & 0x3u;
}

void CommandProcessor::SetIndexBaseAddress(uint64_t index_base_addr) {
	m_index_base_addr = index_base_addr;
}

void CommandProcessor::SetIndexBufferSize(uint32_t index_buffer_size) {
	m_index_buffer_size = index_buffer_size;
}

void CommandProcessor::SetDrawIndirectArgsBaseAddress(uint64_t draw_indirect_args_base_addr) {
	m_draw_indirect_args_base_addr = draw_indirect_args_base_addr;
}

void CommandProcessor::SetDispatchIndirectArgsBaseAddress(
    uint64_t dispatch_indirect_args_base_addr) {
	m_dispatch_indirect_args_base_addr = dispatch_indirect_args_base_addr;
}

void CommandProcessor::SetNumInstances(uint32_t num_instances) {
	if (num_instances == 0) {
		num_instances = 1;
	}

	m_num_instances     = num_instances;
	m_pending_instances = {};
}

void CommandProcessor::SetPredication(uint32_t condition, uint32_t op, uint32_t wait_op,
                                      const volatile void* address, uint32_t count_in_dwords) {
	(void)count_in_dwords;
	uint64_t value = 0;

	switch (op) {
		case 0x00:
			m_predicate_skip = false;
			return;
		case 0x01: {
			EXIT_NOT_IMPLEMENTED(address == nullptr);
			// One begin/end pair per DB; bit 63 marks each counter ready.
			constexpr uint64_t ready_bit = 1ull << 63u;
			const auto* results = reinterpret_cast<const volatile uint64_t*>(address);
			for (uint32_t db = 0; db < 16u; db++) {
				const auto begin = results[db * 2u];
				const auto end   = results[db * 2u + 1u];
				if ((begin & end & ready_bit) == 0) {
					if (wait_op == 0) {
						SuspendPm4();
					} else {
						m_predicate_skip = false;
					}
					return;
				}
				value += end - begin;
			}
		} break;
		case 0x03:
			// The wait selector applies only to Z-pass query readiness.
			EXIT_NOT_IMPLEMENTED(address == nullptr);
			value = *reinterpret_cast<const volatile uint64_t*>(address);
			break;
		default: EXIT("unknown predication op: 0x%08" PRIx32 "\n", op);
	}
	switch (condition) {
		case 0x00: m_predicate_skip = (value != 0); break;
		case 0x01: m_predicate_skip = (value == 0); break;
		default: EXIT("unknown predication condition: 0x%08" PRIx32 "\n", condition);
	}
	if (op == 0x03) {
		static std::atomic<uint32_t> log_count {0};
		if (log_count.fetch_add(1) < 128) {
			LOGF("\t bool predication: addr=0x%016" PRIx64 ", value=0x%016" PRIx64
			     ", condition=%" PRIu32 ", skip=%u, wait_op=%" PRIu32 "\n",
			     reinterpret_cast<uint64_t>(address), value, condition,
			     m_predicate_skip ? 1u : 0u, wait_op);
		}
	}
}

void CommandProcessor::DrawIndex(DrawIndexArgs args) {
	args.index_type_and_size = m_index_type_and_size;
	if (args.instance_count == 0) {
		args.instance_count = NumInstances();
	}
	ProcessWatchdog::OnDraw(1, args.index_count, args.instance_count, m_sh_ctx.GetVs().gs_regs.data_addr);
	if (GraphicsRunDebugDumpEnabled() && (args.base_vertex != 0 || args.first_instance != 0)) {
		LOGF("\t draw indexed offsets: base_vertex = %" PRId32 ", first_instance = %" PRIu32 "\n",
		     args.base_vertex, args.first_instance);
	}
	if (m_pipe_on) {
		auto item = MakePipeItem<GpuPipeline::DrawItem>();
		const auto prefetch = [&] {
			const Common::PerfStats::ScopedWait walk(Common::PerfStats::Wait::GpuPipeWalk);
			// KYTY_GPU_FAN: program requests submit walk jobs into the item instead of walking.
			const WalkFan::ScopedList sink(WalkFan::t_walk_sink, m_fan_on ? &item->walks : nullptr);
			return m_renderer.GetRenderExecutor().PrefetchDraw(
			    CurrentBuffer(), true, args.index_count, args.instance_count, item->shaders);
		}();
		if (prefetch != GpuPipeline::Prefetch::Inline) {
			item->prepared = !m_fan_on && prefetch == GpuPipeline::Prefetch::Prepared;
			QueueRecord([this, item, args, fan = m_fan_on, submit_id = m_submit_id](CommandBuffer& buffer) {
				const GpuPipeline::RegisterSnapshotScope registers(item->registers);
				const WalkFan::ScopedList prewalk(WalkFan::t_prewalk, fan ? &item->walks : nullptr);
				GpuPipeline::t_prepared_draw = item->prepared ? &item->shaders : nullptr;
				m_renderer.GetRenderExecutor().DrawIndex(submit_id, buffer, args);
				GpuPipeline::t_prepared_draw = nullptr;
			});
			return;
		}
		GpuPipeline::DrainForFront(GpuPipeline::DrainCause::InlineDraw);
	}
	m_renderer.GetRenderExecutor().DrawIndex(m_submit_id, CurrentBuffer(), args);
}

// KYTY_GPU_PIPELINE: a new queued item with a copy of the live register blocks.
template <typename Item>
std::shared_ptr<Item> CommandProcessor::MakePipeItem() {
	const Common::PerfStats::ScopedWait copy(Common::PerfStats::Wait::GpuPipeCopy);
	static GpuPipeline::RegisterSnapshotCache snapshots; // the GPU thread (front) only
	return std::make_shared<Item>(snapshots.Take(CurrentBuffer()));
}

// KYTY_GPU_PIPELINE: queues a record job for the current item, then lets the record thread stamp
// the writes it acquired and run the idle-submit check, as ProcessPm4 does per packet otherwise.
void CommandProcessor::QueueRecord(Common::UniqueFunction<void, CommandBuffer&>&& record) {
	GpuPipeline::Back().Enqueue([this, record = std::move(record),
        p8_packet=DemonsP8Capture::current_packet]() mutable {
        const DemonsP8Capture::PacketScope p8_scope(p8_packet);
		auto& scheduler = GetScheduler();
		record(scheduler.Current());
		m_renderer.GetBufferCache().StampPendingWrites();
		PublishWalkView();
		const uint32_t kIdleSubmitMinWork = SubmitStats::IdleMinWork();
		if (Config::IdleSubmitEnabled() && scheduler.Active() &&
		    scheduler.GpuStarved(kIdleSubmitMinWork)) {
			Common::PerfStats::Count(Common::PerfStats::Counter::IdleSubmits);
			UfcPerf::NoteIdleSubmit();
			scheduler.Flush();
		}
	});
}

void CommandProcessor::DrawIndexOffset(uint32_t index_offset, uint32_t index_count) {
	uint64_t index_size = 0;
	switch (m_index_type_and_size) {
		case 0: index_size = 2; break;
		case 1: index_size = 4; break;
		case 2: index_size = 1; break;
		default: EXIT("unknown index_type_and_size: %u\n", m_index_type_and_size);
	}

	auto* index_addr = reinterpret_cast<const void*>(
	    m_index_base_addr + static_cast<uint64_t>(index_offset) * index_size);

	DrawIndex({.index_count = index_count, .index_addr = index_addr});
}

static void PatchIndirectDrawOffsets(CommandProcessor& cp, IndirectDrawRegisters registers,
                                     uint32_t vertex_offset, uint32_t instance_offset,
                                     uint32_t first_index, uint32_t draw_index) {
	const auto write = [&](uint32_t location, uint32_t value) {
		if (location == Pm4::SH_NOP) {
			return;
		}
		EXIT_NOT_IMPLEMENTED(location >= Pm4::SH_NUM ||
		                     g_hw_sh_indirect_func[location] == nullptr);
		g_hw_sh_indirect_func[location](cp, location, value);
	};
	write(registers.vertex_offset, vertex_offset);
	write(registers.instance_offset, instance_offset);
	write(registers.index_offset, first_index);
	write(registers.draw_index, draw_index);
}

void CommandProcessor::DrawIndirect(uint32_t data_offset, IndirectDrawRegisters registers,
                                    uint32_t draw_initiator, bool indexed) {
	const auto args_size = indexed ? sizeof(DrawIndexedIndirectArgs) : sizeof(DrawIndirectArgs);
	DrawIndirectMulti(data_offset, 1, nullptr, args_size, registers, draw_initiator, indexed);
}

void CommandProcessor::DrawIndirectMulti(uint32_t data_offset, uint32_t max_count_or_count,
                                         const volatile uint32_t* count_addr,
                                         uint32_t stride_in_bytes, IndirectDrawRegisters registers,
                                         uint32_t draw_initiator, bool indexed) {
	EXIT_NOT_IMPLEMENTED((draw_initiator & ~0x20u) != (indexed ? 0u : 2u));
	EXIT_NOT_IMPLEMENTED(m_draw_indirect_args_base_addr == 0);

	if (Config::GpuIndirectEnabled() &&
	    TryDrawIndirectOnGpu(data_offset, max_count_or_count, count_addr, stride_in_bytes,
	                         registers, indexed)) {
		Common::PerfStats::Count(Common::PerfStats::Counter::IndirectDrawsGpu);
		return;
	}
	Common::PerfStats::Count(Common::PerfStats::Counter::IndirectDrawsCpu);
	PipelineProbe::OnDrain(PipelineProbe::Drain::IndirectCpu);
	m_pending_instances = {};

	uint32_t draw_count = max_count_or_count;
	if (count_addr != nullptr) {
		draw_count = DemonsCausalMatrix::Mode()==DemonsCausalMatrix::CpCoherent ?
		    DemonsMatrixCpRead::Read<uint32_t>(m_renderer,reinterpret_cast<uint64_t>(count_addr)) :
            LibKernel::Memory::ReadAstroIndirectWord(count_addr,"draw_count");
		if (draw_count > max_count_or_count) {
			draw_count = max_count_or_count;
		}
	}

	// --gpu-indirect 2 learns which records tend to draw nothing (IndirectDrawFixup::LikelyEmpty).
	bool       empty  = true;
	const auto record = m_draw_indirect_args_base_addr + data_offset;
	const auto note   = [&] {
		if (Config::GpuIndirectPredictsEmpty()) {
			m_renderer.GetRenderExecutor().NoteIndirectDrawCpuResult(record, empty);
		}
	};
	ProcessWatchdog::OnDraw(4, draw_count, max_count_or_count, 0);
	if (draw_count == 0) {
		note();
		return;
	}

	const auto args_size = indexed ? sizeof(DrawIndexedIndirectArgs) : sizeof(DrawIndirectArgs);
	EXIT_NOT_IMPLEMENTED(stride_in_bytes < args_size);
	if (registers.draw_index != Pm4::SH_NOP) {
		static std::atomic_uint32_t count {0};
		const auto n = count.fetch_add(1, std::memory_order_relaxed) + 1;
		if (n <= 8 || n % 512 == 0) LOGF(
		    "[INDIRECT_SUBDRAW_SGPR] count=%u frame=%u reg=0x%x draws=%u indexed=%d\n",
		    n, m_renderer.GetGpu().GetFrameNum(), registers.draw_index, draw_count, indexed);
	}

	uint64_t index_size = 0;
	if (indexed) {
		switch (m_index_type_and_size) {
			case 0: index_size = 2; break;
			case 1: index_size = 4; break;
			case 2: index_size = 1; break;
			default: EXIT("unknown index_type_and_size: %u\n", m_index_type_and_size);
		}
	}

	DemonsIndirectWitness::Target ds_target{};
	BufferCache::IndirectWitnessReadback ds_readback,ds_pre_readback;
	bool ds_capture_serial=!m_pipe_on&&!m_fan_on&&GuestGpu::IsGpuThread();
	bool ds_selected=false;
	bool ds_capture=false;
	const auto ds_frame=m_renderer.GetGpu().GetFrameNum();
	static std::atomic_uint32_t ds_selected_batches{0};
	static std::mutex ds_selected_mutex;
	const auto ds_write_selected=[&](const nlohmann::json& event){
		std::scoped_lock lock(ds_selected_mutex);
		std::ofstream file(DemonsP8Capture::Folder()/"cp-ordered-batches.jsonl",std::ios::app);
		if(file){file<<event.dump()<<'\n';file.flush();}
	};
	const auto ds_own_front=[&]{
		// Indirect packets already drain at entry. Each child may queue a
		// draw on the record thread; reacquire its ownership before the
		// next original CP load and before the final collection.
		if(m_pipe_on){
			GpuPipeline::DrainForFront(GpuPipeline::DrainCause::Other);
			m_renderer.GetBufferCache().StampPendingWrites();
		}
		return DemonsIndirectWitnessPolicy::FrontReferenceReady(
			GuestGpu::IsGpuThread(),GpuPipeline::OnBack(),m_pipe_on,
			!m_pipe_on||GpuPipeline::Back().Idle());
	};
	nlohmann::json ds_batch;
	if(DemonsIndirectWitness::Enabled()){
		const auto& depth=m_ctx.GetDepthRenderTarget();
		const auto zr=Kernel::AddressFold::Fold(depth.z_read_base_addr);
		const auto zw=Kernel::AddressFold::Fold(depth.z_write_base_addr);
		nlohmann::json targets=nlohmann::json::array();
		bool relevant=zr==DemonsDominantGeometry::DepthAddress||zw==DemonsDominantGeometry::DepthAddress;
		for(uint32_t slot=0;slot<RENDER_COLOR_ATTACHMENTS_MAX;++slot){
			const auto address=Kernel::AddressFold::Fold(m_ctx.GetRenderTarget(slot).base.addr);
			relevant|=address==DemonsQueueProbe::GBufferAddress||
			    address==DemonsP8CapturePolicy::HdrOwner;targets.push_back(address);
		}
		const bool selected_cycle=DemonsP8Capture::EvidenceFrame(ds_frame);
		const bool selected_shape=DemonsIndirectWitnessPolicy::SelectedBatch(
		    selected_cycle,relevant,indexed,draw_count,stride_in_bytes,m_index_type_and_size,count_addr!=nullptr);
		if(selected_shape){
			const auto ordinal=ds_selected_batches.fetch_add(1,std::memory_order_relaxed);
			ds_selected=ordinal<DemonsIndirectWitnessPolicy::SelectedBatchLimit;
			if(ordinal==DemonsIndirectWitnessPolicy::SelectedBatchLimit)
				ds_write_selected({{"kind","cp_ordered_omission"},{"frame",ds_frame},{"reason","batch_budget"}});
		}else if(selected_cycle&&relevant&&indexed){
			ds_write_selected({{"kind","cp_ordered_omission"},{"frame",ds_frame},{"submit",m_submit_id},
			    {"args_guest",Kernel::AddressFold::Fold(record)},{"count",draw_count},
			    {"stride",stride_in_bytes},{"index_type",m_index_type_and_size},
			    {"count_from_memory",count_addr!=nullptr},{"reason","outside_three_record_staging_scope"}});
		}
		// Keep old endpoints as historical evidence, but never allow them
		// to exclude a live address in the selected cycle.
		if(!selected_cycle&&count_addr==nullptr&&DemonsIndirectWitnessPolicy::Shape(indexed,draw_count,stride_in_bytes,
		    m_index_type_and_size,m_index_buffer_size,relevant))ds_target=DemonsIndirectWitness::Watch(Kernel::AddressFold::Fold(record));
		if(ds_selected){
			ds_target.address=Kernel::AddressFold::Fold(record);
			ds_target.bytes=uint64_t{draw_count-1}*stride_in_bytes+20;
			ds_readback.barrier.required=draw_count;
			ds_pre_readback.barrier.required=draw_count;
			ds_capture_serial=ds_own_front();
			if(ds_capture_serial&&DemonsIndirectWitnessPolicy::Shape(indexed,draw_count,stride_in_bytes,
			    m_index_type_and_size,m_index_buffer_size,relevant)){
				DemonsIndirectWitness::ArmSelectedProducers();
				const auto live=DemonsIndirectWitness::SelectedProducerTarget(ds_target.address);
				ds_target.stream_id=live.stream_id;
			}
		}
		ds_capture=ds_selected||ds_target.stream_id!=0;
		if(ds_capture){
			if(ds_target.stream_id)DemonsIndirectWitness::BeginBatch(ds_target.stream_id);
			const auto& fallback=DemonsIndirectWitness::last_fallback;
			const bool fallback_matches=fallback.address==record&&fallback.submit==m_submit_id;
			ds_batch={{"args_guest",ds_target.address},{"count",draw_count},{"stride",stride_in_bytes},
			    {"index_base",m_index_base_addr},{"index_limit",m_index_buffer_size},{"index_type",m_index_type_and_size},
			    {"index_element_bytes",index_size},{"frame",m_renderer.GetGpu().GetFrameNum()},{"submit",m_submit_id},
			    {"tick",GetScheduler().CurrentTick()},{"parent_command",fallback_matches?fallback.command:0},
			    {"fallback_reason",fallback_matches?fallback.reason:"not_observed_in_renderer"},
			    {"stream_id",ds_target.stream_id},{"depth_read",zr},{"depth_write",zw},{"targets",targets},
			    {"pipeline_on",m_pipe_on},{"fan_on",m_fan_on},{"native_state_supported",ds_capture_serial},
			    {"records",nlohmann::json::array()},{"cpu_store_coverage","observed hooks and fault candidates; not universal"}};
			if(ds_selected){
				ds_batch["selected_p8"]=true;
				ds_batch["mutation_epoch_tracked"]=false;
				ds_batch["pre_read_reference_required"]=true;
				ds_batch["scope"]="ordered local CP read versus native/backing reference, not a guest producer certificate";
			}
		}
	}

	// Do not split a batch with a GPU-written count or unknown dynamic CPU-visible
	// SGPR results. The measured instance-only case requires an exact per-child read.
	static const bool ds038_perf = [] {
		const char* v = std::getenv("KYTY_DS_PERF");
		return v && v[0]=='1' && v[1]=='\0';
	}();
	const bool ds038 = ds038_perf && Common::PerfStats::CurrentPm4Opcode()==0x38u &&
	    !ds_capture && DemonsCausalMatrix::Mode()==DemonsCausalMatrix::Control;
	const bool ds038_instance_shape = ds038 && !m_pipe_on && !m_fan_on &&
	    Demons038::ObservedInstanceShape(indexed,count_addr==nullptr,draw_count,stride_in_bytes,
	        m_index_buffer_size,m_index_type_and_size,registers.vertex_offset,
	        registers.instance_offset,registers.index_offset,registers.draw_index);
	const bool split = ds038 && Config::GpuIndirectEnabled() && !Config::GpuIndirectPredictsEmpty() &&
	    Demons038::SplitEligible(!m_pipe_on && !m_fan_on && !GpuPipeline::Enabled() &&
	        GpuPipeline::BackIfCreated()==nullptr, indexed, count_addr==nullptr, draw_count,
	        stride_in_bytes, data_offset, (registers.vertex_offset==Pm4::SH_NOP &&
	        registers.instance_offset==Pm4::SH_NOP && registers.index_offset==Pm4::SH_NOP) ||
	        ds038_instance_shape,
	        registers.draw_index==Pm4::SH_NOP ||
	        (registers.draw_index>=Pm4::SPI_SHADER_USER_DATA_GS_0 &&
	         registers.draw_index<=Pm4::SPI_SHADER_USER_DATA_GS_31),
	        GetUserDataMarker()==HW::UserSgprType::Unknown) &&
	    record>=m_draw_indirect_args_base_addr &&
	    uint64_t{draw_count}*stride_in_bytes<=UINT64_MAX-record;
	if (ds038) {
		static std::atomic<uint64_t> packets{0};
		const auto n=packets.fetch_add(1,std::memory_order_relaxed)+1;
		if(n<=16 || (n&255u)==0) Log::WriteToConsoleAndLog(fmt::format(
		    "[DS_038_PACKET] n={} submit={} address=0x{:x} count={} stride={} count_from_gpu={} capacity={} vertex_reg=0x{:x} instance_reg=0x{:x} first_reg=0x{:x} subdraw_reg=0x{:x} split={} index_type={} instance_shape={}\n",
		    n,m_submit_id,record,draw_count,stride_in_bytes,
		    unsigned(count_addr!=nullptr),m_index_buffer_size,registers.vertex_offset,registers.instance_offset,
		    registers.index_offset,registers.draw_index,unsigned(split),
		    m_index_type_and_size,unsigned(ds038_instance_shape)));
	}
	for (uint32_t i = 0; i < draw_count; i++) {
		const auto args_addr = m_draw_indirect_args_base_addr + data_offset +
		                       static_cast<uint64_t>(i) * stride_in_bytes;
		// Most sampled children were already CPU-clean. Check the cheap dirty
		// count first; a missing exact instance certificate must not trigger
		// two native ownership probes before the original CPU read.
		static thread_local ::Common::PerformanceAdmission::InstanceProbe ds038_probe;
		const bool probe = split && (!ds038_instance_shape || ds038_probe.Attempt());
		const bool child_dirty = probe && m_renderer.GetBufferCache().HasGpuDirtyBytes(args_addr+4,4);
		uint32_t instance_value=0;
		const bool instance_proven = ds038_instance_shape && child_dirty &&
		    LibKernel::Memory::TryReadDs038IndirectBacking(args_addr+16,&instance_value,
		        sizeof(instance_value),"first_instance");
		const bool child_preserved = child_dirty && (!ds038_instance_shape || instance_proven) &&
		    m_renderer.GetBufferCache().CanPreserveDeferredBuffer(args_addr,20);
		const bool child_priority = child_preserved && GetScheduler().HasOutstandingPriorityBackingWrite(args_addr,20);
		const bool child_admitted = Demons038::ChildMayUseGpu(child_preserved,child_dirty,
		    child_priority,ds038_instance_shape,instance_proven);
		if (probe && !child_admitted) {
			if(ds038_instance_shape)ds038_probe.Result(false);
			static std::atomic<uint64_t> refused{0};
			const auto n=refused.fetch_add(1,std::memory_order_relaxed)+1;
			if(n<=16 || (n&255u)==0) Log::WriteToConsoleAndLog(fmt::format(
			    "[DS_038_CHILD_FALLBACK] n={} submit={} address=0x{:x} preserved={} dirty={} priority={} instance_required={} instance_proven={} ownership_checked={}\n",
			    n,m_submit_id,args_addr,unsigned(child_preserved),unsigned(child_dirty),unsigned(child_priority),
			    unsigned(ds038_instance_shape),unsigned(instance_proven),
			    unsigned(child_dirty && (!ds038_instance_shape || instance_proven))));
		}
		if (child_admitted) {
			// Preserve the exact CPU-visible first-instance SGPR in the measured
			// case; otherwise only the static subdraw register can be written.
			if (!ds038_instance_shape)
				PatchIndirectDrawOffsets(*this,registers,0,0,0,i);
			auto child_regs=registers;
			child_regs.draw_index=Pm4::SH_NOP;
			if(TryDrawIndirectOnGpu(data_offset+i*stride_in_bytes,1,nullptr,stride_in_bytes,
			                         child_regs,true,true,ds038_instance_shape?&instance_value:nullptr)) {
				if(ds038_instance_shape)ds038_probe.Result(true);
				Common::PerfStats::Count(Common::PerfStats::Counter::IndirectDrawsGpu);
				static std::atomic<uint64_t> children{0};
				const auto n=children.fetch_add(1,std::memory_order_relaxed)+1;
				if(n<=16 || (n&255u)==0) Log::WriteToConsoleAndLog(fmt::format(
				    "[DS_038_GPU_CHILD] n={} submit={} address=0x{:x} subdraw={}\n",
				    n,m_submit_id,args_addr,i));
				continue;
			}
			if(ds038_instance_shape)ds038_probe.Result(false);
		}
		// A CPU child supersedes an earlier GPU child's pending NUM_INSTANCES.
		// The original CPU path sets it below from the authoritative record.
		m_pending_instances={};

		if (!indexed) {
			DrawIndirectArgs coherent{};
			auto* args = reinterpret_cast<const DrawIndirectArgs*>(args_addr);
			if (DemonsCausalMatrix::Mode()==DemonsCausalMatrix::CpCoherent) {
			    coherent=DemonsMatrixCpRead::Read<DrawIndirectArgs>(m_renderer,args_addr); args=&coherent;
			} else if(LibKernel::Memory::TryReadAstroIndirectBacking(args_addr,&coherent,sizeof(coherent),"draw_args")) {
			    args=&coherent;
			}
			PatchIndirectDrawOffsets(*this, registers, args->start_vertex_location,
			                         args->start_instance_location, 0, i);
			m_num_instances = args->instance_count;
			empty &= args->vertex_count_per_instance == 0 || args->instance_count == 0;
			DrawIndexAuto({.vertex_count   = args->vertex_count_per_instance,
			               .instance_count = args->instance_count,
			               .first_vertex   = args->start_vertex_location,
			               .first_instance = args->start_instance_location,
			               .offset_source  = DrawOffsetSource::IndirectArgs});
			continue;
		}

		if(ds_selected&&i!=0)ds_capture_serial=ds_own_front();
		DrawIndexedIndirectArgs coherent{};
		auto* args = reinterpret_cast<const DrawIndexedIndirectArgs*>(args_addr);
		if (DemonsCausalMatrix::Mode()==DemonsCausalMatrix::CpCoherent) {
		    coherent=DemonsMatrixCpRead::Read<DrawIndexedIndirectArgs>(m_renderer,args_addr); args=&coherent;
		} else if((ds038_instance_shape &&
		    LibKernel::Memory::TryReadDs038IndirectBacking(args_addr,&coherent,sizeof(coherent),"indexed_args")) ||
		    LibKernel::Memory::TryReadAstroIndirectBacking(args_addr,&coherent,sizeof(coherent),"indexed_args")) {
		    args=&coherent;
		}
		DemonsIndirectWitnessPolicy::Uses ds_uses;
		nlohmann::json ds_record;
		if(ds_capture){
			ds_record={{"child",i},{"address",Kernel::AddressFold::Fold(args_addr)},{"bytes",20},
			    {"observation_seq_before",DemonsIndirectWitness::order.load(std::memory_order_acquire)},
			    {"mutation_epoch_before",DemonsIndirectWitness::Epoch(ds_target.stream_id)},
			    {"state_before",ds_capture_serial?m_renderer.GetBufferCache().IndirectWitnessState(args_addr,20):
			        nlohmann::json{{"valid",false},{"failure","pipeline_or_front_thread_unsupported"}}}};
			if(ds_selected){
				// Freeze the pre-publication native owner in command order. No
				// Finish, upload or backing publication is initiated by this copy.
				auto pre=ds_capture_serial?m_renderer.GetBufferCache().QueueIndirectWitnessReference(
				    args_addr,20,ds_pre_readback,i):
				    nlohmann::json{{"ok",false},{"failure","pipeline_or_front_thread_unsupported"}};
				pre.erase("mutation_epoch_at_copy");
				pre["queued_before_consumption"]=true;
				ds_record["reference_before_read"]=std::move(pre);
			}
		}
		const auto load=[&](const uint32_t& value,uint8_t field,uint8_t phase){
			return ds_capture?ds_uses.Add(field,phase,value):value;
		};
		{
			static std::atomic<uint32_t> log_count {0};
			const auto n = log_count.fetch_add(1, std::memory_order_relaxed);
			if (n < 16 || n % 512 == 0) {
				LOGF("DrawIndexIndirect (CPU args) #%u: record %u/%u stride=%u indices=%u "
				     "instances=%u first_index=%u base_vertex=%d first_instance=%u "
				     "INDEX_BUFFER_SIZE=%u index_type=%u\n",
				     n, i, draw_count, stride_in_bytes, load(args->index_count_per_instance,0,0),
				     load(args->instance_count,1,0), load(args->start_index_location,2,0),
				     static_cast<int32_t>(load(args->base_vertex_location,3,0)),
				     load(args->start_instance_location,4,0), m_index_buffer_size, m_index_type_and_size);
			}
		}
		PatchIndirectDrawOffsets(*this, registers, load(args->base_vertex_location,3,1),
		                         load(args->start_instance_location,4,1), load(args->start_index_location,2,1), i);

		auto* index_addr = reinterpret_cast<const void*>(
		    m_index_base_addr + static_cast<uint64_t>(load(args->start_index_location,2,2)) * index_size);

		const uint32_t index_count =
		    (m_index_buffer_size != 0
		         ? std::min(load(args->index_count_per_instance,0,3), m_index_buffer_size)
		         : load(args->index_count_per_instance,0,3));
		if (GraphicsRunDebugDumpEnabled() && index_count != load(args->index_count_per_instance,0,0)) {
			static std::atomic<uint32_t> log_count {0};
			if (log_count.fetch_add(1, std::memory_order_relaxed) < 64) {
				LOGF("\t DrawIndexIndirectMulti: clamped index_count from %" PRIu32 " to %" PRIu32
				     " using INDEX_BUFFER_SIZE\n",
				     load(args->index_count_per_instance,0,0), index_count);
			}
		}

		m_num_instances = load(args->instance_count,1,4);
		empty &= index_count == 0 || load(args->instance_count,1,5) == 0;
		const DrawIndexArgs emitted{.index_count    = index_count,
		           .index_addr     = index_addr,
		           .instance_count = load(args->instance_count,1,6),
		           .base_vertex    = static_cast<int32_t>(load(args->base_vertex_location,3,6)),
		           .first_instance = load(args->start_instance_location,4,6),
		           .offset_source  = DrawOffsetSource::IndirectArgs};
		if(ds_capture){
			// All original guest loads feeding this child have completed. The
			// diagnostic never replaces them, and repeated accesses remain in uses.
			ds_record["consumed_words"]=ds_uses.words;ds_record["uses"]=DemonsIndirectWitness::UsesJson(ds_uses);
			ds_record["uses_complete"]=ds_uses.Complete();
			ds_record["emitted"]={{"index_count",emitted.index_count},{"instance_count",emitted.instance_count},
			    {"first_index",ds_uses.words[2]},{"base_vertex",emitted.base_vertex},{"first_instance",emitted.first_instance},
			    {"index_addr",reinterpret_cast<uint64_t>(emitted.index_addr)}};
			ds_record["front_reference_ready"]=ds_capture_serial;
			ds_record["mutation_epoch_after"]=DemonsIndirectWitness::Epoch(ds_target.stream_id);
			ds_record["observation_seq_consumed"]=DemonsIndirectWitness::order.load(std::memory_order_acquire);
			ds_record["state_after"]=ds_capture_serial?m_renderer.GetBufferCache().IndirectWitnessState(args_addr,20):
			    nlohmann::json{{"valid",false},{"failure","pipeline_or_front_thread_unsupported"}};
			auto reference=ds_capture_serial?m_renderer.GetBufferCache().QueueIndirectWitnessReference(args_addr,20,ds_readback,i):
			    nlohmann::json{{"ok",false},{"failure","pipeline_or_front_thread_unsupported"}};
			reference["queued_after_consumption"]=true;reference["before_next_child"]=true;
			ds_record["backing_after"]=reference.value("backing",nlohmann::json::object());
			ds_record["state_reference_after"]=reference.value("state_at_copy",ds_record["state_after"]);
			// Slot epochs belong to the historical pins, not this independent
			// selected-cycle observation. Do not mix their identities.
			if(ds_selected)reference.erase("mutation_epoch_at_copy");
			ds_record["mutation_epoch_reference_after"]=reference.value("mutation_epoch_at_copy",ds_record["mutation_epoch_after"]);
			ds_record["observation_seq_reference"]=reference.value("observation_seq_at_copy",ds_record["observation_seq_consumed"]);
			ds_record["reference"]=std::move(reference);
			ds_batch["records"].push_back(std::move(ds_record));
		}
		DrawIndex(emitted);
	}
	note();
	if(ds_capture){
		// No diagnostic GPU wait until every original child has consumed
		// its arguments; queued copies are frozen in command order.
		if(ds_selected)ds_capture_serial=ds_own_front();
		if(ds_capture_serial){
			m_renderer.GetBufferCache().CollectIndirectWitnessReferences(ds_readback,ds_batch["records"]);
			// Even the pre-read staging owner is collected only after all
			// original child reads. The post-read barrier proves that point.
			if(ds_selected&&ds_readback.barrier.Ready())
				m_renderer.GetBufferCache().CollectIndirectWitnessReferences(ds_pre_readback,ds_batch["records"],"reference_before_read");
		}
		if(ds_selected){
			ds_batch["kind"]="cp_batch";
			ds_batch["schema"]=1;
			ds_batch["seq"]=DemonsIndirectWitness::order.fetch_add(1,std::memory_order_acq_rel)+1;
			ds_batch["collection_front_ready"]=ds_capture_serial;
			ds_write_selected(ds_batch);
			if(ds_target.stream_id)DemonsIndirectWitness::SaveBatch(std::move(ds_batch));
		}else DemonsIndirectWitness::SaveBatch(std::move(ds_batch));
	}
}

void CommandProcessor::DispatchDirect(uint32_t thread_group_x, uint32_t thread_group_y,
                                      uint32_t thread_group_z, uint32_t mode) {
	m_sh_ctx.SetCsWaveSize(Pm4::ComputeWaveSize(mode));
	ProcessWatchdog::OnDraw(3, thread_group_x * thread_group_y * thread_group_z, 1,
	                        m_sh_ctx.GetCs().cs_regs.data_addr);

	uint32_t frame_num = 0;

	{
		frame_num = m_renderer.GetGpu().GetFrameNum();
		if (GraphicsRunDebugDumpEnabled()) {
			static std::atomic<uint32_t> log_count {0};
			if (log_count.fetch_add(1, std::memory_order_relaxed) < 1024) {
				const auto& cs = m_sh_ctx.GetCs().cs_regs;
				const auto& oa = m_ucfg.GetGdsOaCounter(m_ucfg.GetGdsOaState().GetIndex());
				LOGF("QueuePoint DispatchDirect: frame=%u submit=%" PRIu64
				     " groups=%ux%ux%u local=%ux%ux%u mode=0x%08" PRIx32 " wave=%u cs=0x%016" PRIx64
				     " oa_index=%u oa_enabled=%s oa_addr=0x%04" PRIx32 " oa_space=0x%08" PRIx32
				     "\n",
				     frame_num, m_submit_id, thread_group_x, thread_group_y, thread_group_z,
				     std::max(cs.num_thread_x, 1u), std::max(cs.num_thread_y, 1u),
				     std::max(cs.num_thread_z, 1u), mode, static_cast<uint32_t>(cs.wave_size),
				     cs.data_addr, m_ucfg.GetGdsOaState().GetIndex(),
				     oa.IsCounterEnabled() ? "true" : "false", oa.GetAddressBytes(),
				     oa.GetSpaceAvailable());
			}
		}

		const bool async_compute = IsAsyncComputeQueue();
		if (m_pipe_on) {
			auto item = MakePipeItem<GpuPipeline::DispatchItem>();
			const auto prefetch = [&] {
				const Common::PerfStats::ScopedWait walk(Common::PerfStats::Wait::GpuPipeWalk);
				const WalkFan::ScopedList sink(WalkFan::t_walk_sink, m_fan_on ? &item->walks : nullptr);
				return m_renderer.GetRenderExecutor().PrefetchDispatchDirect(
				    CurrentBuffer(), thread_group_x, thread_group_y, thread_group_z, mode,
				    async_compute, item->compute);
			}();
			item->prepared = !m_fan_on && prefetch == GpuPipeline::Prefetch::Prepared;
			QueueRecord([this, item, thread_group_x, thread_group_y, thread_group_z, mode,
			             async_compute, fan = m_fan_on, submit_id = m_submit_id](CommandBuffer& buffer) {
				const GpuPipeline::RegisterSnapshotScope registers(item->registers);
				const WalkFan::ScopedList prewalk(WalkFan::t_prewalk, fan ? &item->walks : nullptr);
				GpuPipeline::t_prepared_compute = item->prepared ? &item->compute : nullptr;
				m_renderer.GetRenderExecutor().DispatchDirect(submit_id, buffer, thread_group_x,
				                                              thread_group_y, thread_group_z, mode,
				                                              async_compute);
				GpuPipeline::t_prepared_compute = nullptr;
			});
			return;
		}
		m_renderer.GetRenderExecutor().DispatchDirect(m_submit_id, CurrentBuffer(), thread_group_x,
		                                              thread_group_y, thread_group_z, mode, async_compute);
	}
}

void CommandProcessor::DispatchIndirect(uint64_t args_addr, uint32_t mode) {
	EXIT_NOT_IMPLEMENTED(args_addr == 0 || (args_addr & 3u) != 0);
	m_sh_ctx.SetCsWaveSize(Pm4::ComputeWaveSize(mode));
	m_renderer.GetRenderExecutor().DispatchIndirect(m_submit_id, CurrentBuffer(), args_addr, mode,
	                                                IsAsyncComputeQueue());
}

void CommandProcessor::DrawIndexAuto(DrawAutoArgs args) {
	if (args.instance_count == 0) {
		args.instance_count = NumInstances();
	}
	ProcessWatchdog::OnDraw(2, args.vertex_count, args.instance_count, m_sh_ctx.GetVs().gs_regs.data_addr);
	if (m_pipe_on) {
		auto item = MakePipeItem<GpuPipeline::DrawItem>();
		const auto prefetch = [&] {
			const Common::PerfStats::ScopedWait walk(Common::PerfStats::Wait::GpuPipeWalk);
			const WalkFan::ScopedList sink(WalkFan::t_walk_sink, m_fan_on ? &item->walks : nullptr);
			return m_renderer.GetRenderExecutor().PrefetchDraw(
			    CurrentBuffer(), false, args.vertex_count, args.instance_count, item->shaders);
		}();
		if (prefetch != GpuPipeline::Prefetch::Inline) {
			item->prepared = !m_fan_on && prefetch == GpuPipeline::Prefetch::Prepared;
			QueueRecord([this, item, args, fan = m_fan_on, submit_id = m_submit_id](CommandBuffer& buffer) {
				const GpuPipeline::RegisterSnapshotScope registers(item->registers);
				const WalkFan::ScopedList prewalk(WalkFan::t_prewalk, fan ? &item->walks : nullptr);
				GpuPipeline::t_prepared_draw = item->prepared ? &item->shaders : nullptr;
				m_renderer.GetRenderExecutor().DrawAuto(submit_id, buffer, args);
				GpuPipeline::t_prepared_draw = nullptr;
			});
			return;
		}
		GpuPipeline::DrainForFront(GpuPipeline::DrainCause::InlineDraw);
	}
	m_renderer.GetRenderExecutor().DrawAuto(m_submit_id, CurrentBuffer(), args);
}

void CommandProcessor::WaitFlipDone(uint32_t video_out_handle, uint32_t display_buffer_index) {
	const Common::PerfStats::ScopedWait wait_timing(Common::PerfStats::Wait::GpuFlipDone);
	BufferFlush();

	m_renderer.GetVideoOut().WaitFlipDone(static_cast<int>(video_out_handle),
	                                      static_cast<int>(display_buffer_index));
}

template <typename T>
void CommandProcessor::WriteAtEndOfPipe(uint32_t cache_policy, uint32_t event_write_dest,
                                        uint32_t eop_event_type, uint32_t cache_action,
                                        uint32_t event_index, uint32_t event_write_source,
                                        void* dst_gpu_addr, T value, uint32_t interrupt_selector,
                                        uint32_t interrupt_context_id) {
	static_assert(sizeof(T) == sizeof(uint32_t) || sizeof(T) == sizeof(uint64_t));

	auto& command = CurrentBuffer();

	if (GraphicsRunDebugDumpEnabled()) {
		const auto bits      = static_cast<unsigned>(sizeof(T) * 8u);
		const auto log_width = static_cast<int>(sizeof(T) * 2u);

		LOGF("CommandProcessor::WriteAtEndOfPipe%u()\n"
		     "\t cache_policy        = 0x%08" PRIx32 "\n"
		     "\t event_write_dest    = 0x%08" PRIx32 "\n"
		     "\t eop_event_type      = 0x%08" PRIx32 "\n"
		     "\t cache_action        = 0x%08" PRIx32 "\n"
		     "\t event_index         = 0x%08" PRIx32 "\n"
		     "\t event_write_source  = 0x%08" PRIx32 "\n"
		     "\t interrupt_selector  = 0x%08" PRIx32 "\n"
		     "\t interrupt_context   = 0x%08" PRIx32 "\n"
		     "\t dst_gpu_addr        = 0x%016" PRIx64 "\n"
		     "\t value               = 0x%0*" PRIx64 "\n",
		     bits, cache_policy, event_write_dest, eop_event_type, cache_action, event_index,
		     event_write_source, interrupt_selector, interrupt_context_id,
		     reinterpret_cast<uint64_t>(dst_gpu_addr), log_width, static_cast<uint64_t>(value));
	}

	EXIT_NOT_IMPLEMENTED(cache_policy != 0x00000000);
	EXIT_NOT_IMPLEMENTED(event_write_dest != 0x00000000);

	bool with_interrupt = false;
	switch (interrupt_selector) {
		case 0x00:
		case 0x03: with_interrupt = false; break;
		case 0x01:
			if (!IsAsyncComputeQueue()) {
				TriggerEopEventAtEndOfPipe(interrupt_context_id);
				return;
			}
			with_interrupt = true;
			break;
		case 0x02: with_interrupt = true; break;
		default: EXIT("unknown interrupt_selector\n");
	}

	auto write32 = [&] {
		auto* dst  = static_cast<uint32_t*>(dst_gpu_addr);
		auto  data = static_cast<uint32_t>(value);
		EXIT_IF(dst == nullptr);
		(void)command.Handle();
		if(!m_renderer.GetBufferCache().TryOverwriteCompletedPm4Label(
		       reinterpret_cast<uint64_t>(dst),&data,sizeof(data)))
			std::memcpy(dst, &data, sizeof(data));

		if (with_interrupt) {
			TriggerEopEventAtEndOfPipe(interrupt_context_id);
		}
	};

	switch (event_write_source) {
		case 0x01:
			if constexpr (sizeof(T) == sizeof(uint32_t)) {
				if (eop_event_type == 0x2f && cache_action == 0x00 && event_index == 0x06) {
					auto* dst = static_cast<uint32_t*>(dst_gpu_addr);
					SynchronizeGpu();
					Sync::ReadGds(*m_renderer.GetBufferCache().GetGdsBuffer(), dst, value & 0xffffu,
					              value >> 16u);
					if (with_interrupt) {
						m_renderer.TriggerInterrupt(m_interrupt_event_id, interrupt_context_id);
					}
					return;
				}
			} else if (eop_event_type == 0x04 && cache_action == 0x00 && event_index == 0x05) {
				write32();
				return;
			}
			break;
		case 0x02:
		case 0x04:
			if constexpr (sizeof(T) == sizeof(uint32_t)) {
				if (event_write_source == 0x02 && eop_event_type == 0x2f && event_index == 0x06) {
					switch (cache_action) {
						case 0x00:
						case 0x38: write32(); return;
						default: break;
					}
				}
			} else {
				if (event_write_source == 0x04) {
					value = Sync::ReadReferenceClock();
				}
				auto write64 = [&] {
					auto* dst = static_cast<uint64_t*>(dst_gpu_addr);
					EXIT_IF(dst == nullptr);
					(void)command.Handle();
					if(!m_renderer.GetBufferCache().TryOverwriteCompletedPm4Label(
					       reinterpret_cast<uint64_t>(dst),&value,sizeof(value)))
						std::memcpy(dst, &value, sizeof(value));

					if (with_interrupt) {
						TriggerEopEventAtEndOfPipe(interrupt_context_id);
					}
				};

				switch (cache_action) {
					case 0x00:
						switch (eop_event_type) {
							case 0x04:
								if (event_index == 0x05) {
									write64();
									return;
								}
								break;
							case 0x14:
							case 0x28:
							case 0x2f:
								if (event_index == 0x00) {
									write64();
									return;
								}
								break;
							case 0x2b:
							case 0x2d:
							case 0x30:
								if (event_index == 0x00 && !with_interrupt) {
									write64();
									return;
								}
								break;
							default: break;
						}
						break;
					case 0x38:
						switch (eop_event_type) {
							case 0x04:
							case 0x14:
							case 0x28:
								if (((eop_event_type == 0x04 || eop_event_type == 0x28) &&
								     event_index == 0x05) ||
								    (event_index == 0x00)) {
									write64();
									return;
								}
								break;
							case 0x2b:
							case 0x2d:
								if (event_index == 0x00 && !with_interrupt) {
									write64();
									return;
								}
								break;
							case 0x2f:
								if (event_index == 0x06 && !with_interrupt) {
									write64();
									return;
								}
								break;
							default: break;
						}
						break;
					case 0x3b:
						if (eop_event_type == 0x04 && event_index == 0x05 && with_interrupt) {
							write64();
							return;
						}
						break;
					default: break;
				}
			}
			break;
		default: break;
	}

	EXIT("unknown event type\n");
}

void CommandProcessor::WriteAtEndOfPipe32(uint32_t cache_policy, uint32_t event_write_dest,
                                          uint32_t eop_event_type, uint32_t cache_action,
                                          uint32_t event_index, uint32_t event_write_source,
                                          void* dst_gpu_addr, uint32_t value,
                                          uint32_t interrupt_selector,
                                          uint32_t interrupt_context_id) {
	WriteAtEndOfPipe(cache_policy, event_write_dest, eop_event_type, cache_action, event_index,
	                 event_write_source, dst_gpu_addr, value, interrupt_selector,
	                 interrupt_context_id);
}

void CommandProcessor::WriteAtEndOfPipe64(uint32_t cache_policy, uint32_t event_write_dest,
                                          uint32_t eop_event_type, uint32_t cache_action,
                                          uint32_t event_index, uint32_t event_write_source,
                                          void* dst_gpu_addr, uint64_t value,
                                          uint32_t interrupt_selector,
                                          uint32_t interrupt_context_id) {
	WriteAtEndOfPipe(cache_policy, event_write_dest, eop_event_type, cache_action, event_index,
	                 event_write_source, dst_gpu_addr, value, interrupt_selector,
	                 interrupt_context_id);
}

void CommandProcessor::TriggerEopEventAtEndOfPipe(uint32_t interrupt_context_id) {
	(void)CurrentBuffer().Handle();
	GetScheduler().DeferPriorityNotification(
	    [&renderer = m_renderer, event_id = m_interrupt_event_id, interrupt_context_id] {
		    renderer.TriggerInterrupt(event_id, interrupt_context_id);
	    });
}

void CommandProcessor::TriggerEvent(uint32_t event_type, uint32_t event_index,
                                    uint64_t event_address) {
	if (GraphicsRunDebugDumpEnabled()) {
		LOGF("CommandProcessor::TriggerEvent()\n"
		     "\t event_type  = 0x%08" PRIx32 "\n"
		     "\t event_index = 0x%08" PRIx32 "\n"
		     "\t address     = 0x%016" PRIx64 "\n",
		     event_type, event_index, event_address);
	}

	const auto valid_cache_event_index = event_index == 0x00000000 || event_index == 0x00000007;
	// Partial flushes and cache writebacks only order GPU work, which the renderer's resource
	// barriers already order.
	switch (event_type) {
		// CsPartialFlush, GsPartialFlush, PsPartialFlush.
		case 0x00000007:
		case 0x0000000f:
		case 0x00000010: break;
		// CbDbDataWritebackInvalidate, CbDataWritebackInvalidate, DbDataWritebackInvalidate,
		// DbMetadataWritebackInvalidate, CbMetadataWritebackInvalidate.
		case 0x00000016:
		case 0x00000031:
		case 0x0000002a:
		case 0x0000002c:
		case 0x0000002e:
			if (!valid_cache_event_index) {
				EXIT("unknown event type: 0x%08" PRIx32 ", 0x%08" PRIx32 "\n", event_type,
				     event_index);
			}
			break;
		case 0x0000000d:
		case 0x0000000e:
		case 0x00000012:
		case 0x00000017:
		case 0x00000018:
		case 0x00000019:
		case 0x0000001a:
		case 0x0000001b:
		case 0x00000038:
		case 0x0000003a:
			LOGF("\t temporary: ignoring unsupported event_write type 0x%08" PRIx32
			     ", index 0x%08" PRIx32 "\n",
			     event_type, event_index);
			break;
		case 0x00000039: {
			if (event_index != 0x00000001 || event_address == 0 || (event_address & 0x7u) != 0) {
				EXIT("invalid occlusion-counter dump: index=0x%08" PRIx32 ", address=0x%016" PRIx64
				     "\n",
				     event_index, event_address);
			}
			static std::once_flag warning_once;
			std::call_once(warning_once, [] {
				std::printf("Warning: game uses occlusion queries, which are currently treated as "
				            "always visible; GPU usage may be higher and FPS may be lower.\n");
			});

			// Until host occlusion queries are implemented, publish an always-visible result. The
			// PS5 layout contains one interleaved begin/end pair per DB, and bit 63 marks a result
			// ready.
			constexpr uint64_t ready_bit    = 1ull << 63u;
			constexpr uint64_t counter_mask = ready_bit - 1u;
			auto*              results      = reinterpret_cast<volatile uint64_t*>(event_address);
			const auto         value        = ready_bit | m_synthetic_occlusion_counter;
            UfcPerf::NoteOcclusionDump(event_address,m_submit_id,GetScheduler().CurrentTick(),m_synthetic_occlusion_counter);
			for (uint32_t db = 0; db < 16u; db++) {
				results[db * 2u] = value;
			}
			m_synthetic_occlusion_counter = (m_synthetic_occlusion_counter + 1u) & counter_mask;
			break;
		}
		default:
			EXIT("unknown event type: 0x%08" PRIx32 ", 0x%08" PRIx32 "\n", event_type, event_index);
	}
}

void CommandProcessor::Flip() {
	if (GraphicsRunDebugDumpEnabled()) {
		LOGF("CommandProcessor::Flip()\n");
	}

	auto& command = CurrentBuffer();
	auto request = Sync::PrepareVideoOutFlip(command, m_flip.handle, m_flip.index, m_flip.flip_mode,
	                                         m_flip.flip_arg);
	(void)command.Handle();
	GetScheduler().DeferPriorityNotification(
	    [&renderer = m_renderer, request] { renderer.GetVideoOut().CompleteFlip(request); });
	GetScheduler().Flush();
}

void CommandProcessor::Flip(void* dst_gpu_addr, uint32_t value) {
	auto& command = CurrentBuffer();

	if (GraphicsRunDebugDumpEnabled()) {
		LOGF("CommandProcessor::Flip()\n"
		     "\t dst_gpu_addr = 0x%016" PRIx64 "\n"
		     "\t value        = 0x%08" PRIx32 "\n",
		     reinterpret_cast<uint64_t>(dst_gpu_addr), value);
	}

	EXIT_IF(dst_gpu_addr == nullptr);
	if(!m_renderer.GetBufferCache().TryOverwriteCompletedPm4Label(
	       reinterpret_cast<uint64_t>(dst_gpu_addr),&value,sizeof(value)))
		std::memcpy(dst_gpu_addr, &value, sizeof(value));
	auto request = Sync::PrepareVideoOutFlip(command, m_flip.handle, m_flip.index, m_flip.flip_mode,
	                                         m_flip.flip_arg);
	(void)command.Handle();
	GetScheduler().DeferPriorityNotification(
	    [&renderer = m_renderer, request] { renderer.GetVideoOut().CompleteFlip(request); });
	GetScheduler().Flush();
}

void CommandProcessor::FlipWithInterrupt(uint32_t eop_event_type, uint32_t cache_action,
                                         void* dst_gpu_addr, uint32_t value) {
	auto& command = CurrentBuffer();

	if (GraphicsRunDebugDumpEnabled()) {
		LOGF("CommandProcessor::FlipWithInterrupt()\n"
		     "\t eop_event_type      = 0x%08" PRIx32 "\n"
		     "\t cache_action        = 0x%08" PRIx32 "\n"
		     "\t dst_gpu_addr        = 0x%016" PRIx64 "\n"
		     "\t value               = 0x%08" PRIx32 "\n",
		     eop_event_type, cache_action, reinterpret_cast<uint64_t>(dst_gpu_addr), value);
	}

	if (eop_event_type != 0x00000004 || cache_action != 0x00000038) {
		EXIT("unknown event type\n");
	}
	EXIT_IF(dst_gpu_addr == nullptr);
	if(!m_renderer.GetBufferCache().TryOverwriteCompletedPm4Label(
	       reinterpret_cast<uint64_t>(dst_gpu_addr),&value,sizeof(value)))
		std::memcpy(dst_gpu_addr, &value, sizeof(value));
	auto request = Sync::PrepareVideoOutFlip(command, m_flip.handle, m_flip.index, m_flip.flip_mode,
	                                         m_flip.flip_arg);
	(void)command.Handle();
	GetScheduler().DeferPriorityNotification(
	    [&renderer = m_renderer, event_id = m_interrupt_event_id, request] {
		    renderer.GetVideoOut().CompleteFlip(request);
		    renderer.TriggerInterrupt(event_id, 0);
	    });
	GetScheduler().Flush();
}

void CommandProcessor::PrepareCpuFlip(uint64_t request_id) {
	auto& command = CurrentBuffer();
	if (g_current_processor != nullptr) {
		EXIT("invalid graphics-thread CPU flip preparation\n");
	}
	struct ProcessorScope {
		explicit ProcessorScope(CommandProcessor& processor) { g_current_processor = &processor; }
		~ProcessorScope() { g_current_processor = nullptr; }
	};
	ProcessorScope processor_scope(*this);

	m_renderer.GetVideoOut().PrepareFlip(request_id, command);
	GetScheduler().DeferPriorityNotification(
	    [this, request_id] { m_renderer.GetVideoOut().CompleteFlip(request_id); });
	GetScheduler().Flush();
}

void CommandProcessor::SynchronizeGpu() {
	GetScheduler().Finish();
}

bool GuestGpu::IsGpuThread() noexcept {
	return g_gpu_thread;
}

void GuestGpu::MarkGpuHelperThread() noexcept {
	g_gpu_thread = true;
	Common::PerfStats::SetGpuThread();
}

} // namespace Libs::Graphics
