// CyNebyr GPU ribbons / trails / beams (same parametrisation as cpu/CpuRibbonBuilder):
//   csRibbonClear   : reset the segment table and ribbon heads
//   csRibbonScatter : each alive particle writes (slot, sequence) into ribbon cell
//                     ribbonId * maxSegments + sequence % maxSegments, InterlockedMax(head)
//   csRibbonBuild   : one thread per (ribbon, point) -> 2 camera-facing vertices; missing points (particles
//                     that died before older ones) collapse onto the previous living one, at most
//                     CYN_RIBBON_MAX_GAP points before (degenerate triangles): the ribbon goes on over them.
//   vsRibbon / fsRibbon : 6 vertices per segment, one instance per ribbon.
// Vertex layout (3 float4 per vertex): [0] = camera-relative position + u, [1] = colour,
// [2] = (v, ribbonId, valid, 0).
#pragma once

#include "cynebyr/ParticleRuntime.slang"
#if CYN_USE_RENDER
#include "cynebyr/RenderCommon.slang"
#endif

static const uint CYN_RIBBON_MAX_GAP = 64u;

#if CYN_BINDLESS
#define gRibbonTable CynU2Buf(cynTable(CYN_TABLE_RIBBON_TABLE))
#define gRibbonHeads CynU32Buf(cynTable(CYN_TABLE_RIBBON_HEADS))
#define gRibbonVertices CynF4Buf(cynTable(CYN_TABLE_RIBBON_VERTICES))
#else
[[vk::binding(19, 0)]] RWStructuredBuffer<uint2> gRibbonTable;
[[vk::binding(20, 0)]] RWStructuredBuffer<uint> gRibbonHeads;
[[vk::binding(21, 0)]] RWStructuredBuffer<float4> gRibbonVertices;
#endif

void cynRibbonClear(uint cell, uint ribbonCount, uint maxSegments)
{
    if (cell < ribbonCount * maxSegments)
        gRibbonTable[cell] = uint2(0u, 0u);
    if (cell < ribbonCount)
        gRibbonHeads[cell] = 0u;
}

// Sequence numbers start at 1 (0 = empty cell).
void cynRibbonScatter(uint slot, uint particleId, uint ribbonId, uint ribbonCount, uint maxSegments)
{
    uint rc = max(ribbonCount, 1u);
    uint r = min(ribbonId, rc - 1u);
    uint seq = particleId / rc + 1u;
    uint cell = r * maxSegments + seq % maxSegments;
    gRibbonTable[cell] = uint2(slot + 1u, seq);
    CYN_ATOMIC_MAX(gRibbonHeads, r, seq);
}

// Slot (or ~0u) of point k (0 = oldest) of ribbon r.
uint cynRibbonPointSlot(uint r, uint k, uint maxSegments)
{
    uint head = gRibbonHeads[r];
    if (head == 0u || head + 1u < maxSegments - k)
        return 0xFFFFFFFFu;
    uint seq = head + 1u + k - maxSegments;
    uint2 cell = gRibbonTable[r * maxSegments + seq % maxSegments];
    return (cell.x != 0u && cell.y == seq) ? cell.x - 1u : 0xFFFFFFFFu;
}

// Point `k`, or the nearest one before it when its particle is dead.
uint cynRibbonPointBefore(uint r, uint k, uint maxSegments, out uint found)
{
    for (uint gap = 0u; gap <= min(k, CYN_RIBBON_MAX_GAP); ++gap)
    {
        uint slot = cynRibbonPointSlot(r, k - gap, maxSegments);
        if (slot != 0xFFFFFFFFu)
        {
            found = k - gap;
            return slot;
        }
    }
    found = k;
    return 0xFFFFFFFFu;
}

// The next one after point `k`.
uint cynRibbonPointAfter(uint r, uint k, uint maxSegments)
{
    for (uint gap = 1u; gap <= CYN_RIBBON_MAX_GAP && k + gap < maxSegments; ++gap)
    {
        uint slot = cynRibbonPointSlot(r, k + gap, maxSegments);
        if (slot != 0xFFFFFFFFu)
            return slot;
    }
    return 0xFFFFFFFFu;
}

// Texture coordinate along the ribbon: it stays the same for a particle, whatever comes after it.
float cynRibbonU(uint r, uint k, uint maxSegments, float tiling)
{
    return frac(float(int(gRibbonHeads[r] + 1u - maxSegments)) * tiling) + float(k) * tiling;
}

void cynRibbonWritePair(uint vertexBase, float3 camRel, float3 tangent, float halfWidth, float u, float4 color,
                        uint ribbonId, bool valid)
{
    float3 side = cynNormalizeSafe(cross(cynNormalizeSafe(-camRel), tangent)) * halfWidth;
    float flag = valid ? 1.0 : 0.0;
    gRibbonVertices[vertexBase * 3u + 0u] = float4(camRel - side, u);
    gRibbonVertices[vertexBase * 3u + 1u] = color;
    gRibbonVertices[vertexBase * 3u + 2u] = float4(0.0, float(ribbonId), flag, 0.0);
    gRibbonVertices[vertexBase * 3u + 3u] = float4(camRel + side, u);
    gRibbonVertices[vertexBase * 3u + 4u] = color;
    gRibbonVertices[vertexBase * 3u + 5u] = float4(1.0, float(ribbonId), flag, 0.0);
}

#if CYN_USE_RENDER
struct CynRibbonVaryings
{
    float4 position : SV_Position;
    float4 color : COLOR0;
    float2 uv : TEXCOORD0; // u along the ribbon, v across it
    float viewDepth : TEXCOORD1;
};

// Ribbon `r`, segment vertexId / 6 between its points k and k + 1.
CynRibbonVaryings cynRibbonVertex(uint vertexId, uint r, uint ribbonCount, uint maxSegments)
{
    uint k = vertexId / 6u;
    uint v = vertexId % 6u;
    uint c = v < 3u ? v : (v == 3u ? 2u : (v == 4u ? 1u : 3u)); // as cynQuadCorner: (0, 1, 2) (2, 1, 3)
    CynRibbonVaryings o;
    o.position = float4(0.0, 0.0, 0.0, 1.0); // nothing to draw
    o.color = float4(0.0, 0.0, 0.0, 0.0);
    o.uv = float2(0.0, 0.0);
    o.viewDepth = 1.0;
    uint first = (r * maxSegments + k) * 6u; // float4 of the pair of point k
    if (r >= ribbonCount || k + 1u >= maxSegments || gRibbonVertices[first + 2u].z == 0.0 || gRibbonVertices[first + 8u].z == 0.0)
        return o;
    uint base = first + ((c >> 1u) * 2u + (c & 1u)) * 3u;
    float4 place = gRibbonVertices[base];
    o.position = cynTransformColumns(gRender.viewProj[0], gRender.viewProj[1], gRender.viewProj[2], gRender.viewProj[3], place.xyz);
    o.color = gRibbonVertices[base + 1u];
    o.uv = float2(place.w, gRibbonVertices[base + 2u].x);
    o.viewDepth = o.position.w;
    return o;
}

float4 cynShadeRibbon(CynRibbonVaryings v)
{
    float edge = v.uv.y * 2.0 - 1.0;
    float4 base = cynMaterial(v.uv, float4(1.0, 1.0, 1.0, cynClamp01(1.0 - edge * edge)));
    return cynFragment(v.color.rgb * base.rgb, v.color.a * base.a * cynSoftParticleFade(v.position, v.viewDepth, 0.0));
}
#endif
