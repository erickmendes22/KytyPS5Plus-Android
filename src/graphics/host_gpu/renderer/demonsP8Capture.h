#pragma once
#include "common/emulatorConfig.h"
#include "graphics/host_gpu/renderer/demonsP8CapturePolicy.h"
#include "graphics/host_gpu/renderer/demonsCausalMatrix.h"
#include <atomic>
#include <deque>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <span>
#include <vector>
#include <algorithm>
#include <nlohmann/json.hpp>

namespace Libs::Graphics::DemonsP8Capture {
inline std::atomic<bool> available{false};
inline std::atomic<int32_t> target{-1};
inline std::atomic<bool> stopped{false};
inline std::atomic<bool> evidence_started{false};
inline std::atomic<bool> boundary_reached{false};
// All boundary and foreground recording is serialized by the render context
// mutex. Release/acquire publishes the first real consumer's identity.
inline uint64_t boundary_submit=0,boundary_version=0,boundary_owner=0,boundary_order=0;
inline DemonsP8CapturePolicy::SustainedDark dark_selection;
inline bool EvidenceFrame(int32_t frame){
    if (!available.load() || stopped.load()) return false;
    const auto f=target.load();
    return f>0&&frame>=f-1&&frame<=f;
}
inline bool BeginEvidence(int32_t frame){
    if(!EvidenceFrame(frame))return false;
    evidence_started.store(true);
    return true;
}
inline bool ProducerFrame(int32_t frame){
    return available.load()&&DemonsP8CapturePolicy::ProducerFrame(frame,target.load(),boundary_reached.load(),stopped.load());
}
inline bool MarkBoundary(int32_t frame,uint32_t queue,uint64_t submit,uint64_t owner,uint64_t version,uint64_t order){
    if(!EvidenceFrame(frame)||frame!=target.load()||queue!=0||boundary_reached.load())return false;
    boundary_submit=submit;boundary_owner=owner;boundary_version=version;boundary_order=order;
    boundary_reached.store(true);
    return true;
}
inline nlohmann::json Boundary(){
    if(!boundary_reached.load())return nullptr;
    return {{"frame",target.load()},{"queue",0},{"submit",boundary_submit},
        {"owner",boundary_owner},{"version",boundary_version},{"write_order",boundary_order}};
}
inline constexpr const char* Layer="VK_LAYER_LUNARG_gfxreconstruct";
inline bool Requested() {
#ifdef __ANDROID__
    return DemonsCausalMatrix::Mode()==DemonsCausalMatrix::Trace &&
        Config::GetShaderDumpFolder().filename()=="ds-lighting-dumps";
#else
    return false;
#endif
}
inline std::filesystem::path Folder(){return Config::GetShaderDumpFolder()/"p8-reference";}
// The guest fetcher records original packet bytes before dispatch/predication,
// separately from renderer use markers. QueueRecord carries this identity to
// the recorder thread. A budget failure is explicit; an incomplete census
// must never authorize prefix equality.
inline thread_local uint64_t current_packet=0;
inline std::mutex packet_mutex;
inline uint64_t packet_serial=0,packet_bytes=0;
inline bool packet_overflow=false;
inline constexpr uint64_t PacketBudget=16ull*1024*1024;
struct PacketScope {
    uint64_t old;
    explicit PacketScope(uint64_t id):old(current_packet){current_packet=id;}
    ~PacketScope(){current_packet=old;}
    PacketScope(const PacketScope&)=delete;
    PacketScope& operator=(const PacketScope&)=delete;
};
inline bool WritePacketLocked(const nlohmann::json& j){
    if(packet_overflow)return false;
    const auto row=j.dump()+'\n';
    std::ofstream out(Folder()/"guest-packets.jsonl",std::ios::app);
    if(row.size()>PacketBudget-packet_bytes||!out){
        packet_overflow=true;
        if(out)out<<"{\"kind\":\"incomplete\",\"reason\":\"guest_packet_budget_or_io\"}\n";
        return false;
    }
    out<<row;
    if(!out){packet_overflow=true;return false;}
    packet_bytes+=row.size();
    return true;
}
inline uint64_t RecordGuestPacket(int32_t frame,uint64_t submit,uint64_t stream,
    uint64_t address,uint32_t offset,uint32_t depth,std::span<const uint32_t> words,
    uint32_t declared){
    if(!EvidenceFrame(frame)||words.empty())return 0;
    std::scoped_lock lock(packet_mutex);
    if(packet_overflow)return 0;
    const auto id=++packet_serial;
    const nlohmann::json j={{"kind","packet"},{"id",id},{"frame",frame},
        {"submit",submit},{"stream",stream},{"address",address},{"offset",offset},
        {"depth",depth},{"declared",declared},{"words",std::vector<uint32_t>(words.begin(),words.end())}};
    return WritePacketLocked(j)?id:0;
}
inline void RecordPacketOutcome(uint64_t id,const char* outcome,uint32_t consumed,
    std::span<const uint32_t> skipped={}){
    if(!id)return;
    std::scoped_lock lock(packet_mutex);
    WritePacketLocked({{"kind","outcome"},{"id",id},{"outcome",outcome},{"consumed",consumed},
        {"skipped",std::vector<uint32_t>(skipped.begin(),skipped.end())}});
}
// Preserve the original command buffer containing the count-table reset. The
// recorder can run behind the CP, so never reread its guest address at pin time.
struct CountCommandBuffer {
    uint64_t submit, address;
    uint32_t reset_offset, size_dw;
    std::vector<uint32_t> words;
    std::vector<std::array<uint64_t,2>> issued;
    std::vector<std::array<uint64_t,2>> skipped;
};
inline std::deque<CountCommandBuffer> count_commands;
inline std::mutex count_command_mutex;
inline void RememberCountCommands(uint64_t submit, uint32_t offset, std::span<const uint32_t> words) {
    std::scoped_lock lock(count_command_mutex);
    const auto address = reinterpret_cast<uint64_t>(words.data());
    if (!count_commands.empty() && count_commands.back().address == address &&
        count_commands.back().submit == submit) return;
    if (count_commands.size() == 32) count_commands.pop_front();
    auto& row = count_commands.emplace_back(CountCommandBuffer{submit,address,offset,
        static_cast<uint32_t>(words.size()),{},{},{}});
    if (words.size() <= 65536) row.words.assign(words.begin(),words.end());
}
inline void CountDispatchOffset(uint64_t submit,uint64_t address,uint32_t offset,uint64_t shader_address,bool skipped) {
    std::scoped_lock lock(count_command_mutex);
    for(auto it=count_commands.rbegin();it!=count_commands.rend();++it) {
        if(it->submit!=submit || it->address!=address) continue;
        auto& offsets=skipped?it->skipped:it->issued;
        if(offsets.size()<it->words.size()) offsets.push_back({offset,shader_address});
        break;
    }
}
inline nlohmann::json CountCommands(uint64_t submit) {
    std::scoped_lock lock(count_command_mutex);
    nlohmann::json rows=nlohmann::json::array();
    for (const auto& row:count_commands) if (row.submit==submit)
        rows.push_back({{"address",row.address},{"reset_offset",row.reset_offset},
            {"size_dw",row.size_dw},{"words",row.words},{"issued",row.issued},{"skipped",row.skipped}});
    return rows;
}
inline int32_t count_control_frame=-1;
inline bool CountControl(int32_t frame) {
    return count_control_frame>=0 && frame>=count_control_frame && frame-count_control_frame<=2;
}
inline bool CountBoundary(int32_t frame) {
    const auto selected=target.load();
    return available.load() && selected>=2 && frame>=selected-2 && frame<=selected;
}
inline void Status(const char* state, int32_t frame=-1) {
    std::error_code ec;
    std::filesystem::create_directories(Folder(),ec);
    if(ec)return;
    std::ofstream out(Folder()/"capture-status.json",std::ios::trunc);
    if(out)out<<nlohmann::json{{"schema",1},{"state",state},{"frame",frame},
        {"target_frame",target.load()},{"producer_first_frame",target.load()>0?target.load()-1:-1},
        {"boundary",Boundary()},{"native_replay",false},{"scope","bounded raw observations; not a native replay or guest correctness certificate"}};
}
inline bool Configure(bool present, bool markers) {
#ifdef __ANDROID__
    if(!Requested())return false;
    std::error_code ec;
    // Old captures are never allowed to masquerade as this session's reference.
    std::filesystem::remove_all(Folder(),ec);
    if(ec){Status("cleanup_failed");return false;}
    std::filesystem::create_directories(Folder(),ec);
    if(ec){Status("capture_directory_failed");return false;}
    // Mode F must not synchronously serialize all live Vulkan resources.
    // Raw acquisition remains independent of the layer and debug labels.
    {
        std::scoped_lock lock(count_command_mutex);
        count_commands.clear();
        count_control_frame=-1;
    }
    available.store(true);
    Status("raw_only_armed");
    return DemonsP8CapturePolicy::AttachWholeStateLayer(true,present,markers);
#else
    (void)present;(void)markers;return false;
#endif
}
inline void Observe(int32_t frame,double luminance,uint32_t lit) {
#ifdef __ANDROID__
    if(!available.load())return;
    const int32_t f=target.load();
    if(f>=0){
        if(frame>=f+2&&!stopped.exchange(true))Status("raw_only_complete",frame);
        return;
    }
    // Select on the actual post-processing input, not the earlier
    // layer-zero collapse or the transparent UI. Candidate only.
    // The frame floor avoids the initial boot fade; it is not a proof of a defect.
    if(!dark_selection.Observe(frame,luminance,lit))return;
    int32_t expected=-1;
    if(!target.compare_exchange_strong(expected,frame+2))return;
    Status("raw_only_selected",frame);
#else
    (void)frame;(void)luminance;(void)lit;
#endif
}
inline bool FullFrame(int32_t frame){return available.load()&&!stopped.load()&&target.load()==frame;}
inline bool FlipFrame(int32_t frame){const auto f=target.load();return available.load()&&f>=0&&frame>=f&&frame<=f+1;}
}
