// Build-time validation of the whole CyNebyr shader library: every optional feature enabled and
// every helper referenced from compute / vertex / fragment entry points (compiled to SPIR-V by
// the CyNebyrShaderValidation target when slangc is available).

#define CYN_USE_AUX 1
#define CYN_USE_EVENTS 1
#define CYN_USE_EVENTS_IN 1
#define CYN_USE_FLUID 1
#define CYN_USE_RENDER 1
#define CYN_USE_DEPTH 1
#define CYN_USE_NORMALS 1
#define CYN_USE_HIZ 1
#define CYN_USE_RAYQUERY 1
#define CYN_USE_MESH 1
#define CYN_USE_LIGHTS 1

#include "cynebyr/CyNebyrShared.slang"
#include "cynebyr/ParticleRuntime.slang"
#include "cynebyr/ForcesAndNoise.slang"
#include "cynebyr/GpuEvents.slang"
#include "cynebyr/GpuCollisions.slang"
#include "cynebyr/SpriteRender.slang"
#include "cynebyr/RibbonBuilder.slang"
#include "cynebyr/MeshParticleRender.slang"

[shader("compute")]
[numthreads(64, 1, 1)]
void csValidateSimulation(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x == 0u)
    {
        cynRuntimeBeginFrame();
        cynRuntimePrepareSpawn(cynParentEventCount());
        cynRuntimeEndFrame(6u);
    }
    if (tid.x >= cynRuntimeAliveIn())
        return;
    uint slot = gAliveIn[tid.x];
    float3 p = cynLoad3(0u, slot);
    float3 v = cynLoad3(3u, slot);
    float dt = gFrame.time.x;
    v = cynAccelerate(v, cynP(0u).xyz, dt);
    v = cynDrag(v, cynP(1u).xyz, cynP(1u).w);
    v = cynVortex(p, v, cynP(2u).xyz, cynP(3u).xyz, 0.1, 0.2);
    v = cynAttract(p, v, cynP(4u).xyz, 0.5, 9.0, 0.1);
    v = v + cynCurl(p) * dt;
    v = v + cynSampleVectorField(0u, uint3(4u, 4u, 4u), float3(-1.0, -1.0, -1.0), float3(1.0, 1.0, 1.0), p) * dt;
    v = v + cynSampleFluidVelocity(uint4(32u, 32u, 32u, 1u), 0.1, float3(-1.6, 0.0, -1.6), p) * dt;
    p = p + v * dt;
    CynCollision col = cynNoCollision();
    cynPlaneCollide(p, v, float3(0.0, 1.0, 0.0), 0.0, 0.0, 0.5, 0.1, col);
    cynDepthCollide(p, v, dt, 0.3, 0.2, 0.5, 0.0, col);
    cynRayQueryCollide(p, p - v * dt, v, 0.02, 0.3, 0.2, col);
    float size = cynEvalCurve(8u, 3u, 0.5);
    float4 color = cynEvalGradient(12u, 2u, 0.5);
    cynStore3(0u, slot, p);
    cynStore3(3u, slot, v);
    cynStoreF(6u, slot, size);
    cynStore4(7u, slot, color);
    cynStoreU(11u, slot, cynRngU32(1u, slot, 0u, 0u) + cynParamU(5u));
    cynEmitEvent(CYN_EVENT_COLLISION, CYN_COUNTER_EVENTS_COLLISION, 16u, slot, p, 0.0, v, col.speed, col.normal, 1.0);
    cynExportLight(p, 1.0, color.rgb, 2.0, 64u);
    cynExportTlasInstance(p, v, 0.3, 1.0, slot, 0u, 0u, 64u);
    if (p.y < -100.0)
        cynRuntimeKill(slot);
    else
        cynRuntimeKeepAlive(slot);
    uint k = tid.x;
    if (k < cynRuntimeSpawnTotal())
    {
        uint s = cynRuntimeSpawnSlot(k);
        cynStoreF(0u, s, cynRng(gFrame.emitter.x, k, 3u, 0u));
        GpuVfxEvent ev = gEventsIn[k % max(cynParentEventCount(), 1u)];
        cynStore3(3u, s, ev.velocitySpeed.xyz);
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csValidateRibbons(uint3 tid : SV_DispatchThreadID)
{
    cynRibbonClear(tid.x, 4u, 32u);
    cynRibbonScatter(tid.x, tid.x * 3u, tid.x % 4u, 4u, 32u);
    uint slot = cynRibbonPointSlot(tid.x % 4u, tid.x % 32u, 32u);
    uint at;
    uint before = cynRibbonPointBefore(tid.x % 4u, tid.x % 32u, 32u, at);
    uint after = cynRibbonPointAfter(tid.x % 4u, tid.x % 32u, 32u);
    float3 p = slot != 0xFFFFFFFFu ? cynLoad3(0u, before) + cynLoad3(0u, after) : float3(0.0, 0.0, 0.0);
    cynRibbonWritePair(tid.x * 2u, p + gFrame.simToCamera.xyz, float3(0.0, 1.0, 0.0), 0.1, cynRibbonU(tid.x % 4u, at, 32u, 0.5), float4(1.0, 1.0, 1.0, 1.0),
                       tid.x % 4u, slot != 0xFFFFFFFFu);
}

[shader("vertex")]
CynSpriteVaryings vsValidateSprite(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    uint slot = gAliveOut[instanceId];
    return cynBuildSprite(cynLoad3(0u, slot), cynLoad3(3u, slot), 0.1, 0.0, float4(1.0, 1.0, 1.0, 1.0), 0.5, 0.2,
                          vertexId, 4u, 4u, 0.0, 1u);
}

[shader("fragment")]
CynSpriteTargets fsValidateSprite(CynSpriteVaryings v)
{
    return cynShadeSprite(v, 0.5);
}

[shader("vertex")]
CynRibbonVaryings vsValidateRibbon(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    return cynRibbonVertex(vertexId, instanceId, 4u, 32u);
}

[shader("fragment")]
float4 fsValidateRibbon(CynRibbonVaryings v) : SV_Target0
{
    return cynShadeRibbon(v);
}

[shader("vertex")]
CynMeshVaryings vsValidateMesh(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    uint slot = gAliveOut[instanceId];
    return cynBuildMeshVertex(vertexId, cynLoad3(0u, slot), cynLoad3(3u, slot), 0.2, 1.0, float4(1.0, 1.0, 1.0, 1.0));
}

[shader("fragment")]
float4 fsValidateMesh(CynMeshVaryings v) : SV_Target0
{
    return cynShadeMesh(v);
}
