#pragma once
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <utility>

namespace Common::Post1010 {
constexpr bool On(const char* value) noexcept {
    return value && value[0] == '1' && value[1] == '\0';
}
inline bool Ds() { static const bool v = On(std::getenv("KYTY_DS_PERF")); return v; }
inline bool Ufc() { static const bool v = On(std::getenv("KYTY_UFC6_PERF")); return v; }
inline bool Ufc63() { static const bool v = Ufc() && On(std::getenv("KYTY_POST1010_UFC63")); return v; }
inline bool Ds16() { static const bool v = Ds() && On(std::getenv("KYTY_POST1010_DS16")); return v; }
inline bool LazySrt() { static const bool v = (Ds() || Ufc()) && On(std::getenv("KYTY_POST1010_LAZY_SRT")); return v; }
inline bool LazyDraw() { static const bool v = (Ds() || Ufc()) && On(std::getenv("KYTY_POST1010_LAZY_DRAW")); return v; }
inline bool ColdMemo() { static const bool v = Ufc() && On(std::getenv("KYTY_POST1010_COLD_MEMO")); return v; }
inline bool DsProducerPrefilter() { static const bool v = Ds() && On(std::getenv("KYTY_POST1010_DS_PREFILTER")); return v; }
constexpr bool EagerClean(bool lazy, bool capture, bool strict) noexcept { return !lazy || capture || strict; }
constexpr bool RetainProducerShape(uint32_t words, bool measured) noexcept {
    return words == 4 || words == 180 || words == 796 || measured;
}
constexpr uint32_t ColdCooldown(bool patch, bool local_exact, uint32_t hits, uint32_t baseline) noexcept {
    return patch && local_exact && hits == 0 ? 8192u : baseline;
}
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
