#pragma once
#include <cstdint>

namespace Common::SrtArithmeticPolicy {
constexpr bool Enabled(const char* value) noexcept {
    return value != nullptr && value[0] == '1' && value[1] == '\0';
}
constexpr bool AstroSerial(const char* astro, const char* option) noexcept {
    return Enabled(astro) && (option == nullptr || Enabled(option));
}
constexpr bool ShouldPrepare(const char* ds, const char* ufc, const char* exact,
                             const char* astro = nullptr, const char* astro_option = nullptr) noexcept {
    return Enabled(ds) || (Enabled(ufc) && Enabled(exact)) || AstroSerial(astro, astro_option);
}
constexpr uint32_t ColdCooldown(bool local_exact, uint32_t hits) noexcept {
    return local_exact && hits == 0 ? 1024u : 128u;
}
} // namespace Common::SrtArithmeticPolicy
