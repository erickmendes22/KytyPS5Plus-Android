#!/usr/bin/env python3
"""Exercise production SRT readers and pending-publication queries on host fixtures.

python3 tests/manual/shader_resource_pending_test.py
python3 tests/manual/shader_resource_pending_test.py --benchmark

The two kernel reader bodies, both pending-publication method bodies, the
publication fields and its enqueue tick capture are extracted from production
using unique adjacent delimiters. The scheduler and backing/image/dirty state
are independent models. No reader implementation is copied into the fixture.
This validates local read/publication ordering and scoped waits, not Vulkan,
thread-race freedom or an observed gameplay failure. The only current async
buffer-download caller is GC, which drains before returning to the serial GPU
thread; the pending scenarios deliberately exercise a strengthened contract.

Two temporary mutations must fail: omit the clean refusal, or omit resolution
before a coherent backing read. Optional timings use the real std::mutex/vector
query code, but modeled backing and scheduler. They are not FPS predictions.
"""
import argparse
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

PREFIX = r'''
#include "kernel/addressFold.h"
#include "graphics/host_gpu/renderer/ufcPerf.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <vector>
void Check(bool ok,const char* message){if(!ok){std::fprintf(stderr,"FAIL: %s\n",message);std::exit(1);}}
namespace fmt {template<class... A>std::string format(const char*,A&&...){return {};}}
namespace Log {void WriteToConsoleAndLog(const std::string&) {}}
namespace Common::PerfStats {uint64_t CurrentTraceShader(){return 0;}}
namespace Libs::Graphics {
struct GuestRange {uint64_t address,size;};
namespace GuestGpu {bool gpu=true;bool IsGpuThread(){return gpu;}}
namespace DemonsIndirectWitness {bool enabled=false;bool Enabled(){return enabled;}}
// This lock detects a scheduler call made while holding the publication mutex.
struct PublicationLock {
    mutable std::mutex mutex;
    mutable bool held=false;
    void lock() const {mutex.lock();held=true;}
    void unlock() const {held=false;mutex.unlock();}
};
struct Scheduler {
    uint64_t current=9,known=3;
    std::vector<uint64_t> waits,publications;
    unsigned submits=0;
    const PublicationLock* lock=nullptr;
    std::function<void(uint64_t)> publish;
    uint64_t CurrentTick()const{return current;}
    void Wait(uint64_t tick){
        Check(lock==nullptr||!lock->held,"scheduler waited with publication mutex held");
        Check(tick<=current,"waited for a future producer tick");
        waits.push_back(tick);
        if(tick==current){++current;++submits;}
        known=std::max(known,tick);
    }
    void WaitPriorityOperations(uint64_t tick){
        Check(lock==nullptr||!lock->held,"publication callback blocked by its mutex");
        Check(tick<=known,"publication consumed an incomplete producer tick");
        publications.push_back(tick);
        if(publish)publish(tick);
    }
};
class BufferCache {
public:
    Scheduler m_scheduler;
    PublicationLock m_pending_publication_mutex;
'''
MIDDLE = r'''
    std::vector<BackingPublication> m_pending_publications;
    uint64_t token=0;
    std::vector<GuestRange> dirty;
    std::atomic<uint64_t> generation{1};
    uint64_t GpuDirtyGeneration()const{return generation.load(std::memory_order_acquire);}
    bool HasGpuDirtyBytes(uint64_t a,uint64_t n)const{
        return std::ranges::any_of(dirty,[&](auto r){return r.address<a+n&&a<r.address+r.size;});
    }
    __attribute__((noinline)) bool HasPendingBackingPublication(uint64_t,uint64_t)const;
    __attribute__((noinline)) void WaitPendingBackingPublication(uint64_t,uint64_t);
    BufferCache(){m_scheduler.lock=&m_pending_publication_mutex;}
    void Queue(uint64_t a,uint64_t n){
'''
AFTER_ENQUEUE = r'''
        publication.token=++token;
        publication.ranges.push_back({a,n});
        std::scoped_lock lock(m_pending_publication_mutex);
        m_pending_publications.push_back(std::move(publication));
    }
};
struct TextureCache {
    struct GpuImagePublication {
        const char* failure=nullptr;
        uint64_t owner_address=0,owner_size=0;
        uint32_t format=0,samples=0;
    };
    bool image=false,publish=false,conflict=false;
    unsigned attempts=0;
    bool HasCachedImageOverlap(uint64_t,uint64_t){return image;}
    bool PublishGpuImageForIndirectArgs(uint64_t,uint64_t,GpuImagePublication* details){
        ++attempts;
        if(conflict)details->failure="conflicting_owners";
        return publish;
    }
};
struct Renderer {
    BufferCache buffers;
    TextureCache textures;
    BufferCache& GetBufferCache(){return buffers;}
    TextureCache& GetTextureCache(){return textures;}
};
'''
READERS_PREFIX = r'''
} // Libs::Graphics
namespace Libs::LibKernel::Memory {
using Graphics::Renderer;
Renderer* g_gpu_resources=nullptr;
Renderer& GetGpuResources(){return *g_gpu_resources;}
constexpr uint64_t Base=0x100000;
std::array<uint32_t,256> backing{};
unsigned backing_reads=0,buffer_reads=0;
std::mutex backing_mutex;
bool IsGpuAddressRange(uint64_t a,uint64_t n){return n&&a>=Base&&a-Base<sizeof(backing)&&n<=sizeof(backing)-(a-Base);}
__attribute__((noinline)) bool TryReadBacking(uint64_t a,void* data,uint64_t n){
    ++backing_reads;
    if(!IsGpuAddressRange(a,n)||data==nullptr)return false;
    std::lock_guard lock(backing_mutex);
    std::memcpy(data,reinterpret_cast<const char*>(backing.data())+(a-Base),n);
    return true;
}
bool TryReadBufferBacking(uint64_t a,void* data,uint64_t n){
    ++buffer_reads;
    return Graphics::GuestGpu::IsGpuThread()&&TryReadBacking(a,data,n);
}
'''
TESTS = r'''
void Attach(Renderer& r){
    g_gpu_resources=&r;Graphics::GuestGpu::gpu=true;backing.fill(7);backing_reads=buffer_reads=0;
    r.buffers.m_scheduler.publish=[&r](uint64_t tick){
        std::scoped_lock lock(r.buffers.m_pending_publication_mutex);
        std::erase_if(r.buffers.m_pending_publications,[&](const auto& p){
            if(p.tick>tick)return false;
            for(const auto range:p.ranges){
                Check(IsGpuAddressRange(range.address,range.size),"fixture publication range");
                for(uint64_t a=range.address;a<range.address+range.size;a+=4)
                    backing[(a-Base)/4]=uint32_t(100+p.tick);
            }
            return true;
        });
    };
}
void NoWait(const Renderer& r){Check(r.buffers.m_scheduler.waits.empty()&&r.buffers.m_scheduler.publications.empty(),"unrelated/empty publication caused wait");}
void Run(){
    {
        Renderer r;
        const auto* expected=std::getenv("KYTY_PENDING_EXPECT_TRACKING");
        Check(expected!=nullptr,"fixture tracking expectation missing");
        Check(r.buffers.TrackingEnabled()==(expected[0]=='1'),"publication tracking env gate differs");
        Graphics::DemonsIndirectWitness::enabled=true;
        Check(r.buffers.TrackingEnabled(),"witness publication tracking lost");
        Graphics::DemonsIndirectWitness::enabled=false;
    }
    {
        Renderer r;Attach(r);uint32_t value=0;
        Check(TryReadCleanShaderResourceBacking(Base,&value,4)&&value==7,"empty clean read");
        Check(TryReadShaderResourceBacking(Base,&value,4,true)&&value==7,"empty coherent read");
        NoWait(r);
        r.buffers.Queue(Base+64,4); // same fixture, disjoint bytes
        Check(TryReadCleanShaderResourceBacking(Base,&value,4),"non-overlap rejected clean read");
        Check(TryReadShaderResourceBacking(Base,&value,4,true),"non-overlap rejected coherent read");
        NoWait(r);
        r.buffers.WaitPendingBackingPublication(Base,0);
        r.buffers.WaitPendingBackingPublication(UINT64_MAX-2,8);
        NoWait(r);
    }
    {
        Renderer r;Attach(r);r.buffers.m_scheduler.current=5;r.buffers.Queue(Base,4);
        r.buffers.m_scheduler.current=9;uint32_t value=0xabcdef01;
        Check(!TryReadCleanShaderResourceBacking(Base,&value,4)&&value==0xabcdef01&&backing_reads==0,
              "clean reader accepted unpublished backing");
        NoWait(r);
        Check(TryReadShaderResourceBacking(Base,&value,4,true)&&value==105,
              "coherent reader bypassed its own publication");
        Check(r.buffers.m_scheduler.waits==std::vector<uint64_t>{5}&&
              r.buffers.m_scheduler.publications==std::vector<uint64_t>{5}&&
              r.buffers.m_scheduler.submits==0,"submitted publication waited for unrelated current tick");
        Check(TryReadCleanShaderResourceBacking(Base,&value,4)&&value==105,"completed publication remained unclean");
    }
    {
        Renderer r;Attach(r);r.buffers.Queue(Base,4);uint32_t value=0;
        Check(TryReadShaderResourceBacking(Base,&value,4,true)&&value==109,"open producer not published");
        Check(r.buffers.m_scheduler.submits==1&&r.buffers.m_scheduler.waits==std::vector<uint64_t>{9},
              "open producer was not submitted exactly once");
    }
    {
        Renderer r;Attach(r);
        r.buffers.m_scheduler.current=5;r.buffers.Queue(Base,4);
        r.buffers.m_scheduler.current=7;r.buffers.Queue(Base+4,4);
        r.buffers.m_scheduler.current=11;r.buffers.Queue(Base+64,4);
        r.buffers.m_scheduler.current=13;
        uint32_t values[2]{};
        Check(TryReadShaderResourceBacking(Base,values,sizeof(values),true)&&values[0]==105&&values[1]==107,
              "overlapping producers were not both published");
        Check(r.buffers.m_scheduler.waits==std::vector<uint64_t>{7}&&
              r.buffers.m_scheduler.publications==std::vector<uint64_t>{7}&&
              r.buffers.m_pending_publications.size()==1&&backing[16]==7,
              "newer unrelated publication expanded the wait");
        const auto before=r.buffers.m_scheduler.waits.size();
        r.buffers.WaitPendingBackingPublication(Base+8,4);
        Check(r.buffers.m_scheduler.waits.size()==before,"half-open publication boundary overlapped");
    }
    {
        Renderer r;Attach(r);uint32_t value=55;
        r.buffers.dirty.push_back({Base,4});
        Check(!TryReadCleanShaderResourceBacking(Base,&value,4)&&value==55,"dirty bytes passed clean proof");
        r.buffers.dirty.clear();r.textures.image=true;
        Check(!TryReadCleanShaderResourceBacking(Base,&value,4),"registered image passed clean proof");
        r.textures.image=false;r.textures.conflict=true;
        Check(!TryReadShaderResourceBacking(Base,&value,4,true)&&value==55,"conflicting image owners returned bytes");
        NoWait(r);
    }
    g_gpu_resources=nullptr;uint32_t value=0;
    Check(!TryReadCleanShaderResourceBacking(Base,&value,4),"missing renderer accepted clean read");
    std::puts("SRT publication contracts: production readers, enqueue tick and pending queries passed");
}
#ifndef KYTY_PENDING_BENCHMARK
void Benchmark(){}
#else
void Benchmark(){
    Renderer r;Attach(r);
    constexpr size_t count=1000000;
    for(unsigned mode=0;mode<2;++mode){
        std::array<double,7> old_ns{},new_ns{};
        for(size_t round=0;round<old_ns.size();++round){
            for(unsigned side=0;side<2;++side){
                const bool current=(side+round)%2;uint32_t value=0;size_t accepted=0;
                const auto start=std::chrono::steady_clock::now();
                for(size_t i=0;i<count;++i){
                    const uint64_t a=Base+4*(i&31u);
                    accepted+=mode?(current?TryReadShaderResourceBacking(a,&value,4,true):Baseline::TryReadShaderResourceBacking(a,&value,4,true)):
                        (current?TryReadCleanShaderResourceBacking(a,&value,4):Baseline::TryReadCleanShaderResourceBacking(a,&value,4));
                }
                const auto ns=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-start).count()/count;
                (current?new_ns:old_ns)[round]=ns;Check(accepted==count&&value==7,"benchmark changed result");
            }
        }
        std::ranges::sort(old_ns);std::ranges::sort(new_ns);
        std::printf("empty publication vector %s: before=%.3f after=%.3f delta=%.3f ns/read (host model)\n",
            mode?"coherent":"clean",old_ns[3],new_ns[3],new_ns[3]-old_ns[3]);
    }
    NoWait(r);
}
#endif
} // Libs::LibKernel::Memory
int main(){Libs::LibKernel::Memory::Run();Libs::LibKernel::Memory::Benchmark();}
'''

def between(source,begin,end):
    if source.count(begin)!=1 or source.count(end)!=1:
        raise RuntimeError(f'Production extraction boundary moved: {begin}')
    return source[source.index(begin):source.index(end,source.index(begin))]

def readers(source):
    return between(source,'bool TryReadShaderResourceBacking(', 'bool TryReadCleanBufferBacking(')

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cxx',default=os.environ.get('CXX','g++'))
    parser.add_argument('--benchmark',action='store_true')
    parser.add_argument('--baseline',type=Path,help='Pre-change kernel/memory.cpp for host timings')
    args=parser.parse_args()
    if args.benchmark and not args.baseline:parser.error('--benchmark requires --baseline')
    root=Path(__file__).resolve().parents[2]
    cache=root/'src/graphics/host_gpu/renderer/cache'
    header=(cache/'bufferCache.h').read_text()
    source=(cache/'bufferCache.cpp').read_text()
    memory=(root/'src/kernel/memory.cpp').read_text()
    fields=between(header,'\tstruct BackingPublication {','\tmutable std::mutex                                m_pending_publication_mutex;')
    gate=between(source,'\t\tstatic const bool track_publications = [] {','\t\t\tBackingPublication publication;')
    capture=between(source,'\t\t\tBackingPublication publication;','\t\t\tpublication.ranges.reserve(copies.size());')
    queries=between(source,'bool BufferCache::HasPendingBackingPublication(', 'nlohmann::json BufferCache::IndirectWitnessState(')
    bodies=readers(memory)
    baseline=('namespace Baseline {\n'+readers(args.baseline.read_text())+'}\n') if args.benchmark else ''
    tracking='    bool TrackingEnabled() {\n'+gate+'        return true;\n    }\n    return false;\n    }\n'
    prelude=PREFIX+tracking+fields+MIDDLE+capture+AFTER_ENQUEUE+queries+READERS_PREFIX
    with tempfile.TemporaryDirectory(prefix='kyty-srt-publication-') as name:
        work=Path(name);cpp=work/'test.cpp';exe=work/'test'
        command=shlex.split(args.cxx)+['-std=c++20','-O2','-Wall','-Wextra','-Werror','-pthread','-I',str(root/'src'),str(cpp),'-o',str(exe)]
        if args.benchmark:command.insert(1,'-DKYTY_PENDING_BENCHMARK')
        base_env=dict(os.environ,KYTY_DS_GPU_ZERO_INDIRECT='0',KYTY_DS_SRT_GPU_WORDS='0',KYTY_PENDING_EXPECT_TRACKING='0')
        def build_and_run(code):
            cpp.write_text(prelude+code+baseline+TESTS)
            subprocess.run(command,check=True)
            return subprocess.run([str(exe)],capture_output=True,text=True,env=base_env)
        result=build_and_run(bodies)
        if result.returncode:raise RuntimeError(result.stdout+result.stderr)
        print(result.stdout,end='')
        if not args.benchmark:
            for zero,srt,expected in [('1','0','1'),('0','1','1'),('1','1','1'),('01','0','0'),('0','10','0')]:
                env=dict(base_env,KYTY_DS_GPU_ZERO_INDIRECT=zero,KYTY_DS_SRT_GPU_WORDS=srt,KYTY_PENDING_EXPECT_TRACKING=expected)
                result=subprocess.run([str(exe)],capture_output=True,text=True,env=env)
                if result.returncode:raise RuntimeError(result.stdout+result.stderr)
            print('publication tracking gates passed: indirect, SRT-only, both, malformed flags and witness')
        mutations=[('buffers.HasPendingBackingPublication(vaddr, size) ||','false ||',
                    'clean reader accepted unpublished backing'),
                   ('buffers.WaitPendingBackingPublication(vaddr, size);','(void)buffers;',
                    'coherent reader bypassed its own publication')]
        for old,new,expected in mutations:
            if bodies.count(old)!=1:raise RuntimeError('negative-control boundary moved: '+old)
            result=build_and_run(bodies.replace(old,new))
            if result.returncode==0 or expected not in result.stderr:
                raise RuntimeError('negative control not detected: '+expected+'\n'+result.stdout+result.stderr)
            print('negative control rejected: '+expected)

if __name__=='__main__':main()
