#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace Libs::Graphics {
// Sticky negative ownership filter. Hash collisions only refuse optimization.
// Mark every added range before its owner topology is published. No guest
// contents, addresses to mapped storage, or positive authority are retained.
class UntouchedSrtRegions {
public:
    static constexpr uint64_t Shift=16, Bits=1ull<<18, Words=Bits/64;
    static bool Enabled() {
        static const bool enabled=[] {
            const auto* exact=std::getenv("KYTY_DS_SRT_EXACT");
            const auto* coherent=std::getenv("KYTY_DS_SRT_COHERENT");
            return exact && coherent && std::strcmp(exact,"1")==0 && std::strcmp(coherent,"1")==0;
        }();
        return enabled;
    }
    void Mark(uint64_t address,uint64_t bytes) {
        if(!bytes)return;
        if(bytes>UINT64_MAX-address) { m_all.store(true,std::memory_order_release);return; }
        if(m_all.load(std::memory_order_relaxed))return;
        const auto first=address>>Shift,last=(address+bytes-1)>>Shift;
        if(last-first>=Bits-1) { m_all.store(true,std::memory_order_release);return; }
        auto begin=first&(Bits-1);
        const auto count=last-first+1;
        const auto end=begin+count;
        MarkBits(begin,end<Bits?end:Bits);
        if(end>Bits)MarkBits(0,end-Bits);
    }
    [[nodiscard]] bool NeverTouched(uint64_t address,uint64_t bytes) const {
        if(!bytes || bytes>UINT64_MAX-address ||
           (address>>Shift)!=((address+bytes-1)>>Shift) ||
           m_all.load(std::memory_order_acquire))return false;
        const auto bit=(address>>Shift)&(Bits-1);
        return !(m_words[bit/64].load(std::memory_order_acquire)&(uint64_t{1}<<(bit%64)));
    }
private:
    void MarkBits(uint64_t begin,uint64_t end) {
        while(begin<end) {
            const auto word=begin/64, stop=(word+1)*64;
            const auto next=end<stop?end:stop;
            const auto hi=next%64;
            const auto mask=(UINT64_MAX<<(begin%64)) & (hi?((uint64_t{1}<<hi)-1):UINT64_MAX);
            if((m_words[word].load(std::memory_order_relaxed)&mask)!=mask)
                m_words[word].fetch_or(mask,std::memory_order_release);
            begin=next;
        }
    }
    std::array<std::atomic<uint64_t>,Words> m_words{};
    std::atomic<bool> m_all{false};
};
}
