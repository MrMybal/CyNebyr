#pragma once

// VfxWorld: main runtime facade.
//   * instances of VfxSystem placed with LWC double positions (WorldPos);
//   * Floating Origin: WorldSpace particles live relative to a double-precision origin that is
//     rebased (snapped to a power-of-two grid -> exact float deltas) when the camera moves away;
//   * LocalSpace particles stay centred on their instance (always near 0,0,0 in float);
//   * LOD by camera distance (spawn-rate scaling, collision / 3D fluid disable), frustum culling
//     (Pause / TickLowRate / Kill) and global CPU / GPU particle budgets;
//   * CPU emitters are simulated here; GPU / Hybrid emitters produce GpuEmitterFrame records
//     consumed by a GPU backend (CyNebyr::VulkanRunner, CyNebyr::CyveylExtension).

#include "cynebyr/core/JobSystem.h"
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
    WorldPos position{};
    Frustum frustum{}; // camera-relative inward planes (inside = dot(n, p) + d >= 0); default: no culling
};

struct VfxWorldConfig {
    f64 rebaseDistance = 204800.0; // rebase the floating origin when the camera is farther (cm)
    f64 rebaseSnap = 6400.0;       // origin snapped to multiples of this (cm; integers -> exact deltas)
    u32 maxCpuParticles = 2000000;
    u32 maxGpuParticles = 16000000;
    SimdLevel simd = SimdLevel::Automatic;
    IJobSystem* jobs = nullptr;
    IVfxPhysicsCollision* physics = nullptr;
    IVfxEventSink* events = nullptr;
    u32 grain = 2048;
};

struct VfxInstanceHandle {
    u32 value = 0;
    [[nodiscard]] bool valid() const noexcept { return value != 0; }
    bool operator==(const VfxInstanceHandle&) const = default;
};

// One GPU dispatch worth of data for a Gpu / Hybrid emitter (backend fills the camera matrix).
struct GpuEmitterFrame {
    VfxInstanceHandle instance{};
    u32 emitterIndex = 0;
    SimTarget target = SimTarget::Gpu;
    u32 lodLevel = 0;
    gpu::GpuFrameConstants constants{};
};

// One GPU fluid grid step (FluidGrid2D3D.slang) for a Gpu / Hybrid fluid.
struct GpuFluidFrame {
    VfxInstanceHandle instance{};
    u32 fluidIndex = 0;
    gpu::GpuFluidGridDesc desc{};
    Vec3 gridOriginCamRel{}; // grid min corner relative to the camera (volume ray-march)
};

struct EmitterRuntimeInfo {
    u32 lodLevel = 0;
    bool culled = false;
    f32 rateScale = 1.0f;
    bool collisions = true;
    bool fluids = true;
    u32 tick = 0;
    WorldPos simOrigin{};
};

struct VfxWorldStats {
    u32 instances = 0;
    u32 cpuEmitters = 0;
    u32 gpuEmitters = 0;
    u32 cpuAlive = 0;
    u32 culledEmitters = 0;
    u32 rebases = 0;
    u32 eventsForwarded = 0;
};

class VfxWorld {
public:
    explicit VfxWorld(const VfxWorldConfig& config = {});
    ~VfxWorld();
    VfxWorld(const VfxWorld&) = delete;
    VfxWorld& operator=(const VfxWorld&) = delete;

    // Copies `system` (per-instance gameplay parameters) and allocates its simulators.
    VfxInstanceHandle spawn(const VfxSystem& system, const WorldPos& position);
    bool destroy(VfxInstanceHandle h);
    bool setPosition(VfxInstanceHandle h, const WorldPos& position);
    Status setParam(VfxInstanceHandle h, std::string_view name, Vec4 value);
    [[nodiscard]] VfxSystem* system(VfxInstanceHandle h) noexcept;

    // May rebase the floating origin (WorldSpace particles are shifted at the next tick).
    void setCamera(const VfxCamera& camera);
    void rebaseOrigin(const WorldPos& newOrigin);
    void tick(f32 dt);

    [[nodiscard]] const WorldPos& floatingOrigin() const noexcept { return origin_; }
    [[nodiscard]] const VfxCamera& camera() const noexcept { return camera_; }
    [[nodiscard]] std::span<const GpuEmitterFrame> gpuFrames() const noexcept { return gpuFrames_; }
    [[nodiscard]] std::span<const GpuFluidFrame> gpuFluidFrames() const noexcept { return gpuFluidFrames_; }
    [[nodiscard]] const CpuFluidSim* cpuFluid(VfxInstanceHandle h, u32 fluidIndex) const noexcept;
    [[nodiscard]] const CpuParticleSim* cpuSimulator(VfxInstanceHandle h, u32 emitterIndex) const noexcept;
    [[nodiscard]] EmitterRuntimeInfo emitterInfo(VfxInstanceHandle h, u32 emitterIndex) const noexcept;
    // Absolute position of particle-space origin of an emitter (instance for Local, origin for World).
    [[nodiscard]] WorldPos simulationOrigin(VfxInstanceHandle h, u32 emitterIndex) const noexcept;
    void bindVelocityField(VfxInstanceHandle h, u32 emitterIndex, const IVfxVelocityField* field) noexcept;
    [[nodiscard]] WorldPos instancePosition(VfxInstanceHandle h) const noexcept;
    [[nodiscard]] const VfxWorldStats& stats() const noexcept { return stats_; }

private:
    struct EmitterRuntime;
    struct Instance;
    [[nodiscard]] Instance* find(VfxInstanceHandle h) noexcept;
    [[nodiscard]] const Instance* find(VfxInstanceHandle h) const noexcept;
    void tickEmitter(Instance& inst, u32 index, f32 dt, f32 cpuBudgetScale, f32 gpuBudgetScale);

    VfxWorldConfig config_;
    WorldPos origin_{};
    VfxCamera camera_{};
    std::vector<std::unique_ptr<Instance>> instances_;
    std::vector<GpuEmitterFrame> gpuFrames_;
    std::vector<GpuFluidFrame> gpuFluidFrames_;
    std::vector<VfxEvent> eventStaging_;
    VfxWorldStats stats_{};
};

} // namespace cynebyr
