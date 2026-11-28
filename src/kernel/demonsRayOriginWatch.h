#pragma once
#include "kernel/demonsRayAssetWitness.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>

namespace Libs::LibKernel::DemonsRayOriginWatch {
namespace W=DemonsRayAssetWitness;
// Observed #768-770 source row 2279 at offset 0x473800 in MiB-aligned
// mappings in the 12..16 GiB band. One 4 KiB page per MiB, not the entire
// allocation. This geometry selects candidates, not their identity.
constexpr uint64_t Low=0x300000000ull,High=0x400000000ull,Align=1ull<<20,Page=4096;
constexpr uint64_t RowOffset=(2279ull*W::RowBytes)&(Align-1),PageOffset=RowOffset&~(Page-1);
constexpr size_t Slots=(High-Low)/Align;
constexpr uint32_t ArmBudget=4096;
static_assert(RowOffset==0x73800&&PageOffset==0x73000&&RowOffset+W::RowBytes==PageOffset+Page);
constexpr bool CandidatePage(uint64_t a){return a>=Low&&a<High&&(a&(Align-1))>=PageOffset&&(a&(Align-1))<PageOffset+Page;}
constexpr bool CandidateRow(uint64_t a){return CandidatePage(a)&&(a&(Align-1))==RowOffset;}
constexpr uint64_t PageOf(uint64_t a){return a&~(Page-1);}
constexpr uint64_t RowOf(uint64_t a){return (a&~(Align-1))+RowOffset;}
constexpr size_t Index(uint64_t a){return (a-Low)/Align;}
template<class F> void ForPages(uint64_t start,uint64_t bytes,F&& f){
    if(!bytes||start>UINT64_MAX-bytes||start>=High||start+bytes<=Low)return;
    const auto begin=std::max(start,Low),end=std::min(start+bytes,High);
    for(uint64_t p=(begin&~(Align-1))+PageOffset;p<end;p+=Align){
        if(p+Page>begin)f(p,begin<=p&&p+Page<=end);
    }
}
inline bool Enabled(){
#if defined(__ANDROID__)
    static const bool on=[] {const char* s=std::getenv("KYTY_DS_MATRIX");return s&&s[0]=='8'&&s[1]=='\0';}();
    return on;
#else
    return false;
#endif
}
struct Mapping {
    uint64_t physical=0,base=0,size=0;
    uint32_t protection=0,alias_count=0;
    bool writable=false;
    std::array<uint64_t,16> aliases{};
    W::Row words{};
};
struct FaultContext {
    uint64_t rip=0,source=0;
    uint32_t code_bytes=0,stack_bytes=0,source_bytes=0;
    bool guest_instruction=false;
    std::array<uint64_t,16> gpr{};
    std::array<uint8_t,32> code{};
    std::array<uint8_t,64> stack{};
    W::Row source_words{};
};
inline thread_local const FaultContext* fault_context=nullptr;
struct ContextScope {
    const FaultContext* prev;
    explicit ContextScope(const FaultContext* p):prev(fault_context){fault_context=p;}
    ~ContextScope(){fault_context=prev;}
};
enum class Reason:uint32_t {NoWritePermission,InitialReference,ArmBudget,Armed,WriteFault,KernelWrite,ProtectionChange,Unmap,Shutdown};
inline const char* Name(Reason r){
    switch(r){
    case Reason::NoWritePermission:return "no_write_permission";
    case Reason::InitialReference:return "reference_already_at_map";
    case Reason::ArmBudget:return "arm_budget";
    case Reason::Armed:return "armed";
    case Reason::WriteFault:return "first_write_fault";
    case Reason::KernelWrite:return "kernel_write_access";
    case Reason::ProtectionChange:return "guest_protection_change";
    case Reason::Unmap:return "unmap";
    case Reason::Shutdown:return "shutdown";
    }
    return "unknown";
}
struct Record {
    uint64_t generation=0,row=0,map_event=0,release_event=0,fault_address=0;
    Mapping initial{};
    Reason reason=Reason::NoWritePermission;
    bool mapped=false,armed=false,pre_ok=false;
    W::Row pre{};
    FaultContext fault{};
};
struct Stats {uint64_t map_candidates=0,backing_missing=0,armed=0,initial_reference=0,no_write_permission=0,budget_exhausted=0,faults=0,kernel=0,protection=0,unmapped=0,shutdown=0;};
struct Snapshot {Stats stats{};std::optional<Record> record;};
class History {
    mutable std::mutex mutex;
    std::array<std::unique_ptr<Record>,Slots> slots{};
    Stats stats{};
    uint64_t sequence=0;
    template<class Read,class Disarm>
    void Release(Record& r,Reason why,uint64_t fault,const FaultContext* context,Read&& read,Disarm&& disarm){
        if(!r.armed)return;
        // Read via independent backing alias, not via the protected guest VA.
        r.pre_ok=read(r.row,r.pre.data(),W::RowBytes);
        r.reason=why;r.release_event=++sequence;r.fault_address=fault;
        if(context)r.fault=*context;
        disarm(PageOf(r.row),Page);
        r.armed=false;
        switch(why){
        case Reason::WriteFault:++stats.faults;break;
        case Reason::KernelWrite:++stats.kernel;break;
        case Reason::ProtectionChange:++stats.protection;break;
        case Reason::Unmap:++stats.unmapped;break;
        case Reason::Shutdown:++stats.shutdown;break;
        default:break;
        }
    }
public:
    // Called after the real mapping and existing cache protections are installed.
    // Arm/Disarm own precisely one additional existing PageManager write watcher.
    // The mapping lifecycle cancels it before unmap or guest mprotect.
    template<class Describe,class Arm> void Map(uint64_t start,uint64_t size,Describe&& describe,Arm&& arm){
        std::scoped_lock lock{mutex};
        ForPages(start,size,[&](uint64_t page,bool full){
            if(!full)return;
            auto& slot=slots[Index(page)];
            if(slot&&slot->mapped)return;
            ++stats.map_candidates;
            Mapping m;
            const auto row=RowOf(page);
            if(!describe(row,m)){++stats.backing_missing;return;}
            auto r=std::make_unique<Record>();
            r->generation=++sequence;r->map_event=sequence;r->row=row;r->mapped=true;r->initial=m;
            if(W::Hash(m.words)==W::ReferenceHash){r->reason=Reason::InitialReference;++stats.initial_reference;}
            else if(!m.writable){r->reason=Reason::NoWritePermission;++stats.no_write_permission;}
            else if(stats.armed>=ArmBudget){r->reason=Reason::ArmBudget;++stats.budget_exhausted;}
            else {
                arm(page,Page);r->armed=true;r->reason=Reason::Armed;++stats.armed;
            }
            slot=std::move(r);
        });
    }
    template<class Read,class Disarm> bool Fault(uint64_t address,const FaultContext* context,Read&& read,Disarm&& disarm){
        if(!CandidatePage(address))return false;
        std::scoped_lock lock{mutex};
        auto& r=slots[Index(address)];
        if(!r||!r->mapped||!r->armed)return false;
        Release(*r,Reason::WriteFault,address,context,read,disarm);
        return true;
    }
    template<class Read,class Disarm> void Cancel(uint64_t start,uint64_t size,Reason reason,Read&& read,Disarm&& disarm){
        std::scoped_lock lock{mutex};
        ForPages(start,size,[&](uint64_t page,bool){
            auto& r=slots[Index(page)];
            if(!r||!r->mapped)return;
            Release(*r,reason,0,nullptr,read,disarm);
            if(reason==Reason::Unmap||reason==Reason::Shutdown)r->mapped=false;
        });
    }
    Snapshot At(uint64_t row)const{
        std::scoped_lock lock{mutex};
        Snapshot s;s.stats=stats;
        if(CandidateRow(row)){const auto& r=slots[Index(row)];if(r)s.record=*r;}
        return s;
    }
    void Reset(){
        std::scoped_lock lock{mutex};
        // Used only at a new guest-memory lifecycle, after shutdown released all watchers.
        for(auto& r:slots)r.reset();
        stats={};sequence=0;
    }
};
struct Comparison {
    bool same_mapping=false,initial_equal=false,pre_equal=false,current_equal=false,source_equal=false;
    uint32_t source_differences=UINT32_MAX;
};
inline Comparison Compare(const Snapshot& s,const Mapping* current,const W::Row& actual){
    Comparison c;
    if(!s.record||!s.record->mapped||!current||s.record->initial.physical!=current->physical)return c;
    const auto& r=*s.record;c.same_mapping=true;c.initial_equal=r.initial.words==actual;
    c.pre_equal=r.pre_ok&&r.pre==actual;c.current_equal=current->words==actual;
    if(r.reason==Reason::WriteFault&&r.fault.guest_instruction&&r.fault.source_bytes==W::RowBytes){
        c.source_differences=0;
        for(size_t i=0;i<W::RowWords;++i)c.source_differences+=r.fault.source_words[i]!=actual[i];
        c.source_equal=c.source_differences==0;
    }
    return c;
}
inline History history;
}
