#include "common/PerformanceAdmission.h"
#include "graphics/host_gpu/renderer/demonsMixedPixelPolicy.h"
#include "graphics/host_gpu/renderer/MeasuredIndirectRead.h"
#include "graphics/host_gpu/renderer/DsResetFaultHandoff.h"
#include "graphics/host_gpu/renderer/ProvenPublication.h"
#include "graphics/host_gpu/renderer/demonsNativeBufferClear.h"
#include "graphics/host_gpu/renderer/demonsSrtHotPolicy.h"
#include "graphics/shader/demonsV4LightTrace.h"
#include "graphics/shader/demonsPcRenderParity.h"
#include "graphics/host_gpu/renderer/demonsPrelightTrace.h"
#include "graphics/host_gpu/renderer/demonsIndirectWitness.h"
#include "graphics/host_gpu/renderer/demonsMixedSrtCopy.h"
#include "graphics/host_gpu/renderer/demonsDominantGeometry.h"
#include "graphics/host_gpu/renderer/cache/bufferUploadPolicy.h"
#include "graphics/host_gpu/renderer/cache/bufferCache.h"
#include "graphics/host_gpu/renderer/CompletedMetadataSlice.h"
#include "graphics/host_gpu/renderer/cache/GpuColorMetadataPolicy.h"
#include "graphics/host_gpu/renderer/cache/streamDefaults.h"
#include "graphics/host_gpu/renderer/uploadStats.h"
#include "graphics/host_gpu/renderer/gpuPipeline.h"
#include "graphics/host_gpu/renderer/pipelineProbe.h"
#include "graphics/host_gpu/renderer/ufcPerf.h"

#include "common/alignment.h"
#include "common/assert.h"
#include "common/emulatorConfig.h"
#include "common/hostFaultAccess.h"
#include "common/logging/log.h"
#include "common/perfWaits.h"
#include "common/processMemory.h"
#include "common/profiler.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/host_gpu/gpuFatal.h"
#include "graphics/host_gpu/gpuMemoryBudget.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/cache/bdaTableSize.h"
#include "graphics/host_gpu/renderer/cache/meshEmulationRing.h"
#include "graphics/host_gpu/renderer/cache/meshMergeTable.h"
#include "graphics/host_gpu/renderer/cache/textureCache.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/host_gpu/renderer/liveKnobs.h"
#include "graphics/shader/halfRateTiles.h"
#include "graphics/shader/loopGuard.h"
#include "graphics/shader/meshBoundsCheck.h"
#include "graphics/shader/recompiler/ir/ResourceSnapshot.h"
#include "kernel/addressFold.h"
#include "graphics/host_gpu/renderer/pipeline/walkFan.h"
#include "kernel/memory.h"
#include "loader/systemContent.h"

#include <xxhash.h>

#include <algorithm>
#if !defined(_WIN32)
#include <dlfcn.h>
#endif
#include <array>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <fmt/format.h>

namespace Libs::Graphics {

namespace {

constexpr uint64_t MiB           = 1024 * 1024;
constexpr uint64_t GdsBufferSize = 64 * 1024;

bool UfcColorProofEnabled() {
    static const bool enabled=[] {
        const char* v=std::getenv("KYTY_UFC6_PERF");
        return v && std::strcmp(v,"1")==0;
    }();
    return enabled;
}
bool UfcMetadataSerialOwner() {
    const auto* back=GpuPipeline::BackIfCreated();
    return GpuColorMetadataPolicy::SerialOwner(GuestGpu::IsGpuThread(),GpuPipeline::OnBack(),
        back!=nullptr,!back||back->Idle());
}
bool HotSamplerWitnessEnabled() {
    static const bool enabled=[] {
        const char* v=std::getenv("KYTY_DS_HOT_SAMPLER_WITNESS");
        return v && std::strcmp(v,"1")==0;
    }();
    return enabled;
}

std::pair<Buffer*, uint64_t> UploadMemory(GraphicContext& graphics, CommandScheduler& scheduler,
                                        StreamBuffer& staging, uint64_t size, uint64_t alignment,
                                        vk::BufferUsageFlags usage, const auto& write) {
	const auto [mapped, offset] = staging.Map(size, alignment);
	if (mapped != nullptr) {
		write(mapped, offset);
		staging.Commit();
		return {&staging, offset};
	}

	// Large transfers use the same one-time host allocation as ordinary buffer uploads.
	auto temporary = std::make_unique<Buffer>(graphics, scheduler, MemoryUsage::Upload, 0,
	                                         usage, size);
	write(temporary->Mapped().data(), 0);
	temporary->Flush(0, size);
	auto* buffer = temporary.get();
	scheduler.DeferOperation([owner = std::move(temporary)]() mutable { owner.reset(); });
	return {buffer, 0};
}

} // namespace

void BufferCache::WriteDataBuffer(Buffer& buffer, uint64_t address, const void* source,
                                  uint64_t size) {
	auto* bytes = static_cast<const uint8_t*>(source);
	while (size != 0) {
		const auto chunk  = std::min(size, m_staging_buffer.Size());
		// Copy waits for ring reuse and flushes the fresh host data before submission.
		const auto offset = m_staging_buffer.Copy(bytes, chunk, 4);
		const auto destination_offset = buffer.Offset(address);
		EXIT_IF(destination_offset > buffer.Size() || chunk > buffer.Size() - destination_offset);
		m_scheduler.EndRendering(PassEnd::Buffer);
		const auto command = m_scheduler.Current().Handle();
		vk::BufferMemoryBarrier2 before {};
		before.srcStageMask  = vk::PipelineStageFlagBits2::eAllCommands;
		before.srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
		before.dstStageMask  = vk::PipelineStageFlagBits2::eTransfer;
		before.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
		before.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		before.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		before.buffer        = buffer.Handle();
		before.offset        = destination_offset;
		before.size          = chunk;
		vk::DependencyInfo dependency {};
		dependency.dependencyFlags          = vk::DependencyFlagBits::eByRegion;
		dependency.bufferMemoryBarrierCount = 1;
		dependency.pBufferMemoryBarriers    = &before;
		command.pipelineBarrier2(dependency);
		const vk::BufferCopy copy {offset, destination_offset, chunk};
		command.copyBuffer(m_staging_buffer.Handle(), buffer.Handle(), 1, &copy);
		Common::PerfStats::Count(Common::PerfStats::Counter::UploadBytes, chunk);
		auto after          = before;
		after.srcStageMask  = vk::PipelineStageFlagBits2::eTransfer;
		after.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
		after.dstStageMask  = vk::PipelineStageFlagBits2::eAllCommands;
		after.dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
		dependency.pBufferMemoryBarriers = &after;
		command.pipelineBarrier2(dependency);
		bytes += chunk;
		address += chunk;
		size -= chunk;
	}
}

void BufferCache::Register(BufferId id) {
    if (m_color_metadata_fills.active) {const auto& b=m_slot_buffers[id];m_color_metadata_fills.Invalidate(b.CpuAddress(),b.Size());}
    if(m_native_input_proofs.Active()) {const auto& b=m_slot_buffers[id];m_native_input_proofs.Invalidate(b.CpuAddress(),b.Size());}
    if (m_sampler_witness.active) {
        const auto& b=m_slot_buffers[id];
        InvalidateHotSamplerWitness(b.CpuAddress(),b.Size(),"owner_register");
    }
    // A new native owner invalidates only overlapping producer certificates.
    // No proof may outlive reuse of its actual destination range.
    if(m_exact_producer_reads.Active()) {
        const auto& buffer=m_slot_buffers[id];
        m_exact_producer_reads.Invalidate(buffer.CpuAddress(),buffer.Size());
    }
	ChangeRegister<true>(id);
}

void BufferCache::Unregister(BufferId id) {
    if (m_color_metadata_fills.active) {const auto& b=m_slot_buffers[id];m_color_metadata_fills.Invalidate(b.CpuAddress(),b.Size());}
    if(m_native_input_proofs.Active()) {const auto& b=m_slot_buffers[id];m_native_input_proofs.Invalidate(b.CpuAddress(),b.Size());}
    if (m_sampler_witness.active) {
        const auto& b=m_slot_buffers[id];
        InvalidateHotSamplerWitness(b.CpuAddress(),b.Size(),"owner_unregister");
    }
    if(m_exact_producer_reads.Active()) {
        const auto& buffer=m_slot_buffers[id];
        m_exact_producer_reads.Invalidate(buffer.CpuAddress(),buffer.Size());
    }
	++m_unregister_epoch;
	ChangeRegister<false>(id);
}

template <bool insert>
void BufferCache::ChangeRegister(BufferId id) {
	auto& buffer = m_slot_buffers[id];
	PageTable::PageRange pages {};
	EXIT_IF(!(GuestRange {buffer.CpuAddress(), buffer.Size()}.Valid()) ||
	        !PageTable::TryGetPageRange(buffer.CpuAddress(), buffer.Size(), pages));
	for (size_t page = pages.first; page < pages.last_exclusive; ++page) {
		if constexpr (insert) {
			m_page_table[page] = id;
		} else {
			m_page_table[page] = {};
		}
	}
	const auto size_pages = pages.last_exclusive - pages.first;
	const auto table_offset = PageIndex(buffer.CpuAddress()) * sizeof(vk::DeviceAddress);
	if constexpr (insert) {
		const auto [it, inserted] = m_buffers.emplace(buffer.CpuAddress(), id);
		(void)it;
		EXIT_IF(!inserted);
		m_total_used_memory += buffer.Size();
		buffer.lru_id = m_lru_cache.Insert(id, m_gc_tick);
		std::vector<vk::DeviceAddress> addresses;
		addresses.reserve(size_pages);
		for (uint64_t i = 0; i < size_pages; ++i) {
			addresses.push_back(buffer.BufferDeviceAddress() + (i << CACHING_PAGEBITS));
		}
		EnsureBdaTablePages(PageIndex(buffer.CpuAddress()) + size_pages);
		WriteDataBuffer(*m_bda_pagetable_buffer, table_offset,
		                addresses.data(), addresses.size() * sizeof(vk::DeviceAddress));
		m_memory_tracker.QueueBdaSync(buffer.CpuAddress(), buffer.Size());
	} else {
		const auto found = m_buffers.find(buffer.CpuAddress());
		EXIT_IF(found == m_buffers.end() || found->second != id);
		m_buffers.erase(found);
		EXIT_IF(buffer.Size() > m_total_used_memory);
		m_total_used_memory -= buffer.Size();
		m_lru_cache.Free(buffer.lru_id);
		m_bda_pagetable_buffer->Fill(table_offset,
		                            size_pages * sizeof(vk::DeviceAddress), 0);
		buffer.is_deleted = true;
	}
}

void BufferCache::NoteMappedEnd(uint64_t vaddr, uint64_t size) noexcept {
	if (size == 0 || vaddr > UINT64_MAX - size) {
		return;
	}
	const auto last  = Kernel::AddressFold::Fold(vaddr + size - 1);
	const auto pages = std::min<uint64_t>(PageIndex(last) + 1, CACHING_NUMPAGES);
	auto       seen  = m_bda_mapped_pages.load(std::memory_order_relaxed);
	while (pages > seen && !m_bda_mapped_pages.compare_exchange_weak(seen, pages, std::memory_order_relaxed)) {
	}
}

void BufferCache::GrowBdaTableToMapped() {
	const auto mapped = m_bda_mapped_pages.load(std::memory_order_relaxed);
	if (mapped > m_bda_table_pages) {
		EnsureBdaTablePages(mapped);
	}
}

void BufferCache::EnsureBdaTablePages(uint64_t needed_pages) {
	const auto pages = BdaTableSize::GrowTo(m_bda_table_pages, needed_pages, CACHING_NUMPAGES);
	if (pages == m_bda_table_pages) {
		EXIT_IF(needed_pages > m_bda_table_pages);
		return;
	}
	constexpr auto entry      = sizeof(vk::DeviceAddress);
	const auto     old_bytes  = m_bda_table_pages * entry;
	const auto     new_bytes  = pages * entry;
	auto           table      = std::make_unique<Buffer>(m_graphics, m_scheduler, MemoryUsage::DeviceLocal, 0,
	                                                     AllFlags, new_bytes);
	SetVulkanObjectNameF(m_graphics.device, table->Handle(), "BDA Page Table Buffer");
	m_scheduler.EndRendering(PassEnd::Buffer);
	const auto command = m_scheduler.Current().Handle();
	// Earlier table writes and shader reads of the old table, then the copy and the fill.
	vk::MemoryBarrier2 before {};
	before.srcStageMask  = vk::PipelineStageFlagBits2::eAllCommands;
	before.srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
	before.dstStageMask  = vk::PipelineStageFlagBits2::eTransfer;
	before.dstAccessMask = vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite;
	vk::DependencyInfo dependency {};
	dependency.memoryBarrierCount = 1;
	dependency.pMemoryBarriers    = &before;
	command.pipelineBarrier2(dependency);
	const vk::BufferCopy copy {0, 0, old_bytes};
	command.copyBuffer(m_bda_pagetable_buffer->Handle(), table->Handle(), 1, &copy);
	command.fillBuffer(table->Handle(), old_bytes, new_bytes - old_bytes, 0);
	auto after          = before;
	after.srcStageMask  = vk::PipelineStageFlagBits2::eTransfer;
	after.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
	after.dstStageMask  = vk::PipelineStageFlagBits2::eAllCommands;
	after.dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
	dependency.pMemoryBarriers = &after;
	command.pipelineBarrier2(dependency);
	LOGF("BDA page table grown: %" PRIu64 " -> %" PRIu64 " MiB (covers 0x%010" PRIx64 ")\n", old_bytes >> 20u,
	     new_bytes >> 20u, pages << CACHING_PAGEBITS);
	// Bindings recorded into the open command buffer still name the old table: free it only once
	// that command buffer has completed.
	std::shared_ptr<Buffer> old(std::move(m_bda_pagetable_buffer));
	m_scheduler.DeferOperation([old = std::move(old)]() mutable { old.reset(); });
	m_bda_pagetable_buffer = std::move(table);
	m_bda_table_pages      = pages;
}

void BufferCache::TouchBuffer(const Buffer& buffer) {
	if (!buffer.is_deleted) {
		m_lru_cache.Touch(buffer.lru_id, m_gc_tick);
	}
}

void BufferCache::DeleteBuffer(BufferId id) {
	if (IsBufferInvalid(id)) {
		return;
	}
	Unregister(id);
	if (m_scheduler.Active()) {
		m_scheduler.DeferOperation([this, id] { m_slot_buffers.erase(id); });
	} else {
		m_slot_buffers.erase(id);
	}
}

template <bool async>
bool BufferCache::DownloadBufferMemory(Buffer& buffer, uint64_t vaddr, uint64_t size,
                                       GuestWriteFaultWitness witness) {
	std::vector<vk::BufferCopy> copies;
	uint64_t                    total_size     = 0;
	const auto                  buffer_address = buffer.CpuAddress();
	m_memory_tracker.ForEachDownloadRange<false>(
	    vaddr, size, [&](uint64_t address, uint64_t bytes) noexcept {
		    m_memory_tracker.ValidateGpuDirtyPages(m_gpu_modified_ranges, address, bytes,
		                                           "buffer download");
		    m_gpu_modified_ranges.ForEachInRange(address, bytes, [&](uint64_t start, uint64_t end) {
			    copies.emplace_back(start - buffer_address, total_size, end - start);
			    // Keep packed ranges on separate cache lines, as in shadPS4.
			    total_size += Common::AlignUp(end - start, 64);
		    });
		    {
			    const std::unique_lock lock(m_gpu_modified_mutex);
			    if(m_color_metadata_fills.active)m_color_metadata_fills.Invalidate(address,bytes);
                // The exact SRT view is valid only while this native version
                // owns the dirty bytes. Keep the record itself for witnesses.
                m_exact_producer_reads.RetireMirrors(address,bytes);
                m_gpu_modified_ranges.Subtract(address, bytes);
		    }
	    });
	if (copies.empty()) {
		return false;
	}

	// Use the actual existing copy list, not the faulting byte as a proxy for
	// the page's GPU contents. No new submission, wait or GPU readback.
	if constexpr (!async) {
        // Astro/UFC read-fault attribution: observe the existing authoritative copy
        // list, not just the address of the protected byte. No additional GPU
        // work, wait, readback, page release or ownership transition.
        const auto site=Common::PerfStats::CurrentWaitSite();
        const bool read_fault=site==Common::PerfStats::Wait::SemReadFault;
        const bool ufc_write=UfcColorProofEnabled() && site==Common::PerfStats::Wait::SemWriteFault;
        if(((UfcPerf::AstroEnabled() || UfcColorProofEnabled()) && read_fault) || ufc_write) {
            static std::atomic<uint64_t> reads{}, writes{};
            const auto n=(ufc_write?writes:reads).fetch_add(1,std::memory_order_relaxed);
            if(n<32 || n%128==0) {
                std::string ranges;
                uint64_t dirty_bytes=0;
                for(size_t i=0;i<copies.size();++i) {
                    const auto begin=buffer_address+copies[i].srcOffset;
                    dirty_bytes+=copies[i].size;
                    if(i<8)ranges+=fmt::format("{}{:x}+{:x}@{}",i?",":"",begin,
                        copies[i].size,WriterTick(begin,begin+copies[i].size));
                }
                Log::WriteToConsoleAndLog(fmt::format(
                    "[{}_{}_FAULT_WITNESS] event={} reader=0x{:x} fault=0x{:x} requested={} owner=0x{:x} tick={} known={} dirty_bytes={} spans={} truncated={} ranges={}\n",
                    ufc_write ? "UFC6" : (UfcPerf::AstroEnabled() ? "ASTRO" : "UFC6"), ufc_write?"WRITE":"READ", n,m_readback_reader,vaddr,size,buffer_address,m_scheduler.CurrentTick(),
                    m_scheduler.GetMasterSemaphore().KnownGpuTick(),dirty_bytes,copies.size(),copies.size()>8,ranges));
            }
        }
		if(witness.sequence) {
			static uint32_t emitted=0;
			if(emitted<128) {
				++emitted;
				uint64_t exact_bytes=0;
				std::string spans;
				const auto current=m_scheduler.CurrentTick();
				const auto known=m_scheduler.GetMasterSemaphore().KnownGpuTick();
				for(size_t i=0;i<copies.size();++i) {
					const auto begin=buffer_address+copies[i].srcOffset;
					const auto end=begin+copies[i].size;
					exact_bytes+=copies[i].size;
					if(i<8)spans+=fmt::format("{}{:x}+{:x}@{}",i?",":"",begin,
						copies[i].size,WriterTick(begin,end));
				}
				std::string code,registers;
				for(uint32_t i=0;i<witness.guest.code_bytes;++i)
					code+=fmt::format("{:02x}",unsigned(witness.guest.code[i]));
				if(witness.guest.rip)
					for(auto r:witness.guest.gpr)
						registers+=fmt::format("{}{:x}",registers.empty()?"":",",r);
				Log::WriteToConsoleAndLog(fmt::format(
					"[DS_WRITE_FAULT_WITNESS] sequence={} fault=0x{:x} requested={} pc=0x{:x} lr=0x{:x} owner=0x{:x} tick={} known={} dirty_bytes={} spans={} truncated={} ranges={} guest_rip=0x{:x} fs=0x{:x} code_bytes={} code={} gpr={}\n",
					witness.sequence,vaddr,size,witness.pc,witness.lr,buffer_address,
					current,known,exact_bytes,copies.size(),copies.size()>8,spans,
					witness.guest.rip,witness.guest.fs_base,witness.guest.code_bytes,
					code,registers));
			}
		}
	}

	int64_t  start_ns = 0;
	uint64_t writer   = 0;
	uint64_t lag      = 0;
	uint64_t exact_writer = 0, read_tick = 0;
	bool profile_srt = false;
	if constexpr (!async) {
		if (m_targeted_readback || Common::PerfStats::Enabled()) {
			start_ns = Common::PerfStats::Detail::MonotonicNs();
			for (const auto& copy: copies) {
				const auto begin = buffer_address + copy.srcOffset;
				writer           = std::max(writer, WriterTick(begin, begin + copy.size));
			}
			const auto current = m_scheduler.CurrentTick();
			lag = current - (writer != 0 ? writer : m_scheduler.GetMasterSemaphore().KnownGpuTick());
		}
		profile_srt = UfcPerf::ProfileSrtDownload(m_readback_reader) &&
		              size != 0 && size <= UINT64_MAX - vaddr;
		if (profile_srt) {
			exact_writer = WriterTick(vaddr, vaddr + size);
			read_tick = m_scheduler.CurrentTick();
            if(m_sampler_witness.pending && vaddr==DemonsSamplerWitness::Address &&
               Common::PerfStats::CurrentTraceShader()==DemonsSamplerWitness::Reader &&
               m_readback_reader==0x15u){
                const auto a=DemonsSamplerWitness::Address;
                const bool copied=std::ranges::any_of(copies,[&](const auto& copy){
                    const auto begin=buffer_address+copy.srcOffset;
                    return a>=begin && copy.size>=16 && a-begin<=copy.size-16;
                });
                const auto w=WriterTick(a,a+16);
                const bool exact=HasExactWriterCoverage(m_write_ticks,m_pending_writes,read_tick,a,a+16,w);
                (void)m_sampler_witness.BeginPublication(w,read_tick,copied,exact);
            }
			if (DemonsSrtHot::dispatch_read_pending && vaddr == DemonsSrtHot::DispatchReadAddress && size == 4) {
				const auto copied = [&](uint64_t bytes) {
					return std::ranges::any_of(copies, [&](const auto& copy) {
						const auto begin = buffer_address + copy.srcOffset;
						return vaddr >= begin && copy.size >= bytes && vaddr - begin <= copy.size - bytes;
					});
				};
				const bool covered = copied(size) && HasExactWriterCoverage(
				    m_write_ticks, m_pending_writes, read_tick, vaddr, vaddr + size, exact_writer);
				const auto descriptor_bytes = DemonsSrtHot::DispatchDescriptorBytes;
				const bool descriptor_covered = covered && copied(descriptor_bytes) && HasExactWriterCoverage(
				    m_write_ticks, m_pending_writes, read_tick, vaddr, vaddr + descriptor_bytes, exact_writer);
				uint32_t reference = 0;
				bool reference_available = false;
				DemonsNativeBufferClear::Descriptor source_descriptor{};
				bool source_descriptor_available = false;
				const auto& candidate = DemonsSrtHot::dispatch_binding;
				if (covered && !candidate.ambiguous && candidate.tick == exact_writer &&
				    candidate.writer == ExactSmallProducer::Shader &&
				    !m_scheduler.HasOutstandingPriorityBackingWrite(vaddr, descriptor_bytes) &&
				    !HasPendingBackingPublication(vaddr, descriptor_bytes) &&
				    !IsRegionCpuModified(vaddr, descriptor_bytes) && !m_texture_cache.HasCachedImageOverlap(vaddr, descriptor_bytes)) {
					const auto* record = m_exact_producer_reads.Find(vaddr, size);
					ExactSmallProducer::MappingStamp mapping{};
					const bool exact_source = record && record->writer == exact_writer &&
					    record->destination.address == candidate.begin && record->destination.bytes == candidate.size &&
					    Libs::LibKernel::Memory::GetShaderResourceMappingStamp(mapping.backing, mapping.virtual_mapping) &&
					    record->mapping == mapping;
					reference_available = exact_source && record->Word(vaddr, reference);
					source_descriptor_available = exact_source && descriptor_covered &&
					    DemonsNativeBufferClear::WritableCandidate(*record, vaddr, source_descriptor);
				}
				DemonsSrtHot::NoteDispatchRead(vaddr, size, exact_writer, read_tick, covered,
				                              reference_available, reference, descriptor_covered);
				DemonsSrtHot::dispatch_read.source_descriptor_available = source_descriptor_available;
				DemonsSrtHot::dispatch_read.source_descriptor = source_descriptor;
			}
		}
		if (m_targeted_readback) {
			std::vector<std::pair<uint64_t, uint64_t>> ranges;
			ranges.reserve(copies.size());
			for (const auto& copy: copies) {
				ranges.emplace_back(copy.srcOffset, copy.size);
			}
			// Learn only an exact consumer of the open writer, not a page neighbour.
			const bool learn = m_readback_lead_enabled && m_readback_reader == 0x16u &&
			    !GpuPipeline::Enabled() && GpuPipeline::BackIfCreated() == nullptr &&
			    GuestGpu::IsGpuThread() && writer != 0 && writer == m_scheduler.CurrentTick() &&
			    size != 0 && size <= 64 && size <= UINT64_MAX - vaddr &&
			    WriterTick(vaddr, vaddr + size) == writer &&
			    std::any_of(copies.begin(), copies.end(), [&](const auto& copy) {
			        const auto begin = buffer_address + copy.srcOffset;
			        return vaddr >= begin && vaddr - begin < copy.size &&
			               size <= copy.size - (vaddr - begin);
			    });
			const auto mode = buffer.ReadbackView().empty()
			                      ? Common::PerfStats::ReadbackMode::Count
			                      : ReadBackInPlace(buffer, ranges, writer);
			if (mode != Common::PerfStats::ReadbackMode::Count) {
				const auto elapsed = static_cast<uint64_t>(Common::PerfStats::Detail::MonotonicNs() - start_ns);
				if (learn && mode == Common::PerfStats::ReadbackMode::InPlaceFlush)
					m_readback_lead.Observe(vaddr, size, writer, elapsed);
				if (profile_srt) UfcPerf::NoteSrtSlowRead(m_readback_reader, vaddr, size,
				    exact_writer, writer, read_tick, elapsed);
				DemonsSrtHot::CompleteDispatchDownload(vaddr, size, elapsed);
				Common::PerfStats::RecordReadback(
				    Common::PerfStats::CurrentWaitSite(), m_readback_reader, vaddr, total_size,
				    elapsed, lag, mode);
				return true;
			}
		}
	}

	auto [mapped, offset] = m_download_buffer.Map(total_size, 64);
	std::unique_ptr<Buffer> temporary;
	if (mapped == nullptr) {
		temporary = std::make_unique<Buffer>(m_graphics, m_scheduler, MemoryUsage::Download, 0,
		                                     vk::BufferUsageFlagBits::eTransferDst, total_size);
		mapped = temporary->Mapped().data();
	} else {
		m_download_buffer.Commit();
	}
	const auto& download = temporary ? *temporary : m_download_buffer;
	// The copy list can cover GPU-written bytes elsewhere on the requested pages.
	uint64_t publication_start = UINT64_MAX, publication_end = 0;
	for (auto& copy: copies) {
		copy.dstOffset += offset;
		if constexpr (async) {
			const auto begin = buffer_address + copy.srcOffset;
			publication_start = std::min(publication_start, begin);
			publication_end = std::max(publication_end, begin + copy.size);
		}
	}

	auto& command = m_scheduler.Current();
	command.EndRendering(PassEnd::Buffer);
	const auto              native = command.Handle();
	vk::BufferMemoryBarrier before {};
	before.srcAccessMask       = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite;
	before.dstAccessMask       = vk::AccessFlagBits::eTransferRead;
	before.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	before.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	before.buffer              = buffer.Handle();
	before.offset              = 0;
	before.size                = buffer.Size();
	native.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
	                       vk::PipelineStageFlagBits::eTransfer, {}, 0, nullptr, 1, &before, 0,
	                       nullptr);
	native.copyBuffer(buffer.Handle(), download.Handle(),
	                  static_cast<uint32_t>(copies.size()), copies.data());
	Common::PerfStats::Count(Common::PerfStats::Counter::DownloadBytes, total_size);

	auto after          = before;
	after.srcAccessMask = vk::AccessFlagBits::eTransferWrite;
	after.dstAccessMask = vk::AccessFlagBits::eHostRead;
	after.buffer        = download.Handle();
	after.offset        = offset;
	after.size          = total_size;
	native.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
	                       vk::PipelineStageFlagBits::eAllCommands |
	                           vk::PipelineStageFlagBits::eHost,
	                       {}, 0, nullptr, 1, &after, 0, nullptr);
	// Exact ranges awaiting asynchronous publication remain GPU-owned for
	// indirect argument checks. A download clears the dirty-byte ledger when
	// it is QUEUED, before its deferred WriteBacking has actually completed.
	// Keep this bounded and title-scoped; it does not initiate readbacks.
	std::optional<uint64_t> publication_token;
	if constexpr (async) {
		static const bool track_publications = [] {
			const char* value = std::getenv("KYTY_DS_GPU_ZERO_INDIRECT");
			return value != nullptr && value[0] == '1' && value[1] == '\0';
		}();
        if (track_publications || DemonsIndirectWitness::Enabled()) {
			BackingPublication publication;
			publication.ranges.reserve(copies.size());
			for (const auto& copy: copies) {
				publication.ranges.push_back({buffer_address + copy.srcOffset, copy.size});
			}
			const std::scoped_lock lock(m_pending_publication_mutex);
			publication.token = ++m_next_publication_token;
			publication_token = publication.token;
			for(const auto& range:publication.ranges)DemonsIndirectWitness::Signal(
			    DemonsIndirectWitness::SignalKind::PublicationQueued,range.address,range.size,true,publication.token);
			m_pending_publications.push_back(std::move(publication));
			m_has_pending_publications.store(true, std::memory_order_release);
		}
	}
	auto publish = [this, mapped, offset, total_size, buffer_address, publication_token,
	                copies = std::move(copies), owner = std::move(temporary)] {
		(owner ? *owner : m_download_buffer).Invalidate(offset, total_size);
		for (const auto& copy: copies) {
			if constexpr (!async) {
				DemonsSrtHot::NoteDispatchPublication(buffer_address + copy.srcOffset,
				                                     mapped + (copy.dstOffset - offset), copy.size);
                NoteHotSamplerPublication(buffer_address+copy.srcOffset,mapped+(copy.dstOffset-offset),copy.size);
			}
			Libs::LibKernel::Memory::WriteBacking(buffer_address + copy.srcOffset,
			                                      mapped + (copy.dstOffset - offset), copy.size);
			WalkFan::NoteBackingWrite(Kernel::AddressFold::Fold(buffer_address + copy.srcOffset), copy.size);
			DemonsIndirectWitness::Signal(DemonsIndirectWitness::SignalKind::PublicationDone,
			    buffer_address+copy.srcOffset,copy.size,true,publication_token.value_or(0));
		}
		if (publication_token) {
			const std::scoped_lock lock(m_pending_publication_mutex);
			std::erase_if(m_pending_publications, [token = *publication_token](const BackingPublication& p) {
				return p.token == token;
			});
			m_has_pending_publications.store(!m_pending_publications.empty(), std::memory_order_release);
		}
	};
	if constexpr (async) {
		m_scheduler.DeferPriorityBackingWrite(std::move(publish), publication_start,
		                                      publication_end - publication_start);
	} else {
		const Common::PerfStats::ScopedWaitSite wait_site(
		    Common::PerfStats::CurrentWaitSite() == Common::PerfStats::Wait::SemOther
		        ? Common::PerfStats::Wait::SemDownload
		        : Common::PerfStats::CurrentWaitSite());
		Common::PerfStats::Count(Common::PerfStats::Counter::SyncDownloads);
		const auto tick = m_scheduler.CurrentTick();
		m_scheduler.Wait(tick);
		m_scheduler.WaitPriorityOperations(tick);
		publish();
		if (start_ns != 0) {
			const auto elapsed = static_cast<uint64_t>(Common::PerfStats::Detail::MonotonicNs() - start_ns);
			if (profile_srt) UfcPerf::NoteSrtSlowRead(m_readback_reader, vaddr, size,
			    exact_writer, writer, read_tick, elapsed);
			DemonsSrtHot::CompleteDispatchDownload(vaddr, size, elapsed);
			Common::PerfStats::RecordReadback(
			    Common::PerfStats::CurrentWaitSite(), m_readback_reader, vaddr, total_size,
			    elapsed, lag, Common::PerfStats::ReadbackMode::CopyFlush);
		}
	}
	return true;
}

Common::PerfStats::ReadbackMode
BufferCache::ReadBackInPlace(Buffer& buffer, const std::vector<std::pair<uint64_t, uint64_t>>& ranges,
                             uint64_t writer) {
	using Common::PerfStats::ReadbackMode;
	const auto view = buffer.ReadbackView();
	EXIT_IF(view.empty() || ranges.empty());
	const Common::PerfStats::ScopedWaitSite wait_site(
	    Common::PerfStats::CurrentWaitSite() == Common::PerfStats::Wait::SemOther
	        ? Common::PerfStats::Wait::SemDownload
	        : Common::PerfStats::CurrentWaitSite());
	auto&        master = m_scheduler.GetMasterSemaphore();
	ReadbackMode mode   = ReadbackMode::InPlaceDone;
	if (writer != 0 && !master.IsFree(writer)) {
		const auto current = m_scheduler.CurrentTick();
		if (writer >= current) {
			// The open command buffer wrote these bytes: submit it (its end makes every write
			// visible to the host) and wait for it.
			mode = ReadbackMode::InPlaceFlush;
			m_scheduler.Wait(current);
		} else {
			// Only the writer's command buffer, not the backlog queued after it.
			mode = ReadbackMode::InPlaceWait;
			m_scheduler.Wait(writer);
		}
	}
	// Guest-memory completions queued up to the writer (e.g. an older asynchronous download of
	// the same bytes) must publish before these newer bytes do.
	m_scheduler.WaitPriorityOperations(writer != 0 ? writer : master.KnownGpuTick());

	uint64_t lowest = UINT64_MAX, highest = 0, bytes = 0;
	for (const auto& [offset, size]: ranges) {
		EXIT_IF(offset > view.size() || size > view.size() - offset);
		lowest  = std::min(lowest, offset);
		highest = std::max(highest, offset + size);
		bytes += size;
	}
	buffer.InvalidateReadback(lowest, highest - lowest);
	const auto buffer_address = buffer.CpuAddress();
	for (const auto& [offset, size]: ranges) {
		DemonsSrtHot::NoteDispatchPublication(buffer_address + offset, view.data() + offset, size);
        NoteHotSamplerPublication(buffer_address+offset,view.data()+offset,size);
		Libs::LibKernel::Memory::WriteBacking(buffer_address + offset, view.data() + offset, size);
		WalkFan::NoteBackingWrite(Kernel::AddressFold::Fold(buffer_address + offset), size);
	}
	Common::PerfStats::Count(Common::PerfStats::Counter::DownloadBytes, bytes);
	if (mode != ReadbackMode::InPlaceDone) {
		Common::PerfStats::Count(Common::PerfStats::Counter::SyncDownloads);
	}
	return mode;
}

bool BufferCache::ShaderWriteRetickEnabled() {
	static const bool enabled = [] {
		const char* v = std::getenv("KYTY_DS_SHADER_WRITE_RETICK");
		if (v != nullptr) return v[0] == '1' && v[1] == '\0';
		// This per-title source-order fix is enabled by the existing
		// Demon's Souls BVH/SRT synchronization flag, with explicit opt-out.
		const char* ds = std::getenv("KYTY_DS_BVH_SRT_COHERENCE");
		return ds != nullptr && ds[0] == '1' && ds[1] == '\0';
	}();
	return enabled;
}

void BufferCache::RetagShaderWrite(uint64_t vaddr, uint64_t size, uint64_t preparation_tick) {
	if (!ShaderWriteRetickEnabled() || preparation_tick == m_scheduler.CurrentTick() ||
	    !GuestRange {vaddr, size}.Valid()) return;
	// The producer's range was already marked GPU-written during binding.
	// Only update its final command tick; do not expand protected/dirty bytes.
    if(m_color_metadata_fills.active)m_color_metadata_fills.Invalidate(vaddr,size);
    m_exact_producer_reads.RetireMirrors(vaddr,size);
	StampPendingWrites();
	SetWriteTick(vaddr, vaddr + size, m_scheduler.CurrentTick());
	if (m_readback_lead_enabled) NoteReadbackLeadWrite(vaddr, size);
}

void BufferCache::NoteReadbackLeadWrite(uint64_t vaddr, uint64_t size) {
	if (!GuestGpu::IsGpuThread() || GpuPipeline::Enabled() ||
	    GpuPipeline::BackIfCreated() != nullptr) return;
	const auto op = Common::PerfStats::CurrentPm4Opcode();
    if(op==0x15u || op==0x16u)
        m_readback_lead.NoteWrite(vaddr,size,m_scheduler.CurrentTick());
}

bool BufferCache::ConsumeReadbackLead() {
	const auto tick = m_scheduler.CurrentTick();
	const bool safe = GuestGpu::IsGpuThread() && !GpuPipeline::Enabled() &&
	    GpuPipeline::BackIfCreated() == nullptr && m_scheduler.Active() &&
	    !m_scheduler.Current().IsInvalid() && !m_scheduler.Current().IsRendering();
	return m_readback_lead.Consume(tick, safe);
}

void BufferCache::MarkWritten(uint64_t vaddr, uint64_t size) {
    if (m_color_metadata_fills.active) m_color_metadata_fills.Invalidate(vaddr,size);
    if(m_native_input_proofs.Active())m_native_input_proofs.InvalidateWords(vaddr,size);
    if(m_sampler_witness.active)InvalidateHotSamplerWitness(vaddr,size,"gpu_write");
    if (m_exact_producer_reads.Active()) m_exact_producer_reads.Invalidate(vaddr,size);
	PipelineProbe::OnGpuWrite(vaddr, size);
	if (!m_targeted_readback && !Common::PerfStats::Enabled() &&
	    !ShaderWriteRetickEnabled()) {
		return;
	}
	if (m_readback_lead_enabled) NoteReadbackLeadWrite(vaddr, size);
	const auto end = vaddr + size;
	if (!m_pending_writes.empty() && m_pending_writes.back().first <= vaddr &&
	    m_pending_writes.back().second >= end) {
		return;
	}
	m_pending_writes.emplace_back(vaddr, end);
}

void BufferCache::WatchProbeRays(uint64_t address, uint64_t size) {
	address = Kernel::AddressFold::Fold(address);
	if (!GuestRange {address, size}.Valid()) return;
	const std::pair range {address, address + size};
	if (std::ranges::find(m_probe_ray_ranges, range) != m_probe_ray_ranges.end()) return;
	if (m_probe_ray_ranges.size() == 8) return;
	m_probe_ray_ranges.push_back(range);
}

void BufferCache::NoteProbeRayTransfer(uint64_t address,uint64_t size,const char* path,uint64_t source,uint64_t shader) {
    static const bool enabled=[]{
        const char* v=std::getenv("KYTY_DS_COLOR_PROBE_TARGETED");return v&&v[0]=='1'&&v[1]=='\0';
    }();
    if(!enabled||!size)return;
    address=Kernel::AddressFold::Fold(address);
    if(!GuestRange{address,size}.Valid())return;
    if(DemonsPrelightTrace::VertexMatches(address,size))
        DemonsPrelightTrace::VertexRecord({{"kind","transfer_candidate"},{"path",path},{"tick",m_scheduler.CurrentTick()},
            {"address",address},{"bytes",size},{"source",source},{"shader",shader}});
    m_probe_ray_transfers[m_next_probe_ray_transfer]={path,m_scheduler.CurrentTick(),source,shader,address,address+size};
    m_next_probe_ray_transfer=(m_next_probe_ray_transfer+1)%m_probe_ray_transfers.size();
}

std::array<BufferCache::ProbeRayWrite,8> BufferCache::RecentProbeRayTransfers(uint64_t address,uint64_t size) const {
    std::array<ProbeRayWrite,8> result{};
    address=Kernel::AddressFold::Fold(address);
    if(!size||!GuestRange{address,size}.Valid())return result;
    size_t out=0;
    for(size_t i=0;i<m_probe_ray_transfers.size()&&out<result.size();++i){
        const auto& w=m_probe_ray_transfers[(m_next_probe_ray_transfer+m_probe_ray_transfers.size()-1-i)%m_probe_ray_transfers.size()];
        if(w.path&&w.begin<address+size&&w.end>address)result[out++]=w;
    }
    return result;
}

void BufferCache::NoteProbeRayWrite(uint64_t address, uint64_t size, const char* path,
                                    uint64_t source, uint64_t shader) {
	static const bool trace_geometry = [] {
		const char* v = std::getenv("KYTY_DS_FRAME_TRACE");
		return v && v[0] == '1' && v[1] == '\0';
	}();
	NoteProbeRayTransfer(address,size,path,source,shader);
	if ((!trace_geometry && m_probe_ray_ranges.empty()) || size == 0) return;
	address = Kernel::AddressFold::Fold(address);
	source = Kernel::AddressFold::Fold(source);
	if (!GuestRange {address, size}.Valid()) return;
	if (trace_geometry && DemonsDominantGeometry::CountOverlap(address,size)) {
		for (size_t i=0; i<DemonsDominantGeometry::IndirectRecords.size(); ++i) {
			if (!DemonsDominantGeometry::Overlaps(address,size,
			        DemonsDominantGeometry::IndirectRecords[i]+4,4)) continue;
			m_geometry_count_writes[i] = {
			    path,m_scheduler.CurrentTick(),source,shader,address,address+size};
		}
	}
	if (trace_geometry && DemonsDominantGeometry::CountInputOverlap(address,size)) {
		const auto base = DemonsDominantGeometry::CountInputAddress;
		const auto begin = std::max(base,address);
		const auto end = std::min(base+uint64_t{DemonsDominantGeometry::CountInputWords}*4,address+size);
		const ProbeRayWrite write {path,m_scheduler.CurrentTick(),source,shader,address,address+size};
		for (auto word=(begin-base)/4; word<((end-base)+3)/4; ++word)
			m_geometry_input_writes[word] = write;
	}
	for (const auto& [first, last]: m_probe_ray_ranges) {
		const auto begin = std::max(first, address);
		const auto end = std::min(last, address + size);
		if (begin >= end) continue;
		const ProbeRayWrite write {path, m_scheduler.CurrentTick(), source, shader, address, address + size};
		for (auto page = begin >> CACHING_PAGEBITS; page <= (end - 1) >> CACHING_PAGEBITS; ++page) {
			m_probe_ray_writes.insert_or_assign(page, write);
		}
	}
}

BufferCache::ProbeRayWrite BufferCache::LastProbeRayWrite(uint64_t address, uint64_t size) const {
	const auto page = Kernel::AddressFold::Fold(address);
	const auto it = m_probe_ray_writes.find(page >> CACHING_PAGEBITS);
	if (it == m_probe_ray_writes.end() || it->second.begin >= page + size || it->second.end <= page)
		return {};
	return it->second;
}

BufferCache::ProbeRayWrite BufferCache::LastGeometryCountWrite(uint64_t record) const {
	record = Kernel::AddressFold::Fold(record);
	for (size_t i=0; i<DemonsDominantGeometry::IndirectRecords.size(); ++i) {
		if (record == DemonsDominantGeometry::IndirectRecords[i]) return m_geometry_count_writes[i];
	}
	return {};
}

BufferCache::ProbeRayWrite BufferCache::LastGeometryInputWrite(uint64_t address) const {
	address = Kernel::AddressFold::Fold(address);
	if (!DemonsDominantGeometry::CountInputOverlap(address,4) ||
	    address < DemonsDominantGeometry::CountInputAddress || address%4) return {};
	return m_geometry_input_writes[(address-DemonsDominantGeometry::CountInputAddress)/4];
}

namespace {
bool ExactWriterTicksEnabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("KYTY_DS_PM4_EXACT_WRITER_TICKS");
        return v && v[0] == '1' && v[1] == '\0';
    }();
    return enabled;
}
} // namespace

bool BufferCache::LocalDirtyProofEnabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("KYTY_DS_SRT_LOCAL_DIRTY_EPOCH");
        return v && v[0] == '1' && v[1] == '\0';
    }();
    return enabled;
}

void BufferCache::StampPendingWritesSlow() {
	const auto tick = m_scheduler.CurrentTick();
	for (const auto& [begin, end]: m_pending_writes) {
		SetWriteTick(begin, end, tick);
	}
	m_pending_writes.clear();
	// Completed writers need no entry ("none" reads as complete); keep the map small.
	constexpr size_t PruneThreshold = 4096;
	if (m_write_ticks.size() > PruneThreshold) {
		const auto known = m_scheduler.GetMasterSemaphore().KnownGpuTick();
		if (ExactWriterTicksEnabled()) m_writer_prune.Prune(m_write_ticks, known);
		else std::erase_if(m_write_ticks, [known](const auto& entry) { return entry.second.tick <= known; });
	}
}

void BufferCache::SetWriteTick(uint64_t begin, uint64_t end, uint64_t tick) {
	if (ExactWriterTicksEnabled()) {
		m_writer_prune.NoteWrite(tick);
		OverlayExactWriterTick(m_write_ticks, begin, end, tick);
		return;
	}
	if (const auto exact = m_write_ticks.find(begin);
	    exact != m_write_ticks.end() && exact->second.end == end) {
		exact->second.tick = tick;
		return;
	}
	auto first = m_write_ticks.lower_bound(begin);
	if (first != m_write_ticks.begin()) {
		const auto previous = std::prev(first);
		if (previous->second.end > begin) {
			first = previous;
		}
	}
	// Split partially covered neighbours; their outside parts keep their own ticks.
	std::array<std::pair<uint64_t, WriteTick>, 2> kept {};
	size_t                                        kept_count = 0;
	for (auto it = first; it != m_write_ticks.end() && it->first < end;) {
		const auto [entry_begin, entry] = *it;
		it                              = m_write_ticks.erase(it);
		if (entry_begin < begin) {
			kept[kept_count++] = {entry_begin, {begin, entry.tick}};
		}
		if (entry.end > end) {
			kept[kept_count++] = {end, {entry.end, entry.tick}};
		}
	}
	for (size_t i = 0; i < kept_count; i++) {
		m_write_ticks.emplace(kept[i].first, kept[i].second);
	}
	m_write_ticks.emplace(begin, WriteTick {end, tick});
}

uint64_t BufferCache::WriterTick(uint64_t begin, uint64_t end) const {
	for (const auto& [pending_begin, pending_end]: m_pending_writes) {
		if (pending_begin < end && begin < pending_end) {
			return m_scheduler.CurrentTick();
		}
	}
	uint64_t tick  = 0;
	auto     first = m_write_ticks.upper_bound(begin);
	if (first != m_write_ticks.begin()) {
		--first;
	}
	for (auto it = first; it != m_write_ticks.end() && it->first < end; ++it) {
		if (it->second.end > begin) {
			tick = std::max(tick, it->second.tick);
		}
	}
	return tick;
}

namespace {

// VK_EXT_device_fault: which known buffers lie at or near each reported fault address.
const BufferCache* g_fault_cache = nullptr;

void DumpFaultNeighbors(vk::Result /*result*/) {
	if (g_fault_cache != nullptr) {
		g_fault_cache->DescribeFaultAddresses(ReportedFaultAddresses());
		g_fault_cache->DumpMeshBoundsLog();
	}
}

} // namespace

void BufferCache::DescribeFaultAddresses(std::span<const uint64_t> addresses) const {
	if (addresses.empty()) {
		return;
	}
	constexpr uint64_t Near = 4 * MiB;
	const auto describe = [&](const char* name, const Buffer& buffer) {
		if (!buffer.HasDeviceAddress()) {
			return;
		}
		const auto begin = buffer.BufferDeviceAddress();
		const auto end   = begin + buffer.Size();
		for (const auto address: addresses) {
			if (address + Near >= begin && address < end + Near) {
				LOGF("[gpu-fault] 0x%016" PRIx64 " %s %s [0x%016" PRIx64 ", 0x%016" PRIx64
				     ") cpu=0x%010" PRIx64 "\n",
				     address, address >= begin && address < end ? "inside" : "near", name, begin,
				     end, buffer.CpuAddress());
			}
		}
	};
	describe("bda-pagetable", *m_bda_pagetable_buffer);
	describe("staging", m_staging_buffer);
	describe("stream", m_stream_buffer);
	describe("download", m_download_buffer);
	describe("device-stream", m_device_buffer);
	if (m_mesh_emulation_ring) {
		m_mesh_emulation_ring->DescribeFaultAddresses(addresses);
	}
	if (m_indirect_draw_ring) {
		m_indirect_draw_ring->DescribeFaultAddresses(addresses);
	}
	for (const auto& [cpu_address, id]: m_buffers) {
		(void)cpu_address;
		describe("guest-buffer", m_slot_buffers[id]);
	}
}

// KYTY_STAGING_MIB: the upload ring. Larger uploads than the ring take a temporary buffer
// (UploadMemory), so the ring only has to hold a frame or two of streaming uploads; Android
// defaults to 128 MiB (tablet memory pressure: c13_t1_evict), other hosts keep 512 MiB.
static uint64_t StagingBufferSize() {
#if defined(__ANDROID__)
	constexpr uint64_t kDefaultMib = 128;
#else
	constexpr uint64_t kDefaultMib = 512;
#endif
	const char* value = std::getenv("KYTY_STAGING_MIB");
	const auto  mib   = value != nullptr ? std::strtoull(value, nullptr, 10) : kDefaultMib;
	return std::clamp<uint64_t>(mib, 16, 2048) * 1024 * 1024;
}

BufferCache::BufferCache(GraphicContext& graphics, CommandScheduler& scheduler,
                         PageManager& page_manager, TextureCache& texture_cache)
    : m_graphics(graphics), m_scheduler(scheduler), m_fault_manager(graphics, scheduler, *this),
      m_gds_buffer(graphics, scheduler, MemoryUsage::Stream, 0, AllFlags, GdsBufferSize),
      m_memory_tracker(page_manager),
      m_staging_buffer(graphics, scheduler, MemoryUsage::Upload, StagingBufferSize()),
      m_stream_buffer(graphics, scheduler, MemoryUsage::Stream, 64 * MiB),
      m_download_buffer(graphics, scheduler, MemoryUsage::Download, 64 * MiB),
      m_device_buffer(graphics, scheduler, MemoryUsage::DeviceLocal, 128 * MiB),
      m_texture_cache(texture_cache), m_targeted_readback(Config::TargetedReadbackEnabled()) {
	const char* lead = std::getenv("KYTY_DS_READBACK_LEAD");
	const char* matrix = std::getenv("KYTY_DS_MATRIX");
	m_readback_lead_enabled = m_targeted_readback && lead && std::strcmp(lead, "1") == 0 &&
	    (!matrix || std::strcmp(matrix, "0") == 0);
	if (StreamDefaults::CachedStream(std::getenv("KYTY_STREAM_CACHED"), StreamDefaults::kAndroid)) {
		m_stream_buffer_cached = std::make_unique<StreamBuffer>(graphics, scheduler, MemoryUsage::Stream, 64 * MiB, true);
	}
	std::memset(m_gds_buffer.Mapped().data(), 0, static_cast<size_t>(m_gds_buffer.Size()));
	m_gds_buffer.Flush(0, m_gds_buffer.Size());
	m_bda_table_sized = BdaTableSize::Sized(std::getenv("KYTY_BDA_TABLE"),
	                                        graphics.optional_features.robust_buffer_access2_dword);
	m_bda_table_pages = m_bda_table_sized ? BdaTableSize::PagesFor(0, CACHING_NUMPAGES) : CACHING_NUMPAGES;
	m_bda_pagetable_buffer = std::make_unique<Buffer>(graphics, scheduler, MemoryUsage::DeviceLocal, 0,
	                                                  AllFlags, m_bda_table_pages * sizeof(vk::DeviceAddress));
	SetVulkanObjectNameF(m_graphics.device, m_bda_pagetable_buffer->Handle(),
	                     "BDA Page Table Buffer");
	LOGF("BDA page table: %s, %" PRIu64 " MiB (dense %" PRIu64 " MiB)\n",
	     m_bda_table_sized ? "sized (KYTY_BDA_TABLE=dense opts out)" : "dense", (m_bda_table_pages * 8u) >> 20u,
	     BDA_PAGETABLE_SIZE >> 20u);
	m_scheduler.BeginCommand();
	for (auto* buffer: {m_bda_pagetable_buffer.get(), m_fault_manager.GetFaultBuffer()}) {
		buffer->Fill(0, buffer->Size(), 0);
	}
	const auto null_id =
	    m_slot_buffers.insert(m_graphics, m_scheduler, MemoryUsage::DeviceLocal, 0, AllFlags, 16);
	EXIT_IF(null_id != NULL_BUFFER_ID);
	SetVulkanObjectNameF(m_graphics.device, GetBuffer(null_id).Handle(), "Kyty.NullBuffer");
	g_fault_cache = this;
	AddGpuFatalHook(DumpFaultNeighbors);
	if (LoopGuard::Enabled()) {
		// Guarded shaders bake the log's address in when they compile.
		m_loop_guard_log = std::make_unique<Buffer>(
		    m_graphics, m_scheduler, MemoryUsage::Download, 0,
		    vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		    LoopGuard::kLogBytes);
		EXIT_IF(m_loop_guard_log->Mapped().size() < LoopGuard::kLogBytes);
		std::memset(m_loop_guard_log->Mapped().data(), 0, LoopGuard::kLogBytes);
		m_loop_guard_log->Flush(0, LoopGuard::kLogBytes);
		LoopGuard::SetLogAddress(m_loop_guard_log->BufferDeviceAddress());
		LOGF("KYTY_LOOP_GUARD=%s, limit %u, trip log at 0x%016" PRIx64 "\n", LoopGuard::Spec(),
		     LoopGuard::Limit(), m_loop_guard_log->BufferDeviceAddress());
	}
	HalfRateTiles::SetDeviceTurnip(m_graphics.IsMesaTurnip());
	const auto rt_half_mode = HalfRateTiles::EnvMode();
	LOGF("rt_half: mode %u (KYTY_RT_HALF=%s, Mesa Turnip %s) for RT lighting 0x%016" PRIx64 "\n",
	     static_cast<unsigned>(rt_half_mode), std::getenv("KYTY_RT_HALF") != nullptr ? std::getenv("KYTY_RT_HALF") : "unset",
	     m_graphics.IsMesaTurnip() ? "yes" : "no", HalfRateTiles::kShaderHash);
	// The re-trace buffer is needed when the default mode is 2, or when live knobs may select it
	// (unless KYTY_RT_HALF=0 turned the feature off).
	if (rt_half_mode == HalfRateTiles::kModeAdaptive ||
	    (std::getenv("KYTY_LIVE_KNOBS") != nullptr && rt_half_mode != HalfRateTiles::kModeOff)) {
		// rt_half=2 (two dispatches): pass 1 lists edge pixels here, pass 2 dispatches over the compact
		// list (indirect arguments at offset 0). Its address is baked in when the kernel compiles.
		// Host-visible in check mode so PollRtHalfCheck can read the lists back.
		m_rt_half_retrace = std::make_unique<Buffer>(
		    m_graphics, m_scheduler, HalfRateTiles::CheckEnabled() ? MemoryUsage::Download : MemoryUsage::DeviceLocal, 0,
		    vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress |
		        vk::BufferUsageFlagBits::eIndirectBuffer | vk::BufferUsageFlagBits::eTransferDst,
		    HalfRateTiles::kRetraceBytes);
		HalfRateTiles::SetRetraceAddress(m_rt_half_retrace->BufferDeviceAddress());
		LOGF("rt_half=2 re-trace buffer: %" PRIu64 " KiB at 0x%016" PRIx64 "\n", HalfRateTiles::kRetraceBytes >> 10u,
		     m_rt_half_retrace->BufferDeviceAddress());
	}
    if(DemonsV4LightTrace::Enabled()){
        namespace T=DemonsV4LightTrace;
        m_ds_v4_trace=std::make_unique<Buffer>(m_graphics,m_scheduler,MemoryUsage::Download,0,
            vk::BufferUsageFlagBits::eStorageBuffer|vk::BufferUsageFlagBits::eShaderDeviceAddress,T::Bytes);
        EXIT_IF(m_ds_v4_trace->Mapped().size()<T::Bytes);
        std::memset(m_ds_v4_trace->Mapped().data(),0,T::Bytes);
        m_ds_v4_trace->Flush(0,T::Bytes);
        T::SetAddress(m_ds_v4_trace->BufferDeviceAddress());
    }
	if (HalfRateTiles::CheckEnabled()) {
		// The RT lighting kernel bakes the check log's address in when it compiles.
		m_rt_half_check = std::make_unique<Buffer>(
		    m_graphics, m_scheduler, MemoryUsage::Download, 0,
		    vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		    HalfRateTiles::kCheckBytes);
		EXIT_IF(m_rt_half_check->Mapped().size() < HalfRateTiles::kCheckBytes);
		std::memset(m_rt_half_check->Mapped().data(), 0, HalfRateTiles::kCheckBytes);
		m_rt_half_check->Flush(0, HalfRateTiles::kCheckBytes);
		HalfRateTiles::SetCheckAddress(m_rt_half_check->BufferDeviceAddress());
		LOGF("KYTY_RT_HALF_CHECK: light-list log at 0x%016" PRIx64 "\n", m_rt_half_check->BufferDeviceAddress());
	}
	if (MeshBoundsCheck::Enabled()) {
		// Mesh shaders bake the violation log's address in when they compile.
		GetMeshEmulationRing().EnableBoundsLog();
	}
	if (m_graphics.MemoryBudgetEnabled()) {
		m_budget_mode = true;
		ApplyBudgetThresholds(m_graphics.MemoryBudget());
		return;
	}
	if (!m_graphics.CanReportMemoryUsage()) {
		return;
	}
	constexpr int64_t GiB              = 1024ll * 1024 * 1024;
	constexpr int64_t target_threshold = 8 * GiB;
	const auto        budget =
	    static_cast<int64_t>(std::min<uint64_t>(m_graphics.GetTotalMemoryBudget(), INT64_MAX));
	const auto threshold = std::min(budget, target_threshold);
	const auto expected  = std::min(budget - 6 * threshold / 10, budget - GiB);
	const auto critical  = std::min(budget - 2 * threshold / 10, budget - GiB / 2);
	m_trigger_gc_memory  = static_cast<uint64_t>(std::max<int64_t>(expected, GiB));
	m_critical_gc_memory = static_cast<uint64_t>(std::max<int64_t>(critical, 2 * GiB));
}

// --gpu-memory-budget: clean buffers unused for a while go from the texture cache's pressure
// threshold on; GPU-written ones (a download and a full GPU wait each) only past the budget itself.
void BufferCache::ApplyBudgetThresholds(uint64_t budget) {
	m_trigger_gc_memory  = GpuBudget::ForBudget(budget).pressure;
	m_critical_gc_memory = budget;
}

void BufferCache::DumpMeshBoundsLog() const {
	if (m_mesh_emulation_ring) {
		m_mesh_emulation_ring->DumpBoundsLog();
	}
}

uint64_t BufferCache::MeshRingCapacity() const noexcept {
	return m_mesh_emulation_ring ? m_mesh_emulation_ring->Capacity() : 0;
}

MeshEmulationRing& BufferCache::GetMeshEmulationRing() {
	if (!m_mesh_emulation_ring) {
		m_mesh_emulation_ring = std::make_unique<MeshEmulationRing>(
		    m_graphics, m_scheduler, MeshEmulationRing::ConfiguredInitialSize());
	}
	return *m_mesh_emulation_ring;
}

MeshMergeTable& BufferCache::GetMeshMergeTable() {
	if (!m_mesh_merge_table) {
		m_mesh_merge_table = std::make_unique<MeshMergeTable>(m_graphics, m_scheduler);
	}
	return *m_mesh_merge_table;
}

MeshEmulationRing& BufferCache::GetIndirectDrawRing() {
	if (!m_indirect_draw_ring) {
		constexpr uint64_t IndirectRingSize = 1024ull * 1024;
		m_indirect_draw_ring = std::make_unique<MeshEmulationRing>(
		    m_graphics, m_scheduler, IndirectRingSize, "Kyty.IndirectDrawRing");
	}
	return *m_indirect_draw_ring;
}

BufferCache::~BufferCache() {
	if (!m_gpu_modified_ranges.Empty()) {
		EXIT("BufferCache: destroyed with pending GPU-modified ranges\n");
	}
	for (const auto& [vaddr, id]: m_buffers) {
		(void)vaddr;
		const auto& buffer = m_slot_buffers[id];
		if (m_memory_tracker.IsRegionGpuModified(buffer.CpuAddress(), buffer.Size())) {
			EXIT("BufferCache: destroyed with GPU-modified buffer\n");
		}
	}
	m_buffers.clear();
}

void BufferCache::InvalidateMemory(uint64_t vaddr, uint64_t size) {
	vaddr = Kernel::AddressFold::Fold(vaddr); // guest -> host (kernel/addressFold.h)
	if (!GuestRange {vaddr, size}.Valid()) {
		EXIT("BufferCache: invalid memory-invalidation range\n");
	}
	m_memory_tracker.InvalidateRegion(vaddr, size,
	                                  [this, vaddr, size] { ReadMemory(vaddr, size, true); });
}

namespace {

// KYTY_READBACK_DIFF=1 (diagnostics): for read-fault downloads (the first 4 and then every 32nd
// per reader and 4 KiB page, 3000 lines at most), log whether the faulting bytes were inside a
// GPU-written range and whether the download changed them ("[perf-trace] rbdiff ..."), i.e.
// whether the CPU reader waited for bytes the GPU never wrote.
bool ReadbackDiffEnabled() {
	static const bool enabled = [] {
		const char* value = std::getenv("KYTY_READBACK_DIFF");
		return value != nullptr && value[0] == '1';
	}();
	return enabled;
}

} // namespace

namespace {
std::atomic<bool> g_guest_read_wait {false};
} // namespace

void BufferCache::SetGuestReadWait(bool enabled) {
	g_guest_read_wait.store(enabled, std::memory_order_relaxed);
}

bool BufferCache::GuestReadWaitStartValue() {
	// Default on for Android (c12_r2_base / c12_r10_k6 / c12_r11_k6on); KYTY_GUEST_READ_WAIT=0 opts out.
	const char* value = std::getenv("KYTY_GUEST_READ_WAIT");
#if defined(__ANDROID__)
	return value == nullptr || value[0] != '0';
#else
	return value != nullptr && value[0] == '1';
#endif
}

uint64_t BufferCache::PrepareGuestRead(uint64_t vaddr, uint64_t size) {
	if (!m_targeted_readback) {
		return 0;
	}
	// The writer DownloadBufferMemory would wait for: the newest tick over the GPU-written bytes
	// of the pages it downloads.
	uint64_t writer = 0;
	m_memory_tracker.ForEachDownloadRange<false>(vaddr, size, [&](uint64_t address, uint64_t bytes) noexcept {
		m_gpu_modified_ranges.ForEachInRange(address, bytes, [&](uint64_t start, uint64_t end) {
			writer = std::max(writer, WriterTick(start, end));
		});
	});
	if (writer == 0 || m_scheduler.IsFree(writer)) {
		return 0;
	}
	if (writer >= m_scheduler.CurrentTick()) {
		if (!m_scheduler.Active()) {
			return 0;
		}
		// The open command buffer wrote them: submit it (as the in-place readback would) but
		// leave the waiting to the faulting thread.
		m_scheduler.Flush();
	}
	return writer;
}

bool BufferCache::CanResolveGpuColorMetadata() {
    return UfcColorProofEnabled() && UfcMetadataSerialOwner() && m_scheduler.Active() && !m_scheduler.Current().IsInvalid();
}
vk::DeviceAddress BufferCache::AcquireGpuColorMetadata(uint64_t guest,uint64_t bytes) {
    uint64_t address=0;
    if(!UfcColorProofEnabled() || !UfcMetadataSerialOwner() || !m_scheduler.Active() || m_scheduler.Current().IsInvalid() ||
       !bytes || (bytes&3u) || !Kernel::AddressFold::FoldSpan(guest,bytes,&address) ||
       !GuestRange{address,bytes}.Valid() || !LibKernel::Memory::IsMappedRange(address,bytes) ||
       HasPendingBackingPublication(address,bytes) || IsRegionCpuModified(address,bytes) ||
       m_texture_cache.HasCachedImageOverlap(address,bytes) ||
       m_scheduler.HasOutstandingPriorityBackingWrite(address,bytes) || !IsRegionGpuModified(address,bytes))return 0;
    const auto* id=m_page_table.Find(address>>PageTable::kPageBits);
    if(!id || !*id || IsBufferInvalid(*id))return 0;
    auto& owner=m_slot_buffers[*id];
    if(!owner.HasDeviceAddress() || !owner.IsInBounds(address,bytes) || (owner.Offset(address)&3u))return 0;
    // The existing native owner is authoritative, not stale guest backing.
    // Clean bytes in a mixed span are already synchronized; refuse any CPU dirty
    // page or competing image. Mark the entire span writable for expansion.
    auto [buffer,offset]=ObtainBuffer(address,bytes,true,false,*id);
    return buffer->BufferDeviceAddress()+offset;
}
bool BufferCache::ColorMetadataNeedsReadback(uint64_t guest,uint64_t bytes) {
    if(!IsRegionGpuModified(guest,bytes))return false;
    uint64_t address=0;
    if(!UfcMetadataSerialOwner() || !Kernel::AddressFold::FoldSpan(guest,bytes,&address) ||
       !GuestRange{address,bytes}.Valid())return true;
    // Page ownership alone does not imply that these metadata bytes were written.
    return HasGpuDirtyBytes(address,bytes) || HasPendingBackingPublication(address,bytes) ||
        m_scheduler.HasOutstandingPriorityBackingWrite(address,bytes) ||
        m_texture_cache.HasCachedImageOverlap(address,bytes);
}
bool BufferCache::TryKnownColorMetadataByte(uint64_t address, uint64_t bytes, uint8_t& code,
                                             bool legacy_buffer_only) {
    if (!m_color_metadata_fills.active || !UfcColorProofEnabled() || !UfcMetadataSerialOwner() || !m_scheduler.Active() ||
        m_scheduler.Current().IsInvalid() || !bytes || bytes>UINT64_MAX-address) return false;
    uint64_t folded=0;
    if (!Kernel::AddressFold::FoldSpan(address,bytes,&folded) || !GuestRange{folded,bytes}.Valid()) return false;
    address=folded;
    ExactSmallProducer::MappingStamp stamp{},after{};
    if (!LibKernel::Memory::GetShaderResourceMappingStamp(stamp.backing,stamp.virtual_mapping) ||
        !stamp.Valid()) return false;
    // Register/Unregister invalidate overlapping ranges already. Bind the
    // certificate to the actual native owner, not an unrelated global eviction.
    const auto* id=m_page_table.Find(address>>PageTable::kPageBits);
    if(!id || !*id || IsBufferInvalid(*id) || !m_slot_buffers[*id].IsInBounds(address,bytes))return false;
    const auto owner=reinterpret_cast<uintptr_t>(&m_slot_buffers[*id]);
    const auto* record=m_color_metadata_fills.Find(address,1,stamp.backing,stamp.virtual_mapping,owner);
    if (!record || !LibKernel::Memory::IsMappedRange(address,bytes) ||
        HasPendingBackingPublication(address,bytes) || m_scheduler.HasOutstandingPriorityBackingWrite(address,bytes) ||
        IsRegionCpuModified(address,bytes) || !IsRegionGpuModified(address,bytes) ||
        (!legacy_buffer_only && m_texture_cache.HasCachedImageOverlap(address,bytes))) return false;
    uint8_t value=0;
    if (record->Contains(address,bytes)) {
        if(!HasExactProducerWriter(address,bytes,record->tick))return false;
        value=record->code;
    } else if(!m_color_metadata_fills.Prove(address,bytes,stamp.backing,stamp.virtual_mapping,owner,value,
        [this](uint64_t begin,uint64_t size,uint64_t tick){return HasExactProducerWriter(begin,size,tick);}))return false;
    if (!LibKernel::Memory::GetShaderResourceMappingStamp(after.backing,after.virtual_mapping) ||
        !(stamp==after)) return false;
    code=value;
    return true;
}

// Record only an executed, statically proven complete zero fill of the actual
// native binding. A possible image alias is NOT made authoritative by this.
void BufferCache::RecordComputeColorZero(uint64_t guest,uint64_t bytes,vk::Buffer bound,uint64_t offset,
                                        uint64_t recorded_tick,uint64_t shader,uint32_t value) {
    uint64_t address=0;
    if(value!=uint32_t(uint8_t(value))*0x01010101u)return;
    if(!CanResolveGpuColorMetadata() || !recorded_tick || recorded_tick!=m_scheduler.CurrentTick() ||
       !Kernel::AddressFold::FoldSpan(guest,bytes,&address) ||
       !GuestRange{address,bytes}.Valid() ||
       !ColorMetadataFillProof::ProducerRange(address,bytes) ||
       (value!=0 && !m_texture_cache.IsColorMetadataRange(address,bytes)) ||
       !LibKernel::Memory::IsMappedRange(address,bytes) ||
       IsRegionCpuModified(address,bytes) || HasPendingBackingPublication(address,bytes) ||
       m_scheduler.HasOutstandingPriorityBackingWrite(address,bytes))return;
    const auto* id=m_page_table.Find(address>>PageTable::kPageBits);
    if(!id || !*id || IsBufferInvalid(*id))return;
    auto& owner=m_slot_buffers[*id];
    if(!owner.IsInBounds(address,bytes) || owner.Handle()!=bound || owner.Offset(address)!=offset)return;
    ExactSmallProducer::MappingStamp stamp{},after{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(stamp.backing,stamp.virtual_mapping) ||
       !stamp.Valid())return;
    // The existing preparation tick is not necessarily the actual dispatch
    // tick. Only this proven full producer, on its real native binding and
    // with every byte still tracked GPU-dirty, may correct its writer stamp.
    if(!HasExactProducerWriter(address,bytes,recorded_tick)) {
        const std::unique_lock lock(m_gpu_modified_mutex);
        if(!m_gpu_modified_ranges.Contains(address,bytes))return;
        SetWriteTick(address,address+bytes,recorded_tick);
    }
    if(!HasExactProducerWriter(address,bytes,recorded_tick) ||
       !LibKernel::Memory::GetShaderResourceMappingStamp(after.backing,after.virtual_mapping) ||
       stamp!=after || m_scheduler.HasOutstandingPriorityBackingWrite(address,bytes))return;
    m_color_metadata_fills.RecordFill(address,bytes,value,recorded_tick,stamp.backing,stamp.virtual_mapping,
                                    reinterpret_cast<uintptr_t>(&owner));
    static thread_local uint64_t hits=0;
    const auto n=++hits;
    if(n<=8 || (n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
        "[UFC6_COLOR_COMPUTE_CERT] count={} shader={:016x} address={:x} bytes={} tick={} value={:08x}\n",
        n,shader,address,bytes,recorded_tick,value));
}

// Match legacy buffer-only read/expansion without reading the proven zero
// version back. Whole tracking pages are published; competing images are
// neither refreshed nor adopted. For partial-image clears, publish the exact
// zero version first and let the legacy image clear/expansion order stand.
bool BufferCache::TryExpandCertifiedColorZero(uint64_t guest,uint64_t bytes,bool expand) {
    uint64_t address=0;
    if(!CanResolveGpuColorMetadata() ||
       !Kernel::AddressFold::FoldSpan(guest,bytes,&address) ||
       !ProvenPublication::WholePages(address,bytes,TRACKER_PAGE_SIZE,65536) ||
       !m_texture_cache.IsColorMetadataRange(address,bytes))return false;
    uint8_t code=0;
    if(!TryKnownColorMetadataByte(address,bytes,code,true) || code!=0)return false;
    static const auto expanded=[] {std::array<uint8_t,65536> out{};out.fill(0xff);return out;}();
    static const std::array<uint8_t,65536> zeros{};
    if(!LibKernel::Memory::TryWriteBacking(address,expand?expanded.data():zeros.data(),bytes))return false;
    {
        const std::unique_lock lock(m_gpu_modified_mutex);
        m_gpu_modified_ranges.Subtract(address,bytes);
        m_color_metadata_fills.Invalidate(address,bytes);
        m_exact_producer_reads.RetireMirrors(address,bytes);
        m_exact_producer_reads.Invalidate(address,bytes);
        if(m_native_input_proofs.Active())m_native_input_proofs.InvalidateWords(address,bytes);
    }
    if(expand) {
        m_memory_tracker.TakeGpuPagesForCpu(address,bytes);
        m_memory_tracker.QueueBdaSync(address,bytes);
    } else {
        // Match the original synchronous readback: the native and CPU bytes
        // agree, so no CPU dirty claim or image invalidation is required yet.
        m_memory_tracker.UnmarkRegionAsGpuModified(address,bytes);
    }
    WalkFan::NoteBackingWrite(address,bytes);
    return true;
}

// CPU flip-label writes in NOP 0x10 can fault on a protected buffer page.
// Avoid copying an obsolete native word only if its complete dirty page
// contains no other bytes to preserve and the exact producer is finished.
// Do not advance an in-flight notification or change the guest label value.
bool BufferCache::TryOverwriteCompletedPm4Label(uint64_t guest,const void* data,uint64_t bytes) {
    const auto opcode=Common::PerfStats::CurrentPm4Opcode();
    if(!UfcColorProofEnabled() || opcode!=0x10u ||
       !data || (bytes!=4 && bytes!=8) ||
       GpuPipeline::Enabled() || !UfcMetadataSerialOwner() ||
       !m_targeted_readback || !m_scheduler.Active() || m_scheduler.Current().IsInvalid())return false;
    uint64_t address=0;
    if(!Kernel::AddressFold::FoldSpan(guest,bytes,&address) || (address&(bytes-1)) ||
       !GuestRange{address,bytes}.Valid())return false;
    constexpr uint64_t page_size=TRACKER_PAGE_SIZE;
    const uint64_t page=address-address%page_size;
    if(!GuestRange{page,page_size}.Valid() || address-page>page_size-bytes ||
       !IsRegionGpuModified(address,bytes))return false;
    ExactSmallProducer::MappingStamp before{},after{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(before.backing,before.virtual_mapping) ||
       !before.Valid())return false;
    unsigned spans=0;
    uint64_t begin=0,end=0,writer=0;
    {
        const std::shared_lock lock(m_gpu_modified_mutex);
        m_gpu_modified_ranges.ForEachInRange(page,page_size,[&](uint64_t a,uint64_t b){
            ++spans;begin=a;end=b;
        });
        if(spans==1)writer=WriterTick(begin,end);
    }
    const auto current=m_scheduler.CurrentTick();
    const auto known=m_scheduler.GetMasterSemaphore().KnownGpuTick();
    if(!::Common::PerformanceAdmission::CompletedFlipOverwrite(address,page,page_size,
            spans,begin,end,writer,known,current,bytes) ||
       HasPendingBackingPublication(page,page_size) ||
       m_scheduler.HasOutstandingPriorityBackingWrite(page,page_size) ||
       m_texture_cache.HasCachedImageOverlap(page,page_size) ||
       IsRegionCpuModified(page,page_size) ||
       !LibKernel::Memory::IsMappedRange(guest,bytes) ||
       !LibKernel::Memory::IsMappedRange(page,page_size) ||
       !HasExactProducerWriter(begin,end-begin,writer))return false;
    const auto* id=m_page_table.Find(page>>PageTable::kPageBits);
    if(!id || !*id || IsBufferInvalid(*id) || !m_slot_buffers[*id].IsInBounds(page,page_size))return false;
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(after.backing,after.virtual_mapping) ||
       !(before==after))return false;
    if(!LibKernel::Memory::TryWriteBacking(address,data,bytes))return false;
    {
        const std::unique_lock lock(m_gpu_modified_mutex);
        m_gpu_modified_ranges.Subtract(page,page_size);
        if(m_color_metadata_fills.active)m_color_metadata_fills.Invalidate(page,page_size);
        m_exact_producer_reads.RetireMirrors(page,page_size);
        m_exact_producer_reads.Invalidate(page,page_size);
        if(m_native_input_proofs.Active())m_native_input_proofs.InvalidateWords(page,page_size);
    }
    if(m_sampler_witness.active)InvalidateHotSamplerWitness(page,page_size,"cpu_pm4_label");
    m_memory_tracker.TakeGpuPagesForCpu(page,page_size);
    m_memory_tracker.QueueBdaSync(page,page_size);
    WalkFan::NoteBackingWrite(address,bytes);
    static thread_local uint64_t accepted=0;
    const auto n=++accepted;
    if(n<=16 || (n&255u)==0)Log::WriteToConsoleAndLog(fmt::format(
        "[UFC6_PM4_LABEL_OVERWRITE] n={} opcode=0x{:x} address=0x{:x} writer={} known={} dirty_bytes={} store_bytes={}\n",
        n,opcode,address,writer,known,end-begin,bytes));
    return true;
}

bool BufferCache::TryProveColorMetadataNoClear(uint64_t guest,uint64_t bytes,uint32_t decode_mask) {
    if(!CanResolveGpuColorMetadata())return false;
    uint64_t address=0;
    if(!bytes || !Kernel::AddressFold::FoldSpan(guest,bytes,&address) ||
       !GuestRange{address,bytes}.Valid())return false;
    ExactSmallProducer::MappingStamp before{},after{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(before.backing,before.virtual_mapping) ||
       !before.Valid() || IsRegionCpuModified(address,bytes) ||
       HasPendingBackingPublication(address,bytes) || m_scheduler.HasOutstandingPriorityOperations())
        return false;
    // Only an authoritative word can exclude a clear. Do not wait for a
    // closed producer or promote unknown/stale data into a certificate.
    const bool word_proof=GpuColorMetadataPolicy::ProbeNoClear(bytes,decode_mask,[&](uint64_t offset,uint32_t& word){
        return TryReadCleanColorMetadataWord(guest+offset,word) || TryReadCompletedColorMetadataWord(guest+offset,word);
    });
    const auto accepts=[&](uint8_t code) {
        for(size_t i=0;i<GpuColorMetadataPolicy::Codes.size();++i)
            if(GpuColorMetadataPolicy::Codes[i]==code)return bool(decode_mask&(1u<<i));
        return false;
    };
    const bool result=word_proof || m_color_metadata_fills.ProveNoClear(address,bytes,accepts,
        [&](uint64_t sample,uint8_t code) {
            uint8_t actual=0;
            return TryKnownColorMetadataByte(guest+(sample-address),1,actual,true) && actual==code;
        }) || TryProveCompletedMetadataSliceNoClear(address,bytes,decode_mask);
    return result && !IsRegionCpuModified(address,bytes) && !HasPendingBackingPublication(address,bytes) &&
        !m_scheduler.HasOutstandingPriorityOperations() &&
        LibKernel::Memory::GetShaderResourceMappingStamp(after.backing,after.virtual_mapping) && before==after;
}

// The legacy metadata consumer only needs one authoritative disqualifying
// word. Reuse a single completed native owner for the entire small slice
// rather than force publication when the three sampled words are uniform.
bool BufferCache::TryProveCompletedMetadataSliceNoClear(uint64_t address,uint64_t bytes,uint32_t mask) {
    if(!CanResolveGpuColorMetadata() || !m_targeted_readback || (address&3u) ||
       !CompletedMetadataSlice::Eligible(bytes,1,1,2,true,true) ||
       !GuestRange{address,bytes}.Valid() || !LibKernel::Memory::IsMappedRange(address,bytes) ||
       HasPendingBackingPublication(address,bytes) || m_scheduler.HasOutstandingPriorityOperations() ||
       IsRegionCpuModified(address,bytes) || !IsRegionGpuModified(address,bytes))return false;
    const auto* id=m_page_table.Find(address>>PageTable::kPageBits);
    if(!id || !*id || IsBufferInvalid(*id))return false;
    auto& owner=m_slot_buffers[*id];
    if(!owner.IsCoherent() || !owner.IsInBounds(address,bytes))return false;
    const auto view=owner.ReadbackView();
    const auto offset=owner.Offset(address);
    if(offset>view.size() || bytes>view.size()-offset)return false;
    ExactSmallProducer::MappingStamp before{},after{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(before.backing,before.virtual_mapping) || !before.Valid())return false;
    bool result=false;
    {
        const std::shared_lock lock(m_gpu_modified_mutex);
        const auto writer=WriterTick(address,address+bytes),current=m_scheduler.CurrentTick();
        const bool exact=m_gpu_modified_ranges.Contains(address,bytes) &&
            HasExactWriterCoverage(m_write_ticks,m_pending_writes,current,address,address+bytes,writer);
        result=CompletedMetadataSlice::Prove(bytes,writer,m_scheduler.GetMasterSemaphore().KnownGpuTick(),current,
            true,exact,[&](uint64_t off,uint32_t& word) {
                std::memcpy(&word,view.data()+offset+off,4);return true;
            },[&](uint32_t word){return GpuColorMetadataPolicy::NoClearWord(word,mask);});
    }
    if(!result || HasPendingBackingPublication(address,bytes) || m_scheduler.HasOutstandingPriorityOperations() ||
       IsRegionCpuModified(address,bytes) ||
       !LibKernel::Memory::GetShaderResourceMappingStamp(after.backing,after.virtual_mapping) || before!=after)return false;
    static thread_local uint64_t hits=0;
    const auto n=++hits;
    if(n<=8 || (n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
        "[UFC6_COMPLETED_METADATA_NO_CLEAR] count={} address=0x{:x} bytes={}\n",n,address,bytes));
    return true;
}

bool BufferCache::TryProveDifferentColorMetadataBytes(uint64_t guest,uint64_t bytes,uint8_t expected_first) {
    // Both endpoints must be native writer certificates in the same mapping
    // generation. Do not combine independent CPU backing reads as a snapshot.
    uint64_t address=0;
    if(bytes<2 || !Kernel::AddressFold::FoldSpan(guest,bytes,&address) ||
       !GuestRange{address,bytes}.Valid())return false;
    ExactSmallProducer::MappingStamp before{},after{};
    uint8_t first=0,last=0;
    return LibKernel::Memory::GetShaderResourceMappingStamp(before.backing,before.virtual_mapping) &&
        before.Valid() && TryKnownColorMetadataByte(guest,1,first) && first==expected_first &&
        TryKnownColorMetadataByte(guest+bytes-1,1,last) && first!=last &&
        !IsRegionCpuModified(address,bytes) && !HasPendingBackingPublication(address,bytes) &&
        !m_scheduler.HasOutstandingPriorityOperations() &&
        LibKernel::Memory::GetShaderResourceMappingStamp(after.backing,after.virtual_mapping) && before==after;
}

nlohmann::json BufferCache::ObserveColorMetadata(uint64_t guest,uint64_t bytes) {
    uint64_t address=0;
    if(!CanResolveGpuColorMetadata() || !bytes ||
       !Kernel::AddressFold::FoldSpan(guest,bytes,&address) || !GuestRange{address,bytes}.Valid())
        return {{"valid",false}};
    ExactSmallProducer::MappingStamp stamp{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(stamp.backing,stamp.virtual_mapping) ||
       !stamp.Valid())return {{"valid",false}};
    uint64_t owner=0;
    const auto* id=m_page_table.Find(address>>PageTable::kPageBits);
    if(id && *id && !IsBufferInvalid(*id) && m_slot_buffers[*id].IsInBounds(address,bytes))
        owner=reinterpret_cast<uintptr_t>(&m_slot_buffers[*id]);
    uint64_t writer=0,first_writer=0,last_writer=0;
    {
        const std::shared_lock lock(m_gpu_modified_mutex);
        writer=WriterTick(address,address+bytes);
        first_writer=WriterTick(address,address+1);
        last_writer=WriterTick(address+bytes-1,address+bytes);
    }
    uint8_t full_code=0,first_code=0,last_code=0;
    const bool full=TryKnownColorMetadataByte(guest,bytes,full_code);
    uint8_t legacy_code=0;
    const bool legacy_full=TryKnownColorMetadataByte(guest,bytes,legacy_code,true);
    const bool first=full || TryKnownColorMetadataByte(guest,1,first_code) ||
        TryReadCleanColorMetadataByte(guest,first_code);
    const bool last=full || TryKnownColorMetadataByte(guest+bytes-1,1,last_code) ||
        TryReadCleanColorMetadataByte(guest+bytes-1,last_code);
    if(full)first_code=last_code=full_code;
    return {{"valid",true},{"address",address},{"bytes",bytes},{"tick",m_scheduler.CurrentTick()},
        {"owner",owner},{"backing",stamp.backing},{"mapping",stamp.virtual_mapping},
        {"writer",writer},{"first_writer",first_writer},{"last_writer",last_writer},
        {"exact_writer",writer && HasExactProducerWriter(address,bytes,writer)},
        {"exact_first",first_writer && HasExactProducerWriter(address,1,first_writer)},
        {"exact_last",last_writer && HasExactProducerWriter(address+bytes-1,1,last_writer)},
        {"dirty",HasGpuDirtyBytes(address,bytes)},{"cpu_dirty",IsRegionCpuModified(address,bytes)},
        {"pending",HasPendingBackingPublication(address,bytes)},
        {"priority",m_scheduler.HasOutstandingPriorityOperations()},
        {"image_overlap",m_texture_cache.HasCachedImageOverlap(address,bytes)},
        {"full",full},{"full_code",full_code},{"legacy_full",legacy_full},{"legacy_code",legacy_code},{"first_known",first},{"first_code",first_code},
        {"last_known",last},{"last_code",last_code},
        {"different_proof",first && last && first_code!=last_code &&
            TryProveDifferentColorMetadataBytes(guest,bytes,first_code)}};
}

bool BufferCache::TryReadCompletedColorMetadataWord(uint64_t guest,uint32_t& word) {
    uint64_t address=0;
    constexpr uint64_t bytes=sizeof(uint32_t);
    if(!CanResolveGpuColorMetadata() || !m_targeted_readback ||
       !Kernel::AddressFold::FoldSpan(guest,bytes,&address) || (address&3u) ||
       !GuestRange{address,bytes}.Valid() || IsRegionCpuModified(address,bytes) ||
       !LibKernel::Memory::IsMappedRange(address,bytes) || HasPendingBackingPublication(address,bytes) ||
       m_scheduler.HasOutstandingPriorityOperations() || !IsRegionGpuModified(address,bytes))return false;
    // Same buffer-only version the legacy ReadMemory would publish; never
    // adopt an image alias, clear dirty tracking or submit a command buffer.
    const auto* id=m_page_table.Find(address>>PageTable::kPageBits);
    if(!id || !*id || IsBufferInvalid(*id))return false;
    auto& owner=m_slot_buffers[*id];
    if(!owner.IsInBounds(address,bytes) || !owner.IsCoherent())return false;
    const auto view=owner.ReadbackView();
    const auto offset=owner.Offset(address);
    if(offset>view.size() || bytes>view.size()-offset)return false;
    ExactSmallProducer::MappingStamp before{},after{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(before.backing,before.virtual_mapping) || !before.Valid())return false;
    uint32_t candidate=0;
    {
        const std::shared_lock lock(m_gpu_modified_mutex);
        const auto writer=WriterTick(address,address+bytes);
        const bool exact=m_gpu_modified_ranges.Contains(address,bytes) &&
            HasExactWriterCoverage(m_write_ticks,m_pending_writes,m_scheduler.CurrentTick(),address,address+bytes,writer);
        if(!GpuColorMetadataPolicy::CompletedWord(writer,m_scheduler.GetMasterSemaphore().KnownGpuTick(),
           m_scheduler.CurrentTick(),true,exact))return false;
        std::memcpy(&candidate,view.data()+offset,bytes);
    }
    if(IsRegionCpuModified(address,bytes) || m_scheduler.HasOutstandingPriorityOperations() ||
       HasPendingBackingPublication(address,bytes) ||
       !LibKernel::Memory::GetShaderResourceMappingStamp(after.backing,after.virtual_mapping) || after!=before)return false;
    word=candidate;
    return true;
}

bool BufferCache::TryReadCleanColorMetadataWord(uint64_t guest,uint32_t& word) {
    uint64_t address=0;
    constexpr uint64_t bytes=sizeof(uint32_t);
    if(!CanResolveGpuColorMetadata() || !Kernel::AddressFold::FoldSpan(guest,bytes,&address) ||
       (address&3u) || !GuestRange{address,bytes}.Valid())return false;
    const auto clean=[&] {
        return !HasGpuDirtyBytes(address,bytes) && !IsRegionCpuModified(address,bytes) &&
            !HasPendingBackingPublication(address,bytes) &&
            !m_scheduler.HasOutstandingPriorityOperations() && !m_texture_cache.HasCachedImageOverlap(address,bytes);
    };
    // Reject GPU-dirty words before taking mapping snapshots. A different
    // clean word in the same slice can still disprove a uniform clear.
    if(!clean() || !LibKernel::Memory::IsMappedRange(address,bytes))return false;
    ExactSmallProducer::MappingStamp before{},after{};
    uint32_t value=0;
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(before.backing,before.virtual_mapping) || !before.Valid() ||
       !LibKernel::Memory::TryReadBacking(address,&value,bytes) || !clean() ||
       !LibKernel::Memory::GetShaderResourceMappingStamp(after.backing,after.virtual_mapping) || after!=before)return false;
    word=value;
    return true;
}

bool BufferCache::TryReadCleanColorMetadataByte(uint64_t guest,uint8_t& code) {
    uint64_t address=0;
    if(!UfcColorProofEnabled() || !UfcMetadataSerialOwner() || !m_scheduler.Active() ||
       m_scheduler.Current().IsInvalid() || !Kernel::AddressFold::FoldSpan(guest,1,&address) ||
       !GuestRange{address,1}.Valid() || !LibKernel::Memory::IsMappedRange(address,1))return false;
    const auto clean=[&] {
        return !HasGpuDirtyBytes(address,1) && !HasPendingBackingPublication(address,1) &&
            !m_scheduler.HasOutstandingPriorityBackingWrite(address,1) &&
            !m_texture_cache.HasCachedImageOverlap(address,1);
    };
    ExactSmallProducer::MappingStamp stamp{},after{};
    uint8_t value=0;
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(stamp.backing,stamp.virtual_mapping) ||
       !stamp.Valid() || !clean() || !LibKernel::Memory::TryReadBacking(address,&value,1) ||
       !clean() || !LibKernel::Memory::GetShaderResourceMappingStamp(after.backing,after.virtual_mapping) ||
       after!=stamp)return false;
    code=value;return true;
}

bool BufferCache::HasExactProducerWriter(uint64_t address, uint64_t bytes, uint64_t writer) const {
    const std::shared_lock lock(m_gpu_modified_mutex);
    return m_gpu_modified_ranges.Contains(address, bytes) &&
        HasExactWriterCoverage(m_write_ticks, m_pending_writes, m_scheduler.CurrentTick(),
                               address, address + bytes, writer);
}

// This acquisition is separate from the read certificate and never
// participates in admission. Freeze actual bound inputs and output on the
// already-recorded dispatch, in the existing command buffer.
DemonsSamplerWitness::Ticket BufferCache::BeginHotSamplerWitness(uint64_t target) {
    using namespace DemonsSamplerWitness;
    if(!HotSamplerWitnessEnabled() || target!=Table || !DemonsSrtHot::Enabled() || !GuestGpu::IsGpuThread() ||
       GpuPipeline::Enabled() || GpuPipeline::BackIfCreated()!=nullptr ||
       !m_scheduler.Active() || m_scheduler.Current().IsInvalid())return {};
    return m_sampler_witness.Begin(m_scheduler.CurrentTick());
}
void BufferCache::InvalidateHotSamplerWitness(uint64_t address,uint64_t bytes,const char* reason) {
    if(!m_sampler_witness.active || !DemonsSamplerWitness::Touches(address,bytes))return;
    const auto v=m_sampler_witness.active;
    Log::WriteToConsoleAndLog(fmt::format(
        "[DS_HOT_SAMPLER_WITNESS] kind=invalidate id={} writer={} reason={} address=0x{:x} bytes={}\n",
        v.serial,v.tick,reason,address,bytes));
    m_sampler_witness.Mutate(address,bytes,reason);
}
void BufferCache::ReportHotSamplerArm(DemonsSamplerWitness::Ticket ticket,const char* reason) {
    if(m_sampler_witness.Arm(ticket,reason))Log::WriteToConsoleAndLog(fmt::format(
        "[DS_HOT_SAMPLER_WITNESS] kind=arm id={} writer={} reason={}\n",ticket.serial,ticket.tick,reason));
}
void BufferCache::CaptureHotSamplerWitness(DemonsSamplerWitness::Ticket ticket,const ExactSmallProducer::Shape& shape,
        const std::array<vk::DescriptorBufferInfo,3>& bound,const std::array<uint32_t,3>& adjustments) {
    using namespace DemonsSamplerWitness;
    const auto fail=[&](const char* why){
        Log::WriteToConsoleAndLog(fmt::format(
            "[DS_HOT_SAMPLER_WITNESS] kind=capture_refused id={} writer={} reason={}\n",
            ticket.serial,ticket.tick,why));
    };
    if(!m_sampler_witness.Same(ticket,m_scheduler.CurrentTick()) || !shape.Valid() ||
       shape.destination.address!=Table || shape.words!=Words){fail("shape_or_version");return;}
    const std::array<ExactSmallProducer::Range,3> ranges{shape.source,shape.destination,shape.params};
    std::array<uint64_t,3> offsets{};
    for(size_t i=0;i<3;++i){
        const auto& b=bound[i];const auto& range=ranges[i];
        if(!b.buffer || b.range==VK_WHOLE_SIZE || adjustments[i]>b.range ||
           range.bytes>b.range-adjustments[i] || b.offset>UINT64_MAX-adjustments[i]){fail("descriptor_range");return;}
        offsets[i]=b.offset+adjustments[i];
        if((offsets[i]&3u)||range.bytes>UINT64_MAX-offsets[i]){fail("native_offset");return;}
        bool found=false;
        for(auto* stream:{&m_stream_buffer,m_stream_buffer_cached.get()}){
            if(stream && stream->Handle()==b.buffer && i!=1 &&
               offsets[i]<=stream->Size() && range.bytes<=stream->Size()-offsets[i])found=true;
        }
        if(!found){
            const auto* id=m_page_table.Find(range.address>>PageTable::kPageBits);
            if(!id||!*id||IsBufferInvalid(*id)){fail("native_owner");return;}
            const auto& owner=m_slot_buffers[*id];
            if(owner.Handle()!=b.buffer||!owner.IsInBounds(range.address,range.bytes)||
               owner.Offset(range.address)!=offsets[i]){fail("native_binding");return;}
        }
        for(size_t j=0;j<i;++j)if(bound[j].buffer==b.buffer &&
            offsets[j]<offsets[i]+range.bytes && offsets[i]<offsets[j]+ranges[j].bytes){fail("native_alias");return;}
    }
    if(!HasExactProducerWriter(Table,shape.destination.bytes,ticket.tick) ||
       !LibKernel::Memory::GetShaderResourceMappingStamp(m_sampler_witness_mapping.backing,
            m_sampler_witness_mapping.virtual_mapping)){fail("writer_or_mapping");return;}
    constexpr uint64_t capture_bytes=CapturedWords*sizeof(uint32_t);
    auto staging=std::make_unique<Buffer>(m_graphics,m_scheduler,MemoryUsage::Download,0,
        vk::BufferUsageFlagBits::eTransferDst,capture_bytes);
    if(staging->Mapped().size()<capture_bytes){fail("staging_unmapped");return;}
    m_scheduler.EndRendering(PassEnd::Buffer);
    const auto command=m_scheduler.Current().Handle();
    vk::MemoryBarrier before{};
    before.srcAccessMask=vk::AccessFlagBits::eMemoryWrite|vk::AccessFlagBits::eHostWrite;
    before.dstAccessMask=vk::AccessFlagBits::eTransferRead;
    command.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands|vk::PipelineStageFlagBits::eHost,
        vk::PipelineStageFlagBits::eTransfer,{},1,&before,0,nullptr,0,nullptr);
    const std::array<vk::BufferCopy,3> copies{{
        {offsets[0],0,Words*4u},
        {offsets[1]+320,(Words+4)*4u,16},
        {offsets[2],Words*4u,16}}};
    for(size_t i=0;i<3;++i)command.copyBuffer(bound[i].buffer,staging->Handle(),1,&copies[i]);
    vk::MemoryBarrier after{};
    after.srcAccessMask=vk::AccessFlagBits::eTransferRead|vk::AccessFlagBits::eTransferWrite;
    after.dstAccessMask=vk::AccessFlagBits::eHostRead|vk::AccessFlagBits::eMemoryRead|vk::AccessFlagBits::eMemoryWrite;
    command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
        vk::PipelineStageFlagBits::eAllCommands|vk::PipelineStageFlagBits::eHost,{},1,&after,0,nullptr,0,nullptr);
    (void)m_sampler_witness.SetSnapshot(ticket);
    m_scheduler.DeferOperation([staging=std::move(staging),ticket,shape]() mutable {
        constexpr uint64_t bytes=DemonsSamplerWitness::CapturedWords*sizeof(uint32_t);
        staging->Invalidate(0,bytes);
        std::array<uint32_t,DemonsSamplerWitness::CapturedWords> words{};
        std::memcpy(words.data(),staging->Mapped().data(),bytes);
        Log::WriteToConsoleAndLog(fmt::format(
            "[DS_HOT_SAMPLER_WITNESS] kind=snapshot id={} writer={} source=0x{:x} dest=0x{:x} params=0x{:x}\n",
            ticket.serial,ticket.tick,shape.source.address,shape.destination.address,shape.params.address));
        for(size_t i=0;i<words.size();i+=16){
            std::string raw;
            for(size_t j=i;j<std::min(i+16,words.size());++j)
                raw+=fmt::format("{}{:08x}",j==i?"":",",words[j]);
            Log::WriteToConsoleAndLog(fmt::format(
                "[DS_HOT_SAMPLER_WITNESS] kind=data id={} writer={} offset={} words={}\n",
                ticket.serial,ticket.tick,i,raw));
        }
    });
}
void BufferCache::NoteHotSamplerRead(uint64_t address,const char* refusal,const ProducerSamplerDomain::Samplers& raw){
    if(!HotSamplerWitnessEnabled())return;
    using namespace DemonsSamplerWitness;
    if(!GuestGpu::IsGpuThread() || GpuPipeline::Enabled() || GpuPipeline::BackIfCreated()!=nullptr)return;
    if(address!=Address || Common::PerfStats::CurrentTraceShader()!=Reader ||
       Common::PerfStats::CurrentPm4Opcode()!=0x15u || !DemonsSrtHot::Enabled())return;
    const auto writer=WriterTick(Address,Address+16);
    const auto current=m_scheduler.CurrentTick();
    ExactSmallProducer::MappingStamp mapping{};
    const bool exact=m_sampler_witness.snapshot &&
        LibKernel::Memory::GetShaderResourceMappingStamp(mapping.backing,mapping.virtual_mapping) &&
        mapping==m_sampler_witness_mapping && LibKernel::Memory::IsMappedRange(Address,16) &&
        HasExactProducerWriter(Address,16,writer) &&
        !HasPendingBackingPublication(Address,16) && !IsRegionCpuModified(Address,16) &&
        !m_scheduler.HasOutstandingPriorityBackingWrite(Address,16) &&
        !m_texture_cache.HasCachedImageOverlap(Address,16);
    const auto ticket=m_sampler_witness.Observe(writer,current,exact,refusal!=nullptr);
    if(!ticket){
        if(!m_sampler_witness.observed && m_sampler_witness_missing<96){
            ++m_sampler_witness_missing;
            Log::WriteToConsoleAndLog(fmt::format(
                "[DS_HOT_SAMPLER_WITNESS] kind=missing id=0 writer={} current={} reason={} active={} snapshot={} exact={} refusal={}\n",
                writer,current,m_sampler_witness.reason,m_sampler_witness.active.serial,
                m_sampler_witness.snapshot,exact,refusal?refusal:"none"));
        }
        return;
    }
    std::string value="missing";
    if(raw.size()==1)value=fmt::format("{:08x},{:08x},{:08x},{:08x}",
        raw[0][0],raw[0][1],raw[0][2],raw[0][3]);
    Log::WriteToConsoleAndLog(fmt::format(
        "[DS_HOT_SAMPLER_WITNESS] kind=read id={} writer={} current={} exact=true refused={} reason={} raw={}\n",
        ticket.serial,ticket.tick,current,refusal!=nullptr,refusal?refusal:"none",value));
}
void BufferCache::NoteHotSamplerPublication(uint64_t address,const void* data,uint64_t bytes) {
    if(!m_sampler_witness.publication || !data)return;
    ExactSmallProducer::MappingStamp mapping{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(mapping.backing,mapping.virtual_mapping) ||
       !(mapping==m_sampler_witness_mapping)){
        InvalidateHotSamplerWitness(0,0,"mapping_changed");return;
    }
    DemonsSamplerWitness::Raw raw{};
    const auto ticket=m_sampler_witness.Publish(address,
        std::span(static_cast<const uint8_t*>(data),static_cast<size_t>(bytes)),raw);
    if(ticket)Log::WriteToConsoleAndLog(fmt::format(
        "[DS_HOT_SAMPLER_WITNESS] kind=publication id={} writer={} raw={:08x},{:08x},{:08x},{:08x}\n",
        ticket.serial,ticket.tick,raw[0],raw[1],raw[2],raw[3]));
}

void BufferCache::WatchExactProducerInputs(const ExactSmallProducer::Shape& shape) {
    const bool shared=shape.words==180 && shape.destination.address==DemonsSamplerWitness::Table;
    const bool matrix=shape.words==796 && shape.destination.address==DemonsSrtHot::MatrixBegin;
    if(!shape.Valid() || (!shared && !matrix && !shape.BranchShape()) ||
       !DemonsSrtHot::Enabled() || !GuestGpu::IsGpuThread() || GpuPipeline::Enabled() ||
       GpuPipeline::BackIfCreated()!=nullptr)return;
    NativeProducerInputProof::Mapping stamp{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(stamp.backing,stamp.virt))return;
    m_native_input_proofs.Watch(shape.source.address,shape.source.bytes,stamp);
    m_native_input_proofs.Watch(shape.params.address,shape.params.bytes,stamp);
}

bool BufferCache::CopyExactProducerInput(uint64_t address,uint64_t bytes,
        const vk::DescriptorBufferInfo& bound,uint32_t adjustment,std::span<uint32_t> output) {
    if (output.size_bytes()!=bytes || output.size()>ExactSmallProducer::MaxWords || !bytes ||
        !bound.buffer || bound.range==VK_WHOLE_SIZE ||
        adjustment>bound.range || bytes>bound.range-adjustment || bound.offset>UINT64_MAX-adjustment ||
        !GuestRange{address,bytes}.Valid() || !LibKernel::Memory::IsMappedRange(address,bytes) ||
        !GuestGpu::IsGpuThread() || GpuPipeline::Enabled() || GpuPipeline::BackIfCreated()!=nullptr)
        return false;
    const auto offset=bound.offset+adjustment;
    // A stream binding is an immutable host-upload snapshot for this command,
    // not a read of guest RAM after binding.
    for (auto* stream : {&m_stream_buffer, m_stream_buffer_cached.get()}) {
        if(!stream || stream->Handle()!=bound.buffer) continue;
        const auto view=stream->Mapped();
        if(offset>view.size() || bytes>view.size()-offset) return false;
        std::memcpy(output.data(),view.data()+offset,bytes);
        return true;
    }
    // Cached native binding: use backing only when the existing page
    // tracker proves the current upload is authoritative and protected.
    const auto* id=m_page_table.Find(address>>PageTable::kPageBits);
    if(!id || !*id || IsBufferInvalid(*id))return false;
    auto& owner=m_slot_buffers[*id];
    if(owner.Handle()!=bound.buffer || !owner.IsInBounds(address,bytes) ||
       owner.Offset(address)!=offset)return false;
    // The bytes of a preceding upload, retained under the live owner and
    // mapping, are a stronger source than rereading a neighboring dirty page.
    // Never use this path for a GPU-dirty source or a competing image.
    const auto upload_eligible=[&] {
        return !m_scheduler.HasOutstandingPriorityBackingWrite(address,bytes) &&
               !HasGpuDirtyBytes(address,bytes) && !HasPendingBackingPublication(address,bytes) &&
               !m_texture_cache.HasCachedImageOverlap(address,bytes);
    };
    NativeProducerInputProof::Mapping upload_stamp{},upload_after{};
    if(m_native_input_proofs.Active() && output.size()<=NativeProducerInputProof::Table::MaxWords &&
       upload_eligible() && LibKernel::Memory::GetShaderResourceMappingStamp(upload_stamp.backing,upload_stamp.virt)) {
        std::array<uint32_t,NativeProducerInputProof::Table::MaxWords> native;
        if(m_native_input_proofs.Read(&owner,address,upload_stamp,std::span(native).first(output.size())) &&
           upload_eligible() && LibKernel::Memory::GetShaderResourceMappingStamp(upload_after.backing,upload_after.virt) &&
           upload_after==upload_stamp) {
            std::copy_n(native.begin(),output.size(),output.begin());
            static thread_local uint64_t hits=0;
            const auto n=++hits;
            if(n<=16||(n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
                "[DS_NATIVE_INPUT_PROOF] count={} address=0x{:x} bytes={} tick={}\n",
                n,address,bytes,m_scheduler.CurrentTick()));
            return true;
        }
    }
    const auto clean=[&] {
        return !m_scheduler.HasOutstandingPriorityBackingWrite(address,bytes) && !IsRegionCpuModified(address,bytes) &&
               !HasGpuDirtyBytes(address,bytes) && !HasPendingBackingPublication(address,bytes) &&
               !m_texture_cache.HasCachedImageOverlap(address,bytes);
    };
    // Exact byte coverage, rather than a page-level false conflict, proves
    // backing authority for this already-bound immutable native input.
    if(clean() && LibKernel::Memory::TryReadBacking(address,output.data(),bytes) && clean()){
        // Existing authority proof: seed only the currently watched native
        // owner, so later disjoint publications do not erase these bytes.
        if(m_native_input_proofs.Active() &&
           LibKernel::Memory::GetShaderResourceMappingStamp(upload_after.backing,upload_after.virt) &&
           upload_after==upload_stamp)
            m_native_input_proofs.Upload(&owner,address,std::span<const uint8_t>(
                reinterpret_cast<const uint8_t*>(output.data()),static_cast<size_t>(bytes)));
        return true;
    }
    // The original binding can also be an already-completed, fully GPU-owned
    // host-coherent native input. Read only its actual mapped native bytes,
    // never wait on or publish the source page. The bound VkBuffer/offset
    // was checked above. Partial ranges and mixed/unknown writers refuse.
    if (m_targeted_readback && ShaderWriteRetickEnabled() && owner.IsCoherent() &&
        !m_scheduler.HasOutstandingPriorityOperations() && IsRegionGpuModified(address,bytes) &&
        !IsRegionCpuModified(address,bytes) && !HasPendingBackingPublication(address,bytes) &&
        !m_texture_cache.HasCachedImageOverlap(address,bytes)) {
        ExactSmallProducer::MappingStamp before{},after{};
        const auto view = owner.ReadbackView();
        if (offset <= view.size() && bytes <= view.size()-offset &&
            LibKernel::Memory::GetShaderResourceMappingStamp(before.backing,before.virtual_mapping)) {
            std::array<uint32_t,ExactSmallProducer::MaxWords> native{};
            uint64_t copied_writer=0;
            {
                const std::shared_lock lock(m_gpu_modified_mutex);
                const auto writer=WriterTick(address,address+bytes);
                if (writer && writer <= m_scheduler.GetMasterSemaphore().KnownGpuTick() &&
                    m_gpu_modified_ranges.Contains(address,bytes) &&
                    HasExactWriterCoverage(m_write_ticks,m_pending_writes,m_scheduler.CurrentTick(),
                                           address,address+bytes,writer)) {
                    std::memcpy(native.data(),view.data()+offset,bytes);
                    copied_writer=writer;
                }
            }
            if (copied_writer && !m_scheduler.HasOutstandingPriorityOperations() &&
                IsRegionGpuModified(address,bytes) && HasExactProducerWriter(address,bytes,copied_writer) &&
                !IsRegionCpuModified(address,bytes) && !HasPendingBackingPublication(address,bytes) &&
                !m_texture_cache.HasCachedImageOverlap(address,bytes) &&
                LibKernel::Memory::GetShaderResourceMappingStamp(after.backing,after.virtual_mapping) &&
                before==after) {
                std::copy_n(native.begin(),output.size(),output.begin());
                return true;
            }
        }
    }
    // A preceding certified producer may itself own the source. Reconstruct
    // only if all its words have one provable value, without waiting/publishing.
    auto* record=m_exact_producer_reads.Find(address,4);
    if(!record || bytes>record->destination.bytes-(address-record->destination.address) ||
       output.size()>ExactSmallProducer::MaxWords || m_scheduler.HasOutstandingPriorityOperations() ||
       HasPendingBackingPublication(address,bytes) || IsRegionCpuModified(address,bytes) ||
       !IsRegionGpuModified(address,bytes) || m_texture_cache.HasCachedImageOverlap(address,bytes))return false;
    ExactSmallProducer::MappingStamp mapping{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(mapping.backing,mapping.virtual_mapping) ||
       !(record->mapping==mapping))return false;
    if (!HasExactProducerWriter(address, bytes, record->writer)) return false;
    std::array<uint32_t,ExactSmallProducer::MaxWords> exact{};
    for(size_t i=0;i<output.size();++i)
        if(!record->Word(address+i*4,exact[i]))return false;
    ExactSmallProducer::MappingStamp after{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(after.backing,after.virtual_mapping) ||
       !(after==mapping) || IsRegionCpuModified(address,bytes) ||
       HasPendingBackingPublication(address,bytes) || m_texture_cache.HasCachedImageOverlap(address,bytes))return false;
    std::copy_n(exact.begin(),output.size(),output.begin());
    return true;
}

bool BufferCache::ArmExactProducer(const ExactSmallProducer::Shape& shape,
        std::span<const uint32_t> source,std::span<const uint32_t> params,
        ExactSmallProducer::MappingStamp mapping,const vk::DescriptorBufferInfo& bound,
        uint32_t adjustment,const ExactSmallProducer::SourceAvailability& availability,
        bool canonical_period796) {
    const auto address=shape.destination.address,bytes=shape.destination.bytes;
    if(!shape.Valid() || !mapping.Valid() || !GuestGpu::IsGpuThread() ||
       GpuPipeline::Enabled() || GpuPipeline::BackIfCreated()!=nullptr ||
       !m_targeted_readback || !ShaderWriteRetickEnabled() || !m_scheduler.Active() ||
       m_scheduler.Current().IsInvalid() || !bound.buffer || bound.range==VK_WHOLE_SIZE ||
       adjustment>bound.range || bytes>bound.range-adjustment || bound.offset>UINT64_MAX-adjustment ||
       !LibKernel::Memory::IsMappedRange(address,bytes) || HasPendingBackingPublication(address,bytes) ||
       IsRegionCpuModified(address,bytes) || !IsRegionGpuModified(address,bytes) ||
       m_texture_cache.HasCachedImageOverlap(address,bytes)) return false;
    const auto* id=m_page_table.Find(address>>PageTable::kPageBits);
    if(!id || !*id || IsBufferInvalid(*id))return false;
    auto& owner=m_slot_buffers[*id];
    const auto tick=m_scheduler.CurrentTick();
    if(owner.Handle()!=bound.buffer || !owner.IsInBounds(address,bytes) ||
       owner.Offset(address)!=bound.offset+adjustment)return false;
    if (!HasExactProducerWriter(address, bytes, tick)) return false;
    ExactSmallProducer::MappingStamp current{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(current.backing,current.virtual_mapping) ||
       !(current==mapping))return false;
    return m_exact_producer_reads.Arm(shape,source,params,mapping,tick,UnregisterEpoch(),availability,
                                      canonical_period796);
}

// Exact read-only SRT view: the full canonical producer is an identity.
// Reuse the captured bound input, not an allocated copy of its output.
// No scheduler operation, guest backing write, page unprotect or dirty-range
// change is permitted here. The original writer/ownership checks are done
// once for the whole table and rechecked if the image ownership epoch moves.
const uint8_t* BufferCache::ExactProducerMirrorBytes(uint64_t address,uint64_t bytes,
        ExactSmallProducer::MappingStamp* result_stamp) {
    if(!bytes || bytes>ExactProducerMirror::MatrixBytes || ((address|bytes)&3u) ||
       !m_exact_producer_reads.Active() ||
       !DemonsSrtHot::Enabled() || !GuestGpu::IsGpuThread() || GpuPipeline::Enabled() ||
       GpuPipeline::BackIfCreated()!=nullptr || !m_scheduler.Active() ||
       m_scheduler.Current().IsInvalid() || m_exact_mirror_bda_open)return nullptr;
    auto* record=m_exact_producer_reads.FindMirrorSpan(address,bytes);
    if(!record)return nullptr;
    // Empty queues need only atomic loads. A disjoint asynchronous writer
    // must not force this otherwise exact SRT view back to a readback.
    const auto begin=record->destination.address,length=record->destination.bytes;
    if((m_scheduler.HasOutstandingPriorityOperations() &&
        m_scheduler.HasOutstandingPriorityBackingWrite(begin,length)) ||
       (m_has_pending_publications.load(std::memory_order_acquire) &&
        HasPendingBackingPublication(begin,length)))return nullptr;
    ExactSmallProducer::MappingStamp mapping{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(mapping.backing,mapping.virtual_mapping) ||
       !(mapping==record->mapping)) {
        record->mirror.Retire();
        return nullptr;
    }
    const auto image_epoch=m_texture_cache.ImageRegistrationEpoch();
    if(!record->mirror.Admit(true,image_epoch,[&] {
        const auto* id=m_page_table.Find(begin>>PageTable::kPageBits);
        ExactSmallProducer::MappingStamp after{};
        const bool valid=LibKernel::Memory::IsMappedRange(begin,length) &&
            !HasPendingBackingPublication(begin,length) && !IsRegionCpuModified(begin,length) &&
            IsRegionGpuModified(begin,length) && !m_texture_cache.HasCachedImageOverlap(begin,length) &&
            id && *id && !IsBufferInvalid(*id) && m_slot_buffers[*id].IsInBounds(begin,length) &&
            HasExactProducerWriter(begin,length,record->writer) &&
            LibKernel::Memory::GetShaderResourceMappingStamp(after.backing,after.virtual_mapping) &&
            after==mapping && image_epoch==m_texture_cache.ImageRegistrationEpoch() &&
            !m_scheduler.HasOutstandingPriorityBackingWrite(begin,length);
        static thread_local uint64_t validations=0;
        const auto n=++validations;
        if(n<=8||(n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
            "[DS_EXACT_MIRROR] validation={} admitted={} base=0x{:x} bytes={} writer={} reader_op=0x{:x}\n",
            n,valid,begin,length,record->writer,Common::PerfStats::CurrentPm4Opcode()));
        return valid;
    }))return nullptr;
    if(result_stamp)*result_stamp=mapping;
    return reinterpret_cast<const uint8_t*>(record->source.data())+(address-record->destination.address);
}

bool BufferCache::TryReadExactProducer(uint64_t address,void* data,uint64_t bytes,uint64_t shader,
                                       bool ordinary_matrix_run) {
    if ((!m_exact_producer_reads.Active() && shader!=DemonsSrtHot::MatrixReaderShader) ||
       !data || !shader || bytes==0 || bytes>64u ||
       ((address|bytes)&3u) || !GuestGpu::IsGpuThread() ||
       GpuPipeline::Enabled() || GpuPipeline::BackIfCreated()!=nullptr || !m_scheduler.Active() ||
       m_scheduler.Current().IsInvalid())return false;
    const auto opcode=Common::PerfStats::CurrentPm4Opcode();
    if (ordinary_matrix_run && !DemonsSrtHot::MatrixRun(shader,opcode,address,bytes)) return false;
    if(opcode==0x16u && bytes==4 && !m_exact_mirror_bda_open && DemonsSrtHot::Enabled()) {
        if(const auto* measured=m_exact_producer_reads.FindMeasured(shader,address,bytes)) {
            const auto record=*measured;
            ExactSmallProducer::MappingStamp before{},after{};
            const auto* id=m_page_table.Find(address>>PageTable::kPageBits);
            if(record.writer<=m_scheduler.CurrentTick() &&
               LibKernel::Memory::GetShaderResourceMappingStamp(before.backing,before.virtual_mapping) &&
               before.backing==record.backing && before.virtual_mapping==record.mapping &&
               id && *id && !IsBufferInvalid(*id) && m_slot_buffers[*id].IsInBounds(address,bytes) &&
               LibKernel::Memory::IsMappedRange(address,bytes) &&
               !HasPendingBackingPublication(address,bytes) &&
               !m_scheduler.HasOutstandingPriorityBackingWrite(address,bytes) &&
               !IsRegionCpuModified(address,bytes) && IsRegionGpuModified(address,bytes) &&
               !m_texture_cache.HasCachedImageOverlap(address,bytes) &&
               HasExactProducerWriter(address,bytes,record.writer) &&
               LibKernel::Memory::GetShaderResourceMappingStamp(after.backing,after.virtual_mapping) &&
               before==after) {
                std::memcpy(data,&record.value,4);
                static thread_local uint64_t hits=0;
                const auto n=++hits;
                if(n<=16 || (n&255u)==0)Log::WriteToConsoleAndLog(fmt::format(
                    "[DS_MEASURED_PRODUCER_READ] count={} shader={:016x} address=0x{:x} writer={} value={:08x}\n",
                    n,shader,address,record.writer,record.value));
                return true;
            }
        }
    }
    if(const auto* exact=ExactProducerMirrorBytes(address,bytes)) {
        std::memcpy(data,exact,bytes);
        return true;
    }
    if(!ordinary_matrix_run && bytes>16u)return false;
    const auto note_matrix_refusal=[&](const char* reason) {
        if(ordinary_matrix_run || shader!=DemonsSrtHot::MatrixReaderShader || opcode!=0x35u ||
           address!=DemonsSrtHot::MatrixHotWord || bytes!=4) return;
        static thread_local uint64_t refused=0;
        const auto n=++refused;
        if(n<=8||(n&(n-1u))==0)Log::WriteToConsoleAndLog(fmt::format(
            "[DS_MATRIX_SRT] mode=serial_fallback count={} reason={} address=0x{:x} writer={} current={}\n",
            n,reason,address,WriterTick(address,address+4),m_scheduler.CurrentTick()));
    };
    if (!m_exact_producer_reads.Active()) {note_matrix_refusal("inactive");return false;}
    const bool legacy=!ordinary_matrix_run && ExactSmallProducer::Consumer(shader) &&
        (opcode==0x2du || opcode==0x35u);
    // Scope the expensive scalar fallback to measured readers and the
    // previous admission policy. Full canonical tables use the cheap view.
    // The two 0x16 SRT scalars are not indirect dispatch arguments.
    const bool hot15=opcode==0x15u && ExactProducerMirror::MeasuredScalar(opcode,address,bytes);
    const bool hot16=opcode==0x16u && ExactProducerMirror::MeasuredScalar(opcode,address,bytes);
    const bool generic = DemonsSrtHot::Enabled() &&
        (hot15 || hot16 || ordinary_matrix_run || ExactSmallProducer::MayReadOrdinary(opcode, bytes,
            DemonsSrtHot::WorthTryingScalarProof(shader, address)));
    if(!legacy&&!generic)return false;
    auto* record=m_exact_producer_reads.Find(address,4);
    if(!record || bytes>record->destination.bytes-(address-record->destination.address) ||
       (!generic && !ExactSmallProducer::SamplerSpan(shader,address-record->destination.address,bytes))) {
        note_matrix_refusal("no_record_or_span");return false;
    }
    // A partial/retired canonical view must not turn one page publication
    // into thousands of individually validated reads. Fall back to the old
    // authoritative publication after a small per-writer budget.
    if(record->canonical_identity && record->successful_reads>=ExactProducerMirror::ScalarBudget)return false;
    const auto refuse=[&](const char* reason) {
        note_matrix_refusal(reason);
        static thread_local uint64_t count=0;
        const auto n=++count;
        if(n<=8||(n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
            "[DS_EXACT_PRODUCER_READ] admitted=0 shader={:016x} count={} reason={}\n",shader,n,reason));
        return false;
    };
    ExactSmallProducer::MappingStamp mapping{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(mapping.backing,mapping.virtual_mapping) ||
       !(record->mapping==mapping) || !LibKernel::Memory::IsMappedRange(address,bytes))
        return refuse("mapping_or_owner_epoch");
    if(m_scheduler.HasOutstandingPriorityBackingWrite(address, bytes) || HasPendingBackingPublication(address,bytes) ||
       IsRegionCpuModified(address,bytes) || !IsRegionGpuModified(address,bytes) ||
       m_texture_cache.HasCachedImageOverlap(address,bytes))
        return refuse("ownership_or_writer");
    if (!HasExactProducerWriter(address, bytes, record->writer))
        return refuse("ownership_or_writer");
    const auto* id=m_page_table.Find(address>>PageTable::kPageBits);
    if(!id || !*id || IsBufferInvalid(*id) || !m_slot_buffers[*id].IsInBounds(address,bytes))
        return refuse("native_owner");
    std::array<uint32_t,ExactSmallProducer::MaxOrdinaryRunWords> values{};
    const bool hot_structural=generic && !ordinary_matrix_run && opcode==0x15u &&
        shader==0x3854cd9ed63e9e6bull && bytes==4 &&
        address==ExactSmallProducer::HotStructuralAddress;
    bool proven=generic ? m_exact_producer_reads.ReadRange(*record,address,std::span(values).first(bytes/4))
                        : m_exact_producer_reads.Read(*record,shader,address,std::span(values).first(bytes/4));
    if(!proven && hot_structural) {
        proven=record->HotStructuralWord(address,values[0]);
        if(proven && record->successful_reads!=UINT32_MAX)++record->successful_reads;
    }
    if(hot_structural) {
        static thread_local uint64_t attempts=0;
        const auto n=++attempts;
        if(n<=16||(n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
            "[DS_15_STRUCTURAL] count={} writer={} period={} source_known={} source={:08x} admitted={} value={:08x}\n",
            n,record->writer,record->proof.period,record->source_availability.Has(ExactSmallProducer::HotStructuralIndex),
            record->source[ExactSmallProducer::HotStructuralIndex],proven,values[0]));
    }
    if(!proven)return refuse("arithmetic");
    if(hot15 && address==ExactSmallProducer::HotBranchAddress) {
        static thread_local uint64_t hits=0;const auto n=++hits;
        if(n<=16||(n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
            "[DS_15_BRANCH_EXACT] count={} writer={} period={} source={:08x}\\n",
            n,record->writer,record->proof.period,values[0]));
    }
    std::memcpy(data,values.data(),bytes);
    if(ordinary_matrix_run && bytes>4) {
        static thread_local uint64_t runs=0;
        const auto n=++runs;
        if(n<=8||(n&(n-1u))==0)Log::WriteToConsoleAndLog(fmt::format(
            "[DS_MATRIX_SRT] mode=exact_run count={} address=0x{:x} words={} writer={}\n",
            n,address,bytes/4,record->writer));
    }
    static thread_local uint64_t count=0;
    const auto n=++count;
    if(n<=8||(n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
        "[DS_EXACT_PRODUCER_READ] admitted=1 shader={:016x} count={} offset={} bytes={} period={}\n",
        shader,n,address-record->destination.address,bytes,record->proof.period));
    return true;
}

// Validate the current native version against the captured inputs to its writer.
// This query never reads GPU output bytes, submits work, or waits on the writer.
ExactSmallProducer::ReadRecord* BufferCache::CertifiedProducerDescriptor(uint64_t address,
                                                                         const char** failure) {
    constexpr uint64_t bytes=16;
    const auto refuse = [failure](const char* reason) -> ExactSmallProducer::ReadRecord* {
        if (failure) *failure = reason;
        return nullptr;
    };
    if(!GuestGpu::IsGpuThread() || GpuPipeline::Enabled() || GpuPipeline::BackIfCreated()!=nullptr)
        return refuse("descriptor_thread");
    if(!m_scheduler.Active() || m_scheduler.Current().IsInvalid() || (address&3u))
        return refuse("descriptor_scope");
    if(!m_exact_producer_reads.Active())return refuse("descriptor_inactive");
    auto* record=m_exact_producer_reads.FindSamplerMirror(address);
    if(!record)return refuse("descriptor_no_record");
    ExactSmallProducer::MappingStamp mapping{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(mapping.backing,mapping.virtual_mapping) ||
       !(record->mapping==mapping) || !LibKernel::Memory::IsMappedRange(address,bytes))
        return refuse("descriptor_mapping");
    if(HasPendingBackingPublication(address,bytes)) return refuse("descriptor_buffer_publication");
    if(m_scheduler.HasOutstandingPriorityBackingWrite(address, bytes)) return refuse("descriptor_priority_publication");
    if(IsRegionCpuModified(address,bytes) || !IsRegionGpuModified(address,bytes) ||
       m_texture_cache.HasCachedImageOverlap(address,bytes))return refuse("descriptor_owner");
    const auto* id=m_page_table.Find(address>>PageTable::kPageBits);
    if(!id || !*id || IsBufferInvalid(*id) || !m_slot_buffers[*id].IsInBounds(address,bytes))
        return refuse("descriptor_native");
    return HasExactProducerWriter(address, bytes, record->writer) ? record : refuse("descriptor_writer");
}

const char* BufferCache::PrepareNativeDsBufferClear(uint64_t address, uint64_t root, uint64_t counts,
                                                   DemonsNativeBufferClear::Bindings& bindings) {
    using namespace DemonsNativeBufferClear;
    uint64_t folded = 0;
    if (!Kernel::AddressFold::FoldSpan(address, 16, &folded)) return "descriptor_address";
    const char* failure = nullptr;
    const auto* record = CertifiedProducerDescriptor(folded, &failure);
    if (!record) return failure;
    Descriptor expected{};
    if (!WritableCandidate(*record, folded, expected)) return "descriptor_format";
    const auto target = ScalarAddress(expected[0], expected[1]);
    const auto bytes = uint64_t{expected[2]} * 4;
    uint64_t destination_address = 0, root_address = 0, counts_address = 0;
    if (!Kernel::AddressFold::FoldSpan(target, bytes, &destination_address) ||
        !Kernel::AddressFold::FoldSpan(root, 16, &root_address) ||
        !Kernel::AddressFold::FoldSpan(counts, 8, &counts_address)) return "binding_address";
    const ExactSmallProducer::Range destination {destination_address, bytes};
    if (!ExactSmallProducer::Disjoint(destination, record->destination) ||
        !ExactSmallProducer::Disjoint(destination, {root_address, 16}) ||
        !ExactSmallProducer::Disjoint(destination, {counts_address, 8})) return "binding_alias";
    if (m_scheduler.HasOutstandingPriorityBackingWrite(destination_address, bytes)) return "destination_publication";
    if (m_scheduler.HasOutstandingPriorityBackingWrite(counts_address, 8)) return "limits_publication";
    if (!CanPreserveDeferredBuffer(destination_address, bytes) ||
        !LibKernel::Memory::IsMappedRange(destination_address, bytes) ||
        m_texture_cache.IsMeta(destination_address)) return "destination_owner";
    const auto target_id = *m_page_table.Find(destination_address >> PageTable::kPageBits);
    auto* live = PeekVertexProducerBuffer(folded, 16);
    if (!live || !live->HasDeviceAddress() || !m_slot_buffers[target_id].HasDeviceAddress())
        return "device_address";

    Limits limits;
    Buffer* count_buffer = nullptr;
    if (CanPreserveDeferredBuffer(counts_address, 8) &&
        LibKernel::Memory::IsMappedRange(counts_address, 8)) {
        count_buffer = PeekVertexProducerBuffer(counts_address, 8);
        if (count_buffer && count_buffer->HasDeviceAddress())
            limits.native = count_buffer->BufferDeviceAddress() + count_buffer->Offset(counts_address);
    }
    if (!limits.native && !LibKernel::Memory::TryReadCleanShaderResourceBacking(
                              counts, limits.backing.data(), sizeof(limits.backing))) return "limits_owner";

    // The only possible non-null destination is already resident and all of
    // its old bytes are current. Register the same range as a normal writable
    // binding before recording stores, even if the GPU later sees a null V#.
    TouchBuffer(*live);
    if (limits.native) TouchBuffer(*count_buffer);
    const auto [target_buffer, offset] = ObtainBuffer(destination_address, bytes, true, false, target_id);
    m_texture_cache.InvalidateMemoryFromGPU(destination_address, bytes);
    bindings = {live->BufferDeviceAddress() + live->Offset(folded),
                target_buffer->BufferDeviceAddress() + offset, destination_address, expected, limits};
    return nullptr;
}

// Prepare the possible Vulkan samplers from the certified writer, as the PC heap path does.
bool BufferCache::GetProducerSamplerMirror(uint64_t address, ProducerSamplerDomain::Samplers& output) {
    // A fully certified descriptor is a singleton; retain ordinary memo
    // semantics without rebuilding a candidate-domain vector for this writer.
    if(!m_sampler_witness.pending)if(const auto* exact=ExactProducerMirrorBytes(address,16)) {
        output.resize(1);
        std::memcpy(output.front().data(),exact,16);
        return true;
    }
    const char* failure=nullptr;
    auto* record = CertifiedProducerDescriptor(address,&failure);
    if(record) {
        const auto mirror=record->SamplerMirror(address);
        output.assign(mirror.begin(),mirror.end());
        if(output.empty()) failure=record->source_availability.complete?"domain":"partial_domain";
    }
    if(!record || output.empty()) {
        NoteHotSamplerRead(address,failure?failure:"unknown",output);
        const auto shader=Common::PerfStats::CurrentTraceShader();
        if(DemonsSrtHot::Enabled() && address==0x20ed7fdf0ull && shader==0xced3513fca739c65ull) {
            static thread_local uint64_t rejected=0;
            const auto n=++rejected;
            if(n<=16||(n&(n-1u))==0)Log::WriteToConsoleAndLog(fmt::format(
                "[DS_SHARED_SRT] mode=sampler_refused count={} reason={} address=0x{:x} writer={} current={}\n",
                n,failure?failure:"unknown",address,WriterTick(address,address+4),m_scheduler.CurrentTick()));
        }
        return false;
    }
    NoteHotSamplerRead(address,nullptr,output);
    static thread_local uint64_t admissions=0;
    const auto n=++admissions;
    if(n<=8||(n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
        "[DS_GPU_SAMPLER_MIRROR] shader={:016x} addr=0x{:x} candidates={} writer={} words={} count={}\n",
        Common::PerfStats::CurrentTraceShader(),address,output.size(),record->writer,
        record->destination.bytes/4,n));
    return true;
}

uint64_t BufferCache::GetProducerWritableCandidate(uint64_t address, std::array<uint32_t, 4>& expected) {
    uint64_t live_address = 0;
    if (!Kernel::AddressFold::FoldSpan(address, sizeof(expected), &live_address)) return 0;
    auto* record = CertifiedProducerDescriptor(live_address);
    if (!record) return 0;
    const auto first = uint32_t((live_address - record->destination.address) / 4);
    const auto words = uint32_t(record->destination.bytes / 4);
    ProducerSamplerDomain::Descriptor raw{};
    const auto& domain=ProducerSamplerDomain::Get(record->proof.period,first,words);
    if (!record->source_availability.CoversDomain(domain,ProducerSamplerDomain::Zero) ||
        !ProducerSamplerDomain::NullOrUnique(std::span(record->source).first(words),domain,raw)) return 0;
    if (raw[1] >> 16 != 4 || raw[2] == 0 || raw[2] >= (1u << 28) ||
        raw[3] != 0x00014004 || (raw[0] & 3u)) return 0;

    const uint64_t gpu_target = (uint64_t{raw[1] & 0xffffu} << 32) | raw[0];
    const uint64_t bytes = uint64_t{raw[2]} * 4;
    uint64_t target = 0;
    if (!Kernel::AddressFold::FoldSpan(gpu_target, bytes, &target) ||
        !ExactSmallProducer::Disjoint({target, bytes}, record->destination) ||
        !CanPreserveDeferredBuffer(gpu_target, bytes) || !LibKernel::Memory::IsMappedRange(gpu_target, bytes) ||
        m_scheduler.HasOutstandingPriorityBackingWrite(target, bytes) || m_texture_cache.IsMeta(target)) return 0;

    const auto* live = PeekVertexProducerBuffer(live_address, sizeof(expected));
    if (!live || !live->HasDeviceAddress()) return 0;
    expected = raw;
    return live->BufferDeviceAddress() + live->Offset(live_address);
}

bool BufferCache::TryReadMeasuredIndirectSrt(uint64_t address, void* data, uint64_t bytes, bool ordinary_scalar, bool completed_run, bool indirect_record) {
    const auto shader = Common::PerfStats::CurrentTraceShader();
    const auto opcode=Common::PerfStats::CurrentPm4Opcode();
    const bool indirect_instance=indirect_record && bytes==4;
    const auto target=indirect_record
        ? (!completed_run && MeasuredIndirectRead::InstanceSpan(opcode,address,bytes)
            ? MeasuredIndirectRead::IndirectInstanceTarget :
           MeasuredIndirectRead::RecordSpan(opcode,address,bytes) && !completed_run
            ? MeasuredIndirectRead::IndirectRecordTarget : UINT32_MAX)
        : completed_run
            ? (ordinary_scalar ? MeasuredIndirectRead::CompletedRunTarget(opcode,shader,address,bytes) : UINT32_MAX)
            : MeasuredIndirectRead::TargetIndex(opcode,shader,address,bytes,ordinary_scalar);
    if (!data || target==UINT32_MAX ||
        !DemonsSrtHot::Enabled() || !m_targeted_readback || !ShaderWriteRetickEnabled() ||
        !GuestGpu::IsGpuThread() || GpuPipeline::Enabled() || GpuPipeline::BackIfCreated()!=nullptr ||
        !m_scheduler.Active() || m_scheduler.Current().IsInvalid()) return false;
    const auto current=m_scheduler.CurrentTick();
    const auto* slot=m_page_table.Find(address>>PageTable::kPageBits);
    if(!slot || !*slot || IsBufferInvalid(*slot))return false;
    const auto id=*slot;
    uint64_t writer=0;
    {
        const std::shared_lock lock(m_gpu_modified_mutex);
        writer=WriterTick(address,address+bytes);
    }
    if(!writer || writer>=current ||
       ((completed_run || indirect_instance) && writer>m_scheduler.GetMasterSemaphore().KnownGpuTick()))return false;
    ExactSmallProducer::MappingStamp stamp{};
    if(!LibKernel::Memory::GetShaderResourceMappingStamp(stamp.backing,stamp.virtual_mapping) ||
       !stamp.Valid())return false;
    // Notifications and disjoint classified callbacks cannot change this word.
    // Unknown priority callbacks still cover the whole address space. Keep
    // the same owner, mapping, writer and pending-publication proofs.
    const auto verify=[&](uint32_t* word) {
        ExactSmallProducer::MappingStamp before{},after{};
        if(m_scheduler.CurrentTick()!=current || m_scheduler.HasOutstandingPriorityBackingWrite(address,bytes) ||
           HasPendingBackingPublication(address,bytes) || IsRegionCpuModified(address,bytes) ||
           !IsRegionGpuModified(address,bytes) || m_texture_cache.HasCachedImageOverlap(address,bytes) ||
           !LibKernel::Memory::IsMappedRange(address,bytes) ||
           !LibKernel::Memory::GetShaderResourceMappingStamp(before.backing,before.virtual_mapping) ||
           before!=stamp)return false;
        const auto* owner=m_page_table.Find(address>>PageTable::kPageBits);
        if(!owner || *owner!=id || IsBufferInvalid(id))return false;
        auto& buffer=m_slot_buffers[id];
        if(!buffer.IsCoherent() || !buffer.IsInBounds(address,bytes))return false;
        const auto view=buffer.ReadbackView();
        const auto offset=buffer.Offset(address);
        if(offset>view.size() || bytes>view.size()-offset)return false;
        {
            const std::shared_lock lock(m_gpu_modified_mutex);
            if(!m_gpu_modified_ranges.Contains(address,bytes) || WriterTick(address,address+bytes)!=writer ||
               !HasExactWriterCoverage(m_write_ticks,m_pending_writes,current,address,address+bytes,writer))return false;
            if(word) {
                if(writer>m_scheduler.GetMasterSemaphore().KnownGpuTick())return false;
                std::memcpy(word,view.data()+offset,bytes);
            }
        }
        return !m_scheduler.HasOutstandingPriorityBackingWrite(address,bytes) && !HasPendingBackingPublication(address,bytes) &&
            LibKernel::Memory::GetShaderResourceMappingStamp(after.backing,after.virtual_mapping) && after==stamp;
    };
    // A batch can replace only consecutive ordinary loads of one exact,
    // completed writer. Reuse the full mapping/owner/version verification.
    if (completed_run) {
        std::array<uint32_t,16> words{};
        const bool accepted=MeasuredIndirectRead::CompletedRun(writer,
            m_scheduler.GetMasterSemaphore().KnownGpuTick(),current,
            std::span<uint32_t>(words).first(bytes/4),
            [&](uint32_t* out){return verify(out);});
        struct RunCounts {uint64_t attempts=0,hits=0,words=0;};
        static thread_local std::array<RunCounts,MeasuredIndirectRead::TargetCount> run_counts{};
        auto& count=run_counts[target];
        const auto n=++count.attempts;
        if(accepted){++count.hits;count.words+=bytes/4;std::memcpy(data,words.data(),bytes);}
        if(n<=8 || (n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
            "[DS_16_COMPLETED_RUN] attempts={} hits={} words={} shader={:016x} address=0x{:x} writer={} current={}\n",
            n,count.hits,count.words,shader,address,writer,current));
        return accepted;
    }
    std::array<uint32_t,5> values{};
    uint64_t wait_ns=0;
    const auto wait=[&](uint64_t tick){
        const Common::PerfStats::ScopedWaitSite site(indirect_record
            ? Common::PerfStats::Wait::SemReadFault : Common::PerfStats::Wait::SemDownload);
        const auto begin=std::chrono::steady_clock::now();
        m_scheduler.Wait(tick);
        wait_ns=static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now()-begin).count());
    };
    const auto known=m_scheduler.GetMasterSemaphore().KnownGpuTick();
    const bool accepted=indirect_record && !indirect_instance
        ? MeasuredIndirectRead::ClosedRecord(writer,known,current,std::span<uint32_t,5>(values),
            [&]{return verify(nullptr);},wait,[&](uint32_t* words){return verify(words);})
        : MeasuredIndirectRead::ClosedWord(writer,known,current,values[0],
            [&]{return verify(nullptr);},wait,[&](uint32_t& word){return verify(&word);});
    // Keep residual wait visible; a native read is not automatically free.
    struct Counts { uint64_t attempts=0,hits=0,total_wait_ns=0; };
    static thread_local std::array<Counts,MeasuredIndirectRead::TargetCount+2> counts{};
    auto& [attempts,hits,total_wait_ns]=counts[target];
    const auto n=++attempts;
    hits+=accepted;total_wait_ns+=wait_ns;
    if(n<=8 || (n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
        "[DS_{}_CLOSED_READ] attempts={} hits={} wait_ns={} shader={:016x} address=0x{:x} writer={} current={}\n",
        indirect_instance?"038_INSTANCE":indirect_record?"038":opcode==0x15u?"15":"16",n,hits,total_wait_ns,shader,address,writer,current));
    if(!accepted)return false;
    if(wait_ns>=1000000 && (opcode==0x16u || indirect_record)) {
        const auto candidate=MeasuredIndirectRead::candidates.Find(address,bytes,writer);
        MeasuredIndirectRead::candidates.Watch(candidate.shader);
        if(opcode==0x16u && bytes==4)
            MeasuredProducerWords::live.Observe(shader,address,candidate.shader,candidate.address,candidate.bytes);
        static thread_local std::array<uint64_t,MeasuredIndirectRead::TargetCount+2> slow{};
        const auto event=++slow[target];
        if(event<=16 || (event&(event-1))==0)Log::WriteToConsoleAndLog(fmt::format(
            "[DS_INDIRECT_WRITER_CANDIDATE] op=0x{:x} reader={:016x} address=0x{:x} bytes={} tick={} wait_ns={} word0={:08x} candidate={:016x} begin=0x{:x} size={} evidence=bound_write_not_actual_store\n",
            opcode,shader,address,bytes,writer,wait_ns,values[0],candidate.shader,candidate.address,candidate.bytes));
    }
    std::memcpy(data,values.data(),bytes);
    return true;
}

bool BufferCache::TryReadShaderBytesBeforePagePublication(uint64_t vaddr, void* data, uint64_t size,
                                                        bool allow_wait, bool mixed_trial) {
	static const bool enabled = [] {
		const char* option = std::getenv("KYTY_DS_SRT_COMPLETED_READ");
		if (option != nullptr) return option[0] == '1' && option[1] == '\0';
		const char* ds = std::getenv("KYTY_DS_BVH_SRT_COHERENCE");
		return ds != nullptr && ds[0] == '1' && ds[1] == '\0';
	}();
	uint64_t folded = 0;
	if (!enabled || !m_targeted_readback || !ShaderWriteRetickEnabled() ||
	    !GuestGpu::IsGpuThread() || GpuPipeline::Enabled() ||
	    GpuPipeline::BackIfCreated() != nullptr || data == nullptr ||
	    size == 0 || size > 64 || !Kernel::AddressFold::FoldSpan(vaddr, size, &folded)) {
		return false;
	}
	vaddr = folded;
	constexpr uint64_t PageSize = 4096;
	const auto page = Common::AlignDown(vaddr, PageSize);
	if (size > PageSize - (vaddr - page) || !GuestRange {vaddr, size}.Valid()) return false;
	UfcPerf::NoteFastPath(UfcPerf::FastPath::SrtCompletedTry);

	// Queued or active older downloads may still publish backing. The global
	// empty-queue proof also covers image callbacks and configurations where the
	// per-range publication ledger is disabled. This method never drains them.
	if (m_scheduler.HasOutstandingPriorityOperations() ||
	    HasPendingBackingPublication(vaddr, size)) return false;

	const auto* owner = m_page_table.Find(vaddr >> PageTable::kPageBits);
	if (owner == nullptr || !*owner || IsBufferInvalid(*owner)) return false;
	auto& buffer = m_slot_buffers[*owner];
	if (!buffer.IsInBounds(vaddr, size) ||
	    !m_memory_tracker.IsRegionGpuModified(vaddr, size)) return false;
	const auto offset = buffer.Offset(vaddr);
	uint64_t invalidate_begin = offset, invalidate_end = offset + size;
	if (!buffer.IsCoherent()) {
		static const bool noncoherent = [] {
			const char* option = std::getenv("KYTY_DS_SRT_NONCOHERENT_READ");
			return option != nullptr && option[0] == '1' && option[1] == '\0';
		}();
		const auto atom = m_graphics.physical_device_properties.limits.nonCoherentAtomSize;
		if (!noncoherent || atom == 0 || atom > PageSize || (atom & (atom - 1u)) != 0) return false;
		invalidate_begin = Common::AlignDown(offset, atom);
		if (invalidate_end > UINT64_MAX - (atom - 1u)) return false;
		invalidate_end = Common::AlignUp(invalidate_end, atom);
		if (invalidate_end > buffer.Size()) return false;
	}

	std::shared_lock dirty_lock(m_gpu_modified_mutex);
	if (!m_gpu_modified_ranges.Contains(vaddr, size)) return false;
	const auto known = m_scheduler.GetMasterSemaphore().KnownGpuTick();
	const auto writer = WriterTick(vaddr, vaddr + size);
	// WriterTick includes pending shader writes and buffer migration copies.
	// Missing/pruned entries are deliberately not sufficient for this path.
	if (writer == 0) return false;
	// Invalidating noncoherent memory synchronizes every touched atom.
	// Include neighboring writers even though the scalar read returns only
	// the requested bytes. VMA isolates each noncoherent allocation by atom.
	const auto wait_tick = buffer.IsCoherent() ? writer :
	    WriterTick(buffer.CpuAddress() + invalidate_begin, buffer.CpuAddress() + invalidate_end);
	static const bool scalar_readback = [] {
		const char* value = std::getenv("KYTY_DS_SCALAR_READBACK");
		return value && std::string_view(value) == "1";
	}();
	const bool wait_for_writer = wait_tick > known;
	if (wait_for_writer) {
		static const bool wait_submitted = [] {
			const char* option = std::getenv("KYTY_DS_SRT_WAIT_EXACT_WRITER");
			return option != nullptr && option[0] == '1' && option[1] == '\0';
		}();
		// The open command buffer must never be submitted by this path. Wait
		// only for an earlier writer whose command buffer has already closed.
		if (!allow_wait || (!wait_submitted && !scalar_readback) || wait_tick >= m_scheduler.CurrentTick()) return false;
	} else {
		UfcPerf::NoteFastPath(UfcPerf::FastPath::SrtCompletedWriter);
	}

	// Ordinary readback publishes all dirty bytes of the page before releasing
	// its protection. Avoid that wait only if another dirty range needs a newer
	// tick; otherwise publish normally so repeated SRT reads become clean.
	const auto required_tick = std::max(known, wait_tick);
	uint64_t page_writer = 0;
	m_gpu_modified_ranges.ForEachInRange(page, PageSize, [&](uint64_t begin, uint64_t end) {
		if (page_writer <= required_tick) page_writer = std::max(page_writer, WriterTick(begin, end));
	});
	// Do not leave a fully ready page dirty: publish it normally, avoiding
	// repeated SRT memo refusals seen with the broader #811 shortcut.
	if (!DemonsMixedPixel::MayReadCompletedPage(allow_wait, mixed_trial, page_writer, required_tick)) return false;
	if (page_writer > required_tick) UfcPerf::NoteFastPath(UfcPerf::FastPath::SrtCompletedPageWait);

	const auto view = buffer.ReadbackView();
	if (offset > view.size() || size > view.size() - offset) return false;
	if (wait_for_writer) {
		// Ownership cannot change on this serial GPU thread during the wait.
		// The submission thread advances only the already closed command buffer.
		dirty_lock.unlock();
		const auto site = Common::PerfStats::CurrentWaitSite();
		const Common::PerfStats::ScopedWaitSite wait_site(
		    site == Common::PerfStats::Wait::SemOther ? Common::PerfStats::Wait::SemDownload : site);
		m_scheduler.Wait(wait_tick);
		UfcPerf::NoteFastPath(UfcPerf::FastPath::SrtExactWriterWait);
	}
	// Submit ends with the targeted-readback host barrier. Once all writers
	// in the affected atoms are complete, invalidate just those atoms.
	if (!buffer.IsCoherent()) buffer.InvalidateReadback(invalidate_begin, invalidate_end - invalidate_begin);
	// Keep every dirty interval, pending writer and protected page unchanged:
	// a later guest read/write fault still performs the full publication.
	std::memcpy(data, view.data() + offset, static_cast<size_t>(size));
	UfcPerf::NoteFastPath(UfcPerf::FastPath::SrtCompletedRead);
	UfcPerf::NoteFastPath(UfcPerf::FastPath::SrtCompletedBytes, size);
	return true;
}

std::shared_ptr<const NativeSrtSnapshot> BufferCache::CaptureNativeShaderTable(uint64_t vaddr,
                                                                             uint64_t size) {
	uint64_t address = 0;
	if (!m_targeted_readback || !ShaderWriteRetickEnabled() || !GuestGpu::IsGpuThread() ||
	    GpuPipeline::Enabled() || GpuPipeline::BackIfCreated() != nullptr || !m_scheduler.Active() ||
	    m_scheduler.Current().IsInvalid() || size == 0 || size > 64 || ((vaddr | size) & 3u) != 0 ||
	    !Kernel::AddressFold::FoldSpan(vaddr, size, &address) || !GuestRange{address, size}.Valid() ||
	    m_scheduler.HasOutstandingPriorityOperations() ||
	    !m_memory_tracker.IsRegionGpuModified(address, size)) return {};
	const auto* id = m_page_table.Find(address >> PageTable::kPageBits);
	if (!id || !*id || IsBufferInvalid(*id)) return {};
	auto& source = m_slot_buffers[*id];
	// Match the bytes the serial reader would get from BufferCache. Ambiguous
	// image owners, partial ownership and an earlier writer keep the old path.
	if (!source.IsInBounds(address, size) || !m_gpu_modified_ranges.Contains(address, size) ||
	    WriterTick(address, address + size) != m_scheduler.CurrentTick() ||
	    m_texture_cache.HasCachedImageOverlap(address, size)) return {};

	// The draw can submit another command buffer before binding. Keep the slot
	// pinned by the snapshot and by completion callbacks for the copy and uses.
	constexpr size_t SlotCount = 8192;
	const auto stride = Common::AlignUp(uint64_t{64}, m_graphics.StorageMinAlignment());
	if (!m_native_srt_buffer) {
		m_native_srt_buffer = std::make_shared<Buffer>(m_graphics, m_scheduler, MemoryUsage::DeviceLocal,
		    0, vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferDst,
		    SlotCount * stride);
		m_native_srt_slots.resize(SlotCount);
	}
	for (size_t probe = 0; probe < 8; ++probe) {
		const auto index = m_next_native_srt_slot++ % SlotCount;
		auto& slot = m_native_srt_slots[index];
		if (!slot.expired()) continue;
		auto snapshot = std::make_shared<NativeSrtSnapshot>(
		    NativeSrtSnapshot{m_native_srt_buffer, index * stride, size});
		slot = snapshot;
		snapshot->buffer->CopyFrom(m_scheduler.Current(), source, source.Offset(address), snapshot->offset, size,
		    vk::AccessFlagBits::eMemoryWrite | vk::AccessFlagBits::eHostWrite,
		    vk::AccessFlagBits::eMemoryRead, vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite,
		    vk::AccessFlagBits::eShaderRead);
		m_scheduler.DeferOperation([snapshot] {});
		UfcPerf::NoteFastPath(UfcPerf::FastPath::NativeSrtSnapshot);
		return snapshot;
	}
	return {};
}

Buffer* BufferCache::NativeSrtWordSource(uint64_t guest,uint64_t& address) {
    if(!m_targeted_readback || !ShaderWriteRetickEnabled() || !GuestGpu::IsGpuThread() ||
        GpuPipeline::Enabled() || GpuPipeline::BackIfCreated()!=nullptr || !m_scheduler.Active() ||
        m_scheduler.Current().IsInvalid() || (guest&3u) ||
        !Kernel::AddressFold::FoldSpan(guest,4,&address) || !GuestRange{address,4}.Valid())return nullptr;
    // The normal SRT reader/memo can use the complete exact view. Do not
    // allocate a native snapshot or terminate a render pass for these words.
    if(ExactProducerMirrorBytes(address,4) ||
        m_scheduler.HasOutstandingPriorityBackingWrite(address,4) || HasPendingBackingPublication(address,4) ||
        !m_memory_tracker.IsRegionGpuModified(address,4) || IsRegionCpuModified(address,4))return nullptr;
    const auto* id=m_page_table.Find(address>>PageTable::kPageBits);
    if(!id||!*id||IsBufferInvalid(*id))return nullptr;
    auto& source=m_slot_buffers[*id];
    const auto shader=Common::PerfStats::CurrentTraceShader();
    const auto writer=WriterTick(address,address+4),current=m_scheduler.CurrentTick();
    const bool measured=DemonsSrtHot::Enabled() && MeasuredIndirectRead::NativeLeafConsumer(
        Common::PerfStats::CurrentPm4Opcode(),shader);
    const bool ordered=measured ? MeasuredIndirectRead::NativeLeafWriter(measured,writer,current,
        writer!=0 && writer<=current && HasExactProducerWriter(address,4,writer)) :
        DemonsMixedPixel::OrderedWriter(shader,writer,current) ||
        DemonsMixedPixel::OrderedObservedNativeWord(
            DemonsSrtHot::Enabled() && shader!=DemonsSrtHot::Consumers[0] &&
            (DemonsSrtHot::HotMatrixSnapshotConsumer(shader,Common::PerfStats::CurrentPm4Opcode()) ||
             DemonsSrtHot::ObservedSlowScalar(shader) || DemonsSrtHot::slow_srt_pages.Contains(address)),writer,current);
    if(!source.IsInBounds(address,4)||!m_gpu_modified_ranges.Contains(address,4)||
       !ordered||m_texture_cache.HasCachedImageOverlap(address,4))return nullptr;
    return &source;
}
bool BufferCache::CanPreserveDeferredBuffer(uint64_t guest,uint64_t size) {
    uint64_t address=0;
    if(!GuestGpu::IsGpuThread()||GpuPipeline::Enabled()||GpuPipeline::BackIfCreated()!=nullptr||
       !Kernel::AddressFold::FoldSpan(guest,size,&address)||!GuestRange{address,size}.Valid()||
       HasPendingBackingPublication(address,size)||IsRegionCpuModified(address,size)||
       m_texture_cache.HasCachedImageOverlap(address,size))return false;
    const auto* id=m_page_table.Find(address>>PageTable::kPageBits);
    return id&&*id&&!IsBufferInvalid(*id)&&m_slot_buffers[*id].IsInBounds(address,size);
}
bool BufferCache::CanCaptureNativeShaderWord(uint64_t guest) {
    uint64_t address=0;return NativeSrtWordSource(guest,address)!=nullptr;
}
bool BufferCache::CanCaptureCurrentMatrixLeaf(uint64_t guest) {
    uint64_t address=0;
    const auto shader=Common::PerfStats::CurrentTraceShader();
    const auto opcode=Common::PerfStats::CurrentPm4Opcode();
    if(!DemonsSrtHot::Enabled() || !NativeSrtWordSource(guest,address) ||
       !DemonsSrtHot::SharedMatrixLeaf(shader,opcode,address))return false;
    const auto tick=m_scheduler.CurrentTick();
    const auto writer=WriterTick(address,address+4);
    // Native bytes need no CPU arithmetic certificate. The SSA leaf gate
    // still excludes every host operand; exact current writer coverage is required.
    if(DemonsSrtHot::HotMatrixSnapshotConsumer(shader,opcode) &&
       writer && writer<=tick && HasExactProducerWriter(address,4,writer))return true;
    // Preserve the #946 open-writer witness even if its CPU input refused.
    if(DemonsSrtHot::MatrixCurrentProducer(shader,opcode,address,writer,tick) &&
        HasExactProducerWriter(address,4,tick))return true;
    // For other consumers, require the actual certified producer record,
    // its live mapping, and exact current byte ownership. The materializer
    // still admits only GPU-only leaves proved by the SSA walk.
    const auto* record=m_exact_producer_reads.Find(address,4);
    if(!record || !writer || writer>tick || record->writer!=writer ||
       record->destination.address!=DemonsSrtHot::MatrixBegin ||
       record->destination.bytes!=DemonsSrtHot::MatrixBytes)return false;
    ExactSmallProducer::MappingStamp mapping{};
    return LibKernel::Memory::GetShaderResourceMappingStamp(mapping.backing,mapping.virtual_mapping) &&
        record->mapping==mapping && HasExactProducerWriter(address,4,writer);
}
std::shared_ptr<const NativeSrtSnapshot> BufferCache::CaptureNativeShaderWords(
        std::span<const uint32_t> flat,std::span<const NativeSrtWord> words) {
    using namespace DemonsMixedSrt;
    if(flat.empty()||flat.size()>MaxFlatWords||words.empty()||words.size()>MaxWords)return {};
    std::array<Word<Buffer>,MaxWords> copies{};
    for(size_t i=0;i<words.size();++i){
        const auto& w=words[i];uint64_t address=0;
        auto* source=NativeSrtWordSource(w.address,address);
        if(!source)return {};
        copies[i]={source,source->Offset(address),w.slot};
    }
    Plan<Buffer> plan;
    if(!Build<Buffer>(std::span<const Word<Buffer>>(copies.data(),words.size()),flat.size(),plan))return {};
    // No command has been recorded before all sources and destinations pass.
    constexpr size_t Slots=1024;
    const auto stride=Common::AlignUp(uint64_t{MaxFlatWords*sizeof(uint32_t)},m_graphics.StorageMinAlignment());
    if(!m_native_srt_mixed_buffer){
        m_native_srt_mixed_buffer=std::make_shared<Buffer>(m_graphics,m_scheduler,MemoryUsage::DeviceLocal,
            0,vk::BufferUsageFlagBits::eStorageBuffer|vk::BufferUsageFlagBits::eTransferDst,Slots*stride);
        m_native_srt_mixed_slots.resize(Slots);
    }
    for(size_t probe=0;probe<16;++probe){
        const auto index=m_next_native_srt_mixed_slot++%Slots;
        auto& slot=m_native_srt_mixed_slots[index];if(!slot.expired())continue;
        auto snapshot=std::make_shared<NativeSrtSnapshot>(NativeSrtSnapshot{
            m_native_srt_mixed_buffer,index*stride,flat.size_bytes()});
        slot=snapshot;
        auto& command=m_scheduler.Current();command.EndRendering(PassEnd::Buffer);
        auto native=command.Handle();
        // The entire destination is initialized, then patched by disjoint
        // GPU copies. A WAW barrier orders the update before the copies.
        // Source ranges can overlap each other but never the snapshot.
        std::array<vk::BufferMemoryBarrier,MaxWords+1> barriers{};
        std::array<vk::BufferCopy,MaxWords> regions{};
        for(size_t i=0;i<plan.count;++i){
            const auto& r=plan.ranges[i];
            auto& barrier=barriers[i];
            barrier.srcAccessMask=vk::AccessFlagBits::eMemoryWrite|vk::AccessFlagBits::eHostWrite;
            barrier.dstAccessMask=vk::AccessFlagBits::eTransferRead;
            barrier.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            barrier.buffer=r.source->Handle();barrier.offset=r.offset;barrier.size=4ull*r.words;
            regions[i]=vk::BufferCopy{r.offset,snapshot->offset+4ull*r.slot,4ull*r.words};
        }
        auto& destination=barriers[plan.count];
        destination.srcAccessMask=vk::AccessFlagBits::eMemoryRead|vk::AccessFlagBits::eMemoryWrite;
        destination.dstAccessMask=vk::AccessFlagBits::eTransferWrite;
        destination.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;destination.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        destination.buffer=snapshot->buffer->Handle();destination.offset=snapshot->offset;destination.size=snapshot->bytes;
        native.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands|vk::PipelineStageFlagBits::eHost,
            vk::PipelineStageFlagBits::eTransfer,vk::DependencyFlagBits::eByRegion,0,nullptr,
            static_cast<uint32_t>(plan.count+1),barriers.data(),0,nullptr);
        native.updateBuffer(snapshot->buffer->Handle(),snapshot->offset,snapshot->bytes,flat.data());
        destination.srcAccessMask=vk::AccessFlagBits::eTransferWrite;
        destination.dstAccessMask=vk::AccessFlagBits::eTransferWrite;
        native.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,vk::PipelineStageFlagBits::eTransfer,
            vk::DependencyFlagBits::eByRegion,0,nullptr,1,&destination,0,nullptr);
        for(size_t first=0;first<plan.count;){
            size_t last=first+1;
            while(last<plan.count && plan.ranges[last].source==plan.ranges[first].source)++last;
            native.copyBuffer(plan.ranges[first].source->Handle(),snapshot->buffer->Handle(),
                static_cast<uint32_t>(last-first),regions.data()+first);
            first=last;
        }
        for(size_t i=0;i<plan.count;++i){
            barriers[i].srcAccessMask=vk::AccessFlagBits::eTransferRead;
            barriers[i].dstAccessMask=vk::AccessFlagBits::eMemoryRead|vk::AccessFlagBits::eMemoryWrite;
        }
        destination.dstAccessMask=vk::AccessFlagBits::eShaderRead;
        native.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,vk::PipelineStageFlagBits::eAllCommands,
            vk::DependencyFlagBits::eByRegion,0,nullptr,
            static_cast<uint32_t>(plan.count+1),barriers.data(),0,nullptr);
        m_scheduler.DeferOperation([snapshot]{});
        UfcPerf::NoteFastPath(UfcPerf::FastPath::NativeSrtSnapshot);
        return snapshot;
    }
    return {};
}

void BufferCache::ReadMemory(uint64_t vaddr, uint64_t size, bool is_write) {
	GpuPipeline::DrainForFront(); // a readback waits for what queued record jobs write
	vaddr = Kernel::AddressFold::Fold(vaddr); // guest -> host (kernel/addressFold.h)
	if (!GuestGpu::IsGpuThread() && CommandScheduler::InDeferredOperation()) {
		EXIT("unsupported buffer readback from an asynchronous GPU completion, "
		     "addr=0x%016" PRIx64 " size=0x%016" PRIx64 "\n",
		     vaddr, size);
	}
	// Independent opt-in: allow the faulting CPU writer to wait outside PM4 too.
	// This is only a scheduling hint. The final synchronous callback below still
	// finds the current owner, downloads every dirty byte, and claims the page
	// for the CPU. Never grant write access during preflight.
	static const bool guest_write_wait = [] {
		const char* value = std::getenv("KYTY_DS_GUEST_WRITE_WAIT");
		return value && value[0] == '1' && value[1] == '\0';
	}();
	if (!GuestGpu::IsGpuThread() &&
	    (is_write ? guest_write_wait && m_targeted_readback :
	                g_guest_read_wait.load(std::memory_order_relaxed))) {
		// A newer writer in between is checked again. Bound the speculative
		// waits and keep the original download as the authoritative fallback.
		auto& gpu = m_scheduler.Context().GetGpu();
		for (int round = 0; round < 3; ++round) {
			uint64_t writer = 0;
			gpu.SendCommandSync([this, vaddr, size, is_write, &writer] {
				if (is_write) {
					if (GpuPipeline::Enabled() || GpuPipeline::BackIfCreated() != nullptr ||
					    !IsRegionRegistered(vaddr, size)) return;
					StampPendingWrites();
				}
				writer = PrepareGuestRead(vaddr, size);
			});
			if (writer == 0) {
				break;
			}
			m_scheduler.GetMasterSemaphore().Wait(writer);
		}
	}
	uint32_t reader = Common::PerfStats::kReaderOther;
	if (!GuestGpu::IsGpuThread()) {
		reader = is_write ? Common::PerfStats::kReaderGuestWrite : Common::PerfStats::kReaderGuestRead;
	} else if (const auto opcode = Common::PerfStats::CurrentPm4Opcode(); opcode != 0) {
		reader = opcode;
	}
	const auto site=Common::PerfStats::CurrentWaitSite();
	GuestWriteFaultWitness witness{};
	if(is_write && reader==Common::PerfStats::kReaderGuestWrite &&
	   site==Common::PerfStats::Wait::SemWriteFault && DemonsSrtHot::Enabled()) {
		static thread_local uint64_t count=0;
		const auto n=++count;
		if(n<=16 || (n%512)==0) {
			unsigned long long pc=0,lr=0,fp=0;
			// Register values belong to the faulting CPU thread, not PM4.
			Common::HostException::LastFaultRegisters(&pc,&lr,&fp);
			witness.sequence=Common::GuestFaultWitness::NextId();
			witness.pc=pc;witness.lr=lr;
			(void)Common::GuestFaultWitness::Capture(vaddr,witness.guest);
		} else if(m_targeted_readback && DsResetFaultHandoff::CandidateAddress(vaddr,size)) {
			// Capture the live guest instruction on the faulting thread, even
			// when the diagnostic witness is not being sampled.
			(void)Common::GuestFaultWitness::Capture(vaddr,witness.guest);
		}
	}
    // #989: the same guest reset relocates its timestamp records between
    // launches. Match its first store and live exact producer, not a fixed
    // data address. Keep the preservation and final ownership transfer.
    bool handoff_allowed=is_write && reader==Common::PerfStats::kReaderGuestWrite &&
        site==Common::PerfStats::Wait::SemWriteFault && DemonsSrtHot::Enabled() &&
        m_targeted_readback && DsResetFaultHandoff::Candidate(vaddr,size,witness.guest);
    uint64_t handoff=0;
    auto preserve=[this,vaddr,size,is_write,reader,site,witness,&handoff_allowed,&handoff] {
		const Common::PerfStats::ScopedWaitSite wait_site(site);
		if (is_write && !IsRegionRegistered(vaddr, size)) {
			return;
		}
        if(handoff_allowed && !GpuPipeline::Enabled() && GpuPipeline::BackIfCreated()==nullptr &&
           m_scheduler.Active() && !m_scheduler.Current().IsInvalid()) {
            StampPendingWrites();
            uint32_t count=0;uint64_t begin=0,length=0,writer=0;
            m_memory_tracker.ForEachDownloadRange<false>(vaddr,size,[&](uint64_t address,uint64_t bytes) noexcept {
                m_gpu_modified_ranges.ForEachInRange(address,bytes,[&](uint64_t a,uint64_t b){
                    ++count;begin=a;length=b-a;writer=WriterTick(a,b);
                });
            });
            const auto current=m_scheduler.CurrentTick();
            const auto known=m_scheduler.GetMasterSemaphore().KnownGpuTick();
            const bool exact=count==1 && HasExactProducerWriter(begin,length,writer);
            if(DsResetFaultHandoff::Admit(vaddr,size,witness.guest,count,begin,length,writer,known,current,exact) &&
               !m_scheduler.IsFree(writer)) {
                if(writer==current)m_scheduler.Flush();
                handoff=writer;
                return; // no release, no invalidation or backing publication
            }
        }
        if(is_write && m_color_metadata_fills.active)m_color_metadata_fills.Invalidate(vaddr,size);
		if(is_write && m_sampler_witness.active)InvalidateHotSamplerWitness(vaddr,size,"cpu_write");
        if(is_write && m_native_input_proofs.Active())m_native_input_proofs.InvalidateWords(vaddr,size);
        if(is_write && m_exact_producer_reads.Active())m_exact_producer_reads.Invalidate(vaddr,size);
		const UfcPerf::ScopedDownloadReader download_reader(reader);
		m_readback_reader = reader;
		auto& buffer = m_slot_buffers[FindBuffer(vaddr, size)];

		static uint32_t diff_logged = 0;
		static std::unordered_map<uint64_t, uint32_t> diff_seen;
		bool diff = false;
		if (!is_write && ReadbackDiffEnabled() && diff_logged < 3000u) {
			const auto n = diff_seen[(static_cast<uint64_t>(reader) << 48u) ^ (vaddr >> 12u)]++;
			diff = n < 4u || n % 32u == 0u;
		}
		const uint64_t diff_base = vaddr & ~uint64_t {63};
		std::array<uint8_t, 64> diff_before {};
		uint64_t diff_range_begin = 0, diff_range_end = 0, diff_page_gpu_bytes = 0;
		if (diff) {
			(void)LibKernel::Memory::TryReadSparseBacking(diff_base, diff_before.data(), diff_before.size());
			m_gpu_modified_ranges.ForEach([&](uint64_t begin, uint64_t end) {
				if (begin <= vaddr && vaddr < end) {
					diff_range_begin = begin;
					diff_range_end   = end;
				}
			});
			const uint64_t page = vaddr & ~uint64_t {4095};
			m_gpu_modified_ranges.ForEachInRange(page, 4096, [&](uint64_t begin, uint64_t end) {
				diff_page_gpu_bytes += end - begin;
			});
		}

		const bool downloaded = DownloadBufferMemory<false>(buffer, vaddr, size,witness);
		DemonsIndirectWitness::Signal(DemonsIndirectWitness::SignalKind::ReadMemory,
		    vaddr,size,true,(downloaded?1ull:0ull)|(is_write?2ull:0ull));
		if (diff) {
			std::array<uint8_t, 64> after {};
			(void)LibKernel::Memory::TryReadSparseBacking(diff_base, after.data(), after.size());
			const auto at16 = (vaddr - diff_base) & ~uint64_t {15};
			const bool changed16 = std::memcmp(diff_before.data() + at16, after.data() + at16, 16) != 0;
			const bool changed64 = diff_before != after;
			// The faulting host code of a read fault the GPU thread took itself (a pm4 reader): pc
			// and lr as module offsets. Registers only, never dereferenced (a stale frame pointer
			// would fault in here).
			std::string where;
#if !defined(_WIN32)
			if (GuestGpu::IsGpuThread() && reader != Common::PerfStats::kReaderGuestRead &&
			    reader != Common::PerfStats::kReaderGuestWrite) {
				unsigned long long pc = 0, lr = 0, fp = 0;
				Common::HostException::LastFaultRegisters(&pc, &lr, &fp);
				for (const auto frame: {pc, lr}) {
					Dl_info info {};
					if (frame != 0 && dladdr(reinterpret_cast<const void*>(frame), &info) != 0 &&
					    info.dli_fbase != nullptr) {
						where += fmt::format(" +0x{:x}", frame - reinterpret_cast<uint64_t>(info.dli_fbase));
					} else {
						where += fmt::format(" 0x{:x}", frame);
					}
				}
			}
#endif
			Common::PerfStats::EmitLine(fmt::format(
			    "[perf-trace] rbdiff reader=0x{:x} addr=0x{:x} downloaded={} in_range={} range=0x{:x}+0x{:x} "
			    "page_gpu_bytes={} changed16={} changed64={} at{}",
			    reader, vaddr, downloaded ? 1 : 0, diff_range_end != 0 ? 1 : 0, diff_range_begin,
			    diff_range_end - diff_range_begin, diff_page_gpu_bytes, changed16 ? 1 : 0, changed64 ? 1 : 0,
			    where));
			diff_logged++;
		}
		if (downloaded) {
			// A write releases the same range below, in the same critical section as its CPU
			// claim: releasing it here as well would be a second lock acquisition on it, which is
			// the window this change closes.
			if (!is_write) {
				m_memory_tracker.UnmarkRegionAsGpuModified(vaddr, size);
			}
		}
		if (is_write) {
			// The guest writes these bytes, so whatever the GPU wrote is superseded -- and the
			// GPU's release and the CPU's claim have to happen under one lock. As two calls, an
			// upload on the renderer thread can re-mark a page GPU-dirty in between and
			// RegionManager then exits on "CPU dirty state conflicts with GPU dirty state". This
			// is also the path a write takes when there is nothing to download: the old code
			// marked the page CPU-dirty over the GPU's untouched claim.
			m_memory_tracker.TakeGpuPagesForCpu(vaddr, size);
		}
	};
    auto& gpu=m_scheduler.Context().GetGpu();
    gpu.SendCommandSync([&]{preserve();});
    if(handoff) {
        const auto tick=handoff;
        const auto start=std::chrono::steady_clock::now();
        m_scheduler.GetMasterSemaphore().Wait(tick);
        const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now()-start).count();
        static thread_local uint64_t count=0;
        const auto n=++count;
        if(n<=16 || (n&255u)==0)Log::WriteToConsoleAndLog(fmt::format(
            "[DS_RESET_FAULT_HANDOFF] count={} address=0x{:x} writer={} outside_pm4_wait_ns={} preserve=1\\n",
            n,vaddr,tick,ns));
        handoff_allowed=false;handoff=0;
        // Re-evaluate every dirty byte and current owner after PM4 was free.
        // If another producer intervened, the existing synchronous path wins.
        gpu.SendCommandSync([&]{preserve();});
    }
}

// Port of the PC renderer's DMA-prefault path (GT7 light-probe fix).
// The guest page-table lookup in a shader cannot fault in CPU-backed pages
// itself. Make them GPU-resident before a shader using DMA runs.
uint32_t BufferCache::MakeResident(uint64_t vaddr, uint64_t size) {
	vaddr = Kernel::AddressFold::Fold(vaddr);
	if (size == 0 || vaddr > UINT64_MAX - size || !GuestRange {vaddr, size}.Valid()) return 0;
	const auto first = Common::AlignDown(vaddr, CACHING_PAGESIZE);
	const auto last = Common::AlignDown(vaddr + size - 1u, CACHING_PAGESIZE);
	uint32_t added = 0;
	for (uint64_t page = first;; page += CACHING_PAGESIZE) {
		if (GuestRange {page, CACHING_PAGESIZE}.Valid() &&
		    Libs::LibKernel::Memory::IsMappedRange(page, CACHING_PAGESIZE)) {
			const auto* id = m_page_table.Find(page >> PageTable::kPageBits);
			if (id != nullptr && *id) {
				TouchBuffer(m_slot_buffers[*id]);
			} else {
				(void)ObtainBuffer(page, CACHING_PAGESIZE, false, false);
				++added;
			}
		}
		if (page == last) break;
	}
	return added;
}

Buffer* BufferCache::PeekVertexProducerBuffer(uint64_t address,uint64_t size){
    address=Kernel::AddressFold::Fold(address);
    if(!GuestRange{address,size}.Valid())return nullptr;
    const auto* owner=m_page_table.Find(address >> PageTable::kPageBits);
    if(!owner||!*owner)return nullptr;
    auto& b=m_slot_buffers[*owner];
    return b.IsInBounds(address,size)?&b:nullptr;
}

BufferId BufferCache::FindBuffer(uint64_t vaddr, uint64_t size) {
	vaddr = Kernel::AddressFold::Fold(vaddr); // guest -> host (kernel/addressFold.h)
	if (vaddr == 0) {
		return NULL_BUFFER_ID;
	}
	if (!GuestRange {vaddr, size}.Valid()) {
		EXIT("BufferCache: invalid buffer discovery request\n");
	}
	const auto* owner = m_page_table.Find(vaddr >> PageTable::kPageBits);
	if (owner != nullptr && *owner) {
		auto& buffer = m_slot_buffers[*owner];
		if (buffer.IsInBounds(vaddr, size)) {
			return *owner;
		}
	}
	return CreateBuffer(vaddr, size);
}

BufferCache::OverlapResult BufferCache::ResolveOverlaps(uint64_t vaddr, uint64_t size) {
	static constexpr int      StreamLeapThreshold = 16;
	static constexpr uint64_t StreamLeapSize      = CACHING_PAGESIZE * 128;

	auto       begin      = vaddr;
	auto       end        = vaddr + size;
	const auto find_first = [&](uint64_t address) {
		auto first = m_buffers.lower_bound(address);
		if (first != m_buffers.begin()) {
			const auto  previous = std::prev(first);
			const auto& buffer   = m_slot_buffers[previous->second];
			if (buffer.CpuAddress() + buffer.Size() > address) {
				first = previous;
			}
		}
		return first;
	};
	auto first           = find_first(begin);
	auto last            = first;
	int  stream_score    = 0;
	bool has_stream_leap = false;
	for (; last != m_buffers.end() && last->first < end; ++last) {
		const auto& buffer        = m_slot_buffers[last->second];
		const auto  buffer_begin  = buffer.CpuAddress();
		const auto  buffer_end    = buffer_begin + buffer.Size();
		const bool  expands_left  = buffer_begin < begin;
		const bool  expands_right = buffer_end > end;
		begin                     = std::min(begin, buffer_begin);
		end                       = std::max(end, buffer_end);
		if (!has_stream_leap && (stream_score += buffer.StreamScore()) > StreamLeapThreshold) {
			has_stream_leap = true;
			// Reserve space in the incoming stream's direction of growth.
			// The old buffer extending left of the request predicts growth to the right, and vice versa.
			if (expands_left) {
				end += std::min(StreamLeapSize, (vaddr < LOWER_ADDRESS_SIZE ? LOWER_ADDRESS_SIZE
				                                       : LibKernel::Memory::kExtendedMemoryBase +
				                                             LibKernel::Memory::kExtendedMemorySize) - end);
			}
			if (expands_right) {
				const auto minimum = vaddr < LOWER_ADDRESS_SIZE
				                         ? CACHING_PAGESIZE * 2
				                         : LibKernel::Memory::kExtendedMemoryBase;
				if (begin > minimum) {
					begin -= std::min(StreamLeapSize, begin - minimum);
				}
				first = find_first(begin);
				begin = std::min(begin, first->first);
			}
		}
	}
	return {first, last, begin, end, has_stream_leap};
}

void BufferCache::JoinOverlap(BufferId new_id, BufferId overlap_id, bool accumulate_stream_score) {
	auto& new_buffer = m_slot_buffers[new_id];
	auto& overlap    = m_slot_buffers[overlap_id];
	if (accumulate_stream_score) {
		new_buffer.IncreaseStreamScore(overlap.StreamScore() + 1);
	}
	new_buffer.CopyFrom(m_scheduler.Current(), overlap, 0,
	                    overlap.CpuAddress() - new_buffer.CpuAddress(), overlap.Size());
	// The merged bytes reach the new buffer on the GPU timeline, in the open command buffer.
	MarkWritten(overlap.CpuAddress(), overlap.Size());
	DeleteBuffer(overlap_id);
}

BufferId BufferCache::CreateBuffer(uint64_t vaddr, uint64_t size) {
	EXIT_IF(m_scheduler.Current().IsInvalid());
	const auto end = Common::AlignUp(vaddr + size, CACHING_PAGESIZE);
	vaddr = Common::AlignDown(vaddr, CACHING_PAGESIZE);
	size               = end - vaddr;
	const auto overlap = ResolveOverlaps(vaddr, size);

	// Wolverine: the frame-end collector cannot prevent a large guest-buffer
	// allocation from temporarily pushing live VMA memory past Android's limit.
	// Before allocating, retire only OLD, CLEAN, NON-OVERLAPPING guest buffers.
	// GPU-written contents and every buffer we must merge into the new one stay
	// intact. DeleteBuffer defers Vulkan destruction until GPU completion.
	const uint64_t incoming = overlap.end - overlap.begin;
	if (m_budget_mode && m_scheduler.Active() && m_gc_tick >= 4 &&
	    incoming >= 32u * MiB) {
		std::string title;
		if (Loader::SystemContentParamSfoGetString("TITLE_ID", &title) &&
		    title == "PPSA03671") {
			const auto available = Common::ReadProcessMemory().available;
			const auto live = m_graphics.GetLiveDeviceMemory();
			if (GpuBudget::ShouldPreemptWolverineBufferAllocation(
			        live, incoming, m_graphics.MemoryBudget(), available)) {
				std::vector<BufferId> retire;
				uint64_t candidate_bytes = 0;
				const uint64_t target = std::min<uint64_t>(incoming, 768u * MiB);
				m_lru_cache.ForEachItemBelow(m_gc_tick - 2, [&](BufferId old_id) {
					const auto& old = m_slot_buffers[old_id];
					const auto old_begin = old.CpuAddress();
					const auto old_end = old_begin + old.Size();
					if (old.is_deleted || (old_begin < overlap.end && overlap.begin < old_end) ||
					    m_memory_tracker.IsRegionGpuModified(old_begin, old.Size()) ||
					    HasGpuDirtyBytes(old_begin, old.Size()))
						return false;
					retire.push_back(old_id);
					candidate_bytes += old.Size();
					return retire.size() >= 96 || candidate_bytes >= target;
				});
				if (!retire.empty()) {
					for (const auto old_id: retire) {
						const auto& old = m_slot_buffers[old_id];
						m_memory_tracker.UntrackMemory(old.CpuAddress(), old.Size());
						DeleteBuffer(old_id);
					}
					m_scheduler.Finish();
					const auto after = m_graphics.GetLiveDeviceMemory();
					static std::atomic_uint32_t reports {0};
					if (reports.fetch_add(1, std::memory_order_relaxed) < 64) {
						LOGF("[WOL_BUFFER_PREALLOC] requested=%" PRIu64
						     "MiB retired=%zu old_clean=%" PRIu64
						     "MiB live_before=%" PRIu64 "MiB live_after=%" PRIu64 "MiB\\n",
						     incoming / MiB, retire.size(), candidate_bytes / MiB,
						     live / MiB, after / MiB);
					}
				}
			}
		}
	}


	// Wolverine: growing a clean guest buffer by even one page normally allocates
	// the entire replacement *before* retiring its old Vulkan allocation.
	// For a GiB-sized SSBO this transiently doubles residency and can make
	// Vulkan return OOM despite all bytes still being available in guest RAM.
	// Under actual budget pressure, replace that clean overlap in two phases:
	// drain older GPU readers, release the old allocation, then rebuild from
	// CPU-dirty guest pages. GPU-authored bytes MUST stay on the copy/merge path.
	if (m_budget_mode && m_scheduler.Active() && incoming >= 128u * MiB &&
	    overlap.first != overlap.last) {
		std::string title;
		if (Loader::SystemContentParamSfoGetString("TITLE_ID", &title) &&
		    title == "PPSA03671") {
			const auto available = Common::ReadProcessMemory().available;
			const auto live = m_graphics.GetLiveDeviceMemory();
			if (GpuBudget::ShouldPreemptWolverineBufferAllocation(
			        live, incoming, m_graphics.MemoryBudget(), available)) {
				std::vector<BufferId> clean_overlaps;
				uint64_t old_bytes = 0;
				bool all_clean = true;
				for (auto it = overlap.first; it != overlap.last; ++it) {
					const auto id = it->second;
					const auto& old = m_slot_buffers[id];
					if (old.is_deleted ||
					    m_memory_tracker.IsRegionGpuModified(old.CpuAddress(), old.Size()) ||
					    HasGpuDirtyBytes(old.CpuAddress(), old.Size())) {
						all_clean = false;
						break;
					}
					clean_overlaps.push_back(id);
					old_bytes += old.Size();
				}
				if (all_clean && old_bytes >= 128u * MiB) {
					// Old Vulkan allocations are retired on the GPU timeline.
					// One Finish AFTER retiring clean buffers drains deferred frees;
					// the previous pre/post double wait stalled guest GPU work.
					for (const auto old_id: clean_overlaps) {
						const auto& old = m_slot_buffers[old_id];
						// UntrackMemory explicitly makes guest pages CPU-dirty,
						// so the next native binding uploads the full requested
						// contents rather than reading uninitialized Vulkan RAM.
						m_memory_tracker.UntrackMemory(old.CpuAddress(), old.Size());
						DeleteBuffer(old_id);
					}
					m_scheduler.Finish();
					static std::atomic<uint32_t> reports {0};
					if (reports.fetch_add(1, std::memory_order_relaxed) < 32) {
						Log::WriteToConsoleAndLog(fmt::format(
						    "[WOL_CLEAN_OVERLAP_REBUILD] old={}MiB new={}MiB buffers={} "
						    "live_before={}MiB live_after={}MiB\n",
						    old_bytes / MiB, incoming / MiB, clean_overlaps.size(),
						    live / MiB, m_graphics.GetLiveDeviceMemory() / MiB));
					}
					// The old map iterators were invalidated by DeleteBuffer.
					// Rediscover the entire union, including bytes outside this
					// request that belonged to a previously cached buffer.
					return CreateBuffer(overlap.begin, overlap.end - overlap.begin);
				}
			}
		}
	}

	const auto id = m_slot_buffers.insert(
	    m_graphics, m_scheduler, MemoryUsage::DeviceLocal, overlap.begin,
	    AllFlags | vk::BufferUsageFlagBits::eShaderDeviceAddress, overlap.end - overlap.begin);
	const auto& buffer = m_slot_buffers[id];
	SetVulkanObjectNameF(m_graphics.device, buffer.Handle(),
	                     "Kyty.GameBuffer[guest=0x{:016x} size=0x{:x}]", overlap.begin,
	                     overlap.end - overlap.begin);
	for (auto it = overlap.first; it != overlap.last;) {
		const auto old_id = (it++)->second;
		JoinOverlap(id, old_id, !overlap.has_stream_leap);
	}
	Register(id);
	return id;
}

bool BufferCache::SynchronizeBuffer(Buffer& buffer, uint64_t vaddr, uint64_t size, bool is_written,
                                    bool is_texel_buffer) {
    const auto limit = Common::AlignDown(std::min<uint64_t>(
        BufferUploadPolicy::MaxWindowBytes, m_staging_buffer.Size() / 2u), TRACKER_PAGE_SIZE);
    EXIT_IF(limit == 0);
    if (size > limit) {
        static std::atomic<uint32_t> reports {0};
        if (reports.fetch_add(1, std::memory_order_relaxed) < 8)
            std::printf("Kyty bounded buffer upload: view=%" PRIu64 " window=%" PRIu64
                        " staging=%" PRIu64 "\n", size, limit, m_staging_buffer.Size());
    }
    uint64_t upload_address = vaddr;
    uint64_t remaining = size;
    while (remaining != 0) {
        const auto window_size = BufferUploadPolicy::WindowSize(
            upload_address, remaining, limit, TRACKER_PAGE_SIZE);
        EXIT_IF(window_size == 0);
        std::vector<vk::BufferCopy> copies;
        uint64_t                    total_size = 0;
        vk::Buffer                  source;
        m_memory_tracker.ForEachUploadRange(
            upload_address, window_size, is_written,
            [&](uint64_t address, uint64_t bytes) noexcept {
                copies.emplace_back(total_size, buffer.Offset(address), bytes);
                total_size += bytes;
            },
            [&]() noexcept { source = UploadCopies(buffer, copies, total_size); });
        if (source) {
            auto& command = m_scheduler.Current();
            command.EndRendering(PassEnd::Buffer);
            const auto native = command.Handle();
            vk::BufferMemoryBarrier before {};
            before.srcAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite |
                                   vk::AccessFlagBits::eTransferRead |
                                   vk::AccessFlagBits::eTransferWrite;
            before.dstAccessMask       = vk::AccessFlagBits::eTransferWrite;
            before.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            before.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            before.buffer              = buffer.Handle();
            before.offset              = 0;
            before.size                = buffer.Size();
            native.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                                   vk::PipelineStageFlagBits::eTransfer,
                                   vk::DependencyFlagBits::eByRegion, 0, nullptr, 1, &before, 0, nullptr);
            native.copyBuffer(source, buffer.Handle(), static_cast<uint32_t>(copies.size()),
                              copies.data());
            Common::PerfStats::Count(Common::PerfStats::Counter::UploadBytes, total_size);
            UploadStats::NoteSync(total_size);
            for(const auto& copy:copies)
                NoteProbeRayTransfer(buffer.CpuAddress()+copy.dstOffset,copy.size,"guest_backing_upload",buffer.CpuAddress()+copy.dstOffset);
            auto after          = before;
            after.srcAccessMask = vk::AccessFlagBits::eTransferWrite;
            after.dstAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite;
            native.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                                   vk::PipelineStageFlagBits::eAllCommands,
                                   vk::DependencyFlagBits::eByRegion, 0, nullptr, 1, &after, 0, nullptr);
        }
        upload_address += window_size;
        remaining -= window_size;
    }
    if (is_texel_buffer && !is_written) {
        if(m_native_input_proofs.Active())m_native_input_proofs.InvalidateWords(vaddr,size);
        return SynchronizeBufferFromImage(buffer, vaddr, size);
    }
    return false;
}

vk::Buffer BufferCache::UploadCopies(Buffer& buffer, std::span<vk::BufferCopy> copies,
                                     uint64_t total_size) {
	if (copies.empty()) {
		return nullptr;
	}

	const auto source = UploadMemory(m_graphics, m_scheduler, m_staging_buffer, total_size, 4,
	    vk::BufferUsageFlagBits::eTransferSrc, [&](uint8_t* mapped, uint64_t base_offset) {
		for (auto& copy: copies) {
			const auto address = buffer.CpuAddress() + copy.dstOffset;
			if (!LibKernel::Memory::CopySparseMemory(address, mapped + copy.srcOffset, copy.size)) {
				EXIT("BufferCache: failed to read sparse guest buffer memory\n");
			}
            if(m_native_input_proofs.Active())m_native_input_proofs.Upload(&buffer,address,
                std::span<const uint8_t>(mapped+copy.srcOffset,static_cast<size_t>(copy.size)));
            DemonsPrelightTrace::NoteVertexUpload(m_scheduler.CurrentTick(),address,mapped+copy.srcOffset,copy.size);
			DemonsIndirectWitness::Signal(DemonsIndirectWitness::SignalKind::Upload,address,copy.size,true,
			    m_scheduler.CurrentTick(),mapped+copy.srcOffset);
			copy.srcOffset += base_offset;
		}
	});
	return source.first->Handle();
}

namespace {

// KYTY_STREAM_PROMOTE=<n> (default 2 on Android, 0 = off elsewhere; live key stream_promote): see ObtainBuffer.
int64_t StreamPromoteThreshold() {
	static const int64_t env = [] {
		const int64_t n = StreamDefaults::PromoteThreshold(std::getenv("KYTY_STREAM_PROMOTE"), StreamDefaults::kAndroid);
		LOGF("KYTY_STREAM_PROMOTE: %s\n", n > 0 ? "on" : "off");
		return n;
	}();
	return LiveKnobs::Int("stream_promote", env);
}

} // namespace

StreamBuffer& BufferCache::SmallReadStream() {
	if (m_stream_buffer_cached != nullptr && LiveKnobs::Int("stream_cached", 1) != 0) {
		return *m_stream_buffer_cached;
	}
	return m_stream_buffer;
}

std::pair<Buffer*, uint64_t> BufferCache::ObtainBuffer(uint64_t vaddr, uint64_t size,
                                                       bool is_written, bool is_texel_buffer,
                                                       BufferId id) {
	vaddr = Kernel::AddressFold::Fold(vaddr); // guest -> host (kernel/addressFold.h)
	auto& command = m_scheduler.Current();
	if (command.IsInvalid() || !GuestRange {vaddr, size}.Valid()) {
		EXIT("BufferCache: buffer request requires a recording command buffer\n");
	}

	if (!is_written && size <= CACHING_PAGESIZE &&
	    !m_memory_tracker.IsRegionGpuModified(vaddr, size) &&
	    m_memory_tracker.IsRegionCpuModified(vaddr, size)) {
		const auto alignment = std::max<uint64_t>(
		    m_graphics.physical_device_properties.limits.minUniformBufferOffsetAlignment, 1);
		const bool stats   = UploadStats::Enabled();
		const auto start   = stats ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point {};
		auto&      stream  = SmallReadStream();
		const auto promote = StreamPromoteThreshold();
		if (promote == 0 && m_stream_promote_prev > 0) {
			for (const auto& [address, bytes]: m_stream_promoted) {
				(void)m_memory_tracker.MarkCleanPagesCpuModified(address, bytes);
			}
			m_stream_promoted.clear();
			m_stream_history.clear();
		}
		m_stream_promote_prev = promote;
		if (promote > 0) {
			// KYTY_STREAM_PROMOTE: a range whose bytes came out the same `promote` times in a row
			// takes the cached-buffer path below once, which uploads it and clears its CPU-modified
			// pages (write-protected again), so later draws bind the cached copy instead of streaming
			// it again. A CPU write faults the page back to CPU-modified and streaming resumes.
			thread_local std::vector<uint8_t> scratch;
			scratch.resize(size);
			if (!LibKernel::Memory::CopySparseMemory(vaddr, scratch.data(), size)) {
				EXIT("BufferCache: failed to read sparse guest buffer memory\n");
			}
			const uint64_t hash = XXH3_64bits(scratch.data(), static_cast<size_t>(size));
			if (m_stream_history.size() > kStreamHistoryMax) {
				m_stream_history.clear();
			}
			auto& history     = m_stream_history[vaddr ^ (size << 48u)];
			history.unchanged = history.hash == hash ? history.unchanged + 1 : 0;
			history.hash      = hash;
			// stream_backoff (KYTY_STREAM_BACKOFF, default on): a range promoted before (its pages were written again since)
			// needs twice as many unchanged copies per earlier promotion, up to 64x, so ranges that
			// share pages with data the CPU rewrites every frame stop faulting each frame.
			static const int64_t backoff_env = [] {
				// KYTY_STREAM_BACKOFF=0 opts out; on by default with KYTY_STREAM_PROMOTE.
				const char* value = std::getenv("KYTY_STREAM_BACKOFF");
				return static_cast<int64_t>(value != nullptr && std::strcmp(value, "0") == 0 ? 0 : 1);
			}();
			const uint32_t backoff  = LiveKnobs::Int("stream_backoff", backoff_env) != 0 ? std::min<uint32_t>(history.promotions, 6) : 0;
			const uint32_t required = static_cast<uint32_t>(promote) << backoff;
			if (history.unchanged >= required) {
				history.unchanged = 0;
				history.promotions++;
				if (m_stream_promoted.size() < kStreamHistoryMax * 4) {
					m_stream_promoted.emplace_back(vaddr, size);
				}
				UploadStats::NotePromotion();
			} else {
				auto [mapped, offset] = stream.Map(size, alignment, false);
				if (mapped != nullptr) {
					std::memcpy(mapped, scratch.data(), static_cast<size_t>(size));
					stream.Commit();
					if (stats) {
						UploadStats::NoteStream(vaddr, size, scratch.data(),
						                        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
						                                                  std::chrono::steady_clock::now() - start)
						                                                  .count()));
					}
					return {&stream, offset};
				}
			}
		} else {
			auto [mapped, offset] = stream.Map(size, alignment, false);
			if (mapped != nullptr) {
				if (!LibKernel::Memory::CopySparseMemory(vaddr, mapped, size)) {
					EXIT("BufferCache: failed to read sparse guest buffer memory\n");
				}
				stream.Commit();
				if (stats) {
					const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
					                    std::chrono::steady_clock::now() - start)
					                    .count();
					// Hash a cached copy, not the write-combined stream memory.
					thread_local std::vector<uint8_t> scratch;
					scratch.resize(size);
					if (LibKernel::Memory::CopySparseMemory(vaddr, scratch.data(), size)) {
						UploadStats::NoteStream(vaddr, size, scratch.data(), static_cast<uint64_t>(ns));
					}
				}
				return {&stream, offset};
			}
		}
	}

	if (IsBufferInvalid(id) || !m_slot_buffers[id].IsInBounds(vaddr, size)) {
		id = FindBuffer(vaddr, size);
	}
	auto& buffer = m_slot_buffers[id];
	TouchBuffer(buffer);
	(void)SynchronizeBuffer(buffer, vaddr, size, is_written, is_texel_buffer);
	if (is_written) {
		{
			const std::unique_lock lock(m_gpu_modified_mutex);
			if (m_gpu_modified_ranges.AddIfChanged(vaddr, size)) {
                if(UntouchedSrtRegions::Enabled())m_untouched_srt.Mark(vaddr,size);
				const auto epoch = s_dirty_gap_epoch.fetch_add(1, std::memory_order_relaxed);
				if (LocalDirtyProofEnabled()) m_local_dirty_epoch.Expand(vaddr, size, epoch);
				m_dirty_gap_epoch = epoch;
			}
			m_gpu_dirty_generation.fetch_add(1, std::memory_order_release);
		}
		if (m_walk_journal != nullptr) {
			m_walk_journal->Note(vaddr, vaddr + size);
		}
		MarkWritten(vaddr, size);
	}
	return {&buffer, buffer.Offset(vaddr)};
}

std::pair<Buffer*, uint64_t> BufferCache::ObtainBufferForImage(uint64_t vaddr, uint64_t size) {
	vaddr = Kernel::AddressFold::Fold(vaddr); // guest -> host (kernel/addressFold.h)
	if (!GuestRange {vaddr, size}.Valid()) {
		EXIT("BufferCache: invalid image source\n");
	}
	const auto* owner = m_page_table.Find(vaddr >> PageTable::kPageBits);
	if (owner != nullptr && *owner) {
		auto& buffer = m_slot_buffers[*owner];
		if (buffer.IsInBounds(vaddr, size)) {
			TouchBuffer(buffer);
			(void)SynchronizeBuffer(buffer, vaddr, size, false, false);
			return {&buffer, buffer.Offset(vaddr)};
		}
	}
	if (IsRegionGpuModified(vaddr, size)) {
		return ObtainBuffer(vaddr, size, false, false);
	}

	return UploadMemory(m_graphics, m_scheduler, m_staging_buffer, size, 16,
	    vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eStorageBuffer,
	    [&](uint8_t* mapped, uint64_t) {
		if (!Libs::LibKernel::Memory::TryReadSparseBacking(vaddr, mapped, size)) {
			EXIT("BufferCache: failed to read mapped guest image backing\n");
		}
	});
}

void BufferCache::FillBuffer(uint64_t vaddr, uint64_t size, uint32_t value, bool is_gds) {
	vaddr = Kernel::AddressFold::Fold(vaddr); // guest -> host (kernel/addressFold.h)
	if ((vaddr & 3u) != 0 || size == 0 || (size & 3u) != 0 || size > UINT64_MAX - vaddr) {
		EXIT("BufferCache: fill range must be dword aligned\n");
	}
	if (is_gds) {
		if (vaddr > m_gds_buffer.Size() || size > m_gds_buffer.Size() - vaddr) {
			EXIT("BufferCache: GDS fill range is out of bounds\n");
		}
		m_gds_buffer.Fill(vaddr, size, value);
		return;
	}
	if (vaddr == 0) {
		EXIT("BufferCache: invalid fill memory address\n");
	}
	const bool ds_capture=DemonsIndirectWitness::Matches(vaddr,size);
	if(ds_capture){
		IndirectWitnessTransfer("dma_fill","before",vaddr,0,size,value);
		DemonsIndirectWitness::Mutation(vaddr,size,"dma_fill");
	}
    if (m_color_metadata_fills.active) m_color_metadata_fills.Invalidate(vaddr,size);
	NoteProbeRayWrite(vaddr, size, "dma_fill", value);
	if(DemonsPcRenderParity::Enabled()) {
		(void)m_texture_cache.ClearMetaRange(vaddr,size,value,true,"dma_fill");
		(void)m_texture_cache.PublishGpuImagesForBufferAccess(vaddr,size);
	} else (void)m_texture_cache.ClearMeta(vaddr);
	if (!IsRegionGpuModified(vaddr, size)) {
        DemonsPrelightTrace::BufferWriter(m_scheduler.CurrentTick(),"dma_fill",vaddr,size,value,"cpu");
		// Access the guest mapping so write faults invalidate cached buffers and images.
		auto* destination = reinterpret_cast<uint32_t*>(vaddr);
		{
			const RefreshCause::CpuWriteScope tag(RefreshCause::Source::Fill);
			std::fill(destination, destination + size / sizeof(uint32_t), value);
		}
		// Raw guest writes bypass page-fault tracking when the pages are already
		// CPU-owned, so mark the range explicitly. Otherwise a later ObtainBuffer
		// can miss IsRegionCpuModified and serve a stale slot-buffer copy (e.g. a
		// 0xFFFFFFFF slot-queue reset never reaching its consumer, #1072).
		m_memory_tracker.MarkRegionAsCpuModified(vaddr, size);
		if(ds_capture)IndirectWitnessTransfer("dma_fill_cpu","after",vaddr,0,size,value);
		return;
	}

	DemonsPrelightTrace::BufferWriter(m_scheduler.CurrentTick(),"dma_fill",vaddr,size,value,"gpu");
	m_texture_cache.InvalidateMemoryFromGPU(vaddr, size);
	auto [dst, dst_offset] = ObtainBuffer(vaddr, size, true, true);
	dst->Fill(dst_offset, size, value);
    // A real recorded uniform GPU fill, not an assumed clear or stale backing.
    if (UfcColorProofEnabled() && UfcMetadataSerialOwner() &&
        value==uint32_t(static_cast<uint8_t>(value))*0x01010101u &&
        (ColorMetadataFillProof::CandidateRange(vaddr,size) ||
         m_texture_cache.IsColorMetadataRange(vaddr,size))) {
        ExactSmallProducer::MappingStamp stamp{};
        if (LibKernel::Memory::GetShaderResourceMappingStamp(stamp.backing,stamp.virtual_mapping) && stamp.Valid())
            m_color_metadata_fills.RecordFill(vaddr,size,value,m_scheduler.CurrentTick(),stamp.backing,
                stamp.virtual_mapping,reinterpret_cast<uintptr_t>(dst));
    }
	if(ds_capture)IndirectWitnessTransfer("dma_fill_gpu","after",vaddr,0,size,value);
}

void BufferCache::CopyBuffer(uint64_t dst_vaddr, uint64_t src_vaddr, uint64_t size, bool dst_gds,
                             bool src_gds) {
	const bool dst_memory = !dst_gds;
	const bool src_memory = !src_gds;
	if ((dst_memory && dst_vaddr == 0) || (src_memory && src_vaddr == 0) || size == 0 ||
	    ((dst_gds || src_gds) && ((dst_vaddr | src_vaddr | size) & 3u) != 0) ||
	    size > UINT64_MAX - dst_vaddr || size > UINT64_MAX - src_vaddr || (dst_gds && src_gds) ||
	    (dst_gds && (dst_vaddr > m_gds_buffer.Size() || size > m_gds_buffer.Size() - dst_vaddr)) ||
	    (src_gds && (src_vaddr > m_gds_buffer.Size() || size > m_gds_buffer.Size() - src_vaddr))) {
		EXIT("BufferCache: invalid copy range, src=0x%016" PRIx64 " dst=0x%016" PRIx64
		     " size=0x%016" PRIx64 " src_gds=%d dst_gds=%d\n",
		     src_vaddr, dst_vaddr, size, static_cast<int>(src_gds), static_cast<int>(dst_gds));
	}
    if (dst_memory && m_color_metadata_fills.active)
        m_color_metadata_fills.Invalidate(Kernel::AddressFold::Fold(dst_vaddr),size);
	if (dst_memory) NoteProbeRayWrite(dst_vaddr, size, src_memory ? "dma_copy" : "gds_copy", src_vaddr);
	const bool ds_capture=dst_memory&&DemonsIndirectWitness::Matches(dst_vaddr,size);
	if(ds_capture){
		IndirectWitnessTransfer(src_memory?"dma_copy":"gds_copy","before",dst_vaddr,src_memory?src_vaddr:0,size);
		DemonsIndirectWitness::Mutation(dst_vaddr,size,src_memory?"dma_copy":"gds_copy");
	}
	if(DemonsPcRenderParity::Enabled()) {
		if(src_memory)(void)m_texture_cache.PublishGpuImagesForBufferAccess(src_vaddr,size);
		if(dst_memory)(void)m_texture_cache.PublishGpuImagesForBufferAccess(dst_vaddr,size);
	}
	if (src_memory && dst_memory && !IsRegionGpuModified(dst_vaddr, size) &&
	    !IsRegionGpuModified(src_vaddr, size) && !m_texture_cache.FindImageFromRange(src_vaddr, size)) {
		{
			DemonsPrelightTrace::BufferWriter(m_scheduler.CurrentTick(),"dma_copy",dst_vaddr,size,src_vaddr,"cpu");
			const RefreshCause::CpuWriteScope tag(RefreshCause::Source::Copy);
			std::memcpy(reinterpret_cast<void*>(dst_vaddr), reinterpret_cast<const void*>(src_vaddr),
			            size);
		}
		m_memory_tracker.MarkRegionAsCpuModified(dst_vaddr, size);
		if(ds_capture)IndirectWitnessTransfer("dma_copy_cpu","after",dst_vaddr,src_vaddr,size);
		return;
	}

	auto& command = m_scheduler.Current();
	if (dst_memory) {
        DemonsPrelightTrace::BufferWriter(m_scheduler.CurrentTick(),src_memory?"dma_copy":"gds_copy",dst_vaddr,size,src_vaddr,"gpu");
		m_texture_cache.InvalidateMemoryFromGPU(dst_vaddr, size);
	}
	const auto src_id      = src_memory ? FindBuffer(src_vaddr, size) : BufferId {};
	const auto dst_id      = dst_memory ? FindBuffer(dst_vaddr, size) : BufferId {};
	auto [src, src_offset] = src_memory ? ObtainBuffer(src_vaddr, size, false, true, src_id)
	                                    : std::pair {&m_gds_buffer, src_vaddr};
	auto [dst, dst_offset] = dst_memory ? ObtainBuffer(dst_vaddr, size, true, true, dst_id)
	                                    : std::pair {&m_gds_buffer, dst_vaddr};
    // A native DMA copy can preserve a certified uniform byte producer.
    // Do not infer uniformity from the first byte, and never replace the
    // actual copy or its barriers. Both buffers have now been acquired.
    const auto folded_src=Kernel::AddressFold::Fold(src_vaddr);
    const auto folded_dst=Kernel::AddressFold::Fold(dst_vaddr);
    uint8_t copied_code=0;
    ExactSmallProducer::MappingStamp copy_stamp{},copy_after{};
    bool copy_proven=false;
    if(src_memory && dst_memory && m_color_metadata_fills.active &&
       UfcColorProofEnabled() && UfcMetadataSerialOwner() &&
       ColorMetadataFillProof::CandidateRange(folded_dst,size) &&
       ColorMetadataFillProof::Disjoint(folded_src,folded_dst,size)) {
        const auto matches=[&](uint64_t address,const Buffer* buffer,uint64_t offset) {
            const auto* owner=m_page_table.Find(address>>PageTable::kPageBits);
            return owner && *owner && !IsBufferInvalid(*owner) &&
                &m_slot_buffers[*owner]==buffer &&
                buffer->IsInBounds(address,size) && buffer->Offset(address)==offset;
        };
        copy_proven=matches(folded_src,src,src_offset) && matches(folded_dst,dst,dst_offset) &&
            LibKernel::Memory::GetShaderResourceMappingStamp(copy_stamp.backing,copy_stamp.virtual_mapping) &&
            copy_stamp.Valid() && TryKnownColorMetadataByte(folded_src,size,copied_code);
    }
	dst->CopyFrom(command, *src, src_offset, dst_offset, size);
    if(copy_proven &&
       LibKernel::Memory::GetShaderResourceMappingStamp(copy_after.backing,copy_after.virtual_mapping) &&
       copy_stamp==copy_after) {
        m_color_metadata_fills.RecordFill(folded_dst,size,uint32_t(copied_code)*0x01010101u,
            m_scheduler.CurrentTick(),copy_stamp.backing,copy_stamp.virtual_mapping,reinterpret_cast<uintptr_t>(dst));
        static thread_local uint64_t copies=0;
        const auto n=++copies;
        if(n<=8 || (n&(n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
            "[UFC6_COLOR_PROOF_COPY] count={} bytes={} code={}\n",n,size,copied_code));
    }
	if(ds_capture)IndirectWitnessTransfer(src_memory?"dma_copy_gpu":"gds_copy_gpu","after",dst_vaddr,src_memory?src_vaddr:0,size);
}

bool BufferCache::IsRegionRegistered(uint64_t vaddr, uint64_t size) {
	vaddr = Kernel::AddressFold::Fold(vaddr); // guest -> host (kernel/addressFold.h)
	if (!GuestRange {vaddr, size}.Valid()) {
		EXIT("BufferCache: invalid registered-region query\n");
	}
	// Cached buffers are ordered and non-overlapping. The last buffer beginning before the query
	// end is therefore the only possible intersection.
	const auto candidate = m_buffers.lower_bound(vaddr + size);
	if (candidate == m_buffers.begin()) {
		return false;
	}
	const auto& [address, id] = *std::prev(candidate);
	return address + m_slot_buffers[id].Size() > vaddr;
}

bool BufferCache::IsRegionGpuModified(uint64_t vaddr, uint64_t size) {
	vaddr = Kernel::AddressFold::Fold(vaddr); // guest -> host (kernel/addressFold.h)
	return m_memory_tracker.IsRegionGpuModified(vaddr, size);
}

void BufferCache::PublishWalkView(WalkReader::ViewPublisher& publisher) const {
	if (m_walk_journal == nullptr) {
		return;
	}
	// The front may publish while the record thread adds or subtracts ranges (under the lock).
	const std::shared_lock lock(m_gpu_modified_mutex);
	publisher.Publish(m_walk_journal->Generation(), [&](auto&& visit) {
		m_gpu_modified_ranges.ForEach([&](uint64_t begin, uint64_t end) { visit(begin, end); });
	});
}

bool BufferCache::HasGpuDirtyBytes(uint64_t vaddr, uint64_t size) {
	vaddr = Kernel::AddressFold::Fold(vaddr); // guest -> host (kernel/addressFold.h)
	static const bool fast = [] {
		const char* v = std::getenv("KYTY_DS_LOOKUP_FAST");
		return v && v[0] == '1' && v[1] == '\0';
	}();
	if (!fast || size == 0 || size > UINT64_MAX - vaddr) {
		const std::shared_lock lock(m_gpu_modified_mutex);
		return m_gpu_modified_ranges.Intersects(vaddr, size);
	}
	// Writers publish a unique epoch on every expansion under their exclusive lock.
	struct Gap { uint64_t begin = 0, end = 0, epoch = 0; };
	thread_local Gap gaps[64] {};
	auto& gap = gaps[((vaddr >> 16u) ^ (vaddr >> 30u)) & 63u];
	if (gap.epoch == m_dirty_gap_epoch.load(std::memory_order_acquire) && gap.begin <= vaddr && vaddr + size <= gap.end)
		return false;
	const std::shared_lock lock(m_gpu_modified_mutex);
	uint64_t begin = 0, end = 0;
	if (!m_gpu_modified_ranges.TryGetCleanGap(vaddr, size, begin, end)) return true;
	gap = {begin, end, m_dirty_gap_epoch.load(std::memory_order_relaxed)};
	return false;
}

bool BufferCache::HasPendingBackingPublication(uint64_t vaddr, uint64_t size) const {
	vaddr = Kernel::AddressFold::Fold(vaddr); // guest -> host (kernel/addressFold.h)
	if (size == 0 || vaddr > UINT64_MAX - size ||
	    !m_has_pending_publications.load(std::memory_order_acquire)) return false;
	const std::scoped_lock lock(m_pending_publication_mutex);
	const uint64_t end = vaddr + size;
	return std::ranges::any_of(m_pending_publications, [&](const BackingPublication& publication) {
		return std::ranges::any_of(publication.ranges, [&](const GuestRange& range) {
			return range.address < end && vaddr < range.address + range.size;
		});
	});
}

nlohmann::json BufferCache::IndirectWitnessState(uint64_t address,uint64_t bytes){
    address=Kernel::AddressFold::Fold(address);
    if(!GuestRange{address,bytes}.Valid())return {{"valid",false}};
    nlohmann::json ranges=nlohmann::json::array(),pending=nlohmann::json::array();
    {
        const std::shared_lock lock(m_gpu_modified_mutex);
        m_gpu_modified_ranges.ForEachInRange(address,bytes,[&](uint64_t begin,uint64_t end){
            ranges.push_back({{"address",begin},{"bytes",end-begin}});
        });
    }
    {
        const std::scoped_lock lock(m_pending_publication_mutex);
        for(const auto& publication:m_pending_publications){
            nlohmann::json overlaps=nlohmann::json::array();
            for(const auto& range:publication.ranges)if(DemonsIndirectWitnessPolicy::Overlap(address,bytes,range.address,range.size))
                overlaps.push_back({{"address",range.address},{"bytes",range.size}});
            if(!overlaps.empty())pending.push_back({{"token",publication.token},{"ranges",overlaps}});
        }
    }
    auto* buffer=PeekVertexProducerBuffer(address,bytes);
    return {{"valid",true},{"address",address},{"bytes",bytes},{"gpu_dirty",!ranges.empty()},
        {"gpu_dirty_ranges",ranges},{"pending_publication",!pending.empty()},{"pending_tokens",pending},
        {"cpu_modified",IsRegionCpuModified(address,bytes)},{"gpu_modified",IsRegionGpuModified(address,bytes)},
        {"tracker_granularity","page"},{"image_gpu_dirty",m_texture_cache.IsRegionGpuModified(address,bytes)},
        {"registered",IsRegionRegistered(address,bytes)},{"gpu_generation",GpuDirtyGeneration()},
        {"unregister_epoch",UnregisterEpoch()},{"buffer_guest",buffer?buffer->CpuAddress():0},
        {"buffer_size",buffer?buffer->Size():0},{"native",buffer?std::hash<VkBuffer>{}(static_cast<VkBuffer>(buffer->Handle())):0}};
}

nlohmann::json BufferCache::IndirectWitnessReference(uint64_t address,uint64_t bytes){
    IndirectWitnessReadback readback;readback.barrier.required=1;
    auto records=nlohmann::json::array({{{"address",address},{"bytes",bytes},
        {"reference",QueueIndirectWitnessReference(address,bytes,readback,0)}}});
    CollectIndirectWitnessReferences(readback,records);
    return std::move(records[0]["reference"]);
}

nlohmann::json BufferCache::QueueIndirectWitnessReference(uint64_t address,uint64_t bytes,
    IndirectWitnessReadback& readback,uint32_t child){
    readback.barrier.Consumed(child);
    address=Kernel::AddressFold::Fold(address);
    nlohmann::json result={{"ok",false},{"address",address},{"bytes",bytes}};
    if(child>=readback.native.size()||bytes==0||bytes>60||bytes%4||!GuestRange{address,bytes}.Valid()){
        result["failure"]="unsupported_reference_range";return result;
    }
    std::vector<uint32_t> backing(bytes/4);
    const bool backing_ok=LibKernel::Memory::TryReadBacking(address,backing.data(),bytes);
    result["backing"]={{"ok",backing_ok},{"words",backing_ok?backing:std::vector<uint32_t>{}},
        {"path","TryReadBacking separate alias; no synchronization"}};
    const auto state=IndirectWitnessState(address,bytes);
    const bool gpu_authority=state.value("gpu_dirty",false)||state.value("pending_publication",false);
    result["kind"]=gpu_authority?"gpu_native":"cpu_backing";
    if(!gpu_authority){
        result["ok"]=backing_ok;result["words"]=backing_ok?backing:std::vector<uint32_t>{};
        result["tick_before"]=m_scheduler.CurrentTick();result["tick_after"]=m_scheduler.CurrentTick();
        result["mirror_skipped_cpu_authority"]=true;
        result["state_at_copy"]=state;
        result["observation_seq_at_copy"]=DemonsIndirectWitness::order.load(std::memory_order_acquire);
        for(const auto& target:DemonsIndirectWitness::TargetRanges())if(DemonsIndirectWitnessPolicy::Overlap(address,bytes,target.address,target.bytes))
            result["mutation_epoch_at_copy"]=DemonsIndirectWitness::Epoch(target.stream_id);
        return result;
    }
    auto* existing=PeekVertexProducerBuffer(address,bytes);
    if(!existing){result["failure"]="native_owner_absent";return result;}
    // Copy identity before Finish: deferred callbacks can invalidate cache slots.
    const auto handle=existing->Handle();const auto offset=existing->Offset(address);
    result["buffer_guest"]=existing->CpuAddress();result["buffer_size"]=existing->Size();
    result["native"]=std::hash<VkBuffer>{}(static_cast<VkBuffer>(handle));result["offset"]=offset;
    result["tick_before"]=m_scheduler.CurrentTick();
    if(!readback.download)readback.download=std::make_unique<Buffer>(m_graphics,m_scheduler,
        MemoryUsage::Download,0,vk::BufferUsageFlagBits::eTransferDst,192);
    const uint64_t destination=uint64_t{child}*64;
    m_scheduler.EndRendering(PassEnd::Buffer);
    const auto command=m_scheduler.Current().Handle();
    vk::MemoryBarrier before{};before.srcAccessMask=vk::AccessFlagBits::eMemoryWrite;
    before.dstAccessMask=vk::AccessFlagBits::eTransferRead;
    command.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,vk::PipelineStageFlagBits::eTransfer,
        {},1,&before,0,nullptr,0,nullptr);
    const vk::BufferCopy copy{offset,destination,bytes};
    command.copyBuffer(handle,readback.download->Handle(),1,&copy);
    vk::MemoryBarrier after{};after.srcAccessMask=vk::AccessFlagBits::eTransferWrite;
    after.dstAccessMask=vk::AccessFlagBits::eHostRead;
    command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,vk::PipelineStageFlagBits::eHost,
        {},1,&after,0,nullptr,0,nullptr);
    result["state_at_copy"]=IndirectWitnessState(address,bytes);
    result["observation_seq_at_copy"]=DemonsIndirectWitness::order.load(std::memory_order_acquire);
    for(const auto& target:DemonsIndirectWitness::TargetRanges())if(DemonsIndirectWitnessPolicy::Overlap(address,bytes,target.address,target.bytes))
        result["mutation_epoch_at_copy"]=DemonsIndirectWitness::Epoch(target.stream_id);
    readback.native[child]=true;result["native_pending"]=true;
    return result;
}

void BufferCache::CollectIndirectWitnessReferences(IndirectWitnessReadback& readback,nlohmann::json& records,
    const char* reference_key){
    if(!readback.barrier.Ready()){
        for(auto& record:records)record[reference_key]["failure"]="collection_before_all_consumers_rejected";
        if(readback.download){
            std::shared_ptr<Buffer> owner(std::move(readback.download));
            m_scheduler.DeferOperation([owner=std::move(owner)]{});
        }
        return;
    }
    // No diagnostic Finish occurs between original CP children. Each native
    // source was frozen in command order, using this separately owned staging
    // buffer, which cannot be recycled by intervening ordinary draw readbacks.
    if(readback.download){m_scheduler.Finish();readback.download->Invalidate(0,192);}
    for(size_t child=0;child<records.size()&&child<readback.native.size();++child){
        auto& record=records[child];auto& reference=record[reference_key];
        if(!readback.native[child])continue;
        const auto bytes=record.value("bytes",uint64_t{20});
        std::vector<uint32_t> words(bytes/4);
        std::memcpy(words.data(),readback.download->Mapped().data()+child*64,bytes);
        reference["words"]=words;reference["ok"]=true;reference["native_pending"]=false;
        reference["tick_after"]=m_scheduler.CurrentTick();
        reference["collection_after_all_original_reads"]=true;
        reference["observation_seq_collected"]=DemonsIndirectWitness::order.load(std::memory_order_acquire);
        reference["state_after_collection"]=IndirectWitnessState(record.value("address",uint64_t{0}),bytes);
    }
}

void BufferCache::IndirectWitnessTransfer(const char* path,const char* phase,uint64_t destination,
    uint64_t source,uint64_t bytes,uint64_t value){
    if(!DemonsIndirectWitness::Matches(destination,bytes))return;
    for(const auto& target:DemonsIndirectWitness::TargetRanges()){
        if(!DemonsIndirectWitnessPolicy::Overlap(destination,bytes,target.address,target.bytes))continue;
        const bool after=std::string_view(phase)=="after";
        const auto observation=[&](uint64_t address,uint64_t length){
            // Never submit/wait before the real transfer chooses its CPU/GPU
            // route. Its original authority checks and operation stay intact.
            if(after)return IndirectWitnessReference(address,length);
            std::vector<uint8_t> data(length);
            const bool ok=LibKernel::Memory::TryReadBacking(address,data.data(),length);
            return nlohmann::json{{"kind","backing_observation_only"},{"ok",ok},
                {"address",address},{"bytes",length},{"raw_bytes",ok?data:std::vector<uint8_t>{}}};
        };
        auto row=nlohmann::json{{"kind","producer"},{"phase",phase},{"path",path},{"stream_id",target.stream_id},
            {"address",destination},{"bytes",bytes},{"source",source},{"value",value},
            {"tick",m_scheduler.CurrentTick()},{"epoch",DemonsIndirectWitness::Epoch(target.stream_id)},
            {"target",{{"address",target.address},{"bytes",target.bytes}}},
            {"state",IndirectWitnessState(target.address,target.bytes)},
            {"target_reference",observation(target.address,target.bytes)},
            {"retained",after},{"candidate_only",false}};
        if(source&&DemonsIndirectWitnessPolicy::ValidRange(source,bytes)){
            const auto begin=std::max(destination,target.address),end=std::min(destination+bytes,target.address+target.bytes);
            row["source_overlap"]=observation(source+(begin-destination),end-begin);
        }
        DemonsIndirectWitness::Record(std::move(row));
    }
}

bool BufferCache::IsRegionCpuModified(uint64_t vaddr, uint64_t size) {
	vaddr = Kernel::AddressFold::Fold(vaddr); // guest -> host (kernel/addressFold.h)
	return m_memory_tracker.IsRegionCpuModified(vaddr, size);
}

uint64_t BufferCache::ReclaimColdCleanBuffersForImageOom(uint64_t target_bytes) {
	if (!m_scheduler.Active() || m_gc_tick < 4 || target_bytes == 0) return 0;
	constexpr uint64_t kMaxBytes = 768ull << 20u;
	constexpr size_t kMaxBuffers = 128;
	const auto limit = std::min(target_bytes, kMaxBytes);
	std::vector<BufferId> victims;
	victims.reserve(32);
	uint64_t candidate_bytes = 0;
	m_lru_cache.ForEachItemBelow(m_gc_tick - 2, [&](BufferId id) {
		const auto* candidate = m_slot_buffers.try_get(id);
		if (candidate == nullptr || candidate->is_deleted) return false;
		const auto begin = candidate->CpuAddress();
		const auto size = candidate->Size();
		// The tracker and exact dirty-range ledger must BOTH have no GPU writer;
		// otherwise these bytes might exist only in the native buffer.
		if (m_memory_tracker.IsRegionGpuModified(begin, size) ||
		    HasGpuDirtyBytes(begin, size)) return false;
		victims.push_back(id);
		candidate_bytes += size;
		return victims.size() >= kMaxBuffers || candidate_bytes >= limit;
	});
	if (victims.empty()) return 0;
	const auto before = m_graphics.GetLiveDeviceMemory();
	for (auto id: victims) {
		const auto& candidate = m_slot_buffers[id];
		m_memory_tracker.UntrackMemory(candidate.CpuAddress(), candidate.Size());
		DeleteBuffer(id);
	}
	// DeleteBuffer retires Vulkan handles after their last GPU use. A retry
	// before this completes sees no extra memory, so finish the GPU timeline.
	m_scheduler.Finish();
	const auto after = m_graphics.GetLiveDeviceMemory();
	const auto reclaimed = before > after ? before - after : 0;
	static std::atomic<uint32_t> logs {0};
	if (logs.fetch_add(1, std::memory_order_relaxed) < 48) {
		Log::WriteToConsoleAndLog(fmt::format(
		    "[WOL_IMAGE_OOM_BUFFER_RECLAIM] victims={} guest={}MiB live_before={}MiB live_after={}MiB actual_reclaimed={}MiB\\n",
		    victims.size(), candidate_bytes >> 20u, before >> 20u, after >> 20u, reclaimed >> 20u));
	}
	return reclaimed;
}

void BufferCache::RunGarbageCollector() {
	const auto tick = m_gc_tick++;
	if (m_budget_mode) {
		// The texture cache updated the budget for this tick just before.
		ApplyBudgetThresholds(m_graphics.MemoryBudget());
	}
	// Driver usage includes other caches and allocator reservations. Keep it
	// separate from the owned-byte counter decremented during unregistration.
	const auto used_memory = m_budget_mode ? m_graphics.GetLiveDeviceMemory()
	                         : m_graphics.CanReportMemoryUsage()
	                             ? m_graphics.GetDeviceMemoryUsage()
	                             : m_total_used_memory;
	if (used_memory < m_trigger_gc_memory) {
		return;
	}

	const bool aggressive = used_memory >= m_critical_gc_memory;
	// Under sustained shared-VRAM pressure, keeping *clean* inactive guest
	// buffers for 160 GC ticks makes the image collector download and evict
	// more expensive GPU-produced targets first. Only two opted-in titles
	// use the shorter LRU ages, and GPU-dirty buffer ownership is unchanged.
	static const bool clean_buffers_first = [] {
		const char* value = std::getenv("KYTY_GPU_CLEAN_BUFFER_FIRST");
		return value != nullptr && value[0] == '1' && value[1] == '\0';
	}();
	const uint64_t age = std::min<uint64_t>(
	    clean_buffers_first && m_budget_mode ? (aggressive ? 24u : 48u)
	                                        : (aggressive ? 80u : 160u), tick);
	const size_t limit = clean_buffers_first && m_budget_mode
	                       ? (aggressive ? 128u : 64u)
	                       : (aggressive ? 64u : 32u);

	static const bool ds_pressure = [] {
		const char* value = std::getenv("KYTY_DS_MEMORY_PRESSURE");
		return value && std::strcmp(value, "1") == 0;
	}();
	const bool clean_first = ds_pressure && clean_buffers_first && m_budget_mode && aggressive;
	std::array<BufferId, 128> dirty_candidates;
	size_t dirty_candidate_count = 0;
	size_t examined = 0;
	std::vector<BufferId> dirty_buffers;
	size_t                retire_count  = 0;
	uint64_t              retired_bytes = 0;
	uint64_t              largest_addr  = 0;
	uint64_t              largest_size  = 0;
	const auto retire = [&](BufferId id, bool dirty) {
		auto& buffer = m_slot_buffers[id];
		retired_bytes += buffer.Size();
		if (buffer.Size() > largest_size) {
			largest_size = buffer.Size();
			largest_addr = buffer.CpuAddress();
		}
		if (dirty) {
			EXIT_NOT_IMPLEMENTED(!DownloadBufferMemory<true>(buffer, buffer.CpuAddress(), buffer.Size()));
			dirty_buffers.push_back(id);
		} else {
			m_memory_tracker.UntrackMemory(buffer.CpuAddress(), buffer.Size());
			DeleteBuffer(id);
		}
		++retire_count;
	};
	m_lru_cache.ForEachItemBelow(tick - age, [&](BufferId id) {
		auto& buffer = m_slot_buffers[id];
		EXIT_IF(buffer.is_deleted);
		m_memory_tracker.ValidateGpuDirtyOwnership(m_gpu_modified_ranges, buffer.CpuAddress(),
		                                           buffer.Size(), "garbage collection");
		const bool dirty = m_memory_tracker.IsRegionGpuModified(buffer.CpuAddress(), buffer.Size());
		if (dirty && !aggressive) return false;
		if (dirty && clean_first) {
			if (dirty_candidate_count < limit) dirty_candidates[dirty_candidate_count++] = id;
		} else {
			retire(id, dirty);
		}
		return retire_count == limit || (clean_first &&
		    (++examined >= 2 * limit ||
		     GpuBudget::CleanRetirementCovers(used_memory, m_critical_gc_memory, retired_bytes)));
	});
	if (clean_first &&
	    !GpuBudget::CleanRetirementCovers(used_memory, m_critical_gc_memory, retired_bytes)) {
		for (size_t i = 0; i < dirty_candidate_count && retire_count < limit; ++i)
			retire(dirty_candidates[i], true);
	}
	if (retire_count != 0) {
		// Device-loss diagnostics: which guest buffers the collector retired, and when.
		static std::atomic_uint32_t s_logged = 0;
		if (s_logged.fetch_add(1, std::memory_order_relaxed) < 3000) {
			LOGF("BufferCache GC: tick=%" PRIu64 " used=%" PRIu64 " MiB critical=%" PRIu64
			     " MiB aggressive=%d retired=%zu (%" PRIu64 " KiB, %zu GPU-written) largest guest=0x%"
			     PRIx64 " size=0x%" PRIx64 "\n",
			     tick, used_memory >> 20u, m_critical_gc_memory >> 20u, aggressive ? 1 : 0,
			     retire_count, retired_bytes >> 10u, dirty_buffers.size(), largest_addr,
			     largest_size);
		}
	}
	if (dirty_buffers.empty()) {
		return;
	}

	// Publish all queued downloads before releasing their tracked pages and owners.
	const Common::PerfStats::ScopedWaitSite wait_site(Common::PerfStats::Wait::SemGcBuffer);
	const auto completion_tick = m_scheduler.CurrentTick();
	m_scheduler.Wait(completion_tick);
	m_scheduler.WaitPriorityOperations(completion_tick);
	for (const auto id: dirty_buffers) {
		auto& buffer = m_slot_buffers[id];
		m_memory_tracker.UnmarkRegionAsGpuModified(buffer.CpuAddress(), buffer.Size());
		if (m_memory_tracker.IsRegionGpuModified(buffer.CpuAddress(), buffer.Size()) ||
		    m_gpu_modified_ranges.Intersects(buffer.CpuAddress(), buffer.Size())) {
			EXIT("BufferCache: garbage collection retained GPU ownership\n");
		}
		m_memory_tracker.UntrackMemory(buffer.CpuAddress(), buffer.Size());
		Unregister(id);
		m_slot_buffers.erase(id);
	}
}

void BufferCache::PollLoopGuardLog(bool force) {
	if (!m_loop_guard_log) {
		return;
	}
	const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
	                        std::chrono::steady_clock::now().time_since_epoch())
	                        .count();
	if (!force && now_ms - m_loop_guard_polled_ms < 1000) {
		return;
	}
	m_loop_guard_polled_ms = now_ms;
	m_loop_guard_log->Invalidate(0, LoopGuard::kLogBytes);
	const auto* words = reinterpret_cast<const uint32_t*>(m_loop_guard_log->Mapped().data());
	const auto  count = words[0];
	if (count == m_loop_guard_logged && !force) {
		return;
	}
	LOGF("[loop-guard] %u invocations tripped so far\n", count);
	const auto stored = std::min(count, LoopGuard::kMaxEntries);
	for (uint32_t entry = force ? 0u : std::min(m_loop_guard_logged, LoopGuard::kMaxEntries); entry < stored;
	     entry++) {
		const auto* e = words + LoopGuard::kHeaderDwords + entry * LoopGuard::kEntryDwords;
		std::string values;
		for (uint32_t i = 0; i < LoopGuard::kPhis; i++) {
			values += fmt::format("{}{:08x}", i == 0 ? "" : ",", e[4 + i]);
		}
		LOGF("[loop-guard] #%u shader=0x%08x%08x loop_header=%u iterations=%u phis=%s\n", entry, e[1], e[0],
		     e[2], e[3], values.c_str());
	}
	m_loop_guard_logged = count;
}

// Once a live rt_half phase has run for kSettleMs, the region its variant writes is compared: a
// native phase against the previous native phase (how much the lists change over time), a half
// phase against the latest native phase. One "[rt-half-check]" line per phase.
void BufferCache::PollRtHalfCheck() {
	constexpr int64_t kSettleMs = 6000;
	if (!m_rt_half_check) {
		return;
	}
	auto&      st     = m_rt_half_state;
	const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
	                        std::chrono::steady_clock::now().time_since_epoch())
	                        .count();
	if (now_ms - st.polled_ms < 1000) {
		return;
	}
	st.polled_ms    = now_ms;
	const auto knob = LiveKnobs::Int("rt_half", HalfRateTiles::EnvMode());
	if (knob != st.knob) {
		st.knob          = knob;
		st.knob_since_ms = now_ms;
		st.phase_logged  = false;
		return;
	}
	if (st.phase_logged || now_ms - st.knob_since_ms < kSettleMs) {
		return;
	}
	st.phase_logged = true;
	m_rt_half_check->Invalidate(0, HalfRateTiles::kCheckBytes);
	const auto* words  = reinterpret_cast<const uint32_t*>(m_rt_half_check->Mapped().data());
	const auto  region = [&](uint32_t index) {
		const auto* begin = words + index * HalfRateTiles::kCheckRegionDwords;
		return std::vector<uint32_t>(begin, begin + HalfRateTiles::kCheckRegionDwords);
	};
	const auto report = [&](const char* what, const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
		const auto c = HalfRateTiles::CompareLists(a.data(), b.data(), HalfRateTiles::kCheckTiles);
		LOGF("[rt-half-check] %s: tiles=%u real lists same_order=%u same_set=%u different=%u overflow=%u first_diff=%d | "
		     "stress lists same_order=%u same_set=%u different=%u, as expected in both=%u, boundary tiles=%u, "
		     "masks equal=%u different=%u, items=%" PRIu64 " max/tile=%u\n",
		     what, c.tiles, c.same_order, c.same_set, c.different, c.overflowed, c.first_diff, c.stress_same_order,
		     c.stress_same_set, c.stress_different, c.stress_expected, c.stress_boundary, c.mask_equal, c.mask_diff,
		     c.stress_items, c.stress_max);
	};
	if (knob == 0) {
		st.native_previous = std::move(st.native_latest);
		st.native_latest   = region(HalfRateTiles::kCheckRegionNative);
		// How many lights the captured tiles carry (0, 1, 2, 3-4, 5-8, 9-16, more).
		std::array<uint32_t, 7> bins {};
		for (uint32_t tile = 0; tile < HalfRateTiles::kCheckTiles; tile++) {
			const auto word = st.native_latest[tile * HalfRateTiles::kCheckEntryDwords];
			if (word == 0u) continue;
			const auto n = word - 1u;
			bins[n == 0 ? 0 : n == 1 ? 1 : n == 2 ? 2 : n <= 4 ? 3 : n <= 8 ? 4 : n <= 16 ? 5 : 6]++;
		}
		LOGF("[rt-half-check] native light counts: 0:%u 1:%u 2:%u 3-4:%u 5-8:%u 9-16:%u >16:%u\n", bins[0], bins[1],
		     bins[2], bins[3], bins[4], bins[5], bins[6]);
		// Stress culling: appended items per tile, the guest's item counts, and whether each native list
		// holds exactly the items the synthetic test should pass.
		std::array<uint32_t, 7> stress {};
		uint32_t                items_min = UINT32_MAX;
		uint32_t                items_max = 0;
		uint32_t                expected  = 0;
		uint32_t                captured  = 0;
		for (uint32_t tile = 0; tile < HalfRateTiles::kCheckTiles; tile++) {
			const auto* e = st.native_latest.data() + tile * HalfRateTiles::kCheckEntryDwords;
			if (e[0] == 0u) continue;
			captured++;
			const auto n = e[HalfRateTiles::kCheckWordStressN];
			stress[n == 0 ? 0 : n == 1 ? 1 : n <= 16 ? 2 : n <= 64 ? 3 : n <= 128 ? 4 : n <= 192 ? 5 : 6]++;
			items_min = std::min(items_min, e[HalfRateTiles::kCheckWordItems]);
			items_max = std::max(items_max, e[HalfRateTiles::kCheckWordItems]);
			expected += HalfRateTiles::StressMatchesExpected(e, tile) ? 1u : 0u;
		}
		LOGF("[rt-half-check] native item count %u..%u; stress items per tile 0:%u 1:%u 2-16:%u 17-64:%u 65-128:%u "
		     "129-192:%u 193-256:%u; native stress lists as expected %u/%u\n",
		     items_min, items_max, stress[0], stress[1], stress[2], stress[3], stress[4], stress[5], stress[6],
		     expected, captured);
	} else if (knob == 2 && m_rt_half_retrace && !HalfRateTiles::LoopDiagnostic()) {
		// rt_half=2 two-dispatch diagnostic: the last frame's compact list and per-workgroup edge lists.
		m_rt_half_retrace->Invalidate(0, HalfRateTiles::kRetraceBytes);
		const auto* w       = reinterpret_cast<const uint32_t*>(m_rt_half_retrace->Mapped().data());
		const auto  entries = std::min(w[0], HalfRateTiles::kRetraceEntries);
		std::array<uint32_t, 16> chunks {};
		uint64_t                listed = 0;
		uint32_t                groups = 0;
		uint32_t                max_count = 0;
		for (uint32_t i = 0; i < entries; i++) {
			const auto e = w[4 + i];
			chunks[e & 15u]++;
			if ((e & 15u) == 0u) {
				const auto g = std::min(e >> 4u, HalfRateTiles::kRetraceGroups - 1u);
				const auto n = w[HalfRateTiles::kRetraceListsWord + g * HalfRateTiles::kRetraceListDwords];
				listed += n;
				groups++;
				max_count = std::max(max_count, n);
			}
		}
		LOGF("[rt-half-check] re-trace: args=%u,%u,%u entries chunk0/1/2/3/4+=%u/%u/%u/%u/%u groups=%u listed=%" PRIu64
		     " max/group=%u\n",
		     w[0], w[1], w[2], chunks[0], chunks[1], chunks[2], chunks[3],
		     entries - chunks[0] - chunks[1] - chunks[2] - chunks[3], groups, listed, max_count);
		for (uint32_t i = 0; i < std::min(entries, 3u); i++) {
			const auto e    = w[4 + i];
			const auto g    = std::min(e >> 4u, HalfRateTiles::kRetraceGroups - 1u);
			const auto* lst = w + HalfRateTiles::kRetraceListsWord + g * HalfRateTiles::kRetraceListDwords;
			std::string coords;
			for (uint32_t k = 0; k < std::min(lst[0], 12u); k++) {
				coords += fmt::format(" {},{}", lst[4 + k] & 15u, (lst[4 + k] >> 4u) & 15u);
			}
			LOGF("[rt-half-check] re-trace entry %u: group=%u chunk=%u count=%u:%s\n", i, e >> 4u, e & 15u, lst[0],
			     coords.c_str());
		}
	} else if (knob == 2) {
		// rt_half=2 diagnostic: the guest light loop's state in re-trace iterations (HalfRateLightLoopDump).
		const auto half    = region(HalfRateTiles::kCheckRegionHalf);
		uint32_t   printed = 0;
		uint32_t   dumped  = 0;
		for (uint32_t tile = 0; tile < HalfRateTiles::kCheckTiles; tile++) {
			const auto* e = half.data() + tile * HalfRateTiles::kCheckEntryDwords;
			for (uint32_t at = 0; at < 2; at++) {
				const auto* d = e + at * 16u;
				if (d[0] < 0x100u || d[0] > 0x104u) continue;
				dumped++;
				if (printed++ >= 12) continue;
				LOGF("[rt-half-check] light loop tile=%u iter=%u trip=%u s33=%u v17=%u v0=%u s32=%u exec=%08x%08x "
				     "vcc=%08x%08x lane=%u x=%u y=%u s10=%u s35=%u s36=%08x\n",
				     tile, d[0] - 0x100u, d[1], d[2], d[3], d[4], d[5], d[7], d[6], d[9], d[8], d[10], d[11], d[12], d[13], d[14], d[15]);
			}
		}
		LOGF("[rt-half-check] light loop dumps: %u\n", dumped);
	} else if (!st.native_latest.empty()) {
		const auto half = region(HalfRateTiles::kCheckRegionHalf);
		report("half vs latest native phase", half, st.native_latest);
		// Adaptive-rate estimate (halfRateTiles.h kCheckWordRejected): per criterion, the share of all
		// pixels a second pass would re-trace and the tiles it would visit.
		std::array<uint64_t, HalfRateTiles::kRejectCounters> rejected {};
		std::array<uint32_t, HalfRateTiles::kRejectCounters> edge_tiles {};
		uint32_t                                             tiles = 0;
		for (uint32_t tile = 0; tile < HalfRateTiles::kCheckTiles; tile++) {
			const auto* e = half.data() + tile * HalfRateTiles::kCheckEntryDwords;
			if (e[0] == 0u) continue;
			tiles++;
			for (uint32_t t = 0; t < rejected.size(); t++) {
				rejected[t] += e[HalfRateTiles::kCheckWordRejected + t];
				edge_tiles[t] += e[HalfRateTiles::kCheckWordRejected + t] != 0u ? 1u : 0u;
			}
		}
		static constexpr std::array<const char*, HalfRateTiles::kRejectCounters> kNames {
		    "no similar depth*G >=0.5", "no similar depth*G >=0.25", "no similar depth*G >=0.1",
		    "luma spread >0.5", "luma spread >0.25", "luma spread >0.1",
		    "no same material", "any other material", "no similar albedo >=0.5"};
		const double pixels = static_cast<double>(tiles) * 256.0;
		std::string  line;
		for (uint32_t t = 0; t < rejected.size(); t++) {
			line += fmt::format("{}{}: {:.2f}% of pixels, {} tiles", t == 0 ? "" : "; ", kNames[t],
			                    pixels > 0 ? 100.0 * static_cast<double>(rejected[t]) / pixels : 0.0, edge_tiles[t]);
		}
		LOGF("[rt-half-check] re-trace estimate over %u tiles: %s\n", tiles, line.c_str());
	}
}

void BufferCache::PrepareBdaWrites() {
    // No read-only view is usable while the BDA write set is unknown.
    m_exact_mirror_bda_open=true;
    m_color_metadata_fills.Invalidate(0,0);
    if(m_native_input_proofs.Active())m_native_input_proofs.Invalidate(0,0);
	m_fault_manager.PrepareBdaWrites();
}

void BufferCache::SettleBdaWrites(uint64_t shader_hash) {
	auto writes = m_fault_manager.CollectBdaWrites();
    if(writes.dropped)m_exact_producer_reads.RetireMirrors(0,0);
	// If compaction overflows, every resident buffer is treated conservatively as written.
	RangeSet touched;
	if (writes.overflow) {
		for (const auto& [addr, id]: m_buffers) touched.Add(addr, m_slot_buffers[id].Size());
	} else {
		for (const auto page: writes.pages) touched.Add(page, CACHING_PAGESIZE);
	}
	uint64_t settled = 0;
	touched.ForEach([&](uint64_t start, uint64_t end) {
		auto it = m_buffers.upper_bound(start);
		if (it != m_buffers.begin()) --it;
		for (; it != m_buffers.end() && it->first < end; ++it) {
			const auto id = it->second;
			auto& b = m_slot_buffers[id];
			const uint64_t low = std::max(start, b.CpuAddress());
			const uint64_t high = std::min(end, b.CpuAddress() + b.Size());
			if (low >= high) continue;
			// Transfer actual GPU writes to cache tracking before lighting consumes them.
			(void)ObtainBuffer(low, high - low, true, false, id);
			NoteProbeRayWrite(low, high - low, writes.overflow ? "bda_overflow" : "bda", 0, shader_hash);
			DemonsPrelightTrace::BufferWriter(m_scheduler.CurrentTick(),"bda_settle",low,high-low,shader_hash,"gpu",writes.overflow);
			m_texture_cache.InvalidateMemoryFromGPU(low, high - low);
			++settled;
		}
	});
    // All actual touched ranges went through MarkWritten/Invalidate above.
    m_exact_mirror_bda_open=false;
	static std::atomic<uint32_t> reports {0};
	if ((writes.dropped != 0 || writes.overflow || settled != 0) &&
	    reports.fetch_add(1, std::memory_order_relaxed) < 96) {
		LOGF("[U59_BDA_SETTLE] shader=0x%016" PRIx64
		     " pages=%zu settled=%" PRIu64 " dropped=%u overflow=%u\n",
		     shader_hash, writes.pages.size(), settled, writes.dropped, writes.overflow ? 1u : 0u);
	}
}

void BufferCache::ProcessFaultBuffer() {
	m_fault_manager.ProcessFaultBuffer();
}

void BufferCache::SynchronizeBda(const RangeSet& mapped) {
	// Take before walking: writes queued during synchronization remain pending.
	const auto pending = m_memory_tracker.TakeBdaSync();
	pending.ForEach([&](uint64_t begin, uint64_t end) {
		mapped.ForEachInRange(begin, end - begin, [this](uint64_t start, uint64_t finish) {
			SynchronizeBuffersInRange(start, finish - start);
		});
	});
}

void BufferCache::SynchronizeBuffersInRange(uint64_t vaddr, uint64_t size) {
	const auto end = vaddr + size;
	auto       it  = m_buffers.upper_bound(vaddr);
	if (it != m_buffers.begin()) {
		--it;
	}
	for (; it != m_buffers.end() && it->first < end; ++it) {
		auto&      buffer = m_slot_buffers[it->second];
		const auto start  = std::max(buffer.CpuAddress(), vaddr);
		const auto finish = std::min(buffer.CpuAddress() + buffer.Size(), end);
		if (start < finish) {
			(void)SynchronizeBuffer(buffer, start, finish - start, false, false);
		}
	}
}

} // namespace Libs::Graphics
