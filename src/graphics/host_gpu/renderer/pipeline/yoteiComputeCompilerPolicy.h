#pragma once
#include <cstdint>
#include <string_view>
#include "graphics/host_gpu/renderer/pipeline/yoteiLargeCompute.h"
namespace Libs::Graphics::YoteiComputeCompilerPolicy {
// Exact device/version/binary identity from the 57a727b v39 crash.
[[nodiscard]] constexpr bool Conservative(bool title,bool turnip,uint32_t device,
                                           uint32_t version,uint64_t binary,bool enabled) {
    return title && turnip && enabled && device==0x44050a31u &&
           version==0x06863063u && binary==0x893be9ac57030913ull;
}
// Exact crash witness from 4b35521, not a global driver/compiler policy.
[[nodiscard]] constexpr bool GameHubWitness(bool title,bool turnip,uint32_t device,
        uint32_t version,std::string_view binary,uint64_t guest,bool enabled) {
    return title && turnip && enabled && device==0x44050a31u &&
        version==0x06802063u && binary=="custom-fnv64:1d6856d878bbf55d:d9ce60" &&
        guest==0xa893be6e5bb32506ull;
}
// Exact 2026-12-02 pipeline compilation stall; preserve the application
// cache so a successful compilation is retained for future launches.
[[nodiscard]] constexpr bool GameHubStall(bool title,bool turnip,uint32_t device,
        uint32_t version,std::string_view binary,uint64_t guest,bool enabled) {
    return title && turnip && enabled && device==0x44050a31u &&
        version==0x06802063u && binary=="custom-fnv64:1d6856d878bbf55d:d9ce60" &&
        guest==YoteiLargeCompute::Guest;
}
}
