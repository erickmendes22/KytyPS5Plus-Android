#include "graphics/host_gpu/renderer/demonsNativeLeafCommit.h"
#include <algorithm>
#include <bit>
#include <cassert>
#include <cstdio>
#include <numeric>
#include <random>
#include <vector>
using namespace Libs::Graphics::DemonsNativeLeafCommit;
struct Word {uint64_t address;uint32_t slot;};
int main() {
    std::mt19937 rng(880);
    std::array<uint32_t,MaxFlatWords> slots{};
    std::iota(slots.begin(),slots.end(),0u);
    std::array<uint32_t,MaxFlatWords> memory{};
    uint64_t cases=0,restored=0,native=0,read_words=0;
    for(size_t n=1;n<=MaxWords;++n)for(unsigned i=0;i<4000;++i){
        for(auto& x:memory)x=rng();
        auto flat=memory,expected=flat,delivered=flat;
        std::shuffle(slots.begin(),slots.end(),rng);
        std::vector<Word> words;
        for(size_t w=0;w<n;++w){
            const auto index=rng()%memory.size();
            words.push_back({uint64_t(index)*4,slots[w]});
            expected[slots[w]]=memory[index];flat[slots[w]]=0;
        }
        const bool can_capture=i%2==0;
        unsigned captures=0,reads=0;
        const auto result=Finish(std::span<uint32_t>(flat),std::span<const Word>(words),
            [&](auto source,auto deferred){++captures;if(!can_capture)return false;
                std::ranges::copy(source,delivered.begin());
                for(const auto& w:deferred)delivered[w.slot]=memory[w.address/4];
                return true;},
            [&](uint64_t address,uint32_t& value){++reads;value=memory[address/4];return true;});
        assert(captures==1);
        if(can_capture){assert(result==Result::Native&&delivered==expected&&reads==0);++native;}
        else{assert(result==Result::Restored&&flat==expected&&reads==n);++restored;read_words+=reads;}
        ++cases;
    }
    std::array<uint32_t,3> flat{11,0,0};auto original=flat;
    std::array<Word,2> words{{{4,1},{8,2}}};unsigned captures=0,reads=0;
    auto refuse_capture=[&](auto,auto){++captures;return false;};
    auto refuse_second=[&](uint64_t,uint32_t& value){value=73;return ++reads==1;};
    assert(Finish(std::span<uint32_t>(flat),std::span<const Word>(words),refuse_capture,refuse_second)==Result::Invalid);
    assert(flat==original&&captures==1&&reads==2);
    captures=reads=0;words[1].slot=1;
    assert(Finish(std::span<uint32_t>(flat),std::span<const Word>(words),refuse_capture,refuse_second)==Result::Invalid);
    assert(captures==0&&reads==0&&flat==original);
    words[1].slot=3;
    assert(Finish(std::span<uint32_t>(flat),std::span<const Word>(words),refuse_capture,refuse_second)==Result::Invalid);
    assert(captures==0&&reads==0);
    assert(Finish(std::span<uint32_t>(flat),std::span<const Word>{},refuse_capture,refuse_second)==Result::None);
    std::vector<uint32_t> large(MaxFlatWords+8,0);
    const std::array<Word,1> extra{{{4,static_cast<uint32_t>(large.size()-1)}}};
    captures=reads=0;
    const auto read_extra=[&](uint64_t,uint32_t& value){++reads;value=123;return true;};
    assert(Finish(std::span<uint32_t>(large),std::span<const Word>(extra),refuse_capture,read_extra)==Result::Restored);
    assert(captures==0&&reads==1&&large.back()==123);
    // Measured 0x16 selective recovery: one invalidated leaf must not
    // force the other still-owned leaves to be synchronously restored.
    for(unsigned mask=0;mask<256;++mask) {
        std::array<uint32_t,8> actual{},want{},seen{};
        std::array<Word,8> leaves{};
        for(unsigned j=0;j<8;++j){leaves[j]={4ull*j,j};want[j]=0xc0010000u+j;}
        unsigned actual_reads=0;
        const auto result=FinishSelective(std::span<uint32_t>(actual),std::span<const Word>(leaves),
            [&](uint64_t address){return !(mask&(1u<<(address/4)));},
            [&](auto source,auto deferred){std::ranges::copy(source,seen.begin());
                for(const auto& leaf:deferred) {
                    seen[leaf.slot]=want[leaf.address/4];
                }
                return true;
            },
            [&](uint64_t address,uint32_t& out){++actual_reads;out=want[address/4];return true;});
        assert(actual_reads==static_cast<unsigned>(std::popcount(mask)));
        if(mask==255){assert(result==Result::Restored&&actual==want);}
        else{assert(result==Result::Native&&seen==want);}
    }
    std::printf("cases=%llu native=%llu restored=%llu restored_words=%llu\n",(unsigned long long)cases,(unsigned long long)native,(unsigned long long)restored,(unsigned long long)read_words);
}
