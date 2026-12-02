#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#ifdef __linux__
#include <pthread.h>
#include <time.h>
#endif
#include <fmt/format.h>
#include "common/logging/log.h"

namespace Libs::Graphics::YoteiLargeCompute {
// No cancellation, timeout, worker migration or guest-state changes. This
// observer reports whether a synchronous driver call is still alive and
// whether the *process* is consuming CPU/RSS (not a claim about GPU work).
class CompileWatch {
public:
    explicit CompileWatch(const char* phase):m_phase(phase),m_start(Clock::now()),m_cpu(std::clock()) {
#ifdef __linux__
        if(pthread_getcpuclockid(pthread_self(),&m_caller_clock)==0 &&
           clock_gettime(m_caller_clock,&m_caller_start)==0) m_caller_clock_valid=true;
#endif
        Report("begin");
        try {
            m_thread=std::thread([this] {
                std::unique_lock lock(m_mutex);
                for(uint32_t i=0;i<100;++i) {
                    if(m_cv.wait_for(lock,std::chrono::seconds(15),[this]{return m_done;})) return;
                    lock.unlock();
                    Report("pending");
                    lock.lock();
                }
            });
        } catch (...) {
            Log::WriteToConsoleAndLog("[YOTEI_LARGE_COMPILE] observer unavailable\n");
        }
    }
    CompileWatch(const CompileWatch&)=delete;
    CompileWatch& operator=(const CompileWatch&)=delete;
    ~CompileWatch() {
        {std::lock_guard lock(m_mutex);m_done=true;}
        m_cv.notify_all();
        if(m_thread.joinable())m_thread.join();
        Report("returned");
    }
private:
    using Clock=std::chrono::steady_clock;
    void Report(const char* state) const {
        const auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-m_start).count();
        const auto cpu=std::clock();
        const auto cpu_ms=cpu==clock_t(-1)||m_cpu==clock_t(-1)?-1.0:
            1000.0*static_cast<double>(cpu-m_cpu)/CLOCKS_PER_SEC;
        uint64_t rss=0,swap=0;
        double caller_cpu_ms=-1.0;
#ifdef __linux__
        timespec current{};
        if(m_caller_clock_valid && clock_gettime(m_caller_clock,&current)==0)
            caller_cpu_ms=1000.0*double(current.tv_sec-m_caller_start.tv_sec)+
                          double(current.tv_nsec-m_caller_start.tv_nsec)/1e6;
        std::ifstream in("/proc/self/status");
        std::string key;
        while(in>>key) {
            if(key=="VmRSS:") in>>rss;
            if(key=="VmSwap:") {in>>swap;break;}
            std::string rest;std::getline(in,rest);
        }
#endif
        Log::WriteToConsoleAndLog(fmt::format(
            "[YOTEI_LARGE_COMPILE] guest=9d041667a02720e3 phase={} state={} wall_ms={} "
            "process_cpu_ms={:.0f} caller_cpu_ms={:.0f} rss_kib={} swap_kib={}\n",m_phase,state,ms,cpu_ms,caller_cpu_ms,rss,swap));
    }
    const char* m_phase;
    Clock::time_point m_start;
    std::clock_t m_cpu;
#ifdef __linux__
    clockid_t m_caller_clock{};
    timespec m_caller_start{};
    bool m_caller_clock_valid=false;
#endif
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_done=false;
    std::thread m_thread;
};
} // namespace Libs::Graphics::YoteiLargeCompute
