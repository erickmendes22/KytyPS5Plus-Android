#pragma once
#include "graphics/host_gpu/renderer/demonsMixedSrtCopy.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace Libs::Graphics::DemonsNativeLeafCommit {
// These limits are the existing native snapshot allocation's actual capacity.
// They are not conditions on the shader's numeric values.
inline constexpr size_t MaxWords = DemonsMixedSrt::MaxWords;
inline constexpr size_t MaxFlatWords = DemonsMixedSrt::MaxFlatWords;

enum class Result { None, Native, Restored, Invalid };

// A later host operand can publish a deferred word. Keep only the remaining
// GPU-owned words; take other values exclusively from proven clean backing.
template<class Word,class Native,class Clean,class Capture>
bool CaptureRemaining(std::span<const uint32_t> flat,std::span<const Word> words,
                      Native native,Clean clean,Capture capture) {
    if(flat.empty() || flat.size()>MaxFlatWords || words.empty() || words.size()>MaxWords)return false;
    std::array<uint32_t,MaxFlatWords> staged{};
    std::copy(flat.begin(),flat.end(),staged.begin());
    std::array<Word,MaxWords> remaining{};
    std::array<bool,MaxFlatWords> used{};
    size_t count=0;
    for(const auto& w:words) {
        if(w.slot>=flat.size() || used[w.slot] || (w.address&3u) || w.address>UINT64_MAX-4u)return false;
        used[w.slot]=true;
        if(native(w.address))remaining[count++]=w;
        else if(!clean(w.address,staged[w.slot]))return false;
    }
    return count && capture(std::span<const uint32_t>(staged.data(),flat.size()),
                            std::span<const Word>(remaining.data(),count));
}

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
    if(flat.empty() || words.size()>MaxWords)return Result::Invalid;
    // A larger host flat table must not turn a recoverable capacity limit
    // into a failed draw. Validate all slot identities before any read.
    for(size_t i=0;i<words.size();++i) {
        const auto& w=words[i];
        if(w.slot>=flat.size() || (w.address&3u) || w.address>UINT64_MAX-4u)return Result::Invalid;
        for(size_t j=0;j<i;++j)if(words[j].slot==w.slot)return Result::Invalid;
    }
    if(flat.size()<=MaxFlatWords && capture(std::span<const uint32_t>(flat),words))return Result::Native;
    std::array<uint32_t,MaxWords> values{};
    for(size_t i=0;i<words.size();++i)
        if(!read(words[i].address,values[i]))return Result::Invalid;
    for(size_t i=0;i<words.size();++i)flat[words[i].slot]=values[i];
    return Result::Restored;
}
// For the measured mixed consumer, a refused leaf is not a reason to
// synchronously restore all the other SSA-proven GPU-only words.
// Reads can publish other dirty ranges, so recheck all remaining leaves
// after every repair. Publish neither partial results nor placeholder words.
template<class Word,class Native,class Capture,class Read>
Result FinishSelective(std::span<uint32_t> flat,std::span<const Word> words,
                       Native native,Capture capture,Read read) {
    if(words.empty())return Result::None;
    if(flat.empty() || words.size()>MaxWords)return Result::Invalid;
    for(size_t i=0;i<words.size();++i) {
        const auto& w=words[i];
        if(w.slot>=flat.size() || (w.address&3u) || w.address>UINT64_MAX-4u)return Result::Invalid;
        for(size_t j=0;j<i;++j)if(words[j].slot==w.slot)return Result::Invalid;
    }
    if(flat.size()>MaxFlatWords)return Finish<Word>(flat,words,capture,read);
    std::array<uint32_t,MaxFlatWords> staged{};
    std::copy(flat.begin(),flat.end(),staged.begin());
    std::array<bool,MaxWords> repaired{};
    std::array<Word,MaxWords> remaining{};
    for(;;) {
        bool changed=false;
        size_t count=0;
        for(size_t i=0;i<words.size();++i) {
            if(repaired[i])continue;
            const auto& w=words[i];
            if(native(w.address)) {remaining[count++]=w;continue;}
            if(!read(w.address,staged[w.slot]))return Result::Invalid;
            repaired[i]=true;
            changed=true;
        }
        if(changed)continue;
        if(count && capture(std::span<const uint32_t>(staged.data(),flat.size()),
                            std::span<const Word>(remaining.data(),count)))return Result::Native;
        // Capacity or allocation refusal: restore only outstanding words.
        for(size_t i=0;i<count;++i)
            if(!read(remaining[i].address,staged[remaining[i].slot]))return Result::Invalid;
        std::copy_n(staged.begin(),flat.size(),flat.begin());
        return Result::Restored;
    }
}
} // namespace Libs::Graphics::DemonsNativeLeafCommit
