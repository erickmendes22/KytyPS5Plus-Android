#pragma once
#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"
#include "graphics/shader/recompiler/ir/Reg.h"
#include "common/srtBatchCompare.h"
#include <algorithm>
#include <cstdint>
#include <unordered_set>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {
// Single-root direct SRT tables can move without changing their descriptor
// contents. Only exclude the root SGPR pair when no other use can observe it.
// No cached pointer or GPU-owned byte is ever treated as a clean read.
class ExactSrtRootReplay {
public:
    static constexpr uint64_t AddressMask = 0x0000ffffffffffffull;
    void Compile(const ResourcePlan& p) {
        pair = UINT32_MAX; offsets.clear();
        if (!p.resource_tracking_complete || !p.srt_plan_complete ||
            p.capture_specialization_reads || p.requires_specialization_memory ||
            !p.source_reads.empty() || !p.control_flow.empty() || p.bindless_images ||
            p.uniform_fill.fill.words || p.uniform_fill.fill.kind != UniformFillKind::None ||
            !p.selector_keys.empty() || p.shader_hash == 0xbcbcc6ba1e68c974ull ||
            p.srt_reads.size() < 8 || p.srt_reads.size() > 512 ||
            p.srt_direct_reads.size() != p.srt_reads.size()) return;
        const auto root = p.srt_direct_reads.front().user_pair;
        if (root >= 63u) return;
        std::unordered_set<const Inst*> direct;
        for (size_t k = 0; k < p.srt_reads.size(); ++k) {
            const auto& r = p.srt_direct_reads[k];
            if (!r.inst || r.inst != p.srt_reads[k].value.Resolve().TryInstruction() ||
                r.user_pair != root || r.relative < 0 || r.relative > 1024*1024 ||
                (r.relative & 3u) || p.srt_reads[k].flat_offset >= p.srt_reads.size()) return;
            direct.insert(r.inst);
            offsets.push_back(static_cast<uint32_t>(r.relative));
        }
        std::unordered_set<const Inst*> seen;
        auto independent = [&](auto&& self, Value v) -> bool {
            const auto* i = v.Resolve().TryInstruction();
            if (!i || direct.contains(i) || !seen.insert(i).second) return true;
            const auto op = i->GetOpcode();
            if (op == ValueOpcode::GetUserData) {
                if (i->NumArgs()!=1 || i->Arg(0).GetType()!=Type::ScalarReg) return false;
                const auto r = RegIndex(i->Arg(0).ScalarRegister());
                return r < p.user_data_base || (r-p.user_data_base != root && r-p.user_data_base != root+1u);
            }
            if (op == ValueOpcode::LoadAddressU32 || op == ValueOpcode::ReadConstBuffer ||
                op == ValueOpcode::LoadBufferU32 || op == ValueOpcode::ReadConst ||
                op == ValueOpcode::ReadFirstLane || op == ValueOpcode::Phi) return false;
            for (size_t a=0; a<i->NumArgs(); ++a) if (!self(self,i->Arg(a))) return false;
            return true;
        };
        for (const auto& d : p.descriptor_sources) {
            if (d.indirect_descriptor || d.dword_count > d.dwords.size()) return;
            for (uint32_t j=0; j<d.dword_count; ++j) if (!independent(independent,d.dwords[j])) return;
        }
        for (auto v : p.uniform_fill.values) if (!independent(independent,v)) return;
        if (!independent(independent,p.uniform_fill.pattern_size) ||
            !independent(independent,p.uniform_fill.element_count)) return;
        std::sort(offsets.begin(),offsets.end());
        offsets.erase(std::unique(offsets.begin(),offsets.end()),offsets.end());
        pair = root;
    }
    uint64_t Mask() const { return pair < 63u ? uint64_t{3} << pair : 0; }
    uint64_t Base(std::span<const uint32_t> ud) const {
        if (!Mask() || ud.size() >= 64u || pair+1u >= ud.size()) return 0;
        const auto base = (uint64_t{ud[pair+1u]} << 32u | ud[pair]) & AddressMask;
        if (base < 0x40000u || (base & 3u) || base > AddressMask-3u || offsets.back() > AddressMask-base-3u) return 0;
        return base;
    }
    bool LogEligible(const SrtReadLog& log, const ResourceSnapshot& s, uint64_t base) const {
        if (!base || !Mask() || !log.complete || log.merge_adjacent || !log.producer_samplers.empty() || log.entries.size()<16u ||
            (log.entries.size() & 1u) || s.native_srt || s.ds_transition_descriptor.captured ||
            !s.specialization_reads.empty() || !s.bindless_heaps.empty() || s.uniform_fill.words) return false;
        for (size_t i=0; i<log.entries.size(); i+=2) {
            const auto& m=log.entries[i]; const auto& r=log.entries[i+1];
            if (m.kind != SrtReadLog::Kind::Mapped || r.kind != SrtReadLog::Kind::Ordinary ||
                !m.ok || !r.ok || m.address != r.address || m.bytes != r.bytes ||
                r.address < base || r.address-base > offsets.back() || !r.bytes || r.bytes>64u ||
                (r.bytes&3u) || r.value_offset > log.values.size() || r.bytes > log.values.size()-r.value_offset) return false;
            for (uint32_t j=0; j<r.bytes; j+=4u)
                if (!std::binary_search(offsets.begin(),offsets.end(),static_cast<uint32_t>(r.address-base+j))) return false;
        }
        return true;
    }
    // Scratch plan owns only addresses and offsets, never memory pointers.
    // Refuse a changed page split instead of widening the mapping/ownership proof.
    bool Relocate(const ::Common::SrtBatchCompare::Plan& from, uint64_t old_base,
                  uint64_t new_base, ::Common::SrtBatchCompare::Plan& out) const {
        if (!old_base || !new_base || old_base > AddressMask || new_base > AddressMask ||
            !from.valid || from.groups.empty()) return false;
        out = from;
        auto shift = [&](uint64_t& a,uint32_t bytes) {
            if (a < old_base || a-old_base > AddressMask-new_base || !bytes) return false;
            a = new_base + (a-old_base);
            return bytes-1u <= AddressMask-a;
        };
        for (auto& g : out.groups) {
            if (!shift(g.address,g.bytes) || g.bytes > 4096u-(g.address&4095u)) return false;
        }
        for (auto& p : out.parts) if (!shift(p.address,p.bytes)) return false;
        return true;
    }
private:
    uint32_t pair = UINT32_MAX;
    std::vector<uint32_t> offsets;
};
}
