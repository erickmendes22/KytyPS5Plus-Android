#ifndef EMULATOR_INCLUDE_EMULATOR_KERNEL_MEMORY_H_
#define EMULATOR_INCLUDE_EMULATOR_KERNEL_MEMORY_H_

#include "common/abi.h"
#include "common/common.h"
#include "common/srtBatchCompare.h"
#include "graphics/host_gpu/renderer/ProducerSamplerDomain.h"
#include "common/virtualMemory.h"
#include "kernel/addressLayout.h"

#include <memory>
#include <span>

namespace Libs::Graphics {
class RenderContext;
struct NativeSrtSnapshot;
struct NativeSrtWord;
namespace ShaderRecompiler::IR { struct CompiledShaderInfo; struct ResourceSnapshot; }
enum class PageFaultAccess;
} // namespace Libs::Graphics

namespace Libs::LibKernel::DemonsRayOriginWatch { struct Mapping; }

namespace Libs::LibKernel::Memory {

void Initialize();
void Shutdown();

struct Lifecycle {
	static constexpr const char* name       = "Memory";
	static constexpr auto        initialize = Libs::LibKernel::Memory::Initialize;
	static constexpr auto        shutdown   = Libs::LibKernel::Memory::Shutdown;
};

using callback_func_t = void (*)(uintptr_t addr, size_t size);

constexpr uint32_t KERNEL_MAXIMUM_NAME_LENGTH = 32;
constexpr uint64_t kExtendedMemoryBase       = Common::AddressLayout::kExtendedMemoryBase;
constexpr uint64_t kExtendedMemorySize       = Common::AddressLayout::kExtendedMemorySize;

struct VirtualQueryInfo {
	uintptr_t start;
	uintptr_t end;
	uint64_t  offset;
	int32_t   protection;
	int32_t   memory_type;
	uint32_t  is_flexible  : 1;
	uint32_t  is_direct    : 1;
	uint32_t  is_stack     : 1;
	uint32_t  is_pooled    : 1;
	uint32_t  is_committed : 1;
	uint32_t  is_gpu_prt   : 1;
	uint32_t  amm_usage    : 1;
	uint32_t  reserved     : 1;
	char      name[KERNEL_MAXIMUM_NAME_LENGTH];
	uint8_t   gpu_mask_id;
	uint8_t   reserved2;
};

static_assert(sizeof(VirtualQueryInfo) == 72, "VirtualQueryInfo struct size is incorrect");

struct KernelBatchMapEntry {
	void*         start;
	uint64_t      offset;
	uint64_t      length;
	unsigned char protection;
	unsigned char type;
	int16_t       reserved;
	int32_t       operation;
};

static_assert(sizeof(KernelBatchMapEntry) == 32, "KernelBatchMapEntry struct size is incorrect");

struct KernelMemoryPoolBatchEntry {
	uint32_t op;
	uint32_t flags;
	union {
		struct {
			void*    addr;
			uint64_t len;
			uint8_t  prot;
			uint8_t  type;
		} commit;
		struct {
			void*    addr;
			uint64_t len;
		} decommit;
		struct {
			void*    addr;
			uint64_t len;
			uint8_t  prot;
		} protect;
		struct {
			void*    addr;
			uint64_t len;
			uint8_t  prot;
			uint8_t  type;
		} type_protect;
		struct {
			void*    dst;
			void*    src;
			uint64_t len;
		} move;
		uintptr_t padding[3];
	};
};

static_assert(sizeof(KernelMemoryPoolBatchEntry) == 32,
              "KernelMemoryPoolBatchEntry struct size is incorrect");

struct KernelMemoryPoolBlockStats {
	int32_t available_flushed_blocks;
	int32_t available_cached_blocks;
	int32_t allocated_flushed_blocks;
	int32_t allocated_cached_blocks;
};

static_assert(sizeof(KernelMemoryPoolBlockStats) == 16,
              "KernelMemoryPoolBlockStats struct size is incorrect");

void                   RegisterCallbacks(callback_func_t alloc_func, callback_func_t free_func);
void                   SetFlexibleMemorySize(uint64_t size);
int AllocateDirectMemory(int64_t search_start, int64_t search_end, size_t size, size_t alignment,
                         int memory_type, int64_t* phys_addr_out, bool automatic = false);
int MapAutomaticMemory(uint64_t vaddr, size_t size, int type, int prot);
int UnmapAmmMemory(uint64_t vaddr, size_t size);
bool                   TryWriteBacking(uint64_t vaddr, const void* data, uint64_t size);
bool                   TryReadBacking(uint64_t vaddr, void* data, uint64_t size);
// Astro serial PM4: exact clean indirect bytes inside a GPU-dirty page; no publication.
bool TryReadAstroIndirectBacking(uint64_t address, void* data, uint64_t size, const char* consumer);
// DS serial 0x38: exact clean first-instance/child record, without page publication.
bool TryReadDs038IndirectBacking(uint64_t address, void* data, uint64_t size, const char* consumer);
uint32_t ReadAstroIndirectWord(const volatile uint32_t* address, const char* consumer);
bool DescribeRayOriginBacking(uint64_t row, DemonsRayOriginWatch::Mapping& mapping);
// True when [vaddr, vaddr + size) lies in committed guest mappings.
[[nodiscard]] bool     IsMappedRange(uint64_t vaddr, uint64_t size);
bool                   TryReadBufferBacking(uint64_t vaddr, void* data, uint64_t size);
// GPU-command-thread resource-table read for titles whose scalar descriptors can be
// produced by prior GPU image or buffer passes. Reconciles an unambiguous native
// image owner before reading dirty buffer bytes; never guesses an image alias.
enum class ShaderResourceRead { PublishPage, OrdinaryScalar };
bool                   TryReadShaderResourceBacking(
    uint64_t vaddr, void* data, uint64_t size, bool image_sync,
    ShaderResourceRead read = ShaderResourceRead::PublishPage);
// Like TryReadBufferBacking, but fails instead of reading back GPU-written bytes (no GPU wait).
bool                   TryReadCleanBufferBacking(uint64_t vaddr, void* data, uint64_t size);
bool                   TryReadCleanShaderResourceBacking(uint64_t vaddr, void* data, uint64_t size);
// Exact validation of ordinary scalar reads. No waits, writes or publication.
bool                   TryReadCompletedShaderResourceBacking(uint64_t vaddr, void* data, uint64_t size);
// Non-waiting contiguous 0x16 ordinary read of an exact closed producer.
bool TryReadCompletedMeasuredIndirectSrtRunBacking(uint64_t vaddr, void* data, uint64_t size);
bool                   TryReadMixedShaderResourceBacking(uint64_t vaddr, void* data, uint64_t size);
bool GetShaderResourceMappingStamp(uint64_t& backing,uint64_t& virtual_mapping);
std::shared_ptr<const Graphics::NativeSrtSnapshot> CaptureNativeShaderTable(uint64_t vaddr, uint64_t size);
bool CanCaptureNativeShaderWord(uint64_t address);
bool CanCaptureProfiledSrtLeaf(uint64_t address);
std::shared_ptr<const Graphics::NativeSrtSnapshot> CaptureProfiledShaderWords(
    std::span<const uint32_t> flat, std::span<const Graphics::NativeSrtWord> words);
bool GetProducerSamplerMirror(uint64_t address, Graphics::ProducerSamplerDomain::Samplers& output);
bool GetProducerWritableCandidate(uint64_t address, std::array<uint32_t, 4>& expected);
const char* DeferredDsCounterRefusal(const Graphics::ShaderRecompiler::IR::CompiledShaderInfo& program,
    const Graphics::ShaderRecompiler::IR::ResourceSnapshot& snapshot,uint64_t counter);
std::shared_ptr<const Graphics::NativeSrtSnapshot> CaptureNativeShaderWords(
    std::span<const uint32_t> flat,std::span<const Graphics::NativeSrtWord> words);
// Exact memo validation only: one mapped 4 KiB page, including unobserved gaps.
// Refuses dirty buffers, cached images and pending backing publications before
// copying; never publishes resources, waits, or changes ownership.
bool                   TryReadCleanShaderResourceRunBacking(uint64_t vaddr, void* data, uint64_t size);
bool                   TryReadUfcExactSrtBacking(uint64_t vaddr, void* data, uint64_t size);
bool                   TryReadUfcOrdinarySrtBacking(uint64_t address, void* data, uint64_t size);
bool TryReadUfcIndirectShRegsBacking(uint64_t address,void* data,uint64_t size);
bool                   UfcExactSrtSerial();
// Pure ordinary read of a fully certified 0x35 matrix run. No submit,
// wait, publication or alias relaxation.
bool                   TryReadExactMatrixRunBacking(uint64_t vaddr, void* data, uint64_t size);
::Common::SrtBatchCompare::Result CompareCleanShaderResourceBatch(
    const ::Common::SrtBatchCompare::Plan& plan,std::span<const uint8_t> expected);
bool                   TryReadSparseBacking(uint64_t vaddr, void* data, uint64_t size);
bool                   CopySparseMemory(uint64_t vaddr, void* data, uint64_t size);
[[nodiscard]] uint64_t ClampRangeSize(uint64_t vaddr, uint64_t size);
// KYTY_RANGE_CACHE (default on): lock-free per-thread cache of committed spans in ClampRangeSize.
void                   SetRangeCacheEnabled(bool enabled);
// GPU thread host reads of guest memory that would take a page-granular read fault only because
// other bytes of their page are GPU-written: copies the (not GPU-written) bytes from the backing
// and returns true. False: read the guest address directly (no GPU-written byte on the page, or
// these bytes are GPU-written and the read fault must read them back, or no backing view).
bool                   TryReadGuestPrecise(uint64_t vaddr, void* data, uint64_t size);
// KYTY_SRT_PRECISE_READS (default on, 0 = off): byte-precise SRT evaluator reads on the GPU thread.
void                   SetSrtPreciseReads(bool enabled);
[[nodiscard]] bool     SrtPreciseReadsStartValue();
[[nodiscard]] bool     RangeCacheStartValue();
void                   WriteBacking(uint64_t vaddr, const void* data, uint64_t size) noexcept;
void                   InvalidateMemory(uint64_t vaddr, uint64_t size);
void                   InstallGpuResources(Graphics::RenderContext* renderer) noexcept;
[[nodiscard]] bool HandleGpuFault(Graphics::PageFaultAccess access, uint64_t fault_vaddr) noexcept;

int KYTY_SYSV_ABI KernelMapNamedFlexibleMemory(void** addr_in_out, size_t len, int prot, int flags,
                                               const char* name);
int KYTY_SYSV_ABI KernelMapFlexibleMemory(void** addr_in_out, size_t len, int prot, int flags);
int KYTY_SYSV_ABI KernelSetVirtualRangeName(const void* addr, uint64_t len, const char* name);
int KYTY_SYSV_ABI KernelClearVirtualRangeName(const void* addr, uint64_t len);
int KYTY_SYSV_ABI KernelMunmap(uint64_t vaddr, size_t len);
size_t KYTY_SYSV_ABI KernelGetDirectMemorySize();
int KYTY_SYSV_ABI    KernelAvailableDirectMemorySize(int64_t search_start, int64_t search_end,
                                                     size_t alignment, int64_t* phys_addr_out,
                                                     size_t* size_out);
int KYTY_SYSV_ABI    KernelGetPageTableStats(int* cpu_total, int* cpu_available, int* gpu_total,
                                             int* gpu_available);
int KYTY_SYSV_ABI KernelAllocateDirectMemory(int64_t search_start, int64_t search_end, size_t len,
                                             size_t alignment, int memory_type,
                                             int64_t* phys_addr_out);
int KYTY_SYSV_ABI KernelAllocateMainDirectMemory(size_t len, size_t alignment, int memory_type,
                                                 int64_t* phys_addr_out);
int KYTY_SYSV_ABI KernelCheckedReleaseDirectMemory(int64_t start, size_t len);
int KYTY_SYSV_ABI KernelReleaseDirectMemory(int64_t start, size_t len);
int KYTY_SYSV_ABI KernelMapDirectMemory(void** addr, size_t len, int prot, int flags,
                                        int64_t direct_memory_start, size_t alignment);
int KYTY_SYSV_ABI KernelMapDirectMemory2(void** addr, size_t len, int type, int prot, int flags,
                                         int64_t direct_memory_start, size_t alignment);
int KYTY_SYSV_ABI KernelMapNamedDirectMemory(void** addr, size_t len, int prot, int flags,
                                             int64_t direct_memory_start, size_t alignment,
                                             const char* name);
int KYTY_SYSV_ABI KernelSetPrtAperture(int index, void* addr, size_t len);
int KYTY_SYSV_ABI KernelGetPrtAperture(int index, void** addr, size_t* len);
int KYTY_SYSV_ABI KernelIsAddressSanitizerEnabled();
int KYTY_SYSV_ABI KernelQueryMemoryProtection(void* addr, void** start, void** end, int* prot);
int KYTY_SYSV_ABI KernelDirectMemoryQuery(int64_t offset, int flags, void* info, size_t info_size);
int KYTY_SYSV_ABI KernelVirtualQuery(const void* addr, int flags, VirtualQueryInfo* info,
                                     uint64_t info_size);
int KYTY_SYSV_ABI KernelIsStack(void* addr, void** start, void** end);
int KYTY_SYSV_ABI KernelReserveVirtualRange(void** addr, size_t len, int flags, size_t alignment);
int KYTY_SYSV_ABI KernelAvailableFlexibleMemorySize(size_t* size);
int KYTY_SYSV_ABI KernelConfiguredFlexibleMemorySize(size_t* size);
int KYTY_SYSV_ABI KernelMprotect(const void* addr, size_t len, int prot);
int KYTY_SYSV_ABI KernelMtypeprotect(const void* addr, size_t len, int type, int prot);
int KYTY_SYSV_ABI KernelBatchMap(KernelBatchMapEntry* entries, int num_entries,
                                 int* num_entries_out);
int KYTY_SYSV_ABI KernelBatchMap2(KernelBatchMapEntry* entries, int num_entries,
                                  int* num_entries_out, int flags);
int KYTY_SYSV_ABI KernelMemoryPoolExpand(int64_t search_start, int64_t search_end, size_t len,
                                         size_t alignment, int64_t* phys_addr_out);
int KYTY_SYSV_ABI KernelMemoryPoolReserve(void* addr_in, size_t len, size_t alignment, int flags,
                                          void** addr_out);
int KYTY_SYSV_ABI KernelMemoryPoolCommit(void* addr, size_t len, int type, int prot, int flags);
int KYTY_SYSV_ABI KernelMemoryPoolDecommit(void* addr, size_t len, int flags);
int KYTY_SYSV_ABI KernelMemoryPoolBatch(const KernelMemoryPoolBatchEntry* entries, int num_entries,
                                        int* num_entries_out, int flags);
int KYTY_SYSV_ABI KernelMemoryPoolGetBlockStats(KernelMemoryPoolBlockStats* output,
                                                size_t                      output_size);

uint64_t AllocateProgramMemory(uint64_t search_addr, uint64_t size,
                               Common::VirtualMemory::Mode mode, const char* name);
void SetProgramMemoryProtection(uint64_t vaddr, uint64_t size, Common::VirtualMemory::Mode mode);
uint64_t AllocateRuntimeMemory(uint64_t search_addr, uint64_t size,
                               Common::VirtualMemory::Mode mode, const char* name,
                               bool fixed = false);
uint64_t AllocateGuestStackMemory(uint64_t search_addr, uint64_t size,
                                  Common::VirtualMemory::Mode mode, const char* name);
bool     ProtectGuestMemory(uint64_t vaddr, uint64_t size, Common::VirtualMemory::Mode mode,
                            Common::VirtualMemory::Mode* old_mode = nullptr);
// Transient PageManager watch state; does not change the guest mapping's semantic protection.
bool ProtectGuestHostMemory(uint64_t vaddr, uint64_t size, Common::VirtualMemory::Mode mode);
bool FreeGuestMemory(uint64_t vaddr, uint64_t size);

#if defined(KYTY_VIRTUAL_MEMORY_ALLOCATION_TESTS)
void     TestSetGpuRangeCallback(void (*callback)(bool mapped, uint64_t addr, size_t size));
void     TestBeforeNextBackingMap(callback_func_t callback);
void     TestSetBackingReadCallback(callback_func_t callback);
void     TestFailNextPhysicalMemoryUnmap();
void     TestFailPhysicalMemoryUnmapAfter(uint32_t successful_unmaps);
void     TestFailGuestBackingStoreUnmapAfter(uint32_t successful_unmaps);
void     TestFailNextFixedReserveRangeRegistration();
void     TestFailNextVirtualRangeReplacement();
bool     TestPlaceholderRangeIsFree(uint64_t vaddr, uint64_t size);
bool     TestGuestAddressRangeIsOwned(uint64_t vaddr, uint64_t size);
bool     TestGuestBackingOutsideAddressSpace();
uint64_t TestGuestBackingSize();
bool     TestGuestFreeRangeBounds();
#endif

} // namespace Libs::LibKernel::Memory

#endif /* EMULATOR_INCLUDE_EMULATOR_KERNEL_MEMORY_H_ */
