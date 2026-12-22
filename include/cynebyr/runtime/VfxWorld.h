#pragma once

// VfxWorld: main runtime facade.
//   * instances of VfxSystem placed with LWC double positions (WorldPos);
//   * Floating Origin: WorldSpace particles live relative to a double-precision origin that is
//     rebased (snapped to a coarse grid -> exact float deltas) when their instance moves away from it;
//   * LocalSpace particles stay centred on their instance (always near 0,0,0 in float);
//   * LOD by camera distance (spawn-rate scaling, collision / 3D fluid disable), frustum culling
//     (Pause / TickLowRate / Kill) and global CPU / GPU particle budgets;
//   * CPU emitters are simulated here; GPU / Hybrid emitters produce GpuEmitterFrame records
//     consumed by a GPU backend (CyNebyr::VulkanRunner, CyNebyr::CyveylExtension).

#include "cynebyr/core/JobSystem.h"
#include "cynebyr/core/Placement.h"
#include "cynebyr/core/Status.h"
#include "cynebyr/cpu/CpuParticleSim.h"
#include "cynebyr/fluid/CpuFluidSim.h"
#include "cynebyr/graph/VfxSystem.h"
#include "cynebyr/shared/GpuEmitterDesc.h"

#include <memory>
#include <span>
#include <vector>

namespace cynebyr {

struct VfxCamera {
    cyskalyr::DVec3 position{};
    cyskalyr::Frustum frustum{}; // camera-relative inward planes (inside = dot(n, p) + d >= 0); default: no culling
};

struct VfxWorldConfig {
    // The WorldSpace particles of an instance live relative to an origin of its own, that follows the instance: no
    // camera is needed, and the particles are the same whatever is looked at. false: a single origin for all the
    // instances, moved by setCamera() and rebaseOrigin() (precise near the camera only).
    bool originPerInstance = true;
    cysokl::f64 rebaseDistance = 204800.0; // move the origin when the instance (or the camera) is farther (cm)
    cysokl::f64 rebaseSnap = 6400.0;       // origin snapped to multiples of this (cm; integers -> exact deltas)
    cysokl::u32 maxCpuParticles = 2000000;
    cysokl::u32 maxGpuParticles = 16000000;
    SimdLevel simd = SimdLevel::Automatic;
    IJobSystem* jobs = nullptr;
    IVfxPhysicsCollision* physics = nullptr;
    IVfxEventSink* events = nullptr;
    cysokl::u32 grain = 2048;
    cysokl::u32 maxQueuedGpuTicks = 8; // see VfxWorld::queueGpuFrames()
    cysokl::u32 maxPostedEvents = 1024; // see VfxWorld::postEvents()
    // Memory of the simulators of destroyed effects, kept for the next ones (the oldest is given back first).
    cysokl::u64 spareSimulatorBytes = 64u * 1024u * 1024u;
    bool autoDestroy = false; // what setAutoDestroy() is at first for every effect
    VfxLimits limits{}; // spawn() refuses larger effects
};

// One effect of a world. That of a destroyed effect names no other one later.
struct VfxInstanceHandle {
    cysokl::u64 value = 0;
    [[nodiscard]] bool valid() const noexcept { return value != 0; }
    bool operator==(const VfxInstanceHandle&) const = default;
};

// One GPU dispatch worth of data for a Gpu / Hybrid emitter (backend fills the camera matrix).
struct GpuEmitterFrame {
    VfxInstanceHandle instance{};
    cysokl::u32 emitterIndex = 0;
    SimTarget target = SimTarget::Gpu;
    cysokl::u32 lodLevel = 0;
    cysokl::u64 worldTick = 0;       // tick() that made this step: VfxWorld::tickCount() at that time
    cyskalyr::DVec3 simOrigin{};     // absolute position of the origin of the particles during this step
    VfxPlacement placement{};        // of the effect during this step,
    VfxPlacement formerPlacement{};  // and when the living particles made their last one (Local emitter)
    cysokl::u32 onceSpawned = 0;     // of constants.frame.y, those asked for again if this step is given up
    gpu::GpuFrameConstants constants{};
};

// One GPU fluid grid step (FluidGrid2D3D.slang) for a Gpu / Hybrid fluid.
struct GpuFluidFrame {
    VfxInstanceHandle instance{};
    cysokl::u32 fluidIndex = 0;
    cysokl::u64 worldTick = 0; // as GpuEmitterFrame::worldTick
    gpu::GpuFluidGridDesc desc{};
    cyskalyr::Vec3 gridOriginCamRel{}; // first corner of the grid relative to the camera (volume ray-march)
    VfxPlacement placement{};          // of the effect: how the grid is turned and scaled from there
};

struct EmitterRuntimeInfo {
    cysokl::u32 lodLevel = 0;
    bool culled = false;
    bool active = true; // false while culled by CullBehavior::Pause or Kill: not simulated, nothing to draw
    cysokl::f32 rateScale = 1.0f;
    bool collisions = true;
    bool fluids = true;
    cysokl::u32 tick = 0;
    cyskalyr::DVec3 simOrigin{}; // of the last step: the particles are relative to it
};

struct VfxWorldStats {
    cysokl::u32 instances = 0;
    cysokl::u32 cpuEmitters = 0;
    cysokl::u32 gpuEmitters = 0;
    cysokl::u32 cpuAlive = 0;
    cysokl::u32 culledEmitters = 0;
    cysokl::u32 rebases = 0; // moves of an origin that particles were relative to, since the start
    cysokl::u32 eventsForwarded = 0;
    cysokl::u64 droppedGpuFrames = 0; // GPU steps given up, no consumer having run them in time
    cysokl::u64 droppedEvents = 0;    // posted beyond VfxWorldConfig::maxPostedEvents
};

class VfxWorld {
public:
    explicit VfxWorld(const VfxWorldConfig& config = {});
    ~VfxWorld();
    VfxWorld(const VfxWorld&) = delete;
    VfxWorld& operator=(const VfxWorld&) = delete;

    // Copies `system` (per-instance gameplay parameters) and allocates its simulators. An effect with
    // validation errors (validateSystem) or larger than VfxWorldConfig::limits is refused: the handle is
    // not valid() and `status`, when given, says why.
    VfxInstanceHandle spawn(const VfxSystem& system, const cyskalyr::DVec3& position, Status* status = nullptr);
    bool destroy(VfxInstanceHandle h);
    // Whether the effect is over, as of the last tick: nothing more can be born (rates, bursts, events) and nothing is
    // left, neither particles nor smoke. Also true once it is destroyed. A looping effect never is, unless the game
    // sets its rates to 0; nor is one paused by its distance (CullBehavior::Pause), which goes on later. On the GPU
    // the particles are not counted: they are gone when the last ones that may exist have lived their time. The time
    // of the steps given up (queueGpuFrames) is not lived, but no effect waits for it longer than the life of a particle.
    [[nodiscard]] bool isFinished(VfxInstanceHandle h) const noexcept;
    // Destroys the effect at the end of the tick that finishes it, after its last events.
    bool setAutoDestroy(VfxInstanceHandle h, bool enabled) noexcept;
    bool setPosition(VfxInstanceHandle h, const cyskalyr::DVec3& position);
    // Turns the effect, or makes it larger, around its position (no rotation and 1 at first), as of the next tick.
    // It is the same effect seen turned and `scale` times larger, at the same pace: places, directions, speeds,
    // accelerations, sizes, fluid grids. Only gravity and wind (Gravity, Drag, FluidGridDesc::gravityDir) keep the
    // direction they have in the world. The particles of a Local emitter turn and grow with it, living ones
    // included; those of a World one are born turned and scaled, then stay as they are, and the modules that hold a
    // place in the world keep it. The LOD distances are not scaled. false for an invalid handle, or a value that is
    // not a rotation / not a finite scale above 0.
    bool setRotation(VfxInstanceHandle h, const cyskalyr::Quat& rotation) noexcept;
    bool setScale(VfxInstanceHandle h, cysokl::f32 scale) noexcept;
    Status setParam(VfxInstanceHandle h, std::string_view name, cyskalyr::Vec4 value);
    [[nodiscard]] VfxSystem* system(VfxInstanceHandle h) noexcept;
    [[nodiscard]] const VfxSystem* system(VfxInstanceHandle h) const noexcept;

    // LOD, culling and the camera-relative data of the GPU steps.
    void setCamera(const VfxCamera& camera);
    // Moves floatingOrigin(), as setCamera() does when the camera is far from it. No particle depends on it, unless
    // VfxWorldConfig::originPerInstance is false: the WorldSpace ones are then shifted at the next tick.
    void rebaseOrigin(const cyskalyr::DVec3& newOrigin);
    // Steps every effect, shared between the threads of VfxWorldConfig::jobs (each on one thread, the largest ones
    // on all of them; the result does not depend on it), then delivers their events to VfxWorldConfig::events, on this thread, in the order
    // of the instances and of their emitters. The sink may spawn, destroy, move... any effect: a new one
    // starts at the next tick, a destroyed one delivers nothing more. tick() itself is ignored there.
    void tick(cysokl::f32 dt);

    [[nodiscard]] const VfxWorldConfig& config() const noexcept { return config_; }
    // Follows the camera. The particles are relative to simulationOrigin(), not to it.
    [[nodiscard]] const cyskalyr::DVec3& floatingOrigin() const noexcept { return origin_; }
    [[nodiscard]] const VfxCamera& camera() const noexcept { return camera_; }
    // Steps for the GPU backend, the oldest first. By default those of the last tick, replaced by the next
    // one: run them once after each tick().
    [[nodiscard]] std::span<const GpuEmitterFrame> gpuFrames() const noexcept { return gpuFrames_; }
    [[nodiscard]] std::span<const GpuFluidFrame> gpuFluidFrames() const noexcept { return gpuFluidFrames_; }
    // For a backend that runs at its own pace, a renderer (no tick, or several, between two frames): the steps
    // then stay until consumeGpuFrames(). Beyond VfxWorldConfig::maxQueuedGpuTicks ticks the oldest are given
    // up: their time and spawns are lost, not the moves of the floating origin. CyveylVfxExtension asks for it.
    void queueGpuFrames(bool enabled);
    // The steps up to this tick (GpuEmitterFrame::worldTick) were run.
    void consumeGpuFrames(cysokl::u64 worldTick);
    // Events that come from elsewhere: those of the Hybrid emitters, read back from the GPU by whoever steps them
    // (CyveylVfxExtension does it), a few frames late. The next tick() gives them to VfxWorldConfig::events before
    // those it makes, in the order they came, one call per emitter and step; also when their effect is over by then.
    // Everything is to be filled in: worldPosition, instance, system... Beyond VfxWorldConfig::maxPostedEvents between
    // two ticks they are dropped (VfxWorldStats::droppedEvents). On the thread of tick(); nothing without a sink.
    void postEvents(std::span<const VfxEvent> events);
    [[nodiscard]] cysokl::u64 tickCount() const noexcept { return tick_; }
    [[nodiscard]] const CpuFluidSim* cpuFluid(VfxInstanceHandle h, cysokl::u32 fluidIndex) const noexcept;
    [[nodiscard]] const CpuParticleSim* cpuSimulator(VfxInstanceHandle h, cysokl::u32 emitterIndex) const noexcept;
    [[nodiscard]] EmitterRuntimeInfo emitterInfo(VfxInstanceHandle h, cysokl::u32 emitterIndex) const noexcept;
    // Absolute position of the origin of the particles as they are now: the instance for a Local emitter, the
    // origin of its last step for a World one (after a rebase, it moves at the next step).
    [[nodiscard]] cyskalyr::DVec3 simulationOrigin(VfxInstanceHandle h, cysokl::u32 emitterIndex) const noexcept;
    void bindVelocityField(VfxInstanceHandle h, cysokl::u32 emitterIndex, const IVfxVelocityField* field) noexcept;
    [[nodiscard]] cyskalyr::DVec3 instancePosition(VfxInstanceHandle h) const noexcept;
    [[nodiscard]] VfxPlacement instancePlacement(VfxInstanceHandle h) const noexcept; // its rotation and scale
    [[nodiscard]] const VfxWorldStats& stats() const noexcept { return stats_; }

private:
    struct EmitterRuntime;
    struct Instance;
    [[nodiscard]] Instance* find(VfxInstanceHandle h) noexcept;
    [[nodiscard]] const Instance* find(VfxInstanceHandle h) const noexcept;
    [[nodiscard]] cyskalyr::DVec3 originNear(const cyskalyr::DVec3& place, const cyskalyr::DVec3& current) const noexcept;
    [[nodiscard]] const cyskalyr::DVec3& worldSpaceOrigin(const Instance& inst) const noexcept;
    void followInstance(Instance& inst) noexcept;
    struct Spare { // one or the other
        CpuParticleSim particles;
        std::unique_ptr<CpuFluidSim> fluid;
        std::size_t bytes = 0;
    };
    static void updateFinished(Instance& inst) noexcept;
    void remove(Instance& inst);
    void keepSimulators(Instance& inst);
    [[nodiscard]] Spare takeSpare(bool fluid, std::size_t bytes);
    void deliverEvents();
    void deliverPostedEvents();
    void dropGpuFrames(cysokl::u64 upToTick);
    void reserveGpuFrames();
    void planEmitter(Instance& inst, cysokl::u32 index, cysokl::f32 dt, cysokl::f32 cpuBudgetScale, cysokl::f32 gpuBudgetScale);
    void runPlans(cysokl::f32 dt);
    static void runPlan(Instance& inst, cysokl::f32 dt, IJobSystem* jobs);

    VfxWorldConfig config_;
    cyskalyr::DVec3 origin_{};
    VfxCamera camera_{};
    std::vector<std::unique_ptr<Instance>> instances_;
    std::vector<GpuEmitterFrame> gpuFrames_;
    std::vector<GpuFluidFrame> gpuFluidFrames_;
    std::vector<VfxEvent> eventStaging_;
    std::vector<VfxEvent> posted_;     // since the last tick
    std::vector<VfxEvent> delivering_; // those of before, while the sink may post others
    std::vector<Instance*> smallInstances_; // of the tick: stepped each on one thread
    std::vector<Spare> spares_; // the oldest first
    std::size_t spareBytes_ = 0;
    std::size_t liveGpuEmitters_ = 0; // each makes a step per tick
    std::size_t liveGpuFluids_ = 0;
    std::size_t liveSimulators_ = 0; // `spares_` has room for them all: tick() may destroy effects
    bool ticking_ = false;
    bool queueGpu_ = false;
    cysokl::u64 tick_ = 0;
    VfxWorldStats stats_{};
};

} // namespace cynebyr
