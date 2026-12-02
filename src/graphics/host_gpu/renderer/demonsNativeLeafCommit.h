#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace Libs::Graphics::DemonsNativeLeafCommit {
// These limits are the existing native snapshot allocation's actual capacity.
// They are not conditions on the shader's numeric values.
inline constexpr size_t MaxWords = 32;
inline constexpr size_t MaxFlatWords = 256;

enum class Result { None, Native, Restored, Invalid };

// Each deferred slot was proved to be used exclusively by the GPU. The CPU
// resource walk is already complete. Commit a single GPU snapshot, or restore
// ONLY the deferred scalar values if a real native allocation/ownership failure
// occurs. Never retry resource materialization, nor publish any placeholder.
// A failed capture must not record GPU commands (CaptureNativeShaderWords has
// that contract). A failed read leaves the caller's entire flat table unchanged.
template<class Word, class Capture, class Read>
Result Finish(std::span<uint32_t> flat, std::span<const Word> words,
              Capture capture, Read read) {
    if(words.empty())return Result::None;
    if(flat.empty() || flat.size()>MaxFlatWords || words.size()>MaxWords)return Result::Invalid;
    std::array<bool,MaxFlatWords> used{};
    for(const auto& w:words) {
        if(w.slot>=flat.size() || used[w.slot] || (w.address&3u) || w.address>UINT64_MAX-4u)
            return Result::Invalid;
        used[w.slot]=true;
    }
    if(capture(std::span<const uint32_t>(flat),words))return Result::Native;
    std::array<uint32_t,MaxWords> values{};
    for(size_t i=0;i<words.size();++i)
        if(!read(words[i].address,values[i]))return Result::Invalid;
    for(size_t i=0;i<words.size();++i)flat[words[i].slot]=values[i];
    return Result::Restored;
}
} // namespace Libs::Graphics::DemonsNativeLeafCommit
