// Host-only control-flow regression fixture. The production BufferCache bodies
// are extracted by completed_shader_read_test.py; none is copied here.
// Tracker, page index, folding and exact intervals are real. Vulkan execution,
// native bytes, backing, protection syscalls and scheduler are controlled mocks.
// Preserving dirty bytes can force ResourceMemo revalidation/rematerialization
// until normal publication. This fixture does not measure that net runtime cost
// and does not relax any clean-read or strict coherence rule.
#include "graphics/host_gpu/memoryTracker.h"
#include "graphics/host_gpu/renderer/demonsMixedPixelPolicy.h"
#include "graphics/host_gpu/renderer/demonsSrtHotPolicy.h"
#include "graphics/host_gpu/renderer/ExactSmallProducerRead.h"
#include "graphics/host_gpu/renderer/ExactWriterTickMap.h"
namespace DemonsMixedPixel = Libs::Graphics::DemonsMixedPixel;
namespace DemonsSrtHot = Libs::Graphics::DemonsSrtHot;
#include "graphics/host_gpu/rangeSet.h"
#include "graphics/host_gpu/renderer/cache/multiLevelPageTable.h"
#include "kernel/addressFold.h"
#include "common/alignment.h"
#include "common/virtualMemory.h"
#include <array>
#include <cstring>
#include <cstdlib>
#include <mutex>
#include <memory>
#include <string_view>
#include <functional>
#include <map>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <vector>
#include <string>
#include <cstdio>

using Libs::Graphics::MemoryTracker;
using Libs::Graphics::PageManager;
using Libs::Graphics::RangeSet;
using Libs::Graphics::GuestRange;
using Libs::Graphics::OverlayExactWriterTick;
using Libs::Graphics::CompletedWriterPrune;
using Mode=Common::VirtualMemory::Mode;
static std::map<uint64_t,Mode> protection;
static uint64_t protection_calls=0;
static void Check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
namespace Common {
int DbgExitHandler(char const*,int,std::string_view s){throw std::runtime_error(std::string(s));}
int DbgExitHandler(char const*,int,fmt::text_style,std::string_view s){throw std::runtime_error(std::string(s));}
int DbgExitIfHandler(char const* s,char const*,int){throw std::runtime_error(s);}
int DbgNotImplementedHandler(char const* s,char const*,int){throw std::runtime_error(s);}
void DbgExit(int){throw std::runtime_error("DbgExit");}
void RunProcessExitHooks() noexcept {}
}
namespace Libs::LibKernel::Memory {
bool ProtectGuestHostMemory(uint64_t addr,uint64_t size,Mode mode){
 ++protection_calls;
 for(uint64_t p=addr;p<addr+size;p+=4096)protection[p]=mode;
 return true;
}
void WriteBacking(uint64_t,const void*,uint64_t) noexcept;
}
namespace Common::PerfStats {
enum class ReadbackMode { InPlaceDone,InPlaceWait,InPlaceFlush,Count };
enum class Wait { SemOther,SemDownload };
enum class Counter { DownloadBytes,SyncDownloads };
struct ScopedWaitSite { explicit ScopedWaitSite(Wait){} };
Wait CurrentWaitSite(){return Wait::SemOther;}
void Count(Counter,uint64_t=1){}
}
namespace GuestGpu {bool on_gpu=true;bool IsGpuThread(){return on_gpu;}}
namespace GpuPipeline {bool enabled=false,created=false;bool Enabled(){return enabled;}void* BackIfCreated(){return created?&created:nullptr;}}
namespace UfcPerf {
enum class FastPath { SrtCompletedTry,SrtCompletedWriter,SrtCompletedPageWait,SrtCompletedRead,SrtCompletedBytes,SrtExactWriterWait,NativeSrtSnapshot,Count };
std::array<uint64_t,static_cast<size_t>(FastPath::Count)> counts{};
void NoteFastPath(FastPath path,uint64_t n=1){counts[static_cast<size_t>(path)]+=n;}
}
namespace WalkFan {void NoteBackingWrite(uint64_t,uint64_t){}}
namespace vk {
struct BufferCopy {uint64_t srcOffset,dstOffset,size;};
enum BufferUsageFlagBits {eStorageBuffer=1,eTransferDst=2};
enum AccessFlagBits {eMemoryWrite=1,eHostWrite=2,eMemoryRead=4,eShaderRead=8};
}
enum class MemoryUsage {DeviceLocal};
struct Harness;
static Harness* active=nullptr;
struct Master {
 uint64_t known=40;
 bool IsFree(uint64_t tick)const{return tick<=known;}
 uint64_t KnownGpuTick()const{return known;}
};
struct Scheduler {
 Master master;
 uint64_t current=42;
 std::vector<uint64_t> waits,priority;
 std::vector<std::pair<uint64_t,std::function<void()>>> gpu,publications;
 std::vector<std::pair<uint64_t,std::function<void()>>> retirements;
 struct Command {
  Scheduler& scheduler;
  bool IsInvalid()const{return false;}
 } command{*this};
 bool outstanding=false;
 bool Active()const{return true;}
 Command& Current(){return command;}
 void DeferOperation(std::function<void()> f){retirements.emplace_back(current,std::move(f));}
 bool HasOutstandingPriorityOperations()const{return outstanding;}
 Master& GetMasterSemaphore(){return master;}
 uint64_t CurrentTick()const{return current;}
 void Wait(uint64_t tick){
  waits.push_back(tick);
  for(auto& [t,f]:gpu)if(t<=tick&&f){f();f=nullptr;}
  master.known=std::max(master.known,tick);
  if(tick==current)++current;
  std::erase_if(retirements,[tick](const auto& entry){return entry.first<=tick;});
 }
 void WaitPriorityOperations(uint64_t tick){
  priority.push_back(tick);
  for(auto& [t,f]:publications)if(t<=tick&&f){f();f=nullptr;}
 }
};
struct Buffer {
 static constexpr uint64_t Base=0x200010000ull;
 std::vector<uint8_t> native = std::vector<uint8_t>(4096);
 Buffer()=default;
 Buffer(auto&, Scheduler&, MemoryUsage, uint64_t, unsigned, uint64_t bytes):native(bytes){}
 bool coherent=true,host_visible=true;
 bool is_deleted=false;
 std::vector<std::pair<uint64_t,uint64_t>> invalidations;
 uint64_t CpuAddress()const{return Base;}
 uint64_t Size()const{return native.size();}
 uint64_t Offset(uint64_t address)const{return address-Base;}
 bool IsCoherent()const{return coherent;}
 bool IsInBounds(uint64_t address,uint64_t size)const{return address>=Base&&size<=Size()&&address-Base<=Size()-size;}
 std::span<const uint8_t> ReadbackView(){return host_visible?std::span<const uint8_t>{native}:std::span<const uint8_t>{};}
 void InvalidateReadback(uint64_t off,uint64_t size){invalidations.emplace_back(off,size);}
 void CopyFrom(Scheduler::Command& command,const Buffer& source,uint64_t src,uint64_t dst,uint64_t size,
               unsigned,unsigned,unsigned,unsigned){
  auto& scheduler=command.scheduler;
  scheduler.gpu.emplace_back(scheduler.current,[this,&source,src,dst,size]{
   std::memcpy(native.data()+dst,source.native.data()+src,size);
  });
 }
};
struct NativeSrtSnapshot {std::shared_ptr<Buffer> buffer;uint64_t offset,bytes;};
struct Harness {
 PageManager pages;
 MemoryTracker m_memory_tracker{pages};
 RangeSet m_gpu_modified_ranges;
 Libs::Graphics::ExactSmallProducer::LiveScalarTableRegistry m_live_scalar_tables;
 std::shared_mutex m_gpu_modified_mutex;
 struct WriteTick{uint64_t end,tick;};
 std::map<uint64_t,WriteTick> m_write_ticks;
 CompletedWriterPrune m_writer_prune;
 std::vector<std::pair<uint64_t,uint64_t>> m_pending_writes;
 Scheduler m_scheduler;
 struct Graphics {
  uint64_t StorageMinAlignment()const{return 256;}
  struct Properties {
   struct Limits { uint64_t nonCoherentAtomSize = 64; } limits;
  } physical_device_properties;
 } m_graphics;
 struct TextureCache {
  bool overlap=false;
  bool HasCachedImageOverlap(uint64_t,uint64_t)const{return overlap;}
 } m_texture_cache;
 std::shared_ptr<Buffer> m_native_srt_buffer;
 std::vector<std::weak_ptr<const NativeSrtSnapshot>> m_native_srt_slots;
 size_t m_next_native_srt_slot=0;
 Buffer buffer;
 bool m_targeted_readback=true,retick=true;
 using PageTable=Libs::Graphics::MultiLevelPageTable<uint32_t,14,Common::AddressLayout::kTrackerAddressBits,20>;
 PageTable m_page_table;
 struct Slots {Buffer* value;Buffer& operator[](uint32_t){return *value;}} m_slot_buffers{&buffer};
 bool IsBufferInvalid(uint32_t id)const{return id!=1||buffer.is_deleted;}
 bool ShaderWriteRetickEnabled()const{return retick;}
 bool HasPendingBackingPublication(uint64_t,uint64_t)const{return pending_publication;}
 std::array<uint8_t,4096> backing{};
 std::vector<std::pair<uint64_t,uint64_t>> publications;
 bool pending_publication=false;
 Harness(){
  m_page_table[Buffer::Base>>PageTable::kPageBits]=1;
  m_memory_tracker.ForEachUploadRange(Buffer::Base,4096,false,[](uint64_t,uint64_t)noexcept{},[]()noexcept{});
 }
 ~Harness(){
  if(m_memory_tracker.IsRegionGpuModified(Buffer::Base,4096))m_memory_tracker.UnmarkRegionAsGpuModified(Buffer::Base,4096);
  m_memory_tracker.UntrackMemory(Buffer::Base,4096);
 }
 void SetWriteTick(uint64_t,uint64_t,uint64_t);
 uint64_t WriterTick(uint64_t,uint64_t)const;
 Common::PerfStats::ReadbackMode ReadBackInPlace(Buffer&,const std::vector<std::pair<uint64_t,uint64_t>>&,uint64_t);
 std::vector<vk::BufferCopy> CollectPage(uint64_t,uint64_t);
 bool TryReadShaderBytesBeforePagePublication(uint64_t,void*,uint64_t,bool=true,bool=false);
 std::shared_ptr<const NativeSrtSnapshot> CaptureNativeShaderTable(uint64_t,uint64_t);
 void Write(uint64_t offset,uint32_t value,uint64_t tick){
  const auto addr=Buffer::Base+offset;
  m_gpu_modified_ranges.Add(addr,4);
  m_memory_tracker.MarkRegionAsGpuModified(addr,4);
  SetWriteTick(addr,addr+4,tick);
  auto f=[this,offset,value]{std::memcpy(buffer.native.data()+offset,&value,4);};
  if(tick<=m_scheduler.master.known)f();else m_scheduler.gpu.emplace_back(tick,f);
 }
 void OldRead(uint64_t offset,uint64_t size,bool is_write=false){
  active=this;
  const uint64_t addr=Buffer::Base+offset;
  auto copies=CollectPage(addr,size);
  if(!copies.empty()){
   std::vector<std::pair<uint64_t,uint64_t>> ranges;
   uint64_t writer=0;
   for(const auto& c:copies){ranges.emplace_back(c.srcOffset,c.size);writer=std::max(writer,WriterTick(Buffer::Base+c.srcOffset,Buffer::Base+c.srcOffset+c.size));}
   ReadBackInPlace(buffer,ranges,writer);
   if(!is_write)m_memory_tracker.UnmarkRegionAsGpuModified(addr,size);
  }
  if(is_write)m_memory_tracker.TakeGpuPagesForCpu(addr,size);
 }
 // The actual candidate method below is extracted unchanged from production.
 bool ExactCompleted(uint64_t offset,uint64_t size,void* output,bool explicit_srt=true){
  return explicit_srt&&TryReadShaderBytesBeforePagePublication(Buffer::Base+offset,output,size);
 }
 uint32_t Back(uint64_t off)const{uint32_t x;std::memcpy(&x,backing.data()+off,4);return x;}
 std::vector<std::pair<uint64_t,uint64_t>> Dirty()const{
  std::vector<std::pair<uint64_t,uint64_t>> r;m_gpu_modified_ranges.ForEach([&](auto b,auto e){r.emplace_back(b,e);});return r;
 }
};
namespace Libs::LibKernel::Memory {
void WriteBacking(uint64_t address,const void* data,uint64_t size) noexcept{
 Check(active!=nullptr,"missing backing model");
 std::memcpy(active->backing.data()+address-Buffer::Base,data,size);
 active->publications.emplace_back(address,size);
}
}
#include "production-extract.inc"
static void Setup(Harness& h,uint32_t value=0x12345678,uint64_t exact_tick=40){h.Write(64,value,exact_tick);h.Write(192,0xabcdef12,42);}

static void PublishedScalarTableCase() {
 using namespace Libs::Graphics::ExactSmallProducer;
 constexpr uint64_t page = Buffer::Base;
 const Shape first{{page+0x8000,720},{page+0xf00,720},{page+0xa000,16},180,3};
 const Shape second{{page+0x9000,720},{page+0x1300,720},{page+0xb000,16},180,3};
 auto third = second;
 third.destination.address = page+0x1600;
 auto fourth = second;
 fourth.destination.address = page+0x1900;
 auto fifth = second;
 fifth.destination.address = page+0x1c00;
 Harness h;
 h.m_memory_tracker.ForEachUploadRange(page+4096,4096,false,
     [](uint64_t,uint64_t) noexcept {},[]() noexcept {});
 struct TrackedPage {
  MemoryTracker& tracker;
  uint64_t address;
  ~TrackedPage() {
   tracker.UnmarkRegionAsGpuModified(address,4096);
   tracker.UntrackMemory(address,4096);
  }
 } second_page{h.m_memory_tracker,page+4096};
 const auto mark = [&](const Shape& shape, uint64_t writer) {
  const auto [address, bytes] = shape.destination;
  h.m_memory_tracker.MarkRegionAsGpuModified(address,bytes);
  h.m_gpu_modified_ranges.Add(address,bytes);
  Check(h.m_live_scalar_tables.Arm(shape,{1,2},writer),"failed to register synthetic writer");
 };
 mark(first,40);
 mark(second,41);
 mark(third,42);
 mark(fourth,43);
 Check(!h.m_live_scalar_tables.Arm(fifth,{1,2},44),"full table displaced a live writer");
 const auto copies = h.CollectPage(first.destination.address,4);
 Check(copies.size()==1 && copies[0].srcOffset==0xf00 && copies[0].size==0x100,
       "publication did not take exactly the dirty portion of the first page");
 Check(!h.m_live_scalar_tables.Find(first.destination.address+0x100,4),
       "partially published writer still triggers whole-table probes");
 Check(h.m_gpu_modified_ranges.Contains(first.destination.address+0x100,720-0x100),
       "publication removed bytes from the other page");
 const std::array neighbors{second,third,fourth};
 for (size_t i=0;i<neighbors.size();++i) {
  const auto* neighbor = h.m_live_scalar_tables.Find(neighbors[i].destination.address,4);
  Check(neighbor && neighbor->table.writer==41+i,"publication displaced a neighboring live writer");
 }
 mark(first,45);
 const auto* next = h.m_live_scalar_tables.Find(first.destination.address+0x100,4);
 Check(next && next->table.writer==45 && h.m_live_scalar_tables.active==4,
       "a later complete producer could not restore native ownership");
 std::puts("{\"case\":\"partial_publication_retires_whole_table\",\"status\":\"pass\"}");
}

static void CoreCase(uint32_t value,bool cpu_overwrite,bool guest_fault){
 Harness base,candidate;Setup(base,value);Setup(candidate,value);
 base.OldRead(64,4);Check(base.Back(64)==value,"baseline value");
 Check(base.m_scheduler.waits==std::vector<uint64_t>{42},"baseline waits full-page newest writer");
 uint32_t got=0xffffffff;
 const auto before=candidate.backing;const auto dirty=candidate.Dirty();
 const auto native_before=candidate.buffer.native;const auto protect_before=protection_calls;
 Check(candidate.ExactCompleted(64,4,&got),"candidate must cover completed exact writer");
 Check(got==value,"candidate returns same current value");
 Check(candidate.backing==before&&candidate.Dirty()==dirty&&candidate.publications.empty(),"candidate changed backing/ownership");
 Check(candidate.m_memory_tracker.IsRegionGpuModified(Buffer::Base,4096),"candidate released page protection");
 Check(candidate.m_scheduler.waits.empty()&&candidate.m_scheduler.priority.empty(),"candidate unexpectedly waited");
 Check(candidate.buffer.native==native_before&&candidate.buffer.invalidations.empty(),"candidate mutated or invalidated native bytes");
 Check(protection_calls==protect_before,"candidate changed page protection");
 if(cpu_overwrite){
  base.OldRead(64,4,true);candidate.OldRead(64,4,true);
  const uint32_t cpu=0x44556677;std::memcpy(base.backing.data()+64,&cpu,4);std::memcpy(candidate.backing.data()+64,&cpu,4);
  Check(base.backing==candidate.backing&&candidate.Back(192)==0xabcdef12,"CPU overwrite lost neighboring GPU bytes");
  Check(candidate.m_memory_tracker.IsRegionCpuModified(Buffer::Base,4096)&&!candidate.m_memory_tracker.IsRegionGpuModified(Buffer::Base,4096),"CPU ownership transition wrong");
 }else if(guest_fault){
  candidate.OldRead(64,4);
  Check(candidate.backing==base.backing&&candidate.Dirty()==base.Dirty(),"real guest fault did not converge to baseline");
  Check(candidate.publications==base.publications,"fault publication ranges differ");
 }
 const char* mode=cpu_overwrite?"cpu_overwrite":guest_fault?"guest_fault":"direct";
 std::printf("{\"case\":\"completed_exact_%u_%s\",\"baseline_wait_tick\":42,\"candidate_waits\":0,\"read_value\":%u,\"status\":\"pass\"}\n",value,mode,got);
}
static void SubmittedWriterCases() {
 const auto address=Buffer::Base+64;
 for (const bool neighbor_submitted : {false, true}) {
  Harness baseline, candidate;
  baseline.m_scheduler.current=candidate.m_scheduler.current=neighbor_submitted?43:42;
  Setup(baseline,0x12345678,41);
  Setup(candidate,0x12345678,41);
  baseline.OldRead(64,4);
  const auto dirty=candidate.Dirty();
  const auto protection_before=protection_calls;
  uint32_t value=0;
  Check(candidate.ExactCompleted(64,4,&value)&&value==baseline.Back(64),
        "closed writer must be waited before copying its coherent bytes");
  Check(candidate.m_scheduler.waits==std::vector<uint64_t>{41},
        "exact read waited for more than its own writer");
  Check(baseline.m_scheduler.waits==std::vector<uint64_t>{42},
        "baseline read did not wait for the whole page");
  Check(candidate.m_scheduler.current==(neighbor_submitted?43u:42u),
        "a read of a closed writer submitted the current command buffer");
  Check(candidate.Dirty()==dirty&&candidate.publications.empty()&&protection_calls==protection_before,
        "exact wait changed publication, ownership or protection");
  candidate.OldRead(64,4);
  Check(candidate.backing==baseline.backing&&candidate.Dirty()==baseline.Dirty(),
        "later guest publication diverged");
  std::printf("{\"case\":\"exact_wait_neighbor_%s\",\"baseline_tick\":42,\"candidate_tick\":41,\"status\":\"pass\"}\n",
              neighbor_submitted?"submitted":"open");
 }

 for (const auto mode : {0,1,2,3,4,5}) {
  Harness h;
  Setup(h,0x12345678,mode==0?42:41);
  uint64_t size=4;
  if(mode==1)h.SetWriteTick(Buffer::Base+192,Buffer::Base+196,41);
  if(mode==2)h.pending_publication=true;
  if(mode==3){h.Write(68,0xff00ff00,42);size=8;}
  if(mode==4)h.buffer.host_visible=false;
  if(mode==5)h.m_pending_writes.emplace_back(address,address+4);
  uint64_t value=0;
  Check(!h.ExactCompleted(64,size,&value)&&h.m_scheduler.waits.empty(),
        "exact wait admitted a current writer, invalid view, pending publication or page with no benefit");
  std::printf("{\"case\":\"exact_wait_refused_%d\",\"status\":\"pass\"}\n",mode);
 }
}

void NoncoherentCases() {
 for (unsigned mode=0;mode<7;++mode) {
  Harness h;
  Setup(h);
  h.buffer.coherent=false;
  const auto requested=Buffer::Base+64;
  auto& atom=h.m_graphics.physical_device_properties.limits.nonCoherentAtomSize;
  if(mode==1) h.Write(72,0x777,42); // Same atom, different scalar.
  if(mode==2) h.Write(72,0x777,41); // Same atom, already submitted.
  if(mode==3) h.Write(72,0x777,41); // Memo replay must never wait.
  if(mode==4) atom=0;
  if(mode==5) atom=96;
  if(mode==6) h.m_pending_writes.emplace_back(requested+8,requested+12);
  const auto dirty=h.Dirty();
  uint32_t got=0;
  const bool success=h.TryReadShaderBytesBeforePagePublication(requested,&got,4,mode!=3);
  Check(success==(mode==0 || mode==2),"wrong atom readiness admission");
  Check(h.Dirty()==dirty&&h.publications.empty(),"atom read changed the guest page");
  if(success) {
   Check(got==0x12345678 && h.buffer.invalidations==std::vector<std::pair<uint64_t,uint64_t>>{{64,64}},
         "atom read returned wrong bytes or invalidated the wrong range");
   Check(h.m_scheduler.waits==(mode==2?std::vector<uint64_t>{41}:std::vector<uint64_t>{}),
         "atom read waited for the wrong writer");
  } else {
   Check(h.m_scheduler.waits.empty() && h.buffer.invalidations.empty(),"refused atom had side effects");
  }
  std::printf("{\"case\":\"noncoherent_atom_%u\",\"status\":\"pass\"}\n",mode);
 }
}

void NativeSrtCases() {
 Harness legacy,candidate;
 constexpr uint32_t first=0,second=0xa123456bu;
 for (auto* h:{&legacy,&candidate}) {
  h->Write(64,first,42);
  h->Write(68,second,42);
 }
 legacy.OldRead(64,8);
 const auto dirty=candidate.Dirty();
 auto captured=candidate.CaptureNativeShaderTable(Buffer::Base+64,8);
 Check(captured && candidate.m_scheduler.waits.empty() && candidate.m_scheduler.current==42,
       "native snapshot submitted or waited on the writer");
 Check(candidate.Dirty()==dirty && candidate.publications.empty(),"snapshot published or cleared guest ownership");
 candidate.Write(68,0xdeadbeefu,42); // Same tick, later in queue order.
 candidate.m_scheduler.Wait(42);
 const auto words=captured->buffer->native.data()+captured->offset;
 Check(std::memcmp(words,legacy.backing.data()+64,8)==0,"native snapshot saw a later guest overwrite");
 candidate.Write(64,1,43);
 candidate.m_next_native_srt_slot=0;
 const auto another=candidate.CaptureNativeShaderTable(Buffer::Base+64,8);
 Check(another && another->offset!=captured->offset,"live snapshot overwritten on pool wrap");
 std::puts("{\"case\":\"native_snapshot_same_tick_zero_wait\",\"status\":\"pass\"}");

 for (int mode=0;mode<5;++mode) {
  Harness h;
  h.Write(64,first,mode==0?41:42);
  if (mode!=1) h.Write(68,second,mode==0?41:42);
  if (mode==2) h.m_texture_cache.overlap=true;
  if (mode==3) h.m_scheduler.outstanding=true;
  if (mode==4) h.buffer.is_deleted=true;
  Check(!h.CaptureNativeShaderTable(Buffer::Base+64,8) && !h.m_native_srt_buffer &&
        h.m_scheduler.waits.empty(),"unsafe GPU snapshot admitted");
  std::printf("{\"case\":\"native_snapshot_refused_%d\",\"status\":\"pass\"}\n",mode);
 }
}

int main(int argc,char** argv){
 try{
  setenv("KYTY_DS_BVH_SRT_COHERENCE","1",1);
  unsetenv("KYTY_DS_SCALAR_READBACK");
  if(argc>1 && std::string_view(argv[1])=="--scalar-consumer"){
   setenv("KYTY_DS_SCALAR_READBACK","1",1);
   Harness h; Setup(h); h.m_scheduler.Wait(42);
   const auto dirty=h.Dirty(); const auto backing=h.backing; uint32_t got=0;
   Check(!h.TryReadShaderBytesBeforePagePublication(Buffer::Base+64,&got,4,false),"clean validator bypassed publication");
   Check(!h.ExactCompleted(64,4,&got),"completed page must use normal publication even with scalar option");
   Check(h.Dirty()==dirty && h.backing==backing,"refused scalar read changed backing or ownership");
   h.OldRead(64,4); Check(h.Back(64)==0x12345678 && h.Dirty().empty(),"completed page was not published");
   Harness pending; Setup(pending,0x12345678,41);
   Check(pending.ExactCompleted(64,4,&got) && got==0x12345678,
         "scalar option lost its earlier submitted-writer fast path");
   Check(pending.m_scheduler.waits==std::vector<uint64_t>{41},"scalar waited for the later page writer");
   pending.OldRead(64,4); Check(pending.Back(64)==got,"later publication differs");
   std::puts("{\"case\":\"scalar_consumer\",\"status\":\"pass\"}");return 0;
  }
  unsetenv("KYTY_DS_SRT_COMPLETED_READ");
  unsetenv("KYTY_DS_SRT_WAIT_EXACT_WRITER");
  unsetenv("KYTY_DS_SRT_NONCOHERENT_READ");
  if(argc>1&&std::string_view(argv[1])=="--native-srt"){
   NativeSrtCases();
   return 0;
  }
  if(argc>1&&std::string_view(argv[1])=="--noncoherent"){
   setenv("KYTY_DS_SRT_NONCOHERENT_READ","1",1);
   setenv("KYTY_DS_SRT_WAIT_EXACT_WRITER","1",1);
   NoncoherentCases();
   return 0;
  }
  if(argc>1&&std::string_view(argv[1])=="--submitted-writer"){
   setenv("KYTY_DS_SRT_WAIT_EXACT_WRITER","1",1);
   SubmittedWriterCases();
   return 0;
  }
  if(argc>1){
   if(std::string_view(argv[1])=="--disabled")setenv("KYTY_DS_SRT_COMPLETED_READ","0",1);
   else unsetenv("KYTY_DS_BVH_SRT_COHERENCE");
   Harness h;Setup(h);uint32_t value=0;
   Check(!h.ExactCompleted(64,4,&value),"disabled configuration admitted");
   Check(h.m_scheduler.waits.empty()&&h.publications.empty(),"disabled configuration had effects");
   std::printf("{\"case\":\"%s\",\"status\":\"pass\"}\n",std::string_view(argv[1])=="--disabled"?"configuration_opt_out":"configuration_other_title");
   return 0;
  }
  for(uint32_t value:{0u,0x12345678u,0xffffffffu})for(int mode=0;mode<3;++mode)CoreCase(value,mode==1,mode==2);
  {
   Harness h;Setup(h);uint32_t word=0;
   Check(!FastReadForKernel(h,Buffer::Base+64,&word,4)&&h.m_scheduler.waits.empty(),
         "the default branch/specialization reader entered the ordinary SRT shortcut");
   h.OldRead(64,4);
   Check(h.Back(64)==0x12345678&&h.m_scheduler.waits==std::vector<uint64_t>{42},
         "the default reader lost full publication");
   std::puts("{\"case\":\"kernel_default_read_keeps_publication\",\"status\":\"pass\"}");
  }
  {
   Harness h;Setup(h);uint32_t word=0;
   Check(FastReadForKernel(h,Buffer::Base+64,&word,4,ShaderResourceRead::OrdinaryScalar)&&
             word==0x12345678&&h.m_scheduler.waits.empty()&&h.publications.empty(),
         "the ordinary reader lost access to already completed bytes");
   std::puts("{\"case\":\"kernel_ordinary_scalar_uses_exact_bytes\",\"status\":\"pass\"}");
  }
  for(int reason=0;reason<22;++reason){
   static constexpr const char* names[]={
    "own_writer_unfinished","own_write_unstamped","noncoherent_allocation",
    "unmappable_allocation","pending_buffer_publication","partial_gpu_ownership",
    "guest_fault_excluded","cross_page_request","missing_or_pruned_writer",
    "priority_callback_outstanding","deleted_buffer","missing_owner",
    "targeted_disabled","shader_retick_disabled","non_gpu_thread","pipeline_enabled",
    "page_not_gpu_owned","null_destination","empty_request","oversized_request",
    "nonresident_page","recorder_created"};
   Harness h;Setup(h);uint32_t got=0xffffffff;uint64_t offset=64,size=4;bool explicit_srt=true;void* destination=&got;
   switch(reason){
    case 0:h.SetWriteTick(Buffer::Base+64,Buffer::Base+68,41);break;
    case 1:h.m_pending_writes.emplace_back(Buffer::Base+64,Buffer::Base+68);break;
    case 2:h.buffer.coherent=false;break;
    case 3:h.buffer.host_visible=false;break;
    case 4:h.pending_publication=true;h.m_scheduler.publications.emplace_back(40,[&h]{h.backing[64]=0xfe;});break;
    case 5:size=8;break;
    case 6:explicit_srt=false;break;
    case 7:offset=4094;break;
    case 8:h.m_write_ticks.erase(Buffer::Base+64);break;
    case 9:h.m_scheduler.outstanding=true;break;
    case 10:h.buffer.is_deleted=true;break;
    case 11:h.m_page_table[Buffer::Base>>Harness::PageTable::kPageBits]=0;break;
    case 12:h.m_targeted_readback=false;break;
    case 13:h.retick=false;break;
    case 14:GuestGpu::on_gpu=false;break;
    case 15:GpuPipeline::enabled=true;break;
    case 16:h.m_memory_tracker.UnmarkRegionAsGpuModified(Buffer::Base,4096);break;
    case 17:destination=nullptr;break;
    case 18:size=0;break;
    case 19:size=65;break;
    case 20:offset=16384;break;
    case 21:GpuPipeline::created=true;break;
   }
   const auto before=h.backing;const auto dirty=h.Dirty();
   Check(!h.ExactCompleted(offset,size,destination,explicit_srt),"negative control admitted");
   Check(h.backing==before&&h.Dirty()==dirty&&h.publications.empty()&&h.m_scheduler.waits.empty(),"refusal had side effects");
   if(reason==4){h.OldRead(64,4);Check(h.Back(64)==0x12345678,"older pending publication overwrote latest data");}
   GuestGpu::on_gpu=true;GpuPipeline::enabled=false;GpuPipeline::created=false;
   std::printf("{\"case\":\"%s\",\"status\":\"pass\"}\n",names[reason]);
  }
  {
   Harness h;Setup(h);h.m_scheduler.Wait(42);uint32_t got;
   Check(!h.ExactCompleted(64,4,&got),"no-unnecessary-wait case must retain old publication");
   h.OldRead(64,4);Check(h.Back(64)==0x12345678,"completed page baseline value");
   std::puts("{\"case\":\"page_already_complete\",\"status\":\"pass\"}");
  }
  {
   Harness h;Setup(h);uint32_t got=0;
   Check(h.TryReadShaderBytesBeforePagePublication(Buffer::Base+64+Kernel::AddressFold::kFoldSize,&got,4),"folded exact address refused");
   Check(got==0x12345678,"folded exact address wrong value");
   Check(!h.TryReadShaderBytesBeforePagePublication(UINT64_MAX-1,&got,4),"wrapped address admitted");
   Check(!h.TryReadShaderBytesBeforePagePublication(Kernel::AddressFold::kFoldSize-1,&got,4),"cross-fold span admitted");
   std::puts("{\"case\":\"folded_and_invalid_spans\",\"status\":\"pass\"}");
  }
  {
   Harness h;Setup(h);uint32_t got;
   const auto before=h.backing;const auto dirty=h.Dirty();
   for(int i=0;i<16;++i)Check(h.ExactCompleted(64,4,&got)&&got==0x12345678,"repeated exact read changed value");
   Check(h.backing==before&&h.Dirty()==dirty&&h.publications.empty()&&h.m_scheduler.waits.empty(),"repeated read changed ownership");
   h.m_scheduler.Wait(42);
   Check(!h.ExactCompleted(64,4,&got),"completed page did not stop repeated inspection");
   h.OldRead(64,4);
   Check(h.Dirty().empty()&&!h.m_memory_tracker.IsRegionGpuModified(Buffer::Base,4096),"completed page retained dirty");
   std::puts("{\"case\":\"repeated_then_complete\",\"status\":\"pass\"}");
  }
  {
   Harness baseline,candidate;
   for(int i=0;i<16;++i){baseline.Write(64+i*4,100+i,40);candidate.Write(64+i*4,100+i,40);}
   baseline.Write(192,0xabcdef12,42);candidate.Write(192,0xabcdef12,42);
   std::array<uint32_t,16> got{};
   baseline.OldRead(64,64);
   Check(candidate.ExactCompleted(64,64,got.data()),"64 byte completed read refused");
   Check(std::memcmp(got.data(),baseline.backing.data()+64,64)==0,"64 byte value differs");
   Check(candidate.m_scheduler.waits.empty()&&candidate.publications.empty(),"64 byte read had side effects");
   std::puts("{\"case\":\"completed_64_bytes\",\"status\":\"pass\"}");
  }
  {
   Harness h;h.Write(64,0x12345678,40);h.Write(192,0xabcdef12,40);
   h.SetWriteTick(Buffer::Base+320,Buffer::Base+324,42);
   h.m_pending_writes.emplace_back(Buffer::Base+384,Buffer::Base+388);
   uint32_t got;
   Check(!h.ExactCompleted(64,4,&got),"clean neighbors falsely counted as dirty writer");
   h.OldRead(64,4);Check(h.m_scheduler.waits.empty()&&h.Back(64)==0x12345678,"clean-neighbor fallback wrong");
   std::puts("{\"case\":\"clean_neighbor_writer_excluded\",\"status\":\"pass\"}");
  }
  {
   Harness h;Setup(h);h.m_pending_writes.emplace_back(Buffer::Base+192,Buffer::Base+196);uint32_t got;
   Check(h.ExactCompleted(64,4,&got)&&got==0x12345678,"pending neighbor incorrectly blocks exact completed read");
   Check(h.m_pending_writes.size()==1,"pending neighbor stamp changed");
   std::puts("{\"case\":\"pending_neighbor_retained\",\"status\":\"pass\"}");
  }
  {
   Harness h;Setup(h);std::ranges::fill(h.buffer.native,0);
   // JoinOverlap records a copy into a replacement native buffer and marks
   // the whole old buffer pending, even though its old writer had completed.
   h.m_pending_writes.emplace_back(Buffer::Base,Buffer::Base+4096);
   h.m_scheduler.gpu.emplace_back(42,[&h]{
    const uint32_t value=0x12345678;std::memcpy(h.buffer.native.data()+64,&value,4);
   });
   uint32_t got;
   Check(!h.ExactCompleted(64,4,&got),"replacement buffer copy was read before completion");
   h.OldRead(64,4);
   Check(h.Back(64)==0x12345678&&h.m_scheduler.waits==std::vector<uint64_t>{42},"replacement copy fallback lost its wait");
   std::puts("{\"case\":\"pending_buffer_migration\",\"status\":\"pass\"}");
  }
  PublishedScalarTableCase();
  std::puts("readback dependency repro: default controls passed; modeled GPU, no device timing");
 }catch(const std::exception& e){std::fprintf(stderr,"FAIL: %s\n",e.what());return 1;}
}
