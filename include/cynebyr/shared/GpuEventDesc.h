#ifndef CYNEBYR_SHARED_GPU_EVENT_DESC_H
#define CYNEBYR_SHARED_GPU_EVENT_DESC_H

// VFX events: produced by the CPU simulator (IVfxEventSink) and by generated GPU shaders
// (GpuEvents.slang). GPU events feed child emitters (GPU->GPU) and the bounded async
// readback ring (GPU->CPU, e.g. 16-32 major impacts per frame for CyPhonyr / CyOrbe).

#include "cynebyr/shared/GpuCommon.h"

CYN_GPU_NAMESPACE_BEGIN

CYN_CONST(uint, CYN_EVENT_NONE, 0u);
CYN_CONST(uint, CYN_EVENT_SPAWN, 1u);
CYN_CONST(uint, CYN_EVENT_DEATH, 2u);
CYN_CONST(uint, CYN_EVENT_COLLISION, 3u);
CYN_CONST(uint, CYN_EVENT_CUSTOM, 4u);
CYN_CONST(uint, CYN_EVENT_ANY, 0xFFFFFFFFu);

struct GpuVfxEvent {
    float4 positionAge;     // xyz simulation-space position, w = particle age
    float4 velocitySpeed;   // xyz velocity, w = impact speed (collision) or |v|
    float4 normalLifetime;  // xyz surface normal (collision) or 0, w = particle lifetime
    uint emitterIndex;
    uint particleId;
    uint type;              // CYN_EVENT_*
    uint tick;
};
CYN_SIZE_CHECK(GpuVfxEvent, 64);

// Header written in front of every readback ring slot (GPU -> CPU).
struct GpuEventReadbackHeader {
    uint count;
    uint dropped;
    uint tick;
    uint capacity;
};
CYN_SIZE_CHECK(GpuEventReadbackHeader, 16);

CYN_GPU_NAMESPACE_END

#if !CYN_LANG_SLANG
CYN_OFFSET_CHECK(cynebyr::gpu::GpuVfxEvent, velocitySpeed, 16);
CYN_OFFSET_CHECK(cynebyr::gpu::GpuVfxEvent, emitterIndex, 48);
CYN_OFFSET_CHECK(cynebyr::gpu::GpuVfxEvent, tick, 60);
#endif

#endif // CYNEBYR_SHARED_GPU_EVENT_DESC_H
