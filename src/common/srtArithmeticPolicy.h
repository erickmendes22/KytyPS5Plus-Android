#pragma once

namespace Common::SrtArithmeticPolicy {
constexpr bool Enabled(const char* value) noexcept {
    return value != nullptr && value[0] == '1' && value[1] == '\0';
}
constexpr bool ShouldPrepare(const char* ds, const char* ufc, const char* exact) noexcept {
    return Enabled(ds) || (Enabled(ufc) && Enabled(exact));
}
} // namespace Common::SrtArithmeticPolicy
