#pragma once
#include <cstdint>
#include <string_view>
namespace Libs::Graphics::YoteiComputeCompilerPolicy {
inline constexpr uint64_t StallGuest = 0x9d041667a02720e3ull;
inline constexpr uint64_t StallOriginal = 0x26ef2a947333ba9eull;
inline constexpr uint64_t StallReduced = 0x722e48e906efbe71ull;

// Exact device/version/binary identity from the 57a727b v39 crash.
[[nodiscard]] constexpr bool Conservative(bool title,bool turnip,uint32_t device,
                                           uint32_t version,uint64_t binary,bool enabled) {
    return title && turnip && enabled && device==0x44050a31u &&
           version==0x06863063u && binary==0x893be9ac57030913ull;
}
[[nodiscard]] constexpr bool GameHubDriver(bool title, bool turnip, uint32_t device,
        uint32_t version, std::string_view binary, bool enabled) {
    return title && turnip && enabled && device==0x44050a31u &&
        version==0x06802063u && binary=="custom-fnv64:1d6856d878bbf55d:d9ce60";
}

// Exact crash witness from 4b35521, not a global driver/compiler policy.
[[nodiscard]] constexpr bool GameHubWitness(bool title,bool turnip,uint32_t device,
        uint32_t version,std::string_view binary,uint64_t guest,bool enabled) {
    return guest == 0xa893be6e5bb32506ull &&
        GameHubDriver(title, turnip, device, version, binary, enabled);
}

[[nodiscard]] constexpr bool GameHubCompilerStall(bool title, bool turnip, uint32_t device,
        uint32_t version, std::string_view binary, uint64_t guest, bool enabled) {
    return guest == StallGuest && GameHubDriver(title, turnip, device, version, binary, enabled);
}
}
