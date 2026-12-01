#pragma once

// Eulerian smoke / fire grid configuration (2D when dimZ == 1, 3D otherwise).
// Simulated by CpuFluidSim (reference) and FluidGrid2D3D.slang (GPU); packed into
// gpu::GpuFluidGridDesc by packFluidGridDesc().

#include "cynebyr/core/Types.h"

#include <string>
#include <vector>

namespace cynebyr {

struct FluidSource {
    Vec3 position{0.0f, 0.0f, 0.0f}; // grid space (metres from the grid min corner)
    f32 radius = 0.5f;
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    f32 velocityRate = 0.0f;   // 1/s blend towards `velocity`
    f32 densityRate = 1.0f;    // density added per second at the centre
    f32 temperature = 0.0f;    // target temperature (K above ambient)
    f32 temperatureRate = 0.0f; // 1/s blend towards `temperature`
    f32 fuelRate = 0.0f;       // fuel added per second
    u32 enabled = 1;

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
    u32 dimX = 32;
    u32 dimY = 32;
    u32 dimZ = 32;               // 1 = 2D grid
    f32 cellSize = 0.1f;         // metres
    Vec3 origin{-1.6f, 0.0f, -1.6f}; // grid min corner in system/emitter space
    f32 velocityDissipation = 0.05f;   // 1/s exponential decay
    f32 densityDissipation = 0.2f;
    f32 temperatureDissipation = 0.8f;
    f32 fuelDissipation = 0.5f;
    f32 densityWeight = 0.05f;   // alpha: smoke weight pulling down
    f32 temperatureLift = 0.35f; // beta: hot gas buoyancy
    f32 ambientTemperature = 0.0f;
    f32 vorticity = 0.25f;       // vorticity confinement epsilon
    f32 ignitionTemperature = 0.3f;
    f32 burnRate = 2.0f;         // fuel consumed per second when ignited
    f32 heatRelease = 3.0f;      // temperature gained per unit fuel burnt
    f32 smokePerFuel = 0.6f;     // density produced per unit fuel burnt
    f32 expansion = 0.5f;        // divergence source per unit fuel burnt (explosions)
    u32 jacobiIterations = 30;
    u32 maccormack = 0;
    f32 maxVelocity = 50.0f;     // CFL safety clamp (m/s)
    Vec3 gravityDir{0.0f, -1.0f, 0.0f};
    std::vector<FluidSource> sources;

    [[nodiscard]] bool is3D() const noexcept { return dimZ > 1; }
    [[nodiscard]] u32 cellCount() const noexcept { return dimX * dimY * dimZ; }
    [[nodiscard]] Vec3 extent() const noexcept {
        return {static_cast<f32>(dimX) * cellSize, static_cast<f32>(dimY) * cellSize, static_cast<f32>(dimZ) * cellSize};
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
