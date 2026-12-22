#pragma once

// Eulerian smoke / fire grid configuration (2D when dimX == 1: the vertical Y-Z plane; 3D otherwise).
// Lengths in cm (docs/FrameAndUnits.md).
// Simulated by CpuFluidSim (reference) and FluidGrid2D3D.slang (GPU); packed into
// gpu::GpuFluidGridDesc by packFluidGridDesc().

#include "cynebyr/core/Types.h"
#include "cynebyr/graph/VfxLimits.h"

#include <string>
#include <vector>

namespace cynebyr {

struct FluidSource {
    cyskalyr::Vec3 position{0.0f, 0.0f, 0.0f}; // grid space (cm from the grid min corner)
    cysokl::f32 radius = 50.0f;
    cyskalyr::Vec3 velocity{0.0f, 0.0f, 0.0f}; // cm/s
    cysokl::f32 velocityRate = 0.0f;   // 1/s blend towards `velocity`
    cysokl::f32 densityRate = 1.0f;    // density added per second at the centre
    cysokl::f32 temperature = 0.0f;    // target temperature (K above ambient)
    cysokl::f32 temperatureRate = 0.0f; // 1/s blend towards `temperature`
    cysokl::f32 fuelRate = 0.0f;       // fuel added per second
    cysokl::u32 enabled = 1;

    template <class Self, class V>
    static void visitFields(Self& self, V&& v) {
        v("position", self.position);
        v("radius", self.radius);
        v("velocity", self.velocity);
        v("velocityRate", self.velocityRate);
        v("densityRate", self.densityRate);
        v("temperature", self.temperature);
        v("temperatureRate", self.temperatureRate);
        v("fuelRate", self.fuelRate);
        v("enabled", self.enabled);
    }
    bool operator==(const FluidSource&) const = default;
};

struct FluidGridDesc {
    std::string name = "Fluid";
    SimTarget target = SimTarget::Cpu;
    cysokl::u32 dimX = 32;               // 1 = 2D grid (Y-Z plane)
    cysokl::u32 dimY = 32;
    cysokl::u32 dimZ = 32;
    cysokl::f32 cellSize = 10.0f;        // cm
    cyskalyr::Vec3 origin{-160.0f, -160.0f, 0.0f}; // grid min corner in system/emitter space
    cysokl::f32 velocityDissipation = 0.05f;   // 1/s exponential decay
    cysokl::f32 densityDissipation = 0.2f;
    cysokl::f32 temperatureDissipation = 0.8f;
    cysokl::f32 fuelDissipation = 0.5f;
    cysokl::f32 densityWeight = 5.0f;    // alpha: smoke weight pulling down (cm/s^2 per unit of density)
    cysokl::f32 temperatureLift = 35.0f; // beta: hot gas buoyancy (cm/s^2 per unit of temperature)
    cysokl::f32 ambientTemperature = 0.0f;
    cysokl::f32 vorticity = 0.25f;       // vorticity confinement epsilon (times the cell size)
    cysokl::f32 ignitionTemperature = 0.3f;
    cysokl::f32 burnRate = 2.0f;         // fuel consumed per second when ignited
    cysokl::f32 heatRelease = 3.0f;      // temperature gained per unit fuel burnt
    cysokl::f32 smokePerFuel = 0.6f;     // density produced per unit fuel burnt
    cysokl::f32 expansion = 0.5f;        // divergence source per unit fuel burnt (explosions)
    cysokl::u32 jacobiIterations = 30;
    cysokl::u32 maccormack = 0;
    cysokl::f32 maxVelocity = 5000.0f;   // CFL safety clamp (cm/s)
    cyskalyr::Vec3 gravityDir{0.0f, 0.0f, -1.0f}; // in the world, however the effect is turned
    std::vector<FluidSource> sources;

    [[nodiscard]] bool is3D() const noexcept { return dimX > 1; }
    // Held at 0xFFFFFFFF (a grid the solvers refuse) when the product does not fit in 32 bits.
    [[nodiscard]] cysokl::u32 cellCount() const noexcept {
        const cysokl::u64 cells = gridCells(dimX, dimY, dimZ);
        return cells < 0xFFFFFFFFu ? static_cast<cysokl::u32>(cells) : 0xFFFFFFFFu;
    }
    // Whether the solvers can hold this grid: at least a 2D plane, cells of a size, countable in 32 bits.
    [[nodiscard]] bool validGrid() const noexcept {
        return dimX >= 1 && dimY >= 2 && dimZ >= 2 && cellSize > 0.0f && cellCount() != 0xFFFFFFFFu;
    }
    [[nodiscard]] cyskalyr::Vec3 extent() const noexcept {
        return {static_cast<cysokl::f32>(dimX) * cellSize, static_cast<cysokl::f32>(dimY) * cellSize, static_cast<cysokl::f32>(dimZ) * cellSize};
    }

    template <class Self, class V>
    static void visitFields(Self& self, V&& v) {
        v("name", self.name);
        v("dimX", self.dimX);
        v("dimY", self.dimY);
        v("dimZ", self.dimZ);
        v("cellSize", self.cellSize);
        v("origin", self.origin);
        v("velocityDissipation", self.velocityDissipation);
        v("densityDissipation", self.densityDissipation);
        v("temperatureDissipation", self.temperatureDissipation);
        v("fuelDissipation", self.fuelDissipation);
        v("densityWeight", self.densityWeight);
        v("temperatureLift", self.temperatureLift);
        v("ambientTemperature", self.ambientTemperature);
        v("vorticity", self.vorticity);
        v("ignitionTemperature", self.ignitionTemperature);
        v("burnRate", self.burnRate);
        v("heatRelease", self.heatRelease);
        v("smokePerFuel", self.smokePerFuel);
        v("expansion", self.expansion);
        v("jacobiIterations", self.jacobiIterations);
        v("maccormack", self.maccormack);
        v("maxVelocity", self.maxVelocity);
        v("gravityDir", self.gravityDir);
    }
    bool operator==(const FluidGridDesc&) const = default;
};

} // namespace cynebyr
