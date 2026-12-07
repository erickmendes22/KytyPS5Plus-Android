#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace Libs::Graphics::AstroCrashEvidence {
constexpr bool EnabledFor(bool astro, std::string_view driver) noexcept {
    return astro && (driver == "custom-fnv64:1d6856d878bbf55d:d9ce60" ||
                     driver == "custom-fnv64:077db5d9fc02ac2f:66b870");
}
// The order is CPU recording order, not GPU execution order. Only the instrumented
// draw/dispatch sites are represented; barriers, transfers and internal work are not.
enum class Kind : uint32_t { Draw = 1, Dispatch = 2, DispatchIndirect = 3 };
struct OpStamp {
    uint64_t submit{}, shader{}, pixel{}, args_address{};
    Kind kind{};
    uint32_t x{}, y{}, z{}, path{}; // draw: count/instances/mesh route; CS: groups/route
};
template <class T, std::size_t N> class Tail {
    static_assert(N > 0);
    std::array<T, N> stamps{};
    std::size_t next{}, size{};
    uint64_t total{};
public:
    void Clear() noexcept { next = size = 0; total = 0; }
    void Push(const T& stamp) noexcept {
        stamps[next] = stamp;
        next = (next + 1) % N;
        if (size < N) ++size;
        ++total;
    }
    std::size_t Size() const noexcept { return size; }
    uint64_t Total() const noexcept { return total; }
    bool Truncated() const noexcept { return total > size; }
    const T& At(std::size_t i) const noexcept { return stamps[(next + N - size + i) % N]; }
};
using Ops = Tail<OpStamp, 16>;
struct SubmissionStamp {
    uint64_t tick{}, submit{}, arg4{};
    uint32_t op{}, arg0{}, arg1{}, arg2{}, arg3{}, work{};
    int32_t result{};
    Ops ops{};
};
using History = Tail<SubmissionStamp, 64>;
inline bool MissingAfter(const History& history, uint64_t completed) noexcept {
    return history.Size() && history.At(0).tick > completed && history.At(0).tick - completed > 1;
}
} // namespace Libs::Graphics::AstroCrashEvidence
