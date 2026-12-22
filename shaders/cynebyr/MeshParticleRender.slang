// CyNebyr mesh particles + light particles:
//   * instanced mesh rendering (any mesh, 3 vertices per triangle: [2i] position + u, [2i+1] normal + v),
//   * export of VkAccelerationStructureInstanceKHR records so Cyveyl's path tracer sees the debris,
//   * export of a compact emissive light list for Cyveyl ReSTIR DI.
#pragma once

#include "cynebyr/ParticleRuntime.slang"
#if CYN_USE_RENDER
#include "cynebyr/RenderCommon.slang"
#endif

#ifndef CYN_USE_MESH
#define CYN_USE_MESH 0
#endif
#ifndef CYN_USE_LIGHTS
#define CYN_USE_LIGHTS 0
#endif

// Orthonormal basis that puts the mesh's local up (+Z) along the velocity, rolled by `rotation`, scaled
// uniformly (docs/FrameAndUnits.md: same physical orientation as before the change of frame).
float3x3 cynParticleBasis(float3 velocity, float rotation, float scale)
{
    float3 f = cynNormalizeSafe(velocity);
    if (dot(f, f) < 0.5)
        f = CYN_WORLD_UP;
    float3 helper = abs(f.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(0.0, 1.0, 0.0);
    float3 t = cynNormalizeSafe(cross(f, helper));
    float3 b = cross(t, f);
    float s = sin(rotation);
    float c = cos(rotation);
    float3 t2 = t * c + b * s;
    float3 b2 = b * c - t * s;
    // Columns: x = -b2, y = t2, z = f.
    return float3x3(-b2.x * scale, t2.x * scale, f.x * scale,
                    -b2.y * scale, t2.y * scale, f.y * scale,
                    -b2.z * scale, t2.z * scale, f.z * scale);
}

#if CYN_USE_MESH
#if CYN_BINDLESS
#define gMeshVertices CynF4Buf(cynTable(CYN_TABLE_MESH_VERTICES))
#define gTlasInstances CynStructBuf<GpuTlasInstance>(cynTable(CYN_TABLE_TLAS_INSTANCES))
#else
[[vk::binding(23, 0)]] StructuredBuffer<float4> gMeshVertices;
[[vk::binding(22, 0)]] RWStructuredBuffer<GpuTlasInstance> gTlasInstances;
#endif

struct CynMeshVaryings
{
    float4 position : SV_Position;
    float3 normal : NORMAL0;
    float4 color : COLOR0;
    float4 currClip : TEXCOORD0;
    float4 prevClip : TEXCOORD1;
    float2 uv : TEXCOORD2;
};

CynMeshVaryings cynBuildMeshVertex(uint vertexId, float3 simPos, float3 velocity, float rotation, float scale,
                                   float4 color)
{
    float3x3 m = cynParticleBasis(velocity, rotation, scale);
    float4 place = gMeshVertices[vertexId * 2u];
    float4 facing = gMeshVertices[vertexId * 2u + 1u];
    float3 local = place.xyz;
    float3 n = facing.xyz;
    float3 world = mul(m, local);
    float3 camPos = simPos + gRender.simToCamera.xyz + world;
    float3 prevCamPos = simPos - velocity * gRender.cameraUp.w + gRender.prevSimToCamera.xyz + world;
    CynMeshVaryings o;
    o.currClip = cynTransformColumns(gRender.viewProj[0], gRender.viewProj[1], gRender.viewProj[2], gRender.viewProj[3], camPos);
    o.prevClip = cynTransformColumns(gRender.prevViewProj[0], gRender.prevViewProj[1], gRender.prevViewProj[2],
                                  gRender.prevViewProj[3], prevCamPos);
    o.position = o.currClip;
    o.normal = cynNormalizeSafe(mul(m, n));
    o.color = color;
    o.uv = float2(place.w, facing.w);
    return o;
}

// Opaque. Matt surface under the sun of the scene, or without one (CYN_RENDER_FLAG_SUN) lighter towards the sky.
float4 cynShadeMesh(CynMeshVaryings v)
{
    float3 color = v.color.rgb * cynMaterial(v.uv, float4(1.0, 1.0, 1.0, 1.0)).rgb;
    float3 n = cynNormalizeSafe(v.normal);
    if ((gRender.params.y & CYN_RENDER_FLAG_SUN) == 0u)
        return float4(color * (0.35 + 0.65 * cynClamp01(dot(n, CYN_WORLD_UP) * 0.5 + 0.5)), 1.0);
    float3 sun = gRender.sunColor.rgb * cynClamp01(dot(n, gRender.sunDirection.xyz)) * CYN_INV_PI;
    return float4(color * (sun + gRender.sunDirection.w), 1.0);
}

// Writes one TLAS instance (camera-relative transform, Cyveyl LWC convention).
void cynExportTlasInstance(float3 simPos, float3 velocity, float rotation, float scale, uint customIndex,
                           uint blasLow, uint blasHigh, uint maxInstances)
{
    uint index;
    CYN_ATOMIC_ADD(gCounters, CYN_COUNTER_TLAS_INSTANCES, 1u, index);
    if (index >= maxInstances)
        return;
    float3x3 m = cynParticleBasis(velocity, rotation, scale);
    float3 t = simPos + gFrame.simToCamera.xyz;
    GpuTlasInstance inst;
    inst.transform[0] = float4(m[0][0], m[0][1], m[0][2], t.x);
    inst.transform[1] = float4(m[1][0], m[1][1], m[1][2], t.y);
    inst.transform[2] = float4(m[2][0], m[2][1], m[2][2], t.z);
    inst.packed = uint4((customIndex & 0x00FFFFFFu) | (0xFFu << 24u), 0u | (0x01u << 24u), blasLow, blasHigh);
    gTlasInstances[index] = inst;
}
#endif

#if CYN_USE_LIGHTS
#if CYN_BINDLESS
#define gLights CynStructBuf<GpuLightParticle>(cynTable(CYN_TABLE_LIGHTS_OUT))
#else
[[vk::binding(16, 0)]] RWStructuredBuffer<GpuLightParticle> gLights;
#endif

void cynExportLight(float3 simPos, float radius, float3 color, float intensity, uint maxLights)
{
    uint index;
    CYN_ATOMIC_ADD(gCounters, CYN_COUNTER_LIGHTS, 1u, index);
    if (index >= maxLights)
        return;
    GpuLightParticle l;
    l.positionRadius = float4(simPos + gFrame.simToCamera.xyz, radius);
    l.colorIntensity = float4(color, intensity);
    gLights[index] = l;
}
#endif
