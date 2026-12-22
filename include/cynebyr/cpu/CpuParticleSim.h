#pragma once

// CPU SIMD particle simulator (SoA, 64-byte aligned streams, deterministic, zero allocation in
// step()). Evaluates the exact same VfxModuleGraph that SlangCodegen compiles for the GPU.
//
// Frame order (identical in the generated Slang kernels):
//   1. floating-origin shift (WorldSpace emitters), turn of the effect since the last step (LocalSpace ones)
//   2. update  : age += dt, Update modules in stage order, p += v * dt, Collision modules,
//                death = age >= lifetime || KillBox
//   3. events  : OnCollision (index order), OnDeath (index order) then swap-remove compaction
//   4. spawn   : timeline spawns [spawnBaseId, +n) then event spawns, Init modules, OnSpawn
// Randomness: cyskalyr::pcgHash(seed, particleId, 0, rngStream(moduleIndex, k)) -> independent of slots,
// thread count and SIMD level.

#include "cynebyr/core/Cpu.h"
#include "cynebyr/core/FrameAllocator.h"
#include "cynebyr/core/JobSystem.h"
#include "cynebyr/core/Placement.h"
#include "cynebyr/core/Status.h"
#include "cynebyr/cpu/EventSink.h"
#include "cynebyr/cpu/PhysicsCollisionHook.h"
#include "cynebyr/graph/AttributeLayout.h"
#include "cynebyr/graph/VfxEmitter.h"

#include <span>
#include <vector>

namespace cynebyr {

namespace simd {
struct Vec3Streams;
}

// Velocity field the simulator can sample (CpuFluidSim implements it: fluid -> particle coupling).
class IVfxVelocityField {
public:
    virtual ~IVfxVelocityField() = default;
    // `systemPos` is relative to the effect (VfxWorld::instancePosition), whatever the space of the emitter, and
    // so is the velocity: in its axes and units, before its rotation and its scale (VfxPlacement).
    // Must be thread-safe (read-only) and allocation-free.
    [[nodiscard]] virtual cyskalyr::Vec3 sampleVelocity(const cyskalyr::Vec3& systemPos) const noexcept = 0;
};

struct CpuSimConfig {
    SimdLevel simd = SimdLevel::Automatic;
    IJobSystem* jobs = nullptr;            // nullptr -> serial
    cysokl::u32 grain = 2048;                      // particles per job chunk (rounded to 64)
    IVfxPhysicsCollision* physics = nullptr; // DepthCollision / RayQueryCollision / PhysicsCollision
    IVfxEventSink* events = nullptr;       // receives the events of each step (optional)
    cysokl::u32 emitterIndex = 0;
};

struct CpuStepContext {
    cysokl::f32 dt = 1.0f / 60.0f;
    cysokl::f32 time = 0.0f;
    cysokl::u32 tick = 0;
    cysokl::u32 spawnCount = 0;           // timeline spawns this frame
    cysokl::u32 spawnBaseId = 0;          // first particle id of the timeline spawns
    cysokl::u32 eventSpawnBaseId = 0;     // first particle id of event spawns (SpawnFromEvents)
    cysokl::u32 eventSpawnIds = 0xFFFFFFFFu; // how many ids are kept for them: no more are born
    cyskalyr::Vec3 spawnOrigin{};           // emitter origin in simulation space
    cyskalyr::Vec3 originShift{};           // floating-origin delta subtracted from every particle
    cyskalyr::DVec3 simOrigin{};         // absolute position of the simulation-space origin (physics hook, places of a World emitter)
    cyskalyr::Vec3 systemToSim{};           // place of the effect in simulation space (velocity field); 0 for a Local emitter
    bool collisionsEnabled = true;
    bool fluidEnabled = true;
    std::span<const VfxEvent> parentEvents{}; // events of the SpawnFromEvents source emitter
    cyskalyr::Vec3 parentToSim{};            // added to their positions: parent space -> simulation space
    VfxPlacement placement{};               // of the effect: for what is born, and for the modules
    VfxPlacement change{};                  // of a Local emitter since its last step: its particles follow
    VfxPlacement parentChange{};            // of the effect since the parentEvents, between two Local emitters
};

struct CpuSimStats {
    cysokl::u32 alive = 0;
    cysokl::u32 spawned = 0;
    cysokl::u32 eventSpawned = 0;
    cysokl::u32 killed = 0;
    cysokl::u32 collisions = 0;
    cysokl::u32 events = 0;
    cysokl::u32 eventsDropped = 0;
    cysokl::u32 spawnDropped = 0; // capacity overflow
};

class CpuParticleSim {
public:
    CpuParticleSim() = default;
    CpuParticleSim(const CpuParticleSim&) = delete;
    CpuParticleSim& operator=(const CpuParticleSim&) = delete;
    CpuParticleSim(CpuParticleSim&&) noexcept = default;
    CpuParticleSim& operator=(CpuParticleSim&&) noexcept = default;

    // Allocates everything (streams, scratch, event buffers). `emitter` must outlive the simulator;
    // its module *values* may change between steps (hot reload), its topology may not
    // (call initialize() again after a topology change).
    // On a simulator already used: starts again, in the memory it has when that is enough.
    Status initialize(const VfxEmitter& emitter, const CpuSimConfig& config);
    void bindVelocityField(const IVfxVelocityField* field) noexcept { velocityField_ = field; }
    void setEventSink(IVfxEventSink* sink) noexcept { config_.events = sink; }
    void setJobSystem(IJobSystem* jobs) noexcept { config_.jobs = jobs; }

    // Zero heap allocation.
    void step(const CpuStepContext& ctx);
    // Floating-origin rebase outside step() (SIMD).
    void applyOriginShift(const cyskalyr::Vec3& delta) noexcept;
    void clear() noexcept;
    // Memory of its arrays, and what they need for an emitter (to choose a simulator to use again).
    [[nodiscard]] std::size_t memoryBytes() const noexcept;
    [[nodiscard]] static std::size_t memoryFor(const VfxEmitter& emitter) noexcept;

    [[nodiscard]] bool initialized() const noexcept { return emitter_ != nullptr; }
    [[nodiscard]] cysokl::u32 aliveCount() const noexcept { return alive_; }
    [[nodiscard]] cysokl::u32 capacity() const noexcept { return capacity_; }
    [[nodiscard]] const AttributeLayout& layout() const noexcept { return layout_; }
    [[nodiscard]] SimdLevel simdLevel() const noexcept { return level_; }
    [[nodiscard]] const CpuSimStats& stats() const noexcept { return stats_; }
    [[nodiscard]] cysokl::u32 eventCapacity() const noexcept { return static_cast<cysokl::u32>(events_.size()); }
    [[nodiscard]] std::span<const VfxEvent> frameEvents() const noexcept { return {events_.data(), eventCount_}; }
    [[nodiscard]] const VfxEmitter* emitter() const noexcept { return emitter_; }

    // Raw SoA stream (component c of attribute id); empty span if the attribute is absent.
    [[nodiscard]] std::span<const cysokl::f32> stream(AttributeId id, cysokl::u32 component = 0) const noexcept;
    [[nodiscard]] cysokl::u32 particleId(cysokl::u32 index) const noexcept;
    [[nodiscard]] cyskalyr::Vec3 position(cysokl::u32 index) const noexcept;
    [[nodiscard]] cyskalyr::Vec3 velocity(cysokl::u32 index) const noexcept;
    // Size (cm) of the particles when there is no AttributeId::Size.
    [[nodiscard]] cysokl::f32 defaultSize() const noexcept { return defaultSize_; }
    [[nodiscard]] cyskalyr::Aabb computeBounds() const noexcept;

private:
    struct Op {
        ModuleType type;
        cysokl::u32 moduleIndex;
        cysokl::u32 aux; // InitMeshSurface: offset of its area CDF in meshCdf_
    };

    [[nodiscard]] cysokl::f32* s(cysokl::u32 streamIndex) noexcept { return streams_.data() + static_cast<std::size_t>(streamIndex) * paddedCapacity_; }
    [[nodiscard]] const cysokl::f32* s(cysokl::u32 streamIndex) const noexcept {
        return streams_.data() + static_cast<std::size_t>(streamIndex) * paddedCapacity_;
    }
    [[nodiscard]] cysokl::f32* attr(AttributeId id, cysokl::u32 c = 0) noexcept { return s(layout_.stream(id) + c); }

    void updateRange(const CpuStepContext& ctx, cysokl::u32 begin, cysokl::u32 end, cysokl::u32 worker) noexcept;
    // The Update modules, on places and speeds that may be copies in the axes of the effect.
    void updateModules(const CpuStepContext& ctx, cysokl::u32 begin, cysokl::u32 end, const simd::Vec3Streams& places,
                       const simd::Vec3Streams& speeds) noexcept;
    void physicsRange(const CpuStepContext& ctx, const VfxModule& module, cysokl::u32 begin, cysokl::u32 end, cysokl::u32 worker) noexcept;
    void emitEvent(VfxEventType type, cysokl::u32 index, const CpuStepContext& ctx, cysokl::u32& budget) noexcept;
    void copyParticle(cysokl::u32 dst, cysokl::u32 src) noexcept;
    void initParticle(cysokl::u32 index, cysokl::u32 id, const cyskalyr::Vec3& origin, const cyskalyr::Vec3& inheritVelocity, const CpuStepContext& ctx) noexcept;

    const VfxEmitter* emitter_ = nullptr;
    CpuSimConfig config_{};
    SimdLevel level_ = SimdLevel::Scalar;
    const void* kernels_ = nullptr; // simd::Kernels
    const IVfxVelocityField* velocityField_ = nullptr;
    AttributeLayout layout_{};
    cysokl::u32 capacity_ = 0;
    cysokl::u32 paddedCapacity_ = 0;
    cysokl::u32 alive_ = 0;
    cysokl::f32 defaultSize_ = kDefaultParticleSize;
    std::size_t moduleCount_ = 0;
    std::vector<Op> spawnOps_;
    std::vector<Op> initOps_;
    std::vector<Op> updateOps_;
    std::vector<Op> collisionOps_;
    const EmitEventOnSpawn* onSpawn_ = nullptr;
    const EmitEventOnDeath* onDeath_ = nullptr;
    const EmitEventOnCollision* onCollision_ = nullptr;
    const SpawnFromEvents* spawnFromEvents_ = nullptr;
    std::vector<cysokl::f32> meshCdf_; // InitMeshSurface area CDF (built in initialize)
    std::vector<SharedArray<cyskalyr::Vec3>> cdfOf_; // the meshes it was built from

    AlignedArray<cysokl::f32> streams_;
    AlignedArray<cysokl::u32> flags_;
    AlignedArray<cysokl::f32> colSpeed_;
    AlignedArray<cysokl::f32> colNx_;
    AlignedArray<cysokl::f32> colNy_;
    AlignedArray<cysokl::f32> colNz_;
    AlignedArray<VfxCollisionQuery> queries_;
    AlignedArray<VfxCollisionHit> hits_;
    AlignedArray<VfxEvent> events_;
    cysokl::u32 eventCount_ = 0;
    CpuSimStats stats_{};
};

} // namespace cynebyr
