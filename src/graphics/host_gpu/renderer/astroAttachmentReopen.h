#pragma once
#include <cstdint>

namespace Libs::Graphics::AstroAttachmentReopen {
// Same-layout attachment transitions can omit a barrier while a render scope
// remains open. They cannot imply a dependency between distinct scopes.
// Do not add a barrier when Transit already emitted one for the attachment.
template<class Access>
constexpr Access MissingScope(bool enabled, uint64_t before, uint64_t after,
                              Access requested, Access attachment_writes) noexcept {
    return enabled && before == after && static_cast<bool>(requested & attachment_writes)
        ? requested : Access{};
}
// This is recording metadata, not render-pass identity. A second draw in the
// same scope must not split it merely because the attachment was already used.
template<class State>
constexpr void IgnoreScope(State& state) noexcept {
    state.astro_reopen_access = {};
}
} // namespace Libs::Graphics::AstroAttachmentReopen
