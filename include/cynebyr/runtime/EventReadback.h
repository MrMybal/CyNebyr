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
    void configure(cysokl::u32 framesInFlight, cysokl::u32 gpuCapacity, cysokl::u32 maxEventsPerFrame);

    // Backend side: the events of GPU frame `tick` landed in host memory.
    void submit(cysokl::u32 tick, std::span<const gpu::GpuVfxEvent> events, cysokl::u32 gpuDropped) noexcept;
    // CPU side at frame `currentTick`: forwards every slot with tick + latency <= currentTick, the oldest first.
    // Returns the number of events delivered.
    cysokl::u32 drain(cysokl::u32 currentTick, IVfxEventSink& sink) noexcept;

    [[nodiscard]] cysokl::u32 latency() const noexcept { return frames_ > 0 ? frames_ - 1 : 0; }
    [[nodiscard]] cysokl::u64 delivered() const noexcept { return delivered_; }
    [[nodiscard]] cysokl::u64 budgetDropped() const noexcept { return budgetDropped_; }
    [[nodiscard]] cysokl::u64 gpuDropped() const noexcept { return gpuDropped_; }

private:
    struct Slot {
        cysokl::u32 tick = 0;
        cysokl::u32 count = 0;
        bool pending = false;
    };
    cysokl::u32 frames_ = 0;
    cysokl::u32 capacity_ = 0;
    cysokl::u32 maxPerFrame_ = 0;
    AlignedArray<gpu::GpuVfxEvent> storage_;
    AlignedArray<VfxEvent> staging_;
    Slot slots_[8]{};
    cysokl::u64 delivered_ = 0;
    cysokl::u64 budgetDropped_ = 0;
    cysokl::u64 gpuDropped_ = 0;
};

} // namespace cynebyr
