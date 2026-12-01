#pragma once
#include <cstdint>
namespace Libs::Graphics::GpuHangCapturePolicy {
inline constexpr uint32_t Unknown=UINT32_MAX;
// A slot belongs to its original submit until the completed timeline
// proves that its GPU writes have retired.
constexpr bool CanReuse(uint64_t owner,uint64_t completed) {
    return owner==0 || owner<=completed;
}
constexpr bool HasBreadcrumb(uint32_t crumb,uint32_t queries) {
    return crumb!=Unknown && crumb<queries;
}
}
