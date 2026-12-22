// CyNebyr shared Slang definitions: dual-language GPU contract headers + deterministic PRNG.
// Every function here mirrors include/cynebyr/core/Hash.h bit-for-bit.
#pragma once

#include "cynebyr/shared/GpuCommon.h"
#include "cynebyr/shared/GpuEmitterDesc.h"
#include "cynebyr/shared/GpuEventDesc.h"
#include "cynebyr/shared/GpuFluidDesc.h"
#include "cynebyr/Units.slang"

// ---- Binding models ---------------------------------------------------------------------------
// CYN_BINDLESS = 0 : classic descriptor set 0 (headless VulkanRunner, custom engines).
// CYN_BINDLESS = 1 : Cyveyl bindless heap (set 0) + GpuBindlessTable push constants.
// Library code accesses resources through the same names in both models (buffer wrappers with
// subscript accessors) and through CYN_ATOMIC_* for atomics.
#ifndef CYN_BINDLESS
#define CYN_BINDLESS 0
#endif

#if CYN_BINDLESS
[[vk::push_constant]] ConstantBuffer<GpuBindlessTable> gCynTable;
// CYN_STORAGE_READONLY = 1 for vertex / fragment entry points: the heap is declared read-only
// (NonWritable) so the pipeline does not need vertexPipelineStoresAndAtomics /
// fragmentStoresAndAtomics, and every store / atomic of the shared library compiles to a no-op.
#ifndef CYN_STORAGE_READONLY
#define CYN_STORAGE_READONLY 0
#endif
#if CYN_STORAGE_READONLY
[[vk::binding(0, 0)]] ByteAddressBuffer gCynStorage[];
#define CYN_STORAGE_WRITE(stmt)
#else
[[vk::binding(0, 0)]] RWByteAddressBuffer gCynStorage[];
#define CYN_STORAGE_WRITE(stmt) stmt
#endif
[[vk::binding(1, 0)]] Texture2D<float> gCynSampledFloat[];
[[vk::binding(1, 0)]] Texture2D<float4> gCynSampled4[];
[[vk::binding(2, 0)]] RWTexture2D<float4> gCynStorageTex[];
[[vk::binding(3, 0)]] SamplerState gCynSamplers[];
[[vk::binding(4, 0)]] RaytracingAccelerationStructure gCynAccel[];

uint cynTable(uint slot)
{
    return gCynTable.r[slot >> 2u][slot & 3u];
}

struct CynU32Buf
{
    uint index;
    __subscript(uint i) -> uint
    {
        get { return gCynStorage[index].Load(i * 4u); }
        [nonmutating] set { CYN_STORAGE_WRITE(gCynStorage[index].Store(i * 4u, newValue);) }
    }
    void atomicAdd(uint i, uint v, out uint original)
    {
        original = 0u;
        CYN_STORAGE_WRITE(gCynStorage[index].InterlockedAdd(i * 4u, v, original);)
    }
    void atomicMax(uint i, uint v)
    {
        uint o = 0u;
        CYN_STORAGE_WRITE(gCynStorage[index].InterlockedMax(i * 4u, v, o);)
    }
};

struct CynF32Buf
{
    uint index;
    __subscript(uint i) -> float
    {
        get { return asfloat(gCynStorage[index].Load(i * 4u)); }
        [nonmutating] set { CYN_STORAGE_WRITE(gCynStorage[index].Store(i * 4u, asuint(newValue));) }
    }
};

struct CynF4Buf
{
    uint index;
    __subscript(uint i) -> float4
    {
        get { return asfloat(gCynStorage[index].Load4(i * 16u)); }
        [nonmutating] set { CYN_STORAGE_WRITE(gCynStorage[index].Store4(i * 16u, asuint(newValue));) }
    }
};

struct CynU2Buf
{
    uint index;
    __subscript(uint i) -> uint2
    {
        get { return gCynStorage[index].Load2(i * 8u); }
        [nonmutating] set { CYN_STORAGE_WRITE(gCynStorage[index].Store2(i * 8u, newValue);) }
    }
};

struct CynStructBuf<T>
{
    uint index;
    __subscript(uint i) -> T
    {
        get { return gCynStorage[index].Load<T>(i * sizeof(T)); }
        [nonmutating] set { CYN_STORAGE_WRITE(gCynStorage[index].Store<T>(i * sizeof(T), newValue);) }
    }
};

#define CYN_ATOMIC_ADD(buf, i, v, out) buf.atomicAdd(i, v, out)
#define CYN_ATOMIC_ADD_NORET(buf, i, v) { uint cynAtomicTmp_; buf.atomicAdd(i, v, cynAtomicTmp_); }
#define CYN_ATOMIC_MAX(buf, i, v) buf.atomicMax(i, v)
#else
#define CYN_ATOMIC_ADD(buf, i, v, out) InterlockedAdd(buf[i], v, out)
#define CYN_ATOMIC_ADD_NORET(buf, i, v) InterlockedAdd(buf[i], v)
#define CYN_ATOMIC_MAX(buf, i, v) InterlockedMax(buf[i], v)
#endif

static const float CYN_TWO_PI = 6.28318530718;
static const float CYN_INV_PI = 0.318309886184;
static const uint CYN_RNG_STREAMS_PER_MODULE = 8u;

// PCG-RXS-M-XS 32-bit hash (== cynebyr::pcgHash).
uint cynPcgHash(uint v)
{
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

// Stateless PCG32 draw keyed by (seed, particleId, tick, stream) (== cynebyr::rngU32).
uint cynRngU32(uint seed, uint particleId, uint tick, uint stream)
{
    return cynPcgHash(seed ^ cynPcgHash(particleId ^ cynPcgHash(tick ^ cynPcgHash(stream))));
}

// 24 high bits -> [0, 1) (== cynebyr::unitFloat).
float cynUnitFloat(uint bits)
{
    return float(bits >> 8u) * (1.0 / 16777216.0);
}

// Init-module random number k of module `moduleIndex` for particle `id` (== rnd() in CpuParticleSim).
float cynRng(uint seed, uint id, uint moduleIndex, uint k)
{
    return cynUnitFloat(cynRngU32(seed, id, 0u, moduleIndex * CYN_RNG_STREAMS_PER_MODULE + k));
}

// Explicit forms (== cynebyr::lerp / cross): never GLSL FMix, which uses a different formula.
float cynLerp(float a, float b, float t)
{
    return a + (b - a) * t;
}

float4 cynLerp4(float4 a, float4 b, float t)
{
    return float4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

float3 cynCross(float3 a, float3 b)
{
    return float3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}

// Unit quaternion (== cyskalyr::rotate).
float3 cynRotate(float4 q, float3 v)
{
    float3 t = cynCross(q.xyz, v) * 2.0;
    return v + (t * q.w + cynCross(q.xyz, t));
}

float3 cynNormalizeSafe(float3 v)
{
    float len = sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return len > 0.0 ? v * (1.0 / len) : float3(0.0, 0.0, 0.0);
}

float cynClamp01(float v)
{
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

// clip = M * float4(p, 1), M given by its four columns (a cyskalyr::Mat4 copied as is).
float4 cynTransformColumns(float4 c0, float4 c1, float4 c2, float4 c3, float3 p)
{
    return c0 * p.x + c1 * p.y + c2 * p.z + c3;
}
