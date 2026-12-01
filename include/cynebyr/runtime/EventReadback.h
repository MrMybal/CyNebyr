#pragma once

// Bounded asynchronous GPU -> CPU event readback (SimTarget::Hybrid).
// The GPU backend copies each frame's event buffer into one of N host-visible slots; the CPU
// drains a slot only `latency` frames later (no GPU stall) and forwards at most
// `maxEventsPerFrame` events - the strongest impacts first - to IVfxEventSink (CyPhonyr, CyOrbe).
// Pre-allocated: submit() and drain() never allocate.

#include "cynebyr/core/FrameAllocator.h"
#include "cynebyr/cpu/EventSink.h"
#include "cynebyr/shared/GpuEventDesc.h"

#include <span>

namespace cynebyr {

class EventReadbackRing {
public:
    // framesInFlight >= 1 (latency = framesInFlight - 1), gpuCapacity = events per GPU frame.
    void configure(u32 framesInFlight, u32 gpuCapacity, u32 maxEventsPerFrame);

    // Backend side: the events of GPU frame `tick` landed in host memory.
    void submit(u32 tick, std::span<const gpu::GpuVfxEvent> events, u32 gpuDropped) noexcept;
    // CPU side at frame `currentTick`: forwards every slot with tick + latency <= currentTick.
    // Returns the number of events delivered.
    u32 drain(u32 currentTick, IVfxEventSink& sink) noexcept;

    [[nodiscard]] u32 latency() const noexcept { return frames_ > 0 ? frames_ - 1 : 0; }
    [[nodiscard]] u64 delivered() const noexcept { return delivered_; }
    [[nodiscard]] u64 budgetDropped() const noexcept { return budgetDropped_; }
    [[nodiscard]] u64 gpuDropped() const noexcept { return gpuDropped_; }

private:
    struct Slot {
        u32 tick = 0;
        u32 count = 0;
        bool pending = false;
    };
    u32 frames_ = 0;
    u32 capacity_ = 0;
    u32 maxPerFrame_ = 0;
    AlignedArray<gpu::GpuVfxEvent> storage_;
    AlignedArray<VfxEvent> staging_;
    Slot slots_[8]{};
    u64 delivered_ = 0;
    u64 budgetDropped_ = 0;
    u64 gpuDropped_ = 0;
};

} // namespace cynebyr
