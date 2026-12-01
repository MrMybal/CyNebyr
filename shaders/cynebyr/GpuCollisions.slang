// CyNebyr GPU collisions:
//   * analytic planes (shared with the CPU simulator, bit-for-bit operation order);
//   * scene depth buffer (reversed-Z infinite projection, Cyveyl convention) with optional
//     G-buffer normals and a Hi-Z pyramid early-out;
//   * hardware ray queries against Cyveyl's TLAS (VK_KHR_ray_query).
#pragma once

#include "cynebyr/ParticleRuntime.slang"

#ifndef CYN_USE_NORMALS
#define CYN_USE_NORMALS 0
#endif
#ifndef CYN_USE_HIZ
#define CYN_USE_HIZ 0
#endif
#ifndef CYN_USE_RAYQUERY
#define CYN_USE_RAYQUERY 0
#endif

static const uint CYN_COLLIDED = 2u;

struct CynCollision
{
    uint flags;
    float speed;
    float3 normal;
};

CynCollision cynNoCollision()
{
    CynCollision c;
    c.flags = 0u;
    c.speed = 0.0;
    c.normal = float3(0.0, 0.0, 0.0);
    return c;
}

// Same response as simd::ScalarOps::plane / CpuParticleSim respond().
void cynRespond(inout float3 v, float3 n, float restitution, float friction, inout CynCollision col)
{
    float vn = n.x * v.x + n.y * v.y + n.z * v.z;
    if (vn < 0.0)
    {
        float vnx = n.x * vn;
        float vny = n.y * vn;
        float vnz = n.z * vn;
        float keep = 1.0 - friction;
        v = float3((v.x - vnx) * keep - vnx * restitution, (v.y - vny) * keep - vny * restitution,
                   (v.z - vnz) * keep - vnz * restitution);
        col.flags = col.flags | CYN_COLLIDED;
        col.speed = 0.0 - vn;
        col.normal = n;
    }
}

void cynPlaneCollide(inout float3 p, inout float3 v, float3 n, float offset, float radius, float restitution,
                     float friction, inout CynCollision col)
{
    float dist = n.x * p.x + n.y * p.y + n.z * p.z + offset - radius;
    if (dist < 0.0)
    {
        p = float3(p.x - n.x * dist, p.y - n.y * dist, p.z - n.z * dist);
        cynRespond(v, n, restitution, friction, col);
    }
}

#if CYN_USE_DEPTH
#if CYN_BINDLESS
#define gNormals gCynSampled4[cynTable(CYN_TABLE_NORMALS_TEXTURE)]
#define gHiZ gCynSampledFloat[cynTable(CYN_TABLE_HIZ_TEXTURE)]
#else
#if CYN_USE_NORMALS
[[vk::binding(14, 0)]] Texture2D<float4> gNormals;
#endif
#if CYN_USE_HIZ
[[vk::binding(18, 0)]] Texture2D<float> gHiZ;
#endif
#endif

// Projects the camera-relative position; returns false when off-screen / behind the camera.
bool cynProjectToScreen(float3 camRel, out uint2 pixel, out float particleW)
{
    float4 clip = cynTransformColumns(gFrame.viewProj[0], gFrame.viewProj[1], gFrame.viewProj[2], gFrame.viewProj[3], camRel);
    particleW = clip.w;
    pixel = uint2(0u, 0u);
    if (clip.w <= 1e-4)
        return false;
    float2 ndc = clip.xy / clip.w;
    if (any(ndc < float2(-1.0, -1.0)) || any(ndc >= float2(1.0, 1.0)))
        return false;
    float2 uv = ndc * 0.5 + float2(0.5, 0.5);
    pixel = uint2(uv * gFrame.depthParams.xy);
    return true;
}

// Reversed-Z infinite projection: device depth = near / viewDepth.
float cynLinearDepth(float deviceDepth)
{
    return deviceDepth > 0.0 ? gFrame.depthParams.w / deviceDepth : 1e30;
}

void cynDepthCollide(inout float3 p, inout float3 v, float dt, float restitution, float friction, float thickness,
                     inout CynCollision col)
{
    float3 camRel = p + gFrame.simToCamera.xyz;
    uint2 px;
    float w;
    if (!cynProjectToScreen(camRel, px, w))
        return;
#if CYN_USE_HIZ
    // Hi-Z early-out: the farthest depth of a 16x16 tile (mip 4) is in front of the particle -> free space.
    uint mip = min(4u, uint(gFrame.depthParams.z));
    float tileFar = gHiZ.Load(int3(int2(px >> mip), int(mip)));
    if (w < cynLinearDepth(tileFar))
        return;
#endif
    float sceneW = cynLinearDepth(gDepth.Load(int3(int2(px), 0)));
    if (w < sceneW || w > sceneW + thickness)
        return;
#if CYN_USE_NORMALS
    float3 n = cynNormalizeSafe(gNormals.Load(int3(int2(px), 0)).xyz);
#else
    float3 n = cynNormalizeSafe(-camRel);
#endif
    // Move the particle back onto the surface along the view ray, then respond.
    p = p - cynNormalizeSafe(camRel) * ((w - sceneW) * (length(camRel) / w));
    cynRespond(v, n, restitution, friction, col);
}
#endif

#if CYN_USE_RAYQUERY
#if CYN_BINDLESS
#define gTlas gCynAccel[cynTable(CYN_TABLE_TLAS)]
#else
[[vk::binding(15, 0)]] RaytracingAccelerationStructure gTlas;
#endif

// Sweeps the segment travelled this frame against the TLAS (first hit, opaque).
void cynRayQueryCollide(inout float3 p, inout float3 v, float dt, float radius, float restitution, float friction,
                        inout CynCollision col)
{
    float3 camRel = p + gFrame.simToCamera.xyz;
    float3 travel = v * dt;
    float dist = length(travel);
    if (dist <= 1e-6)
        return;
    float3 dir = travel / dist;
    RayDesc ray;
    ray.Origin = camRel - travel;
    ray.Direction = dir;
    ray.TMin = 0.0;
    ray.TMax = dist + radius;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(gTlas, 0u, 0xFFu, ray);
    q.Proceed();
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        float t = q.CommittedRayT();
        float3 hitCam = ray.Origin + dir * max(t - radius, 0.0);
        p = hitCam - gFrame.simToCamera.xyz;
        cynRespond(v, -dir, restitution, friction, col);
    }
}
#endif
