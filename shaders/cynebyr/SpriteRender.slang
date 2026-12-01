// CyNebyr sprite / billboard renderer helpers: camera-facing or velocity-stretched quads,
// flipbook animation, rotation, soft particles (scene depth fade) and motion vectors.
// The generated emitter shader defines vsSprite / fsSprite (it knows the SoA stream layout).
#pragma once

#include "cynebyr/ParticleRuntime.slang"

struct CynSpriteVaryings
{
    float4 position : SV_Position;
    float4 color : COLOR0;
    float2 uv : TEXCOORD0;      // flipbook atlas UV
    float2 local : TEXCOORD1;   // [-1, 1] quad coordinates (procedural disc / soft edge)
    float viewDepth : TEXCOORD2;
    float4 currClip : TEXCOORD3;
    float4 prevClip : TEXCOORD4;
};

struct CynSpriteTargets
{
    float4 color : SV_Target0;  // premultiplied HDR colour
    float2 motion : SV_Target1; // screen-space velocity (NDC delta * 0.5)
};

// Two triangles: (0, 1, 2) (2, 1, 3) with corners (-1,-1) (1,-1) (-1,1) (1,1).
float2 cynQuadCorner(uint vertexId)
{
    uint v = vertexId % 6u;
    uint c = v < 3u ? v : (v == 3u ? 2u : (v == 4u ? 1u : 3u));
    return float2((c & 1u) != 0u ? 1.0 : -1.0, (c & 2u) != 0u ? 1.0 : -1.0);
}

float2 cynFlipbookUV(float2 local, uint columns, uint rows, float frame)
{
    uint cols = max(columns, 1u);
    uint rws = max(rows, 1u);
    uint frames = cols * rws;
    uint f = uint(frame) % frames;
    float2 cell = float2(float(f % cols), float(f / cols));
    float2 uv01 = local * float2(0.5, -0.5) + float2(0.5, 0.5);
    return (cell + uv01) / float2(float(cols), float(rws));
}

CynSpriteVaryings cynBuildSprite(float3 simPos, float3 velocity, float size, float rotation, float4 color,
                                 float normalizedAge, float age, uint vertexId, uint columns, uint rows, float fps,
                                 uint velocityAligned)
{
    float2 corner = cynQuadCorner(vertexId);
    float s = sin(rotation);
    float c = cos(rotation);
    float2 rc = float2(corner.x * c - corner.y * s, corner.x * s + corner.y * c);
    float3 right = gRender.cameraRight.xyz;
    float3 up = gRender.cameraUp.xyz;
    if (velocityAligned != 0u)
    {
        float speed = length(velocity);
        if (speed > CYN_SPRITE_MIN_ALIGN_SPEED)
        {
            float3 camRel = simPos + gRender.simToCamera.xyz;
            float3 dir = velocity / speed;
            float3 side = cynNormalizeSafe(cross(-camRel, dir));
            up = dir * (1.0 + speed * gRender.cameraUp.w);
            right = side;
        }
    }
    float3 offset = (right * rc.x + up * rc.y) * (size * 0.5);
    float3 camPos = simPos + gRender.simToCamera.xyz + offset;
    float3 prevCamPos = simPos - velocity * gRender.cameraUp.w + gRender.prevSimToCamera.xyz + offset;

    CynSpriteVaryings o;
    o.currClip = cynTransformColumns(gRender.viewProj[0], gRender.viewProj[1], gRender.viewProj[2], gRender.viewProj[3], camPos);
    o.prevClip = cynTransformColumns(gRender.prevViewProj[0], gRender.prevViewProj[1], gRender.prevViewProj[2],
                                  gRender.prevViewProj[3], prevCamPos);
    o.position = o.currClip;
    o.color = color;
    o.local = corner;
    float frame = fps > 0.0 ? age * fps : normalizedAge * float(max(columns, 1u) * max(rows, 1u));
    o.uv = cynFlipbookUV(corner, columns, rows, frame);
    o.viewDepth = o.currClip.w;
    return o;
}

// Soft particles: fade near opaque geometry (reversed-Z infinite depth buffer).
float cynSoftParticleFade(float4 svPosition, float viewDepth, float softness)
{
#if CYN_USE_DEPTH
    // viewport.w = 0 disables soft particles (no depth bound): never touch gDepth then.
    float k = softness * gRender.viewport.w;
    if (k <= 0.0)
        return 1.0;
    float scene = gDepth.Load(int3(int2(svPosition.xy), 0));
    float sceneW = scene > 0.0 ? gRender.viewport.z / scene : 1e30;
    return cynClamp01((sceneW - viewDepth) / k);
#else
    return 1.0;
#endif
}

CynSpriteTargets cynShadeSprite(CynSpriteVaryings v, float softness)
{
    float r2 = dot(v.local, v.local);
    float disc = cynClamp01(1.0 - r2);
    float alpha = v.color.a * disc * disc * cynSoftParticleFade(v.position, v.viewDepth, softness);
    CynSpriteTargets t;
    t.color = float4(v.color.rgb * alpha, alpha);
    float2 curr = v.currClip.xy / max(v.currClip.w, 1e-6);
    float2 prev = v.prevClip.xy / max(v.prevClip.w, 1e-6);
    t.motion = (curr - prev) * 0.5;
    return t;
}
