#pragma once
#include <cstdint>

namespace Libs::Graphics::AstroAttachmentReopen {
// Track the coverage of each selected subresource, not the image-wide
// barrier stamp. A barrier on one layer cannot cover a skipped layer.
template<class Access>
struct Coverage {
    Access missing {};
    uint32_t selected = 0;
    uint32_t barriered = 0;
    constexpr void Observe(bool emitted, Access requested, Access attachment_writes) noexcept {
        ++selected;
        if (emitted) {
            ++barriered;
        } else if (static_cast<bool>(requested & attachment_writes)) {
            missing |= requested;
        }
    }
    constexpr bool Mixed() const noexcept {
        return barriered != 0 && barriered < selected && static_cast<bool>(missing);
    }
};
// The old aggregate dependency may already cover a missed layer through
// another attachment. Distinguish that control from an actual added scope.
struct RangeWitness {
    uint64_t address = 0, version = 0, tick = 0, frame = 0, shader = 0;
    uint32_t base_level = 0, levels = 0, base_layer = 0, layers = 0;
    uint32_t selected = 0, barriered = 0;
    bool operator==(const RangeWitness&) const = default;
};
struct PassEvidence {
    RangeWitness sample {};
    uint64_t old_access = 0;
    uint32_t ranges = 0, multi = 0, mixed = 0;
    template<class Access>
    constexpr void Observe(const Coverage<Access>& c, RangeWitness w) noexcept {
        if (!c.selected) return;
        const bool is_multi = c.selected > 1;
        const bool is_mixed = c.Mixed();
        if (!ranges || (is_multi && !multi) || (is_mixed && !mixed)) {
            w.selected = c.selected;
            w.barriered = c.barriered;
            sample = w;
        }
        if (!c.barriered) old_access |= static_cast<uint64_t>(c.missing);
        ++ranges;
        multi += is_multi;
        mixed += is_mixed;
    }
    constexpr uint64_t Added(uint64_t actual) const noexcept { return actual & ~old_access; }
    bool operator==(const PassEvidence&) const = default;
};
// This is recording metadata, not render-pass identity. A second draw in the
// same scope must not split it merely because the attachment was already used.
template<class State>
constexpr void IgnoreScope(State& state) noexcept {
    state.astro_reopen_access = {};
    state.astro_reopen_evidence = {};
}
} // namespace Libs::Graphics::AstroAttachmentReopen
