#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>
namespace Libs::Graphics::ShaderRecompiler::IR {
// All ternary outcomes: exact active sources and ordered SRT reads.
// Caller excludes control Phi. Over-budget or malformed plans refuse.
template<class Blocks>
std::vector<uint8_t> ProveEquivalentSrtGuards(const Blocks& blocks,size_t sources,size_t slots){
    constexpr size_t Limit=8;
    if(blocks.empty()||blocks.size()>256||sources>256||slots>256)return {};
    std::vector<uint32_t> guards;std::vector<int> guard_index(blocks.size(),-1);
    size_t edges=0,effects=0;
    for(size_t i=0;i<blocks.size();++i){
        const auto& b=blocks[i];edges+=b.successors.size();effects+=b.sources.size()+b.srt_reads.size();
        if(edges>1024||effects>1024)return {};
        for(auto s:b.successors)if(s>=blocks.size())return {};
        for(auto s:b.sources)if(s>=sources)return {};
        for(auto s:b.srt_reads)if(s>=slots)return {};
        if(!b.condition.IsEmpty()){
            if(b.successors.size()!=2||guards.size()==Limit)return {};
            guard_index[i]=static_cast<int>(guards.size());guards.push_back(i);
        }
    }
    struct Effect{std::vector<uint8_t> active;std::vector<uint32_t> reads;bool operator==(const Effect&)const=default;};
    size_t count=1;for(size_t i=0;i<guards.size();++i)count*=3;
    std::vector<Effect> outcomes;outcomes.reserve(count);
    std::vector<uint8_t> reached(blocks.size());std::vector<uint32_t> pending;pending.reserve(edges+1);
    for(size_t state=0;state<count;++state){
        std::fill(reached.begin(),reached.end(),0);pending.clear();pending.push_back(0);
        unsigned choices[Limit]{};size_t v=state;
        for(size_t i=0;i<guards.size();++i){choices[i]=v%3;v/=3;}
        while(!pending.empty()){
            auto i=pending.back();pending.pop_back();if(reached[i])continue;reached[i]=1;
            const auto& b=blocks[i];const auto gi=guard_index[i];
            if(gi>=0&&choices[gi]<2)pending.push_back(b.successors[choices[gi]]);
            else pending.insert(pending.end(),b.successors.begin(),b.successors.end());
        }
        Effect e;e.active.resize(sources);
        for(size_t i=0;i<blocks.size();++i)if(reached[i]){
            for(auto s:blocks[i].sources)e.active[s]=1;
            e.reads.insert(e.reads.end(),blocks[i].srt_reads.begin(),blocks[i].srt_reads.end());
        }
        outcomes.push_back(std::move(e));
    }
    std::vector<uint8_t> result(blocks.size());size_t stride=1;
    for(auto guard:guards){
        bool equal=true;
        for(size_t i=0;i<count&&equal;++i)if((i/stride)%3==0)
            equal=outcomes[i]==outcomes[i+stride]&&outcomes[i]==outcomes[i+2*stride];
        result[guard]=equal;stride*=3;
    }
    return result;
}
}
