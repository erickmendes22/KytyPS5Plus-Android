#pragma once
#include "kernel/addressFold.h"
#include "kernel/demonsRayAssetWitness.h"
#include <fstream>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

namespace Libs::LibKernel::DemonsFileReadHistory {
struct Event {
    uint64_t id=0,begin=0,end=0,file_offset=0;
    std::string path;
};
inline bool Enabled(){
    static const bool enabled=[] {const char* v=std::getenv("KYTY_DS_COLOR_PROBE_TARGETED");
        return v&&v[0]=='1'&&v[1]=='\0';}();
    return enabled;
}
inline bool WitnessEnabled(){
    static const bool enabled=[] {const char* v=std::getenv("KYTY_DS_MATRIX");
        return v&&v[0]=='8'&&v[1]=='\0';}();
    return enabled;
}
struct WitnessHit {
    uint64_t event=0,address=0,file_offset=0;
    std::string path;
    unsigned anchors=0;
    DemonsRayAssetWitness::Row words{},disk_words{};
    bool disk_ok=false;
};
struct WitnessSnapshot {
    uint64_t newest=0,oldest=0,read_bytes=0,scanned_bytes=0,unscanned_bytes=0;
    uint32_t dropped_single=0,dropped_dual=0;
    bool enabled=false;
    std::vector<WitnessHit> hits;
};
inline std::mutex mutex;
inline std::array<Event,4096> events;
inline uint64_t next=0;
inline WitnessSnapshot witness;
inline uint32_t single_hits=0,dual_hits=0;
constexpr uint64_t ScanBudget=8ull<<30u;
inline WitnessSnapshot Snapshot(){
    std::scoped_lock lock{mutex};
    auto s=witness;
    s.enabled=WitnessEnabled();
    s.newest=next;
    s.oldest=next>events.size()?next-events.size()+1:(next?1:0);
    return s;
}
inline void Record(uint64_t address,uint64_t bytes,uint64_t offset,std::string path){
    if(!Enabled()||bytes<2048)return;
    address=Kernel::AddressFold::Fold(address);
    if(address>UINT64_MAX-bytes)return;
    std::scoped_lock lock{mutex};
    const auto id=++next;
    events[(id-1)%events.size()]={id,address,address+bytes,offset,path};
    if(!WitnessEnabled())return;
    namespace W=DemonsRayAssetWitness;
    witness.read_bytes+=bytes;
    const auto scan=std::min(bytes,ScanBudget-witness.scanned_bytes);
    witness.scanned_bytes+=scan;
    witness.unscanned_bytes+=bytes-scan;
    if(!scan)return;
    W::Scan(std::span<const uint8_t>{reinterpret_cast<const uint8_t*>(address),static_cast<size_t>(scan)},
        [&](size_t pos,unsigned anchors,const W::Row& words){
            const bool dual=anchors==3;
            auto& count=dual?dual_hits:single_hits;
            auto& dropped=dual?witness.dropped_dual:witness.dropped_single;
            if(count>=32){++dropped;return true;}
            if(offset>UINT64_MAX-pos)return true;
            WitnessHit h;h.event=id;h.address=address+pos;h.file_offset=offset+pos;
            h.path=path;h.anchors=anchors;h.words=words;
            // Independent read of the underlying file at this exact offset.
            // Never change the guest file handle position.
            if(h.file_offset<=uint64_t{INT64_MAX}-W::RowBytes){
                std::ifstream f(h.path,std::ios::binary);
                if(f.seekg(static_cast<std::streamoff>(h.file_offset))){
                    f.read(reinterpret_cast<char*>(h.disk_words.data()),W::RowBytes);
                    h.disk_ok=f.gcount()==static_cast<std::streamsize>(W::RowBytes);
                }
            }
            witness.hits.push_back(std::move(h));++count;
            return true;
        });
}
inline std::vector<Event> OverlapBefore(uint64_t address,uint64_t bytes,uint64_t ceiling){
    std::vector<Event> result;
    if(!Enabled()||!bytes)return result;
    address=Kernel::AddressFold::Fold(address);
    if(address>UINT64_MAX-bytes)return result;
    std::scoped_lock lock{mutex};
    const auto end=std::min(next,ceiling);
    const auto oldest=next>events.size()?next-events.size()+1:1;
    for(uint64_t id=end;id>=oldest&&id&&result.size()<32;--id){
        const auto& e=events[(id-1)%events.size()];
        if(e.id==id&&e.begin<address+bytes&&e.end>address)result.push_back(e);
    }
    return result;
}
inline std::vector<Event> Overlap(uint64_t address,uint64_t bytes){
    return OverlapBefore(address,bytes,UINT64_MAX);
}
}
