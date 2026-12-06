#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_TEXTURECACHE_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_TEXTURECACHE_H_

#include "common/abi.h"
#include "common/common.h"
#include "common/lruCache.h"
#include "common/slotVector.h"
#include "graphics/host_gpu/pageManager.h"
#include "graphics/host_gpu/regionManager.h"
#include "graphics/host_gpu/renderer/cache/emptyImageRangeCache.h"
#include "graphics/host_gpu/renderer/UntouchedSrtRegions.h"
#include "graphics/host_gpu/renderer/cache/multiLevelPageTable.h"
#include "graphics/host_gpu/renderer/image/blitHelper.h"
#include "graphics/host_gpu/renderer/image/image.h"
#include "graphics/host_gpu/renderer/image/tiler.h"

#include <atomic>
#include <bitset>
#include <functional>
#include <map>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Libs::Graphics {

struct GraphicContext;
class Buffer;
class BufferCache;
class CommandBuffer;
class CommandScheduler;
class RenderExecutor;
class TextureCache;
struct TextureCacheTestAccess;

// Comparison function mask (one bit per PS5 S# compare op) of the image being
// resolved. Thread-local: snapshots are resolved on the recording thread.
void SetNullCompareFuncs(uint32_t funcs);

namespace BcAlias {
[[nodiscard]] bool Matches(const ImageInfo& requested, const ImageInfo& cached);
[[nodiscard]] bool Publish(TextureCache& cache, Image& image);
void Resolve(TextureCache& cache, ImageId cached, ImageId merged);
} // namespace BcAlias

class TextureCache {
public:
	enum class BindingType : uint8_t { Texture, Storage, RenderTarget, DepthTarget, VideoOut };

	struct ImageDesc {
		ImageInfo     info;
		ImageViewInfo view_info;
		BindingType   type = BindingType::Texture;
	};
	// Owned by an exact descriptor slot. Clear when that slot's input changes.
	struct UniqueImageHint {
		ImageId  image {};
		uint64_t registration_epoch = 0;
	};

	TextureCache(GraphicContext& graphics, CommandScheduler& scheduler, PageManager& page_manager,
	             BufferCache& buffer_cache);
	~TextureCache();
	KYTY_CLASS_NO_COPY(TextureCache);

	[[nodiscard]] ImageId       FindImage(ImageDesc& desc, bool exact_format = false,
	                                      UniqueImageHint* hint = nullptr);
	void                        UpdateImage(ImageId id);
	[[nodiscard]] ImageId       FindImageFromRange(uint64_t address, uint64_t size,
	                                               bool ensure_valid = true);
	[[nodiscard]] vk::ImageView FindTexture(ImageId id, const ImageDesc& desc);
	[[nodiscard]] vk::ImageView FindRenderTarget(ImageId id, const ImageDesc& desc);
	[[nodiscard]] vk::ImageView FindDepthTarget(ImageId id, const ImageDesc& desc);
	void                        MarkDepthTargetWritten(ImageId id);
	[[nodiscard]] Image&        GetImage(ImageId id) {
		auto& image = m_slot_images[id];
		TouchImage(image);
		return image;
	}
	void MarkGpuWritten(ImageId id);
    std::function<void(ImageId)> on_bindless_unregister;

	[[nodiscard]] bool ClearImageFromBuffer(CommandBuffer& command, uint64_t address, uint64_t size,
	                                        uint32_t packed_clear);
	// Never consume a uniform compute fill if its destination overlaps a cached
	// image: UFC6 aliases a live storage image with a stencil plane.
	[[nodiscard]] bool HasCachedImageOverlap(uint64_t address, uint64_t size);
	[[nodiscard]] const char* DeferredImageRefusal(const ImageDesc& desc,bool exact_format);
    [[nodiscard]] bool NeverTouchedForSrt(uint64_t address,uint64_t bytes) const {
        return UntouchedSrtRegions::Enabled() && m_untouched_srt.NeverTouched(address,bytes);
    }
	[[nodiscard]] uint64_t ImageRegistrationEpoch() const {
		return m_image_registration_epoch.load(std::memory_order_acquire);
	}
	void               InvalidateMemory(uint64_t address, uint64_t size,
	                                    RefreshCause::Source source = RefreshCause::Source::Other);
	void               InvalidateMemoryFromGPU(uint64_t address, uint64_t size,
	                                           RefreshCause::Source source = RefreshCause::Source::GpuBuffer);
	[[nodiscard]] bool IsRegionRegistered(uint64_t address, uint64_t size);
	// A GPU-authored image may still own the bytes while the CPU backing
	// contains an older copy. Never treat that backing as current indirect
	// dispatch arguments merely because the buffer dirty ledger is clean.
	[[nodiscard]] bool IsRegionGpuModified(uint64_t address, uint64_t size);
	// Demon indirect dispatch: publish a GPU-owned image covering an arbitrary subrange
	// into the buffer cache without reading the image back to guest CPU memory.
	struct GpuImagePublication {
		const char* failure = nullptr;
		uint64_t owner_address = 0;
		uint64_t owner_size = 0;
		uint32_t format = 0;
		uint32_t samples = 0;
	};
	[[nodiscard]] bool PublishGpuImageForIndirectArgs(
	    uint64_t address, uint64_t size, GpuImagePublication* details = nullptr);

	// Publish complete, unambiguous GPU image owners before raw buffer reads/writes.
	bool PublishGpuImagesForBufferAccess(uint64_t address,uint64_t size);
	[[nodiscard]] bool IsMeta(uint64_t address);
	// Whether [address, address + size) lies inside the DCC/CMask range of a color surface that
	// MaterializeColorClear has inspected.
	[[nodiscard]] bool IsColorMetadataRange(uint64_t address, uint64_t size);
	[[nodiscard]] bool IsMetaCleared(uint64_t address, uint32_t slice,
	                                 uint32_t* fill_value = nullptr, bool* fill_known = nullptr);
	[[nodiscard]] bool ClearMeta(uint64_t address);
	[[nodiscard]] bool ClearMeta(uint64_t address, uint32_t fill_value);
	[[nodiscard]] bool ClearMetaRange(uint64_t address,uint64_t size,uint32_t fill_value=0,bool fill_known=false,const char* source="range",uint64_t shader=0);
	struct MetaClearOrigin { const char* source="unknown";uint64_t address=0,bytes=0,shader=0,tick=0; };
	[[nodiscard]] MetaClearOrigin GetMetaClearOrigin(uint64_t address);
	[[nodiscard]] bool TouchMeta(uint64_t address, uint32_t slice, bool is_clear);
	// Invalidates an HTile fast-clear claim after an unproven/partial compute
	// metadata write; the real compute shader is never suppressed.
	[[nodiscard]] bool InvalidateUnprovenHtileWrite(uint64_t address);

	void UnmapMemory(uint64_t address, uint64_t size);
	void RestoreMappedProtection(uint64_t address, uint64_t size);
	void ProcessDownloadImages();
	void RunGarbageCollector();
	// Logs device memory by category (render targets, depth, storage, sampled, other) at most
	// every 10 s. Caller holds m_lock.
	void LogMemoryBreakdown(uint64_t used_memory);

private:
	bool EvictForAllocation(ImageId keep, bool reclaim_recent_cpu_backed = false,
	                        bool wolverine_chunked_gpu = false);
	// --gpu-memory-budget (textureCacheBudget.cpp). Caller holds m_lock.
	void ApplyBudgetThresholds(uint64_t budget);
	void CollectWithinBudget(uint64_t tick, uint64_t used_memory);
	static bool DsSampledReclaimEnabled();
	uint64_t ReclaimDsColdSampled(uint64_t cutoff, ImageId keep, uint64_t target);
	void PreflightDsSampled(ImageId keep, uint64_t incoming);
	void NoteEviction(const Image& image, bool downloaded);
	// GT only. Free redundant native/scaled alternate images through deferred
	// Vulkan retirement, before trying to destroy authoritative cached images.
	void TrimGtInactiveBackings();
	struct MetaDataInfo {
		enum class Type : uint8_t { CMask, FMask, HTile };

		Type type;
		// PS5 DB_DEPTH_VIEW encodes 13-bit base and last array-slice indices.
		std::bitset<8192> clear_mask;
		// A sampled depth clear can be materialized before a later stencil
		// attachment load consumes the HTile record (PC sampled-depth path).
		bool sample_depth_done = false;
		uint32_t fill_value = 0;
		bool fill_known = false;
		// Last depth image to acquire this HTile address. Superseded depth
		// backings may be retired later without dropping its clear history.
		ImageId owner {};
		// PS5 HTile belongs to the source depth surface, across D32/D32S8 variants.
		uint64_t depth_address = 0;
		uint64_t range_size = 0;
		MetaClearOrigin clear_origin{};
		uint32_t layers = 0;
	};

	struct OverlapResult {
		ImageId image;
		int32_t mip   = -1;
		int32_t layer = -1;
	};

	using ImageIds       = InlinePageOwnerList<ImageId, 16>;
	using ImagePageTable = MultiLevelPageTable<ImageIds, 20, 44, 14>;

	// Callers have validated the nonempty 44-bit range with TryGetPageRange.
	template <typename Func>
	static void ForEachPage(uint64_t address, size_t size, Func&& func) {
		using FuncReturn = typename std::invoke_result<Func, uint64_t>::type;
		static constexpr bool RETURNS_BOOL = std::is_same_v<FuncReturn, bool>;
		const uint64_t page_end = (address + size - 1) >> ImagePageTable::kPageBits;
		for (uint64_t page = address >> ImagePageTable::kPageBits; page <= page_end; ++page) {
			if constexpr (RETURNS_BOOL) {
				if (func(page)) {
					break;
				}
			} else {
				func(page);
			}
		}
	}

	// keep: an image the caller still uses after the insert; eviction leaves it alone.
	// scaled: allocate at the render scale when the image qualifies (Image::scalable).
	[[nodiscard]] ImageId InsertImage(const ImageInfo& info, ImageId keep = {},
	                                  bool scaled = false);
	// --render-scale: brings two images that are about to be copied between to the same
	// backing size (both scaled when both can be, else both at guest size).
	void MatchScale(Image& first, Image& second);
	[[nodiscard]] ImageId     GetNullImage(const ImageDesc& desc);
	void                      RegisterImage(ImageId id);
	void                      UnregisterImage(ImageId id);
	void                      DeleteImage(ImageId id);
	void                      FreeImage(ImageId id);
	void                      TouchImage(Image& image);
	void                      TrackImage(ImageId id);
	void                      RestoreKeptTracking(ImageId id);
	void                      TrackImageHead(ImageId id);
	void                      TrackImageTail(ImageId id);
	void                      UntrackImage(ImageId id);
	void                      UntrackImageHead(ImageId id);
	void                      UntrackImageTail(ImageId id);
	void                      MarkAsMaybeDirty(ImageId id, Image& image);
	void                      TrackImageDownload(ImageId id, Image& image);
	[[nodiscard]] static bool SameBacking(const ImageInfo& cached, const ImageInfo& requested,
	                                      bool exact_format);
	[[nodiscard]] static BindingType UploadBinding(const Image& image);

	// Caller holds m_lock; it also serializes the per-image query epoch.
	[[nodiscard]] ImageIds      FindImagesInRegion(uint64_t address, uint64_t size,
	                                               bool page_overlap) const;
	[[nodiscard]] OverlapResult ResolveOverlap(const ImageInfo& requested, BindingType binding,
	                                           ImageId cached, ImageId merged, bool* probe_ok = nullptr);
	[[nodiscard]] ImageId       ResolveDepthOverlap(const ImageInfo& requested, BindingType binding,
	                                                ImageId cached, bool* probe_ok = nullptr);
	// Demon's Souls deferred G-buffer: preserve the requested base mip/layer
	// when a binding resolves to a larger cached image through an overlap.
	[[nodiscard]] static bool ViewPlacementEnabled();
	void PlaceBindingView(const ImageDesc& desc, ImageId& result, bool loop_own,
	                      int32_t& view_mip, int32_t& view_layer) const;
	[[nodiscard]] ImageId       ExpandImage(const ImageInfo& info, ImageId source);
	void                        RefreshImage(ImageId id);
	void                        MaterializeColorClear(ImageId id, const ImageDesc& desc,
	                                                uint32_t metadata_base_layer);
	void                        InitializeImage(ImageId id);
	[[nodiscard]] bool          CanDownload(const Image& image) const;
	void UploadImage(Image& image, Buffer& source, uint64_t source_offset);
	static void NoteVideoUpload(const Image& image);
	void DownloadImage(Image& image, Buffer& destination, uint64_t destination_offset,
	                   uint64_t destination_size, uint32_t levels);
	void DownloadDepth(Image& image, Buffer& destination, uint64_t destination_offset);
	void CommitGpuWrite(Image& image);
	// Caller holds m_lock. Volume layer ranges select depth slices.
	void ClearImage(CommandBuffer& command, ImageId id, vk::Format format,
	                const vk::ImageSubresourceRange& range, const vk::ClearValue& clear);
	void NoteClearForRpStats(Image& image, const vk::ImageSubresourceRange& range, bool full_image);
	void PrepareImageCopy(Image& image);
	void RefreshCopySource(ImageId id);
	[[nodiscard]] bool CopyD16(Image& destination, Image& source);
	void               CopyImage(ImageId destination, ImageId source);
	void               CopyStencil(ImageId destination, ImageId source);
	[[nodiscard]] ImageId AssociateStencil(ImageId depth, GuestRange stencil);
	void CopyImageMip(ImageId destination, ImageId source, uint32_t mip, uint32_t layer);
	void ValidateImageDesc(const ImageDesc& desc) const;

	void               InvalidateCpuAliases(uint64_t address, uint64_t size,
	                                        RefreshCause::Source source = RefreshCause::Source::Other);
	[[nodiscard]] bool DownloadImageMemory(ImageId id, bool allow_wait = true);
	[[nodiscard]] bool CanDownloadInChunks(const Image& image, uint64_t capacity) const;
	[[nodiscard]] bool DownloadImageMemoryChunk(ImageId id, uint64_t capacity);

	GraphicContext&                                   m_graphics;
	CommandScheduler&                                 m_scheduler;
	TrackingSpinLock                                  m_lock;
	PageManager&                                      m_page_manager;
	BlitHelper                                        m_blit_helper;
	TileManager                                       m_tiler;
	BufferCache&                                      m_buffer_cache;
	Common::SlotVector<Image>                         m_slot_images;
	ImagePageTable                                    m_image_page_table;
    UntouchedSrtRegions m_untouched_srt;
	// Per-thread negative geometry proofs; cache misses and topology edits take m_lock.
	struct EmptyImagePage { uint64_t page = 0, epoch = 0; };
	static EmptyImagePage& EmptyPageHint(uint64_t page) {
		thread_local EmptyImagePage hints[1024] {};
		return hints[(page ^ (page >> 10u)) & 1023u];
	}
	static EmptyImageRangeCache& EmptyRangeHints() {
		thread_local EmptyImageRangeCache hints;
		return hints;
	}
	inline static std::atomic<uint64_t> s_registration_epoch {1};
	std::atomic<uint64_t> m_image_registration_epoch {s_registration_epoch.fetch_add(1, std::memory_order_relaxed)};
	void InvalidateEmptyPages() {
		// The same topology epoch invalidates empty-page and exact-range proofs.
		m_image_registration_epoch.store(s_registration_epoch.fetch_add(1, std::memory_order_relaxed),
		                                 std::memory_order_release);
	}
	std::unordered_map<uint64_t, ImageId>               m_null_images;
	Common::LeastRecentlyUsedCache<ImageId, uint64_t> m_lru_cache;
	std::unordered_set<ImageId>                       m_download_images;
	std::map<uint64_t, MetaDataInfo>                  m_surface_metas;
	std::map<uint64_t, uint64_t>                      m_color_metadata_ranges; // address -> size
	uint64_t                                          m_total_used_memory  = 0;
	int64_t                                           m_last_memory_log_ns = 0;
	uint64_t                                          m_trigger_gc_memory  = 0;
	uint64_t                                          m_pressure_gc_memory = 1536ull * 1024 * 1024;
	uint64_t         m_critical_gc_memory     = 3ull * 1024 * 1024 * 1024;
	uint64_t         m_gc_tick                = 0;
	uint64_t         m_gpu_image_write_order  = 0; // monotonic GPU recording order
	bool             m_budget_mode            = false;
	bool             m_evict_written          = false;
	bool             m_gt_prealloc_reclaim    = false;
	uint32_t         m_gt_prealloc_insertions = 0;
	uint64_t         m_gt_prealloc_last_usage = 0;
	uint64_t         m_gt_prealloc_last_tick  = 0;
	uint32_t         m_wol_prealloc_insertions = 0;
	uint64_t         m_wol_prealloc_last_usage = 0;
	uint64_t         m_gt_last_alternate_trim = 0;
	uint32_t         m_ds_prealloc_insertions = 0;
	uint64_t         m_ds_prealloc_last_usage = 0;
	uint64_t         m_ds_prealloc_last_tick  = 0;
	uint64_t                                          m_gc_written_cold_bytes  = 0;
	uint64_t                                          m_gc_written_large_bytes = 0;
	struct WrittenWindow {
		ImageId  image {};
		uint64_t version = 0;
		uint32_t level = 0, layer = 0, row = 0;
	} m_written_window;
	uint64_t m_log_writeback_chunks = 0, m_log_writeback_chunk_bytes = 0;
	// Evictions since the last "GPU memory:" line.
	uint64_t         m_log_evictions          = 0;
	uint64_t         m_log_evicted_bytes      = 0;
	uint64_t         m_log_downloads          = 0;
	mutable uint32_t m_image_query_epoch      = 0;
	bool             m_readback_linear_images = false;

	friend struct TextureCacheTestAccess;
	friend class BufferCache;
	friend class RenderExecutor;
	friend bool BcAlias::Matches(const ImageInfo&, const ImageInfo&);
	friend bool BcAlias::Publish(TextureCache&, Image&);
	friend void BcAlias::Resolve(TextureCache&, ImageId, ImageId);
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_TEXTURECACHE_H_
