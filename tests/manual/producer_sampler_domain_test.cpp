#include "graphics/host_gpu/renderer/ProducerSamplerDomain.h"
#include <cassert>
#include <cstdio>
#include <set>
using namespace Libs::Graphics::ProducerSamplerDomain;
namespace Cert=Libs::Graphics::ExactModuloCertificate;
static uint32_t Reference(uint32_t i,uint32_t p,uint32_t corr,uint32_t lane,uint32_t words,uint32_t prefix){
 const uint32_t seed=lane+corr;const auto q=uint32_t((uint64_t{seed}*i)/4294967296ull);auto x=uint32_t(i-uint32_t(uint64_t{q}*p));for(int c=0;c<2;++c)if(x>=p)x-=p;
 const uint32_t address=uint32_t(uint64_t{x}*4u)+prefix;if(address<prefix||address>UINT32_MAX-3u||address+3u>=prefix+words*4u)return Zero;return (address-prefix)/4u;
}
static Domain Oracle(uint32_t p,uint32_t first,uint32_t words,uint64_t& reads){
 const auto seeds=Cert::BoundSeeds(p);std::set<uint32_t> corrections;
 for(uint64_t s=seeds.low;s<=seeds.high;++s){const auto neg=uint32_t(uint64_t{uint32_t(0u-p)}*s);corrections.insert(uint32_t((uint64_t{neg}*s)/4294967296ull));}
 std::set<IndexTuple> all;IndexTuple base{};base.fill(Zero);all.insert(base);
 for(uint32_t start=0;start<4;){const auto end=std::min(4u,start+32u-(first+start)%32u);std::set<IndexTuple> group;
  for(auto corr:corrections){std::array<std::set<uint32_t>,4> choices;
   for(uint64_t s=seeds.low;s<=seeds.high;++s)for(auto w=start;w<end;++w){const auto x=Reference(first+w,p,corr,uint32_t(s),words,0);assert(x==Reference(first+w,p,corr,uint32_t(s),words,252));choices[w].insert(x);++reads;}
   std::set<IndexTuple> partial{base};for(auto w=start;w<end;++w){std::set<IndexTuple> next;for(auto t:partial)for(auto x:choices[w]){t[w]=x;next.insert(t);}partial=std::move(next);}group.insert(partial.begin(),partial.end());}
  std::set<IndexTuple> next;for(auto t:all)for(auto g:group){for(auto w=start;w<end;++w)t[w]=g[w];next.insert(t);}all=std::move(next);start=end;}
 return {all.begin(),all.end()};
}
int main(){uint64_t reads=0,domains=0,tuples=0;size_t max=0;
 for(uint32_t n:{180u,796u}){std::vector<uint32_t> source(n);for(uint32_t i=0;i<n;++i)source[i]=0xa5a50000u+i;
  std::vector<uint32_t> offsets{40,48,62,168};if(n==796)offsets.insert(offsets.end(),{170,180,792});
  for(auto first:offsets)for(uint32_t p=2;p<=n;++p){const auto& actual=Get(p,first,n);const auto expected=Oracle(p,first,n,reads);assert(actual==expected);assert(!actual.empty());const auto table=Mirror(source,actual);
   for(auto t:expected){Descriptor d{};for(auto w=0u;w<4;++w)if(t[w]!=Zero)d[w]=source[t[w]];const auto i=Find(table,d);assert(i!=UINT32_MAX&&table[i]==d);++tuples;}
   Descriptor writable{};
   const bool null_or_unique = table.size()==2 && table.front()==Descriptor{};
   assert(NullOrUnique(source,actual,writable)==null_or_unique);
   if(null_or_unique)assert(writable==table.back());
   for(uint32_t w=0;w<4;++w){auto miss=table.front();miss[w]^=0x01000000u;assert(Find(table,miss)==UINT32_MAX);}max=std::max(max,table.size());++domains;}}
 const std::array<uint32_t,8> source{1,2,3,4,1,2,3,5};
 const IndexTuple null{Zero,Zero,Zero,Zero};
 Descriptor untouched{10,11,12,13};
 const auto sentinel=untouched;
 assert(!NullOrUnique(source,Domain{null,{0,1,2,3},{4,5,6,7}},untouched) && untouched==sentinel);
 assert(!NullOrUnique(source,Domain{null,{0,1,2,8}},untouched) && untouched==sentinel);
 assert(Get(1,40,180).empty()&&Get(797,40,796).empty()&&Get(2,794,796).empty());std::printf("domains=%llu oracle_reads=%llu complete_tuples=%llu max_candidates=%zu\n",(unsigned long long)domains,(unsigned long long)reads,(unsigned long long)tuples,max);
}
