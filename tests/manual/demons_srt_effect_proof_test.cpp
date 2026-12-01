#include "graphics/shader/recompiler/ir/passes/srtEffectProof.h"
#include <cassert>
#include <random>
#include <iostream>
struct Cond { bool present{}; bool IsEmpty() const {return !present;} };
struct Block { Cond condition; std::vector<uint32_t> sources,srt_reads,successors; };
using namespace Libs::Graphics::ShaderRecompiler::IR;
static auto effects(const std::vector<Block>& b,unsigned state,const std::vector<uint8_t>& skip){
    std::vector<unsigned> choices(b.size(),2);for(size_t i=0;i<b.size();++i)if(b[i].condition.present){choices[i]=state%3;state/=3;}
    std::vector<uint8_t> visited(b.size()),active(4);std::vector<uint32_t> p{0},slots;
    while(!p.empty()){auto i=p.back();p.pop_back();if(visited[i])continue;visited[i]=1;auto c=skip[i]?0:choices[i];if(b[i].condition.present&&c<2)p.push_back(b[i].successors[c]);else p.insert(p.end(),b[i].successors.begin(),b[i].successors.end());}
    for(size_t i=0;i<b.size();++i)if(visited[i]){for(auto s:b[i].sources)active[s]=1;slots.insert(slots.end(),b[i].srt_reads.begin(),b[i].srt_reads.end());}
    return std::pair{active,slots};
}
int main(){
    std::vector<Block> b={{{true},{},{},{1,2}},{{false},{0},{},{3}},{{false},{0},{},{3}},{{false},{},{0},{}}};
    auto p=ProveEquivalentSrtGuards(b,4,4);assert(p[0]);b[1].srt_reads={1};b[2].srt_reads={1};assert(!ProveEquivalentSrtGuards(b,4,4)[0]);
    std::mt19937 r(816);unsigned total=0,admitted=0;
    for(unsigned n=0;n<4000;++n){std::vector<Block> g(8);unsigned states=1;for(auto& x:g){x.condition.present=r()%3==0;if(x.condition.present){states*=3;x.successors={uint32_t(r()%8),uint32_t(r()%8)};}else if(r()%2)x.successors={uint32_t(r()%8)};if(r()%3==0)x.sources={uint32_t(r()%4)};if(r()%4==0)x.srt_reads={uint32_t(r()%4)};}auto proof=ProveEquivalentSrtGuards(g,4,4);assert(proof.size()==g.size());for(auto x:proof)admitted+=x;for(unsigned s=0;s<states;++s){assert(effects(g,s,proof)==effects(g,s,std::vector<uint8_t>(g.size())));++total;}}
    std::cout<<total<<" differential cases, "<<admitted<<" guards\n";
}
