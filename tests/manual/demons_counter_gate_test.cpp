#include "graphics/host_gpu/renderer/demonsCounterGate.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <vector>
using namespace Libs::Graphics::DemonsCounterGate;
struct Condition{bool conditional=false;bool IsEmpty()const{return !conditional;}};
struct Block{Condition condition;std::vector<uint32_t> successors,sources,srt_reads;};
using Graph=std::vector<Block>;
Graph Decode(){Graph g(24);size_t i=0;for(auto& b:g){b.condition.conditional=CapturedGraph[i++];for(auto* v:{&b.successors,&b.sources,&b.srt_reads}){auto n=CapturedGraph[i++];while(n--)v->push_back(CapturedGraph[i++]);}}assert(i==CapturedGraph.size());return g;}
struct Effects{std::array<bool,8> sources{};std::vector<uint32_t> slots;bool operator==(const Effects&)const=default;};
Effects Walk(const Graph& g,const std::array<int,24>& choices){std::array<bool,24> seen{};std::vector<uint32_t> work{0};while(!work.empty()){auto i=work.back();work.pop_back();if(seen[i])continue;seen[i]=true;const auto& b=g[i];const auto c=choices[i];if(!b.condition.IsEmpty()&&c>=0)work.push_back(b.successors[c]);else work.insert(work.end(),b.successors.begin(),b.successors.end());}Effects e;for(size_t i=0;i<g.size();++i)if(seen[i]){for(auto s:g[i].sources)e.sources[s]=true;e.slots.insert(e.slots.end(),g[i].srt_reads.begin(),g[i].srt_reads.end());}return e;}
int main(){auto g=Decode();assert(MatchesPlan(g,8,101));size_t mutations=0;for(size_t i=0;i<g.size();++i){auto t=g;t[i].condition.conditional=!t[i].condition.conditional;assert(!MatchesPlan(t,8,101));++mutations;for(auto member:{&Block::successors,&Block::sources,&Block::srt_reads})for(size_t j=0;j<(g[i].*member).size();++j){t=g;(t[i].*member)[j]^=1;assert(!MatchesPlan(t,8,101));++mutations;}}assert(!MatchesPlan(g,7,101)&&!MatchesPlan(g,8,100));
 std::array<int,24> choices{};unsigned cases=0;for(unsigned i=0;i<59049;++i){auto v=i;for(size_t j=2;j<g.size();++j)if(!g[j].condition.IsEmpty()){choices[j]=int(v%3)-1;v/=3;}choices[1]=0;auto active=Walk(g,choices);choices[1]=1;auto inactive=Walk(g,choices);choices[1]=-1;auto both=Walk(g,choices);assert(active==both);for(size_t j=0;j<8;++j)assert(!inactive.sources[j]||both.sources[j]);for(auto s:inactive.slots)assert(std::find(both.slots.begin(),both.slots.end(),s)!=both.slots.end());cases+=3;}
 for(unsigned bits=0;bits<128;++bits){Trial t{0x200004};t.deferred=bits&1;t.refused=bits&2;bool walked=bits&4,desc=bits&8,spec=bits&16,owner=bits&32,preserve=bits&64;assert(t.Finish(walked,desc,spec,owner,preserve)==(bits==125));}
 Trial t{0x200004};assert(!t.Defer(false,t.address,4,true));assert(!t.Defer(true,t.address+4,4,true));assert(!t.Defer(true,t.address,8,true));assert(!t.Defer(true,t.address,4,false));assert(!t.deferred);assert(t.Defer(true,t.address,4,true));assert(t.Finish(true,true,true,true,true));t.refused=true;assert(!t.Finish(true,true,true,true,true));
 assert((Range{0x200000,16}.Contains(0x200004,4)));assert((!Range{0x200000,4}.Contains(0x200004,4)));assert(Overlaps({1,16},{16,8}));assert(!Overlaps({1,16},{17,8}));assert(Overlaps({UINT64_MAX-1,4},{4,4}));
 std::printf("%u real graph outcomes, %zu graph mutations, 128 admission combinations, range/refusal controls passed\n",cases,mutations);
}
