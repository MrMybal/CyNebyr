// CyNebyr GPU particle runtime: SoA attribute streams, atomic freelist (dead list), alive list
// ping-pong compaction and indirect dispatch / draw arguments.
//
// Frame sequence recorded by the backend (barriers between every dispatch):
//   csBeginFrame (1 thread)          alive_in = alive_out(prev), reset counters, update dispatch args
//   csUpdate     (indirect)          update alive_in particles -> survivors appended to alive_out,
//                                    dead slots pushed on the freelist
//   csPrepareSpawn (1 thread)        spawnable = min(timeline spawns, freelist), GPU->GPU event spawns
//   csSpawn      (indirect)          pop freelist slots, run Init modules, append to alive_out
//   csEndFrame   (1 thread)          freelist size, draw / dispatch indirect arguments
// The generated emitter shader (SlangCodegen) defines the entry points; this file provides the
// resources and the slot management. Optional resources are enabled with CYN_USE_* defines.
#pragma once

#include "cynebyr/CyNebyrShared.slang"

#ifndef CYN_USE_AUX
#define CYN_USE_AUX 0
#endif
#ifndef CYN_USE_EVENTS_IN
#define CYN_USE_EVENTS_IN 0
#endif
#ifndef CYN_USE_FLUID
#define CYN_USE_FLUID 0
#endif
#ifndef CYN_USE_RENDER
#define CYN_USE_RENDER 0
#endif
#ifndef CYN_USE_DEPTH
#define CYN_USE_DEPTH 0
#endif

#if CYN_BINDLESS
// Cyveyl bindless model: every resource is addressed through the GpuBindlessTable push constants.
#define gFrame (gCynStorage[cynTable(CYN_TABLE_FRAME)].Load<GpuFrameConstants>(0))
#define gAttributes CynF32Buf(cynTable(CYN_TABLE_ATTRIBUTES))
#define gCounters CynU32Buf(cynTable(CYN_TABLE_COUNTERS))
#define gAliveIn CynU32Buf(cynTable(CYN_TABLE_ALIVE_IN))
#define gAliveOut CynU32Buf(cynTable(CYN_TABLE_ALIVE_OUT))
#define gDeadList CynU32Buf(cynTable(CYN_TABLE_DEAD_LIST))
#define gParams CynF4Buf(cynTable(CYN_TABLE_PARAMS))
#define gIndirect CynU32Buf(cynTable(CYN_TABLE_INDIRECT))
#define gAux CynF4Buf(cynTable(CYN_TABLE_AUX))
#define gEventsIn CynStructBuf<GpuVfxEvent>(cynTable(CYN_TABLE_EVENTS_IN))
#define gEventsInCounters CynU32Buf(cynTable(CYN_TABLE_EVENTS_IN_COUNT))
#define gFluidVelocity CynF4Buf(cynTable(CYN_TABLE_FLUID_VELOCITY))
#define gRender (gCynStorage[cynTable(CYN_TABLE_RENDER)].Load<GpuRenderConstants>(0))
#define gDepth gCynSampledFloat[cynTable(CYN_TABLE_DEPTH_TEXTURE)]
#else
[[vk::binding(0, 0)]] ConstantBuffer<GpuFrameConstants> gFrame;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> gAttributes;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> gCounters;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> gAliveIn;
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> gAliveOut;
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> gDeadList;
[[vk::binding(6, 0)]] StructuredBuffer<float4> gParams;
[[vk::binding(11, 0)]] RWStructuredBuffer<uint> gIndirect;

#if CYN_USE_AUX
[[vk::binding(7, 0)]] StructuredBuffer<float4> gAux;
#endif
#if CYN_USE_EVENTS_IN
[[vk::binding(9, 0)]] StructuredBuffer<GpuVfxEvent> gEventsIn;
[[vk::binding(10, 0)]] StructuredBuffer<uint> gEventsInCounters;
#endif
#if CYN_USE_FLUID
[[vk::binding(12, 0)]] StructuredBuffer<float4> gFluidVelocity;
#endif
#if CYN_USE_RENDER
[[vk::binding(17, 0)]] ConstantBuffer<GpuRenderConstants> gRender;
#endif
#if CYN_USE_DEPTH
// Scene depth (reversed-Z): depth collisions (compute) and soft particles (fragment).
[[vk::binding(13, 0)]] Texture2D<float> gDepth;
#endif
#endif // CYN_BINDLESS

// ---- SoA streams -----------------------------------------------------------------------------
uint cynPaddedCapacity()
{
    return (gFrame.frame.w + 15u) & ~15u;
}

float cynLoadF(uint stream, uint slot)
{
    return gAttributes[stream * cynPaddedCapacity() + slot];
}

void cynStoreF(uint stream, uint slot, float v)
{
    gAttributes[stream * cynPaddedCapacity() + slot] = v;
}

uint cynLoadU(uint stream, uint slot)
{
    return asuint(cynLoadF(stream, slot));
}

void cynStoreU(uint stream, uint slot, uint v)
{
    cynStoreF(stream, slot, asfloat(v));
}

float3 cynLoad3(uint stream, uint slot)
{
    return float3(cynLoadF(stream, slot), cynLoadF(stream + 1u, slot), cynLoadF(stream + 2u, slot));
}

void cynStore3(uint stream, uint slot, float3 v)
{
    cynStoreF(stream, slot, v.x);
    cynStoreF(stream + 1u, slot, v.y);
    cynStoreF(stream + 2u, slot, v.z);
}

float4 cynLoad4(uint stream, uint slot)
{
    return float4(cynLoadF(stream, slot), cynLoadF(stream + 1u, slot), cynLoadF(stream + 2u, slot),
                  cynLoadF(stream + 3u, slot));
}

void cynStore4(uint stream, uint slot, float4 v)
{
    cynStoreF(stream, slot, v.x);
    cynStoreF(stream + 1u, slot, v.y);
    cynStoreF(stream + 2u, slot, v.z);
    cynStoreF(stream + 3u, slot, v.w);
}

// ---- Parameters (hot-reloadable module values, packed by cynebyr::compiler::packParams) -------
float4 cynP(uint slot)
{
    return gParams[slot];
}

// Component i of the float array starting at slot `base` (4 floats per slot).
float cynParamComponent(uint base, uint i)
{
    return gParams[base + (i >> 2u)][i & 3u];
}

uint cynParamU(uint slot)
{
    return asuint(gParams[slot].x);
}

// ---- Rotation and scale of the effect (== cynebyr::VfxPlacement) ------------------------------
bool cynPlaced()
{
    return (gFrame.emitter.z & CYN_FRAME_FLAG_PLACED) != 0u;
}

// Whether the modules work in the axes and units of the effect (Local emitter), or in those of the world.
bool cynPlacedModules()
{
    return (gFrame.emitter.z & CYN_FRAME_FLAG_PLACED_MODULES) != 0u;
}

float cynScale()
{
    return cynPlaced() ? gFrame.emitterOrigin.w : 1.0;
}

// Place relative to the effect, direction or speed: of the effect -> in the world.
float3 cynToWorld(float3 v)
{
    return cynPlaced() ? cynRotate(gFrame.rotation, v * gFrame.emitterOrigin.w) : v;
}

float3 cynTurnBack(float3 v)
{
    return cynRotate(float4(0.0 - gFrame.rotation.xyz, gFrame.rotation.w), v);
}

float3 cynToEffect(float3 v)
{
    return cynPlaced() ? cynTurnBack(v) / gFrame.emitterOrigin.w : v;
}

// In the simulation -> where the modules work, scale of the lengths they hold there without a place, and
// directions of the world (gravity, wind).
float3 cynToModules(float3 v)
{
    return cynPlacedModules() ? cynToEffect(v) : v;
}

float cynFreeScale()
{
    return cynPlacedModules() ? 1.0 : cynScale();
}

float3 cynOfWorld(float3 v)
{
    return cynPlacedModules() ? cynTurnBack(v) : v * cynScale();
}

// What the living particles of a Local emitter turn by, as the effect did since their last step.
float3 cynFollow(float3 v)
{
    return (gFrame.emitter.z & CYN_FRAME_FLAG_TURNED) != 0u ? cynRotate(gFrame.turn, v * gFrame.originShift.w) : v;
}

float cynGrowth()
{
    return (gFrame.emitter.z & CYN_FRAME_FLAG_TURNED) != 0u ? gFrame.originShift.w : 1.0;
}

float3 cynEventFollow(float3 v)
{
    return (gFrame.emitter.z & CYN_FRAME_FLAG_EVENTS_TURNED) != 0u ? cynRotate(gFrame.eventTurn, v * gFrame.parentToSim.w) : v;
}

// ---- Slot management ---------------------------------------------------------------------------
void cynRuntimeBeginFrame()
{
    uint alive = gCounters[CYN_COUNTER_ALIVE_OUT];
    gCounters[CYN_COUNTER_ALIVE_IN] = alive;
    gCounters[CYN_COUNTER_ALIVE_OUT] = 0u;
    gCounters[CYN_COUNTER_SPAWNABLE] = 0u;
    gCounters[CYN_COUNTER_EVENTS] = 0u;
    gCounters[CYN_COUNTER_EVENTS_DROPPED] = 0u;
    gCounters[CYN_COUNTER_EVENT_SPAWNABLE] = 0u;
    gCounters[CYN_COUNTER_LIGHTS] = 0u;
    gCounters[CYN_COUNTER_KILLED] = 0u;
    gCounters[CYN_COUNTER_COLLISIONS] = 0u;
    gCounters[CYN_COUNTER_EVENTS_SPAWN] = 0u;
    gCounters[CYN_COUNTER_EVENTS_DEATH] = 0u;
    gCounters[CYN_COUNTER_EVENTS_COLLISION] = 0u;
    gCounters[CYN_COUNTER_TLAS_INSTANCES] = 0u;
    gIndirect[CYN_INDIRECT_DISPATCH_OFFSET_UINTS + 0u] = (alive + CYN_THREAD_GROUP_SIZE - 1u) / CYN_THREAD_GROUP_SIZE;
    gIndirect[CYN_INDIRECT_DISPATCH_OFFSET_UINTS + 1u] = 1u;
    gIndirect[CYN_INDIRECT_DISPATCH_OFFSET_UINTS + 2u] = 1u;
    gIndirect[CYN_INDIRECT_DISPATCH_OFFSET_UINTS + 3u] = alive;
}

uint cynRuntimeAliveIn()
{
    return gCounters[CYN_COUNTER_ALIVE_IN];
}

// Dead particle: push its slot on the freelist.
void cynRuntimeKill(uint slot)
{
    uint dead;
    CYN_ATOMIC_ADD(gCounters, CYN_COUNTER_DEAD, 1u, dead);
    gDeadList[dead] = slot;
    CYN_ATOMIC_ADD_NORET(gCounters, CYN_COUNTER_KILLED, 1u);
}

// Living particle: append to the next frame's alive list (compaction).
void cynRuntimeKeepAlive(uint slot)
{
    uint index;
    CYN_ATOMIC_ADD(gCounters, CYN_COUNTER_ALIVE_OUT, 1u, index);
    gAliveOut[index] = slot;
}

// Single thread: grants timeline spawns, then GPU->GPU event spawns, against the freelist.
void cynRuntimePrepareSpawn(uint eventSpawnRequest)
{
    uint dead = gCounters[CYN_COUNTER_DEAD];
    uint spawnable = min(gFrame.frame.y, dead);
    uint eventSpawnable = min(min(eventSpawnRequest, dead - spawnable), gFrame.eventSpawn.z);
    gCounters[CYN_COUNTER_SPAWNABLE] = spawnable;
    gCounters[CYN_COUNTER_EVENT_SPAWNABLE] = eventSpawnable;
    uint total = spawnable + eventSpawnable;
    gIndirect[CYN_INDIRECT_DISPATCH_OFFSET_UINTS + 0u] = (total + CYN_THREAD_GROUP_SIZE - 1u) / CYN_THREAD_GROUP_SIZE;
    gIndirect[CYN_INDIRECT_DISPATCH_OFFSET_UINTS + 1u] = 1u;
    gIndirect[CYN_INDIRECT_DISPATCH_OFFSET_UINTS + 2u] = 1u;
    gIndirect[CYN_INDIRECT_DISPATCH_OFFSET_UINTS + 3u] = total;
}

uint cynRuntimeSpawnTotal()
{
    return gCounters[CYN_COUNTER_SPAWNABLE] + gCounters[CYN_COUNTER_EVENT_SPAWNABLE];
}

// Slot of the k-th spawned particle (freelist top-down, read-only during csSpawn).
uint cynRuntimeSpawnSlot(uint k)
{
    uint dead = gCounters[CYN_COUNTER_DEAD];
    return gDeadList[dead - 1u - k];
}

void cynRuntimeEndFrame(uint verticesPerParticle)
{
    uint spawned = gCounters[CYN_COUNTER_SPAWNABLE] + gCounters[CYN_COUNTER_EVENT_SPAWNABLE];
    gCounters[CYN_COUNTER_DEAD] = gCounters[CYN_COUNTER_DEAD] - spawned;
    gCounters[CYN_COUNTER_SPAWNED_TOTAL] = gCounters[CYN_COUNTER_SPAWNED_TOTAL] + spawned;
    uint alive = gCounters[CYN_COUNTER_ALIVE_OUT];
    gIndirect[CYN_INDIRECT_DRAW_OFFSET_UINTS + 0u] = verticesPerParticle;
    gIndirect[CYN_INDIRECT_DRAW_OFFSET_UINTS + 1u] = alive;
    gIndirect[CYN_INDIRECT_DRAW_OFFSET_UINTS + 2u] = 0u;
    gIndirect[CYN_INDIRECT_DRAW_OFFSET_UINTS + 3u] = 0u;
    gIndirect[CYN_INDIRECT_DISPATCH_OFFSET_UINTS + 0u] = (alive + CYN_THREAD_GROUP_SIZE - 1u) / CYN_THREAD_GROUP_SIZE;
    gIndirect[CYN_INDIRECT_DISPATCH_OFFSET_UINTS + 1u] = 1u;
    gIndirect[CYN_INDIRECT_DISPATCH_OFFSET_UINTS + 2u] = 1u;
    gIndirect[CYN_INDIRECT_DISPATCH_OFFSET_UINTS + 3u] = alive;
}

uint cynRuntimeAliveOut()
{
    return gCounters[CYN_COUNTER_ALIVE_OUT];
}
