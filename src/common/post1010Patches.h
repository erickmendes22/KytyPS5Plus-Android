#pragma once
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <utility>

namespace Common::Post1010 {
constexpr bool On(const char* value) noexcept {
    return value && value[0] == '1' && value[1] == '\0';
}
// UFC-only production path. No retired environment switch can enable it in DS.
constexpr bool ApprovedUfc(bool ufc, bool ds) noexcept { return ufc && !ds; }
inline bool ApprovedUfc() {
    static const bool v = ApprovedUfc(On(std::getenv("KYTY_UFC6_PERF")), On(std::getenv("KYTY_DS_PERF")));
    return v;
}
inline bool LazySrt() { return ApprovedUfc(); }
inline bool LazyDraw() { return ApprovedUfc(); }
constexpr bool LazyCleanAllowed(bool approved, bool diagnostic, bool clean_reader,
                                bool own_scratch, bool control, bool dispatch_counts) noexcept {
    return approved && !diagnostic && clean_reader && own_scratch && control && !dispatch_counts;
}
constexpr bool EagerClean(bool lazy, bool capture, bool strict) noexcept { return !lazy || capture || strict; }
template<class T, class... Args>
T& Ensure(std::optional<T>& value, Args&&... args) {
    if (!value) value.emplace(std::forward<Args>(args)...);
    return *value;
}
template<class Json>
Json EmptyContainer(bool lazy, bool array) {
    return lazy ? Json() : array ? Json::array() : Json::object();
}
template<class Json>
Json& RestoreContainer(Json& value, bool lazy, bool array) {
    if (lazy && value.is_null()) value = array ? Json::array() : Json::object();
    return value;
}
} // namespace Common::Post1010
