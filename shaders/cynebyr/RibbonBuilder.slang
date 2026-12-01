// CyNebyr GPU ribbons / trails / beams (same parametrisation as cpu/CpuRibbonBuilder):
//   csRibbonClear   : reset the segment table and ribbon heads
//   csRibbonScatter : each alive particle writes (slot, sequence) into ribbon cell
//                     ribbonId * maxSegments + sequence % maxSegments, InterlockedMax(head)
//   csRibbonBuild   : one thread per (ribbon, point) -> 2 camera-facing vertices; missing points
//                     collapse onto the previous valid point (degenerate triangles).
// Vertex layout (3 float4 per vertex): [0] = camera-relative position + u, [1] = colour,
// [2] = (v, ribbonId, valid, 0).
#pragma once

#include "cynebyr/ParticleRuntime.slang"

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

void cynRibbonWritePair(uint vertexBase, float3 camRel, float3 tangent, float halfWidth, float u, float4 color,
                        uint ribbonId, bool valid)
{
    float3 side = cynNormalizeSafe(cross(tangent, cynNormalizeSafe(-camRel))) * halfWidth;
    float flag = valid ? 1.0 : 0.0;
    gRibbonVertices[vertexBase * 3u + 0u] = float4(camRel - side, u);
    gRibbonVertices[vertexBase * 3u + 1u] = color;
    gRibbonVertices[vertexBase * 3u + 2u] = float4(0.0, float(ribbonId), flag, 0.0);
    gRibbonVertices[vertexBase * 3u + 3u] = float4(camRel + side, u);
    gRibbonVertices[vertexBase * 3u + 4u] = color;
    gRibbonVertices[vertexBase * 3u + 5u] = float4(1.0, float(ribbonId), flag, 0.0);
}
