// CyNebyr back-to-front sort of the living particles, for those that hide what is behind them (kBlendAlpha).
// The alive list of the simulation is only read: the order of the particles never changes what they do.
//
//   csSortBegin    (1 thread)  group counts of the passes below, none for those the living particles do not need
//   csSortKeys     (indirect)  (depth, slot) of every living particle
//   csSortBlocks   (indirect)  sorts each block of CYN_SORT_LOCAL_BLOCK pairs
//   for each larger block, up to the capacity: csSortFlip, csSortDisperse (each half, quarter... larger than
//   CYN_SORT_LOCAL_BLOCK), csSortMergeBlocks (the rest, within a thread group)
//   csSortWrite    (indirect)  the slots alone, the farthest first
//
// Bitonic network whose comparators all put the smaller pair first: the pairs past the last living one count as
// larger than any other and would never move, so they need not exist and any number of particles can be sorted.
#pragma once

#include "cynebyr/CyNebyrShared.slang"

#if CYN_BINDLESS
#define gSortAlive CynU32Buf(cynTable(CYN_TABLE_SORT_ALIVE))
#define gSortAttributes CynF32Buf(cynTable(CYN_TABLE_SORT_ATTRIBUTES))
#define gSortCounters CynU32Buf(cynTable(CYN_TABLE_SORT_COUNTERS))
#define gSortPairs CynU2Buf(cynTable(CYN_TABLE_SORT_PAIRS))
#define gSortSorted CynU32Buf(cynTable(CYN_TABLE_SORT_SORTED))
#define gSortArgs CynU32Buf(cynTable(CYN_TABLE_SORT_ARGS))

groupshared uint2 gSortBlock[CYN_SORT_LOCAL_BLOCK];

uint cynSortCount()
{
    return gSortCounters[CYN_COUNTER_ALIVE_OUT];
}

bool cynSortAfter(uint2 a, uint2 b)
{
    return a.x != b.x ? a.x > b.x : a.y > b.y; // two particles at the same depth keep their order
}

void cynSortWriteArgs(uint index, uint groups)
{
    gSortArgs[index * 4u + 0u] = groups;
    gSortArgs[index * 4u + 1u] = 1u;
    gSortArgs[index * 4u + 2u] = 1u;
    gSortArgs[index * 4u + 3u] = 0u;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void csSortBegin()
{
    uint count = cynSortCount();
    uint wide = (count + 63u) / 64u;
    uint blocks = (count + CYN_SORT_LOCAL_BLOCK - 1u) / CYN_SORT_LOCAL_BLOCK;
    cynSortWriteArgs(0u, wide);
    cynSortWriteArgs(1u, blocks);
    for (uint i = 1u; i < CYN_SORT_ARGS_COUNT / 2u; ++i)
    {
        uint half = CYN_SORT_LOCAL_BLOCK << (i - 1u); // of the blocks of this level
        bool needed = i - 1u < 32u - CYN_SORT_LOCAL_BLOCK_LOG2 && count > half;
        cynSortWriteArgs(i * 2u, needed ? wide : 0u);
        cynSortWriteArgs(i * 2u + 1u, needed ? blocks : 0u);
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csSortKeys(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= cynSortCount())
        return;
    uint slot = gSortAlive[tid.x];
    uint at = cynTable(CYN_TABLE_SORT_STREAM) * cynTable(CYN_TABLE_SORT_PADDED_CAPACITY) + slot;
    uint row = cynTable(CYN_TABLE_SORT_PADDED_CAPACITY);
    float4 toDepth = asfloat(gCynTable.r[CYN_TABLE_SORT_DEPTH / 4u]);
    float depth = gSortAttributes[at] * toDepth.x + gSortAttributes[at + row] * toDepth.y + gSortAttributes[at + 2u * row] * toDepth.z + toDepth.w;
    uint bits = asuint(depth);
    uint ascending = (bits & 0x80000000u) != 0u ? ~bits : bits | 0x80000000u;
    gSortPairs[tid.x] = uint2(~ascending, slot);
}

void cynSortBlockPass(uint lane, uint size, bool flip)
{
    uint half = size >> 1u;
    for (uint c = lane; c < CYN_SORT_LOCAL_BLOCK / 2u; c += 64u)
    {
        uint first = (c / half) * size;
        uint i = c % half;
        uint low = first + i;
        uint high = flip ? first + size - 1u - i : low + half;
        uint2 a = gSortBlock[low];
        uint2 b = gSortBlock[high];
        if (cynSortAfter(a, b))
        {
            gSortBlock[low] = b;
            gSortBlock[high] = a;
        }
    }
    GroupMemoryBarrierWithGroupSync();
}

void cynSortLoadBlock(uint lane, uint group)
{
    uint count = cynSortCount();
    for (uint i = lane; i < CYN_SORT_LOCAL_BLOCK; i += 64u)
    {
        uint at = group * CYN_SORT_LOCAL_BLOCK + i;
        if (at < count)
            gSortBlock[i] = gSortPairs[at];
        else
            gSortBlock[i] = uint2(0xFFFFFFFFu, 0xFFFFFFFFu);
    }
    GroupMemoryBarrierWithGroupSync();
}

void cynSortStoreBlock(uint lane, uint group)
{
    uint count = cynSortCount();
    for (uint i = lane; i < CYN_SORT_LOCAL_BLOCK; i += 64u)
    {
        uint at = group * CYN_SORT_LOCAL_BLOCK + i;
        if (at < count)
            gSortPairs[at] = gSortBlock[i];
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csSortBlocks(uint3 lane : SV_GroupThreadID, uint3 group : SV_GroupID)
{
    cynSortLoadBlock(lane.x, group.x);
    for (uint size = 2u; size <= CYN_SORT_LOCAL_BLOCK; size <<= 1u)
    {
        cynSortBlockPass(lane.x, size, true);
        for (uint part = size >> 1u; part > 1u; part >>= 1u)
            cynSortBlockPass(lane.x, part, false);
    }
    cynSortStoreBlock(lane.x, group.x);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csSortMergeBlocks(uint3 lane : SV_GroupThreadID, uint3 group : SV_GroupID)
{
    cynSortLoadBlock(lane.x, group.x);
    for (uint part = CYN_SORT_LOCAL_BLOCK; part > 1u; part >>= 1u)
        cynSortBlockPass(lane.x, part, false);
    cynSortStoreBlock(lane.x, group.x);
}

// Comparator `c` of a pass over blocks of `size`: those whose higher place is not below the count do nothing.
void cynSortWidePass(uint c, bool flip)
{
    uint size = cynTable(CYN_TABLE_SORT_BLOCK);
    uint half = size >> 1u;
    uint first = (c / half) * size;
    uint i = c % half;
    uint low = first + i;
    uint high = flip ? first + size - 1u - i : low + half;
    if (high >= cynSortCount())
        return;
    uint2 a = gSortPairs[low];
    uint2 b = gSortPairs[high];
    if (cynSortAfter(a, b))
    {
        gSortPairs[low] = b;
        gSortPairs[high] = a;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csSortFlip(uint3 tid : SV_DispatchThreadID)
{
    cynSortWidePass(tid.x, true);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csSortDisperse(uint3 tid : SV_DispatchThreadID)
{
    cynSortWidePass(tid.x, false);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csSortWrite(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < cynSortCount())
        gSortSorted[tid.x] = gSortPairs[tid.x].y;
}
#endif
