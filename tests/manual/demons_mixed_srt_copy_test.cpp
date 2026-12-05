#include "graphics/host_gpu/renderer/demonsMixedSrtCopy.h"
#include "graphics/host_gpu/renderer/demonsNativeLeafCommit.h"
#include "graphics/host_gpu/renderer/demonsReadbackLead.h"
#include <cassert>
#include <bit>
#include <iostream>
#include <random>
#include <vector>
#include <numeric>
using namespace Libs::Graphics::DemonsMixedSrt;
using Source = std::array<uint32_t,256>;
static void CheckHotPaths() {
 using namespace Libs::Graphics::DemonsNativeLeafCommit;
 struct Leaf {uint64_t address;uint32_t slot;};
 const std::array<uint32_t,6> flat{1,2,3,4,5,6};
 const std::array<Leaf,3> leaves{{{16,1},{20,3},{24,5}}};
 for(unsigned mask=1;mask<8;++mask) {
  auto native=[&](uint64_t a){return bool(mask&(1u<<((a-16)/4)));};
  unsigned captures=0;
  assert(CaptureRemaining<Leaf>(flat,leaves,native,[](uint64_t a,uint32_t& v){v=uint32_t(a+100);return true;},
     [&](auto staged,auto pending){++captures;unsigned n=0;for(auto w:leaves) {
       if(native(w.address)){assert(pending[n++].slot==w.slot);assert(staged[w.slot]==flat[w.slot]);}
       else assert(staged[w.slot]==w.address+100);
     }return n==pending.size();}));
  assert(captures==1);
 }
 assert(!CaptureRemaining<Leaf>(flat,leaves,[](uint64_t a){return a==16;},
      [](uint64_t,uint32_t&){return false;},[](auto,auto){assert(false);return true;}));
 // Exhaust every ownership combination; native paths read only refused words.
 for(unsigned mask=0;mask<8;++mask) {
   auto actual=flat;unsigned reads=0,captures=0;
   auto native=[&](uint64_t a){return bool(mask&(1u<<((a-16)/4)));};
   auto result=FinishSelective<Leaf>(actual,leaves,native,[&](auto staged,auto pending){
     ++captures;auto gpu=actual;std::copy(staged.begin(),staged.end(),gpu.begin());
     for(auto w:pending)gpu[w.slot]=uint32_t(w.address+100);
     auto expected=flat;for(auto w:leaves)expected[w.slot]=uint32_t(w.address+100);
     assert(gpu==expected);return true;
   },[&](uint64_t a,uint32_t& v){++reads;v=uint32_t(a+100);return true;});
   assert(result==(mask?Result::Native:Result::Restored));
   assert(reads==3u-static_cast<unsigned>(std::popcount(mask)));assert(captures==unsigned(mask!=0));
   if(!mask)for(auto w:leaves)assert(actual[w.slot]==w.address+100);
 }
 // One host read can publish another leaf. Recheck ownership after repair.
 auto actual=flat;unsigned reads=0;bool published=false;
 assert(FinishSelective<Leaf>(actual,leaves,[&](uint64_t a){return a==24||(a==16&&!published);},
   [&](auto staged,auto pending){assert(pending.size()==1&&pending[0].address==24);
     assert(staged[1]==116&&staged[3]==120);return false;},
   [&](uint64_t a,uint32_t& v){++reads;published=true;v=uint32_t(a+100);return true;})==Result::Restored);
 assert(reads==3);for(auto w:leaves)assert(actual[w.slot]==w.address+100);
 actual=flat;
 assert(FinishSelective<Leaf>(actual,leaves,[](uint64_t){return false;},
   [](auto,auto){return true;},[](uint64_t a,uint32_t& v){v=1;return a!=20;})==Result::Invalid);
 assert(actual==flat);
 Libs::Graphics::DemonsReadbackLead lead;
 lead.Observe(0x1010,16,10,3'000'000);
 lead.Observe(0x1010,16,12,3'000'000);
 lead.NoteWrite(0x1000,64,13);assert(lead.Consume(13,true));
 lead.NoteWrite(0x1000,64,14);assert(!lead.HasPending());
}
int main(){
 CheckHotPaths();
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
