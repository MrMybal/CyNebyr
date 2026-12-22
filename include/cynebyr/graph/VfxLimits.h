#pragma once

// Largest sizes an effect may ask for. A `.cynebyr` file is data from outside: without a maximum, a
// damaged or hostile one could ask for any amount of memory, or for sizes that wrap in 32 bits.
// loadVfxSystem(), validateSystem() and VfxWorld::spawn() refuse an effect above them, with a message.
// The defaults are generous; a game raises or lowers them (VfxWorldConfig::limits, loadVfxSystem).

#include <cysokl/types/Primitives.h>

namespace cynebyr {

// a * b, held at the largest u64 instead of wrapping.
[[nodiscard]] constexpr cysokl::u64 saturatingMul(cysokl::u64 a, cysokl::u64 b) noexcept {
    return b != 0 && a > ~cysokl::u64{0} / b ? ~cysokl::u64{0} : a * b;
}
// Cells of an nx * ny * nz grid, held at the largest u64 instead of wrapping.
[[nodiscard]] constexpr cysokl::u64 gridCells(cysokl::u32 nx, cysokl::u32 ny, cysokl::u32 nz) noexcept {
    return saturatingMul(saturatingMul(nx, ny), nz);
}

// Every maximum is for one whole effect (the sum over its emitters, its grids...).
struct VfxLimits {
    cysokl::u32 maxParticles = 16777216u;        // VfxEmitter::capacity
    cysokl::u32 maxEventsPerFrame = 1048576u;    // EmitEvent* maxPerFrame (event buffers)
    cysokl::u32 maxFluidCells = 16777216u;       // FluidGridDesc dimensions (256^3)
    cysokl::u32 maxFluidIterations = 4096u;      // FluidGridDesc::jacobiIterations, of each grid
    cysokl::u32 maxVectorFieldCells = 16777216u; // VectorField3D dimensions (256^3)
    cysokl::u32 maxRibbonSegments = 16777216u;   // InitRibbon::ribbonCount * BindRibbon::maxSegments
    cysokl::u32 maxLights = 1048576u;            // BindLight::maxLights

    bool operator==(const VfxLimits&) const = default;
};

} // namespace cynebyr
