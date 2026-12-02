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
#include <fmt/format.h>
#include "common/logging/log.h"

namespace Libs::Graphics::YoteiLargeCompute {
// No cancellation, timeout, worker migration or guest-state changes. This
// observer reports whether a synchronous driver call is still alive and
// whether the *process* is consuming CPU/RSS (not a claim about GPU work).
class CompileWatch {
public:
    explicit CompileWatch(const char* phase):m_phase(phase),m_start(Clock::now()),m_cpu(std::clock()) {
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
#ifdef __linux__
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
            "process_cpu_ms={:.0f} rss_kib={} swap_kib={}\n",m_phase,state,ms,cpu_ms,rss,swap));
    }
    const char* m_phase;
    Clock::time_point m_start;
    std::clock_t m_cpu;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_done=false;
    std::thread m_thread;
};
} // namespace Libs::Graphics::YoteiLargeCompute
