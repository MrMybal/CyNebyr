#pragma once

// CPU reference Eulerian solver for 2D/3D smoke, fire and explosions. Same kernels, same order,
// same buffers (float4 cells) as shaders/cynebyr/FluidGrid2D3D.slang -> used for GPU parity.
//
// Collocated cell-centred grid, cell (x,y,z) -> x + y*nx + z*nx*ny, grid space in cm from the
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
    cysokl::f32 maxDivergenceBefore = 0.0f; // |div v| before projection (gas expansion excluded)
    cysokl::f32 maxDivergenceAfter = 0.0f;  // after projection
    cysokl::f32 maxSpeed = 0.0f;
    cysokl::f32 totalDensity = 0.0f;
    cysokl::f32 maxTemperature = 0.0f;
    cysokl::f32 totalFuel = 0.0f;
    bool finite = true;
};

class CpuFluidSim final : public IVfxVelocityField {
public:
    // Again on a simulator already used: starts from an empty grid, in the memory it has when that is enough.
    Status initialize(const FluidGridDesc& desc, IJobSystem* jobs = nullptr);
    [[nodiscard]] std::size_t memoryBytes() const noexcept;
    [[nodiscard]] static std::size_t memoryFor(const FluidGridDesc& desc) noexcept;
    // Values of `desc` may change between steps (hot reload); dimensions may not.
    void setDesc(const FluidGridDesc& desc) noexcept;
    void setJobSystem(IJobSystem* jobs) noexcept { jobs_ = jobs; }
    // How the grid is turned in the world, where FluidGridDesc::gravityDir is a direction.
    void setRotation(const cyskalyr::Quat& rotation) noexcept { rotation_ = rotation; }
    void step(cysokl::f32 dt);
    void computeStats() noexcept;
    void reset() noexcept;

    // IVfxVelocityField: simPos in the fluid's system space (same space as FluidGridDesc::origin).
    [[nodiscard]] cyskalyr::Vec3 sampleVelocity(const cyskalyr::Vec3& simPos) const noexcept override;
    [[nodiscard]] cyskalyr::Vec4 sampleScalars(const cyskalyr::Vec3& simPos) const noexcept;

    [[nodiscard]] const FluidGridDesc& desc() const noexcept { return desc_; }
    [[nodiscard]] const FluidStats& stats() const noexcept { return stats_; }
    [[nodiscard]] cysokl::f32 time() const noexcept { return time_; }
    [[nodiscard]] cysokl::u32 cellCount() const noexcept { return cells_; }
    [[nodiscard]] std::span<const cyskalyr::Vec4> velocity() const noexcept { return {velocity_.data(), cells_}; }
    [[nodiscard]] std::span<const cyskalyr::Vec4> scalars() const noexcept { return {scalars_.data(), cells_}; }
    [[nodiscard]] std::span<const cysokl::f32> pressure() const noexcept { return {pressure_.data(), cells_}; }
    [[nodiscard]] std::span<cyskalyr::Vec4> velocityMutable() noexcept { return {velocity_.data(), cells_}; }
    [[nodiscard]] std::span<cyskalyr::Vec4> scalarsMutable() noexcept { return {scalars_.data(), cells_}; }

private:
    template <class F>
    void forCells(F&& f);

    FluidGridDesc desc_{};
    cyskalyr::Quat rotation_{};
    std::vector<FluidSource> sources_; // reserved copy (no allocation in step)
    IJobSystem* jobs_ = nullptr;
    cysokl::u32 nx_ = 0;
    cysokl::u32 ny_ = 0;
    cysokl::u32 nz_ = 0;
    cysokl::u32 cells_ = 0;
    cysokl::f32 time_ = 0.0f;
    cysokl::f64 preciseTime_ = 0.0; // see advanceClock()
    AlignedArray<cyskalyr::Vec4> velocity_;
    AlignedArray<cyskalyr::Vec4> velocityTmp_;
    AlignedArray<cyskalyr::Vec4> scalars_;
    AlignedArray<cyskalyr::Vec4> scalarsTmp_;
    AlignedArray<cysokl::f32> pressure_;
    AlignedArray<cysokl::f32> pressureTmp_;
    AlignedArray<cyskalyr::Vec4> aux_;
    FluidStats stats_{};
};

// Packs the GPU uniform block of FluidGrid2D3D.slang.
[[nodiscard]] gpu::GpuFluidGridDesc packFluidGridDesc(const FluidGridDesc& desc, cysokl::f32 dt, cysokl::f32 time,
                                                      const cyskalyr::Quat& rotation = {}) noexcept; // as CpuFluidSim::setRotation()
void packFluidSources(const FluidGridDesc& desc, std::vector<gpu::GpuFluidSource>& out);

// Blackbody colour (Tanner Helland fit, normalised RGB) and fire emission (== VolumeRaymarch.slang).
[[nodiscard]] cyskalyr::Vec3 blackbodyRGB(cysokl::f32 kelvin) noexcept;
[[nodiscard]] cyskalyr::Vec3 fireEmission(cysokl::f32 temperature, cysokl::f32 scale) noexcept;

} // namespace cynebyr
