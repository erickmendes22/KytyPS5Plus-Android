#pragma once
#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"
#include "graphics/shader/recompiler/ir/Reg.h"
#include <algorithm>
#include <cstdint>
#include <unordered_set>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {
// Only direct read-only buffer DWORD0 is rebasable. Every other root
// and its transitive dependencies stay in the exact key. The bytes in the
// existing SRT read log are still validated by the original readers.
class ExactBufferBaseReplay {
public:
    struct Patch { uint32_t buffer, word; };
    void Compile(const ResourcePlan& p) {
        mask = 0; patches.clear();
        if (!p.resource_tracking_complete || !p.srt_plan_complete ||
            p.capture_specialization_reads || p.requires_specialization_memory ||
            !p.source_reads.empty() || !p.control_flow.empty() || p.bindless_images ||
            p.uniform_fill.fill.words || p.uniform_fill.fill.kind != UniformFillKind::None ||
            !p.selector_keys.empty() || p.shader_hash == 0xbcbcc6ba1e68c974ull) return;
        const auto n = p.descriptor_sources.size();
        if (std::ranges::any_of(p.descriptor_sources, [](const auto& d) { return d.indirect_descriptor.has_value(); })) return;
        std::vector<uint8_t> sources(n, 0);
        auto reject = [&](uint32_t s) { if (s < n) sources[s] = 2; };
        for (const auto& b : p.info.buffers) {
            if (b.source >= n) return;
            if (b.written || b.atomic || !b.read || b.image_alias != BufferResource::NoImageAlias ||
                b.indirect_root != BufferResource::NoIndirectBuffer) reject(b.source);
            else if (!sources[b.source]) sources[b.source] = 1;
        }
        for (const auto& i : p.info.images) reject(i.source);
        for (const auto& s : p.info.samplers) reject(s.source);
        auto word = [&](Value v) -> uint32_t {
            const auto* i = v.Resolve().TryInstruction();
            if (!i || i->GetOpcode() != ValueOpcode::GetUserData || i->NumArgs() != 1 ||
                i->Arg(0).GetType() != Type::ScalarReg) return UINT32_MAX;
            const auto r = RegIndex(i->Arg(0).ScalarRegister());
            return r >= p.user_data_base && r - p.user_data_base < 64u ? r - p.user_data_base : UINT32_MAX;
        };
        uint64_t blocked = 0;
        std::unordered_set<const Inst*> seen;
        auto visit = [&](auto&& self, Value v) -> void {
            const auto* i = v.Resolve().TryInstruction();
            if (!i || !seen.insert(i).second) return;
            const auto r = word(v);
            if (r < 64u) { blocked |= uint64_t{1} << r; return; }
            for (size_t a = 0; a < i->NumArgs(); ++a) self(self, i->Arg(a));
        };
        for (size_t s = 0; s < n; ++s) {
            const auto& d = p.descriptor_sources[s];
            if (d.dword_count > d.dwords.size()) return;
            for (uint32_t j = 0; j < d.dword_count; ++j) {
                if (sources[s] == 1 && d.dword_count == 4 && j == 0 && word(d.dwords[j]) < 64u) continue;
                visit(visit, d.dwords[j]);
            }
        }
        for (const auto& r : p.srt_reads) visit(visit, r.value);
        for (auto v : p.uniform_fill.values) visit(visit, v);
        visit(visit, p.uniform_fill.pattern_size); visit(visit, p.uniform_fill.element_count);
        for (uint32_t i = 0; i < p.info.buffers.size(); ++i) {
            const auto s = p.info.buffers[i].source;
            const auto& d = p.descriptor_sources[s];
            if (sources[s] != 1 || d.dword_count != 4) continue;
            const auto r = word(d.dwords[0]);
            if (r >= 64u || (blocked & (uint64_t{1} << r))) continue;
            patches.push_back({i, r}); mask |= uint64_t{1} << r;
        }
    }
    [[nodiscard]] uint64_t Mask() const { return mask; }
    [[nodiscard]] bool EnabledFor(std::span<const uint32_t> ud) const {
        return mask && ud.size() < 64u && (mask >> ud.size()) == 0;
    }
    [[nodiscard]] bool Validate(const ResourceSnapshot& s, std::span<const uint32_t> ud) const {
        if (!EnabledFor(ud) || s.native_srt || s.ds_transition_descriptor.captured ||
            !s.specialization_reads.empty() || !s.bindless_heaps.empty() || s.uniform_fill.words) return false;
        for (const auto& p : patches) {
            if (p.buffer >= s.buffers.size()) return false;
            const auto& d = s.buffers[p.buffer];
            const auto low = ud[p.word];
            // Reject normalized/invalid descriptors and null transitions.
            // Preserve the only base-dependent specialization: 16B alignment.
            if (d.dword_count != 4u || (d.dwords[3] >> 30u) != 0u ||
                !(d.dwords[0] || (d.dwords[1] & 0xffffu)) ||
                !(low || (d.dwords[1] & 0xffffu)) ||
                ((low & 15u) == 0u) != ((d.dwords[0] & 15u) == 0u)) return false;
        }
        return true;
    }
    // Call only after Validate and exact replay. The stored snapshot stays
    // immutable; an already installed output can be patched in place.
    bool Apply(ResourceSnapshot& s, std::span<const uint32_t> ud) const {
        bool changed = false;
        for (const auto& p : patches) {
            auto& low = s.buffers[p.buffer].dwords[0];
            changed |= low != ud[p.word];
            low = ud[p.word];
        }
        return changed;
    }
private:
    uint64_t mask = 0;
    std::vector<Patch> patches;
};
}
