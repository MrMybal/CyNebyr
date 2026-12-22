// CyNebyr GPU events.
//   * GPU -> GPU: a child emitter binds the parent's event buffer + counters (CYN_USE_EVENTS_IN)
//     and spawns `eventSpawn.x` particles per event in csSpawn (no CPU round-trip).
//   * GPU -> CPU: the backend copies the event buffer into a host-visible ring slot each frame
//     (EventReadbackRing drains it N-1 frames later, bounded, strongest impacts first).
// Per-type budgets (module maxPerFrame) are enforced with dedicated counters.
#pragma once

#include "cynebyr/ParticleRuntime.slang"

#ifndef CYN_USE_EVENTS
#define CYN_USE_EVENTS 0
#endif

#if CYN_USE_EVENTS
#if CYN_BINDLESS
#define gEventsOut CynStructBuf<GpuVfxEvent>(cynTable(CYN_TABLE_EVENTS_OUT))
#else
[[vk::binding(8, 0)]] RWStructuredBuffer<GpuVfxEvent> gEventsOut;
#endif

// Returns true when the event was written. `typeCounter` = CYN_COUNTER_EVENTS_{SPAWN,DEATH,COLLISION}.
bool cynEmitEvent(uint type, uint typeCounter, uint budget, uint particleId, float3 position, float age,
                  float3 velocity, float speed, float3 normal, float lifetime)
{
    uint typeIndex;
    CYN_ATOMIC_ADD(gCounters, typeCounter, 1u, typeIndex);
    if (typeIndex >= budget)
    {
        CYN_ATOMIC_ADD_NORET(gCounters, CYN_COUNTER_EVENTS_DROPPED, 1u);
        return false;
    }
    uint index;
    CYN_ATOMIC_ADD(gCounters, CYN_COUNTER_EVENTS, 1u, index);
    if (index >= gFrame.emitter.w)
    {
        CYN_ATOMIC_ADD_NORET(gCounters, CYN_COUNTER_EVENTS_DROPPED, 1u);
        return false;
    }
    GpuVfxEvent e;
    e.positionAge = float4(position, age);
    e.velocitySpeed = float4(velocity, speed);
    e.normalLifetime = float4(normal, lifetime);
    e.emitterIndex = gFrame.emitter.y;
    e.particleId = particleId;
    e.type = type;
    e.tick = gFrame.frame.x;
    gEventsOut[index] = e;
    return true;
}
#endif

#if CYN_USE_EVENTS_IN
// Number of parent events readable this frame (clamped to the parent buffer capacity).
uint cynParentEventCount()
{
    return min(gEventsInCounters[CYN_COUNTER_EVENTS], uint(gFrame.eventSpawnParams.y));
}

// The particles they ask for, held at the most of a frame before the product is too large for 32 bits.
uint cynEventSpawnRequest()
{
    uint events = cynParentEventCount();
    uint each = gFrame.eventSpawn.x;
    uint most = gFrame.eventSpawn.z;
    return each != 0u && events > most / each ? most : events * each;
}
#endif
