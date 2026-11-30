#pragma once
#include <cstdint>
namespace Libs::Graphics::YoteiComputeCompilerPolicy {
// Exact device/version/binary identity from the 57a727b v39 crash.
[[nodiscard]] constexpr bool Conservative(bool title,bool turnip,uint32_t device,
                                           uint32_t version,uint64_t binary,bool enabled) {
    return title && turnip && enabled && device==0x44050a31u &&
           version==0x06863063u && binary==0x893be9ac57030913ull;
}
}
