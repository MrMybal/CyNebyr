#pragma once

// CPU reference Eulerian solver for 2D/3D smoke, fire and explosions. Same kernels, same order,
// same buffers (float4 cells) as shaders/cynebyr/FluidGrid2D3D.slang -> used for GPU parity.
//
// Collocated cell-centred grid, cell (x,y,z) -> x + y*nx + z*nx*ny, grid space in metres from the
// grid min corner (FluidGridDesc::origin in system / emitter space). Per step:
//   1. inject      sources (density, fuel, temperature, velocity)              in place
//   2. advect      semi-Lagrangian (+ optional MacCormack-style correction)    main -> tmp
//   3. combustion  fuel burn, heat, smoke, expansion, buoyancy, dissipation     tmp  -> main
//   4. curl        vorticity vector + magnitude                                 vel  -> aux
//   5. vorticity   confinement force                                            in place
//   6. divergence  (minus gas expansion source)                                 -> scalars.w
//   7. pressure    Jacobi ping-pong (even/odd), Neumann boundaries, warm start
//   8. project     v -= grad p, solid walls
// Zero allocation in step(); deterministic for any job system.

#include "cynebyr/core/FrameAllocator.h"
#include "cynebyr/core/JobSystem.h"
#include "cynebyr/core/Status.h"
#include "cynebyr/cpu/CpuParticleSim.h"
#include "cynebyr/fluid/FluidGridDesc.h"
#include "cynebyr/shared/GpuFluidDesc.h"

#include <span>
#include <vector>

namespace cynebyr {

struct FluidStats {
    f32 maxDivergenceBefore = 0.0f; // |div v| before projection (gas expansion excluded)
    f32 maxDivergenceAfter = 0.0f;  // after projection
    f32 maxSpeed = 0.0f;
    f32 totalDensity = 0.0f;
    f32 maxTemperature = 0.0f;
    f32 totalFuel = 0.0f;
    bool finite = true;
};

class CpuFluidSim final : public IVfxVelocityField {
public:
    Status initialize(const FluidGridDesc& desc, IJobSystem* jobs = nullptr);
    // Values of `desc` may change between steps (hot reload); dimensions may not.
    void setDesc(const FluidGridDesc& desc) noexcept;
    void step(f32 dt);
    void computeStats() noexcept;
    void reset() noexcept;

    // IVfxVelocityField: simPos in the fluid's system space (same space as FluidGridDesc::origin).
    [[nodiscard]] Vec3 sampleVelocity(const Vec3& simPos) const noexcept override;
    [[nodiscard]] Vec4 sampleScalars(const Vec3& simPos) const noexcept;

    [[nodiscard]] const FluidGridDesc& desc() const noexcept { return desc_; }
    [[nodiscard]] const FluidStats& stats() const noexcept { return stats_; }
    [[nodiscard]] f32 time() const noexcept { return time_; }
    [[nodiscard]] u32 cellCount() const noexcept { return cells_; }
    [[nodiscard]] std::span<const Vec4> velocity() const noexcept { return {velocity_.data(), cells_}; }
    [[nodiscard]] std::span<const Vec4> scalars() const noexcept { return {scalars_.data(), cells_}; }
    [[nodiscard]] std::span<const f32> pressure() const noexcept { return {pressure_.data(), cells_}; }
    [[nodiscard]] std::span<Vec4> velocityMutable() noexcept { return {velocity_.data(), cells_}; }
    [[nodiscard]] std::span<Vec4> scalarsMutable() noexcept { return {scalars_.data(), cells_}; }

private:
    template <class F>
    void forCells(F&& f);

    FluidGridDesc desc_{};
    std::vector<FluidSource> sources_; // reserved copy (no allocation in step)
    IJobSystem* jobs_ = nullptr;
    u32 nx_ = 0;
    u32 ny_ = 0;
    u32 nz_ = 0;
    u32 cells_ = 0;
    f32 time_ = 0.0f;
    AlignedArray<Vec4> velocity_;
    AlignedArray<Vec4> velocityTmp_;
    AlignedArray<Vec4> scalars_;
    AlignedArray<Vec4> scalarsTmp_;
    AlignedArray<f32> pressure_;
    AlignedArray<f32> pressureTmp_;
    AlignedArray<Vec4> aux_;
    FluidStats stats_{};
};

// Packs the GPU uniform block of FluidGrid2D3D.slang.
[[nodiscard]] gpu::GpuFluidGridDesc packFluidGridDesc(const FluidGridDesc& desc, f32 dt, f32 time) noexcept;
void packFluidSources(const FluidGridDesc& desc, std::vector<gpu::GpuFluidSource>& out);

// Blackbody colour (Tanner Helland fit, normalised RGB) and fire emission (== VolumeRaymarch.slang).
[[nodiscard]] Vec3 blackbodyRGB(f32 kelvin) noexcept;
[[nodiscard]] Vec3 fireEmission(f32 temperature, f32 scale) noexcept;

} // namespace cynebyr
