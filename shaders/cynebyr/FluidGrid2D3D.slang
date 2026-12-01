// CyNebyr Eulerian fluid solver (2D when dims.x == 1: the Y-Z plane; 3D otherwise): smoke, fire, explosions,
// plasma. One thread per cell (64 threads per group, linear cell index), fixed bindings, fixed
// dispatch sequence (barriers between dispatches):
//   csFluidInject -> csFluidAdvectVelocity + csFluidAdvectScalars -> csFluidCombustion
//   -> csFluidCurl -> csFluidVorticity -> csFluidDivergence
//   -> (csFluidJacobiEven, csFluidJacobiOdd) x iterations/2 -> csFluidProject
// Mirrors src/fluid/CpuFluidSim.cpp operation-for-operation (GPU parity tests).
#pragma once

#include "cynebyr/CyNebyrShared.slang"

#if CYN_BINDLESS
#define gFluid (gCynStorage[cynTable(CYN_TABLE_FLUID_DESC)].Load<GpuFluidGridDesc>(0))
#define gVel CynF4Buf(cynTable(CYN_TABLE_FLUID_VEL))
#define gVelTmp CynF4Buf(cynTable(CYN_TABLE_FLUID_VEL_TMP))
#define gScal CynF4Buf(cynTable(CYN_TABLE_FLUID_SCAL))
#define gScalTmp CynF4Buf(cynTable(CYN_TABLE_FLUID_SCAL_TMP))
#define gPressure CynF32Buf(cynTable(CYN_TABLE_FLUID_PRESSURE))
#define gPressureTmp CynF32Buf(cynTable(CYN_TABLE_FLUID_PRESSURE_TMP))
#define gFluidAux CynF4Buf(cynTable(CYN_TABLE_FLUID_AUX))
#define gFluidSources CynStructBuf<GpuFluidSource>(cynTable(CYN_TABLE_FLUID_SOURCES))
#else
[[vk::binding(0, 0)]] ConstantBuffer<GpuFluidGridDesc> gFluid;
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> gVel;
[[vk::binding(2, 0)]] RWStructuredBuffer<float4> gVelTmp;
[[vk::binding(3, 0)]] RWStructuredBuffer<float4> gScal;
[[vk::binding(4, 0)]] RWStructuredBuffer<float4> gScalTmp;
[[vk::binding(5, 0)]] RWStructuredBuffer<float> gPressure;
[[vk::binding(6, 0)]] RWStructuredBuffer<float> gPressureTmp;
[[vk::binding(7, 0)]] RWStructuredBuffer<float4> gFluidAux;
[[vk::binding(8, 0)]] StructuredBuffer<GpuFluidSource> gFluidSources;
#endif

uint cynFluidCells()
{
    return gFluid.dims.x * gFluid.dims.y * gFluid.dims.z;
}

uint3 cynFluidCoord(uint c)
{
    uint nx = gFluid.dims.x;
    uint ny = gFluid.dims.y;
    return uint3(c % nx, (c / nx) % ny, c / (nx * ny));
}

uint cynFluidIndex(uint x, uint y, uint z)
{
    return x + y * gFluid.dims.x + z * gFluid.dims.x * gFluid.dims.y;
}

bool cynFluidIs3D()
{
    return gFluid.dims.w != 0u;
}

float3 cynFluidCenter(uint3 c)
{
    float h = gFluid.cellDt.x;
    return float3((float(c.x) + 0.5) * h, (float(c.y) + 0.5) * h, (float(c.z) + 0.5) * h);
}

float4 cynLerpF4(float4 a, float4 b, float t)
{
    return float4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

// Trilinear clamped sample of a float4 field (field 0 = gVel, 1 = gScal) at a grid-space position.
float4 cynFluidSample(uint field, float3 pos, out float4 mn, out float4 mx)
{
    uint nx = gFluid.dims.x;
    uint ny = gFluid.dims.y;
    uint nz = gFluid.dims.z;
    float invH = gFluid.cellDt.z;
    float gx = clamp(pos.x * invH - 0.5, 0.0, max(float(nx) - 1.001, 0.0));
    float gy = clamp(pos.y * invH - 0.5, 0.0, max(float(ny) - 1.001, 0.0));
    float gz = clamp(pos.z * invH - 0.5, 0.0, max(float(nz) - 1.001, 0.0));
    float fx = floor(gx);
    float fy = floor(gy);
    float fz = floor(gz);
    uint x0 = uint(fx);
    uint y0 = uint(fy);
    uint z0 = uint(fz);
    uint x1 = min(x0 + 1u, nx - 1u);
    uint y1 = min(y0 + 1u, ny - 1u);
    uint z1 = min(z0 + 1u, nz - 1u);
    float ax = gx - fx;
    float ay = gy - fy;
    float az = gz - fz;
    float4 c000;
    float4 c100;
    float4 c010;
    float4 c110;
    float4 c001;
    float4 c101;
    float4 c011;
    float4 c111;
    if (field == 0u)
    {
        c000 = gVel[cynFluidIndex(x0, y0, z0)];
        c100 = gVel[cynFluidIndex(x1, y0, z0)];
        c010 = gVel[cynFluidIndex(x0, y1, z0)];
        c110 = gVel[cynFluidIndex(x1, y1, z0)];
        c001 = gVel[cynFluidIndex(x0, y0, z1)];
        c101 = gVel[cynFluidIndex(x1, y0, z1)];
        c011 = gVel[cynFluidIndex(x0, y1, z1)];
        c111 = gVel[cynFluidIndex(x1, y1, z1)];
    }
    else
    {
        c000 = gScal[cynFluidIndex(x0, y0, z0)];
        c100 = gScal[cynFluidIndex(x1, y0, z0)];
        c010 = gScal[cynFluidIndex(x0, y1, z0)];
        c110 = gScal[cynFluidIndex(x1, y1, z0)];
        c001 = gScal[cynFluidIndex(x0, y0, z1)];
        c101 = gScal[cynFluidIndex(x1, y0, z1)];
        c011 = gScal[cynFluidIndex(x0, y1, z1)];
        c111 = gScal[cynFluidIndex(x1, y1, z1)];
    }
    mn = min(min(min(c000, c100), min(c010, c110)), min(min(c001, c101), min(c011, c111)));
    mx = max(max(max(c000, c100), max(c010, c110)), max(max(c001, c101), max(c011, c111)));
    float4 c00 = cynLerpF4(c000, c100, ax);
    float4 c10 = cynLerpF4(c010, c110, ax);
    float4 c01 = cynLerpF4(c001, c101, ax);
    float4 c11 = cynLerpF4(c011, c111, ax);
    return cynLerpF4(cynLerpF4(c00, c10, ay), cynLerpF4(c01, c11, ay), az);
}

float4 cynFluidSample(uint field, float3 pos)
{
    float4 mn;
    float4 mx;
    return cynFluidSample(field, pos, mn, mx);
}

// ---- 1. sources ------------------------------------------------------------------------------
[shader("compute")]
[numthreads(64, 1, 1)]
void csFluidInject(uint3 tid : SV_DispatchThreadID)
{
    uint c = tid.x;
    if (c >= cynFluidCells())
        return;
    float dt = gFluid.cellDt.y;
    bool is3D = cynFluidIs3D();
    float3 center = cynFluidCenter(cynFluidCoord(c));
    float4 v = gVel[c];
    float4 s = gScal[c];
    for (uint i = 0u; i < gFluid.solver.z; ++i)
    {
        GpuFluidSource src = gFluidSources[i];
        if (src.pulse.x == 0.0)
            continue;
        float dx = is3D ? center.x - src.positionRadius.x : 0.0;
        float dy = center.y - src.positionRadius.y;
        float dz = center.z - src.positionRadius.z;
        float dist = sqrt(dy * dy + dz * dz + dx * dx);
        if (dist < src.positionRadius.w)
        {
            float w = 1.0 - dist / src.positionRadius.w;
            float kv = cynClamp01(src.velocity.w * w * dt);
            v.x = v.x + (src.velocity.x - v.x) * kv;
            v.y = v.y + (src.velocity.y - v.y) * kv;
            v.z = v.z + (src.velocity.z - v.z) * kv;
            s.x = s.x + src.densityTempFuel.x * w * dt;
            s.z = s.z + src.densityTempFuel.z * w * dt;
            float kt = cynClamp01(src.densityTempFuel.w * w * dt);
            s.y = s.y + (src.densityTempFuel.y - s.y) * kt;
        }
    }
    gVel[c] = v;
    gScal[c] = s;
}

// ---- 2. advection ----------------------------------------------------------------------------
float3 cynFluidBacktrace(uint c)
{
    float dt = gFluid.cellDt.y;
    float3 center = cynFluidCenter(cynFluidCoord(c));
    float4 v = gVel[c];
    return float3(cynFluidIs3D() ? center.x - v.x * dt : center.x, center.y - v.y * dt, center.z - v.z * dt);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csFluidAdvectVelocity(uint3 tid : SV_DispatchThreadID)
{
    uint c = tid.x;
    if (c >= cynFluidCells())
        return;
    gVelTmp[c] = cynFluidSample(0u, cynFluidBacktrace(c));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csFluidAdvectScalars(uint3 tid : SV_DispatchThreadID)
{
    uint c = tid.x;
    if (c >= cynFluidCells())
        return;
    float3 back = cynFluidBacktrace(c);
    if (gFluid.solver.y != 0u)
    {
        float dt = gFluid.cellDt.y;
        float4 mn;
        float4 mx;
        float4 hat = cynFluidSample(1u, back, mn, mx);
        float4 vb = cynFluidSample(0u, back);
        float3 fwd = float3(cynFluidIs3D() ? back.x + vb.x * dt : back.x, back.y + vb.y * dt, back.z + vb.z * dt);
        float4 again = cynFluidSample(1u, fwd);
        float4 cur = gScal[c];
        float4 r = float4(hat.x + (cur.x - again.x) * 0.5, hat.y + (cur.y - again.y) * 0.5, hat.z + (cur.z - again.z) * 0.5,
                          hat.w);
        r.x = clamp(r.x, mn.x, mx.x);
        r.y = clamp(r.y, mn.y, mx.y);
        r.z = clamp(r.z, mn.z, mx.z);
        gScalTmp[c] = r;
    }
    else
    {
        gScalTmp[c] = cynFluidSample(1u, back);
    }
}

// ---- 3. combustion, buoyancy, dissipation (tmp -> main) ---------------------------------------
[shader("compute")]
[numthreads(64, 1, 1)]
void csFluidCombustion(uint3 tid : SV_DispatchThreadID)
{
    uint c = tid.x;
    if (c >= cynFluidCells())
        return;
    float dt = gFluid.cellDt.y;
    bool is3D = cynFluidIs3D();
    float4 v = gVelTmp[c];
    float4 s = gScalTmp[c];
    float ignition = gFluid.combustion.x;
    float burnRate = gFluid.combustion.y;
    float heat = gFluid.combustion.z;
    float smoke = gFluid.combustion.w;
    float ambient = gFluid.buoyancy.z;
    float burn = 0.0;
    if (s.y > ignition && s.z > 0.0)
        burn = min(s.z, burnRate * dt);
    s.z = s.z - burn;
    s.y = s.y + heat * burn;
    s.x = s.x + smoke * burn;
    float divSrc = gFluid.gridOrigin.w * burn / dt;
    float b = (gFluid.buoyancy.y * (s.y - ambient) - gFluid.buoyancy.x * s.x) * dt;
    float3 gdir = gFluid.gravity.xyz;
    v.x = is3D ? v.x - gdir.x * b : 0.0;
    v.y = v.y - gdir.y * b;
    v.z = v.z - gdir.z * b;
    float fv = 1.0 / (1.0 + gFluid.dissipation.x * dt);
    float fd = 1.0 / (1.0 + gFluid.dissipation.y * dt);
    float ft = 1.0 / (1.0 + gFluid.dissipation.z * dt);
    float ff = 1.0 / (1.0 + gFluid.dissipation.w * dt);
    v.x = v.x * fv;
    v.y = v.y * fv;
    v.z = v.z * fv;
    s.x = s.x * fd;
    s.y = ambient + (s.y - ambient) * ft;
    s.z = s.z * ff;
    float len = sqrt(v.y * v.y + v.z * v.z + v.x * v.x);
    float maxV = gFluid.gravity.w;
    if (len > maxV)
    {
        float k = maxV / len;
        v.x = v.x * k;
        v.y = v.y * k;
        v.z = v.z * k;
    }
    gVel[c] = float4(v.x, v.y, v.z, 0.0);
    gScal[c] = float4(s.x, s.y, s.z, divSrc);
}

// ---- 4. curl ---------------------------------------------------------------------------------
[shader("compute")]
[numthreads(64, 1, 1)]
void csFluidCurl(uint3 tid : SV_DispatchThreadID)
{
    uint c = tid.x;
    if (c >= cynFluidCells())
        return;
    uint3 p = cynFluidCoord(c);
    uint nx = gFluid.dims.x;
    uint ny = gFluid.dims.y;
    uint nz = gFluid.dims.z;
    float k = 0.5 * gFluid.cellDt.z;
    uint xm = p.x > 0u ? p.x - 1u : p.x;
    uint xp = p.x + 1u < nx ? p.x + 1u : p.x;
    uint ym = p.y > 0u ? p.y - 1u : p.y;
    uint yp = p.y + 1u < ny ? p.y + 1u : p.y;
    uint zm = p.z > 0u ? p.z - 1u : p.z;
    uint zp = p.z + 1u < nz ? p.z + 1u : p.z;
    float4 vym = gVel[cynFluidIndex(p.x, ym, p.z)];
    float4 vyp = gVel[cynFluidIndex(p.x, yp, p.z)];
    float4 vzm = gVel[cynFluidIndex(p.x, p.y, zm)];
    float4 vzp = gVel[cynFluidIndex(p.x, p.y, zp)];
    float3 w = float3(0.0, 0.0, 0.0);
    if (cynFluidIs3D())
    {
        float4 vxm = gVel[cynFluidIndex(xm, p.y, p.z)];
        float4 vxp = gVel[cynFluidIndex(xp, p.y, p.z)];
        w.y = ((vzp.x - vzm.x) - (vxp.z - vxm.z)) * k;
        w.z = ((vxp.y - vxm.y) - (vyp.x - vym.x)) * k;
    }
    w.x = ((vyp.z - vym.z) - (vzp.y - vzm.y)) * k;
    gFluidAux[c] = float4(w, sqrt(w.y * w.y + w.z * w.z + w.x * w.x));
}

// ---- 5. vorticity confinement ----------------------------------------------------------------
[shader("compute")]
[numthreads(64, 1, 1)]
void csFluidVorticity(uint3 tid : SV_DispatchThreadID)
{
    uint c = tid.x;
    if (c >= cynFluidCells())
        return;
    uint3 p = cynFluidCoord(c);
    uint nx = gFluid.dims.x;
    uint ny = gFluid.dims.y;
    uint nz = gFluid.dims.z;
    bool is3D = cynFluidIs3D();
    float k = 0.5 * gFluid.cellDt.z;
    float dt = gFluid.cellDt.y;
    float eps = gFluid.buoyancy.w * gFluid.cellDt.x;
    uint xm = p.x > 0u ? p.x - 1u : p.x;
    uint xp = p.x + 1u < nx ? p.x + 1u : p.x;
    uint ym = p.y > 0u ? p.y - 1u : p.y;
    uint yp = p.y + 1u < ny ? p.y + 1u : p.y;
    uint zm = p.z > 0u ? p.z - 1u : p.z;
    uint zp = p.z + 1u < nz ? p.z + 1u : p.z;
    float gx = is3D ? (gFluidAux[cynFluidIndex(xp, p.y, p.z)].w - gFluidAux[cynFluidIndex(xm, p.y, p.z)].w) * k : 0.0;
    float gy = (gFluidAux[cynFluidIndex(p.x, yp, p.z)].w - gFluidAux[cynFluidIndex(p.x, ym, p.z)].w) * k;
    float gz = (gFluidAux[cynFluidIndex(p.x, p.y, zp)].w - gFluidAux[cynFluidIndex(p.x, p.y, zm)].w) * k;
    float len = sqrt(gy * gy + gz * gz + gx * gx);
    float inv = 1.0 / (len + CYN_FLUID_VORTICITY_EPSILON);
    float nxv = gx * inv;
    float nyv = gy * inv;
    float nzv = gz * inv;
    float4 w = gFluidAux[c];
    float fxv = (nyv * w.z - nzv * w.y) * eps;
    float fyv = (nzv * w.x - nxv * w.z) * eps;
    float fzv = (nxv * w.y - nyv * w.x) * eps;
    float4 v = gVel[c];
    v.x = is3D ? v.x + fxv * dt : 0.0;
    v.y = v.y + fyv * dt;
    v.z = v.z + fzv * dt;
    gVel[c] = v;
}

// ---- 6. divergence ---------------------------------------------------------------------------
[shader("compute")]
[numthreads(64, 1, 1)]
void csFluidDivergence(uint3 tid : SV_DispatchThreadID)
{
    uint c = tid.x;
    if (c >= cynFluidCells())
        return;
    uint3 p = cynFluidCoord(c);
    uint nx = gFluid.dims.x;
    uint ny = gFluid.dims.y;
    uint nz = gFluid.dims.z;
    float vR = p.y + 1u < ny ? gVel[cynFluidIndex(p.x, p.y + 1u, p.z)].y : 0.0;
    float vL = p.y > 0u ? gVel[cynFluidIndex(p.x, p.y - 1u, p.z)].y : 0.0;
    float wU = p.z + 1u < nz ? gVel[cynFluidIndex(p.x, p.y, p.z + 1u)].z : 0.0;
    float wD = p.z > 0u ? gVel[cynFluidIndex(p.x, p.y, p.z - 1u)].z : 0.0;
    float sum = (vR - vL) + (wU - wD);
    if (cynFluidIs3D())
    {
        float uF = p.x + 1u < nx ? gVel[cynFluidIndex(p.x + 1u, p.y, p.z)].x : 0.0;
        float uB = p.x > 0u ? gVel[cynFluidIndex(p.x - 1u, p.y, p.z)].x : 0.0;
        sum = sum + (uF - uB);
    }
    float4 s = gScal[c];
    float src = s.w;
    float4 a = gFluidAux[c];
    gFluidAux[c] = float4(a.xyz, src);
    gScal[c] = float4(s.xyz, sum * (0.5 * gFluid.cellDt.z) - src);
}

// ---- 7. pressure (Jacobi ping-pong, Neumann boundaries) -----------------------------------------
float cynJacobi(uint c, bool fromTmp)
{
    uint3 p = cynFluidCoord(c);
    uint nx = gFluid.dims.x;
    uint ny = gFluid.dims.y;
    uint nz = gFluid.dims.z;
    float pc = fromTmp ? gPressureTmp[c] : gPressure[c];
    // Wide Laplacian (neighbours at +-2 cells): consistent with the central-difference divergence
    // and gradient of the collocated grid (see CpuFluidSim.cpp).
    uint iL = cynFluidIndex(p.x, p.y >= 2u ? p.y - 2u : p.y, p.z);
    uint iR = cynFluidIndex(p.x, p.y + 2u < ny ? p.y + 2u : p.y, p.z);
    uint iD = cynFluidIndex(p.x, p.y, p.z >= 2u ? p.z - 2u : p.z);
    uint iU = cynFluidIndex(p.x, p.y, p.z + 2u < nz ? p.z + 2u : p.z);
    float pL = p.y >= 2u ? (fromTmp ? gPressureTmp[iL] : gPressure[iL]) : pc;
    float pR = p.y + 2u < ny ? (fromTmp ? gPressureTmp[iR] : gPressure[iR]) : pc;
    float pD = p.z >= 2u ? (fromTmp ? gPressureTmp[iD] : gPressure[iD]) : pc;
    float pU = p.z + 2u < nz ? (fromTmp ? gPressureTmp[iU] : gPressure[iU]) : pc;
    float sum = pL + pR + pD + pU;
    float invDiag = 0.25;
    if (cynFluidIs3D())
    {
        uint iF = cynFluidIndex(p.x + 2u < nx ? p.x + 2u : p.x, p.y, p.z);
        uint iB = cynFluidIndex(p.x >= 2u ? p.x - 2u : p.x, p.y, p.z);
        float pF = p.x + 2u < nx ? (fromTmp ? gPressureTmp[iF] : gPressure[iF]) : pc;
        float pB = p.x >= 2u ? (fromTmp ? gPressureTmp[iB] : gPressure[iB]) : pc;
        sum = sum + pF + pB;
        invDiag = 1.0 / 6.0;
    }
    float h = gFluid.cellDt.x;
    return (sum - 4.0 * h * h * gScal[c].w) * invDiag;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csFluidJacobiEven(uint3 tid : SV_DispatchThreadID)
{
    uint c = tid.x;
    if (c >= cynFluidCells())
        return;
    gPressureTmp[c] = cynJacobi(c, false);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csFluidJacobiOdd(uint3 tid : SV_DispatchThreadID)
{
    uint c = tid.x;
    if (c >= cynFluidCells())
        return;
    gPressure[c] = cynJacobi(c, true);
}

// ---- 8. projection + solid walls -------------------------------------------------------------
[shader("compute")]
[numthreads(64, 1, 1)]
void csFluidProject(uint3 tid : SV_DispatchThreadID)
{
    uint c = tid.x;
    if (c >= cynFluidCells())
        return;
    uint3 p = cynFluidCoord(c);
    uint nx = gFluid.dims.x;
    uint ny = gFluid.dims.y;
    uint nz = gFluid.dims.z;
    float k = 0.5 * gFluid.cellDt.z;
    float pc = gPressure[c];
    float pL = p.y > 0u ? gPressure[cynFluidIndex(p.x, p.y - 1u, p.z)] : pc;
    float pR = p.y + 1u < ny ? gPressure[cynFluidIndex(p.x, p.y + 1u, p.z)] : pc;
    float pD = p.z > 0u ? gPressure[cynFluidIndex(p.x, p.y, p.z - 1u)] : pc;
    float pU = p.z + 1u < nz ? gPressure[cynFluidIndex(p.x, p.y, p.z + 1u)] : pc;
    float4 v = gVel[c];
    v.y = v.y - (pR - pL) * k;
    v.z = v.z - (pU - pD) * k;
    bool is3D = cynFluidIs3D();
    if (is3D)
    {
        float pB = p.x > 0u ? gPressure[cynFluidIndex(p.x - 1u, p.y, p.z)] : pc;
        float pF = p.x + 1u < nx ? gPressure[cynFluidIndex(p.x + 1u, p.y, p.z)] : pc;
        v.x = v.x - (pF - pB) * k;
    }
    else
    {
        v.x = 0.0;
    }
    if (p.y == 0u || p.y + 1u == ny)
        v.y = 0.0;
    if (p.z == 0u || p.z + 1u == nz)
        v.z = 0.0;
    if (is3D && (p.x == 0u || p.x + 1u == nx))
        v.x = 0.0;
    gVel[c] = v;
}
