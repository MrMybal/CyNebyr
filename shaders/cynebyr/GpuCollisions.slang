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
                     float radius, inout CynCollision col)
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
    if (w + radius < cynLinearDepth(tileFar))
        return;
#endif
    float sceneW = cynLinearDepth(gDepth.Load(int3(int2(px), 0)));
    if (w + radius < sceneW || w > sceneW + thickness)
        return;
#if CYN_USE_NORMALS
    float3 n = cynNormalizeSafe(gNormals.Load(int3(int2(px), 0)).xyz);
#else
    float3 n = cynNormalizeSafe(-camRel);
#endif
    // Move the particle back onto the surface along the view ray, off it by its radius, then respond.
    float3 surface = p - cynNormalizeSafe(camRel) * ((w - sceneW) * (length(camRel) / w));
    float away = w < sceneW ? dot(p - surface, n) : 0.0;
    if (away > radius)
        return;
    p = w < sceneW ? p + n * (radius - away) : surface + n * radius;
    cynRespond(v, n, restitution, friction, col);
}
#endif

#if CYN_USE_RAYQUERY
#if CYN_BINDLESS
#define gTlas gCynAccel[cynTable(CYN_TABLE_TLAS)]
#else
[[vk::binding(15, 0)]] RaytracingAccelerationStructure gTlas;
#endif

// Meets one given triangle again with a ray, whatever stands before it. Returns the distance, or -1.
float cynRayMeetsTriangle(RayDesc ray, uint instance, uint geometry, uint primitive)
{
    RayQuery<RAY_FLAG_FORCE_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(gTlas, 0u, 0xFFu, ray);
    while (q.Proceed())
    {
        if (q.CandidatePrimitiveIndex() == primitive && q.CandidateInstanceIndex() == instance &&
            q.CandidateGeometryIndex() == geometry)
            return q.CandidateTriangleRayT();
    }
    return -1.0;
}

// Normal of the triangle met at the distance t, on the side the ray comes from. The vertices cannot be read
// from the acceleration structure (Cyveyl does not enable VK_KHR_ray_tracing_position_fetch): two parallel
// rays that meet the same triangle give two more points of its plane.
float3 cynHitNormal(RayDesc ray, float t, uint instance, uint geometry, uint primitive)
{
    float3 dir = ray.Direction;
    float3 hit = ray.Origin + dir * t;
    float3 axisA = cynNormalizeSafe(abs(dir.z) < 0.9 ? cross(dir, float3(0.0, 0.0, 1.0)) : cross(dir, float3(1.0, 0.0, 0.0)));
    float3 axisB = cross(dir, axisA);
    float3 edges[2];
    for (uint axis = 0u; axis < 2u; ++axis)
    {
        float3 side = axis == 0u ? axisA : axisB;
        // Wide for the precision of the positions first, then closer to stay on a small triangle.
        float width = max(1.0, length(hit) * 2e-4);
        bool found = false;
        for (uint k = 0u; k < 8u && !found; ++k)
        {
            float offset = (k & 1u) == 0u ? width : 0.0 - width;
            RayDesc near = ray;
            near.Origin = ray.Origin + side * offset;
            near.TMax = t + width * 1000.0; // up to a grazing ray
            float nearT = cynRayMeetsTriangle(near, instance, geometry, primitive);
            if (nearT >= 0.0)
            {
                edges[axis] = (near.Origin + dir * nearT - hit) / offset;
                found = true;
            }
            if ((k & 1u) != 0u)
                width = width * 0.125;
        }
        if (!found)
            return -dir; // the very corner of a triangle
    }
    float3 n = cynNormalizeSafe(cross(edges[0], edges[1]));
    return dot(n, dir) > 0.0 ? -n : n;
}

// Sweeps the segment travelled this frame, since `from`, against the TLAS: nearest hit, answered like the CPU does with
// IVfxPhysicsCollision (sphere put on the surface, velocity reflected on its normal).
void cynRayQueryCollide(inout float3 p, float3 from, inout float3 v, float radius, float restitution, float friction,
                        inout CynCollision col)
{
    float3 travel = p - from; // not v * dt: a plane may have turned the particle back
    float dist = length(travel);
    if (dist <= 1e-6)
        return;
    float3 dir = travel / dist;
    RayDesc ray;
    ray.Origin = from + gFrame.simToCamera.xyz;
    ray.Direction = dir;
    ray.TMin = 0.0;
    ray.TMax = dist + radius;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(gTlas, 0u, 0xFFu, ray);
    q.Proceed();
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        float t = q.CommittedRayT();
        float3 n = cynHitNormal(ray, t, q.CommittedInstanceIndex(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex());
        p = ray.Origin + dir * t + n * radius - gFrame.simToCamera.xyz;
        cynRespond(v, n, restitution, friction, col);
    }
}
#endif
