#pragma once

#include "cynebyr/core/Types.h"
#include "cynebyr/graph/VfxModules.h"

#include <array>
#include <string>

namespace cynebyr {

enum class CullBehavior : cysokl::u8 {
    None = 0,        // never culled
    Pause = 1,       // simulation frozen while culled
    TickLowRate = 2, // simulated every `lowRateInterval` seconds with accumulated dt
    Kill = 3,        // all particles killed, spawning stopped while culled
};

struct EmitterLodSettings {
    static constexpr cysokl::u32 kLevels = 4;
    // Distance thresholds between LOD 0|1, 1|2, 2|3 (cm from the camera).
    std::array<cysokl::f32, kLevels - 1> distances{4000.0f, 12000.0f, 40000.0f}; // cm
    // Spawn-rate multiplier per LOD level.
    std::array<cysokl::f32, kLevels> spawnRateScale{1.0f, 0.5f, 0.25f, 0.0f};
    cysokl::f32 maxDistance = 100000.0f;            // beyond: culled (see cullBehavior)
    cysokl::f32 disableCollisionDistance = 15000.0f; // collisions (RT / depth / physics) disabled beyond
    cysokl::f32 disableFluid3DDistance = 25000.0f;  // 3D fluid coupling / simulation disabled beyond
    CullBehavior cullBehavior = CullBehavior::Pause;
    cysokl::f32 lowRateInterval = 0.25f;
    cysokl::u32 frustumCulling = 1;
    bool operator==(const EmitterLodSettings&) const = default;
};

// One emitter = one module graph + execution settings. Compiled once to Slang and/or simulated
// on CPU; both paths read the same module values (hot-reload = change values, no recompile).
struct VfxEmitter {
    std::string name = "Emitter";
    SimTarget target = SimTarget::Cpu;
    SimSpace space = SimSpace::Local;
    cysokl::u32 capacity = 1024;
    cysokl::u32 seed = 1;
    cysokl::f32 duration = 0.0f;   // > 0: emitter stops spawning after `duration` seconds (unless looping)
    cysokl::u32 looping = 1;
    cysokl::f32 startDelay = 0.0f;
    cyskalyr::Vec3 localOffset{0.0f, 0.0f, 0.0f}; // spawn origin relative to the system instance
    cysokl::f32 boundsRadius = 1000.0f;         // conservative culling sphere around the instance (cm)
    cysokl::u32 maxEventsPerFrame = 32;          // Hybrid: bounded GPU->CPU readback per frame
    EmitterLodSettings lod{};
    VfxModuleGraph graph{};

    template <class M>
    VfxEmitter& add(M module) {
        graph.add(std::move(module));
        return *this;
    }
};

// Deterministic CPU spawn timeline (rate accumulator + bursts). Used for every SimTarget:
// GPU kernels receive the resulting count + base particle id in GpuFrameConstants.
struct EmitterSpawnState {
    static constexpr cysokl::u32 kMaxBurstModules = 16;
    cysokl::f32 time = 0.0f;
    cysokl::f32 rateAccumulator = 0.0f;
    cysokl::u32 nextParticleId = 0;
    std::array<cysokl::u32, kMaxBurstModules> burstsFired{};
    bool finished = false;
    cysokl::f64 preciseTime = 0.0; // see advanceClock()
    cysokl::u32 onceSpawned = 0;   // of the last step, the particles of the bursts that do not come again

    void reset() noexcept { *this = EmitterSpawnState{}; }
};

// Adds `dt` to a clock in seconds. Kept in f32, it would drift after a few hours of steps of 1/60 s, and stop
// after six days: from this time on it runs in f64, in `preciseTime` (0 before), and `time` is that rounded.
inline constexpr cysokl::f32 kPreciseTimeAfter = 1024.0f;
inline void advanceClock(cysokl::f32& time, cysokl::f64& preciseTime, cysokl::f32 dt) noexcept {
    if (preciseTime == 0.0) {
        const cysokl::f32 next = time + dt;
        if (next < kPreciseTimeAfter) {
            time = next;
            return;
        }
        preciseTime = static_cast<cysokl::f64>(time);
    }
    preciseTime += static_cast<cysokl::f64>(dt);
    time = static_cast<cysokl::f32>(preciseTime);
}

// A burst repeats at this interval (s) at the least: a shorter one is taken for it.
inline constexpr cysokl::f32 kMinBurstInterval = 1.0e-4f;
// So does a loop (VfxEmitter::duration).
inline constexpr cysokl::f32 kMinLoopDuration = 1.0e-4f;

// Advances `state` by dt and returns the number of particles to spawn this frame.
// `rateScale` = LOD x budget multiplier applied to continuous rates (bursts are scaled too, and keep a particle).
// At 0, a burst that does not come again (not repeated for ever, emitter not looping) waits for a scale above 0, for
// as long as its particles would have lived. The result is held at 0xFFFFFFFF.
[[nodiscard]] cysokl::u32 advanceSpawnTimeline(const VfxEmitter& emitter, EmitterSpawnState& state, cysokl::f32 dt,
                                       cysokl::f32 rateScale) noexcept;

// Nothing more will come from the rates and the bursts, as they are now (a rate of 0 brings nothing). The events
// of a parent (SpawnFromEvents) are another matter.
[[nodiscard]] bool spawnTimelineOver(const VfxEmitter& emitter, const EmitterSpawnState& state) noexcept;
// No particle of the emitter lives longer (s).
[[nodiscard]] cysokl::f32 longestLifetime(const VfxEmitter& emitter) noexcept;

} // namespace cynebyr
