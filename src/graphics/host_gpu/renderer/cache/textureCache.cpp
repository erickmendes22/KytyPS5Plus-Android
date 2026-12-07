#include "graphics/shader/demonsPcRenderParity.h"
#include "graphics/host_gpu/renderer/demonsPrelightTrace.h"
#include "graphics/host_gpu/renderer/cache/textureCache.h"
#include "graphics/host_gpu/renderer/cache/astroDepthArrayGrowth.h"
#include "graphics/host_gpu/renderer/cache/GpuColorMetadataPolicy.h"
#include "graphics/host_gpu/renderer/demonsCounterImagePolicy.h"
#include "graphics/host_gpu/renderer/sampleHtileClearPolicy.h"
#include "graphics/host_gpu/renderer/demonsRadianceTrace.h"
#include "graphics/host_gpu/renderer/cache/stencilAssociationPolicy.h"
#include "graphics/host_gpu/renderer/cache/gpuImagePublishPolicy.h"
#include "graphics/host_gpu/renderer/ufcPerf.h"
#include "graphics/host_gpu/renderer/rpStats.h"
#include "graphics/host_gpu/renderer/pipeline/bindMemo.h"
#include "graphics/host_gpu/renderer/pipeline/walkFan.h"
#include "kernel/addressFold.h"

#include "common/alignment.h"
#include "common/emptyOwnerRangeMemo.h"
#include "common/assert.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/perfWaits.h"
#include "common/processMemory.h"
#include "common/profiler.h"
#include "graphics/guest_gpu/gpu_format.h"
#include "graphics/guest_gpu/tile.h"
#include "graphics/host_gpu/gpuFatal.h"
#include "graphics/host_gpu/gpuMemoryBudget.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/cache/bufferCache.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/image/imageView.h"
#include "graphics/host_gpu/renderer/image/viewPlacementPolicy.h"
#include "graphics/host_gpu/renderer/image/textureCommon.h"
#include "graphics/host_gpu/renderer/image/tiler.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "kernel/addressFold.h"
#include "kernel/memory.h"
#include "libs/audio.h"
#include "loader/systemContent.h"

#include <algorithm>
#include <atomic>
#include <fmt/format.h>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <span>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vulkan/vulkan_format_traits.hpp>
#include <nlohmann/json.hpp>

namespace Libs::Graphics {

namespace {

constexpr uint64_t NumFramesBeforeRemoval = 32;
// Match U59's per-binding null comparison value. Never share across threads.
thread_local uint32_t t_null_compare_funcs = 0;

void NoteDsRadianceCache(uint64_t tick, const Image& image, const char* action,
                         uint64_t source = 0, uint64_t detail = 0) {
	DemonsPrelightTrace::Cache(tick,image,action,source,detail);
	const auto& range = image.info.data;
	if (!DemonsRadianceTrace::Enabled() || !DemonsRadianceTrace::Data(range.address, range.size))
		return;
	Log::WriteToConsoleAndLog(fmt::format(
	    "[DS_RADIANCE_CACHE] tick={} action={} owner=0x{:x} bytes={} version={} "
	    "gpu={} buffer={} cpu={} buffer_cause={} cpu_cause={} source=0x{:x} detail=0x{:x}\n",
	    tick, action, range.address, range.size, image.ContentVersion(), image.IsGpuModified(),
	    image.IsBufferModified(), image.IsCpuDirty(), RefreshCause::Name(image.buffer_source),
	    RefreshCause::Name(image.dirty_source), source, detail));
}

// --perf-stats: why the cache replaces or drops an image while resolving an overlap (each
// replacement is a new native image, uploaded again from guest memory). Logs the first 400
// events with both layouts and a per-reason total every 256 events ([img-recreate]).
void NoteRecreate(const char* reason, const ImageInfo& requested, const ImageInfo& cached) {
	if (!Common::PerfStats::Enabled()) {
		return;
	}
	static std::mutex                               mutex;
	static std::unordered_map<std::string, uint64_t> counts;
	static uint64_t                                 events = 0;
	std::lock_guard lock(mutex);
	counts[reason]++;
	if (++events <= 400) {
		LOGF("[img-recreate] %s addr=0x%010" PRIx64 " req=%ux%ux%u %s tile=%u lv=%u ly=%u size=0x%" PRIx64
		     " cached=0x%010" PRIx64 " %ux%ux%u %s tile=%u lv=%u ly=%u size=0x%" PRIx64 "\n",
		     reason, requested.data.address, requested.extent.width, requested.extent.height,
		     requested.extent.depth, vk::to_string(requested.pixel_format).c_str(),
		     static_cast<uint32_t>(requested.tile_mode), requested.resources.levels,
		     requested.resources.layers, requested.data.size, cached.data.address, cached.extent.width,
		     cached.extent.height, cached.extent.depth, vk::to_string(cached.pixel_format).c_str(),
		     static_cast<uint32_t>(cached.tile_mode), cached.resources.levels, cached.resources.layers,
		     cached.data.size);
	}
	if (events % 256 == 0) {
		std::string line;
		for (const auto& [name, count]: counts) {
			line += fmt::format(" {}={}", name, count);
		}
		LOGF("[img-recreate-sum] events=%" PRIu64 "%s\n", events, line.c_str());
	}
}

[[nodiscard]] bool DecodeColorClear(const TextureCache::ImageDesc& desc, uint8_t code,
                                  vk::ClearColorValue& clear) {
	const auto& metadata = desc.info.metadata;
	const auto  format   = desc.info.IsDepth()
	                           ? TextureGetSurfaceFormatInfo(desc.info.guest_format).vk_format
	                           : desc.view_info.format;
	const bool  cmask    = metadata.kind == ImageMetadataKind::Cmask;
	// PS5 DCC fast clears to the CB_COLOR_CLEAR_WORD value fill the keys with 0x10, not the
	// GFX10 0x20.
	if (cmask ? code == 0 : (code == 0x20 || code == 0x10)) {
		// Register clears belong to the color buffer; the texture pipe cannot decode them.
		return desc.type == TextureCache::BindingType::RenderTarget &&
		       metadata.clear_register_valid &&
		       DecodePackedColorClear(format, metadata.clear_word, clear);
	}
	if (cmask) {
		return false;
	}
	switch (code) {
		case 0x00:
		case 0x40:
		case 0x80:
		case 0xc0: break;
		default: return false;
	}
	clear = {};
	if (code == 0x00) {
		return true;
	}
	// In the 2:10:10:10 layout alpha occupies the low two bits. Integer
	// backing clears must carry the complete guest word, not float channels.
	if (desc.info.guest_format == Prospero::BufferFormat::k2_10_10_10UNorm) {
		clear.uint32[0] = ((code & 0x80u) != 0 ? 0xfffffffcu : 0u) |
		                  ((code & 0x40u) != 0 ? 3u : 0u);
		return true;
	}
	switch (format) {
		case vk::Format::eR8Unorm:
		case vk::Format::eR8G8Unorm:
		case vk::Format::eR8G8B8A8Unorm:
		case vk::Format::eR8G8B8A8Srgb:
		case vk::Format::eB8G8R8A8Unorm:
		case vk::Format::eB8G8R8A8Srgb:
		case vk::Format::eA2B10G10R10UnormPack32:
		case vk::Format::eA2R10G10B10UnormPack32:
		case vk::Format::eR5G6B5UnormPack16:
		case vk::Format::eA1R5G5B5UnormPack16:
		case vk::Format::eR4G4B4A4UnormPack16:
		case vk::Format::eR16Unorm:
		case vk::Format::eR16G16Unorm:
		case vk::Format::eR16G16B16A16Unorm:
		case vk::Format::eR16Sfloat:
		case vk::Format::eR16G16Sfloat:
		case vk::Format::eR16G16B16A16Sfloat:
		case vk::Format::eR32Sfloat:
		case vk::Format::eR32G32Sfloat:
		case vk::Format::eR32G32B32A32Sfloat:
		case vk::Format::eB10G11R11UfloatPack32: break;
		default: return false;
	}
	const float          rgb   = (code & 0x80u) != 0 ? 1.0f : 0.0f;
	const float          alpha = (code & 0x40u) != 0 ? 1.0f : 0.0f;
	std::array<float, 4> channels {rgb, rgb, rgb, alpha};
	if (!metadata.dcc_alpha_msb) {
		std::swap(channels[0], channels[3]);
	}
	// DCC clear decoding clamps missing lanes before applying the format swizzle.
	const auto components = vk::componentCount(format);
	if (components == 1) {
		channels[0] = channels[3];
	} else if (components == 2) {
		channels[1] = channels[3];
	}
	switch (format) {
		case vk::Format::eB8G8R8A8Unorm:
		case vk::Format::eB8G8R8A8Srgb:
		case vk::Format::eA2R10G10B10UnormPack32:
		case vk::Format::eA1R5G5B5UnormPack16:
		case vk::Format::eR5G6B5UnormPack16: std::swap(channels[0], channels[2]); break;
		case vk::Format::eR4G4B4A4UnormPack16:
			std::reverse(channels.begin(), channels.end());
			break;
		default: break;
	}
	clear.float32 = channels;
	return true;
}

} // namespace

TextureCache::TextureCache(GraphicContext& graphics, CommandScheduler& scheduler,
                           PageManager& page_manager, BufferCache& buffer_cache)
    : m_graphics(graphics), m_scheduler(scheduler), m_page_manager(page_manager),
      m_blit_helper(graphics, scheduler),
      m_tiler(graphics, scheduler, buffer_cache.GetUtilityBuffer(MemoryUsage::Stream)),
      m_buffer_cache(buffer_cache),
      m_readback_linear_images(Config::ReadbackLinearImagesEnabled()) {
	if (m_graphics.MemoryBudgetEnabled()) {
		m_budget_mode   = true;
		// My First Gran Turismo can retain over 1 GiB of GPU-written images
		// while Android MemAvailable drops below 200 MiB. The existing written
		// image collector preserves their contents through bounded readback
		// before freeing the Vulkan allocation. Enable it only for PPSA24156;
		// keep every other title's default unchanged. This does not alter the
		// tessellation shaders or pipeline creation path.
		std::string title_id;
		const bool gt_title = Loader::SystemContentParamSfoGetString("TITLE_ID", &title_id) &&
		                      title_id == "PPSA24156";
		m_gt_prealloc_reclaim = gt_title;
		const bool gt_written_reclaim = gt_title && [] {
			const char* disabled = std::getenv("KYTY_GT_DISABLE_WRITTEN_RECLAIM");
			return disabled == nullptr || std::strcmp(disabled, "1") != 0;
		}();
		m_evict_written = Config::GpuEvictWrittenEnabled() || gt_written_reclaim;
		if (gt_title) {
			Log::WriteToConsoleAndLog(fmt::format(
			    "GT written image reclaim: enabled={} requested_by_config={} (chunked readback; cold-only)\n",
			    m_evict_written ? 1 : 0, Config::GpuEvictWrittenEnabled() ? 1 : 0));
		}
		ApplyBudgetThresholds(m_graphics.MemoryBudget());
	} else if (m_graphics.CanReportMemoryUsage()) {
		constexpr int64_t GiB = 1024ll * 1024 * 1024;
		const auto        budget =
		    static_cast<int64_t>(std::min<uint64_t>(m_graphics.GetTotalMemoryBudget(), INT64_MAX));
		const auto threshold = std::min<int64_t>(budget, 8 * GiB);
		m_pressure_gc_memory = static_cast<uint64_t>(
		    std::max<int64_t>(std::min(budget - 6 * threshold / 10, budget - GiB), GiB + GiB / 2));
		m_critical_gc_memory = static_cast<uint64_t>(
		    std::max<int64_t>(std::min(budget - 2 * threshold / 10, budget - GiB / 2), 3 * GiB));
		m_trigger_gc_memory = static_cast<uint64_t>(std::max<int64_t>((budget - threshold) / 2, 0));
	}
}

TextureCache::~TextureCache() {
	m_slot_images.ForEach([&](ImageId id, const Image& image) {
		if (image.registered) {
			UnregisterImage(id);
		}
	});
}

bool TextureCache::SameBacking(const ImageInfo& cached, const ImageInfo& requested,
                               bool exact_format) {
	if (cached.data.address != requested.data.address) {
		return false;
	}
	if (cached.data.size != requested.data.size) {
		return false;
	}
	if (cached.extent != requested.extent) {
		return false;
	}
	if (cached.resources.levels < requested.resources.levels ||
	    cached.resources.layers < requested.resources.layers) {
		return false;
	}
	if (cached.samples != requested.samples) {
		return false;
	}
	if (cached.bytes_per_block != requested.bytes_per_block) {
		return false;
	}
	if (cached.tile_mode != requested.tile_mode) {
		return false;
	}
	if (cached.GetColorTransform() != requested.GetColorTransform()) {
		return false;
	}
	if (!ImageViewOps::FormatsCompatible(cached.pixel_format, requested.pixel_format) ||
	    cached.type != requested.type) {
		return false;
	}
	if (exact_format && cached.pixel_format != requested.pixel_format) {
		return false;
	}
	return true;
}

TextureCache::BindingType TextureCache::UploadBinding(const Image& image) {
	if (image.info.IsDepth()) {
		if (image.info.tile_mode == Prospero::TileMode::kDepth ||
		    image.info.tile_mode == Prospero::TileMode::kLinear) {
			return BindingType::DepthTarget;
		}
		return BindingType::Texture;
	}
	if (image.usage.render_target) {
		return BindingType::RenderTarget;
	}
	if (image.usage.video_out) {
		return BindingType::VideoOut;
	}
	return image.usage.storage ? BindingType::Storage : BindingType::Texture;
}

ImageId TextureCache::InsertImage(const ImageInfo& info, ImageId keep, bool scaled) {
	PreflightDsSampled(keep, info.data.size);
	// Android's low-memory killer can terminate PPSA24156 before Vulkan ever
	// returns VK_ERROR_OUT_OF_DEVICE_MEMORY. In both observed LOW_MEMORY exits,
	// ~1.8 GiB of new sampled texture backing appeared between collector logs.
	// Run the existing ownership-safe, GPU-synchronised allocation recovery
	// *before* allocating more images, not only after an allocation fails.
	// Check once every 8 insertions (or for a >=32 MiB image); do not sample
	// /proc/meminfo or VMA statistics for each small texture.
	if (m_gt_prealloc_reclaim && m_scheduler.Active() && m_gc_tick >= 3 &&
	    ((++m_gt_prealloc_insertions % 8u) == 0u || info.data.size >= 32u * GpuBudget::MiB)) {
		const auto available = Common::ReadProcessMemory().available;
		if (available && *available < GpuBudget::kGtPreallocLowRam) {
			const uint64_t live = m_graphics.GetLiveDeviceMemory();
			const uint64_t frames_since_attempt =
			    m_gt_prealloc_last_usage == 0 ? 0 :
			    m_gc_tick >= m_gt_prealloc_last_tick
			        ? m_gc_tick - m_gt_prealloc_last_tick : 0;
			if (GpuBudget::ShouldPreemptGtImageAllocation(
			        available, live, m_gt_prealloc_last_usage, frames_since_attempt)) {
				// EvictForAllocation protects this call's keep image, skips current
				// and recently used/bound images, copies authoritative GPU data
				// back before freeing, and waits for Vulkan retirement.
				const bool reclaimed = EvictForAllocation(
                        keep, *available < GpuBudget::kLowWater);
				// Measure growth from the post-reclaim residency, not the old
                // high-water mark. Otherwise repeated bursts in one frame can
                // ratchet the peak upward by 64 MiB on every eviction pass.
                m_gt_prealloc_last_usage = reclaimed ? m_graphics.GetLiveDeviceMemory() : live;
				m_gt_prealloc_last_tick = m_gc_tick;
				static std::atomic_uint32_t reported {0};
				if (reported.fetch_add(1, std::memory_order_relaxed) < 180u) {
					Log::WriteToConsoleAndLog(fmt::format(
					    "GT prealloc reclaim: host_available={} MiB used_before={} MiB "
					    "reclaimed={} gc_tick={}\n",
					    *available / GpuBudget::MiB, live / GpuBudget::MiB,
					    reclaimed ? 1u : 0u, m_gc_tick));
				}
			}
		}
	}
	// PPSA03671: the 2026-11-12 trace goes from 2.8 GiB at the last
	// frame collector to 11.4 GiB while still preparing one Vulkan frame.
	// Reclaim before the next allocation at >= 4.2 GiB, sampling only every
	// four insertions or for >= 16-MiB guest images. Do not make a hard
	// budget cap: GPU-owned resources needed by this frame cannot be
	// discarded safely, and the ownership-checked recovery may find none.
	if (m_budget_mode && m_scheduler.Active() && m_gc_tick >= 3 &&
	    ((++m_wol_prealloc_insertions % 4u) == 0u ||
	     info.data.size >= 16u * GpuBudget::MiB)) {
		std::string title;
		if (Loader::SystemContentParamSfoGetString("TITLE_ID", &title) &&
		    title == "PPSA03671") {
			const auto live = m_graphics.GetLiveDeviceMemory();
			const auto available = Common::ReadProcessMemory().available;
			if (GpuBudget::ShouldPreemptWolverineImageAllocation(
			        live, m_graphics.MemoryBudget(),
			        m_wol_prealloc_last_usage, available)) {
				const bool evicted = EvictForAllocation(keep, true, true);
				const auto after_images = m_graphics.GetLiveDeviceMemory();
				// Recover only clean, old guest buffers; the GPU-dirty ledger
				// protects current compute output and shared SSBO contents.
				const auto retired_buffers =
				    !evicted && after_images >= m_graphics.MemoryBudget()
				        ? m_buffer_cache.ReclaimColdCleanBuffersForImageOom(
				              256u * GpuBudget::MiB)
				        : 0u;
				const auto after = m_graphics.GetLiveDeviceMemory();
				m_wol_prealloc_last_usage = after;
				static std::atomic<uint32_t> reported {0};
				if (reported.fetch_add(1, std::memory_order_relaxed) < 80u) {
					Log::WriteToConsoleAndLog(fmt::format(
					    "[WOL_IMAGE_PREFLIGHT] before={}MiB after={}MiB "
					    "budget={}MiB available={}MiB evicted={} "
					    "clean_buffers={}MiB tick={}\\n",
					    live / GpuBudget::MiB, after / GpuBudget::MiB,
					    m_graphics.MemoryBudget() / GpuBudget::MiB,
					    available.value_or(0) / GpuBudget::MiB,
					    evicted ? 1u : 0u, retired_buffers / GpuBudget::MiB,
					    m_gc_tick));
				}
			}
		}
	}
	auto id = m_slot_images.insert(m_graphics, m_scheduler, info, scaled);
	for (int attempt = 0; m_slot_images[id].allocation_failed; attempt++) {
		// A failed allocation must report the exact requested image, not just
		// "out of device memory". Wolverine's previous fatal followed an
		// indirect dimension query of a table root (opcode 306).
		if (attempt == 0) {
			const auto available = Common::ReadProcessMemory().available;
			Log::WriteToConsoleAndLog(fmt::format(
			    "[IMAGE_ALLOCATION_FAIL] addr=0x{:x} guest_bytes={} extent={}x{}x{} "
			    "format={} layers={} mips={} live={}MiB host_available={}MiB\n",
			    info.data.address, info.data.size, info.extent.width, info.extent.height,
			    info.extent.depth, static_cast<uint32_t>(info.pixel_format),
			    info.resources.layers, info.resources.levels,
			    m_graphics.GetLiveDeviceMemory() / GpuBudget::MiB,
			    available ? *available / GpuBudget::MiB : 0));
		}
		m_slot_images.erase(id);
		std::string oom_title;
		const bool wolverine = Loader::SystemContentParamSfoGetString("TITLE_ID", &oom_title) &&
		                       oom_title == "PPSA03671";
		if (wolverine && attempt == 0 && m_scheduler.Active()) {
			// Dynamic-resolution aliases were detached from the cache, but their
			// native Vulkan images are still pending deferred destruction until
			// the current command buffer completes. Before declaring that 11 GiB
			// is genuinely resident, submit and retire this *already obsolete*
			// backing. Never discard an in-flight texture or bypass fences.
			const uint64_t before = m_graphics.GetLiveDeviceMemory();
			m_scheduler.Finish();
			const uint64_t after = m_graphics.GetLiveDeviceMemory();
			if (after < before) {
				static std::atomic<uint32_t> reported {0};
				if (reported.fetch_add(1, std::memory_order_relaxed) < 32) {
					Log::WriteToConsoleAndLog(fmt::format(
					    "[WOL_RT_ALIAS_RETIRED] before={}MiB after={}MiB freed={}MiB\n",
					    before / GpuBudget::MiB, after / GpuBudget::MiB,
					    (before - after) / GpuBudget::MiB));
				}
				id = m_slot_images.insert(m_graphics, m_scheduler, info, scaled);
				continue;
			}
			// Each scaled image can retain another Vulkan allocation for the
			// previously-used extent. It is excluded from the normal primary-
			// image accounting, and the GT-only inactive trim never ran here.
			// Reclaim only COLD, UNBOUND, UNPINNED alternate backings once an
			// allocation already failed; authoritative GPU contents stay intact.
			uint64_t inactive_queued = 0;
			uint32_t inactive_count = 0;
			if (m_gc_tick >= 3) {
				m_lru_cache.ForEachItemBelow(m_gc_tick - 2, [&](ImageId candidate_id) {
					auto* candidate = m_slot_images.try_get(candidate_id);
					if (candidate == nullptr || !candidate->registered || candidate->depth_id ||
					    candidate->bindless_pinned || candidate->binding.is_bound ||
					    candidate->binding.is_target || candidate_id == keep) return false;
					const auto retired = candidate->ReleaseInactiveBacking();
					if (retired == 0) return false;
					inactive_queued += retired;
					++inactive_count;
					return inactive_count >= 48 || inactive_queued >= 512u * GpuBudget::MiB;
				});
			}
			if (inactive_count != 0) {
				m_scheduler.Finish();
				const auto after_trim = m_graphics.GetLiveDeviceMemory();
				Log::WriteToConsoleAndLog(fmt::format(
				    "[WOL_INACTIVE_BACKING_RECLAIM] images={} queued={}MiB actual={}MiB live_after={}MiB\\n",
				    inactive_count, inactive_queued / GpuBudget::MiB,
				    after > after_trim ? (after - after_trim) / GpuBudget::MiB : 0,
				    after_trim / GpuBudget::MiB));
				if (after_trim < after) {
					id = m_slot_images.insert(m_graphics, m_scheduler, info, scaled);
					continue;
				}
			}
		}
		// Image-only recovery is insufficient when guest-buffer mirrors and
		// command buffers occupy the native heap. Wolverine's previous failure
		// still had gigabytes outside the image cache. Retire COLD, CLEAN guest
		// buffers once, after the already-obsolete image handles were drained.
		// No GPU-authored contents or current-frame buffers are discarded.
		if (wolverine && attempt == 0 &&
		    m_buffer_cache.ReclaimColdCleanBuffersForImageOom(512u * GpuBudget::MiB) != 0) {
			id = m_slot_images.insert(m_graphics, m_scheduler, info, scaled);
			continue;
		}
		// Turnip can retain compilation allocations in VkPipelineCache that are
		// not counted as guest images or buffers. If the previous recoveries
		// cannot create the image, drop only that driver cache and retry once.
		// Keep installed VkPipeline handles: the current draw may hold a pointer
		// to one while preparing this render target.
		if (wolverine && attempt == 0 && m_scheduler.Active() &&
		    m_scheduler.Context().GetPipelineCache().ReleaseDriverCacheForImageOom(m_scheduler)) {
			id = m_slot_images.insert(m_graphics, m_scheduler, info, scaled);
			continue;
		}
		// When its 4-KiB image pool cannot accommodate another allocation,
		// also permit reclaim of recently sampled *CPU-backed* textures.
		// Current bindings, GPU-owned images, and the merge source remain protected.
		if (attempt == 3 || !EvictForAllocation(keep, wolverine, wolverine)) {
			LOGF("failed to create image after %d eviction passes: extent=%ux%ux%u format=%u "
			     "layers=%u levels=%u\n",
			     attempt, info.extent.width, info.extent.height, info.extent.depth,
			     static_cast<uint32_t>(info.pixel_format), info.resources.layers,
			     info.resources.levels);
			m_graphics.LogMemoryBudget();
			GpuFatal("vmaCreateImage", vk::Result::eErrorOutOfDeviceMemory);
		}
		id = m_slot_images.insert(m_graphics, m_scheduler, info, scaled);
	}
	if (!info.data.Empty()) {
		RegisterImage(id);
	}
	return id;
}

void TextureCache::RegisterImage(ImageId id) {
	auto& image = m_slot_images[id];
	if (image.registered || image.info.data.Empty()) {
		EXIT("TextureCache: invalid image registration\n");
	}
	ImagePageTable::PageRange pages {};
	if (!ImagePageTable::TryGetPageRange(image.info.data.address, image.info.data.size, pages)) {
		EXIT("TextureCache: image registration is outside the guest address space\n");
	}
    if(UntouchedSrtRegions::Enabled())m_untouched_srt.Mark(image.info.data.address,image.info.data.size);
	ForEachPage(image.info.data.address, image.info.data.size, [this, id](uint64_t page) {
		m_image_page_table[page].push_back(id);
	});
	image.registered = true;
	InvalidateEmptyPages();
	NoteDsRadianceCache(m_scheduler.CurrentTick(), image, "register");
	image.lru_id     = m_lru_cache.Insert(id, m_gc_tick);
	m_total_used_memory += image.AccountedSize();
}

void TextureCache::UnregisterImage(ImageId id) {
	if (m_written_window.image == id) m_written_window = {};
	auto& image = m_slot_images[id];
	if (!image.registered) {
        return;
    }
	NoteDsRadianceCache(m_scheduler.CurrentTick(), image, "unregister");
    if (image.bindless_pinned) {
        image.bindless_pinned = false;
        if (on_bindless_unregister) on_bindless_unregister(id);
    }
	UntrackImage(id);
	ImagePageTable::PageRange pages {};
	if (!ImagePageTable::TryGetPageRange(image.info.data.address, image.info.data.size, pages)) {
		EXIT("TextureCache: registered image is outside the guest address space\n");
	}
	ForEachPage(image.info.data.address, image.info.data.size, [this, id](uint64_t page) {
		auto* owners = m_image_page_table.Find(page);
		if (owners == nullptr || !owners->Erase(id)) {
			EXIT("TextureCache: image missing from page owner index\n");
		}
	});
	m_lru_cache.Free(image.lru_id);
	const auto accounted = image.AccountedSize();
	if (accounted > m_total_used_memory) {
		EXIT("TextureCache: image accounting underflow\n");
	}
	m_total_used_memory -= accounted;
	image.registered = false;
	InvalidateEmptyPages();
}

void TextureCache::DeleteImage(ImageId id) {
	auto* image = m_slot_images.try_get(id);
	if (image == nullptr || !image->registered) {
		return;
	}
	if (image->depth_id) {
		std::erase(m_slot_images[image->depth_id].stencil_ids, id);
	} else {
		// Detach first: deleting each association also unlinks it from its depth owner.
		for (const auto association: std::exchange(image->stencil_ids, {})) {
			FreeImage(association);
		}
	}
	if (image->IsGpuModified()) {
		EXIT("TextureCache: deleting a GPU-modified image without resolving its contents\n");
	}
	m_download_images.erase(id);
	// HTile clear states belong to a guest depth surface, not to an
	// individual D32/D32S8 native image. Retain states through the
	// variant switch while a depth owner of this surface is registered,
	// and drop them when the surface is finally retired.
	if (image->info.IsDepth() && !image->depth_id) {
		const uint64_t surface = image->info.data.address;
		bool retained = false;
		for (const auto other: FindImagesInRegion(surface, image->info.data.size, false)) {
			const auto* owner = m_slot_images.try_get(other);
			retained |= other != id && owner != nullptr && owner->registered &&
			            !owner->depth_id && owner->info.IsDepth() &&
			            owner->info.metadata.kind == ImageMetadataKind::Htile &&
			            owner->info.data.address == surface;
		}
		if (!retained) {
			std::erase_if(m_surface_metas, [&](const auto& metadata) {
				return metadata.second.type == MetaDataInfo::Type::HTile &&
				       metadata.second.depth_address == surface;
			});
		}
	}
	if (image->info.metadata.kind == ImageMetadataKind::Htile) {
		auto metadata = m_surface_metas.find(image->info.metadata.range.address);
		if (metadata != m_surface_metas.end() &&
		    metadata->second.type == MetaDataInfo::Type::HTile &&
		    metadata->second.owner == id) {
			metadata->second.owner = {};
		}
	}
	UnregisterImage(id);
	if (m_scheduler.Active()) {
		m_scheduler.DeferOperation([this, id] { m_slot_images.erase(id); });
	} else {
		m_slot_images.erase(id);
	}
}

void TextureCache::FreeImage(ImageId id) {
	auto& image = m_slot_images[id];
	if (image.IsGpuModified()) {
		image.ClearGpuModified();
	}
	DeleteImage(id);
}

void TextureCache::TouchImage(Image& image) {
	if (m_written_window.image && m_slot_images.try_get(m_written_window.image) == &image)
		m_written_window = {};
	if (image.registered) {
		m_lru_cache.Touch(image.lru_id, m_gc_tick);
	}
}

void TextureCache::MarkAsMaybeDirty(ImageId id, Image& image) {
	image.MarkMaybeCpuDirty();
	UntrackImage(id);
}

void TextureCache::TrackImage(ImageId id) {
	auto& image = m_slot_images[id];
	if (!image.registered) {
		return;
	}
	const auto image_begin = image.info.data.address;
	const auto image_end   = image.info.data.End();
	if (image_begin == image.track_addr && image_end == image.track_addr_end) {
		return;
	}
	if (!image.IsTracked()) {
		image.track_addr     = image_begin;
		image.track_addr_end = image_end;
		m_page_manager.UpdatePageWatchers<true>(image_begin, image.info.data.size);
		return;
	}
	if (image_begin < image.track_addr) {
		TrackImageHead(id);
	}
	if (image.track_addr_end < image_end) {
		TrackImageTail(id);
	}
}

void TextureCache::TrackImageHead(ImageId id) {
	auto& image = m_slot_images[id];
	if (!image.registered) {
		return;
	}
	const auto image_begin = image.info.data.address;
	if (image_begin == image.track_addr) {
		return;
	}
	if (!image.IsTracked() || image_begin > image.track_addr) {
		EXIT("TextureCache: invalid image head tracking range\n");
	}
	const auto size  = image.track_addr - image_begin;
	image.track_addr = image_begin;
	m_page_manager.UpdatePageWatchers<true>(image_begin, size);
}

void TextureCache::TrackImageTail(ImageId id) {
	auto& image = m_slot_images[id];
	if (!image.registered) {
		return;
	}
	const auto image_end = image.info.data.End();
	if (image_end == image.track_addr_end) {
		return;
	}
	if (!image.IsTracked() || image.track_addr_end > image_end) {
		EXIT("TextureCache: invalid image tail tracking range\n");
	}
	const auto address   = image.track_addr_end;
	const auto size      = image_end - address;
	image.track_addr_end = image_end;
	m_page_manager.UpdatePageWatchers<true>(address, size);
}

// A kept CPU-dirty array layer has already released its own page watches;
// subtracting the whole tracked span again would underflow PageManager counts.
void TextureCache::UntrackImage(ImageId id) {
	auto& image = m_slot_images[id];
	if (!image.IsTracked()) {
		image.kept_unwatched.clear();
		image.kept_gpu_layers.clear();
		return;
	}
	auto cursor = image.track_addr;
	const auto end = image.track_addr_end;
	auto holes = image.kept_unwatched;
	std::ranges::sort(holes, [](const GuestRange& a, const GuestRange& b) {
		return a.address < b.address;
	});
	image.track_addr     = 0;
	image.track_addr_end = 0;
	for (const auto& hole: holes) {
		if (hole.address >= end) break;
		if (hole.End() <= cursor) continue;
		if (cursor < hole.address) {
			m_page_manager.UpdatePageWatchers<false>(cursor, hole.address - cursor);
		}
		cursor = std::min(end, hole.End());
	}
	if (cursor < end) {
		m_page_manager.UpdatePageWatchers<false>(cursor, end - cursor);
	}
	image.kept_unwatched.clear();
	image.kept_gpu_layers.clear();
}

// Called only after the CPU-dirty slices have been refreshed. Reprotect just
// those slices; all other pages remained protected throughout the write.
void TextureCache::RestoreKeptTracking(ImageId id) {
	auto& image = m_slot_images[id];
	if (image.IsTracked()) {
		for (const auto& slice: image.kept_unwatched) {
			m_page_manager.UpdatePageWatchers<true>(slice.address, slice.size);
		}
	}
	image.kept_unwatched.clear();
	image.kept_gpu_layers.clear();
}

void TextureCache::UntrackImageHead(ImageId id) {
	auto&      image = m_slot_images[id];
	if (!image.kept_gpu_layers.empty() || !image.kept_unwatched.empty()) {
		// Partial unmap cannot be kept safely: downgrade to the legacy
		// whole-image refresh, releasing only watchers still registered.
		UntrackImage(id);
		return;
	}
	const auto begin = image.info.data.address;
	if (!image.IsTracked() || begin < image.track_addr) {
		return;
	}
	const auto address = Common::AlignDown(begin + TRACKER_PAGE_SIZE, TRACKER_PAGE_SIZE);
	const auto size    = address - begin;
	image.track_addr   = address;
	if (image.track_addr == image.track_addr_end) {
		MarkAsMaybeDirty(id, image);
	}
	if (size != 0) {
		m_page_manager.UpdatePageWatchers<false>(begin, size);
	}
}

void TextureCache::UntrackImageTail(ImageId id) {
	auto&      image = m_slot_images[id];
	if (!image.kept_gpu_layers.empty() || !image.kept_unwatched.empty()) {
		UntrackImage(id);
		return;
	}
	const auto end   = image.info.data.End();
	if (!image.IsTracked() || image.track_addr_end < end) {
		return;
	}
	const auto address   = Common::AlignDown(end, TRACKER_PAGE_SIZE);
	const auto size      = end - address;
	image.track_addr_end = address;
	if (image.track_addr == image.track_addr_end) {
		MarkAsMaybeDirty(id, image);
	}
	if (size != 0) {
		m_page_manager.UpdatePageWatchers<false>(address, size);
	}
}

void TextureCache::TrackImageDownload(ImageId id, Image& image) {
	if (m_readback_linear_images && !image.info.IsTiled() && !image.info.data.Empty()) {
		if (!image.IsGpuModified()) {
			EXIT("TextureCache: cannot enroll a non-GPU-owned image for download\n");
		}
		m_download_images.insert(id);
	}
}

TextureCache::ImageIds TextureCache::FindImagesInRegion(uint64_t address, uint64_t size,
                                                        bool page_overlap) const {
	address = Kernel::AddressFold::Fold(address); // guest -> host (kernel/addressFold.h)
	ImagePageTable::PageRange pages {};
	if (!ImagePageTable::TryGetPageRange(address, size, pages)) {
		return {};
	}

	uint32_t query_epoch = ++m_image_query_epoch;
	if (query_epoch == 0) {
		m_slot_images.ForEach([](ImageId, const Image& image) { image.query_epoch = 0; });
		query_epoch = ++m_image_query_epoch;
	}

	ImageIds result;
	ForEachPage(address, size, [&](uint64_t page) {
		const auto* owners = m_image_page_table.Find(page);
		if (owners == nullptr) {
			return;
		}
		owners->ForEach([&](ImageId id) {
			auto* image = m_slot_images.try_get(id);
			if (image == nullptr) {
				return;
			}
			if (image->query_epoch == query_epoch) {
				return;
			}
			image->query_epoch = query_epoch;
			if (image->Overlaps(address, size, page_overlap)) {
				result.push_back(id);
			}
		});
	});
	return result;
}

ImageId TextureCache::GetNullImage(const ImageDesc& desc) {
	// Old Android code cached every null image by format alone, created even
	// 1D/3D placeholders as 2D, and left their texels undefined. Some of the
	// shadow/lighting shaders do access null or nonresident T# descriptors.
	const auto type = desc.info.type == Prospero::ImageType::kColor1D ||
	                  desc.info.type == Prospero::ImageType::kColor3D
	                      ? desc.info.type : Prospero::ImageType::kColor2D;
	const bool depth_compare = (desc.info.pixel_format == vk::Format::eD16Unorm ||
	                            desc.info.pixel_format == vk::Format::eD32Sfloat) &&
	                           desc.view_info.aspect == vk::ImageAspectFlagBits::eDepth;
	// Preserve the existing all-shadow fallback for games which rely on it.
	// PPSA01341's U59 reference leaves KYTY_NULL_COMPARE_DEPTH disabled by
	// default: an unbound shadow map must not make every sample fail GREATER.
	// Its active lighting shaders use compare=4. Return depth zero for an
	// unbound D16 GREATER map, so a positive reference depth is unshadowed.
	// This is a real native clear of the null image, not a shader-pipeline
	// diagnostic or a forced dispatch; all valid shadow maps are untouched.
	constexpr auto clear_one_for_compare = [](bool depth, uint32_t funcs,
	                                         bool unshadow_greater) constexpr {
		constexpr uint32_t GreaterFamily = (1u << 0u) | (1u << 4u) | (1u << 6u);
		return depth && funcs != 0u && (funcs & ~GreaterFamily) == 0u &&
		       !(unshadow_greater && funcs == (1u << 4u));
	};
	static_assert(clear_one_for_compare(true, 1u << 4u, false));
	static_assert(!clear_one_for_compare(true, 1u << 4u, true));
	static_assert(clear_one_for_compare(true, 1u << 6u, true));
	static_assert(!clear_one_for_compare(false, 1u << 4u, true));
	const bool unshadow_greater = [] {
		const char* value = std::getenv("KYTY_DS_NULL_SHADOW_LIT");
		return value != nullptr && value[0] == '1' && value[1] == '\0';
	}();
	const bool compare_one =
	    clear_one_for_compare(depth_compare && desc.info.pixel_format == vk::Format::eD16Unorm,
	                          t_null_compare_funcs, unshadow_greater);
	const uint64_t key = static_cast<uint64_t>(desc.info.pixel_format) |
	                     (static_cast<uint64_t>(type) << 32u) |
	                     (static_cast<uint64_t>(compare_one ? 1u : 0u) << 40u);
	if (const auto found = m_null_images.find(key); found != m_null_images.end())
		return found->second;
	ImageInfo info {};
	info.pixel_format    = desc.info.pixel_format;
	info.guest_format    = desc.info.guest_format;
	info.type            = type;
	info.extent          = {1, 1, 1};
	info.resources       = {1, 1};
	info.pitch           = 1;
	info.bytes_per_block = std::max(desc.info.bytes_per_block, 1u);
	info.samples         = 1;
	info.tile_mode       = Prospero::TileMode::kLinear;
	info.mip_layout[0]   = {0, info.bytes_per_block, 1, 1};
	const auto id = InsertImage(info);
	m_null_images.emplace(key, id);
	auto& image = m_slot_images[id];
	auto& command = m_scheduler.Current();
	command.EndRendering(PassEnd::ImageCopy);
	image.Transit(vk::ImageLayout::eTransferDstOptimal,
	              vk::AccessFlagBits2::eTransferWrite, {}, command.Handle());
	if (depth_compare) {
		const vk::ClearDepthStencilValue value {compare_one ? 1.0f : 0.0f, 0u};
		const vk::ImageSubresourceRange range {vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1};
		command.Handle().clearDepthStencilImage(image.backing.image,
		    vk::ImageLayout::eTransferDstOptimal, &value, 1, &range);
	} else {
		const vk::ClearColorValue value {std::array<float, 4> {}};
		const vk::ImageSubresourceRange range {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		command.Handle().clearColorImage(image.backing.image,
		    vk::ImageLayout::eTransferDstOptimal, &value, 1, &range);
	}
	static std::atomic<uint32_t> count {0};
	if (count.fetch_add(1, std::memory_order_relaxed) < 16u) {
		Log::WriteToConsoleAndLog(fmt::format(
		    "[DS_NULL_TEXTURE] format={} depth={} clear_one={} funcs={}\n",
		    vk::to_string(desc.info.pixel_format), depth_compare ? 1u : 0u,
		    compare_one ? 1u : 0u, t_null_compare_funcs));
	}
	return id;
}

void TextureCache::ValidateImageDesc(const ImageDesc& desc) const {
	ImageOps::Validate(desc.info);
	if (desc.view_info.format == vk::Format::eUndefined || desc.view_info.level_count == 0 ||
	    desc.view_info.layer_count == 0 ||
	    desc.view_info.base_level >= desc.info.resources.levels ||
	    desc.view_info.level_count > desc.info.resources.levels - desc.view_info.base_level ||
	    (!desc.info.IsVolume() &&
	     (desc.view_info.base_layer >= desc.info.resources.layers ||
	      desc.view_info.layer_count > desc.info.resources.layers - desc.view_info.base_layer))) {
		EXIT("TextureCache: invalid image view description\n");
	}
	if (desc.type == BindingType::DepthTarget && !IsSupportedDepthTargetFormat(desc.info)) {
		EXIT("TextureCache: unsupported depth image description\n");
	}
	if (desc.type == BindingType::VideoOut && !IsSupportedVideoOutFormat(desc.info)) {
		EXIT("TextureCache: unsupported video-out image description\n");
	}
	if (desc.type == BindingType::VideoOut &&
	    desc.info.metadata.compression == VideoOutCompression::Unsupported) {
		EXIT("TextureCache: unsupported compressed video-out description\n");
	}
}

void TextureCache::PrepareImageCopy(Image& image) {
	if (image.IsCpuDirty()) {
		image.RefreshComplete();
	}
}

void TextureCache::MatchScale(Image& first, Image& second) {
	if (first.scaled == second.scaled) {
		return;
	}
	auto& scaled   = first.scaled ? first : second;
	auto& unscaled = first.scaled ? second : first;
	if (unscaled.CanScale()) {
		unscaled.SetScaled(true);
	} else {
		scaled.SetScaled(false);
	}
}

void TextureCache::RefreshCopySource(ImageId id) {
	auto& image = m_slot_images[id];
	RefreshImage(id);
	if (image.IsDefinitelyCpuDirty()) {
		EXIT("TextureCache: image copy source remained CPU-dirty after refresh\n");
	}
}

bool TextureCache::CopyD16(Image& destination, Image& source) {
	// Guest D16 may be represented as two-byte depth/color on one side and
	// four-byte D24/D32 host depth on the other. Detect by actual transfer
	// bytes rather than IsDepth(), which misses a D16-depth to D32-depth copy.
	const bool source_wide = DepthAspectTransferBytes(source.backing.format) == sizeof(uint32_t);
	const bool dest_wide = DepthAspectTransferBytes(destination.backing.format) == sizeof(uint32_t);
	if (source_wide == dest_wide) {
		return false;
	}
	auto& wide   = source_wide ? source : destination;
	auto& narrow = source_wide ? destination : source;
	if (wide.info.bytes_per_block != sizeof(uint16_t) ||
	    narrow.info.bytes_per_block != sizeof(uint16_t)) {
		return false;
	}
	EXIT_IF(source.backing.samples != 1 || destination.backing.samples != 1 ||
	        source.info.resources.levels != 1 || destination.info.resources.levels != 1 ||
	        source.info.extent != destination.info.extent ||
	        source.info.resources.layers != destination.info.resources.layers);

	const auto layers = wide.info.resources.layers;
	const uint64_t wide_slice = static_cast<uint64_t>(wide.info.pitch) *
	                            wide.info.extent.height * sizeof(uint32_t);
	const uint64_t narrow_slice = static_cast<uint64_t>(narrow.info.pitch) *
	                              narrow.info.extent.height * sizeof(uint16_t);
	EXIT_IF(layers == 0 || wide_slice > UINT64_MAX / layers ||
	        narrow_slice > UINT64_MAX / layers);

	const std::array wide_copies {
	    vk::BufferImageCopy {0,
	                         wide.info.pitch,
	                         wide.info.extent.height,
	                         {vk::ImageAspectFlagBits::eDepth, 0, 0, layers},
	                         {},
	                         wide.info.extent}};
	const std::array narrow_copies {
	    vk::BufferImageCopy {0,
	                         narrow.info.pitch,
	                         narrow.info.extent.height,
	                         {narrow.info.IsDepth() ? vk::ImageAspectFlagBits::eDepth
	                                                : vk::ImageAspectFlagBits::eColor,
	                          0, 0, layers},
	                         {},
	                         narrow.info.extent}};

	auto wide_buffer = m_tiler.GetScratchBuffer(wide_slice * layers);
	auto narrow_buffer = m_tiler.GetScratchBuffer(narrow_slice * layers, wide_buffer.buffer);
	const TileManager::D16Layout promote_layout {
	    .width               = wide.info.extent.width,
	    .height              = wide.info.extent.height,
	    .layers              = layers,
	    .source_row_stride   = static_cast<uint64_t>(narrow.info.pitch) * sizeof(uint16_t),
	    .target_row_stride   = static_cast<uint64_t>(wide.info.pitch) * sizeof(uint32_t),
	    .source_slice_stride = narrow_slice,
	    .target_slice_stride = wide_slice,
	};
	const bool d32 = DepthAspectTransferFormat(wide.backing.format) == vk::Format::eD32Sfloat;
	if (source_wide) {
		source.Download(wide_copies, wide_buffer.buffer, wide_buffer.offset, wide_buffer.size);
		m_tiler.ConvertD16(wide_buffer, narrow_buffer, TileManager::D16Direction::Demote, d32,
		                   {.width               = promote_layout.width,
		                    .height              = promote_layout.height,
		                    .layers              = promote_layout.layers,
		                    .source_row_stride   = promote_layout.target_row_stride,
		                    .target_row_stride   = promote_layout.source_row_stride,
		                    .source_slice_stride = promote_layout.target_slice_stride,
		                    .target_slice_stride = promote_layout.source_slice_stride});
		destination.Upload(narrow_copies, narrow_buffer.buffer, narrow_buffer.offset,
		                   narrow_buffer.size);
	} else {
		source.Download(narrow_copies, narrow_buffer.buffer, narrow_buffer.offset,
		                narrow_buffer.size);
		m_tiler.ConvertD16(narrow_buffer, wide_buffer, TileManager::D16Direction::Promote, d32,
		                   promote_layout);
		destination.Upload(wide_copies, wide_buffer.buffer, wide_buffer.offset,
		                   wide_buffer.size);
	}
	return true;
}

void TextureCache::CopyImage(ImageId destination_id, ImageId source_id) {
	RefreshCopySource(source_id);
	auto& destination = m_slot_images[destination_id];
	auto& source      = m_slot_images[source_id];
	TrackImage(destination_id);
	if (source.backing.samples != destination.backing.samples) {
		EXIT("TextureCache: cannot issue an unequal-sample image copy\n");
	}
	PrepareImageCopy(destination);
	if (source.IsBufferModified()) {
		if (source.info.data == destination.info.data) {
			destination.MarkBufferModified();
		}
		return;
	}
	const bool source_depth = source.info.IsDepth();
	const bool dest_depth   = destination.info.IsDepth();
	const bool direct_copy =
	    source.info.GetColorTransform() == destination.info.GetColorTransform() &&
	    (source.backing.image_type == destination.backing.image_type ||
	     (source.backing.image_type != vk::ImageType::e1D &&
	      destination.backing.image_type != vk::ImageType::e1D)) &&
	    (source.backing.format == destination.backing.format ||
	     (!source_depth && !dest_depth &&
	      vk::blockSize(source.backing.format) == vk::blockSize(destination.backing.format)));
	if (direct_copy) {
		MatchScale(source, destination);
		destination.CopyImage(source);
	} else {
		// Conversion copies address guest texels of both images.
		source.SetScaled(false);
		destination.SetScaled(false);
		if (!CopyD16(destination, source)) {
			if (source.backing.samples != 1 || destination.backing.samples != 1) {
				EXIT("TextureCache: cross-format multisample image copy is unsupported\n");
			}
			auto& copy_buffer = m_buffer_cache.GetUtilityBuffer(MemoryUsage::DeviceLocal);
			destination.CopyImageWithBuffer(source, copy_buffer, m_tiler);
		}
	}
	if (source.IsGpuModified()) {
		destination.MarkGpuModified();
	}
	destination.ClearBufferModified();
	NoteDsRadianceCache(m_scheduler.CurrentTick(), destination, "copy", source.info.data.address,
	                    source.ContentVersion());
}

void TextureCache::CopyStencil(ImageId destination_id, ImageId source_id) {
	// A resized D32S8 render target must carry its GPU-authored stencil plane.
	// CopyImage transfers depth only; without this, masks disappear on the next bind.
	auto& source = m_slot_images[source_id];
	const auto it = std::ranges::find_if(source.stencil_ids, [&](ImageId id) {
		return m_slot_images[id].info.data == source.info.stencil;
	});
	if (it == source.stencil_ids.end()) return;
	const auto source_stencil_id = *it;
	RefreshImage(source_stencil_id);
	auto& destination = m_slot_images[destination_id];
	destination.stencil_subresources = source.stencil_subresources;
	const auto stencil_id = AssociateStencil(destination_id, source.info.stencil);
	RefreshImage(stencil_id);
	destination.CopyImage(source, true);
	if (m_slot_images[source_stencil_id].IsGpuModified()) {
		TrackImage(stencil_id);
		CommitGpuWrite(m_slot_images[stencil_id]);
	}
}

void TextureCache::CopyImageMip(ImageId destination_id, ImageId source_id, uint32_t mip,
                                uint32_t layer) {
	RefreshCopySource(source_id);
	if (m_slot_images[destination_id].IsBufferModified()) {
		RefreshImage(destination_id);
	}
	auto& destination = m_slot_images[destination_id];
	auto& source      = m_slot_images[source_id];
	TrackImage(destination_id);
	if (source.IsBufferModified() || source.backing.samples != destination.backing.samples) {
		EXIT("TextureCache: invalid mip-copy ownership or sample count\n");
	}
	// Mip copies address guest texels of both images.
	source.SetScaled(false);
	destination.SetScaled(false);
	destination.CopyMip(source, mip, layer);
	if (source.IsGpuModified()) {
		destination.MarkGpuModified();
	}
}

ImageId TextureCache::ResolveDepthOverlap(const ImageInfo& requested, BindingType binding,
                                          ImageId cached_id, bool* probe_ok) {
	auto& cached = m_slot_images[cached_id];
	if ((!cached.info.IsDepth() && !requested.IsDepth()) ||
	    cached.info.tile_mode != requested.tile_mode) {
		return {};
	}
	const bool stencil_match = requested.HasStencil() == cached.info.HasStencil();
	const bool bpp_match     = requested.bytes_per_block == cached.info.bytes_per_block;
	// PPSA04264, PPSA04288
	// A partial view retains the entire matching array layout. HTile belongs to
	// the depth source, independently of the data slices copied into color storage.
	const bool retain_cached_layout =
	    requested.samples == 1 && cached.info.samples == 1 && cached.backing.samples == 1 &&
	    requested.bytes_per_block == cached.info.bytes_per_block &&
	    requested.data.address == cached.info.data.address &&
	    requested.data.size < cached.info.data.size && requested.extent == cached.info.extent &&
	    requested.resources.levels == 1 && cached.info.resources.levels == 1 &&
	    requested.resources.layers != 0 && cached.info.resources.layers != 0 &&
	    requested.resources.layers < cached.info.resources.layers &&
	    requested.type == cached.info.type && requested.pitch == cached.info.pitch &&
	    requested.mip_layout[0].offset == 0 &&
	    cached.info.mip_layout[0].offset == 0 &&
	    requested.mip_layout[0].size == requested.data.size &&
	    cached.info.mip_layout[0].size == cached.info.data.size &&
	    requested.data.size % requested.resources.layers == 0 &&
	    cached.info.data.size % cached.info.resources.layers == 0 &&
	    requested.data.size / requested.resources.layers ==
	        cached.info.data.size / cached.info.resources.layers &&
	    !requested.HasStencil() && !cached.info.HasStencil() && !requested.HasMetadata() &&
	    (cached.info.metadata.kind == ImageMetadataKind::None ||
	     cached.info.metadata.kind == ImageMetadataKind::Htile);
	// Reinterpret a depth backing as sampled colour only when both
	// descriptors cover the same guest bytes and subresource geometry.
	// Unrelated overlapping extents must never replace a GPU-authored depth.
	const bool full_raw_layout =
	    requested.data == cached.info.data &&
	    requested.resources == cached.info.resources;
	const bool raw_depth_texture =
	    binding == BindingType::Texture &&
	    cached.info.IsDepth() && !requested.IsDepth() &&
	    !cached.info.HasStencil() && !requested.HasStencil() &&
	    !requested.HasMetadata() && cached.backing.samples == 1 &&
	    cached.info.samples == 1 && requested.samples == 1 &&
	    bpp_match &&
	    requested.data.address == cached.info.data.address &&
	    requested.extent == cached.info.extent &&
	    requested.type == cached.info.type &&
	    requested.pitch == cached.info.pitch &&
	    (full_raw_layout || retain_cached_layout) &&
	    !IsSupportedSampledDepthFormat(cached.info.pixel_format, requested.pixel_format);
	// A padded pitch can alias an existing smaller depth backing at the
	// same base. Vulkan requires an attachment at least as large as the
	// requested render area; otherwise all uncovered pixels are undefined.
	const bool grown_depth_target = binding == BindingType::DepthTarget &&
	                                (requested.extent.width > cached.info.extent.width ||
	                                 requested.extent.height > cached.info.extent.height);
	bool recreate = cached.info.resources < requested.resources ||
	                requested.IsVolume() != cached.info.IsVolume();
	switch (binding) {
		case BindingType::Texture:
			recreate |= requested.IsDepth() && !cached.info.IsDepth();
			recreate |= raw_depth_texture;
			break;
		case BindingType::Storage: recreate |= cached.info.IsDepth(); break;
		case BindingType::RenderTarget: recreate |= cached.info.IsDepth(); break;
		case BindingType::DepthTarget:
			recreate |= !cached.info.IsDepth();
			recreate |= cached.info.IsDepth() && !(stencil_match && bpp_match);
			recreate |= grown_depth_target;
			break;
		case BindingType::VideoOut: recreate |= cached.info.IsDepth(); break;
	}
	if (!recreate) {
		return cached_id;
	}
	if (probe_ok) { *probe_ok = false; return {}; }
	RefreshImage(cached_id);
	auto info = requested;
	if (retain_cached_layout) {
		info.data       = cached.info.data;
		info.resources  = cached.info.resources;
		info.mip_layout          = cached.info.mip_layout;
		info.tiling              = cached.info.tiling;
		info.tiled_slice_stride  = cached.info.tiled_slice_stride;
		info.linear_slice_stride = cached.info.linear_slice_stride;
		info.first_tail_level    = cached.info.first_tail_level;
	}
	info.htile_initial_clear  = false;
	const auto replacement_id = InsertImage(info, cached_id);
	auto&      replacement    = m_slot_images[replacement_id];
	replacement.usage         = cached.usage;
	if (cached.binding.is_bound || cached.binding.is_target) {
		cached.binding.needs_rebind = true;
	}
	if (cached.backing.samples == replacement.backing.samples) {
		const bool copy_supported =
		    cached.backing.samples == 1 || cached.backing.format == replacement.backing.format ||
		    (!cached.info.IsDepth() && !replacement.info.IsDepth() &&
		     ImageViewOps::FormatsCompatible(cached.backing.format, replacement.backing.format));
		if (copy_supported) {
			// First import the entire destination from guest RAM, then overlay
			// only the GPU-authored common extent. Preserve padded rows.
			bool import_new_layers = false;
#if defined(__ANDROID__)
			static const bool astro_depth_growth = [] {
				std::string title;
				return Loader::SystemContentParamSfoGetString("TITLE_ID", &title) &&
				       AstroDepthArrayGrowth::EnabledTitle(title);
			}();
			import_new_layers = astro_depth_growth &&
			    replacement.info.metadata.compression == VideoOutCompression::Uncompressed &&
			    AstroDepthArrayGrowth::NeedsGuestImport(cached.info, replacement.info);
			if (import_new_layers) {
				static std::atomic_uint32_t count{0};
				const auto n = count.fetch_add(1,std::memory_order_relaxed)+1;
				if (n <= 16 || (n & (n-1)) == 0)
					Log::WriteToConsoleAndLog(fmt::format("[ASTRO_DEPTH_ARRAY_IMPORT] count={} address=0x{:x} src_layers={} dst_layers={} slice={} tick={}\n",
					    n, cached.info.data.address, cached.info.resources.layers, replacement.info.resources.layers,
					    cached.info.linear_slice_stride, m_scheduler.CurrentTick()));
			}
#endif
			AstroDepthArrayGrowth::ImportThenOverlay(
			    grown_depth_target || import_new_layers,
			    [&] { RefreshImage(replacement_id); },
			    [&] { CopyImage(replacement_id, cached_id); });
			if (binding == BindingType::DepthTarget && cached.info.IsDepth() &&
			    cached.info.HasStencil() && requested.HasStencil() &&
			    requested.stencil == cached.info.stencil &&
			    cached.backing.format == replacement.backing.format) {
				CopyStencil(replacement_id, cached_id);
			}
		} else {
			LOGF_COLOR(Log::Color::BrightYellow,
			           "TextureCache: unsupported cross-format multisample depth copy\n");
		}
	} else if (cached.backing.samples == 1 && replacement.backing.samples > 1 &&
	           replacement.info.IsDepth()) {
		RefreshCopySource(cached_id);
		if (cached.IsBufferModified() || cached.IsDefinitelyCpuDirty()) {
			EXIT("TextureCache: multisample depth conversion source is not native-current\n");
		}
		PrepareImageCopy(replacement);
		cached.SetScaled(false);
		m_blit_helper.ReinterpretColorAsMsDepth(cached, replacement);
		CommitGpuWrite(replacement);
	} else {
		LOGF_COLOR(Log::Color::BrightYellow,
		           "TextureCache: unsupported unequal-sample depth overlap copy (%u -> %u)\n",
		           cached.backing.samples, replacement.backing.samples);
	}
	NoteRecreate("depth-replace", requested, cached.info);
	FreeImage(cached_id);
	return replacement_id;
}

namespace BcAlias {

bool Matches(const ImageInfo& requested, const ImageInfo& cached) {
	return requested.guest_format != cached.guest_format &&
	       requested.IsBlock() != cached.IsBlock() &&
	       requested.tile_mode == cached.tile_mode &&
	       requested.bytes_per_block == cached.bytes_per_block &&
	       requested.samples == 1 && cached.samples == 1 &&
	       (requested.data != cached.data || requested.resources != cached.resources ||
	        requested.BlockExtent() != cached.BlockExtent()) &&
	       !TextureCache::SameBacking(cached, requested, false);
}

bool Publish(TextureCache& cache, Image& image) {
	if (!cache.CanDownload(image)) {
		return false;
	}
	// ObtainBuffer preserves padding and records ownership before the GPU-only transfer.
	auto [buffer, offset] =
	    cache.m_buffer_cache.ObtainBuffer(image.info.data.address, image.info.data.size, true);
	cache.DownloadImage(image, *buffer, offset, image.info.data.size, image.info.resources.levels);
	image.ClearGpuModified();
	image.MarkBufferModified();
	return true;
}

void Resolve(TextureCache& cache, ImageId cached_id, ImageId merged_id) {
	auto& cached = cache.m_slot_images[cached_id];
	auto* merged = merged_id ? &cache.m_slot_images[merged_id] : nullptr;
	// PS5 raw block images can span several packed BC mips. Transfer their complete
	// guest bytes, including tail padding, before retiring the incompatible backing.
	if (cached.SafeToDownload()) {
		if (merged && merged->SafeToDownload() && !Publish(cache, *merged)) {
			return;
		}
		if (!Publish(cache, cached)) {
			return;
		}
		if (merged) {
			merged->MarkBufferModified();
		}
	}
	cached.binding.needs_rebind |= cached.binding.is_bound || cached.binding.is_target;
	cache.FreeImage(cached_id);
}

} // namespace BcAlias

TextureCache::OverlapResult TextureCache::ResolveOverlap(const ImageInfo& requested,
                                                         BindingType binding, ImageId cached_id,
                                                         ImageId merged_id, bool* probe_ok) {
	auto owner = m_slot_images.try_get(cached_id);
	if (owner == nullptr || !owner->registered) {
		return {merged_id};
	}
	// In the Demon's Souls deferred-lighting chain, exact full-sized
	// single-mip surfaces at different guest bases must keep distinct
	// VkImages even if their padded allocation ranges overlap.
	// This applies to both color G-buffers AND to the two full depth
	// inputs (0x2831e0000 / 0x282b60000 in the supplied frame-280 log).
	// Do not split depth/stencil planes: their S8 records have depth_id,
	// and a depth target's own combined aspects share its native backing.
	if (ViewPlacementEnabled() && !owner->depth_id &&
	    requested.pixel_format != vk::Format::eS8Uint &&
	    owner->info.pixel_format != vk::Format::eS8Uint) {
		const auto surface = [](const ImageInfo& info) -> ViewPlacementPolicy::Surface {
			return {
			    .address = info.data.address, .size = info.data.size,
			    .width = info.extent.width, .height = info.extent.height,
			    .depth = info.extent.depth, .levels = info.resources.levels,
			    .layers = info.resources.layers,
			    .format = static_cast<uint32_t>(info.pixel_format),
			    .type = static_cast<uint32_t>(info.type),
			    .samples = info.samples,
			    .tile = static_cast<uint32_t>(info.tile_mode),
			    .depth_or_stencil = info.IsDepth() || info.HasStencil() ||
			        info.pixel_format == vk::Format::eS8Uint,
			};
		};
		const auto req = surface(requested);
		const auto old = surface(owner->info);
		const bool distinct_color =
		    !requested.IsDepth() && !owner->info.IsDepth() &&
		    !requested.HasStencil() && !owner->info.HasStencil() &&
		    ViewPlacementPolicy::KeepDistinct(req, old);
		// Only a full sampled depth descriptor may be kept independent of
		// another full native depth image. Attachment reuse / stencil
		// association / reinterpreted color-storage paths remain unchanged.
		const bool distinct_depth = binding == BindingType::Texture &&
		    requested.IsDepth() && owner->info.IsDepth() &&
		    ViewPlacementPolicy::KeepDistinctDepth(req, old, true);
		// A sampled R32 or D32 depth view can have a different Vulkan
		// format from the D32/S8 target. The older strict depth check missed
		// the first PPSA01341 depth input at both 1600x900 and 2560x1440.
		// Prove depth compatibility and element size before separating it
		// from the other full depth target at a different guest base.
		const bool distinct_sampled_depth = binding == BindingType::Texture &&
		    owner->info.IsDepth() &&
		    !requested.HasStencil() && !requested.HasMetadata() &&
		    requested.bytes_per_block == owner->info.bytes_per_block &&
		    IsSupportedSampledDepthFormat(owner->info.pixel_format, requested.pixel_format) &&
		    ViewPlacementPolicy::KeepDistinctSampledDepth(req, old);
		if (distinct_color || distinct_depth || distinct_sampled_depth)
		    return {merged_id};
	}
	if (BcAlias::Matches(requested, owner->info) && !owner->IsCpuDirty()) {
		if (probe_ok) { *probe_ok = false; return {}; }
		BcAlias::Resolve(*this, cached_id, merged_id);
		return {merged_id};
	}
	auto&      cached       = *owner;
	const auto current_tick = m_scheduler.CurrentTick();
	const bool safe_to_delete =
	    current_tick - std::min(current_tick, cached.tick_accessed_last) > NumFramesBeforeRemoval;

	// Wolverine dynamically changes resolution repeatedly at one guest render-target
	// address. The normal 32-frame safety window retains every old extent, and the
	// host VMA working set reaches 11+ GiB in one frame despite a 4.6-GiB budget.
	// A newly bound colour target replaces the *same guest address*: its prior
	// differently sized backing cannot remain the authoritative texture.
	// The previously unbound-only condition misses Wolverine's actual failure:
	// the material bindless table keeps old 4K/3K/2K extents bound while the
	// game reuses the same guest RT address. At critical budget pressure, first
	// finish previous GPU commands, preserve any GPU-authored bytes, invalidate
	// the bindless table, and ONLY THEN retire obsolete same-address backing.
	// Active render attachments and images with unrecoverable writes are excluded.
	const char* alias_env = std::getenv("KYTY_WOLVERINE_RT_ALIAS_RECLAIM");
	const bool reclaim_alias = alias_env != nullptr && alias_env[0] == '1' &&
	                           alias_env[1] == '\0' &&
	    binding == BindingType::RenderTarget && cached.usage.render_target &&
	    !cached.usage.video_out && !cached.info.IsDepth() && !requested.IsDepth() &&
	    requested.data.address == cached.info.data.address &&
	    requested.extent != cached.info.extent &&
	    requested.type == cached.info.type &&
	    requested.samples == cached.info.samples &&
	    requested.pixel_format == cached.info.pixel_format &&
	    requested.tile_mode == cached.info.tile_mode &&
	    requested.metadata.compression == VideoOutCompression::Uncompressed &&
	    cached.info.metadata.compression == VideoOutCompression::Uncompressed &&
	    !cached.binding.is_target &&
	    !cached.depth_id && cached.stencil_ids.empty() &&
	    cached.kept_gpu_layers.empty() && cached.kept_unwatched.empty();
	if (reclaim_alias) {
		if (probe_ok) { *probe_ok = false; return {}; }
		const bool was_bound = cached.binding.is_bound;
		const bool was_bindless = cached.bindless_pinned;
		const bool gpu_owned = cached.IsGpuModified();
		const uint64_t old_bytes = cached.AccountedSize();
		const uint32_t old_width = cached.info.extent.width;
		const uint32_t old_height = cached.info.extent.height;
		const bool over_budget = m_budget_mode && m_scheduler.Active() &&
		    m_graphics.GetLiveDeviceMemory() >= m_pressure_gc_memory;
		// Do not force turnover of live aliases at ordinary residency levels.
		// Under pressure this is a *replacement* at an identical guest address,
		// unlike generic cache eviction of a potentially live texture.
		if (!over_budget && (was_bound || was_bindless)) return {merged_id};
		if (gpu_owned && (!cached.SafeToDownload() || !CanDownload(cached))) {
			static std::atomic_uint32_t denied {0};
			if (denied.fetch_add(1, std::memory_order_relaxed) < 36u)
				Log::WriteToConsoleAndLog(fmt::format(
				    "[WOL_RT_ALIAS_PROTECTED] addr=0x{:x} size={}MiB "
				    "bound={} bindless={} gpu_owned=1 reason=no_safe_readback\n",
				    cached.info.data.address, old_bytes / GpuBudget::MiB,
				    was_bound ? 1 : 0, was_bindless ? 1 : 0));
			return {merged_id};
		}
		// An UPDATE_AFTER_BIND descriptor cannot be rewritten while an older
		// submitted command still samples it. Drain before invalidating its slot.
		if (was_bound || was_bindless || gpu_owned) m_scheduler.Finish();
		uint32_t readback_windows = 0;
		if (gpu_owned) {
			auto& staging = m_buffer_cache.GetUtilityBuffer(MemoryUsage::Download);
			const uint64_t capacity = std::min<uint64_t>(staging.Size(), 32u * GpuBudget::MiB);
			bool complete = false;
			if (cached.info.data.size <= capacity) {
				complete = DownloadImageMemory(cached_id);
				if (complete) m_scheduler.Finish();
			} else if (capacity && CanDownloadInChunks(cached, capacity)) {
				// Each window waits for its own writeback; original guest bytes
				// remain protected until EVERY window completes.
				for (uint32_t i = 0; i < 64 && !complete; ++i) {
					const auto before = m_written_window;
					complete = DownloadImageMemoryChunk(cached_id, capacity);
					++readback_windows;
					if (!complete && before.image == m_written_window.image &&
					    before.version == m_written_window.version &&
					    before.level == m_written_window.level &&
					    before.layer == m_written_window.layer &&
					    before.row == m_written_window.row) break;
				}
			}
			if (!complete) {
				static std::atomic_uint32_t incomplete {0};
				if (incomplete.fetch_add(1, std::memory_order_relaxed) < 36u)
					Log::WriteToConsoleAndLog(fmt::format(
					    "[WOL_RT_ALIAS_PROTECTED] addr=0x{:x} size={}MiB "
					    "bound={} bindless={} reason=readback_incomplete windows={}\n",
					    cached.info.data.address, old_bytes / GpuBudget::MiB,
					    was_bound ? 1 : 0, was_bindless ? 1 : 0,
					    readback_windows));
				return {merged_id};
			}
		}
		const uint64_t live_before = m_graphics.GetLiveDeviceMemory();
		cached.binding.needs_rebind |= was_bound || was_bindless;
		NoteRecreate("wolverine-dynamic-resolution-retire", requested, cached.info);
		FreeImage(cached_id); // includes BindlessTable::OnImageUnregistered
		// Deferred Vulkan image destruction must actually return residency
		// before the subsequent resolution sweep allocates another image.
		if (m_scheduler.Active() && (over_budget || old_bytes >= 8u * GpuBudget::MiB))
			m_scheduler.Finish();
		const uint64_t live_after = m_graphics.GetLiveDeviceMemory();
		static std::atomic_uint32_t reports {0};
		if (reports.fetch_add(1, std::memory_order_relaxed) < 96u)
			Log::WriteToConsoleAndLog(fmt::format(
			    "[WOL_RT_ALIAS_RETIRED] addr=0x{:x} old={}x{} new={}x{} "
			    "old={}MiB before={}MiB after={}MiB bound={} bindless={} "
			    "gpu_written={} windows={}\n",
			    requested.data.address, old_width, old_height,
			    requested.extent.width, requested.extent.height,
			    old_bytes / GpuBudget::MiB, live_before / GpuBudget::MiB,
			    live_after / GpuBudget::MiB,
			    was_bound ? 1 : 0, was_bindless ? 1 : 0,
			    gpu_owned ? 1 : 0, readback_windows));
		return {merged_id};
	}

	const uint32_t requested_block = requested.bytes_per_block * requested.samples;
	const uint32_t cached_block    = cached.info.bytes_per_block * cached.info.samples;
	if (requested.data.address == cached.info.data.address &&
	    requested.BlockExtent() == cached.info.BlockExtent() && requested_block == cached_block) {
		if (const auto depth_id = ResolveDepthOverlap(requested, binding, cached_id, probe_ok)) {
			return {depth_id};
		}
		if (probe_ok && !*probe_ok) return {};
		// Equal pitch does not imply equal mip placement: a changed extent can move
		// a level into or out of the mip tail. These are separate guest layouts.
		if (requested.tile_mode != cached.info.tile_mode ||
		    (requested.resources == cached.info.resources &&
		     !std::equal(requested.mip_layout.begin(), requested.mip_layout.end(),
		                 cached.info.mip_layout.begin(),
		                 [](const ImageMipInfo& left, const ImageMipInfo& right) {
			                 return left.offset == right.offset && left.size == right.size &&
			                        left.pitch == right.pitch && left.height == right.height &&
			                        left.tail_x == right.tail_x && left.tail_y == right.tail_y &&
			                        left.surface_z == right.surface_z;
		                 }))) {
			if (safe_to_delete) {
				if (probe_ok) { *probe_ok = false; return {}; }
				NoteRecreate("layout-free", requested, cached.info);
				FreeImage(cached_id);
			}
			return {merged_id};
		}
		if (requested.GetColorTransform() != cached.info.GetColorTransform()) {
			if (probe_ok) { *probe_ok = false; return {}; }
			NoteRecreate("expand-color-transform", requested, cached.info);
			return {ExpandImage(requested, cached_id)};
		}
		if (requested.IsBlock() && !cached.info.IsBlock()) {
			if (probe_ok) { *probe_ok = false; return {}; }
			NoteRecreate("expand-block", requested, cached.info);
			return {ExpandImage(requested, cached_id)};
		}
		// Volume depth is not an array-layer count. A larger depth can retain the
		// same block-slice layout while requiring a larger native image.
		if ((requested.IsVolume() || cached.info.IsVolume()) &&
		    (requested.data.size == cached.info.data.size ||
		     (requested.type == cached.info.type && requested.resources == cached.info.resources &&
		      requested.extent.width == cached.info.extent.width &&
		      requested.extent.height == cached.info.extent.height &&
		      requested.extent.depth > cached.info.extent.depth))) {
			if (probe_ok) { *probe_ok = false; return {}; }
			NoteRecreate("expand-volume", requested, cached.info);
			return {ExpandImage(requested, cached_id)};
		}
		// PPSA08394
		// A view cannot change the native image type or grow its extent.
		if (requested.data.size == cached.info.data.size &&
		    requested.resources == cached.info.resources &&
		    ImageViewOps::FormatsCompatible(cached.info.pixel_format, requested.pixel_format) &&
		    (requested.type != cached.info.type
		         ? requested.extent == cached.info.extent
		         : requested.extent.width > cached.info.extent.width &&
		               requested.extent.height >= cached.info.extent.height &&
		               requested.extent.depth >= cached.info.extent.depth)) {
			if (probe_ok) { *probe_ok = false; return {}; }
			NoteRecreate("expand-view", requested, cached.info);
			return {ExpandImage(requested, cached_id)};
		}
		// PS5 mip tails can expose more levels without increasing the guest allocation.
		if (requested.pixel_format == cached.info.pixel_format &&
		    requested.type == cached.info.type && requested.resources > cached.info.resources &&
		    (requested.data.size > cached.info.data.size ||
		     (requested.data.size == cached.info.data.size &&
		      requested.extent == cached.info.extent &&
		      cached.info.resources.levels > 1 &&
		      requested.resources.layers == cached.info.resources.layers))) {
			if (probe_ok) { *probe_ok = false; return {}; }
			NoteRecreate("expand-mips", requested, cached.info);
			return {ExpandImage(requested, cached_id)};
		}
		if (requested.type != cached.info.type) {
			return {merged_id};
		}
		if (requested.pixel_format != cached.info.pixel_format ||
		    requested.data.size <= cached.info.data.size) {
			const auto result_id = merged_id ? merged_id : cached_id;
			const auto result    = m_slot_images.try_get(result_id);
			return {result != nullptr && ImageViewOps::FormatsCompatible(result->info.pixel_format,
			                                                             requested.pixel_format)
			            ? result_id
			            : ImageId {}};
		}
		if (probe_ok) { *probe_ok = false; return {}; }
		EXIT("TextureCache: unresolvable equal-address image overlap, address=0x%016" PRIx64
		     " requested=%ux%u "
		     "cached=%ux%u requested_size=0x%016" PRIx64 " cached_size=0x%016" PRIx64
		     " type=%u/%u tile=%u/%u\n",
		     requested.data.address, requested.resources.levels, requested.resources.layers,
		     cached.info.resources.levels, cached.info.resources.layers, requested.data.size,
		     cached.info.data.size, static_cast<uint32_t>(requested.type),
		     static_cast<uint32_t>(cached.info.type), static_cast<uint32_t>(requested.tile_mode),
		     static_cast<uint32_t>(cached.info.tile_mode));
	}

	const int32_t requested_mip = requested.MipOf(cached.info);
	if (requested_mip >= 0) {
		const int32_t layer = requested.SliceOf(cached.info, requested_mip);
		return {cached_id, requested_mip, layer};
	}

	const int32_t mip = cached.info.MipOf(requested);
	if (mip >= 0) {
		const int32_t layer = cached.info.SliceOf(requested, mip);
		if (probe_ok) { *probe_ok = false; return {}; }
		if (!merged_id) {
			NoteRecreate("expand-mip-of", requested, cached.info);
			return {ExpandImage(requested, cached_id)};
		}
		cached.binding.needs_rebind |= cached.binding.is_bound || cached.binding.is_target;
		m_slot_images[merged_id].binding.is_target |= cached.binding.is_target;
		CopyImageMip(merged_id, cached_id, static_cast<uint32_t>(mip),
		             static_cast<uint32_t>(layer));
		NoteRecreate("merge-mip", requested, cached.info);
		FreeImage(cached_id);
		return {merged_id};
	}
	if (requested.data.address >= cached.info.data.address && safe_to_delete) {
		if (probe_ok) { *probe_ok = false; return {}; }
		NoteRecreate("partial-free", requested, cached.info);
		FreeImage(cached_id);
	}
	return {merged_id};
}

ImageId TextureCache::ExpandImage(const ImageInfo& info, ImageId source_id) {
	RefreshCopySource(source_id);
	const auto expanded_id = InsertImage(info, source_id, m_slot_images[source_id].scaled);
	auto&      source      = m_slot_images[source_id];
	if (source.binding.is_bound || source.binding.is_target) {
		source.binding.needs_rebind = true;
	}
	InitializeImage(expanded_id);
	const int32_t mip = source.info.MipOf(info);
	const int32_t layer = source.info.SliceOf(info, mip);
	if (layer >= 0) {
		CopyImageMip(expanded_id, source_id, static_cast<uint32_t>(mip),
		             static_cast<uint32_t>(layer));
	} else {
		CopyImage(expanded_id, source_id);
	}
	FreeImage(source_id);
	return expanded_id;
}

bool TextureCache::CanDownload(const Image& image) const {
	const auto& info = image.info;
	if (info.samples != 1 || image.backing.samples != 1 || info.resources.layers == 0 ||
	    info.data.size % info.resources.layers != 0) {
		return false;
	}
	if (UploadBinding(image) == BindingType::DepthTarget) {
		return IsSupportedDepthPlaneReadback(info) &&
		       Prospero::NumBytesPerElement(info.guest_format) == info.bytes_per_block;
	}
	return info.metadata.compression == VideoOutCompression::Uncompressed &&
	       (!info.IsTiled() || !Prospero::IsFmaskTextureFormat(info.guest_format)) &&
	       info.LinearSize() != 0;
}

// --perf-stats: classify uploads of AvPlayer video frames (race with the decoder write, or a
// frame whose sampled luma is entirely black) to pin down black flashes during video playback.
void TextureCache::NoteVideoUpload(const Image& image) {
	const auto address = image.info.data.address;
	const auto size    = image.info.data.size;
	if (!Libs::Audio::AvPlayer::IsVideoBuffer(address, size)) {
		return;
	}
	Common::PerfStats::Count(Common::PerfStats::Counter::VideoUploads);
	static std::atomic_uint32_t s_logged = 0;
	if (Libs::Audio::AvPlayer::VideoBufferBeingWritten(address, size)) {
		Common::PerfStats::Count(Common::PerfStats::Counter::VideoUploadRaces);
		if (s_logged.fetch_add(1, std::memory_order_relaxed) < 8) {
			LOGF("TextureCache: video frame at 0x%016" PRIx64 " uploaded while AvPlayer was still "
			     "writing it\n",
			     address);
		}
	}
	// Sample the first plane (luma for NV12): black video is 16 (limited) or 0 (full range).
	const auto* bytes = reinterpret_cast<const uint8_t*>(address);
	constexpr uint32_t kSamples = 64;
	const auto         span     = std::max<uint64_t>(size * 2 / 3, kSamples);
	bool               black    = true;
	for (uint32_t i = 0; i < kSamples && black; i++) {
		const auto value = bytes[span * i / kSamples];
		black            = value == 16 || value == 0;
	}
	if (black) {
		Common::PerfStats::Count(Common::PerfStats::Counter::VideoBlackUploads);
		if (s_logged.fetch_add(1, std::memory_order_relaxed) < 8) {
			LOGF("TextureCache: video frame at 0x%016" PRIx64 " (%" PRIu64
			     " bytes) uploaded all black\n",
			     address, size);
		}
	}
}

// Given a single-mip array's detiled source layout, upload only slices whose
// CPU bytes changed. Every other slice stays GPU-owned, as on the console.
// A combined buffer-image region may cover all layers, so split it into
// independent one-layer regions with the correct linear staging offset.
static void RetainGpuArraySlices(std::vector<vk::BufferImageCopy>& copies,
                                 const Image& image, uint64_t staging_slice_stride) {
	if (image.kept_gpu_layers.empty() || image.IsBufferModified()) return;
	EXIT_IF(image.info.resources.levels != 1 ||
	        image.kept_gpu_layers.size() != image.info.resources.layers ||
	        staging_slice_stride == 0);
	std::vector<vk::BufferImageCopy> selected;
	for (const auto& region: copies) {
		EXIT_IF(region.imageSubresource.mipLevel != 0);
		for (uint32_t layer = 0; layer < region.imageSubresource.layerCount; ++layer) {
			const uint32_t index = region.imageSubresource.baseArrayLayer + layer;
			EXIT_IF(index >= image.kept_gpu_layers.size());
			if (!image.kept_gpu_layers[index]) continue;
			auto partial = region;
			partial.imageSubresource.baseArrayLayer = index;
			partial.imageSubresource.layerCount = 1;
			partial.bufferOffset += static_cast<uint64_t>(layer) * staging_slice_stride;
			selected.push_back(partial);
		}
	}
	EXIT_IF(selected.empty());
	copies = std::move(selected);
}

void TextureCache::UploadImage(Image& image, Buffer& source, uint64_t source_offset) {
    DemonsPrelightTrace::Cache(m_scheduler.CurrentTick(),image,"upload_record",source_offset);
    if(Config::GetShaderDumpFolder().filename()=="ds-lighting-dumps" &&
       image.info.data.address==0x208a30000ull){
        Log::WriteToConsoleAndLog(fmt::format("[DS_DISCARD_UPLOAD] guest=0x{:x} bytes={} version={} cpu_dirty={} buffer_modified={} source_offset={}\n",
            image.info.data.address,image.info.data.size,image.ContentVersion(),image.IsCpuDirty(),image.IsBufferModified(),source_offset));
    }
	Common::PerfStats::Count(Common::PerfStats::Counter::ImageUploadBytes, image.info.data.size);
	if (Common::PerfStats::Enabled()) {
		NoteVideoUpload(image);
	}
	auto& destination = image.depth_id ? m_slot_images[image.depth_id] : image;
	const auto& info        = image.info;
	const auto  binding     = image.depth_id ? BindingType::DepthTarget : UploadBinding(image);
	// Buffer copies address guest texels and overwrite the whole image; a scaled target takes
	// the uploaded contents back up so an attachment bind that refreshes it keeps its pass size.
	const bool was_scaled = destination.scaled;
	destination.SetScaled(false, /*preserve=*/!image.kept_gpu_layers.empty() && !image.IsBufferModified());
	const auto restore_scale = [&destination, was_scaled] {
		if (was_scaled) {
			destination.SetScaled(true);
		}
	};
	if (binding != BindingType::DepthTarget) {
		if ((binding == BindingType::RenderTarget || binding == BindingType::VideoOut) &&
		    (info.resources.layers == 0 || info.data.size % info.resources.layers != 0 ||
		     info.samples != 1 || image.backing.samples != 1)) {
			EXIT("TextureCache: invalid color-attachment upload\n");
		}
		if (binding == BindingType::VideoOut &&
		    info.metadata.compression != VideoOutCompression::Uncompressed) {
			EXIT("TextureCache: invalid video-out upload\n");
		}
		const auto linear = m_tiler.Detile(source.Handle(), source_offset, info);
		auto copies = info.BufferCopies(linear.offset);
		RetainGpuArraySlices(copies, image, info.linear_slice_stride);
		destination.Upload(copies, linear.buffer, linear.offset, linear.size);
		restore_scale();
		return;
	}

	if (info.samples != 1 || destination.backing.samples != 1 ||
	    info.resources.layers == 0 || info.data.size % info.resources.layers != 0 ||
	    Prospero::NumBytesPerElement(info.guest_format) != info.bytes_per_block) {
		EXIT("TextureCache: invalid depth upload\n");
	}
	const auto layers          = info.resources.layers;
	const auto full_slice_size = info.linear_slice_stride;
	auto       linear          = m_tiler.Detile(source.Handle(), source_offset, info);
	auto       copies          = info.BufferCopies(linear.offset);
	if (image.depth_id) {
		for (auto& copy: copies) {
			copy.imageSubresource.baseArrayLayer += image.stencil_subresources.base_layer;
		}
	}
	const auto transfer_bytes = image.depth_id ? 1u : DepthAspectTransferBytes(info.pixel_format);
	uint64_t staging_slice_stride = info.linear_slice_stride;
	if (transfer_bytes != info.bytes_per_block) {
		const uint64_t texels_per_slice = static_cast<uint64_t>(info.pitch) * info.extent.height;
		EXIT_NOT_IMPLEMENTED(info.bytes_per_block != sizeof(uint16_t) ||
		                     transfer_bytes != sizeof(uint32_t) || texels_per_slice > UINT32_MAX ||
		                     texels_per_slice > UINT64_MAX / transfer_bytes);
		const uint64_t transfer_slice = texels_per_slice * transfer_bytes;
		staging_slice_stride = transfer_slice;
		EXIT_NOT_IMPLEMENTED(transfer_slice > UINT64_MAX / layers);
		auto promoted = m_tiler.GetScratchBuffer(transfer_slice * layers, linear.buffer);
		m_tiler.ConvertD16(
		    linear, promoted, TileManager::D16Direction::Promote,
		    info.pixel_format == vk::Format::eD32SfloatS8Uint,
		    {.width               = info.extent.width,
		     .height              = info.extent.height,
		     .layers              = layers,
		     .source_row_stride   = static_cast<uint64_t>(info.pitch) * sizeof(uint16_t),
		     .target_row_stride   = static_cast<uint64_t>(info.pitch) * sizeof(uint32_t),
		     .source_slice_stride = full_slice_size,
		     .target_slice_stride = transfer_slice});
		linear = promoted;
		copies.resize(1);
		copies[0].bufferOffset      = linear.offset;
		copies[0].bufferRowLength   = info.pitch;
		copies[0].bufferImageHeight = info.extent.height;
		copies[0].imageSubresource  = {vk::ImageAspectFlagBits::eDepth, 0, 0, layers};
		copies[0].imageExtent       = info.extent;
	}
	RetainGpuArraySlices(copies, image, staging_slice_stride);
	destination.Upload(copies, linear.buffer, linear.offset, linear.size);
	restore_scale();
}

void TextureCache::InitializeImage(ImageId id) {
	auto& image = m_slot_images[id];
	if (image.info.data.Empty()) {
		return;
	}
	TrackImage(id);
	if (image.info.metadata.compression != VideoOutCompression::Uncompressed) {
		if (image.IsCpuDirty()) {
			image.RefreshComplete();
		}
		return;
	}
	if (image.info.samples > 1) {
		return;
	}
	const bool upload = image.IsBufferModified() || image.IsCpuDirty();
	if (upload) {
		NoteDsRadianceCache(m_scheduler.CurrentTick(), image, "upload");
		const auto [source, source_offset] =
		    m_buffer_cache.ObtainBufferForImage(image.info.data.address, image.info.data.size);
		if (source == nullptr) {
			EXIT("TextureCache: failed to obtain image upload source\n");
		}
		UploadImage(image, *source, source_offset);
		image.ClearBufferModified();
	}
	if (image.IsCpuDirty()) {
		image.RefreshComplete();
	}
	// Reprotect only the slices released for their CPU upload after the data
	// is on the GPU; all other guest shadow-map layers remained watched.
	if (!image.kept_gpu_layers.empty() || !image.kept_unwatched.empty()) RestoreKeptTracking(id);
}

// Whether every byte of data equals code, comparing eight bytes at a time.
static bool UniformBytes(const uint8_t* data, size_t size, uint8_t code) {
	const uint64_t pattern = uint64_t {code} * 0x0101010101010101ull;
	size_t         i       = 0;
	for (; i + sizeof(uint64_t) <= size; i += sizeof(uint64_t)) {
		uint64_t word = 0;
		std::memcpy(&word, data + i, sizeof(word));
		if (word != pattern) {
			return false;
		}
	}
	for (; i < size; i++) {
		if (data[i] != code) {
			return false;
		}
	}
	return true;
}

void TextureCache::MaterializeColorClear(ImageId id, const ImageDesc& desc,
                                       uint32_t metadata_base_layer) {
	if (desc.info.metadata.kind != ImageMetadataKind::Dcc &&
	    desc.info.metadata.kind != ImageMetadataKind::Cmask) {
		return;
	}
	const auto range = desc.info.metadata.range;
	{
		std::scoped_lock lock {m_lock};
		auto& image         = m_slot_images[id];
		image.info.metadata = desc.info.metadata;
		// Native color metadata must not retain a reused HTile/CMask/FMask clear flag.
		m_surface_metas.erase(range.address);
		if (range.size != 0) {
			auto& known = m_color_metadata_ranges[range.address];
			known       = std::max(known, range.size);
		}
		if (range.size == 0 || desc.info.resources.levels != 1) {
			return;
		}
	}
	const auto layers = desc.info.TransferLayers();
	// These one-mip surfaces use complete 4 KiB color metadata blocks.
	constexpr uint64_t MetadataBlockSize = 0x1000;
	if (!range.Valid() || range.address % MetadataBlockSize != 0 || layers == 0 ||
	    range.size % layers != 0 || (range.size / layers) % MetadataBlockSize != 0) {
		EXIT("TextureCache: color metadata slices must contain aligned 4 KiB blocks\n");
	}
	const auto& view           = desc.view_info;
	const bool  volume_texture = desc.info.IsVolume() && view.type == vk::ImageViewType::e3D;
	const auto  first          = volume_texture ? 0u : metadata_base_layer;
	const auto  image_first    = volume_texture ? 0u : view.base_layer;
	const auto  count          = volume_texture ? desc.info.extent.depth : view.layer_count;
	if (first >= layers || count > layers - first) {
		EXIT("TextureCache: color view exceeds its native metadata slices\n");
	}
    // UFC6: only the selected metadata slices are consumed. A CMASK
    // for which zero cannot decode has no other supported clear code.
    static const bool ufc=[] {
        const char* v=std::getenv("KYTY_UFC6_PERF");
        return v && std::strcmp(v,"1")==0;
    }();
    const auto slice_size = range.size / layers;
    if (ufc && desc.info.metadata.kind==ImageMetadataKind::Cmask) {
        vk::ClearColorValue candidate{};
        if (!DecodeColorClear(desc,0,candidate)) return;
    }
    if (ufc && count==0) return;
    const auto read_address=ufc ? range.address+slice_size*first : range.address;
    const auto read_bytes=ufc ? slice_size*count : range.size;
    // #982: actual zero clears, not no-op scans, dominate measured waits.
    // Full single-subresource clears never load old pixels. Only the exact
    // legacy buffer version supplies metadata; no conditional alias adoption.
    if(ufc && count==1 && !volume_texture && desc.type!=BindingType::VideoOut &&
       view.base_level==0 && view.level_count==1 && image_first==0) {
        bool whole_image=false;
        {
            std::scoped_lock lock{m_lock};
            const auto& image=m_slot_images[id];
            whole_image=!image.depth_id && !image.info.IsDepth() && !image.info.HasStencil() &&
                !image.info.IsVolume() && image.info.resources.levels==1 && image.backing.layers==1;
        }
        vk::ClearValue clear{};
        if(whole_image && DecodeColorClear(desc,0,clear.color) &&
           m_buffer_cache.TryExpandCertifiedColorZero(read_address,read_bytes)) {
            {
                std::scoped_lock lock{m_lock};
                ClearImage(m_scheduler.Current(),id,view.format,
                    {vk::ImageAspectFlagBits::eColor,0,1,0,1},clear);
            }
            static thread_local uint64_t hits=0;
            const auto n=++hits;
            if(n<=8 || (n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
                "[UFC6_COLOR_REAL_CLEAR] count={} bytes={}\n",n,read_bytes));
            return;
        }
    }
    // #984: all measured zero-clear fallbacks select one slice. For a
    // certified partial view, publish the exact old zero keys, then execute
    // the SAME clear and expanded-key publication as the legacy path.
    // No backing scan, conditional image adoption, or GPU readback.
    if(ufc && count==1 && desc.type!=BindingType::VideoOut && !volume_texture &&
       read_bytes<=65536) {
        vk::ClearValue clear{};
        const bool decodes=DecodeColorClear(desc,0,clear.color);
        if(GpuColorMetadataPolicy::MaterializeCertifiedZeroSlice(decodes,
            [&]{return m_buffer_cache.TryExpandCertifiedColorZero(read_address,read_bytes,false);},
            [&]{
                std::scoped_lock lock{m_lock};
                const auto& image=m_slot_images[id];
                const bool depth=image.info.IsDepth();
                if(depth)clear.depthStencil={clear.color.float32[0],0u};
                ClearImage(m_scheduler.Current(),id,depth?image.backing.format:view.format,
                    {depth?vk::ImageAspectFlagBits::eDepth:vk::ImageAspectFlagBits::eColor,
                     view.base_level,view.level_count,image_first,1},clear);
            },
            [&]{
                static const auto expanded=[] {
                    std::array<uint8_t,65536> bytes{};bytes.fill(0xff);return bytes;
                }();
                m_buffer_cache.InvalidateMemory(read_address,read_bytes);
                LibKernel::Memory::WriteBacking(read_address,expanded.data(),read_bytes);
                WalkFan::NoteBackingWrite(Kernel::AddressFold::Fold(read_address),read_bytes);
            })) {
            static thread_local uint64_t hits=0;
            const auto n=++hits;
            if(n<=8 || (n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
                "[UFC6_COLOR_CERTIFIED_SLICE] count={} bytes={}\\n",n,read_bytes));
            return;
        }
    }
    // Decode a certified uniform fill once, preserving the original
    // no-clear semantics for all view types. No speculative image adoption.
    if(ufc) {
        uint8_t code=0;
        vk::ClearValue clear{};
        if(m_buffer_cache.TryKnownColorMetadataByte(read_address,read_bytes,code)) {
            if(!DecodeColorClear(desc,code,clear.color)) {
                static thread_local uint64_t hits=0;
                const auto n=++hits;
                if(n<=4 || (n&(n-1))==0)
                    LOGF("[UFC6_COLOR_PROOF] no_clear count=%" PRIu64 " bytes=%" PRIu64 " code=%u\n",
                         n,read_bytes,unsigned(code));
                return;
            }
            if(desc.type!=BindingType::VideoOut && !volume_texture) {
                {
                    std::scoped_lock lock{m_lock};
                    const auto& image=m_slot_images[id];
                    const bool depth=image.info.IsDepth();
                    if(depth)clear.depthStencil={clear.color.float32[0],0u};
                    for(uint32_t slice=0;slice<count;++slice)
                        ClearImage(m_scheduler.Current(),id,depth?image.backing.format:view.format,
                            {depth?vk::ImageAspectFlagBits::eDepth:vk::ImageAspectFlagBits::eColor,
                             view.base_level,view.level_count,image_first+slice,1},clear);
                }
                // Metadata has no cached image overlap (the fill proof checked it).
                // Keep the expanded native keys coherent via the standard buffer writer.
                m_buffer_cache.FillBuffer(read_address,read_bytes,0xffffffffu,false);
                static thread_local uint64_t certified=0;
                const auto n=++certified;
                if(n<=8 || (n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
                    "[UFC6_COLOR_GPU] certified_clear={} bytes={} code={}\n",n,read_bytes,unsigned(code)));
                return;
            }
        }
    }
    // A clean first byte whose decoder rejects it proves an exact no-op,
    // even if unrelated bytes in the metadata block are GPU dirty. A
    // decoded clear still needs every byte, with the live native writer.
    // Decide all slices before mutating any image or metadata. This bypasses
    // the live-image alias refusal only for the original CPU clear/no-op
    // semantics, never for speculative conditional GPU owner adoption.
    const bool gpu_metadata_dirty=ufc && m_buffer_cache.ColorMetadataNeedsReadback(read_address,read_bytes);
    if(gpu_metadata_dirty && count<=32) {
        using GpuColorMetadataPolicy::SliceDecision;
        std::array<SliceDecision,32> decisions{};
        std::array<vk::ClearValue,32> clears{};
        uint32_t clear_count=0;
        bool resolved=true;
        uint32_t fragment_decode_mask=0;
        bool fragment_mask_ready=false;
        uint32_t fragment_noops=0;
        for(uint32_t slice=0;slice<count;++slice) {
            const auto address=read_address+slice_size*slice;
            uint8_t code=0;
            const bool full=m_buffer_cache.TryKnownColorMetadataByte(address,slice_size,code);
            const bool first=full || m_buffer_cache.TryKnownColorMetadataByte(address,1,code) ||
                m_buffer_cache.TryReadCleanColorMetadataByte(address,code);
            const bool decodes=first && DecodeColorClear(desc,code,clears[slice].color);
            const bool different=first && decodes && !full &&
                m_buffer_cache.TryProveDifferentColorMetadataBytes(address,slice_size,code);
            auto decision=GpuColorMetadataPolicy::ClassifySlice(full,first,decodes,different);
            if(decision==SliceDecision::Unresolved) {
                if(!fragment_mask_ready) {
                    for(size_t i=0;i<GpuColorMetadataPolicy::Codes.size();++i) {
                        vk::ClearColorValue value{};
                        if(DecodeColorClear(desc,GpuColorMetadataPolicy::Codes[i],value))
                            fragment_decode_mask|=1u<<i;
                    }
                    fragment_mask_ready=true;
                }
                if(m_buffer_cache.TryProveColorMetadataNoClear(address,slice_size,fragment_decode_mask)) {
                    decision=SliceDecision::NoClear;
                    ++fragment_noops;
                }
            }
            decisions[slice]=decision;
            if(decision==SliceDecision::Unresolved){resolved=false;break;}
            if(decision==SliceDecision::Clear)++clear_count;
        }
        if(resolved && (!clear_count || (desc.type!=BindingType::VideoOut && !volume_texture))) {
            for(uint32_t slice=0;slice<count;++slice) {
                if(decisions[slice]!=SliceDecision::Clear)continue;
                {
                    std::scoped_lock lock{m_lock};
                    const auto& image=m_slot_images[id];
                    const bool depth=image.info.IsDepth();
                    if(depth)clears[slice].depthStencil={clears[slice].color.float32[0],0u};
                    ClearImage(m_scheduler.Current(),id,depth?image.backing.format:view.format,
                        {depth?vk::ImageAspectFlagBits::eDepth:vk::ImageAspectFlagBits::eColor,
                         view.base_level,view.level_count,image_first+slice,1},clears[slice]);
                }
                m_buffer_cache.FillBuffer(read_address+slice_size*slice,slice_size,0xffffffffu,false);
            }
            static thread_local uint64_t hits=0;
            const auto n=++hits;
            if(n<=8||(n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
                "[UFC6_COLOR_SLICE_FAST] count={} bytes={} slices={} clears={} noops={} fragment_noops={}\n",
                n,read_bytes,count,clear_count,count-clear_count,fragment_noops));
            return;
        }
    }
    // A certified exact buffer version need not adopt a conflicting image.
    // Publish zero (not expanded keys) before the original partial-image
    // clear, so even a refresh during ClearImage sees the legacy contents.
    vk::ClearColorValue zero_color{};
    const bool certified_publication=gpu_metadata_dirty && count>1 && count<=32 &&
        desc.type!=BindingType::VideoOut && !volume_texture &&
        DecodeColorClear(desc,0,zero_color) &&
        m_buffer_cache.TryExpandCertifiedColorZero(read_address,read_bytes,false);
    if(certified_publication) {
        static thread_local uint64_t hits=0;
        const auto n=++hits;
        if(n<=8 || (n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
            "[UFC6_COLOR_ZERO_PUBLICATION] count={} bytes={} slices={}\\n",n,read_bytes,count));
    }
    // Unproved slices keep the previous complete readback/alias path.
    if(ufc && desc.type!=BindingType::VideoOut && !volume_texture &&
       view.level_count==1 && slice_size/4<=(1u<<20) && gpu_metadata_dirty && !certified_publication &&
       m_buffer_cache.CanResolveGpuColorMetadata()) {
        const char* refusal=nullptr;
        constexpr auto codes=GpuColorMetadataPolicy::Codes;
        std::array<std::array<float,4>,6> colors{};uint32_t mask=0;
        uint32_t facts=0;
        if(!refusal) {
            std::scoped_lock lock{m_lock};
            auto& image=m_slot_images[id];
            const auto fmt=view.format;
            const bool float_color=fmt==vk::Format::eR8Unorm || fmt==vk::Format::eR8G8Unorm ||
                fmt==vk::Format::eR8G8B8A8Unorm || fmt==vk::Format::eB8G8R8A8Unorm ||
                fmt==vk::Format::eR16Unorm || fmt==vk::Format::eR16G16Unorm ||
                fmt==vk::Format::eR16G16B16A16Unorm || fmt==vk::Format::eR16Sfloat ||
                fmt==vk::Format::eR16G16Sfloat || fmt==vk::Format::eR16G16B16A16Sfloat ||
                fmt==vk::Format::eR32Sfloat || fmt==vk::Format::eR32G32Sfloat ||
                fmt==vk::Format::eR32G32B32A32Sfloat;
            const auto owners=FindImagesInRegion(image.info.data.address,image.info.data.size,false);
            const bool dirty=image.IsCpuDirty() || image.IsBufferModified();
            const bool current=image.IsGpuModified() && !dirty;
            bool conflict=false;
            for(auto other:owners)if(other!=id) {
                const auto* alias=m_slot_images.try_get(other);
                if(!alias || !alias->registered)continue;
                const bool alias_gpu=alias->IsGpuModified();
                const bool alias_dirty=alias->IsCpuDirty()||alias->IsBufferModified();
                const bool alias_partial=!alias->kept_gpu_layers.empty()||!alias->kept_unwatched.empty();
                const bool needs_layout=GpuColorMetadataPolicy::NeedsAliasLayout(current,dirty,
                    image.gpu_write_order,alias_gpu,alias_dirty,alias_partial,alias->gpu_write_order);
                const bool same=needs_layout && SameBacking(image.info,alias->info,true) && SameBacking(alias->info,image.info,true) &&
                    image.info.mip_layout==alias->info.mip_layout &&
                    image.info.tiled_slice_stride==alias->info.tiled_slice_stride &&
                    image.info.linear_slice_stride==alias->info.linear_slice_stride &&
                    image.info.metadata.compression==alias->info.metadata.compression &&
                    !alias->depth_id && !alias->info.IsDepth() && !alias->info.HasStencil();
                if(!GpuColorMetadataPolicy::AliasAllows(current,dirty,image.gpu_write_order,
                    alias_gpu,alias_dirty,alias_partial,same,alias->gpu_write_order)) {
                    conflict=true;
                    static thread_local uint64_t alias_reports=0;
                    const auto n=++alias_reports;
                    if(n<=8 || (n&(n-1))==0)
                        Log::WriteToConsoleAndLog(fmt::format(
                            "[UFC6_COLOR_ALIAS] count={} selected={:x}+{} alias={:x}+{} selected_writer={} alias_writer={} selected_gpu={} alias_gpu={} selected_dirty={} alias_dirty={} layout_checked={} same_layout={} selected_format={} alias_format={}\n",
                            n,image.info.data.address,image.info.data.size,alias->info.data.address,alias->info.data.size,
                            image.gpu_write_order,alias->gpu_write_order,image.IsGpuModified(),alias->IsGpuModified(),
                            dirty,alias_dirty,needs_layout,same,
                            static_cast<uint32_t>(image.backing.format),static_cast<uint32_t>(alias->backing.format)));
                    break; // one authoritative conflict is enough to refuse
                }
            }
            const bool owner_ok=!conflict && image.kept_gpu_layers.empty() && image.kept_unwatched.empty();
            facts=(image.IsGpuModified()?1u:0u)|(image.IsCpuDirty()?2u:0u)|
                (image.IsBufferModified()?4u:0u)|(conflict?8u:0u)|(owners.size()==1?16u:0u)|
                (static_cast<uint32_t>(std::min<size_t>(owners.size(),255))<<8);
            if(!float_color || desc.info.guest_format==Prospero::BufferFormat::k2_10_10_10UNorm)
                refusal="color_format";
            else if(!image.registered || image.depth_id || image.info.IsDepth() || image.info.IsVolume() ||
                    image.info.HasStencil() || !image.backing.image || image.backing.image_type!=vk::ImageType::e2D)
                refusal="image_kind";
            else if(!owner_ok)refusal="live_or_layout_alias";
            else if(!bool(image.backing.usage & vk::ImageUsageFlagBits::eColorAttachment) ||
                !bool(m_graphics.GetFormatProperties(fmt).optimalTilingFeatures&vk::FormatFeatureFlagBits::eColorAttachment))
                refusal="attachment_format";
            else if(image.backing.samples!=1 || view.base_level>=image.backing.mip_levels ||
                    image_first>=image.backing.layers || count>image.backing.layers-image_first)
                refusal="subresources";
            else if(image.backing.format!=fmt && (!bool(image.backing.flags&vk::ImageCreateFlagBits::eMutableFormat) ||
                    !ImageViewOps::FormatsCompatible(image.backing.format,fmt)))
                refusal="view_format";
            if(!refusal) {
                // Most candidates are refused by ownership; don't decode all
                // six colors until the live image, aliases and view qualify.
                for(size_t i=0;i<codes.size();++i) {
                    vk::ClearColorValue clear{};
                    if(!DecodeColorClear(desc,codes[i],clear))continue;
                    if(!std::all_of(clear.float32.begin(),clear.float32.end(),[](float x){
                        return std::isfinite(x) && (x==0.0f || std::isnormal(x));
                    })){refusal="decoded_color";break;}
                    colors[i]=clear.float32;mask|=1u<<i;
                }
                if(!refusal && mask==0)return;
            }
            if(!refusal && dirty) {
                // The original no-clear path refreshes this image on final
                // acquisition; do it now so LOAD preserves real old pixels.
                RefreshImage(id);
                if(image.IsCpuDirty()||image.IsBufferModified())refusal="refresh_incomplete";
            }
        }
        const auto native=refusal?0:m_buffer_cache.AcquireGpuColorMetadata(read_address,read_bytes);
        if(native) {
            {
                std::scoped_lock lock{m_lock};
                auto& image=m_slot_images[id];
                TrackImage(id);
                for(uint32_t slice=0;slice<count;++slice)
                    m_blit_helper.MaterializeColorMetadata(image,view.format,view.base_level,image_first+slice,
                        native+slice_size*slice,static_cast<uint32_t>(slice_size/4),mask,colors);
                CommitGpuWrite(image);
            }
            static thread_local uint64_t hits=0;
            const auto n=++hits;
            if(n<=8 || (n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
                "[UFC6_COLOR_GPU] attachment_count={} bytes={} slices={} format={} mask=0x{:x} facts=0x{:x}\n",
                n,read_bytes,count,static_cast<uint32_t>(view.format),mask,facts));
            return;
        }
        static thread_local uint64_t misses=0;
        const auto n=++misses;
        if(n<=16 || (n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
            "[UFC6_COLOR_GPU] fallback={} count={} bytes={} format={} facts=0x{:x}\n",
            refusal?refusal:"metadata_owner",n,read_bytes,static_cast<uint32_t>(view.format),facts));
    }
    // Capture only the existing fallback, with bounded sampling. A rejected
    // code needs one byte; nonuniform keys need a differing byte and index;
    // uniform keys are represented by the exact entire run. No extra readback.
    static thread_local uint64_t fallback_serial=0;
    const auto serial=ufc && gpu_metadata_dirty && !certified_publication && UfcPerf::Enabled()?++fallback_serial:0;
    const bool capture=serial && (serial<=4 || serial%256==0) && count<=32 &&
        slice_size<=65536 && m_buffer_cache.CanResolveGpuColorMetadata();
    std::vector<nlohmann::json> observations;
    uint32_t decode_mask=0;
    if(capture) {
        observations.reserve(count);
        for(uint32_t slice=0;slice<count;++slice)
            observations.push_back(m_buffer_cache.ObserveColorMetadata(read_address+slice_size*slice,slice_size));
        for(uint32_t i=0;i<GpuColorMetadataPolicy::Codes.size();++i) {
            vk::ClearColorValue value{};
            if(DecodeColorClear(desc,GpuColorMetadataPolicy::Codes[i],value))decode_mask|=1u<<i;
        }
    }
    const auto wait_begin=capture?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
	// Finish native metadata writes before reading backing bytes. This can submit the scheduler,
	// so discovery runs before final draw uploads and never holds the texture lock across it.
	if (ufc ? (gpu_metadata_dirty && !certified_publication) : m_buffer_cache.IsRegionGpuModified(read_address, read_bytes)) {
		const Common::PerfStats::ScopedWaitSite site(Common::PerfStats::Wait::SemMetadata);
		m_buffer_cache.ReadMemory(read_address, read_bytes, false);
	}
    const auto wait_us=capture?std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now()-wait_begin).count():0;
    const auto report=[&](uint32_t slice,uint8_t code,bool clear,std::span<const uint8_t> data) {
        if(!capture)return;
        const auto address=read_address+slice_size*slice;
        const auto& before=observations[slice];
        ExactSmallProducer::MappingStamp stamp{};
        const bool mapping_stable=before.value("valid",false) &&
            LibKernel::Memory::GetShaderResourceMappingStamp(stamp.backing,stamp.virtual_mapping) &&
            stamp.backing==before.value("backing",uint64_t{0}) &&
            stamp.virtual_mapping==before.value("mapping",uint64_t{0});
        const bool first_match=data.empty() || data.front()==code;
        const auto mismatch=std::find_if(data.begin(),data.end(),[code](uint8_t v){return v!=code;});
        const auto mismatch_offset=mismatch==data.end()?int64_t{-1}:int64_t(mismatch-data.begin());
        const uint64_t run=data.size()==slice_size && mismatch==data.end()?slice_size:0;
        const nlohmann::json row={{"batch",serial},{"slice",slice},{"count",count},
            {"bytes",slice_size},{"address",address},{"format",static_cast<uint32_t>(view.format)},
            {"decode_mask",decode_mask},{"code",code},{"observed_clear",clear},
            {"first_match",first_match},{"run",run},{"mismatch_offset",mismatch_offset},
            {"last_present",data.size()==slice_size},{"last_byte",data.empty()?0u:unsigned(data.back())},
            {"mismatch_byte",mismatch==data.end()?0u:unsigned(*mismatch)},
            {"mapping_stable",mapping_stable},{"post_dirty",m_buffer_cache.HasGpuDirtyBytes(address,slice_size)},
            {"post_pending",m_buffer_cache.HasPendingBackingPublication(address,slice_size)},
            {"wait_us",wait_us},{"before",before}};
        Log::WriteToConsoleAndLog(fmt::format("[UFC6_METADATA_WITNESS] {}\n",row.dump()));
    };
	for (uint32_t slice = 0; slice < count; slice++) {
		const auto address = range.address + slice_size * (first + slice);
		uint8_t code = 0;
		if (!LibKernel::Memory::TryReadBacking(address, &code, sizeof(code))) {
			EXIT("TextureCache: failed to read color metadata backing\n");
		}
		vk::ClearValue clear {};
		if (!DecodeColorClear(desc, code, clear.color)) {
            report(slice,code,false,{});
			continue;
		}
		// Reuse scratch on the measured UFC serial path; avoid allocation
		// and zero-fill of every metadata slice immediately overwritten by
		// the exact backing read. Other profiles retain local storage.
		std::vector<uint8_t> local_bytes;
		static thread_local std::vector<uint8_t> ufc_bytes;
		auto& bytes=ufc?ufc_bytes:local_bytes;
		bytes.resize(slice_size);
		if (!LibKernel::Memory::TryReadBacking(address, bytes.data(), bytes.size())) {
			EXIT("TextureCache: failed to read color metadata slice\n");
		}
		// bind-memo bit ColorClearScan: the same test eight bytes at a time.
		const bool uniform =
		    (BindMemo::Bits() & BindMemo::ColorClearScan) != 0
		        ? UniformBytes(bytes.data(), bytes.size(), code)
		        : std::all_of(bytes.begin(), bytes.end(), [code](uint8_t byte) { return byte == code; });
        report(slice,code,uniform,std::span<const uint8_t>(bytes));
		if (!uniform) {
			continue;
		}
		{
			std::scoped_lock lock {m_lock};
			const auto& image = m_slot_images[id];
			const bool depth = image.info.IsDepth();
			NoteDsRadianceCache(m_scheduler.CurrentTick(), image, "metadata_clear", address, code);
			if (depth) {
				const auto value = clear.color.float32[0];
				clear.depthStencil = {value, 0u};
			}
			ClearImage(m_scheduler.Current(), id, depth ? image.backing.format : view.format,
			           {depth ? vk::ImageAspectFlagBits::eDepth : vk::ImageAspectFlagBits::eColor,
			            view.base_level, view.level_count,
			            image_first + slice, 1}, clear);
		}
		// Publish the conversion's expanded keys without treating them as guest writes
		// to overlapping image data. Invalidate the buffer before updating its backing.
		if (desc.type != BindingType::VideoOut) {
			std::fill(bytes.begin(), bytes.end(), uint8_t {0xff});
			m_buffer_cache.InvalidateMemory(address, slice_size);
			LibKernel::Memory::WriteBacking(address, bytes.data(), bytes.size());
			WalkFan::NoteBackingWrite(Kernel::AddressFold::Fold(address), bytes.size());
		}
	}
}

// --perf-stats: which images are re-uploaded from guest memory, and why. Logs an image on its
// 1st, 2nd, 4th, 8th, ... refresh (at most 600 lines), so images refreshed every frame stand out.
// src= / bsrc= name what made the guest bytes newer (RefreshCause). Every 256 refreshes an
// [img-refresh-sum] line totals the refreshed bytes by source and by image kind.
static void NoteImageRefresh(const Image& image, bool buffer_modified, bool cpu_dirty) {
	static std::mutex                             mutex;
	static std::unordered_map<uint64_t, uint32_t> counts;
	static uint32_t                               logged = 0;
	static uint64_t                               refreshes = 0;
	static std::array<uint64_t, static_cast<size_t>(RefreshCause::Source::Count)> bytes_by_source {};
	static uint64_t                               rt_bytes = 0;
	static uint64_t                               total_bytes = 0;
	std::lock_guard lock(mutex);
	const auto source = buffer_modified ? image.buffer_source : image.dirty_source;
	bytes_by_source[static_cast<size_t>(source)] += image.info.data.size;
	total_bytes += image.info.data.size;
	if (image.usage.render_target || image.usage.storage || image.IsGpuModified()) {
		rt_bytes += image.info.data.size;
	}
	if (++refreshes % 256 == 0) {
		std::string line;
		for (size_t i = 0; i < bytes_by_source.size(); i++) {
			line += fmt::format(" {}={}", RefreshCause::Name(static_cast<RefreshCause::Source>(i)),
			                    bytes_by_source[i] >> 20u);
		}
		LOGF("[img-refresh-sum] refreshes=%" PRIu64 " MiB=%" PRIu64 " (target/storage %" PRIu64
		     ") by source:%s\n",
		     refreshes, total_bytes >> 20u, rt_bytes >> 20u, line.c_str());
	}
	const auto      n = ++counts[image.info.data.address];
	if (!std::has_single_bit(n) || logged >= 600) {
		return;
	}
	logged++;
	LOGF("[img-refresh] addr=0x%010" PRIx64 " size=0x%" PRIx64 " %ux%ux%u fmt=%s tile=%u n=%u"
	     " buffer_modified=%d cpu_dirty=%d src=%s bsrc=%s rt=%d storage=%d\n",
	     image.info.data.address, image.info.data.size, image.info.extent.width,
	     image.info.extent.height, image.info.extent.depth,
	     vk::to_string(image.info.pixel_format).c_str(),
	     static_cast<uint32_t>(image.info.tile_mode), n, buffer_modified ? 1 : 0, cpu_dirty ? 1 : 0,
	     RefreshCause::Name(image.dirty_source), RefreshCause::Name(image.buffer_source),
	     image.usage.render_target ? 1 : 0, image.usage.storage ? 1 : 0);
}

void TextureCache::RefreshImage(ImageId id) {
	auto& image = m_slot_images[id];
	if (image.depth_id &&
	    (m_slot_images[image.depth_id].info.metadata.stencil_compressed ||
	     m_slot_images[image.depth_id].info.samples != 1)) {
		return;
	}
	TrackImage(id);
	if (image.IsMaybeCpuDirty()) {
		(void)image.ResolveMaybeCpuHash(image.HashGuestEdges());
	}
	bool cpu_dirty = image.IsBufferModified() || image.IsDefinitelyCpuDirty();
	if (image.info.metadata.compression != VideoOutCompression::Uncompressed) {
		if (cpu_dirty) {
			EXIT("TextureCache: compressed guest image refresh is unsupported\n");
		}
		return;
	}
	if (!cpu_dirty) {
		return;
	}
	if (Common::PerfStats::Enabled()) {
		NoteImageRefresh(image, image.IsBufferModified(), image.IsDefinitelyCpuDirty());
	}
	InitializeImage(id);
}

ImageId TextureCache::AssociateStencil(ImageId depth_id, GuestRange stencil) {
	if (!stencil.Valid()) {
		EXIT("TextureCache: invalid stencil association range\n");
	}
	auto& depth = m_slot_images[depth_id];
	if (!depth.info.IsDepth() || !depth.info.HasStencil()) {
		EXIT("TextureCache: stencil association requires a depth/stencil image\n");
	}

	// Jetsku KytyPS5 84419aef: reuse the current depth's own stencil
	// bookkeeping plane first. An identically addressed plane belonging
	// to another depth owner must not be reparented while that owner is
	// still an active GPU depth attachment (Demon's Souls G-buffer).
	ImageId association {};
	for (const auto id: depth.stencil_ids) {
		const auto* owned = m_slot_images.try_get(id);
		if (owned != nullptr && owned->depth_id == depth_id &&
		    owned->info.data == stencil) {
			association = id;
			break;
		}
	}
	if (!association) for (const auto id: FindImagesInRegion(stencil.address, stencil.size, false)) {
		const auto owner = m_slot_images.try_get(id);
		if (owner == nullptr || owner->info.data != stencil ||
		    owner->info.extent != depth.info.extent) {
			continue;
		}
		// Chen's Demon's Souls fix (chenxiao07/KytyPS5 24a7809221f):
		// The game reuses the same bytes as stencil memory and as live
		// color/depth/storage targets. Reinterpreting one of those targets as
		// an associated stencil silently takes its native image away; the next
		// pixel shader samples the wrong backing or black pixels.
		// Only a bookkeeping/standalone stencil record may be associated.
		if (!ReusableAsStencilRecord(owner->usage.render_target,
		                            owner->usage.storage, owner->usage.video_out,
		                            owner->info.IsDepth()) ||
		    !CanUseStencilForOwner(static_cast<bool>(owner->depth_id),
		                           owner->depth_id == depth_id)) {
			static std::atomic_uint32_t rejected {0};
			const uint32_t n = rejected.fetch_add(1u, std::memory_order_relaxed);
			if (n < 24u || (n % 4096u) == 0u) {
				Log::WriteToConsoleAndLog(fmt::format(
				    "[DS_STENCIL_TARGET_ALIAS] rejected={} addr=0x{:x} "
				    "render_target={} storage={} video_out={} depth={}\n",
				    n, stencil.address, owner->usage.render_target ? 1 : 0,
				    owner->usage.storage ? 1 : 0, owner->usage.video_out ? 1 : 0,
				    owner->info.IsDepth() ? 1 : 0));
			}
			continue;
		}
		association = id;
	}
	if (!association) {
		ImageInfo info {};
		info.data   = stencil;
		info.extent = depth.info.extent;
		association = InsertImage(info, depth_id);
	}
	auto& record = m_slot_images[association];
	TouchImage(record);
	if (record.depth_id != depth_id || record.stencil_subresources != depth.stencil_subresources) {
		ImageInfo plane {};
		plane.data         = stencil;
		plane.pixel_format = vk::Format::eS8Uint;
		plane.guest_format = Prospero::BufferFormat::k8UInt;
		plane.type         = depth.info.type;
		plane.extent       = depth.info.extent;
		plane.resources    = {depth.stencil_subresources.level_count,
		                      depth.stencil_subresources.layer_count};
		plane.tile_mode    = depth.info.tile_mode;
		plane.pitch =
		    plane.IsTiled() ? TileGetDepthPitch(plane.extent.width, 1, 0) : depth.info.pitch;
		plane.bytes_per_block = 1;
		plane.UpdateSize();
		if (record.depth_id != depth_id) {
			if (record.depth_id) {
				std::erase(m_slot_images[record.depth_id].stencil_ids, association);
			}
			depth.stencil_ids.push_back(association);
		}
        if(UntouchedSrtRegions::Enabled())m_untouched_srt.Mark(plane.data.address,plane.data.size);
		InvalidateEmptyPages(); // a registered stencil record can change geometry
		record.info                 = plane;
		record.depth_id             = depth_id;
		record.stencil_subresources = depth.stencil_subresources;
	}

	return association;
}

// The game can describe a texture by an address inside an existing larger G-buffer
// allocation. The old overlap scan kept the *last* candidate's layer even when
// the requested descriptor was a different slice (Demon's Souls black lighting).
// Enable only through the title's explicit launch setting. Do not affect UFC6.
bool TextureCache::ViewPlacementEnabled() {
    static const bool enabled = [] {
        const char* value = std::getenv("KYTY_DS_VIEW_PLACEMENT");
        return value != nullptr && value[0] == '1' && value[1] == '\0';
    }();
    return enabled;
}

void TextureCache::PlaceBindingView(const ImageDesc& desc, ImageId& result, bool loop_own,
                                    int32_t& view_mip, int32_t& view_layer) const {
    const auto* image = m_slot_images.try_get(result);
    if (image == nullptr || !image->registered) {
        result = {};
        view_mip = view_layer = -1;
        return;
    }
    const auto& found = image->info;
    const auto last_mip = view_mip;
    const auto last_layer = view_layer;
    view_mip = view_layer = -1;

    if (found.data.address == desc.info.data.address) {
        // Direct binding: its BASE_LEVEL / BASE_ARRAY already describe the
        // correct subresources, unless the last overlap explicitly placed it.
        if (loop_own) {
            view_mip = last_mip;
            view_layer = last_layer;
        }
        return;
    }

    // 'requested.MipOf(container)' (not container.MipOf(requested)): the
    // requested guest offset must map into THIS exact final native image.
    const auto mip = desc.info.MipOf(found);
    if (mip >= 0) {
        view_mip = mip;
        view_layer = desc.info.SliceOf(found, mip);
    } else if (loop_own) {
        view_mip = last_mip;
        view_layer = last_layer;
    }
    if (!ViewPlacementPolicy::Fits(view_mip, view_layer, desc.view_info.base_level,
                                   desc.view_info.base_layer, desc.view_info.level_count,
                                   desc.view_info.layer_count, found.resources.levels,
                                   found.resources.layers)) {
        // The two descriptors cannot be proved to refer to the same native
        // view: keep separate image owners rather than silently sample the
        // first G-buffer in place of the second.
        view_mip = view_layer = -1;
        result = {};
    }
}

template<class ImageDescT>
static bool MatchesStencilPlane(const ImageDescT& desc, const Image& plane, const Image* depth) {
    return depth && plane.info.data == desc.info.data && depth->info.samples == desc.info.samples &&
        plane.info.extent == desc.info.extent && plane.info.type == desc.info.type &&
        plane.info.resources.levels >= desc.info.resources.levels &&
        plane.info.resources.layers >= desc.info.resources.layers && desc.info.bytes_per_block == 1 &&
        desc.info.guest_format == Prospero::BufferFormat::k8UInt;
}

ImageId TextureCache::FindImage(ImageDesc& desc, bool exact_format, UniqueImageHint* hint) {
	auto& command = m_scheduler.Current();
	if (command.IsInvalid()) {
		EXIT("TextureCache: image lookup requires a valid command buffer\n");
	}
	ValidateImageDesc(desc);
	if (desc.info.data.Empty()) {
		std::scoped_lock lock {m_lock};
		return GetNullImage(desc);
	}
	const auto metadata_base_layer = desc.view_info.base_layer;

	ImageId result {};
	{
		std::scoped_lock lock {m_lock};
		const auto epoch = hint ? m_image_registration_epoch.load(std::memory_order_relaxed) : 0;
		if (hint && hint->image && hint->registration_epoch == epoch) {
			const auto* image = m_slot_images.try_get(hint->image);
			if (image && image->registered && !image->depth_id && !image->info.IsDepth() &&
			    !image->info.HasStencil() &&
			    !(image->info.resources < desc.info.resources) &&
			    SameBacking(image->info, desc.info, exact_format)) {
				result = hint->image;
				UfcPerf::NoteFastPath(UfcPerf::FastPath::UniqueImageOwner);
			}
		}
		const bool used_hint = bool(result);
		const auto candidates = used_hint ? ImageIds {} :
		    FindImagesInRegion(desc.info.data.address, desc.info.data.size, false);
		bool block_alias = false;
		bool single_exact_owner = false;

		for (const auto id: candidates) {
			const auto& image = m_slot_images[id];
			// Stencil descriptors name the associated plane; its depth owner supplies
			// the native image and the canonical guest tiling.
			if ((desc.type == BindingType::Texture || desc.type == BindingType::Storage) &&
			    image.depth_id && MatchesStencilPlane(desc, image, m_slot_images.try_get(image.depth_id))) {
				result = id;
				break;
			}
			if (SameBacking(image.info, desc.info, exact_format)) {
				// PPSA01341 sampled/RT alias: preserve the GPU-authoritative
				// native image even if the region iterator visits a registered
				// but clean, stale copy of the SAME guest surface afterwards.
				// The former check required both aliases to be GPU-modified,
				// allowing a clean duplicate to silently replace the writer.
				// Never override a CPU/guest-buffer dirty owner: let the normal
				// freshness/refresh path reconcile those writes instead.
				if (ViewPlacementEnabled() &&
				    (desc.type == BindingType::Texture || desc.type == BindingType::Storage) &&
				    result && image.registered && !image.depth_id) {
					const auto* prior = m_slot_images.try_get(result);
					if (prior != nullptr && prior->registered && !prior->depth_id &&
					    SameBacking(prior->info, image.info, true) &&
					    SameBacking(image.info, prior->info, true) &&
					    GpuImagePublishPolicy::ChooseReadOwner(
					        prior->IsGpuModified(), image.IsGpuModified(),
					        prior->gpu_write_order, image.gpu_write_order, true,
					        prior->IsCpuDirty() || image.IsCpuDirty() ||
					        prior->IsBufferModified() || image.IsBufferModified()) ==
					            GpuImagePublishPolicy::Decision::Keep) {
						continue;
					}
				}
				result = id;
				single_exact_owner = hint && candidates.size() == 1 && !image.depth_id &&
				    !image.info.IsDepth() && !image.info.HasStencil();
			} else if (image.SafeToDownload() &&
			           BcAlias::Matches(desc.info, image.info)) {
				block_alias = true;
			}
		}

		int32_t view_mip   = -1;
		int32_t view_layer = -1;
		const bool placement = ViewPlacementEnabled();
		if (!result) {
			ImageId placed_in {};
			bool placed_raw = false;
			for (const auto candidate: candidates) {
				if (!placement) {
					view_mip = -1;
					view_layer = -1;
				}
				const auto& merged_info = result ? m_slot_images[result].info : desc.info;
				const bool direct = merged_info.data.address == desc.info.data.address;
				const auto overlap = ResolveOverlap(merged_info, desc.type, candidate, result);
				if (overlap.image) {
					result = overlap.image;
					if (!placement || overlap.mip >= 0 || overlap.layer >= 0) {
						view_mip = overlap.mip;
						view_layer = overlap.layer;
					}
					placed_in = overlap.mip >= 0 || overlap.layer >= 0
					    ? overlap.image : ImageId {};
					placed_raw = direct;
				}
			}
			if (result && placement) {
				// Postcondition: an overlapping image search must not resolve a
				// complete sampled depth target to the other full depth target
				// in the same guest heap. ResolveOverlap can select a later
				// candidate after the initial KeepDistinctDepth check; catch
				// the alias here, before the VkImage view is materialized.
				const auto* owner = m_slot_images.try_get(result);
				if (desc.type == BindingType::Texture &&
				    owner != nullptr && owner->registered && !owner->depth_id &&
				    owner->info.IsDepth()) {
					const auto surface = [](const ImageInfo& i) {
						return ViewPlacementPolicy::Surface {
						    .address = i.data.address, .size = i.data.size,
						    .width = i.extent.width, .height = i.extent.height,
						    .depth = i.extent.depth, .levels = i.resources.levels,
						    .layers = i.resources.layers,
						    .format = static_cast<uint32_t>(i.pixel_format),
						    .type = static_cast<uint32_t>(i.type),
						    .samples = i.samples, .tile = static_cast<uint32_t>(i.tile_mode),
						    .depth_or_stencil = i.IsDepth() || i.HasStencil(),
						};
					};
					const bool wrong_depth_owner =
					    (desc.info.IsDepth() &&
					     ViewPlacementPolicy::KeepDistinctDepth(
					         surface(desc.info), surface(owner->info), true)) ||
					    (!desc.info.HasStencil() && !desc.info.HasMetadata() &&
					     desc.info.bytes_per_block == owner->info.bytes_per_block &&
					     IsSupportedSampledDepthFormat(owner->info.pixel_format, desc.info.pixel_format) &&
					     ViewPlacementPolicy::KeepDistinctSampledDepth(
					         surface(desc.info), surface(owner->info)));
					if (wrong_depth_owner) {
						result = {};
						view_mip = view_layer = -1;
					}
				}
				if (result) {
					PlaceBindingView(desc, result, placed_in == result && placed_raw,
					                 view_mip, view_layer);
				}
			}
		} else if (block_alias) {
			for (const auto candidate: candidates) {
				const auto* owner = m_slot_images.try_get(candidate);
				if (candidate != result && owner != nullptr && owner->registered &&
				    !owner->IsCpuDirty() &&
				    BcAlias::Matches(m_slot_images[result].info, owner->info)) {
					BcAlias::Resolve(*this, candidate, result);
				}
			}
		}

		if (result && !m_slot_images[result].depth_id) {
			auto& resolved = m_slot_images[result];
			if (exact_format && resolved.info.pixel_format != desc.info.pixel_format) {
				result = {};
			} else if (resolved.info.resources < desc.info.resources) {
				NoteRecreate("fewer-resources", desc.info, resolved.info);
				FreeImage(result);
				result = {};
			}
		}
		if (hint && !used_hint) {
			// The original same-backing match is valid only while this is
			// the region's sole candidate. Even a clean rival can become its writer.
			*hint = single_exact_owner && result && m_slot_images[result].registered &&
			        epoch == m_image_registration_epoch.load(std::memory_order_relaxed)
			    ? UniqueImageHint {result, epoch} : UniqueImageHint {};
		}
		if (!result) {
			// A separate image has no placement inside the previous owner's layout.
			if (placement) { view_mip = -1; view_layer = -1; }
			const bool target = desc.type == BindingType::RenderTarget ||
			                    desc.type == BindingType::DepthTarget;
			result         = InsertImage(desc.info, {}, target);
			auto& inserted = m_slot_images[result];
			if (Common::PerfStats::Enabled()) {
				const Image* overlapping = nullptr;
				for (const auto candidate: candidates) {
					const auto* owner = m_slot_images.try_get(candidate);
					if (owner != nullptr && candidate != result) {
						overlapping = owner;
						break;
					}
				}
				NoteRecreate(overlapping == nullptr ? "insert-fresh" : "insert-overlapping", desc.info,
				             overlapping == nullptr ? desc.info : overlapping->info);
			}
			if (m_buffer_cache.HasGpuDirtyBytes(inserted.info.data.address,
			                                    inserted.info.data.size)) {
				inserted.MarkBufferModified();
			}
		}
		auto& image = m_slot_images[result];
		if (view_mip >= 0) {
			uint32_t start = static_cast<uint32_t>(view_mip);
			if (placement && uint64_t{start} + desc.view_info.base_level +
			    desc.view_info.level_count <= image.info.resources.levels) {
				start += desc.view_info.base_level;
			}
			desc.view_info.base_level = start;
		}
		if (view_layer >= 0) {
			uint32_t start = static_cast<uint32_t>(view_layer);
			if (placement && uint64_t{start} + desc.view_info.base_layer +
			    desc.view_info.layer_count <= image.info.resources.layers) {
				start += desc.view_info.base_layer;
			}
			desc.view_info.base_layer = start;
		}
		image.tick_accessed_last = m_scheduler.CurrentTick();
		TouchImage(image);
	}
	MaterializeColorClear(result, desc, metadata_base_layer);
	if (desc.type == BindingType::VideoOut &&
	    desc.info.metadata.compression != VideoOutCompression::Uncompressed) {
		std::scoped_lock lock {m_lock};
		const auto& image = m_slot_images[result];
		const bool guest_dirty = image.IsBufferModified() || image.IsCpuDirty();
		const bool native_current =
		    (image.usage.render_target || image.IsGpuModified()) && !guest_dirty;
		if (!native_current) {
			EXIT("TextureCache: compressed video-out read requires clean native GPU "
			     "contents\n");
		}
	}
	return result;
}

void TextureCache::UpdateImage(ImageId id) {
	std::scoped_lock lock {m_lock};
	auto&            image = m_slot_images[id];
	TouchImage(image);
	RefreshImage(id);
}

ImageId TextureCache::FindImageFromRange(uint64_t address, uint64_t size, bool ensure_valid) {
	address = Kernel::AddressFold::Fold(address); // guest -> host (kernel/addressFold.h)
	if (!GuestRange {address, size}.Valid()) {
		return {};
	}
	std::scoped_lock lock {m_lock};
	ImageIds         matches;
	for (const auto id: FindImagesInRegion(address, size, false)) {
		auto owner = m_slot_images.try_get(id);
		if (owner == nullptr || owner->info.data.address != address) {
			continue;
		}
		if (ensure_valid && owner->depth_id) {
			owner = m_slot_images.try_get(owner->depth_id);
		}
		if (owner == nullptr || (ensure_valid && !owner->SafeToDownload())) {
			continue;
		}
		matches.push_back(id);
	}
	ImageId selected {};
	if (matches.size() == 1) {
		selected = matches.front();
	} else {
		for (const auto id: matches) {
			const auto& image = m_slot_images[id];
			if (image.info.data.size == size) {
				selected = id;
				break;
			}
		}
	}
	if (selected && ensure_valid) {
		const auto owner = m_slot_images.try_get(selected);
		if (owner != nullptr && owner->depth_id) {
			selected = owner->depth_id;
		}
	}
	return selected;
}

vk::ImageView TextureCache::FindTexture(ImageId id, const ImageDesc& desc) {
	std::scoped_lock lock {m_lock};
	auto&            image = m_slot_images[id];
	TouchImage(image);
	if (!image.info.data.Empty()) {
		if (!image.registered || image.depth_id || image.binding.needs_rebind) {
			EXIT("TextureCache: texture requires rediscovery before final acquisition\n");
		}
	}
	if (desc.type == BindingType::Storage) {
		image.MarkGpuModified();
	}
	if (!image.info.data.Empty()) {
		RefreshImage(id);
		// PC parity: a pending uniform HTile depth clear must be applied
		// before the image is sampled (not only on a depth target bind).
		// A stencil-only HTile fill never clears depth. Keep the stencil's
		// pending metadata when the sampled depth has been materialized.
		// Scope to DS where the missing sampled-depth path was observed.
		static const bool ds_sample_htile = [] {
			const char* value = std::getenv("KYTY_DS_HTILE_FILL_SEMANTICS");
			return value != nullptr && value[0] == '1' && value[1] == '\0';
		}();
		if (ds_sample_htile && !DemonsPcRenderParity::Enabled() && desc.type == BindingType::Texture && image.info.IsDepth() &&
		    image.info.metadata.kind == ImageMetadataKind::Htile &&
		    (desc.view_info.aspect & vk::ImageAspectFlagBits::eDepth) &&
		    image.info.resources.levels == 1 && image.info.resources.layers == 1 &&
		    desc.view_info.base_level == 0 && desc.view_info.base_layer == 0) {
			const auto meta = image.info.metadata.range.address;
			const auto it = m_surface_metas.find(meta);
			if (it != m_surface_metas.end() && it->second.type == MetaDataInfo::Type::HTile &&
			    it->second.depth_address == image.info.data.address &&
			    it->second.clear_mask.test(0) && !it->second.sample_depth_done) {
				auto& record = it->second;
				const auto clear = DecideSampleHtile(true, record.fill_known, record.fill_value,
				                                   image.info.metadata.stencil_compressed);
				if (clear.clear_depth) {
					vk::ClearValue value {};
					value.depthStencil = vk::ClearDepthStencilValue {clear.clear_depth_value, 0};
					ClearImage(m_scheduler.Current(), id, image.backing.format,
					           {vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1}, value);
					if (clear.keep_stencil_meta) record.sample_depth_done = true;
					else record.clear_mask.reset(0);
				}
			}
		}
		const bool stencil_view = desc.view_info.aspect == vk::ImageAspectFlagBits::eStencil;
		const bool uses_current_plane = image.info.HasStencil() &&
		    desc.info.data.address >= image.info.stencil.address &&
		    desc.info.data.End() <= image.info.stencil.End();
		if (stencil_view || uses_current_plane) {
			const auto plane_range = stencil_view ? desc.info.data : image.info.stencil;
			// Refresh the exact guest plane returned by FindImage. The owner can
			// keep several associations and info.stencil describes only the
			// last one bound as an attachment.
			for (const auto stencil_id: image.stencil_ids) {
				const auto* stencil = m_slot_images.try_get(stencil_id);
				if (stencil != nullptr && stencil->registered && stencil->depth_id == id &&
				    stencil->info.data == plane_range) {
					RefreshImage(stencil_id);
					break;
				}
			}
		}
	}
	switch (desc.type) {
		case BindingType::Texture: break;
		case BindingType::Storage:
			if (!image.info.data.Empty()) {
				CommitGpuWrite(image);
			}
			TrackImageDownload(id, image);
			break;
		default: EXIT("TextureCache: invalid texture binding\n");
	}
	return image.FindView(desc.view_info);
}

vk::ImageView TextureCache::FindRenderTarget(ImageId id, const ImageDesc& desc) {
	if (desc.type != BindingType::RenderTarget) {
		EXIT("TextureCache: invalid color-target binding\n");
	}
	std::scoped_lock lock {m_lock};
	auto&            image = m_slot_images[id];
	if (!image.registered || image.depth_id || image.binding.needs_rebind) {
		EXIT("TextureCache: color target requires rediscovery before final acquisition\n");
	}
	TouchImage(image);
	image.MarkGpuModified();
	image.usage.render_target = true;
	RefreshImage(id);
	CommitGpuWrite(image);
	TrackImageDownload(id, image);
	return image.FindView(desc.view_info);
}

vk::ImageView TextureCache::FindDepthTarget(ImageId id, const ImageDesc& desc) {
	if (desc.type != BindingType::DepthTarget) {
		EXIT("TextureCache: invalid depth-target binding\n");
	}
	std::scoped_lock lock {m_lock};
	auto&            image = m_slot_images[id];
	if (!image.registered || image.depth_id || image.binding.needs_rebind) {
		EXIT("TextureCache: depth target requires rediscovery before final acquisition\n");
	}
	TouchImage(image);
	if (desc.info.HasStencil()) {
		const auto layers = image.info.resources.layers;
		EXIT_IF(layers == 0 || image.info.data.size % layers != 0 ||
		        desc.info.data.address < image.info.data.address);
		const auto slice_size = image.info.data.size / layers;
		const auto offset     = desc.info.data.address - image.info.data.address;
		EXIT_IF(slice_size == 0 || offset % slice_size != 0 || offset / slice_size >= layers ||
		        desc.info.resources.layers > layers - offset / slice_size);
		image.stencil_subresources = {0, desc.info.resources.levels,
		                             static_cast<uint32_t>(offset / slice_size),
		                             desc.info.resources.layers};
	}
	image.info.stencil = desc.info.stencil;
	image.info.metadata = desc.info.metadata;
	if (desc.info.HasMetadata()) {
		const auto [metadata, inserted] = m_surface_metas.try_emplace(desc.info.metadata.range.address);
		if (inserted || metadata->second.type != MetaDataInfo::Type::HTile ||
		    metadata->second.depth_address != image.info.data.address) {
			// The same metadata address may be reused for a different depth
			// surface. Never inherit the previous surface's clear state.
			metadata->second.clear_mask.reset();
			metadata->second.sample_depth_done = false;
			metadata->second.fill_known = false;
			metadata->second.fill_value = 0;
			metadata->second.clear_origin={image.info.htile_initial_clear?"initial_clear":"new_owner",desc.info.metadata.range.address,desc.info.metadata.range.size,0,m_scheduler.CurrentTick()};
			if (image.info.htile_initial_clear) metadata->second.clear_mask.set();
			metadata->second.depth_address = image.info.data.address;
		}
		metadata->second.type  = MetaDataInfo::Type::HTile;
		metadata->second.owner = id;
		metadata->second.range_size=desc.info.metadata.range.size;
		metadata->second.layers=image.info.resources.layers;
	}
	RefreshImage(id);
	if (desc.info.HasStencil()) {
		RefreshImage(AssociateStencil(id, desc.info.stencil));
	}
	return image.FindView(desc.view_info);
}

void TextureCache::MarkDepthTargetWritten(ImageId id) {
	std::scoped_lock lock {m_lock};
	auto& image = m_slot_images[id];
	EXIT_IF(!image.registered || image.depth_id || !image.info.IsDepth());
	CommitGpuWrite(image);
}

void TextureCache::MarkGpuWritten(ImageId id) {
	std::scoped_lock lock {m_lock};
	auto&            image = m_slot_images[id];
	if (!image.registered || image.depth_id) {
		EXIT("TextureCache: cannot mark an unavailable image GPU-written\n");
	}
	TrackImage(id);
	CommitGpuWrite(image);
	if (image.info.HasStencil()) {
		const auto stencil_id = AssociateStencil(id, image.info.stencil);
		TrackImage(stencil_id);
		CommitGpuWrite(m_slot_images[stencil_id]);
	}
}

void TextureCache::CommitGpuWrite(Image& image) {
	if (!image.depth_id && image.backing.image == nullptr) {
		EXIT("TextureCache: GPU writes require a native image or stencil association\n");
	}
	image.ClearBufferModified();
	if (image.IsCpuDirty()) {
		image.RefreshComplete();
	}
	image.MarkGpuModified();
	image.gpu_write_order = ++m_gpu_image_write_order;
    DemonsPrelightTrace::Cache(m_scheduler.CurrentTick(),image,"commit_gpu_write_claim");
    if(Config::GetShaderDumpFolder().filename()=="ds-lighting-dumps" &&
       image.info.data.address==0x208a30000ull){
        Log::WriteToConsoleAndLog(fmt::format("[DS_DISCARD_GPU_WRITE] guest=0x{:x} bytes={} version={} order={}\n",
            image.info.data.address,image.info.data.size,image.ContentVersion(),image.gpu_write_order));
    }
}

const char* TextureCache::DeferredImageRefusal(const ImageDesc& desc,bool exact_format) {
    using namespace DemonsCounterGate;
    if(!desc.info.data.Valid())return "image_invalid_range";
    ImageFacts facts{};
    facts.storage=desc.type==BindingType::Storage;
    // FindImage runs MaterializeColorClear for DCC/CMask requested by the
    // descriptor. Never introduce one solely because the gate was deferred.
    facts.requested_clear=desc.info.HasMetadata();
    facts.requested_stencil=desc.info.HasStencil()||
        bool(desc.view_info.aspect&vk::ImageAspectFlagBits::eStencil);
    if(facts.requested_clear||facts.requested_stencil)return ImageRefusal(facts);
    const std::scoped_lock lock(m_lock);
    const auto ids=FindImagesInRegion(desc.info.data.address,desc.info.data.size,false);
    const Image* selected=nullptr;
    facts.unique_region=ids.size()==1;
    for(const auto id:ids){
        const auto* image=m_slot_images.try_get(id);
        if(!image||!image->registered){facts.ambiguous_selection=true;continue;}
        // Match the stencil-association selection in FindImage. A stencil
        // plane can preempt an earlier same-backing candidate.
        if(image->depth_id){
            const auto* depth=m_slot_images.try_get(image->depth_id);
            const bool stencil_match = MatchesStencilPlane(desc, *image, depth);
            // Normal lookup stops on the first matching stencil plane and
            // binds its depth owner with a stencil-only aspect. Require the
            // same live plane FindTexture refreshes, including its association.
            if (stencil_match && !facts.storage && !facts.alias_conversion && !facts.ambiguous_selection &&
                DemonsPcRenderParity::Enabled() &&
                !desc.info.HasMetadata() && depth->registered && depth->backing.image &&
                !depth->binding.needs_rebind && !depth->IsCpuDirty() && !depth->IsBufferModified() &&
                !image->binding.needs_rebind && !image->IsCpuDirty() && !image->IsBufferModified() &&
                (!exact_format || image->info.pixel_format == desc.info.pixel_format)) {
                for (const auto plane_id : depth->stencil_ids) {
                    const auto* plane = m_slot_images.try_get(plane_id);
                    if (plane && plane->registered && plane->depth_id == image->depth_id &&
                        plane->info.data == desc.info.data) {
                        if (plane_id == id) return nullptr;
                        break;
                    }
                }
            }
            if (stencil_match) return "image_stencil_owner";
            if(SameBacking(image->info,desc.info,exact_format)||
               (image->SafeToDownload()&&BcAlias::Matches(desc.info,image->info)))
                facts.ambiguous_selection=true;
            continue;
        }
        if(SameBacking(image->info,desc.info,exact_format)){
            if(selected)facts.ambiguous_selection=true;
            selected=image;
        }else if(image->SafeToDownload()&&BcAlias::Matches(desc.info,image->info)){
            // FindImage can perform an alias conversion after an exact match.
            facts.alias_conversion=true;
        }
    }
    // Some sampled views have no SameBacking match. Replay ResolveOverlap's
    // selection in iterator order. Every cache-mutating decision aborts the
    // probe before it can change an image. Only direct base views qualify.
    if (!selected && !facts.storage && !facts.ambiguous_selection && !facts.alias_conversion &&
        ViewPlacementEnabled()) {
        ImageId merged {};
        bool pure = true;
        for (const auto candidate : ids) {
            const auto& requested = merged ? m_slot_images[merged].info : desc.info;
            const auto overlap = ResolveOverlap(requested, desc.type, candidate, merged, &pure);
            if (!pure || overlap.mip >= 0 || overlap.layer >= 0) { pure = false; break; }
            if (overlap.image) {
                const auto& owner = m_slot_images[overlap.image];
                if (owner.depth_id || owner.info.data.address != desc.info.data.address) {
                    pure = false;
                    break;
                }
                merged = overlap.image;
            }
        }
        if (pure && merged) selected = m_slot_images.try_get(merged);
    }
    if (selected && (selected->info.resources < desc.info.resources ||
                     (exact_format && selected->info.pixel_format != desc.info.pixel_format)))
        return "image_requires_recreate";
    facts.selected=selected!=nullptr;
    if(selected){
        facts.current=!selected->binding.needs_rebind&&selected->backing.image!=nullptr&&
            !selected->IsCpuDirty()&&!selected->IsBufferModified();
        facts.native_depth=selected->info.IsDepth();
        // In PC parity the sampled HTile clear path is disabled. A depth
        // view of the already current exact owner is non-writing; don't
        // reject it merely because the owner also has stencil/HTile metadata.
        if (facts.native_depth && !facts.storage && DemonsPcRenderParity::Enabled()) {
            auto format = desc.view_info.format;
            auto aspect = desc.view_info.aspect;
            selected->NormalizeViewFormatAspect(format, aspect);
            const auto& stencil = selected->info.stencil;
            const bool overlaps_stencil = selected->info.HasStencil() &&
                desc.info.data.address < stencil.End() && stencil.address < desc.info.data.End();
            facts.depth_safe = format == selected->backing.format &&
                aspect == vk::ImageAspectFlagBits::eDepth && !overlaps_stencil;
        }
        facts.storage_ready=selected->usage.storage&&selected->IsGpuModified()&&
            !selected->info.IsDepth()&&!selected->info.HasStencil()&&selected->stencil_ids.empty();
    }
    return ImageRefusal(facts);
}
bool TextureCache::HasCachedImageOverlap(uint64_t address, uint64_t size) {
	address = Kernel::AddressFold::Fold(address);
	if (!GuestRange {address, size}.Valid()) return true; // conservative on invalid ranges
	constexpr uint64_t Page = 4096;
	const auto page = address / Page;
	const bool cacheable = size <= EmptyImageRangeCache::MaxSize;
	// A proven empty page covers every subrange, including wider memo reads.
	// Exact range hints retain their existing 64-byte limit.
	const bool page_cacheable = size <= Page && address % Page + size <= Page;
	auto& empty = EmptyPageHint(page);
	if (cacheable || page_cacheable) {
		const auto epoch = m_image_registration_epoch.load(std::memory_order_acquire);
		if (page_cacheable && empty.page == page && empty.epoch == epoch) {
			UfcPerf::NoteFastPath(UfcPerf::FastPath::ImageEmptyPage);
			return false;
		}
		if (cacheable && EmptyRangeHints().Contains(this, epoch, address, size)) {
			UfcPerf::NoteFastPath(UfcPerf::FastPath::ImageEmptyRange);
			return false;
		}
	}
	UfcPerf::NoteFastPath(UfcPerf::FastPath::ImageSearch);
	std::scoped_lock lock {m_lock};
	const auto proof_epoch = (cacheable || page_cacheable) ? m_image_registration_epoch.load(std::memory_order_relaxed) : 0u;
	if (page_cacheable) {
		bool page_has_image = false;
		for (const auto id: FindImagesInRegion(page * Page, Page, false)) {
			const auto* owner = m_slot_images.try_get(id);
			if (!owner || !owner->registered) continue;
			page_has_image = true;
			if (owner->Overlaps(address, size, false)) return true;
		}
		if (!page_has_image) empty = {page, proof_epoch};
		else EmptyRangeHints().Remember(this, proof_epoch, address, size);
		return false;
	}
	for (const auto id: FindImagesInRegion(address, size, false)) {
		const auto* owner = m_slot_images.try_get(id);
		if (owner != nullptr && owner->registered) return true;
	}
	if (cacheable) EmptyRangeHints().Remember(this, proof_epoch, address, size);
	return false;
}

bool TextureCache::ClearImageFromBuffer(CommandBuffer& command, uint64_t address, uint64_t size,
                                        uint32_t packed_clear) {
	address = Kernel::AddressFold::Fold(address); // guest -> host (kernel/addressFold.h)
    DemonsPrelightTrace::BufferWriter(m_scheduler.CurrentTick(),"clear_image_candidate",address,size,packed_clear,"image");
	if (command.IsInvalid() || !GuestRange {address, size}.Valid()) {
		EXIT("TextureCache: invalid image clear\n");
	}
	std::scoped_lock      lock {m_lock};
	ImageId               selected {};
	ImageId               stencil_id {};
	vk::ImageAspectFlags  aspect {};
	ImageSubresourceRange subresources;
	for (const auto id: FindImagesInRegion(address, size, false)) {
		auto owner = m_slot_images.try_get(id);
		if (owner == nullptr) {
			continue;
		}
		vk::ImageAspectFlags candidate {};
		ImageId              candidate_id = id;
		ImageSubresourceRange candidate_subresources {
		    0, owner->info.resources.levels, 0, owner->info.TransferLayers()};
		if (owner->depth_id && owner->info.data.address == address &&
		    owner->info.data.size == size) {
			candidate              = vk::ImageAspectFlagBits::eStencil;
			candidate_id           = owner->depth_id;
			candidate_subresources = owner->stencil_subresources;
			owner        = m_slot_images.try_get(candidate_id);
			if (owner == nullptr || owner->backing.image == nullptr || !owner->info.HasStencil()) {
				continue;
			}
		} else if (!owner->depth_id && owner->info.data.address == address &&
		           owner->info.data.size == size) {
			candidate = owner->info.IsDepth() ? vk::ImageAspectFlagBits::eDepth
			                                  : vk::ImageAspectFlagBits::eColor;
		}
		if (!candidate) {
			continue;
		}
		if (selected && (selected != candidate_id || subresources != candidate_subresources)) {
			// UFC 6 reuses the exact stencil-plane allocation as a live storage
			// image. Preserve both native owners: reinterpreting storage as S8
			// destroys the image, while silently dropping the stencil clear
			// leaves previous-frame masks in the depth target.
			//
			// A proven uniform byte fill can update the stencil attachment AND
			// still run the original shader on the storage image. Returning false
			// deliberately retains the compute dispatch and its buffer writes.
			const ImageId association =
			    stencil_id ? stencil_id :
			    candidate == vk::ImageAspectFlagBits::eStencil ? id : ImageId {};
			if (association) {
				const auto* plane = m_slot_images.try_get(association);
				const auto* depth = plane && plane->depth_id
				                        ? m_slot_images.try_get(plane->depth_id) : nullptr;
				bool storage_owner = false;
				bool unsafe_alias = false;
				if (depth != nullptr && depth->info.HasStencil() &&
				    depth->info.stencil == GuestRange {address, size}) {
					for (const auto other_id: FindImagesInRegion(address, size, false)) {
						if (other_id == association) continue;
						const auto* other = m_slot_images.try_get(other_id);
						if (other == nullptr || other->info.data != GuestRange {address, size}) {
							unsafe_alias = true;
							break;
						}
						if (other->usage.storage && !other->depth_id && !other->info.IsDepth() &&
						    !other->usage.render_target && !other->usage.video_out) {
							storage_owner = true;
						} else {
							unsafe_alias = true;
							break;
						}
					}
				}
				uint8_t value = 0;
				if (storage_owner && !unsafe_alias &&
				    DecodePackedStencilClear(packed_clear, value)) {
					vk::ClearValue stencil_clear {};
					stencil_clear.depthStencil = vk::ClearDepthStencilValue {0.0f, value};
					ClearImage(command, plane->depth_id, depth->backing.format,
					           {vk::ImageAspectFlagBits::eStencil,
					            plane->stencil_subresources.base_level,
					            plane->stencil_subresources.level_count,
					            plane->stencil_subresources.base_layer,
					            plane->stencil_subresources.layer_count}, stencil_clear);
				}
			}
			return false;
		}
		selected     = candidate_id;
		stencil_id   = candidate == vk::ImageAspectFlagBits::eStencil ? id : ImageId {};
		aspect       = candidate;
		subresources = candidate_subresources;
	}
	if (!selected) {
		return false;
	}
	auto&          image = m_slot_images[selected];
	vk::ClearValue clear {};
	if (aspect == vk::ImageAspectFlagBits::eColor) {
		if (!DecodeColorDwordFill(image.info.pixel_format, packed_clear, clear.color)) {
			return false;
		}
	} else {
		uint8_t stencil_clear = 0;
		if ((aspect == vk::ImageAspectFlagBits::eDepth &&
		     !DecodePackedDepthClear(image.info.pixel_format, packed_clear, clear.depthStencil.depth)) ||
		    (aspect == vk::ImageAspectFlagBits::eStencil &&
		     !DecodePackedStencilClear(packed_clear, stencil_clear))) {
			return false;
		}
		clear.depthStencil.stencil = stencil_clear;
	}
	ClearImage(command, selected, image.backing.format,
	           {aspect, subresources.base_level, subresources.level_count,
	            subresources.base_layer, subresources.layer_count}, clear);
	if (stencil_id) {
		TrackImage(stencil_id);
		CommitGpuWrite(m_slot_images[stencil_id]);
	}
	return true;
}

void TextureCache::ClearImage(CommandBuffer& command, ImageId id, vk::Format format,
                              const vk::ImageSubresourceRange& range, const vk::ClearValue& clear) {
	auto& image = m_slot_images[id];
	NoteDsRadianceCache(m_scheduler.CurrentTick(), image, "clear", range.baseMipLevel,
	                    range.baseArrayLayer);
    if(DemonsPrelightTrace::Enabled()&&DemonsPrelightTrace::Matches(image.info.data.address,image.info.data.size))
        DemonsPrelightTrace::Record({{"kind","explicit_clear"},{"tick",m_scheduler.CurrentTick()},
            {"image",DemonsPrelightTrace::Identity(image)},{"mip",range.baseMipLevel},
            {"levels",range.levelCount},{"layer",range.baseArrayLayer},{"layers",range.layerCount},
            {"format",uint32_t(format)},{"raw_color",std::array<uint32_t,4>{clear.color.uint32[0],
                clear.color.uint32[1],clear.color.uint32[2],clear.color.uint32[3]}}});
	const auto aspects = image.info.IsDepth() ? ImageViewOps::DepthAspectMask(image.backing.format)
	                                          : vk::ImageAspectFlagBits::eColor;
	EXIT_IF(range.baseMipLevel >= image.info.resources.levels);
	const auto layers = image.info.IsVolume()
	                        ? std::max(image.info.extent.depth >> range.baseMipLevel, 1u)
	                        : image.backing.layers;
	EXIT_IF(command.IsInvalid() || image.depth_id || !range.aspectMask || range.levelCount == 0 ||
	        range.levelCount > image.info.resources.levels - range.baseMipLevel ||
	        range.layerCount == 0 || range.baseArrayLayer >= layers ||
	        range.layerCount > layers - range.baseArrayLayer ||
	        (range.aspectMask & aspects) != range.aspectMask);
	const bool full_subresources = range.baseMipLevel == 0 &&
	                               range.levelCount == image.info.resources.levels &&
	                               range.baseArrayLayer == 0 && range.layerCount == layers;
	const bool full_image = range.aspectMask == aspects && full_subresources;
	TrackImage(id);
	if (!full_image && (image.IsBufferModified() || image.IsCpuDirty())) {
		InitializeImage(id);
		if (image.info.samples == 1 && (image.IsBufferModified() || image.IsCpuDirty())) {
			EXIT("TextureCache: image clear retained guest ownership\n");
		}
	}
	if (image.info.HasStencil() && (range.aspectMask & vk::ImageAspectFlagBits::eStencil)) {
		const auto stencil_id = AssociateStencil(id, image.info.stencil);
		if (!full_subresources) {
			RefreshImage(stencil_id);
		} else {
			TrackImage(stencil_id);
			CommitGpuWrite(m_slot_images[stencil_id]);
		}
	}
	command.EndRendering(PassEnd::ImageCopy);
	// Transfer clears use the backing format; aliased clears must encode through their view.
	if (format != image.backing.format || (image.info.IsVolume() && !full_image)) {
		EXIT_NOT_IMPLEMENTED(range.aspectMask != vk::ImageAspectFlagBits::eColor ||
		                     range.levelCount != 1);
		ImageViewInfo view {};
		view.format = format;
		view.type   = range.layerCount == 1 ? vk::ImageViewType::e2D : vk::ImageViewType::e2DArray;
		view.base_level  = range.baseMipLevel;
		view.base_layer  = range.baseArrayLayer;
		view.layer_count = range.layerCount;
		view.usage       = vk::ImageUsageFlagBits::eColorAttachment;
		image.Transit(vk::ImageLayout::eColorAttachmentOptimal,
		              vk::AccessFlagBits2::eColorAttachmentWrite, {}, command.Handle());
		vk::RenderingAttachmentInfo attachment {};
		attachment.imageView   = image.FindView(view);
		attachment.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
		attachment.loadOp      = vk::AttachmentLoadOp::eClear;
		attachment.storeOp     = vk::AttachmentStoreOp::eStore;
		attachment.clearValue  = clear;
		vk::RenderingInfo rendering {};
		rendering.renderArea.extent = {
		    std::max(image.backing.extent.width >> range.baseMipLevel, 1u),
		    std::max(image.backing.extent.height >> range.baseMipLevel, 1u)};
		rendering.layerCount           = range.layerCount;
		rendering.colorAttachmentCount = 1;
		rendering.pColorAttachments    = &attachment;
		command.Handle().beginRendering(&rendering);
		command.Handle().endRendering();
		CommitGpuWrite(image);
		NoteClearForRpStats(image, range, full_image);
		return;
	}
	// KYTY_RP_OPS: a full colour clear of a single-level, single-layer image waits for the next
	// pass that binds it over its whole area (loadOp CLEAR); any other use records it first.
	const RpFold::Shape shape {.color_aspect = range.aspectMask == vk::ImageAspectFlagBits::eColor,
	                           .full_image   = full_image,
	                           .levels       = image.info.resources.levels,
	                           .layers       = image.backing.layers,
	                           .samples      = image.info.samples,
	                           .volume       = image.info.IsVolume()};
	if (RpFold::Eligible(shape) && RpStats::FoldEnabled(command.GetGraphics().IsMesaTurnip())) {
		image.rp_fold.Fold(clear.color);
		CommitGpuWrite(image);
		NoteClearForRpStats(image, range, full_image);
		return;
	}
	image.Transit(vk::ImageLayout::eTransferDstOptimal, vk::AccessFlagBits2::eTransferWrite, {},
	              command.Handle());
	auto native_range = range;
	if (image.info.IsVolume()) {
		native_range.baseArrayLayer = 0;
		native_range.layerCount     = 1;
	}
	if (range.aspectMask == vk::ImageAspectFlagBits::eColor) {
		command.Handle().clearColorImage(image.backing.image, vk::ImageLayout::eTransferDstOptimal,
		                                 &clear.color, 1, &native_range);
	} else {
		command.Handle().clearDepthStencilImage(image.backing.image,
		                                        vk::ImageLayout::eTransferDstOptimal,
		                                        &clear.depthStencil, 1, &native_range);
	}
	CommitGpuWrite(image);
	NoteClearForRpStats(image, range, full_image);
}

// KYTY_RP_STATS: a full colour clear of a single-level, single-layer image is a loadOp CLEAR
// candidate until another use of the image transitions it (Image::Transit).
void TextureCache::NoteClearForRpStats(Image& image, const vk::ImageSubresourceRange& range,
                                       bool full_image) {
	if (!RpStats::Enabled()) return;
	const bool full_color = full_image && range.aspectMask == vk::ImageAspectFlagBits::eColor &&
	                        image.info.resources.levels == 1 && image.backing.layers == 1 &&
	                        image.info.samples == 1;
	RpStats::OnClear(full_color);
	image.rp_clear_pending = full_color;
}

void TextureCache::InvalidateMemory(uint64_t address, uint64_t size, RefreshCause::Source source) {
	address = Kernel::AddressFold::Fold(address); // guest -> host (kernel/addressFold.h)
	if (!GuestRange {address, size}.Valid()) {
		EXIT("TextureCache: invalid memory-invalidation range\n");
	}
	std::scoped_lock lock {m_lock};
	InvalidateCpuAliases(address, size, source);
}

void TextureCache::DownloadDepth(Image& image, Buffer& destination, uint64_t destination_offset) {
	const auto&    info             = image.info;
	const auto     layers           = info.resources.layers;
	const auto     full_slice_size  = info.linear_slice_stride;
	const auto     transfer_bytes   = DepthAspectTransferBytes(info.pixel_format);
	const uint64_t texels_per_slice = static_cast<uint64_t>(info.pitch) * info.extent.height;
	EXIT_NOT_IMPLEMENTED(transfer_bytes == 0 || texels_per_slice > UINT32_MAX ||
	                     texels_per_slice > UINT64_MAX / transfer_bytes ||
	                     texels_per_slice > UINT64_MAX / info.bytes_per_block);
	const uint64_t transfer_slice = texels_per_slice * transfer_bytes;
	const uint64_t guest_slice    = texels_per_slice * info.bytes_per_block;
	EXIT_NOT_IMPLEMENTED(transfer_slice > UINT64_MAX / layers);
	const uint64_t transfer_size = transfer_slice * layers;
	EXIT_NOT_IMPLEMENTED(guest_slice > full_slice_size);
	if (transfer_bytes == info.bytes_per_block) {
		if (!info.IsTiled()) {
			const auto copies = info.BufferCopies(destination_offset);
			image.Download(copies, destination.Handle(), destination_offset, info.data.size);
		} else {
			const auto copies = info.BufferCopies();
			m_tiler.TileImage(image, copies, destination.Handle(), destination_offset,
			                  info.data.size);
		}
		return;
	}
	EXIT_NOT_IMPLEMENTED(info.bytes_per_block != sizeof(uint16_t) ||
	                     transfer_bytes != sizeof(uint32_t));
	const std::array copies {vk::BufferImageCopy {0,
	                                              info.pitch,
	                                              info.extent.height,
	                                              {vk::ImageAspectFlagBits::eDepth, 0, 0, layers},
	                                              {},
	                                              info.extent}};
	auto host_linear = m_tiler.GetScratchBuffer(transfer_size);
	image.Download(copies, host_linear.buffer, 0, host_linear.size);
	const bool tiled        = info.IsTiled();
	auto guest_linear = tiled ? m_tiler.GetScratchBuffer(info.LinearSize(), host_linear.buffer)
	                          : TileManager::Result {destination.Handle(), destination_offset,
	                                                 destination.Size() - destination_offset};
	m_tiler.ConvertD16(host_linear, guest_linear, TileManager::D16Direction::Demote,
	                   DepthAspectTransferFormat(info.pixel_format) == vk::Format::eD32Sfloat,
	                   {.width               = info.extent.width,
	                    .height              = info.extent.height,
	                    .layers              = layers,
	                    .source_row_stride   = static_cast<uint64_t>(info.pitch) * sizeof(uint32_t),
	                    .target_row_stride   = static_cast<uint64_t>(info.pitch) * sizeof(uint16_t),
	                    .source_slice_stride = transfer_slice,
	                    .target_slice_stride = full_slice_size});
	if (tiled) {
		m_tiler.Tile(guest_linear.buffer, guest_linear.offset, guest_linear.size,
		             destination.Handle(), destination_offset, info.data.size, info);
	}
}

void TextureCache::DownloadImage(Image& image, Buffer& destination, uint64_t destination_offset,
                                 uint64_t destination_size, uint32_t levels) {
	if (!CanDownload(image)) {
		EXIT("TextureCache: invalid image download\n");
	}
	Common::PerfStats::Count(Common::PerfStats::Counter::ImageDownloadBytes, destination_size);
	// Buffer copies address guest texels.
	image.SetScaled(false);
	if (UploadBinding(image) == BindingType::DepthTarget) {
		EXIT_IF(destination_size != image.info.data.size || levels != image.info.resources.levels);
		DownloadDepth(image, destination, destination_offset);
		return;
	}

	const auto& info      = image.info;
	const auto  transform = info.GetColorTransform();
	if (info.IsTiled()) {
		const auto copies = info.BufferCopies(0, levels);
		m_tiler.TileImage(image, copies, destination.Handle(), destination_offset, destination_size,
		                  levels);
	} else if (transform != ColorTransform::None) {
		auto       linear = m_tiler.GetScratchBuffer(destination_size);
		const auto copies = info.BufferCopies(0, levels);
		image.Download(copies, linear.buffer, 0, linear.size);
		m_tiler.TransformColor(linear, {destination.Handle(), destination_offset, destination_size},
		                       transform, false);
	} else {
		const auto copies = info.BufferCopies(destination_offset, levels);
		image.Download(copies, destination.Handle(), destination_offset, destination_size);
	}
}

bool BufferCache::PreserveGpuImageForWrite(Buffer& target, uint64_t address, uint64_t size) {
	// The shader will write SOME dwords of the buffer, not necessarily all
	// texels. Without this GPU->GPU copy, InvalidateMemoryFromGPU clears the
	// image's authoritative GPU ownership and future image refreshes upload
	// stale guest bytes over the untouched texels. Keep this path optional
	// for Demon’s Souls and leave unsupported depth/alias layouts unchanged.
	address = Kernel::AddressFold::Fold(address);
	if (size == 0 || !target.IsInBounds(address, size)) return false;
	// A partial mip download is not enough when GPU ownership of the
	// *entire* image will be removed by the next write binding. Only take
	// the existing lossless whole-image path, with no depth/stencil alias.
	const auto selected = m_texture_cache.FindImageFromRange(address, size, false);
	if (!selected) return false;
	{
		std::scoped_lock lock {m_texture_cache.m_lock};
		const auto* image = m_texture_cache.m_slot_images.try_get(selected);
		if (image == nullptr || !image->registered || !image->SafeToDownload() ||
		    image->depth_id || !image->stencil_ids.empty() ||
		    image->info.data.address != address ||
		    !target.IsInBounds(image->info.data.address, image->info.data.size)) {
			return false;
		}
	}
	const bool copied = SynchronizeBufferFromImage(target, address, size);
	if (copied) {
		static std::atomic_uint32_t count {0};
		const auto n = count.fetch_add(1u, std::memory_order_relaxed) + 1u;
		if (n <= 16u || (n & (n - 1u)) == 0u) {
			Log::WriteToConsoleAndLog(fmt::format(
			    "[DS_GPU_WRITE_PRESERVE] copy={} addr=0x{:x} size={} owner_gpu_image=1\n",
			    n, address, size));
		}
	}
	return copied;
}

bool BufferCache::SynchronizeBufferFromImage(Buffer& buffer, uint64_t vaddr, uint64_t size) {
	const auto selected = m_texture_cache.FindImageFromRange(vaddr, size);
	if (!selected) {
		return false;
	}

	std::scoped_lock lock {m_texture_cache.m_lock};
	auto& image = m_texture_cache.m_slot_images[selected];
	// The GPU thread owns image retirement; CPU invalidation can dirty this image after lookup.
	if (!image.SafeToDownload()) {
		return false;
	}
	if (!buffer.IsInBounds(image.info.data.address, 1)) {
		return false;
	}
	const auto buf_offset = buffer.Offset(image.info.data.address);
	const auto available  = buffer.Size() - buf_offset;
	uint32_t   levels     = 0;
	uint64_t   copy_size  = 0;
	if (buffer.IsInBounds(image.info.data.address, image.info.data.size)) {
		levels    = image.info.resources.levels;
		copy_size = image.info.data.size;
	} else if (image.info.IsVolume() || image.info.resources.layers > 1) {
		// Array and volume slices are strided across the full mip chain.
		return false;
	} else {
		for (; levels < image.info.resources.levels; ++levels) {
			const auto& mip = image.info.mip_layout[levels];
			if (mip.size == 0 || mip.offset > available || mip.size > available - mip.offset) {
				break;
			}
			copy_size = std::max(copy_size, mip.offset + mip.size);
		}
	}
	if (copy_size == 0) {
		return false;
	}
	if (!m_texture_cache.CanDownload(image) ||
	    (TextureCache::UploadBinding(image) == TextureCache::BindingType::DepthTarget &&
	     copy_size != image.info.data.size)) {
		return false;
	}
	m_texture_cache.DownloadImage(image, buffer, buf_offset, copy_size, levels);
	// The copy rewrites these bytes on the GPU timeline: in-place readbacks wait for it.
	MarkWritten(image.info.data.address, copy_size);
	return true;
}

bool TextureCache::DownloadImageMemory(ImageId id, bool allow_wait) {
	auto& image = m_slot_images[id];
	if (image.depth_id) {
		return false;
	}
	if (!image.SafeToDownload() || !CanDownload(image)) {
		return false;
	}
	const auto range    = image.info.data;
	auto&      download = m_buffer_cache.GetUtilityBuffer(MemoryUsage::Download);
	auto [mapped, offset] =
	    download.Map(range.size, std::max<uint64_t>(image.info.bytes_per_block, 4), allow_wait);
	if (mapped == nullptr) {
		if (!allow_wait) return false;
		EXIT("TextureCache: failed to map reusable download buffer\n");
	}
	download.Commit();
	if (!LibKernel::Memory::TryReadBacking(range.address, mapped, range.size)) {
		return false;
	}
	download.Flush(offset, range.size);

	DownloadImage(image, download, offset, range.size, image.info.resources.levels);
	vk::BufferMemoryBarrier barrier {};
	barrier.srcAccessMask = vk::AccessFlagBits::eMemoryWrite | vk::AccessFlagBits::eTransferWrite |
	                        vk::AccessFlagBits::eShaderWrite;
	barrier.dstAccessMask = vk::AccessFlagBits::eHostRead;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.buffer              = download.Handle();
	barrier.offset              = offset;
	barrier.size                = range.size;
	m_scheduler.EndRendering(PassEnd::ImageCopy);
	m_scheduler.Current().Handle().pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
	                                               vk::PipelineStageFlagBits::eHost, {}, 0, nullptr,
	                                               1, &barrier, 0, nullptr);
	m_scheduler.DeferPriorityBackingWrite([&download, range, mapped, offset] {
		download.Invalidate(offset, range.size);
		LibKernel::Memory::WriteBacking(range.address, mapped, range.size);
		WalkFan::NoteBackingWrite(Kernel::AddressFold::Fold(range.address), range.size);
	}, range.address, range.size);
	return true;
}

bool TextureCache::CanDownloadInChunks(const Image& image, uint64_t capacity) const {
	if (image.scaled || image.info.IsVolume() || image.info.IsDepth() ||
	    (!image.info.IsTiled() && image.info.GetColorTransform() != ColorTransform::None) ||
	    !CanDownload(image))
		return false;
	for (uint32_t level = 0; level < image.info.resources.levels; ++level) {
		ImageInfo           window;
		vk::BufferImageCopy copy;
		uint32_t            rows = 0;
		if (!image.info.ReadbackChunk(level, image.info.resources.layers - 1, 0, capacity, window,
		                              copy, rows))
			return false;
		const auto height =
		    (uint64_t {image.info.MipExtent(level).height} + image.info.tiling.texel_height - 1) /
		    image.info.tiling.texel_height;
		if (rows < height) {
			const auto alignment = image.info.IsTiled() ? image.info.tiling.block.block_height : 1u;
			const auto last      = static_cast<uint32_t>((height - 1) / alignment * alignment);
			if (!image.info.ReadbackChunk(level, image.info.resources.layers - 1, last, capacity,
			                              window, copy, rows))
				return false;
		}
	}
	return true;
}

// One window per pass. Keep ownership until all windows reach guest backing memory.
// A later CPU/buffer/GPU write or native image use restarts the cursor.
bool TextureCache::DownloadImageMemoryChunk(ImageId id, uint64_t capacity) {
	auto& image = m_slot_images[id];
	if (m_written_window.image != id || m_written_window.version != image.ContentVersion())
		m_written_window = {id, image.ContentVersion(), 0, 0, 0};
	auto&               cursor = m_written_window;
	ImageInfo           window;
	vk::BufferImageCopy copy;
	uint32_t            rows = 0;
	if (!image.info.ReadbackChunk(cursor.level, cursor.layer, cursor.row, capacity, window, copy,
	                              rows)) {
		cursor = {};
		return false;
	}
	auto& download = m_buffer_cache.GetUtilityBuffer(MemoryUsage::Download);
	auto [mapped, offset] =
	    download.Map(window.data.size, std::max<uint64_t>(image.info.bytes_per_block, 4), false);
	if (!mapped) return false;
	download.Commit();
	if (!LibKernel::Memory::TryReadBacking(window.data.address, mapped, window.data.size))
		return false;
	download.Flush(offset, window.data.size);
	const std::array regions {copy};
	if (window.IsTiled()) {
		m_tiler.TileImage(image, regions, download.Handle(), offset, window.data.size, 1, &window);
	} else if (window.GetColorTransform() != ColorTransform::None) {
		auto linear = m_tiler.GetScratchBuffer(window.data.size);
		image.Download(regions, linear.buffer, 0, linear.size);
		m_tiler.TransformColor(linear, {download.Handle(), offset, window.data.size},
		                       window.GetColorTransform(), false);
	} else {
		copy.bufferOffset = offset;
		const std::array direct {copy};
		image.Download(direct, download.Handle(), offset, window.data.size);
	}
	Common::PerfStats::Count(Common::PerfStats::Counter::ImageDownloadBytes, window.data.size);
	vk::BufferMemoryBarrier barrier {};
	barrier.srcAccessMask = vk::AccessFlagBits::eMemoryWrite | vk::AccessFlagBits::eTransferWrite |
	                        vk::AccessFlagBits::eShaderWrite;
	barrier.dstAccessMask = vk::AccessFlagBits::eHostRead;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.buffer              = download.Handle();
	barrier.offset              = offset;
	barrier.size                = window.data.size;
	m_scheduler.EndRendering(PassEnd::ImageCopy);
	m_scheduler.Current().Handle().pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
	                                               vk::PipelineStageFlagBits::eHost, {}, 0, nullptr,
	                                               1, &barrier, 0, nullptr);
	m_scheduler.DeferPriorityBackingWrite([&download, range = window.data, mapped, offset] {
		download.Invalidate(offset, range.size);
		LibKernel::Memory::WriteBacking(range.address, mapped, range.size);
		WalkFan::NoteBackingWrite(Kernel::AddressFold::Fold(range.address), range.size);
	}, window.data.address, window.data.size);
	const auto completion_tick = m_scheduler.CurrentTick();
	{
		const Common::PerfStats::ScopedWaitSite wait_site(Common::PerfStats::Wait::SemGcImageChunk);
		m_scheduler.Wait(completion_tick);
		m_scheduler.WaitPriorityOperations(completion_tick);
	}
	++m_log_writeback_chunks;
	m_log_writeback_chunk_bytes += window.data.size;
	cursor.row += rows;
	const auto height = (uint64_t {image.info.MipExtent(cursor.level).height} +
	                     image.info.tiling.texel_height - 1) /
	                    image.info.tiling.texel_height;
	if (cursor.row >= height) {
		cursor.row = 0;
		if (++cursor.layer == image.info.resources.layers) {
			cursor.layer = 0;
			++cursor.level;
		}
	}
	if (cursor.level != image.info.resources.levels) return false;
	cursor = {};
	return true;
}

bool TextureCache::PublishGpuImagesForBufferAccess(uint64_t address,uint64_t size) {
    address=Kernel::AddressFold::Fold(address);
    if(!GuestRange{address,size}.Valid())return false;
    std::scoped_lock lock{m_lock};
    std::vector<ImageId> candidates;
    for(const auto id:FindImagesInRegion(address,size,true)){
        const auto* image=m_slot_images.try_get(id);
        if(!image||!image->registered||!image->IsGpuModified()||!image->Overlaps(address,size)||
            image->depth_id||!image->stencil_ids.empty()||!image->SafeToDownload()||
            image->info.data.size>(uint64_t{256}<<20u)||!CanDownload(*image))continue;
        // A whole-image publication must not overwrite a different GPU owner
        // anywhere in its full range. Unlike the old containment-only helper,
        // this also permits independent images covered by one wider SSBO/DMA.
        bool conflict=false;
        const auto& range=image->info.data;
        for(const auto other_id:FindImagesInRegion(range.address,range.size,true)){
            if(other_id==id)continue;
            const auto* other=m_slot_images.try_get(other_id);
            if(other&&other->registered&&other->IsGpuModified()&&other->Overlaps(range.address,range.size)){
                conflict=true;break;
            }
        }
        if(!conflict)candidates.push_back(id);
    }
    bool published=false;
    for(const auto id:candidates){
        auto* image=m_slot_images.try_get(id);
        if(image&&image->registered&&image->IsGpuModified()&&image->SafeToDownload())
            published|=BcAlias::Publish(*this,*image);
    }
    return published;
}

void TextureCache::InvalidateMemoryFromGPU(uint64_t address, uint64_t size,
                                           RefreshCause::Source source) {
	address = Kernel::AddressFold::Fold(address);
    DemonsPrelightTrace::Range(m_scheduler.CurrentTick(),"gpu_invalidate",address,size,uint64_t(source)); // guest -> host (kernel/addressFold.h)
	if (!GuestRange {address, size}.Valid()) {
		return;
	}
	std::scoped_lock lock {m_lock};
	for (const auto id: FindImagesInRegion(address, size, true)) {
		auto& image = m_slot_images[id];
		if (image.info.data.address != address &&
		    (!DemonsPcRenderParity::Enabled() || !image.Overlaps(address,size) || image.IsGpuModified())) {
			// Unresolved competing GPU owners cannot be discarded without a byte-ownership proof.
			continue;
		}
		if (image.IsGpuModified()) {
			image.ClearGpuModified();
		}
		if (!image.IsBufferModified()) {
			image.buffer_source = source;
		}
		image.MarkBufferModified();
	}
}

// The PC U59 renderer preserves GPU-owned subresources when only some guest
// layers were replaced by the CPU. Extend the Android per-layer path to the
// RGBA16F 360-layer light atlas. Partial writes INSIDE a tiled layer are
// intentionally excluded: uploading its entire layer would lose GPU pixels.
static bool DsColorAtlasFullLayerUpdate(const ImageInfo& info, uint64_t addr, uint64_t bytes) {
	constexpr uint64_t LayerBytes = uint64_t {256} * 256u * 8u;
	if (info.pixel_format != vk::Format::eR16G16B16A16Sfloat ||
	    info.extent.width != 256u || info.extent.height != 256u ||
	    info.resources.levels != 1u || info.resources.layers != 360u ||
	    info.data.size != 360u * LayerBytes ||
	    info.linear_slice_stride != LayerBytes ||
	    bytes == 0u || addr > UINT64_MAX - bytes) return false;
	const auto start = std::max(addr, info.data.address);
	const auto finish = std::min(addr + bytes, info.data.End());
	return start < finish && (start - info.data.address) % LayerBytes == 0u &&
	       (finish - info.data.address) % LayerBytes == 0u;
}

void TextureCache::InvalidateCpuAliases(uint64_t address, uint64_t size,
                                        RefreshCause::Source source) {
	address = Kernel::AddressFold::Fold(address);
    DemonsPrelightTrace::Range(m_scheduler.CurrentTick(),"cpu_invalidate",address,size,uint64_t(source)); // guest -> host (kernel/addressFold.h)
	// Demon’s Souls streams CPU data into individual shadow-array slices while
	// the GPU owns the other rendered slices. The old whole-image dirty flag
	// uploaded stale guest data over all layers on next use. The opt-in below
	// retains GPU layers and releases watchers only over the touched CPU slices.
	const char* layer_env = std::getenv("KYTY_DS_GPU_LAYER_KEEP");
	const bool keep_gpu_layers = layer_env != nullptr && layer_env[0] == '1' &&
	                             layer_env[1] == '\0';
	const auto page_begin = Common::AlignDown(address, TRACKER_PAGE_SIZE);
	const auto page_end   = Common::AlignUp(address + size, TRACKER_PAGE_SIZE);
	for (const auto id: FindImagesInRegion(address, size, true)) {
		auto owner = m_slot_images.try_get(id);
		if (owner == nullptr) {
			continue;
		}
		if (!owner->IsCpuDirty()) {
			owner->dirty_source = source;
		}
		if (owner->Overlaps(address, size)) {
			const auto& info = owner->info;
			const auto layers = info.resources.layers;
			const uint64_t stride = layers != 0 ? info.data.size / layers : 0;
			const bool partial_eligible =
			    keep_gpu_layers && owner->registered && !owner->depth_id &&
			    owner->stencil_ids.empty() && owner->IsGpuModified() &&
			    !owner->IsBufferModified() && !owner->IsMaybeCpuDirty() &&
			    (!owner->IsCpuDirty() || !owner->kept_gpu_layers.empty()) &&
			    owner->IsTracked() && owner->track_addr == info.data.address &&
			    owner->track_addr_end == info.data.End() &&
			    info.IsTiled() && !info.IsVolume() && info.samples == 1 &&
			    owner->backing.samples == 1 && info.resources.levels == 1 && info.linear_slice_stride != 0 &&
			    layers >= 4 && layers <= 512 && info.data.size != 0 &&
			    info.data.size % layers == 0 && stride % TRACKER_PAGE_SIZE == 0 &&
			    info.data.address % TRACKER_PAGE_SIZE == 0 &&
			    info.metadata.compression == VideoOutCompression::Uncompressed &&
			    size != 0 &&
			    ((info.IsDepth() && layers <= 256) ||
			     (!info.IsDepth() && DsColorAtlasFullLayerUpdate(info, address, size)));
			if (partial_eligible) {
				const auto start = std::max(address, info.data.address);
				const auto finish = std::min(address + size, info.data.End());
				const uint32_t first = static_cast<uint32_t>((start - info.data.address) / stride);
				const uint32_t last = static_cast<uint32_t>((finish - 1 - info.data.address) / stride);
				if (owner->kept_gpu_layers.empty()) {
					owner->kept_gpu_layers.resize(layers);
				}
				for (uint32_t layer = first; layer <= last; ++layer) {
					const uint64_t base = info.data.address + uint64_t {layer} * stride;
					const bool already_unwatched = std::ranges::any_of(owner->kept_unwatched,
					    [base](const GuestRange& range) { return range.address == base; });
					// A prior partial UNMAP marks this layer guest-dirty but keeps
					// its watcher for the remap. The actual CPU write must release
					// that watcher to finish the faulting instruction.
					if (!already_unwatched) {
						m_page_manager.UpdatePageWatchers<false>(base, stride);
						owner->kept_unwatched.push_back({base, stride});
					}
					owner->kept_gpu_layers[layer] = 1;
				}
				if (!info.IsDepth()) {
					static std::atomic_uint32_t events {0};
					const auto n = events.fetch_add(1u, std::memory_order_relaxed);
					if (n < 16u || n % 1024u == 0u) {
						Log::WriteToConsoleAndLog(fmt::format(
						    "[DS_COLOR_ATLAS_GPU_KEEP] phase=cpu_write owner=0x{:x} "
						    "guest=0x{:x} affected={}-{}/{} bytes={}\n",
						    info.data.address, address, first, last, layers, size));
					}
				}
				owner->MarkCpuDirty();
				static std::atomic<uint32_t> reported {0};
				if (reported.fetch_add(1, std::memory_order_relaxed) < 16) {
					LOGF("[DS_GPU_LAYER_KEEP] cpu_write=0x%016" PRIx64
					     " size=%" PRIu64 " first_layer=%u last_layer=%u of %u\n",
					     address, size, first, last, layers);
				}
				continue;
			}
			owner->MarkCpuDirty();
			UntrackImage(id);
			continue;
		}
		const auto image_begin = owner->info.data.address;
		const auto image_end   = owner->info.data.End();
		if (page_end < image_end) {
			UntrackImageHead(id);
		} else if (image_begin < page_begin) {
			UntrackImageTail(id);
		} else {
			MarkAsMaybeDirty(id, *owner);
		}
	}
}

bool TextureCache::IsColorMetadataRange(uint64_t address, uint64_t size) {
	address = Kernel::AddressFold::Fold(address); // guest -> host (kernel/addressFold.h)
	std::scoped_lock lock {m_lock};
	auto             next = m_color_metadata_ranges.upper_bound(address);
	if (next == m_color_metadata_ranges.begin()) {
		return false;
	}
	const auto& [start, length] = *std::prev(next);
	return address - start <= length && size <= length - (address - start);
}

bool TextureCache::IsMeta(uint64_t address) {
	address = Kernel::AddressFold::Fold(address); // guest -> host (kernel/addressFold.h)
	std::scoped_lock lock {m_lock};
	const auto       found = m_surface_metas.find(address);
	return found != m_surface_metas.end();
}

bool TextureCache::IsMetaCleared(uint64_t address, uint32_t slice,
                                 uint32_t* fill_value, bool* fill_known) {
	address = Kernel::AddressFold::Fold(address);
	std::scoped_lock lock {m_lock};
	const auto found = m_surface_metas.find(address);
	if (found == m_surface_metas.end() || slice >= found->second.clear_mask.size()) {
		if (fill_known != nullptr) *fill_known = false;
		return false;
	}
	if (fill_value != nullptr) *fill_value = found->second.fill_value;
	if (fill_known != nullptr) *fill_known = found->second.fill_known;
	return found->second.clear_mask.test(slice);
}

bool TextureCache::InvalidateUnprovenHtileWrite(uint64_t address) {
	address = Kernel::AddressFold::Fold(address);
	std::scoped_lock lock {m_lock};
	const auto found = m_surface_metas.find(address);
	if (found == m_surface_metas.end() ||
	    found->second.type != MetaDataInfo::Type::HTile) return false;
	found->second.clear_mask.reset();
	found->second.sample_depth_done = false;
	found->second.fill_known = false;
	return true;
}

bool TextureCache::ClearMeta(uint64_t address) {
	address = Kernel::AddressFold::Fold(address); // guest -> host (kernel/addressFold.h)
	std::scoped_lock lock {m_lock};
	const auto       found = m_surface_metas.find(address);
	if (found == m_surface_metas.end()) {
		return false;
	}
	found->second.clear_mask.set();
	found->second.sample_depth_done = false;
	found->second.fill_known = false;
	found->second.clear_origin={"explicit_or_legacy_clear",address,found->second.range_size,0,m_scheduler.CurrentTick()};
	return true;
}

bool TextureCache::ClearMeta(uint64_t address, uint32_t fill_value) {
	address = Kernel::AddressFold::Fold(address);
	std::scoped_lock lock {m_lock};
	const auto found = m_surface_metas.find(address);
	if (found == m_surface_metas.end()) return false;
	found->second.clear_mask.set();
	found->second.sample_depth_done = false;
	found->second.fill_value = fill_value;
	found->second.fill_known = true;
	found->second.clear_origin={"legacy_fill",address,found->second.range_size,0,m_scheduler.CurrentTick()};
	return true;
}

TextureCache::MetaClearOrigin TextureCache::GetMetaClearOrigin(uint64_t address) {
    address=Kernel::AddressFold::Fold(address);
    std::scoped_lock lock{m_lock};
    const auto found=m_surface_metas.find(address);
    return found==m_surface_metas.end()?MetaClearOrigin{}:found->second.clear_origin;
}

bool TextureCache::ClearMetaRange(uint64_t address,uint64_t size,uint32_t fill_value,bool fill_known,const char* source,uint64_t shader) {
    address=Kernel::AddressFold::Fold(address);
    static const bool slices=[] {const char* v=std::getenv("KYTY_HTILE_SLICE_CLEAR");return v&&v[0]=='1';}();
    static const bool size_rule=[] {const char* v=std::getenv("KYTY_HTILE_SIZE_RULE");return v&&v[0]=='1';}();
    std::scoped_lock lock {m_lock};
    auto it=m_surface_metas.find(address);
    if(it==m_surface_metas.end()){
        if(!slices)return false;
        it=m_surface_metas.upper_bound(address);
        if(it==m_surface_metas.begin())return false;
        --it;
        if(it->second.type!=MetaDataInfo::Type::HTile)return false;
    }
    auto& meta=it->second;
    if(meta.type!=MetaDataInfo::Type::HTile){
        if(it->first!=address)return false;
        meta.clear_mask.set();meta.sample_depth_done=false;
        meta.fill_value=fill_value;meta.fill_known=fill_known;
        meta.clear_origin={source,address,size,shader,m_scheduler.CurrentTick()};
        return true;
    }
    if(size_rule&&it->first==address&&meta.range_size&&size>meta.range_size){
        m_surface_metas.erase(it);return false;
    }
    if(!slices&&it->first==address){
        meta.clear_mask.set();
    }else{
        const auto result=DemonsPcRenderParity::MetaLayers(it->first,meta.range_size,meta.layers,address,size,slices,size_rule);
        if(!result.count)return false;
        for(uint32_t i=result.first;i<result.first+result.count&&i<meta.clear_mask.size();++i)meta.clear_mask.set(i);
    }
    meta.sample_depth_done=false;meta.fill_value=fill_value;meta.fill_known=fill_known;
    meta.clear_origin={source,address,size,shader,m_scheduler.CurrentTick()};
    return address==it->first;
}

bool TextureCache::TouchMeta(uint64_t address, uint32_t slice, bool is_clear) {
	address = Kernel::AddressFold::Fold(address); // guest -> host (kernel/addressFold.h)
	std::scoped_lock lock {m_lock};
	const auto       found = m_surface_metas.find(address);
	if (found == m_surface_metas.end() || slice >= found->second.clear_mask.size()) {
		return false;
	}
	found->second.clear_mask.set(slice, is_clear);
	if (slice == 0) found->second.sample_depth_done = false;
	return true;
}

bool TextureCache::IsRegionRegistered(uint64_t address, uint64_t size) {
	address = Kernel::AddressFold::Fold(address); // guest -> host (kernel/addressFold.h)
	std::scoped_lock lock {m_lock};
	return !FindImagesInRegion(address, size, false).empty();
}

bool TextureCache::IsRegionGpuModified(uint64_t address, uint64_t size) {
	address = Kernel::AddressFold::Fold(address); // guest -> host (kernel/addressFold.h)
	if (!GuestRange {address, size}.Valid()) return false;
	static const bool fast = [] {
		const char* v = std::getenv("KYTY_DS_PM4_EMPTY_OWNER");
		return v && v[0] == '1' && v[1] == '\0';
	}();
	// Cache only topology, not GPU dirty state. Even a clean registered
	// image may become a writer without a registration epoch change.
	const bool cacheable = fast && size <= 16 * 1024 * 1024;
	thread_local Common::EmptyOwnerRangeMemo empty_owners;
	if (cacheable) {
		const auto epoch = m_image_registration_epoch.load(std::memory_order_acquire);
		if (size <= 4096 && address % 4096 + size <= 4096) {
			const auto& hint = EmptyPageHint(address / 4096);
			if (hint.page == address / 4096 && hint.epoch == epoch) return false;
		}
		if (empty_owners.Contains(epoch, address, size)) return false;
	}
	std::scoped_lock lock {m_lock};
	const auto images = FindImagesInRegion(address, size, false);
	bool has_owner = false;
	for (const auto id: images) {
		const auto* image = m_slot_images.try_get(id);
		if (image != nullptr && image->registered) {
			has_owner = true;
			if (image->IsGpuModified()) return true;
		}
	}
	if (cacheable && !has_owner) {
		empty_owners.Remember(m_image_registration_epoch.load(std::memory_order_relaxed),
		                      address, size);
	}
	return false;
}

// A Vulkan image can be authoritative for indirect-dispatch words at an offset
// inside its guest backing. FindImageFromRange only accepts an exact base address,
// so the texel-buffer synchronization path does not cover that situation.
// Publish at most one unambiguous, GPU-modified image through the existing
// GPU-to-GPU detiling/download path. Nothing is read back by the CPU.
bool TextureCache::PublishGpuImageForIndirectArgs(uint64_t address, uint64_t size,
                                                   GpuImagePublication* details) {
	address = Kernel::AddressFold::Fold(address);
	if (!GuestRange {address, size}.Valid()) return false;
	static const bool fast = [] {
	    const char* v = std::getenv("KYTY_DS_LOOKUP_FAST");
	    return v && v[0] == '1' && v[1] == '\0';
	}();
	constexpr uint64_t FinePage = 4096;
	const uint64_t page = address / FinePage;
	const bool cacheable = fast && size <= EmptyImageRangeCache::MaxSize;
	const bool page_cacheable = cacheable && (address % FinePage) + size <= FinePage;
	auto& empty = EmptyPageHint(page);
	bool prove_range = false;
	if (cacheable) {
		const auto epoch = m_image_registration_epoch.load(std::memory_order_acquire);
		if (page_cacheable && empty.page == page && empty.epoch == epoch) {
			UfcPerf::NoteFastPath(UfcPerf::FastPath::ImageEmptyPage);
			return false;
		}
		const auto observation = EmptyRangeHints().Observe(this, epoch, address, size);
		if (observation == EmptyImageRangeCache::Observation::Empty) {
			UfcPerf::NoteFastPath(UfcPerf::FastPath::ImageEmptyRange);
			return false;
		}
		prove_range = observation == EmptyImageRangeCache::Observation::Repeated;
	}
	UfcPerf::NoteFastPath(UfcPerf::FastPath::ImageSearch);
	std::scoped_lock lock {m_lock};
	const auto proof_epoch = cacheable ? m_image_registration_epoch.load(std::memory_order_relaxed) : 0u;
	bool has_page_owner = false;
	bool has_range_owner = false;
	ImageId selected {};
	const auto consider = [&](ImageId id) {
		const auto* image = m_slot_images.try_get(id);
		if (!image || !image->registered) return true;
		if (page_cacheable && !has_page_owner) {
			if (!image->Overlaps(page * FinePage, FinePage, false)) return true;
			has_page_owner = true;
		}
		if (!image->IsGpuModified() || !image->Overlaps(address, size, false)) return true;
		const auto& range = image->info.data;
		if (details && !selected) {
			*details = {image->depth_id ? "stencil_alias" : "range_not_covered",
			            range.address, range.size, static_cast<uint32_t>(image->backing.format),
			            image->backing.samples};
		}
		if (image->depth_id) return true;
		if (range.address > address || range.size < size ||
		    address - range.address > range.size - size) return true;
		if (selected) {
			const auto* previous = m_slot_images.try_get(selected);
			const bool exact_layout = previous != nullptr &&
			    range.address == address && range.size == size &&
			    previous->info.data.address == address && previous->info.data.size == size &&
			    SameBacking(previous->info, image->info, true);
			switch (GpuImagePublishPolicy::ChooseAlias(
			    previous != nullptr ? previous->gpu_write_order : 0u,
			    image->gpu_write_order, exact_layout)) {
				case GpuImagePublishPolicy::Decision::Replace: selected = id; break;
				case GpuImagePublishPolicy::Decision::Keep: break;
				case GpuImagePublishPolicy::Decision::Refuse:
					if (details) details->failure = "conflicting_owners";
					return false;
			}
		} else {
			selected = id;
		}
		return true;
	};
	// SRT queries usually span a few bytes in one image-index page. Visit
	// that page directly under m_lock instead of materializing a temporary
	// owner list and touching each image's query epoch. No content/dirty
	// state is cached. Cross-page reads retain the deduplicating old path.
	ImagePageTable::PageRange pages{};
	const auto inspect = [&](auto&& visitor) {
		if (fast && ImagePageTable::TryGetPageRange(address, size, pages) &&
		    pages.last_exclusive - pages.first == 1) {
			const auto* owners = m_image_page_table.Find(pages.first);
			if (owners) for (const auto id : *owners) if (!visitor(id)) return false;
			// The coarse index covered the entire fine page.
			if (page_cacheable && !has_page_owner) empty = {page, proof_epoch};
		} else {
			for (const auto id : FindImagesInRegion(address, size, false)) {
				if (!visitor(id)) return false;
			}
		}
		return true;
	};
	if (prove_range) {
		// Hoist admission outside the owner loop. Cold/colliding requests retain
		// the old dirty-first scan; a repeated request also checks CLEAN owners.
		if (!inspect([&](ImageId id) {
			const auto* image = m_slot_images.try_get(id);
			if (image && image->registered && image->Overlaps(address, size, false)) has_range_owner = true;
			return consider(id);
		})) return false;
	} else if (!inspect(consider)) {
		return false;
	}
	if (prove_range && !has_range_owner && (!page_cacheable || has_page_owner)) {
		EmptyRangeHints().Remember(this, proof_epoch, address, size);
	} else if (prove_range && has_range_owner) {
		EmptyRangeHints().Decline(this, proof_epoch, address, size);
	}
	if (!selected) return false;
	auto& image = m_slot_images[selected];
	if (details) {
		*details = {nullptr, image.info.data.address, image.info.data.size,
		            static_cast<uint32_t>(image.backing.format), image.backing.samples};
	}
	// The #645 Demon capture recorded 21 unresolved SRT reads from a GPU-owned
	// image with owner_cpu_dirty. A readback of the old Vulkan image is unsafe
	// while guest CPU writes are pending; merely ignoring the dirty flag would
	// return stale data. First publish the CPU changes into that *same* image
	// using the existing coherent upload, then publish its updated native
	// contents to the GPU buffer cache for subsequent indirect/SRT reads.
	// This does not fabricate any shader values or bypass data ownership.
	if ((image.IsCpuDirty() || image.IsBufferModified()) &&
	    image.info.samples == 1 &&
	    image.info.metadata.compression == VideoOutCompression::Uncompressed) {
		RefreshImage(selected);
	}
	if (!image.SafeToDownload()) {
		if (details) details->failure = image.IsBufferModified() ? "owner_buffer_dirty" :
		                                image.IsCpuDirty() ? "owner_cpu_dirty" : "owner_not_readable";
		return false;
	}
	const bool published = BcAlias::Publish(*this, image);
	if (!published && details) details->failure = "unsupported_readback";
	return published;
}

void TextureCache::RestoreMappedProtection(uint64_t address, uint64_t size) {
	// This compatibility path is enabled only for PPSA01341. No other title's
	// kernel map protections or image-cache tracking are altered.
	const char* env = std::getenv("KYTY_DS_GPU_LAYER_KEEP");
	if (env == nullptr || env[0] != '1' || env[1] != '\0') return;
	address = Kernel::AddressFold::Fold(address);
	if (!GuestRange {address, size}.Valid()) return;
	m_page_manager.RestoreMappedProtection(address, size);
}

void TextureCache::UnmapMemory(uint64_t address, uint64_t size) {
	address = Kernel::AddressFold::Fold(address); // guest -> host (kernel/addressFold.h)
	if (!GuestRange {address, size}.Valid()) {
		EXIT("TextureCache: invalid unmap range\n");
	}
	std::scoped_lock lock {m_lock};
	for (auto metadata = m_surface_metas.begin(); metadata != m_surface_metas.end();) {
		const auto base = metadata->first;
		if (base >= address && base < address + size) {
			metadata = m_surface_metas.erase(metadata);
		} else {
			++metadata;
		}
	}
	auto images = FindImagesInRegion(address, size, false);
	const char* layer_env = std::getenv("KYTY_DS_GPU_LAYER_KEEP");
	const bool keep_layers = layer_env != nullptr && layer_env[0] == '1' &&
	                         layer_env[1] == '\0';
	for (const auto id: images) {
		auto owner = m_slot_images.try_get(id);
		if (owner == nullptr) continue;
		const auto& info = owner->info;
		const auto layers = info.resources.layers;
		const uint64_t stride = layers != 0 ? info.data.size / layers : 0;
		const bool partial_eligible =
		    keep_layers && owner->registered && !owner->depth_id &&
		    owner->stencil_ids.empty() && owner->IsGpuModified() &&
		    !owner->IsBufferModified() && !owner->IsMaybeCpuDirty() &&
		    (!owner->IsCpuDirty() || !owner->kept_gpu_layers.empty()) &&
		    owner->IsTracked() && owner->track_addr == info.data.address &&
		    owner->track_addr_end == info.data.End() &&
		    info.IsTiled() && !info.IsVolume() &&
		    info.samples == 1 && owner->backing.samples == 1 &&
		    info.resources.levels == 1 && info.linear_slice_stride != 0 &&
		    layers >= 4 && layers <= 512 && stride != 0 &&
		    info.data.size % layers == 0 && stride % TRACKER_PAGE_SIZE == 0 &&
		    info.data.address % TRACKER_PAGE_SIZE == 0 &&
		    info.metadata.compression == VideoOutCompression::Uncompressed &&
		    ((info.IsDepth() && layers <= 256) ||
		     (!info.IsDepth() && DsColorAtlasFullLayerUpdate(info, address, size)));
		if (partial_eligible) {
			const auto begin = std::max(address, info.data.address);
			const auto end = std::min(address + size, info.data.End());
			if (begin < end) {
				const uint32_t first = static_cast<uint32_t>((begin - info.data.address) / stride);
				const uint32_t last = static_cast<uint32_t>((end - 1 - info.data.address) / stride);
				if (last - first + 1 < layers) {
					// Unmapping one shadow-array layer does not invalidate the
					// GPU-rendered siblings. Mark only the affected layers as
					// CPU-owned; the guest remap path restores page protection
					// before subsequent writes.
					if (owner->kept_gpu_layers.empty()) owner->kept_gpu_layers.resize(layers);
					for (uint32_t layer = first; layer <= last; ++layer) {
						owner->kept_gpu_layers[layer] = 1;
					}
					owner->MarkCpuDirty();
					if (!info.IsDepth()) {
						static std::atomic<uint32_t> events {0};
						const auto n = events.fetch_add(1u, std::memory_order_relaxed);
						if (n < 16u || n % 1024u == 0u) {
							Log::WriteToConsoleAndLog(fmt::format(
							    "[DS_COLOR_ATLAS_GPU_KEEP] phase=unmap owner=0x{:x} "
							    "guest=0x{:x} affected={}-{}/{} bytes={}\n",
							    info.data.address, address, first, last, layers, size));
						}
					}
					static std::atomic<uint32_t> reported {0};
					if (reported.fetch_add(1, std::memory_order_relaxed) < 24) {
						LOGF("[DS_GPU_LAYER_KEEP] partial_unmap=0x%016" PRIx64
						     " bytes=%" PRIu64 " layers=%u-%u/%u retained=%u\n",
						     address, size, first, last, layers,
						     layers - (last - first + 1));
					}
					continue;
				}
			}
		}
		// Complete unmaps, unsupported layouts or CPU-only images retain the
		// original conservative whole-image invalidation behavior.
		FreeImage(id);
	}
}

void TextureCache::TrimGtInactiveBackings() {
	const bool astro=UfcPerf::AstroEnabled();
    if ((!m_gt_prealloc_reclaim && !astro) || !m_scheduler.Active() || m_gc_tick < 12 ||
	    (m_gt_last_alternate_trim && m_gc_tick - m_gt_last_alternate_trim < 12))
		return;
    if(astro) {
        m_gt_last_alternate_trim=m_gc_tick;
        if(m_graphics.GetLiveDeviceMemory()<m_pressure_gc_memory)return;
    }
	const auto available = Common::ReadProcessMemory().available;
    if(astro) {
        if(!GpuBudget::AstroTrimAlternates(m_graphics.GetLiveDeviceMemory(),m_pressure_gc_memory,available))return;
    } else if (!available || *available >= GpuBudget::kGtPreallocLowRam) return;
	m_gt_last_alternate_trim = m_gc_tick;
	uint64_t bytes_queued = 0;
	uint32_t images_queued = 0;
	// Limit to cold/unbound images: alternate backing is never authoritative,
	// but old cached image views may still be in flight. Image defers Vulkan
	// destruction to after the submission completes, then destroys old views.
	m_lru_cache.ForEachItemBelow(m_gc_tick - 8, [&](ImageId id) {
		auto* image = m_slot_images.try_get(id);
		if (image == nullptr || !image->registered || image->depth_id ||
		    image->binding.is_bound || image->binding.is_target)
			return false;
        if(astro && !GpuBudget::AstroAlternateEligible(image->registered,bool(image->depth_id),
           image->bindless_pinned,image->binding.is_bound,image->binding.is_target,image->usage.video_out,
           !image->kept_gpu_layers.empty()||!image->kept_unwatched.empty()))return false;
		const uint64_t freed = image->ReleaseInactiveBacking();
		if (freed == 0) return false;
		bytes_queued += freed;
		++images_queued;
		return bytes_queued >= 256u * GpuBudget::MiB || images_queued >= 48;
	});
	if (!images_queued) return;
    if(astro) {
        // The alternate handles are retired by the existing completion callback.
        // Do NOT force submission/wait or subtract queued bytes from live usage.
        Log::WriteToConsoleAndLog(fmt::format(
            "[ASTRO_ALTERNATE_RECLAIM] host_available={}MiB queued={}MiB images={} tick={} forced_wait=0\\n",
            *available/GpuBudget::MiB,bytes_queued/GpuBudget::MiB,images_queued,m_gc_tick));
        return;
    }
	// Deferred destruction must run before the following texture allocation.
	m_scheduler.Finish();
	Log::WriteToConsoleAndLog(fmt::format(
	    "GT inactive backing reclaim: host_available={} MiB retired={} "
	    "MiB images={} tick={}\n",
	    *available / GpuBudget::MiB, bytes_queued / GpuBudget::MiB,
	    images_queued, m_gc_tick));
}

void TextureCache::LogMemoryBreakdown(uint64_t used_memory) {
	constexpr int64_t LogIntervalNs = 10'000'000'000;
	const auto        now           = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
	if (m_last_memory_log_ns != 0 && now - m_last_memory_log_ns < LogIntervalNs) {
		return;
	}
	m_last_memory_log_ns = now;
	enum Category : uint32_t { Target, Depth, Storage, VideoOut, Sampled, Count };
	std::array<uint64_t, Count> bytes {};
	std::array<uint32_t, Count> images {};
	uint64_t                    guest_bytes = 0;
	uint64_t                    gpu_written_bytes = 0;
	uint64_t                    inactive_bytes = 0;
	uint32_t                    inactive_images = 0;
	m_slot_images.ForEach([&](ImageId, const Image& image) {
		const uint64_t inactive = image.InactiveBackingBytes();
		inactive_bytes += inactive;
		inactive_images += inactive != 0;
		if (image.backing.allocation == nullptr || m_graphics.allocator == nullptr) {
			return;
		}
		VmaAllocationInfo info {};
		vmaGetAllocationInfo(m_graphics.allocator, image.backing.allocation, &info);
		const auto category = image.info.IsDepth()             ? Depth
		                      : image.usage.video_out           ? VideoOut
		                      : image.usage.render_target       ? Target
		                      : image.usage.storage             ? Storage
		                                                        : Sampled;
		bytes[category] += info.size;
		images[category]++;
		guest_bytes += image.AccountedSize();
		if (image.SafeToDownload()) gpu_written_bytes += info.size;
	});
	VmaTotalStatistics stats {};
	if (m_graphics.allocator != nullptr) {
		vmaCalculateStatistics(m_graphics.allocator, &stats);
	}
	uint64_t image_bytes = 0;
	for (const auto value: bytes) {
		image_bytes += value;
	}
	const auto allocated = stats.total.statistics.allocationBytes;
	constexpr uint64_t MiB = 1024ull * 1024;
	const auto device_usage =
	    m_graphics.CanReportMemoryUsage() ? m_graphics.GetDeviceMemoryUsage() : used_memory;
	const auto host = Common::ReadProcessMemory();
	// Bounded diagnostic also survives the default Silent printf setting. Do not enable
	// per-call logging merely to see memory pressure; UMA RSS and device usage can overlap.
	Log::WriteToConsoleAndLog(fmt::sprintf(
	    "GPU memory: device_usage=%" PRIu64 " gc_used=%" PRIu64 " budget=%" PRIu64
	    " MiB | evicted %" PRIu64 " images %" PRIu64 " MiB (%" PRIu64
	    " downloaded) | buffers=%" PRIu64 " MiB mesh_ring=%" PRIu64 " MiB | vma_blocks=%" PRIu64
	    " vma_allocs=%" PRIu64 " MiB | images=%" PRIu64 " MiB (rt %u:%" PRIu64 " depth %u:%" PRIu64
	    " storage %u:%" PRIu64 " videoout %u:%" PRIu64 " sampled %u:%" PRIu64
	    ") guest_accounted=%" PRIu64 " | non_image=%" PRIu64
	    " MiB | metas=%zu | gc trigger/pressure/critical=%" PRIu64 "/%" PRIu64 "/%" PRIu64
	    " MiB | gpu_written_images=%" PRIu64 " MiB evict_written=%u | host_available=%" PRIu64
	    " rss=%" PRIu64 " anon=%" PRIu64 " swap=%" PRIu64
	    " MiB host_fields=%u | cold_written=%" PRIu64 " MiB oversize_written=%" PRIu64
	    " MiB | writeback_chunks=%" PRIu64 " chunk_bytes=%" PRIu64 " MiB\n",
	    device_usage / MiB, used_memory / MiB, m_graphics.MemoryBudget() / MiB, m_log_evictions,
	    m_log_evicted_bytes / MiB, m_log_downloads, m_buffer_cache.TotalUsedMemory() / MiB,
	    m_buffer_cache.MeshRingCapacity() / MiB, stats.total.statistics.blockBytes / MiB,
	    allocated / MiB, image_bytes / MiB, images[Target], bytes[Target] / MiB, images[Depth],
	    bytes[Depth] / MiB, images[Storage], bytes[Storage] / MiB, images[VideoOut],
	    bytes[VideoOut] / MiB, images[Sampled], bytes[Sampled] / MiB, guest_bytes / MiB,
	    (allocated > image_bytes ? allocated - image_bytes : 0) / MiB, m_surface_metas.size(),
	    m_trigger_gc_memory / MiB, m_pressure_gc_memory / MiB, m_critical_gc_memory / MiB,
	    gpu_written_bytes / MiB, m_evict_written ? 1u : 0u, host.available.value_or(0) / MiB,
	    host.resident.value_or(0) / MiB, host.anonymous.value_or(0) / MiB,
	    host.swap.value_or(0) / MiB,
	    (host.available ? 1u : 0u) | (host.resident ? 2u : 0u) | (host.anonymous ? 4u : 0u) |
	        (host.swap ? 8u : 0u),
	    m_gc_written_cold_bytes / MiB, m_gc_written_large_bytes / MiB, m_log_writeback_chunks,
	    m_log_writeback_chunk_bytes / MiB));
	if (m_budget_mode) {
		Log::WriteToConsoleAndLog(fmt::format(
		    "GPU image backing breakdown: active={} MiB inactive={} MiB ({} images) "
		    "other_vma={} MiB\n",
		    image_bytes / MiB, inactive_bytes / MiB, inactive_images,
		    (allocated > image_bytes + inactive_bytes
		         ? allocated - image_bytes - inactive_bytes : 0) / MiB));
	}
	// At most once per ten seconds: identify why the surviving GPU-written images
	// cannot be reclaimed. Count guest-accounted bytes, separate from VMA usage.
	// This only runs for the title-scoped opt-in, and never changes image lifetime.
	if (m_budget_mode && m_evict_written && m_scheduler.Active()) {
		const uint64_t idle = GpuBudget::WrittenIdleFrames(used_memory >= m_critical_gc_memory);
		if (m_gc_tick >= idle) {
			uint64_t old_written = 0, bound = 0, linked = 0, special = 0, unsupported = 0;
			uint64_t eligible = 0;
			m_lru_cache.ForEachItemBelow(m_gc_tick - idle, [&](ImageId id) {
				const auto* image = m_slot_images.try_get(id);
				if (image == nullptr || !image->registered || !image->SafeToDownload()) return;
				const uint64_t bytes = image->AccountedSize();
				old_written += bytes;
				if (image->depth_id) linked += bytes;
				else if (image->binding.is_bound || image->binding.is_target) bound += bytes;
				else if (image->usage.video_out || image->info.IsDepth() ||
				         !image->stencil_ids.empty()) special += bytes;
				else if (!CanDownload(*image)) unsupported += bytes;
				else eligible += bytes;
			});
			Log::WriteToConsoleAndLog(fmt::sprintf(
			    "GPU written residency: old=%" PRIu64 " bound=%" PRIu64
			    " linked=%" PRIu64 " special=%" PRIu64 " unsupported=%" PRIu64
			    " eligible=%" PRIu64 " MiB (guest-accounted; idle=%" PRIu64 " frames)\n",
			    old_written / MiB, bound / MiB, linked / MiB, special / MiB,
			    unsupported / MiB, eligible / MiB, idle));
		}
	}
	m_log_evictions     = 0;
	m_log_evicted_bytes = 0;
	m_log_downloads     = 0;
	m_log_writeback_chunks = m_log_writeback_chunk_bytes = 0;
}

void TextureCache::RunGarbageCollector() {
	std::scoped_lock lock {m_lock};
	// The title is not reliably available in the texture-cache constructor.
	// On the first successful title lookup enable the already-tested, bounded
	// GPU-written image readback policy for Demon's Souls too. The collector
	// only reclaims unbound, cold images that CanDownload supports; depth and
	// video-out contents remain protected. Preserve the existing opt-out.
	if (m_budget_mode) {
		static bool ds_title_checked = false;
		if (!ds_title_checked) {
			std::string title;
			if (Loader::SystemContentParamSfoGetString("TITLE_ID", &title)) {
				ds_title_checked = true;
				if (title == "PPSA01341") {
					const char* disabled = std::getenv("KYTY_DS_DISABLE_WRITTEN_RECLAIM");
					if (disabled == nullptr || std::strcmp(disabled, "1") != 0) {
						m_evict_written = true;
					}
					Log::WriteToConsoleAndLog(fmt::format(
					    "DS written image reclaim: enabled={} (cold/downloadable only)\\n",
					    m_evict_written ? 1 : 0));
				}
			}
		}
	}
	const uint64_t   tick = m_gc_tick++;
	if (m_budget_mode) {
		ApplyBudgetThresholds(m_graphics.UpdateMemoryBudget());
		// Live allocations: free space inside VMA blocks is not something eviction can return.
		const auto used_memory = m_graphics.GetLiveDeviceMemory();
		LogMemoryBreakdown(used_memory);
		TrimGtInactiveBackings();
		const auto live_after_trim = m_graphics.GetLiveDeviceMemory();
		if (live_after_trim >= m_trigger_gc_memory) {
			CollectWithinBudget(tick, live_after_trim);
		}
		return;
	}
	// Driver usage includes other caches and allocator reservations. Keep it
	// separate from the owned-byte counter decremented during unregistration.
	auto used_memory = m_graphics.CanReportMemoryUsage()
	    ? m_graphics.GetDeviceMemoryUsage() : m_total_used_memory;
	LogMemoryBreakdown(used_memory);
	if (used_memory < m_trigger_gc_memory) {
		return;
	}
	const auto collect = [&](bool allow_aggressive) {
		bool           pressured  = used_memory >= m_pressure_gc_memory;
		bool           aggressive = allow_aggressive && used_memory >= m_critical_gc_memory;
		const uint64_t age       = std::min<uint64_t>(aggressive ? 160 : pressured ? 80 : 16, tick);
		size_t         deletions = aggressive ? 40 : pressured ? 20 : 10;
		std::vector<ImageId> candidates;
		candidates.reserve(deletions);
		// Deleting depth recursively deletes its stencil association, so finish LRU traversal
		// first.
		m_lru_cache.ForEachItemBelow(tick - age, [&](ImageId id) {
			const auto owner = m_slot_images.try_get(id);
			// Protected entries must not consume every pass's candidate budget.
			if (owner != nullptr && owner->registered && !owner->bindless_pinned && !owner->depth_id &&
			    !owner->usage.video_out && !owner->binding.is_bound && !owner->binding.is_target) {
				// A render-state discovery already captured bound/target ids: evicting
				// them before the draw records produces a missing G-buffer/attachment.
				// Backport the PC KytyPlus 82627d95 bound-target safeguard.
				// GPU-modified but not SafeToDownload means GPU-only data and
				// partial CPU alias dirtiness can coexist. Do not delete those
				// image bytes (scene/depth/lighting) without a safe merge.
				if (owner->IsGpuModified() && !owner->SafeToDownload()) return false;
				if (owner->SafeToDownload() && (owner->info.IsTiled() || !pressured)) return false;
			}
			candidates.push_back(id);
			return candidates.size() == deletions;
		});
		for (const auto id: candidates) {
			if (deletions == 0) {
				break;
			}
			--deletions;
			auto owner = m_slot_images.try_get(id);
			if (owner == nullptr || !owner->registered || owner->depth_id || owner->bindless_pinned ||
			    owner->usage.video_out || owner->binding.is_bound || owner->binding.is_target) {
				continue;
			}
			if (owner->IsGpuModified()) {
				const bool safe = owner->SafeToDownload();
				if (!safe) continue; // unsafe mixed GPU/CPU ownership must not be discarded
				if (safe && owner->info.IsTiled()) {
					continue;
				}
				if (safe && !pressured) {
					continue;
				}
				if (safe && !DownloadImageMemory(id)) {
					continue;
				}
			}
			used_memory -= std::min(used_memory, owner->AccountedSize());
			NoteEviction(*owner, owner->IsGpuModified() && owner->SafeToDownload());
			FreeImage(id);
			if (used_memory < m_critical_gc_memory && aggressive) {
				deletions >>= 2;
				aggressive = false;
			}
			if (used_memory < m_pressure_gc_memory && pressured) {
				deletions >>= 1;
				pressured = false;
			}
		}
	};
	collect(false);
	if (used_memory >= m_critical_gc_memory) {
		collect(true);
	}
}

// An image could not be allocated because device memory is full, which the regular collector
// does not prevent when the working set grows quickly (scene transitions on 4-6 GB GPUs). Evict
// images that are neither bound for the draw being prepared, recently used, nor the caller's
// source image, downloading GPU-written ones like the collector does, then finish the GPU work so
// their deferred destruction actually returns the memory before the caller retries. Caller holds
// m_lock; none of the scheduler's deferred operations take it.
bool TextureCache::EvictForAllocation(ImageId keep, bool reclaim_recent_cpu_backed,
                                      bool wolverine_chunked_gpu) {
	constexpr uint64_t EVICT_TARGET    = 256ull << 20u;
	constexpr uint64_t DOWNLOAD_BUDGET = 32ull << 20u;
	if (!m_scheduler.Active() || m_gc_tick < 2) {
		return false;
	}
	std::vector<ImageId> victims;
	uint64_t             bytes      = 0;
	uint64_t             downloaded = 0;
	m_lru_cache.ForEachItemBelow(m_gc_tick - 2, [&](ImageId id) {
		const auto* image = m_slot_images.try_get(id);
		if (image == nullptr || !image->registered || image->depth_id || image->bindless_pinned ||
		    image->usage.video_out || !image->kept_gpu_layers.empty() ||
		    (image->IsGpuModified() && !image->SafeToDownload()) || id == keep ||
		    image->binding.is_bound || image->binding.is_target) {
			return false;
		}
		if (image->IsGpuModified() && image->SafeToDownload()) {
			// Keep each pass within the reusable download buffer.
			if (downloaded + image->info.data.size > DOWNLOAD_BUDGET) {
				return false;
			}
			downloaded += image->info.data.size;
		}
		victims.push_back(id);
		bytes += image->AccountedSize();
		return bytes >= EVICT_TARGET;
	});
    uint64_t recent_bytes = 0;
    if (reclaim_recent_cpu_backed && bytes < EVICT_TARGET) {
        // The GT LOW_MEMORY trace grew ~1.8 GiB of sampled images in tick 2747.
        // A frame-age-only collector can never catch that burst. Unbound plain
        // textures already have authoritative guest bytes, so evict them without
        // a readback, even when used earlier in this frame. Current draw bindings
        // and the insertion/merge source remain protected. FreeImage queues Vulkan
        // destruction, and Finish below waits before the next allocation.
        m_lru_cache.ForEachItemBelow(m_gc_tick, [&](ImageId id) {
            const auto* image = m_slot_images.try_get(id);
            if (image == nullptr || !image->registered || image->bindless_pinned || id == keep ||
                image->binding.is_bound || image->binding.is_target ||
                !image->kept_gpu_layers.empty() || image->IsGpuModified() || image->IsBufferModified() ||
                image->usage.video_out || image->usage.render_target || image->usage.storage ||
                image->info.IsDepth() || image->depth_id || !image->stencil_ids.empty() ||
                std::find(victims.begin(), victims.end(), id) != victims.end()) return false;
            victims.push_back(id);
            const auto size = image->AccountedSize();
            bytes += size; recent_bytes += size;
            return bytes >= EVICT_TARGET;
        });
    }
    if (recent_bytes) {
        static std::atomic_uint32_t reported {0};
        if (reported.fetch_add(1, std::memory_order_relaxed) < 180u)
            Log::WriteToConsoleAndLog(fmt::format(
                "GT intra-frame reclaim: tick={} recent_cpu_backed={} MiB candidates={} (bound/target/keep/GPU-written protected)\n",
                m_gc_tick, recent_bytes / GpuBudget::MiB, victims.size()));
    }
	size_t freed = 0;
	for (const auto id: victims) {
		auto& image = m_slot_images[id];
		const bool download = image.IsGpuModified() && image.SafeToDownload();
		if (download && !DownloadImageMemory(id)) {
			continue;
		}
		NoteEviction(image, download);
		FreeImage(id);
		freed++;
	}
	LOGF("TextureCache: out of device memory, evicted %zu images (%" PRIu64 " MiB)\n", freed,
	     bytes >> 20u);
	// Host image deletion is deferred until prior Vulkan work is complete. The
	// old path checked only the number of images freed, even when they totalled
	// 2 MiB and the 4.6-GiB budget was still exceeded by several GiB.
	// Finish the normal pass before checking true resident bytes; a tiny
	// reclaim must NOT prevent the large GPU-written image fallback.
	if (freed != 0 && wolverine_chunked_gpu) m_scheduler.Finish();
	// PPSA03671 is creating and binding many Vulkan images in one *single*
	// guest frame (tick 1274 in the 2026-11-12 log). All normal age filters
	// exclude the images touched at that tick. Once submitted work has
	// completed, unbound plain CPU-backed textures are safe to retire even
	// when their LRU age is the current frame: their source bytes are still
	// available in guest memory for a later re-upload.
	uint64_t same_tick_freed = 0;
	uint32_t same_tick_count = 0;
	uint32_t written_count = 0;
	if (wolverine_chunked_gpu && m_graphics.MemoryBudget() != 0 &&
	    m_graphics.GetLiveDeviceMemory() >= m_graphics.MemoryBudget()) {
		std::vector<ImageId> clean;
		m_lru_cache.ForEachItemBelow(m_gc_tick + 1, [&](ImageId id) {
			const auto* image = m_slot_images.try_get(id);
			if (!image || !image->registered || id == keep ||
			    image->bindless_pinned || image->depth_id ||
			    image->binding.is_bound || image->binding.is_target ||
			    image->usage.video_out || image->usage.render_target ||
			    image->usage.storage || image->info.IsDepth() ||
			    !image->stencil_ids.empty() || !image->kept_gpu_layers.empty() ||
			    !image->kept_unwatched.empty() ||
			    image->IsGpuModified() || image->IsBufferModified()) return false;
			clean.push_back(id);
			same_tick_freed += image->AccountedSize();
			return same_tick_freed >= EVICT_TARGET;
		});
		for (const auto id: clean) {
			auto* image = m_slot_images.try_get(id);
			if (image == nullptr || !image->registered) continue;
			NoteEviction(*image, false);
			FreeImage(id);
			++same_tick_count;
		}
		if (same_tick_count) {
			// Synchronize once for ALL retired images; never free in-flight VkImages.
			m_scheduler.Finish();
		}
		// The same guest tick also writes hundreds of storage/RT aliases.
		// Sub-32MiB GPU-authored textures can be copied back through the
		// existing normal readback, provided they are neither active targets
		// nor bindless-pinned and have no partial GPU ownership. Bigger
		// candidates are handled by the windowed path below.
		uint64_t written_guest = 0;
		if (m_graphics.GetLiveDeviceMemory() >= m_graphics.MemoryBudget()) {
			std::vector<ImageId> written;
			m_lru_cache.ForEachItemBelow(m_gc_tick + 1, [&](ImageId id) {
				const auto* image = m_slot_images.try_get(id);
				if (!image || !image->registered || id == keep ||
				    image->depth_id || image->bindless_pinned ||
				    image->binding.is_bound || image->binding.is_target ||
				    image->usage.video_out || image->info.IsDepth() ||
				    !image->stencil_ids.empty() ||
				    !image->kept_gpu_layers.empty() ||
				    !image->kept_unwatched.empty() ||
				    !image->IsGpuModified() || !image->SafeToDownload() ||
				    image->info.data.size > DOWNLOAD_BUDGET ||
				    !CanDownload(*image)) return false;
				written.push_back(id);
				written_guest += image->AccountedSize();
				return written_guest >= EVICT_TARGET;
			});
			for (const auto id: written) {
				auto* image = m_slot_images.try_get(id);
				if (!image || !image->registered || !DownloadImageMemory(id))
					continue; // GPU bytes remain authoritative on failure
				NoteEviction(*image, true);
				FreeImage(id);
				++written_count;
			}
			if (written_count) m_scheduler.Finish();
		}
		static std::atomic_uint32_t logged {0};
		if (logged.fetch_add(1, std::memory_order_relaxed) < 24u)
			Log::WriteToConsoleAndLog(fmt::format(
			    "[WOL_SAME_TICK_RECLAIM] tick={} images={} guest={}MiB "
			    "live={}MiB budget={}MiB written={}MiB written_count={}\n", m_gc_tick, same_tick_count,
			    same_tick_freed / GpuBudget::MiB,
			    m_graphics.GetLiveDeviceMemory() / GpuBudget::MiB,
			    m_graphics.MemoryBudget() / GpuBudget::MiB,
			    written_guest / GpuBudget::MiB, written_count));
	}
	const bool still_over_budget =
	    wolverine_chunked_gpu && m_graphics.MemoryBudget() != 0 &&
	    m_graphics.GetLiveDeviceMemory() >= m_graphics.MemoryBudget();
	if (wolverine_chunked_gpu && ((freed == 0 && same_tick_count == 0) || still_over_budget)) {
		// Wolverine's 2026-11-12 failure: 420 MiB of old GPU-authored images
		// remained eligible, but the normal 32-MiB DOWNLOAD_BUDGET excludes
		// every large candidate before the readback is even attempted. The
		// existing incremental image readback safely publishes guest bytes
		// one window at a time, then frees the Vulkan image only AFTER all
		// windows completed. Never discard a GPU-owned image without this.
		auto& staging = m_buffer_cache.GetUtilityBuffer(MemoryUsage::Download);
		const uint64_t window_bytes = std::min<uint64_t>(staging.Size(), 32u * GpuBudget::MiB);
		ImageId candidate {};
		uint64_t candidate_bytes = 0;
		if (window_bytes != 0) {
			// The old pass excluded every GPU-written image created during
			// the runaway tick. Completed submission work can be copied back
			// before retiring a cold, currently unbound storage image as well.
			m_lru_cache.ForEachItemBelow(m_gc_tick + 1, [&](ImageId id) {
				const auto* image = m_slot_images.try_get(id);
				if (image == nullptr || !image->registered || id == keep ||
				    image->depth_id || image->bindless_pinned || image->usage.video_out ||
				    image->binding.is_bound || image->binding.is_target ||
				    !image->kept_gpu_layers.empty() || !image->kept_unwatched.empty() ||
				    !image->stencil_ids.empty() || !image->IsGpuModified() ||
				    !image->SafeToDownload() || image->info.IsDepth() ||
				    image->info.data.size <= DOWNLOAD_BUDGET ||
				    !CanDownloadInChunks(*image, window_bytes)) return false;
				// Resume an interrupted download before choosing another
				// image; never mix partially published mip/layer windows.
				if (m_written_window.image == id &&
				    m_written_window.version == image->ContentVersion()) {
					candidate = id;
					return true;
				}
				if (!candidate || image->AccountedSize() > candidate_bytes) {
					candidate = id;
					candidate_bytes = image->AccountedSize();
				}
				return false;
			});
		}
		if (candidate) {
			auto& image = m_slot_images[candidate];
			const uint64_t bytes_to_free = image.AccountedSize();
			uint32_t windows = 0;
			bool complete = false;
			// Even a 1-GiB texture fits in 32 windows at a 32-MiB staging
			// size. Bound emergency work; if a window cannot progress, keep
			// native GPU ownership and allow a later call to retry.
			while (windows < 64 && !complete) {
				const auto before = m_written_window;
				complete = DownloadImageMemoryChunk(candidate, window_bytes);
				++windows;
				if (!complete && m_written_window.image == before.image &&
				    m_written_window.version == before.version &&
				    m_written_window.level == before.level &&
				    m_written_window.layer == before.layer &&
				    m_written_window.row == before.row) break;
			}
			if (complete) {
				NoteEviction(image, true);
				FreeImage(candidate);
				m_scheduler.Finish();
			}
			static std::atomic_uint32_t reported {0};
			if (reported.fetch_add(1, std::memory_order_relaxed) < 32u) {
				Log::WriteToConsoleAndLog(fmt::format(
				    "[WOL_GPU_CHUNKED_EVICT] completed={} windows={} "
				    "guest={}MiB live={}MiB budget={}MiB\\n",
				    complete ? 1 : 0, windows, bytes_to_free / GpuBudget::MiB,
				    m_graphics.GetLiveDeviceMemory() / GpuBudget::MiB,
				    m_graphics.MemoryBudget() / GpuBudget::MiB));
			}
			if (complete) return true;
		}
	}
	if (freed == 0 && same_tick_count == 0 && written_count == 0) return false;
	if (!wolverine_chunked_gpu) m_scheduler.Finish();
	return true;
}

void TextureCache::ProcessDownloadImages() {
	if (!m_readback_linear_images) {
		return;
	}
	std::scoped_lock lock {m_lock};
	for (const auto id: m_download_images) {
		const auto owner = m_slot_images.try_get(id);
		if (owner != nullptr && owner->registered && owner->IsGpuModified()) {
			(void)DownloadImageMemory(id);
		}
	}
	m_download_images.clear();
}

void SetNullCompareFuncs(uint32_t funcs) {
	t_null_compare_funcs = funcs;
}

} // namespace Libs::Graphics
