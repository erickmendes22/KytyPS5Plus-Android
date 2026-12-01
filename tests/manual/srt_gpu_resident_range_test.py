#!/usr/bin/env python3
"""Run the production resident-only SRT query with host ownership fixtures.

The function body, sparse page index and address-fold arithmetic are production
code. Native buffers, tracker state, image ownership and scheduler state are
host fixtures: this is not Vulkan execution or a driver-visibility certificate.
No discovery/upload/readback methods exist in the fixture, so this query cannot
silently acquire such side effects without failing to compile here.
"""
import argparse
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

PREFIX = r'''
#include "kernel/addressFold.h"
#include "page_index.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>
void Check(bool ok,const char* message){if(!ok){std::fprintf(stderr,"FAIL: %s\n",message);std::exit(1);}}
namespace Libs::Graphics {
struct GuestRange { uint64_t address,size;
    bool Valid()const{return address&&size&&address<(1ull<<44)&&size<=(1ull<<44)-address;} };
namespace GuestGpu { bool gpu_thread=true; bool IsGpuThread(){return gpu_thread;} }
struct Buffer { uint64_t address=0,size=0;bool is_deleted=false,device=true;
    bool IsInBounds(uint64_t a,uint64_t n)const{return a>=address&&a-address<=size&&n<=size-(a-address);}
    bool HasDeviceAddress()const{return device;} };
struct Scheduler {bool active=true;bool Active()const{return active;}};
struct Textures {bool overlap=false;uint64_t last=0;unsigned queries=0;
    bool HasCachedImageOverlap(uint64_t a,uint64_t){last=a;++queries;return overlap;}};
struct Tracker {bool cpu_dirty=false;unsigned queries=0;
    bool IsRegionCpuModified(uint64_t,uint64_t){++queries;return cpu_dirty;}};
}
namespace Libs::LibKernel::Memory {
bool mapped=true;unsigned probes=0;
bool IsMappedRange(uint64_t,uint64_t){++probes;return mapped;}
}
namespace Libs::Graphics {
class BufferCache {
public:
    using PageTable=MultiLevelPageTable<unsigned,14,44,20>;
    PageTable m_page_table;
    std::vector<Buffer> m_slot_buffers{{},{0x200000,16384}};
    Scheduler m_scheduler;Textures m_texture_cache;Tracker m_memory_tracker;
    unsigned touches=0,pending_queries=0;bool pending=false;
    BufferCache(){m_page_table[0x200000>>14]=1;}
    bool HasPendingBackingPublication(uint64_t,uint64_t){++pending_queries;return pending;}
    void TouchBuffer(const Buffer&){++touches;}
    bool TryUseResidentSrtRange(uint64_t,uint64_t);
};
'''

TESTS = r'''
void Run(){
    BufferCache cache;
    Check(cache.TryUseResidentSrtRange(0x200020,64)&&cache.touches==1,"resident group rejected");
    Check(cache.m_memory_tracker.queries==1&&cache.pending_queries==1,
          "group did not use one ownership/tracker proof");
    const auto refuse=[&](uint64_t a=0x200020,uint64_t n=4){
        const auto touches=cache.touches;
        Check(!cache.TryUseResidentSrtRange(a,n)&&cache.touches==touches,"refusal acquired a buffer");
    };
    cache.m_texture_cache.overlap=true;refuse();cache.m_texture_cache.overlap=false;
    cache.m_memory_tracker.cpu_dirty=true;refuse();cache.m_memory_tracker.cpu_dirty=false;
    cache.pending=true;refuse();cache.pending=false;
    LibKernel::Memory::mapped=false;refuse();LibKernel::Memory::mapped=true;
    GuestGpu::gpu_thread=false;refuse();GuestGpu::gpu_thread=true;
    cache.m_scheduler.active=false;refuse();cache.m_scheduler.active=true;
    cache.m_slot_buffers[1].is_deleted=true;refuse();cache.m_slot_buffers[1].is_deleted=false;
    cache.m_slot_buffers[1].device=false;refuse();cache.m_slot_buffers[1].device=true;
    refuse(0x204000,4);refuse(0x203ffc,8);refuse(0,4);refuse(0x200020,0);refuse(0x200020,65);
    refuse(UINT64_MAX-3,8);refuse(Kernel::AddressFold::kFoldSize-4,8);
    refuse(Kernel::AddressFold::kFoldSize+0x200020,4);
    Kernel::AddressFold::SetHostShift(0x1000000);
    cache.m_slot_buffers[1].address=0x1200000;
    cache.m_page_table[0x200000>>14]=0;cache.m_page_table[0x1200000>>14]=1;
    refuse(Kernel::AddressFold::kFoldSize+0x200020,4);
    Check(cache.TryUseResidentSrtRange(0x1200020,4),"unshifted low guest range rejected");
    Kernel::AddressFold::SetHostShift(0);
    cache.m_slot_buffers[1].address=Kernel::AddressFold::kDomainEnd+0x200000;
    cache.m_page_table[cache.m_slot_buffers[1].address>>14]=1;
    refuse(Kernel::AddressFold::kDomainEnd+0x200020,4);
    std::puts("SRT resident range: production query host contracts passed");
}
}
int main(){Libs::Graphics::Run();}
'''

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cxx',default=os.environ.get('CXX','g++'))
    args=parser.parse_args()
    root=Path(__file__).resolve().parents[2]
    cache=root/'src/graphics/host_gpu/renderer/cache'
    source=(cache/'bufferCache.cpp').read_text()
    begin='bool BufferCache::TryUseResidentSrtRange('
    end='BufferId BufferCache::FindBuffer('
    if source.count(begin)!=1 or source.count(end)!=1:raise RuntimeError('production boundary moved')
    body=source[source.index(begin):source.index(end,source.index(begin))]
    with tempfile.TemporaryDirectory(prefix='kyty-srt-resident-') as name:
        work=Path(name)
        page=(cache/'multiLevelPageTable.h').read_text()
        page=page.replace('#include "common/assert.h"','#include <cstdlib>\n#define EXIT(...) std::abort()')
        (work/'page_index.h').write_text(page)
        cpp,binary=work/'test.cpp',work/'test'
        cpp.write_text(PREFIX+body+TESTS)
        command=shlex.split(args.cxx)+['-std=c++20','-O2','-Wall','-Wextra','-Werror','-pthread','-I',str(root/'src'),str(cpp),'-o',str(binary)]
        subprocess.run(command,check=True)
        subprocess.run([str(binary)],check=True)
        old='m_texture_cache.HasCachedImageOverlap(folded, size) ||'
        if body.count(old)!=1:raise RuntimeError('image owner guard moved')
        cpp.write_text(PREFIX+body.replace(old,'false ||')+TESTS)
        subprocess.run(command,check=True)
        result=subprocess.run([str(binary)],capture_output=True,text=True)
        if result.returncode==0 or 'refusal acquired a buffer' not in result.stderr:
            raise RuntimeError('image ownership negative control was not detected')
        print('negative control rejected: omitted registered-image ownership proof')

if __name__=='__main__':main()
