#include "kernel/fileDescriptorLease.h"
#include "loader/guestTrapLabels.h"
#include "graphics/host_gpu/renderer/astroDriverRecovery.h"
#include <cassert>
#include <thread>
#include <atomic>
#include <cstdio>
#include <string>
using namespace Libs::LibKernel::FileSystem;
struct File { int identity; std::atomic<int>* destroyed; File(int id,std::atomic<int>* d):identity(id),destroyed(d){} ~File(){++*destroyed;} };
int main(){
  std::atomic<int> destroyed{0}; FileDescriptorLeaseTable<File> table;
  int fd=table.Install(std::make_shared<File>(1,&destroyed)); assert(fd==3);
  auto reader=table.Get(fd); assert(reader && reader->identity==1);
  std::thread close([&]{auto old=table.Remove(fd);assert(old && old->identity==1);assert(!table.Get(fd));assert(table.Install(std::make_shared<File>(2,&destroyed))==fd);}); close.join();
  assert(destroyed==0 && reader->identity==1 && table.Get(fd)->identity==2);
  reader.reset(); assert(destroyed==1);
  auto active=table.Get(fd); table.CloseAll(); assert(!table.Get(fd) && active->identity==2 && destroyed==1);active.reset();assert(destroyed==2);
  assert(!table.Get(-1)&&!table.Remove(-1)&&!table.Get(2147483647));
  for(int i=0;i<10000;i++){int n=table.Install(std::make_shared<File>(i,&destroyed));auto hold=table.Get(n);assert(table.Remove(n)==hold);assert(!table.Get(n));assert(hold->identity==i);} assert(destroyed==10002);
  Loader::GuestHost::TrapLabels<16384> labels;std::atomic<bool> done=false;
  std::thread writer([&]{for(unsigned i=0;i<16384;i++)assert(labels.Publish(i,std::to_string(i)));done=true;});
  std::thread scanner([&]{while(!done){for(unsigned i=0;i<16384;i++){auto name=labels.Find(i);assert(name.empty()||name==std::to_string(i));}}}); writer.join();scanner.join();
  for(unsigned i=0;i<16384;i++)assert(labels.Find(i)==std::to_string(i));assert(!labels.Publish(0,"different")&&labels.Find(0)=="0"&&labels.Find(UINT32_MAX).empty());
  using Libs::Graphics::AstroDriverRecovery::PreferEmulated;
  constexpr std::string_view drivers[]={"custom-fnv64:1d6856d878bbf55d:d9ce60","custom-fnv64:077db5d9fc02ac2f:66b870","custom-fnv64:e6e22942d9b9836c:8119b8","system",""};
  uint64_t hashes[]={0xb03c8ebafcaca8b9ull,0x70a39b35346a6a4cull,0x813fb24fd0290127ull,0};unsigned cases=0;
  for(int d=0;d<5;d++)for(int h=0;h<4;h++)for(int flags=0;flags<128;flags++){
    bool title=flags&1,automatic=flags&2,fit=flags&4,shape=flags&8,host=flags&16,wave=flags&32,passes=flags&64;
    bool expected=title&&automatic&&fit&&((d==0&&h==0&&shape&&host&&wave&&passes)||(d==1&&h<3));
    assert(PreferEmulated(title,automatic,drivers[d],hashes[h],shape?256:128,wave?64:32,host?64:32,passes?1:2,shape?216:128,shape?210:64,fit)==expected);cases++;
  }
  printf("descriptor lease: 10000 recycle cases + concurrent close + shutdown; HLE labels: 16384 slots and concurrent publication; driver scope: %u cases\n",cases);
}
