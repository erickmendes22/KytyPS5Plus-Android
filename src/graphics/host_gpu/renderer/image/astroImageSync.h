#pragma once

namespace Libs::Graphics::AstroImageSync {
// A layout discard does not discard prior accesses. An alternate backing can
// have different last-access scopes per layer; the last aggregate update is
// not necessarily a superset of them.
template<class Scope, class States>
constexpr Scope OverwriteScope(Scope aggregate, const States& subresources) {
    for (const auto& state : subresources) {
        aggregate.pl_stage |= state.pl_stage;
        aggregate.access_mask |= state.access_mask;
    }
    return aggregate;
}

// No barrier means all earlier same-layout accesses remain outstanding.
// Keep their stages until a real barrier consumes them.
template<class Stage>
constexpr Stage UnbarrieredStages(Stage previous, Stage next) {
    return previous | next;
}
} // namespace Libs::Graphics::AstroImageSync
