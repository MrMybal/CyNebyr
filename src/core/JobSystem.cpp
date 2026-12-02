#include "Trace.h"
#include "cynebyr/core/JobSystem.h"
#include "../core/Prelude.h"

namespace cynebyr {

ThreadPoolJobSystem::ThreadPoolJobSystem(u32 threadCount) {
    if (threadCount == 0) {
        const unsigned hc = std::thread::hardware_concurrency();
        threadCount = hc == 0 ? 1u : static_cast<u32>(hc);
    }
    const u32 extra = threadCount > 1 ? threadCount - 1 : 0;
    threads_.reserve(extra);
    for (u32 i = 0; i < extra; ++i) {
        threads_.emplace_back([this, i] { workerLoop(i + 1); });
    }
}

ThreadPoolJobSystem::~ThreadPoolJobSystem() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    for (std::thread& t : threads_) {
        t.join();
    }
}

void ThreadPoolJobSystem::runChunks(u32 workerIndex) {
    if (workerIndex != 0) {
        CYN_TRACE_THREAD("CyNebyr.Worker");
    }
    CYN_TRACE_SCOPE("CyNebyr.ThreadPoolJobSystem.runChunks");
    // job_/jobCount_/jobGrain_/jobChunks_ are written under mutex_ before generation_ is bumped and
    // are stable until every worker reported done for that generation (see parallelFor).
    for (;;) {
        const u32 chunk = nextChunk_.fetch_add(1, std::memory_order_acq_rel);
        if (chunk >= jobChunks_) {
            break;
        }
        const u32 b = chunk * jobGrain_;
        const u32 e = (jobCount_ - b) < jobGrain_ ? jobCount_ : b + jobGrain_;
        (*job_)(b, e, workerIndex);
    }
}

void ThreadPoolJobSystem::workerLoop(u32 workerIndex) {
    u64 seen = 0;
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [&] { return stop_ || generation_ != seen; });
            if (stop_) {
                return;
            }
            seen = generation_;
        }
        runChunks(workerIndex);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++workersDone_;
        }
        done_.notify_all();
    }
}

void ThreadPoolJobSystem::parallelFor(u32 count, u32 grain, RangeFn fn) {
    CYN_TRACE_SCOPE("CyNebyr.ThreadPoolJobSystem.parallelFor");
    if (count == 0) {
        return;
    }
    if (grain == 0) {
        grain = 1;
    }
    const u32 chunks = (count + grain - 1) / grain;
    if (threads_.empty() || chunks == 1) {
        for (u32 c = 0; c < chunks; ++c) {
            const u32 b = c * grain;
            const u32 e = (count - b) < grain ? count : b + grain;
            fn(b, e, 0);
        }
        return;
    }
    std::lock_guard<std::mutex> submit(submitMutex_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        job_ = &fn;
        jobCount_ = count;
        jobGrain_ = grain;
        jobChunks_ = chunks;
        workersDone_ = 0;
        nextChunk_.store(0, std::memory_order_release);
        ++generation_;
    }
    wake_.notify_all();
    runChunks(0);
    // Every worker must observe and finish this generation before `fn` goes out of scope.
    std::unique_lock<std::mutex> lock(mutex_);
    done_.wait(lock, [&] { return workersDone_ == static_cast<u32>(threads_.size()); });
    job_ = nullptr;
}

IJobSystem& serialJobSystem() noexcept {
    static SerialJobSystem instance;
    return instance;
}

} // namespace cynebyr
