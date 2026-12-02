#include "graphics/host_gpu/renderer/demonsMixedSrtCopy.h"
#include <cassert>
#include <iostream>
#include <random>
#include <vector>
#include <numeric>
using namespace Libs::Graphics::DemonsMixedSrt;
using Source = std::array<uint32_t,256>;
int main(){
 std::mt19937 r(817);
 std::array<Source,4> src{};
 for(auto& s:src)for(auto& v:s)v=r();
 size_t cases=0,words=0;
 for(unsigned n=1;n<=32;++n)for(unsigned round=0;round<4000;++round){
  std::array<unsigned,256> slots{};std::iota(slots.begin(),slots.end(),0);if(round%2)std::shuffle(slots.begin(),slots.end(),r);
  std::vector<Word<Source>> in;Source expect{},actual{};for(auto& v:expect)v=r();actual=expect;
  for(unsigned i=0;i<n;++i){auto* b=&src[round%2?r()%src.size():0];auto off=round%2?r()%256:i;in.push_back({b,uint64_t(off)*4,slots[i]});expect[slots[i]]=(*b)[off];}
  std::shuffle(in.begin(),in.end(),r);Plan<Source> p;assert(Build<Source>(in,256,p));
  if(!(round%2))assert(p.count==1);
  for(size_t j=0;j<p.count;++j){const auto& q=p.ranges[j];for(unsigned k=0;k<q.words;++k)actual[q.slot+k]=(*q.source)[q.offset/4+k];}
  assert(expect==actual);++cases;words+=n;
 }
 Plan<Source> p;std::array<Word<Source>,MaxWords+1> x{};for(unsigned i=0;i<x.size();++i)x[i]={&src[0],i*4,i};
 assert(!Build<Source>(x,256,p)&&!p.count);
 assert(Build<Source>(std::span{x}.first(MaxWords),MaxFlatWords,p)&&p.count==1&&p.ranges[0].words==MaxWords);
 assert(Build<Source>(std::span{x}.first(18),32,p)&&p.count==1&&p.ranges[0].words==18);
 assert(Build<Source>(std::span{x}.first(21),39,p)&&p.count==1&&p.ranges[0].words==21);
 x[1].slot=0;assert(!Build<Source>(std::span{x}.first(2),256,p)&&!p.count);x[1].slot=1;
 x[1].offset=5;assert(!Build<Source>(std::span{x}.first(2),256,p)&&!p.count);x[1].offset=4;
 x[1].source=nullptr;assert(!Build<Source>(std::span{x}.first(2),256,p)&&!p.count);
 std::cout<<cases<<" comparisons; "<<words<<" words, cases 18 and 21 and negative controls passed\n";
}
