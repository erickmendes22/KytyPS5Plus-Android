#pragma once
#include <cstdint>

namespace Libs::Graphics::AstroSrtAuthority {
// An ordinary scalar read is allowed to use the CPU alias only after any
// conflicting buffer publication has completed. An image owner is outside
// this buffer-only contract. Do not select one by address alone.
struct State {
    bool dirty;
    bool pending;
    bool image_owner;
};
enum class Result : uint8_t { Clean, Reconciled, Incomplete };

// Callbacks are evaluated in recorder order. A queued publication may have
// cleared the dirty ledger, so it must be resolved before testing dirty bytes.
// On incomplete ownership the caller keeps its original fallback, never
// calls the new value a validated reference.
template<class Inspect, class Complete, class Publish, class Read>
Result Resolve(Inspect inspect, Complete complete, Publish publish, Read read) {
    auto state = inspect();
    if (state.image_owner) return Result::Incomplete;
    bool reconciled = false;
    if (state.pending) {
        if (!complete()) return Result::Incomplete;
        reconciled = true;
        state = inspect();
        if (state.pending || state.image_owner) return Result::Incomplete;
    }
    if (state.dirty) {
        if (!publish()) return Result::Incomplete;
        reconciled = true;
        state = inspect();
    }
    if (state.dirty || state.pending || state.image_owner || !read())
        return Result::Incomplete;
    return reconciled ? Result::Reconciled : Result::Clean;
}
}
