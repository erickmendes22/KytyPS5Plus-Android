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
// This is recording metadata, not render-pass identity. A second draw in the
// same scope must not split it merely because the attachment was already used.
template<class State>
constexpr void IgnoreScope(State& state) noexcept {
    state.astro_reopen_access = {};
}
} // namespace Libs::Graphics::AstroAttachmentReopen
