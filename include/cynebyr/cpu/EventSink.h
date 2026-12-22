#pragma once

// IVfxEventSink: agnostic gameplay / audio event interface (future CyPhonyr audio, CyOrbe ECS).
// Events are batched per emitter step and delivered on the thread that called step()/tick(),
// never from worker threads, in a deterministic order.
// From VfxWorld they come after the whole tick: the sink may spawn, destroy or move effects.

#include "cynebyr/core/Hash.h"
#include "cynebyr/core/Types.h"
#include "cynebyr/shared/GpuEventDesc.h"

#include <span>
#include <vector>

namespace cynebyr {

enum class VfxEventType : cysokl::u32 {
    Spawn = gpu::CYN_EVENT_SPAWN,
    Death = gpu::CYN_EVENT_DEATH,
    Collision = gpu::CYN_EVENT_COLLISION,
    Custom = gpu::CYN_EVENT_CUSTOM,
};

struct VfxEvent {
    VfxEventType type = VfxEventType::Spawn;
    cysokl::u32 emitterIndex = 0;
    cysokl::u32 particleId = 0;
    cysokl::u32 tick = 0;
    cyskalyr::Vec3 position{};    // simulation space
    cysokl::f32 age = 0.0f;
    cyskalyr::Vec3 velocity{};
    cysokl::f32 impactSpeed = 0.0f;
    cyskalyr::Vec3 normal{};
    cysokl::f32 lifetime = 0.0f;
    cysokl::u32 instance = 0;   // VfxWorld instance handle (0 for standalone simulators)
    cysokl::u32 reserved = 0;
    SystemId system{};
    cyskalyr::DVec3 worldPosition{}; // absolute LWC position (filled by VfxWorld)
};

class IVfxEventSink {
public:
    virtual ~IVfxEventSink() = default;
    virtual void onVfxEvents(std::span<const VfxEvent> events) = 0;
};

// Simple recorder (tests / tools). Reserve capacity up-front to stay allocation-free.
class VfxEventRecorder final : public IVfxEventSink {
public:
    explicit VfxEventRecorder(std::size_t reserve = 0) { events_.reserve(reserve); }
    void onVfxEvents(std::span<const VfxEvent> events) override {
        for (const VfxEvent& e : events) {
            if (events_.size() < events_.capacity() || !fixedCapacity_) {
                events_.push_back(e);
            } else {
                ++overflow_;
            }
        }
    }
    void setFixedCapacity(bool fixed) noexcept { fixedCapacity_ = fixed; }
    void clear() noexcept { events_.clear(); }
    [[nodiscard]] const std::vector<VfxEvent>& events() const noexcept { return events_; }
    [[nodiscard]] cysokl::u64 overflow() const noexcept { return overflow_; }
    [[nodiscard]] std::size_t count(VfxEventType t) const noexcept {
        std::size_t n = 0;
        for (const VfxEvent& e : events_) {
            n += e.type == t ? 1u : 0u;
        }
        return n;
    }

private:
    std::vector<VfxEvent> events_;
    cysokl::u64 overflow_ = 0;
    bool fixedCapacity_ = false;
};

[[nodiscard]] inline gpu::GpuVfxEvent toGpuEvent(const VfxEvent& e) noexcept {
    gpu::GpuVfxEvent g{};
    g.positionAge = {e.position.x, e.position.y, e.position.z, e.age};
    g.velocitySpeed = {e.velocity.x, e.velocity.y, e.velocity.z, e.impactSpeed};
    g.normalLifetime = {e.normal.x, e.normal.y, e.normal.z, e.lifetime};
    g.emitterIndex = e.emitterIndex;
    g.particleId = e.particleId;
    g.type = static_cast<cysokl::u32>(e.type);
    g.tick = e.tick;
    return g;
}

[[nodiscard]] inline VfxEvent fromGpuEvent(const gpu::GpuVfxEvent& g) noexcept {
    VfxEvent e{};
    e.type = static_cast<VfxEventType>(g.type);
    e.emitterIndex = g.emitterIndex;
    e.particleId = g.particleId;
    e.tick = g.tick;
    e.position = {g.positionAge.x, g.positionAge.y, g.positionAge.z};
    e.age = g.positionAge.w;
    e.velocity = {g.velocitySpeed.x, g.velocitySpeed.y, g.velocitySpeed.z};
    e.impactSpeed = g.velocitySpeed.w;
    e.normal = {g.normalLifetime.x, g.normalLifetime.y, g.normalLifetime.z};
    e.lifetime = g.normalLifetime.w;
    return e;
}

} // namespace cynebyr
