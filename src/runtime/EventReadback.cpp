#include "../core/Trace.h"
#include "cynebyr/runtime/EventReadback.h"
#include "../core/Prelude.h"

#include <algorithm>

namespace cynebyr {

void EventReadbackRing::configure(u32 framesInFlight, u32 gpuCapacity, u32 maxEventsPerFrame) {
    frames_ = framesInFlight < 1u ? 1u : (framesInFlight > 8u ? 8u : framesInFlight);
    capacity_ = gpuCapacity;
    maxPerFrame_ = maxEventsPerFrame;
    storage_.resize(static_cast<std::size_t>(frames_) * capacity_);
    staging_.resize(maxEventsPerFrame);
    for (Slot& s : slots_) {
        s = Slot{};
    }
    delivered_ = 0;
    budgetDropped_ = 0;
    gpuDropped_ = 0;
}

void EventReadbackRing::submit(u32 tick, std::span<const gpu::GpuVfxEvent> events, u32 gpuDropped) noexcept {
    CYN_TRACE_SCOPE("CyNebyr.EventReadbackRing.submit");
    if (frames_ == 0) {
        return;
    }
    Slot& slot = slots_[tick % frames_];
    if (slot.pending) {
        budgetDropped_ += slot.count; // overwritten before being drained
    }
    const u32 n = events.size() < capacity_ ? static_cast<u32>(events.size()) : capacity_;
    gpu::GpuVfxEvent* dst = storage_.data() + static_cast<std::size_t>(tick % frames_) * capacity_;
    std::copy(events.begin(), events.begin() + n, dst);
    gpuDropped_ += gpuDropped + static_cast<u32>(events.size() - n);
    slot.tick = tick;
    slot.count = n;
    slot.pending = true;
}

u32 EventReadbackRing::drain(u32 currentTick, IVfxEventSink& sink) noexcept {
    CYN_TRACE_SCOPE("CyNebyr.EventReadbackRing.drain");
    u32 total = 0;
    for (;;) {
        // The oldest frame first, among those that are ready.
        u32 s = frames_;
        i32 oldest = static_cast<i32>(latency());
        for (u32 k = 0; k < frames_; ++k) {
            const i32 age = static_cast<i32>(currentTick - slots_[k].tick);
            if (slots_[k].pending && age >= oldest) {
                oldest = age;
                s = k;
            }
        }
        if (s == frames_) {
            break;
        }
        Slot& slot = slots_[s];
        gpu::GpuVfxEvent* events = storage_.data() + static_cast<std::size_t>(s) * capacity_;
        u32 n = slot.count;
        if (n > maxPerFrame_) {
            // Keep the strongest impacts (|v| or impact speed in velocitySpeed.w), stable tie-break.
            std::nth_element(events, events + maxPerFrame_, events + n,
                             [](const gpu::GpuVfxEvent& a, const gpu::GpuVfxEvent& b) {
                                 if (a.velocitySpeed.w != b.velocitySpeed.w) {
                                     return a.velocitySpeed.w > b.velocitySpeed.w;
                                 }
                                 return a.particleId < b.particleId;
                             });
            budgetDropped_ += n - maxPerFrame_;
            n = maxPerFrame_;
        }
        std::sort(events, events + n, [](const gpu::GpuVfxEvent& a, const gpu::GpuVfxEvent& b) {
            return a.emitterIndex != b.emitterIndex ? a.emitterIndex < b.emitterIndex : a.particleId < b.particleId;
        });
        for (u32 i = 0; i < n; ++i) {
            staging_[i] = fromGpuEvent(events[i]);
        }
        if (n > 0) {
            sink.onVfxEvents({staging_.data(), n});
        }
        delivered_ += n;
        total += n;
        slot.pending = false;
    }
    return total;
}

} // namespace cynebyr
