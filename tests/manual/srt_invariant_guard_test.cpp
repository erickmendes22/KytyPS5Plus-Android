#include "graphics/shader/recompiler/ir/passes/srtInvariantGuards.h"
#include "graphics/host_gpu/renderer/srtCleanPageProof.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <random>
#include <set>
using Libs::Graphics::ShaderRecompiler::IR::CompileInvariantSrtGuards;
struct Condition { bool empty=true; bool IsEmpty() const {return empty;} };
struct Block { Condition condition; std::vector<uint32_t> successors,sources,srt_reads; };
struct Output { std::set<uint32_t> sources,slots,resource_blocks; bool operator==(const Output&) const=default; };
static Output Walk(const std::vector<Block>& graph,const std::vector<int>& choice,const std::vector<uint8_t>& skip) {
    Output result; std::vector<uint8_t> seen(graph.size()); std::vector<uint32_t> pending{0};
    while (!pending.empty()) {
        const auto i=pending.back();pending.pop_back();if(seen[i]) continue;
        seen[i]=1;
        const auto& b=graph[i]; result.sources.insert(b.sources.begin(),b.sources.end());result.slots.insert(b.srt_reads.begin(),b.srt_reads.end());
        if(!b.sources.empty()||!b.srt_reads.empty()) result.resource_blocks.insert(i);
        const auto c=b.condition.empty?-1:(!skip.empty() && skip[i]?0:choice[i]);
        if(c<0)pending.insert(pending.end(),b.successors.begin(),b.successors.end());else pending.push_back(b.successors[c]);
    }
    return result;
}
int main(){
    std::vector<Block> diamond(5);diamond[0]={{false},{1,2},{},{} };diamond[1].successors={3};diamond[2].successors={3};diamond[3].sources={7};diamond[3].srt_reads={4};diamond[3].successors={4};
    auto skip=CompileInvariantSrtGuards(diamond);assert(skip[0]);diamond[1].sources={8};assert(!CompileInvariantSrtGuards(diamond)[0]);diamond[1].sources.clear();diamond[1].successors={1};assert(!CompileInvariantSrtGuards(diamond)[0]);diamond[1].successors={99};assert(CompileInvariantSrtGuards(diamond).empty());
    std::mt19937 rng(814);uint64_t cases=0,skipped=0;for(unsigned n=2;n<=40;n++)for(unsigned trial=0;trial<500;trial++){
        std::vector<Block> graph(n);for(unsigned i=0;i<n;i++){auto& b=graph[i];b.condition.empty=(rng()%3==0);unsigned count=b.condition.empty?rng()%3:2;for(unsigned j=0;j<count;j++)b.successors.push_back(trial%2?rng()%n:i+1<n?i+1+rng()%(n-i-1):i);if(rng()%5==0)b.sources.push_back(i);if(rng()%5==0)b.srt_reads.push_back(i);}
        auto skip=CompileInvariantSrtGuards(graph);skipped+=std::count(skip.begin(),skip.end(),1);for(unsigned draw=0;draw<16;draw++){std::vector<int> choices(n);for(auto& c:choices)c=int(rng()%3)-1;assert(Walk(graph,choices,{})==Walk(graph,choices,skip));cases++;}
    }
    Libs::Graphics::SrtCleanPageProof p;int probes=0;bool clean=true;auto probe=[&]{++probes;return clean;};
    assert(!p.Prove(0x1000,1,1,probe)&&probes==0);assert(p.Prove(0x1000,1,1,probe)&&probes==1);for(int i=0;i<100;i++)assert(p.Prove(0x1000,1,1,probe));assert(probes==1);
    clean=false;assert(!p.Prove(0x1000,2,1,probe));assert(!p.Prove(0x1000,2,1,probe)&&probes==2);for(int i=0;i<100;i++)assert(!p.Prove(0x1000,2,1,probe));assert(probes==2);clean=true;assert(!p.Prove(0x1000,2,2,probe));assert(p.Prove(0x1000,2,2,probe)&&probes==3);
    assert(!p.Prove(0x41000,2,2,probe));assert(!p.Prove(0x1000,2,2,probe));
    std::printf("%llu graph/output comparisons, %llu invariant guards; epoch/collision/refusal controls passed\n",(unsigned long long)cases,(unsigned long long)skipped);
}
