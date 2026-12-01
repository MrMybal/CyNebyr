#pragma once

// Injectable job system. CyNebyr never owns threads unless the default pool is requested:
// engines (CyOrbe, CyGameSDK) inject their own scheduler by implementing IJobSystem.
// parallelFor() must not allocate: the callable is passed as a non-owning RangeFn.

#include "cynebyr/core/Types.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace cynebyr {

// Non-owning reference to a callable `void(u32 begin, u32 end, u32 workerIndex)`.
class RangeFn {
public:
    template <class F, class = std::enable_if_t<!std::is_same_v<std::decay_t<F>, RangeFn>>>
    RangeFn(F&& f) noexcept // NOLINT(google-explicit-constructor)
        : object_(const_cast<void*>(static_cast<const void*>(std::addressof(f)))),
          invoke_([](void* obj, u32 b, u32 e, u32 w) { (*static_cast<std::remove_reference_t<F>*>(obj))(b, e, w); }) {}

    void operator()(u32 begin, u32 end, u32 worker) const { invoke_(object_, begin, end, worker); }

private:
    void* object_;
    void (*invoke_)(void*, u32, u32, u32);
};

class IJobSystem {
public:
    virtual ~IJobSystem() = default;
    // Number of distinct worker indices that may be passed to RangeFn (>= 1).
    [[nodiscard]] virtual u32 workerCount() const noexcept = 0;
    // Splits [0, count) into chunks of `grain` items and blocks until all chunks completed.
    virtual void parallelFor(u32 count, u32 grain, RangeFn fn) = 0;
};

class SerialJobSystem final : public IJobSystem {
public:
    [[nodiscard]] u32 workerCount() const noexcept override { return 1; }
    void parallelFor(u32 count, u32 grain, RangeFn fn) override {
        if (grain == 0) {
            grain = count == 0 ? 1 : count;
        }
        for (u32 b = 0; b < count; b += grain) {
            const u32 e = (count - b) < grain ? count : b + grain;
            fn(b, e, 0);
        }
    }
};

// Persistent worker pool; the calling thread participates as worker 0.
class ThreadPoolJobSystem final : public IJobSystem {
public:
    explicit ThreadPoolJobSystem(u32 threadCount = 0);
    ~ThreadPoolJobSystem() override;
    ThreadPoolJobSystem(const ThreadPoolJobSystem&) = delete;
    ThreadPoolJobSystem& operator=(const ThreadPoolJobSystem&) = delete;

    [[nodiscard]] u32 workerCount() const noexcept override { return static_cast<u32>(threads_.size()) + 1u; }
    void parallelFor(u32 count, u32 grain, RangeFn fn) override;

private:
    void workerLoop(u32 workerIndex);
    void runChunks(u32 workerIndex);

    std::vector<std::thread> threads_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable done_;
    std::mutex submitMutex_;
    const RangeFn* job_ = nullptr;
    u32 jobCount_ = 0;
    u32 jobGrain_ = 1;
    u32 jobChunks_ = 0;
    std::atomic<u32> nextChunk_{0};
    u64 generation_ = 0;
    u32 workersDone_ = 0; // workers that finished the current generation (all must report)
    bool stop_ = false;
};

// Process-wide serial job system (default when nothing is injected).
[[nodiscard]] IJobSystem& serialJobSystem() noexcept;

} // namespace cynebyr
