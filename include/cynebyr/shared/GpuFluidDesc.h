#ifndef CYNEBYR_SHARED_GPU_FLUID_DESC_H
#define CYNEBYR_SHARED_GPU_FLUID_DESC_H

// Eulerian fluid grid (2D/3D smoke, fire, explosions) and volumetric ray-march contract shared by
// CpuFluidSim (reference) and FluidGrid2D3D.slang / VolumeRaymarch.slang.
// Grid layout: cell (x, y, z) -> index x + y * dims.x + z * dims.x * dims.y ; 2D grids use dims.z = 1.

#include "cynebyr/shared/GpuCommon.h"

CYN_GPU_NAMESPACE_BEGIN

CYN_CONST(uint, CYN_FLUID_BINDING_DESC, 0u);        // ConstantBuffer<GpuFluidGridDesc>
CYN_CONST(uint, CYN_FLUID_BINDING_VELOCITY, 1u);    // RWStructuredBuffer<float4> velocity (xyz) ping
CYN_CONST(uint, CYN_FLUID_BINDING_VELOCITY_TMP, 2u); // RWStructuredBuffer<float4> velocity pong
CYN_CONST(uint, CYN_FLUID_BINDING_SCALARS, 3u);     // RWStructuredBuffer<float4> x density, y temperature, z fuel, w divergence source
CYN_CONST(uint, CYN_FLUID_BINDING_SCALARS_TMP, 4u); // RWStructuredBuffer<float4> scalars pong
CYN_CONST(uint, CYN_FLUID_BINDING_PRESSURE, 5u);    // RWStructuredBuffer<float>  pressure ping
CYN_CONST(uint, CYN_FLUID_BINDING_PRESSURE_TMP, 6u); // RWStructuredBuffer<float> pressure pong
CYN_CONST(uint, CYN_FLUID_BINDING_AUX, 7u);         // RWStructuredBuffer<float4> curl (xyz) + |curl| (w), divergence
CYN_CONST(uint, CYN_FLUID_BINDING_SOURCES, 8u);     // StructuredBuffer<GpuFluidSource>
CYN_CONST(uint, CYN_FLUID_BINDING_COUNT, 9u);

CYN_CONST(uint, CYN_FLUID_MAX_SOURCES, 16u);
CYN_CONST(uint, CYN_FLUID_GROUP_SIZE_3D, 4u); // 4x4x4 = 64 threads
CYN_CONST(uint, CYN_FLUID_GROUP_SIZE_2D, 8u); // 8x8x1 = 64 threads

struct GpuFluidGridDesc {
    uint4 dims;          // xyz = cell counts, w = 1 if 3D
    float4 cellDt;       // x = cell size (cm), y = dt, z = 1 / cell size, w = simulation time
    float4 dissipation;  // per-second exponential decay: x = velocity, y = density, z = temperature, w = fuel
    float4 buoyancy;     // x = density weight (alpha), y = temperature lift (beta), z = ambient temperature, w = vorticity epsilon
    float4 combustion;   // x = ignition temperature, y = burn rate (fuel/s), z = heat release, w = smoke per fuel
    float4 gridOrigin;   // xyz = grid min corner in emitter/simulation space, w = gas expansion per fuel burnt
    uint4 solver;        // x = Jacobi iterations, y = MacCormack (0/1), z = source count, w = Jacobi pass parity
    float4 gravity;      // xyz = gravity direction (unit, buoyancy acts opposite), w = max velocity clamp
};
CYN_SIZE_CHECK(GpuFluidGridDesc, 128);

struct GpuFluidSource {
    float4 positionRadius;   // xyz grid-space centre (cm from grid origin), w = radius
    float4 velocity;         // xyz injected velocity, w = velocity blend rate (1/s)
    float4 densityTempFuel;  // x = density/s, y = target temperature, z = fuel/s, w = temperature blend rate (1/s)
    float4 pulse;            // x = enabled (0/1), yzw reserved
};
CYN_SIZE_CHECK(GpuFluidSource, 64);

// Ray-march parameters for VolumeRaymarch.slang (camera-relative render space).
// In the axes and units of the effect: the grid is straight there, whatever the rotation and the scale of the effect.
struct GpuVolumeRenderDesc {
    float4 gridMinCamRel;    // xyz = grid min corner relative to camera, w = cell size
    float4 gridMaxCamRel;    // xyz = grid max corner relative to camera, w = step size (cm)
    float4 extinction;       // x = sigma_t per density, y = scattering albedo, z = emission scale, w = density threshold
    float4 lightDir;         // xyz = direction towards the light, w = shadow steps
    float4 lightColor;       // rgb radiance, w = ambient
    float4 invViewProj[4];   // camera-relative inverse view-projection columns
    uint4 params;            // x = width, y = height, z = max steps, w = 1 if reversed-Z
};
CYN_SIZE_CHECK(GpuVolumeRenderDesc, 160);

CYN_GPU_NAMESPACE_END

#if !CYN_LANG_SLANG
CYN_OFFSET_CHECK(cynebyr::gpu::GpuFluidGridDesc, solver, 96);
CYN_OFFSET_CHECK(cynebyr::gpu::GpuFluidSource, pulse, 48);
CYN_OFFSET_CHECK(cynebyr::gpu::GpuVolumeRenderDesc, invViewProj, 80);
#endif

#endif // CYNEBYR_SHARED_GPU_FLUID_DESC_H
