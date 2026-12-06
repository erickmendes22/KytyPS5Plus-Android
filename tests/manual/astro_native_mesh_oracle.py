"""Run the actual indirect fixup GLSL scalar arithmetic against an independent CPU oracle.
This is not Vulkan/SPIR-V execution or a gameplay test.
"""
import pathlib, subprocess, tempfile, sys, re
shader=pathlib.Path(sys.argv[1] if len(sys.argv)>1 else 'src/graphics/host_gpu/shaders/indirect_draw_fixup.comp').read_text()
def extract(name):
    start=re.search(r'\b(?:uint|void) '+name+r'\(',shader).start()
    i=shader.index('{',start); depth=1; j=i+1
    while depth:
        depth+=(shader[j]=='{')-(shader[j]=='}'); j+=1
    return shader[start:j]
pre=r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <random>
using uint=uint32_t;
using std::min;
struct GuestWords { const uint* words; explicit GuestWords(uint64_t p):words(reinterpret_cast<const uint*>(p)){} };
struct HostWords { uint* words; explicit HostWords(uint64_t p):words(reinterpret_cast<uint*>(p)){} };
struct FeedbackWord { uint& word; explicit FeedbackWord(uint64_t p):word(*reinterpret_cast<uint*>(p)){} };
struct Params { uint64_t source,destination,feedback,index_base; uint index_limit,max_instances,primitive_size,primitive_step,primitives_per_group,max_groups,max_slots,mode,element_bytes,indices_per_group; } params;
constexpr uint MESH_RECORD=0, MESH_DISPATCH=12, MESH_DRAW=16;
'''
post=r'''
int main(){
 std::mt19937 rng(993); unsigned tested=0;
 for(uint mode:{1u,5u})for(unsigned k=0;k<200000;++k){
  std::array<uint,5> src{uint(rng()%2048),uint(rng()%2048),uint(rng()%2048),uint(rng()),uint(rng())};
  std::array<uint,21> dst{}; std::array<uint,4> feedback{};
  params={reinterpret_cast<uint64_t>(src.data()),reinterpret_cast<uint64_t>(dst.data()),reinterpret_cast<uint64_t>(feedback.data()),0x1723f0000ull,
    uint(rng()%2048),uint(rng()%1024+1),uint(rng()%3+1),uint(rng()%3+1),uint(rng()%64+1),uint(rng()%1024+1),uint(rng()%65536+1),mode,uint((rng()%2+1)*2),uint(mode==5?0:3)};
  EmitMesh();
  uint n=0; while(n<src[0] && uint64_t(src[2])+n<params.index_limit)++n;
  uint p=0; for(uint pos=0;pos+params.primitive_size<=n;pos+=params.primitive_step)++p;
  uint raw_groups=0; for(uint pos=0;pos<p;pos+=params.primitives_per_group)++raw_groups;
  uint gx=std::min(raw_groups,params.max_groups), gy=std::min(src[1],params.max_instances);
  uint64_t total=uint64_t(gx)*gy;
  uint flags=(n!=src[0])|((raw_groups!=gx)<<1)|((gy!=src[1])<<2)|((total>params.max_slots)<<3);
  while(uint64_t(gx)*gy>params.max_slots)--gy;
  if(!gx||!gy)gx=gy=0;
  assert(dst[0]==n && dst[1]==0 && dst[2]==0 && dst[3]==params.element_bytes);
  assert((uint64_t(dst[5])<<32|dst[4])==params.index_base+uint64_t(src[2])*params.element_bytes);
  assert(dst[6]==gx && dst[7]==src[3] && dst[8]==src[4]);
  assert(dst[12]==gx && dst[13]==gy && dst[14]==1);
  assert(uint64_t(gx)*gy<=params.max_slots && gx<=params.max_groups && gy<=params.max_instances);
  assert(dst[16]==gx*gy*params.indices_per_group && dst[17]==1 && !dst[18] && !dst[19] && !dst[20]);
  if(mode==5){assert(feedback[0]==flags && feedback[1]==src[0] && feedback[2]==src[1] && feedback[3]==src[2]);}
  else assert(feedback[0]==total);
  ++tested;
 }
 std::printf("native and emulated mesh fixup arithmetic: %u cases, 0 failures\n",tested);
}
'''
with tempfile.TemporaryDirectory() as td:
    cpp=pathlib.Path(td)/'test.cpp'; exe=pathlib.Path(td)/'test'
    cpp.write_text(pre+extract('ClampedIndexCount')+'\n'+extract('EmitMesh')+post)
    subprocess.run(['g++','-std=c++20','-O2','-Wall','-Wextra','-Werror',str(cpp),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
