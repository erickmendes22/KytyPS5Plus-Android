#pragma once
#include "kernel/demonsRayAssetWitness.h"
#include <atomic>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <memory>
#include <vector>
#include <utility>
#include <algorithm>

namespace Libs::LibKernel::DemonsRayCopyWitness {
namespace W=DemonsRayAssetWitness;
// Actual #768/#769: row 2279, 2048 bytes, MiB-aligned source allocations.
// This is a candidate selector, not a claim of memory identity.
constexpr uint64_t Low=0x300000000ull, High=0x400000000ull;
constexpr uint64_t Align=1ull<<20, Offset=(2279ull*W::RowBytes)&(Align-1);
constexpr size_t Slots=(High-Low)/Align;
constexpr uint64_t Budget=32768;
constexpr size_t MaxRetained=128;
constexpr bool CandidateAddress(uint64_t address){
    return address>=Low&&address<High&&(address&(Align-1))==Offset;
}
constexpr bool CandidateWindow(uint64_t address){
    return address>=Low&&address<High&&(address&(Align-1))>= (Offset&~0xffffull)&&
        (address&(Align-1))< (Offset&~0xffffull)+0x10000ull;
}
constexpr size_t Index(uint64_t address){return (address-Low)/Align;}
inline bool Enabled(){
    static const bool on=[] {const char* s=std::getenv("KYTY_DS_MATRIX");return s&&s[0]=='8'&&s[1]=='\0';}();
    return on;
}
struct Range {uint64_t row=0,source=0;bool full=false;};
template<class F> void ForEach(uint64_t dest,uint64_t src,uint64_t size,F&& f){
    if(!size||dest>UINT64_MAX-size||src>UINT64_MAX-size||dest>=High||dest+size<=Low)return;
    const uint64_t begin=std::max(dest,Low),end=std::min(dest+size,High);
    for(uint64_t row=(begin&~(Align-1))+Offset;row<end;row+=Align){
        if(row+W::RowBytes<=begin)continue;
        const bool full=dest<=row&&row+W::RowBytes<=dest+size;
        f(Range{row,full?src+(row-dest):0,full});
    }
}
struct Entry {
    uint64_t dest=0,src=0,caller=0,begin=0,end=0,copy_dest=0,copy_src=0,copy_size=0;
    bool move=false,overlap=false,before_ok=false,after_ok=false,source_after_ok=false,stable=false;
    W::Row before{},after{},source_after{};
};
struct Stats {uint64_t eligible=0,full=0,partial=0,read_failed=0,skipped=0,retained=0,exhausted=0;};
struct Snapshot {Stats stats{};uint64_t last=0;bool in_flight=false;std::optional<Entry> entry;};
struct Pending {uint64_t dest=0,src=0,caller=0,begin=0,size=0;bool move=false;std::vector<Entry> entries;};
class History {
    struct Slot {uint64_t last=0,latest_begin=0;uint32_t active=0;bool conflicted=false;std::shared_ptr<Entry> entry;};
    mutable std::mutex mutex;
    std::array<Slot,Slots> slots{};
    Stats stats{};
    uint64_t sequence=0;
public:
    template<class Reader> Pending Before(uint64_t dest,uint64_t src,uint64_t size,uint64_t caller,bool move,Reader&& read){
        Pending p; p.dest=dest;p.src=src;p.size=size;p.caller=caller;p.move=move;
        if(!size||dest>UINT64_MAX-size||src>UINT64_MAX-size)return p;
        ForEach(dest,src,size,[&](Range r){
            Entry e;e.dest=r.row;e.src=r.source;e.caller=caller;e.copy_dest=dest;e.copy_src=src;e.copy_size=size;e.move=move;
            e.overlap=dest<src+size&&src<dest+size;
            {
                std::scoped_lock lock{mutex};
                if(!p.begin){p.begin=++sequence;++stats.eligible;}
                e.begin=p.begin;auto& slot=slots[Index(r.row)];
                slot.last=p.begin;slot.latest_begin=p.begin;slot.conflicted=slot.active!=0;++slot.active;
                slot.entry.reset(); // a later partial/unknown writer invalidates a stale candidate
                if(!r.full){++stats.partial;return;}
                if(stats.full>=Budget||p.entries.size()>=128){++stats.skipped;return;}
                ++stats.full;
            }
            e.before_ok=read(e.src,e.before.data(),W::RowBytes);
            p.entries.push_back(std::move(e));
        });
        return p;
    }
    template<class Reader> void After(Pending p,Reader&& read){
        if(!p.begin)return;
        for(auto& e:p.entries){
            e.after_ok=read(e.dest,e.after.data(),W::RowBytes);
            e.source_after_ok=!e.overlap&&read(e.src,e.source_after.data(),W::RowBytes);
            e.stable=e.before_ok&&e.source_after_ok&&e.before==e.source_after;
        }
        std::scoped_lock lock{mutex};
        const uint64_t finish=++sequence;
        ForEach(p.dest,p.src,p.size,[&](Range r){auto& s=slots[Index(r.row)];
            if(s.active)--s.active;
            s.last=finish;
            // Any concurrent writer means that these snapshots cannot establish ordering.
            if(s.latest_begin!=p.begin||s.active||s.conflicted)s.entry.reset();
        });
        for(auto& e:p.entries){
            e.end=finish;auto& s=slots[Index(e.dest)];
            if(!e.before_ok||!e.after_ok)++stats.read_failed;
            const auto hit=[](const W::Row& w){return W::AnchorMask(reinterpret_cast<const uint8_t*>(w.data()))!=0||W::Hash(w)==W::ReferenceHash;};
            if((e.before_ok&&hit(e.before))||(e.after_ok&&hit(e.after))){
                if(s.latest_begin!=p.begin||s.active||s.conflicted)continue;
                if(stats.retained>=MaxRetained){++stats.exhausted;continue;}
                s.entry=std::make_shared<Entry>(std::move(e));++stats.retained;
            }
        }
    }
    void Invalidate(uint64_t dest,uint64_t size){
        std::scoped_lock lock{mutex};
        ForEach(dest,dest,size,[&](Range r){
            auto& s=slots[Index(r.row)];s.last=s.latest_begin=++sequence;
            if(s.active)s.conflicted=true;
            s.entry.reset();++stats.partial;
        });
    }
    Snapshot At(uint64_t address)const{
        std::scoped_lock lock{mutex};Snapshot r;r.stats=stats;
        if(!CandidateAddress(address))return r;
        const auto& s=slots[Index(address)];r.last=s.last;r.in_flight=s.active!=0;
        if(s.entry&&!s.active)r.entry=*s.entry;
        return r;
    }
};
inline History history;
} // namespace Libs::LibKernel::DemonsRayCopyWitness
