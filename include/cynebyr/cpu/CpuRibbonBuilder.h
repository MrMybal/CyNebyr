#pragma once

// CPU ribbon / trail / beam geometry builder (same algorithm as RibbonBuilder.slang):
// particles are grouped by RibbonId and ordered by ParticleId (oldest -> youngest), each point
// becomes two camera-facing vertices (triangle strip). Allocation-free after reserve().

#include "cynebyr/core/FrameAllocator.h"
#include "cynebyr/cpu/CpuParticleSim.h"

#include <span>

namespace cynebyr {

struct RibbonVertex {
    Vec3 position{}; // simulation space
    f32 u = 0.0f;    // along the ribbon (segment index * uvTiling)
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    f32 v = 0.0f;    // 0 / 1 across the ribbon
    f32 ribbonId = 0.0f;
    f32 pad0 = 0.0f;
    f32 pad1 = 0.0f;
};
static_assert(sizeof(RibbonVertex) == 48);

struct RibbonRange {
    u32 ribbonId = 0;
    u32 firstVertex = 0;
    u32 vertexCount = 0; // triangle strip
};

class CpuRibbonBuilder {
public:
    void reserve(u32 maxParticles);
    // Returns the number of vertices written (2 per ribbon point). `ranges` receives one strip per
    // ribbon (at most ranges.size()). `cameraPos` in simulation space.
    u32 build(const CpuParticleSim& sim, const BindRibbon& params, const Vec3& cameraPos, std::span<RibbonVertex> out,
              std::span<RibbonRange> ranges, u32* rangeCount);

private:
    AlignedArray<u32> order_;
    AlignedArray<u64> keys_;
};

} // namespace cynebyr
