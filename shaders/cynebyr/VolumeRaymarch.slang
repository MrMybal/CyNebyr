// CyNebyr volumetric ray-march of 2D/3D fluid grids (smoke, fire, explosions, nebulae) into the
// HDR target of Cyveyl's TransparentAndVolumetric stage. Camera-relative space (LWC), reversed-Z
// depth for opaque occlusion, Beer-Lambert extinction, single-scattering towards a directional
// light (short shadow march) and blackbody emission from the temperature field.
//
// Entry point: csVolumeRaymarch (8x8 threads per tile).
#pragma once

#include "cynebyr/CyNebyrShared.slang"

#if CYN_BINDLESS
#define gVolume (gCynStorage[cynTable(CYN_TABLE_VOLUME_DESC)].Load<GpuVolumeRenderDesc>(0))
#define gVolumeScalars CynF4Buf(cynTable(CYN_TABLE_VOLUME_SCALARS))
#define gVolumeDepth gCynSampledFloat[cynTable(CYN_TABLE_VOLUME_DEPTH)]
#define gHdrTarget gCynStorageTex[cynTable(CYN_TABLE_VOLUME_HDR)]
#define gVolumeGrid (gCynStorage[cynTable(CYN_TABLE_VOLUME_GRID)].Load<GpuFluidGridDesc>(0))
#else
[[vk::binding(0, 0)]] ConstantBuffer<GpuVolumeRenderDesc> gVolume;
[[vk::binding(1, 0)]] StructuredBuffer<float4> gVolumeScalars; // x density, y temperature, z fuel
[[vk::binding(2, 0)]] Texture2D<float> gVolumeDepth;
[[vk::binding(3, 0)]] RWTexture2D<float4> gHdrTarget;
[[vk::binding(4, 0)]] ConstantBuffer<GpuFluidGridDesc> gVolumeGrid;
#endif

// Tanner Helland blackbody fit (1000 K - 40000 K), returns normalised RGB.
float3 cynBlackbody(float kelvin)
{
    float u = clamp(kelvin, 1000.0, 40000.0) / 100.0;
    float r = u <= 66.0 ? 1.0 : cynClamp01(1.29293618606 * pow(u - 60.0, -0.1332047592));
    float g = u <= 66.0 ? cynClamp01(0.39008157876 * log(u) - 0.63184144378)
                        : cynClamp01(1.12989086089 * pow(u - 60.0, -0.0755148492));
    float b = u >= 66.0 ? 1.0 : (u <= 19.0 ? 0.0 : cynClamp01(0.54320678911 * log(u - 10.0) - 1.19625408914));
    return float3(r, g, b);
}

// Simulation temperature (above ambient, arbitrary units) -> emitted radiance.
float3 cynFireEmission(float temperature, float scale)
{
    if (temperature <= 0.05)
        return float3(0.0, 0.0, 0.0);
    float kelvin = 800.0 + temperature * 1200.0;
    float k = kelvin / 1000.0;
    return cynBlackbody(kelvin) * (k * k * k * k) * 0.05 * scale;
}

float4 cynVolumeSample(float3 gridPos)
{
    uint4 dims = gVolumeGrid.dims;
    float3 g = gridPos * gVolumeGrid.cellDt.z - float3(0.5, 0.5, 0.5);
    float3 maxc = max(float3(float(dims.x) - 1.001, float(dims.y) - 1.001, float(dims.z) - 1.001), float3(0.0, 0.0, 0.0));
    g = clamp(g, float3(0.0, 0.0, 0.0), maxc);
    float3 f = floor(g);
    uint3 i0 = uint3(f);
    float3 a = g - f;
    uint3 i1 = min(i0 + uint3(1u, 1u, 1u), uint3(dims.x - 1u, dims.y - 1u, dims.z - 1u));
    uint sy = dims.x;
    uint sz = dims.x * dims.y;
    float4 c00 = lerp(gVolumeScalars[i0.z * sz + i0.y * sy + i0.x], gVolumeScalars[i0.z * sz + i0.y * sy + i1.x], a.x);
    float4 c10 = lerp(gVolumeScalars[i0.z * sz + i1.y * sy + i0.x], gVolumeScalars[i0.z * sz + i1.y * sy + i1.x], a.x);
    float4 c01 = lerp(gVolumeScalars[i1.z * sz + i0.y * sy + i0.x], gVolumeScalars[i1.z * sz + i0.y * sy + i1.x], a.x);
    float4 c11 = lerp(gVolumeScalars[i1.z * sz + i1.y * sy + i0.x], gVolumeScalars[i1.z * sz + i1.y * sy + i1.x], a.x);
    return lerp(lerp(c00, c10, a.y), lerp(c01, c11, a.y), a.z);
}

bool cynRayBox(float3 o, float3 d, float3 bmin, float3 bmax, out float t0, out float t1)
{
    float3 inv = 1.0 / d;
    float3 ta = (bmin - o) * inv;
    float3 tb = (bmax - o) * inv;
    float3 tmin = min(ta, tb);
    float3 tmax = max(ta, tb);
    t0 = max(max(tmin.x, tmin.y), max(tmin.z, 0.0));
    t1 = min(min(tmax.x, tmax.y), tmax.z);
    return t1 > t0;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csVolumeRaymarch(uint3 tid : SV_DispatchThreadID)
{
    uint2 px = tid.xy;
    if (px.x >= gVolume.params.x || px.y >= gVolume.params.y)
        return;
    float2 ndc = (float2(px) + 0.5) / float2(float(gVolume.params.x), float(gVolume.params.y)) * 2.0 - 1.0;
    // Reversed-Z: device depth 1 = near plane, 0 = infinity.
    float4 hNear = cynTransformColumns(gVolume.invViewProj[0], gVolume.invViewProj[1], gVolume.invViewProj[2],
                                    gVolume.invViewProj[3], float3(ndc, 1.0));
    float3 pNear = hNear.xyz / hNear.w;
    float3 dir = cynNormalizeSafe(pNear);
    float t0;
    float t1;
    float3 bmin = gVolume.gridMinCamRel.xyz;
    float3 bmax = gVolume.gridMaxCamRel.xyz;
    if (!cynRayBox(float3(0.0, 0.0, 0.0), dir, bmin, bmax, t0, t1))
        return;
    // Opaque occlusion from the scene depth buffer (linear distance along the ray).
    float scene = gVolumeDepth.Load(int3(int2(px), 0));
    if (scene > 0.0)
    {
        float4 hs = cynTransformColumns(gVolume.invViewProj[0], gVolume.invViewProj[1], gVolume.invViewProj[2],
                                     gVolume.invViewProj[3], float3(ndc, scene));
        t1 = min(t1, length(hs.xyz / hs.w));
    }
    float stepSize = max(gVolume.gridMaxCamRel.w, CYN_VOLUME_MIN_STEP);
    uint maxSteps = gVolume.params.z;
    float sigma = gVolume.extinction.x;
    float albedo = gVolume.extinction.y;
    float emissionScale = gVolume.extinction.z;
    float threshold = gVolume.extinction.w;
    float3 L = cynNormalizeSafe(gVolume.lightDir.xyz);
    uint shadowSteps = uint(gVolume.lightDir.w);

    float transmittance = 1.0;
    float3 radiance = float3(0.0, 0.0, 0.0);
    float t = t0 + stepSize * 0.5;
    for (uint i = 0u; i < maxSteps && t < t1; ++i)
    {
        float3 pos = dir * t;
        float4 s = cynVolumeSample(pos - bmin);
        if (s.x > threshold || s.y > 0.05)
        {
            float extinctionStep = sigma * s.x * stepSize;
            float stepT = exp(-extinctionStep);
            // Shadow towards the light.
            float shadowOptical = 0.0;
            for (uint k = 1u; k <= shadowSteps; ++k)
            {
                float3 sp = pos + L * (float(k) * stepSize * 2.0);
                if (any(sp < bmin) || any(sp > bmax))
                    break;
                shadowOptical = shadowOptical + sigma * cynVolumeSample(sp - bmin).x * stepSize * 2.0;
            }
            float3 inScatter = gVolume.lightColor.rgb * exp(-shadowOptical) + gVolume.lightColor.w;
            float3 emission = cynFireEmission(s.y, emissionScale);
            float3 source = inScatter * albedo * (1.0 - stepT) + emission * stepSize;
            radiance = radiance + transmittance * source;
            transmittance = transmittance * stepT;
            if (transmittance < 0.01)
                break;
        }
        t = t + stepSize;
    }
    float4 dst = gHdrTarget[px];
    gHdrTarget[px] = float4(dst.rgb * transmittance + radiance, dst.a);
}
