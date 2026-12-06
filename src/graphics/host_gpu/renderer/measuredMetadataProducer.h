#pragma once
#include <array>
#include <cstdint>
namespace Libs::Graphics::MeasuredMetadataProducer {
// ResolveComputeBufferFill consumes the ORIGINAL guest dimensions. A native
// dispatch using thread dimensions has already been normalized to groups.
constexpr std::array<uint32_t,3> GuestDimensions(bool thread_dimensions,
    std::array<uint32_t,3> normalized, std::array<uint32_t,3> original,
    std::array<uint32_t,3> local) {
    if (!thread_dimensions) return normalized;
    for (unsigned i=0;i<3;++i) {
        if (!local[i] || !original[i] || original[i] % local[i] ||
            original[i]/local[i] != normalized[i]) return {};
    }
    return original;
}
} // namespace Libs::Graphics::MeasuredMetadataProducer
