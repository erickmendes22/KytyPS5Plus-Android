// --gpu-memory-budget: the texture cache collector when it keeps to one device-memory budget
// (gpuMemoryBudget.h) instead of the legacy heap-size thresholds.

#include "common/perfWaits.h"
#include "common/processMemory.h"
#include "loader/systemContent.h"
#include "graphics/host_gpu/gpuMemoryBudget.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/cache/bufferCache.h"
#include "graphics/host_gpu/renderer/cache/textureCache.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <fmt/format.h>
#include "common/logging/log.h"

namespace Libs::Graphics {

namespace {

// Ticks (frame boundaries) since an image's last use before it may go. Nothing used by the frame
// just recorded qualifies, and destruction is deferred until the GPU has finished the current
// tick, so frames in flight never lose an image.
constexpr uint64_t kAgeNormal    = 16;
constexpr uint64_t kAgePressured = 12;
constexpr uint64_t kAgeCritical  = 6;

} // namespace

void TextureCache::ApplyBudgetThresholds(uint64_t budget) {
	const auto thresholds = GpuBudget::ForBudget(budget);
	m_trigger_gc_memory   = thresholds.trigger;
	m_pressure_gc_memory  = thresholds.pressure;
	m_critical_gc_memory  = thresholds.critical;
}

void TextureCache::NoteEviction(const Image& image, bool downloaded) {
	const auto bytes = image.AccountedSize();
	m_log_evictions++;
	m_log_evicted_bytes += bytes;
	Common::PerfStats::Count(Common::PerfStats::Counter::GcEvictions);
	Common::PerfStats::Count(Common::PerfStats::Counter::GcEvictedBytes, bytes);
	if (downloaded) {
		m_log_downloads++;
		Common::PerfStats::Count(Common::PerfStats::Counter::GcDownloads);
	}
}

bool TextureCache::DsSampledReclaimEnabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("KYTY_DS_MEMORY_PRESSURE");
        return v && std::strcmp(v, "1") == 0;
    }();
    return enabled;
}

// The caller holds m_lock. Use the same deferred image retirement as the
// ordinary collector. Protect every GPU-authored, aliased, currently bound,
// depth/stencil and render/storage image, as well as the insertion source.
uint64_t TextureCache::ReclaimDsColdSampled(uint64_t cutoff, ImageId keep, uint64_t target) {
    std::vector<ImageId> victims;
    victims.reserve(128);
    uint64_t queued = 0;
    const auto safe = [&](ImageId id) -> const Image* {
        const auto* image = m_slot_images.try_get(id);
        if (!image || !image->registered || id == keep || image->depth_id ||
            image->bindless_pinned || image->binding.is_bound || image->binding.is_target ||
            image->IsGpuModified() || image->IsBufferModified() ||
            image->usage.video_out || image->usage.render_target || image->usage.storage ||
            image->info.IsDepth() || !image->stencil_ids.empty() ||
            !image->kept_gpu_layers.empty() || !image->kept_unwatched.empty() ||
            image->AccountedSize() == 0) return nullptr;
        return image;
    };
    m_lru_cache.ForEachItemBelow(cutoff, [&](ImageId id) {
        if (const auto* image = safe(id)) {
            victims.push_back(id);
            queued += image->AccountedSize();
        }
        return queued >= target || victims.size() >= 128;
    });
    uint64_t retired = 0;
    for (auto id : victims) {
        if (const auto* image = safe(id)) {
            retired += image->AccountedSize();
            NoteEviction(*image, false);
            FreeImage(id);
        }
    }
    return retired;
}

void TextureCache::PreflightDsSampled(ImageId keep, uint64_t incoming) {
    if (!DsSampledReclaimEnabled() || !m_budget_mode || !m_scheduler.Active() ||
        m_gc_tick < 3 || ((++m_ds_prealloc_insertions % 8u) != 0u && incoming < 32 * GpuBudget::MiB)) return;
    const auto available = Common::ReadProcessMemory().available;
    if (!available || *available >= GpuBudget::kDsLowRam) return;
    const auto live = m_graphics.GetLiveDeviceMemory();
    const auto age = m_gc_tick - m_ds_prealloc_last_tick;
    if (!GpuBudget::ShouldPreemptDsImageAllocation(live, m_graphics.MemoryBudget(), available,
                                                   m_ds_prealloc_last_usage, age)) return;
    // Keep recently reused textures when host headroom is not critical.
    // The emergency lane still protects the current tick and merge source.
    const auto idle_age = GpuBudget::DsSampledIdleAge(*available);
    if (m_gc_tick < idle_age) return;
    const auto retired = ReclaimDsColdSampled(m_gc_tick - idle_age, keep, GpuBudget::kDsReclaimBytes);
    // Only wait when real work was retired and host headroom is critically low.
    // Otherwise ordinary deferred retirement suffices, avoiding extra GPU stalls.
    if (retired && *available < GpuBudget::kLowWater) m_scheduler.Finish();
    const auto after = m_graphics.GetLiveDeviceMemory();
    m_ds_prealloc_last_usage = after;
    m_ds_prealloc_last_tick = m_gc_tick;
    static std::atomic_uint32_t reports{0};
    if (reports.fetch_add(1, std::memory_order_relaxed) < 120) {
        Log::WriteToConsoleAndLog(fmt::format(
            "[DS_MEMORY_PREFLIGHT] available={}MiB before={}MiB after={}MiB queued_guest={}MiB tick={}\n",
            *available / GpuBudget::MiB, live / GpuBudget::MiB, after / GpuBudget::MiB,
            retired / GpuBudget::MiB, m_gc_tick));
    }
}

void TextureCache::CollectWithinBudget(uint64_t tick, uint64_t used_memory) {
	m_gc_written_cold_bytes  = 0;
	m_gc_written_large_bytes = 0;
	// Android can run out of shared RAM before an allocation returns OOM. The
	// normal collector waits six ticks even when there is almost no headroom.
	// Apply a more urgent policy only to the confirmed GT title; in-flight
	// images used on the current tick remain protected by the LRU threshold.
	static const bool gt_title = [] {
		std::string title;
		return Loader::SystemContentParamSfoGetString("TITLE_ID", &title) &&
		       title == "PPSA24156";
	}();
	const bool ds_pressure_enabled = DsSampledReclaimEnabled();
    static const bool astro_title=[] {
        std::string title;
        return Loader::SystemContentParamSfoGetString("TITLE_ID",&title) &&
               (title=="PPSA21564" || title=="PPSA21567");
    }();
    uint64_t clean_target=m_trigger_gc_memory;
    if(astro_title && used_memory<m_critical_gc_memory) {
        // Sample once per second, never parse /proc on every flip.
        static std::chrono::steady_clock::time_point sampled{};
        static std::optional<uint64_t> headroom;
        const auto now=std::chrono::steady_clock::now();
        if(sampled.time_since_epoch().count()==0 || now-sampled>=std::chrono::seconds(1)) {
            headroom=Common::ReadProcessMemory().available;
            sampled=now;
        }
        clean_target=GpuBudget::AstroCleanTarget(
            {m_trigger_gc_memory,m_pressure_gc_memory,m_critical_gc_memory},used_memory,headroom);
        if(used_memory<clean_target)return;
    }
	const auto available = (gt_title || ds_pressure_enabled) ? Common::ReadProcessMemory().available
	                                : std::optional<uint64_t> {};
	// DS uses a separate clean-only lane. Do not shorten the GPU-written
	// readback ages or alter the GT emergency policy for this title.
	uint64_t freed = 0;
	if (ds_pressure_enabled &&
	    GpuBudget::DsSampledPressure(used_memory, m_graphics.MemoryBudget(), available)) {
	    const auto idle_age = GpuBudget::DsSampledIdleAge(*available);
	    if (tick >= idle_age) {
	        freed = ReclaimDsColdSampled(tick - idle_age, ImageId{}, GpuBudget::kDsReclaimBytes);
	        if (GpuBudget::CleanRetirementCovers(used_memory, m_trigger_gc_memory, freed)) return;
	    }
	}
	const bool emergency = gt_title && available && *available < 768u * GpuBudget::MiB;
	const bool critical  = emergency || used_memory >= m_critical_gc_memory;
	const bool pressured = critical || used_memory >= m_pressure_gc_memory;
	const auto age       = std::min<uint64_t>(
	    emergency ? 1u : critical ? kAgeCritical : pressured ? kAgePressured : kAgeNormal,
	    tick);
	const size_t limit = emergency ? 128 : critical ? 40 : pressured ? 20 : 10;

	const auto evictable = [&](ImageId id) -> const Image* {
		const auto* image = m_slot_images.try_get(id);
		if (image == nullptr || !image->registered || image->depth_id ||
		    image->bindless_pinned || image->usage.video_out || !image->kept_gpu_layers.empty() || !image->kept_unwatched.empty() ||
		    image->binding.is_bound || image->binding.is_target) {
			return nullptr;
		}
		return image;
	};

	// Collect only images which no longer own GPU-authored bytes. SafeToDownload()
	// is not an ownership test: an image can be GPU-modified and simultaneously
	// CPU-/buffer-dirty after a partial alias update. Those mixed states must
	// not be discarded without reconciling the remaining GPU-authored pixels.
	// This is essential for G-buffer/depth/lighting intermediate preservation.
	// Delete depth associations only after their parent is no longer GPU-owned.
	std::vector<ImageId> plain;
	plain.reserve(limit);
	m_lru_cache.ForEachItemBelow(tick - age, [&](ImageId id) {
		const auto* image = evictable(id);
		if (image != nullptr && !image->IsGpuModified()) {
			plain.push_back(id);
		}
		return plain.size() == limit;
	});

	for (const auto id: plain) {
		auto* image = m_slot_images.try_get(id);
		if (image == nullptr || !image->registered) {
			continue; // went with an earlier depth image
		}
		freed += image->AccountedSize();
		NoteEviction(*image, false);
		FreeImage(id);
		if (GpuBudget::CleanRetirementCovers(used_memory, clean_target, freed)) {
			return;
		}
	}
	// Keep authoritative GPU data tracked until its writeback has actually completed.
	// In particular, FreeImage must not untrack it while the priority callback still owns
	// the only up-to-date bytes. One image per pass bounds copy volume and GPU waits.
	if (!pressured || !m_evict_written || !m_scheduler.Active()) return;
	const auto idle = emergency ? 2u : GpuBudget::WrittenIdleFrames(critical);
	if (tick < idle) return;
	const auto& staging     = m_buffer_cache.GetUtilityBuffer(MemoryUsage::Download);
	const auto  limit_bytes = GpuBudget::WrittenDownloadLimit(critical, staging.Size());
	const auto  chunk_bytes = std::min(staging.Size(), GpuBudget::kWrittenChunkBytes);
	ImageId     candidate {};
	uint64_t    candidate_bytes = 0;
	ImageId     chunk_candidate {};
	uint64_t    chunk_candidate_bytes = UINT64_MAX;
	m_lru_cache.ForEachItemBelow(tick - idle, [&](ImageId id) {
		const auto* image = evictable(id);
		if (image == nullptr || !image->SafeToDownload() || image->usage.video_out ||
		    image->info.IsDepth() || !image->stencil_ids.empty() || !CanDownload(*image))
			return;
		const auto size = image->info.data.size;
		if (size == 0) return;
		m_gc_written_cold_bytes += image->AccountedSize();
		if (size > limit_bytes) {
			if (!CanDownloadInChunks(*image, chunk_bytes)) {
				m_gc_written_large_bytes += image->AccountedSize();
				return;
			}
			// A chunked image can require tens of GC passes before a single byte
			// becomes reclaimable. Keep it as a fallback, not ahead of images
			// that can be completely downloaded and freed in one pass.
			const bool resuming = id == m_written_window.image &&
			                      image->ContentVersion() == m_written_window.version;
			if (resuming || !chunk_candidate ||
			    (chunk_candidate_bytes != 0 && image->AccountedSize() < chunk_candidate_bytes)) {
				chunk_candidate = id;
				chunk_candidate_bytes = resuming ? 0 : image->AccountedSize();
			}
			return;
		}
		// A complete single-pass readback returns memory to Android immediately.
		if (image->AccountedSize() > candidate_bytes) {
			candidate       = id;
			candidate_bytes = image->AccountedSize();
		}
	});
	if (!candidate) candidate = chunk_candidate;
	if (!candidate) return;
	if (m_slot_images[candidate].info.data.size > limit_bytes) {
		if (DownloadImageMemoryChunk(candidate, chunk_bytes)) {
			NoteEviction(m_slot_images[candidate], true);
			FreeImage(candidate);
		}
		return;
	}
	if (!DownloadImageMemory(candidate, false)) return;
	const auto completion_tick = m_scheduler.CurrentTick();
	{
		const Common::PerfStats::ScopedWaitSite wait_site(Common::PerfStats::Wait::SemGcImage);
		m_scheduler.Wait(completion_tick);
		m_scheduler.WaitPriorityOperations(completion_tick);
	}
	auto* image = m_slot_images.try_get(candidate);
	if (image == nullptr || !image->registered) return;
	NoteEviction(*image, true);
	FreeImage(candidate);
}

} // namespace Libs::Graphics
