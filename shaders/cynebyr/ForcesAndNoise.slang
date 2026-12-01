// CyNebyr forces, curves and noise. Operation order mirrors src/simd/SimdKernels.h (ScalarOps)
// and include/cynebyr/graph/CurvesAndNoise.h so the GPU matches the CPU reference simulation.
#pragma once

#include "cynebyr/ParticleRuntime.slang"

// v += a * dt  (Gravity)
float3 cynAccelerate(float3 v, float3 a, float dt)
{
    return float3(v.x + a.x * dt, v.y + a.y * dt, v.z + a.z * dt);
}

// v = v + (wind - v) * k  (Drag)
float3 cynDrag(float3 v, float3 wind, float k)
{
    return float3(v.x + (wind.x - v.x) * k, v.y + (wind.y - v.y) * k, v.z + (wind.z - v.z) * k);
}

// Vortex: v = v + cross(a, r) * sdt - (r - a * dot(r, a)) * pdt
float3 cynVortex(float3 p, float3 v, float3 c, float3 a, float sdt, float pdt)
{
    float rx = p.x - c.x;
    float ry = p.y - c.y;
    float rz = p.z - c.z;
    float d = rx * a.x + ry * a.y + rz * a.z;
    float radx = rx - a.x * d;
    float rady = ry - a.y * d;
    float radz = rz - a.z * d;
    float tx = a.y * rz - a.z * ry;
    float ty = a.z * rx - a.x * rz;
    float tz = a.x * ry - a.y * rx;
    return float3((v.x + tx * sdt) - radx * pdt, (v.y + ty * sdt) - rady * pdt, (v.z + tz * sdt) - radz * pdt);
}

// Point attractor inside radius: v += d * (sdt / (|d| + eps))
float3 cynAttract(float3 p, float3 v, float3 q, float sdt, float r2, float eps)
{
    float dx = q.x - p.x;
    float dy = q.y - p.y;
    float dz = q.z - p.z;
    float d2 = dx * dx + dy * dy + dz * dz;
    if (d2 < r2)
    {
        float s = sdt / (sqrt(d2) + eps);
        v = float3(v.x + dx * s, v.y + dy * s, v.z + dz * s);
    }
    return v;
}

// ---- Value / curl noise (== cynebyr::noise) ---------------------------------------------------
float cynLatticeValue(int x, int y, int z)
{
    uint h = cynPcgHash(uint(x) * 73856093u ^ cynPcgHash(uint(y) * 19349663u ^ cynPcgHash(uint(z) * 83492791u)));
    return cynUnitFloat(h) * 2.0 - 1.0;
}

float4 cynValueNoiseGrad(float3 p)
{
    float fx = floor(p.x);
    float fy = floor(p.y);
    float fz = floor(p.z);
    int ix = int(fx);
    int iy = int(fy);
    int iz = int(fz);
    float3 w = float3(p.x - fx, p.y - fy, p.z - fz);
    float3 u = float3(w.x * w.x * w.x * (w.x * (w.x * 6.0 - 15.0) + 10.0),
                      w.y * w.y * w.y * (w.y * (w.y * 6.0 - 15.0) + 10.0),
                      w.z * w.z * w.z * (w.z * (w.z * 6.0 - 15.0) + 10.0));
    float3 du = float3(30.0 * w.x * w.x * (w.x * (w.x - 2.0) + 1.0), 30.0 * w.y * w.y * (w.y * (w.y - 2.0) + 1.0),
                       30.0 * w.z * w.z * (w.z * (w.z - 2.0) + 1.0));

    float a = cynLatticeValue(ix, iy, iz);
    float b = cynLatticeValue(ix + 1, iy, iz);
    float c = cynLatticeValue(ix, iy + 1, iz);
    float d = cynLatticeValue(ix + 1, iy + 1, iz);
    float e = cynLatticeValue(ix, iy, iz + 1);
    float f = cynLatticeValue(ix + 1, iy, iz + 1);
    float g = cynLatticeValue(ix, iy + 1, iz + 1);
    float h = cynLatticeValue(ix + 1, iy + 1, iz + 1);

    float k0 = a;
    float k1 = b - a;
    float k2 = c - a;
    float k3 = e - a;
    float k4 = a - b - c + d;
    float k5 = a - c - e + g;
    float k6 = a - b - e + f;
    float k7 = -a + b + c - d + e - f - g + h;

    float value = k0 + k1 * u.x + k2 * u.y + k3 * u.z + k4 * u.x * u.y + k5 * u.y * u.z + k6 * u.z * u.x +
                  k7 * u.x * u.y * u.z;
    float dx = du.x * (k1 + k4 * u.y + k6 * u.z + k7 * u.y * u.z);
    float dy = du.y * (k2 + k5 * u.z + k4 * u.x + k7 * u.z * u.x);
    float dz = du.z * (k3 + k6 * u.x + k5 * u.y + k7 * u.x * u.y);
    return float4(value, dx, dy, dz);
}

float3 cynCurl(float3 p)
{
    float4 nx = cynValueNoiseGrad(p);
    float4 ny = cynValueNoiseGrad(p + float3(31.416, -47.853, 12.793));
    float4 nz = cynValueNoiseGrad(p + float3(-233.145, -113.408, -185.31));
    return float3(nz.z - ny.w, nx.w - nz.y, ny.y - nx.z);
}

// Curl noise force at q = p * frequency + scroll * time (world axes) == cynebyr::noise::curlWorld: the
// noise lattice keeps its former orientation, q is read as (q.y, q.z, -q.x), the curl mapped back.
float3 cynCurlWorld(float3 q)
{
    float3 c = cynCurl(float3(q.y, q.z, 0.0 - q.x));
    return float3(0.0 - c.z, c.x, c.y);
}

// ---- Curves & gradients (packed in gParams) ---------------------------------------------------
// Curve layout: base+0..1 = 8 key times, base+2..3 = 8 key values.
float cynEvalCurve(uint base, uint keyCount, float t)
{
    if (keyCount == 0u)
        return 1.0;
    float t0 = cynParamComponent(base, 0u);
    if (t <= t0 || keyCount == 1u)
        return cynParamComponent(base + 2u, 0u);
    for (uint k = 1u; k < keyCount; ++k)
    {
        float tk = cynParamComponent(base, k);
        if (t <= tk)
        {
            float tp = cynParamComponent(base, k - 1u);
            float span = tk - tp;
            float f = span > 0.0 ? (t - tp) / span : 1.0;
            float vp = cynParamComponent(base + 2u, k - 1u);
            float vk = cynParamComponent(base + 2u, k);
            return vp + (vk - vp) * f;
        }
    }
    return cynParamComponent(base + 2u, keyCount - 1u);
}

// Gradient layout: base+0..1 = 8 key times, base+2..9 = 8 RGBA colours.
float4 cynEvalGradient(uint base, uint keyCount, float t)
{
    if (keyCount == 0u)
        return float4(1.0, 1.0, 1.0, 1.0);
    float t0 = cynParamComponent(base, 0u);
    if (t <= t0 || keyCount == 1u)
        return gParams[base + 2u];
    for (uint k = 1u; k < keyCount; ++k)
    {
        float tk = cynParamComponent(base, k);
        if (t <= tk)
        {
            float tp = cynParamComponent(base, k - 1u);
            float span = tk - tp;
            float f = span > 0.0 ? (t - tp) / span : 1.0;
            float4 cp = gParams[base + 2u + k - 1u];
            float4 ck = gParams[base + 2u + k];
            return cp + (ck - cp) * f;
        }
    }
    return gParams[base + 2u + keyCount - 1u];
}

#if CYN_USE_AUX
// Trilinear vector field stored in gAux at `auxBase` (nx*ny*nz float4), clamped to its bounds.
float3 cynSampleVectorField(uint auxBase, uint3 n, float3 bmin, float3 bmax, float3 p)
{
    float3 size = bmax - bmin;
    float tx = cynClamp01((p.x - bmin.x) / size.x) * float(n.x - 1u);
    float ty = cynClamp01((p.y - bmin.y) / size.y) * float(n.y - 1u);
    float tz = cynClamp01((p.z - bmin.z) / size.z) * float(n.z - 1u);
    float fx = min(floor(tx), float(n.x - 2u));
    float fy = min(floor(ty), float(n.y - 2u));
    float fz = min(floor(tz), float(n.z - 2u));
    uint x0 = uint(fx);
    uint y0 = uint(fy);
    uint z0 = uint(fz);
    float ax = tx - fx;
    float ay = ty - fy;
    float az = tz - fz;
    uint sx = 1u;
    uint sy = n.x;
    uint sz = n.x * n.y;
    uint i000 = auxBase + z0 * sz + y0 * sy + x0;
    float3 c000 = gAux[i000].xyz;
    float3 c100 = gAux[i000 + sx].xyz;
    float3 c010 = gAux[i000 + sy].xyz;
    float3 c110 = gAux[i000 + sy + sx].xyz;
    float3 c001 = gAux[i000 + sz].xyz;
    float3 c101 = gAux[i000 + sz + sx].xyz;
    float3 c011 = gAux[i000 + sz + sy].xyz;
    float3 c111 = gAux[i000 + sz + sy + sx].xyz;
    float3 c00 = c000 + (c100 - c000) * ax;
    float3 c10 = c010 + (c110 - c010) * ax;
    float3 c01 = c001 + (c101 - c001) * ax;
    float3 c11 = c011 + (c111 - c011) * ax;
    float3 c0 = c00 + (c10 - c00) * ay;
    float3 c1 = c01 + (c11 - c01) * ay;
    return c0 + (c1 - c0) * az;
}
#endif

#if CYN_USE_FLUID
// Trilinear sample of the coupled Eulerian grid velocity (cell-centred, collocated), clamped.
// dims.w = 1 for 3D grids; origin = grid min corner in simulation space; invCell = 1 / cell size.
// Mirrors CpuFluidSim::sampleVelocity (explicit lerps, same clamping).
float4 cynFluidLerp(float4 a, float4 b, float t)
{
    return float4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

float3 cynSampleFluidVelocity(uint4 dims, float invCell, float3 origin, float3 p)
{
    float3 local = p - origin;
    float gx = clamp(local.x * invCell - 0.5, 0.0, max(float(dims.x) - 1.001, 0.0));
    float gy = clamp(local.y * invCell - 0.5, 0.0, max(float(dims.y) - 1.001, 0.0));
    float gz = clamp(local.z * invCell - 0.5, 0.0, max(float(dims.z) - 1.001, 0.0));
    float fx = floor(gx);
    float fy = floor(gy);
    float fz = floor(gz);
    uint x0 = uint(fx);
    uint y0 = uint(fy);
    uint z0 = uint(fz);
    uint x1 = min(x0 + 1u, dims.x - 1u);
    uint y1 = min(y0 + 1u, dims.y - 1u);
    uint z1 = min(z0 + 1u, dims.z - 1u);
    float ax = gx - fx;
    float ay = gy - fy;
    float az = gz - fz;
    uint sy = dims.x;
    uint sz = dims.x * dims.y;
    float4 c00 = cynFluidLerp(gFluidVelocity[z0 * sz + y0 * sy + x0], gFluidVelocity[z0 * sz + y0 * sy + x1], ax);
    float4 c10 = cynFluidLerp(gFluidVelocity[z0 * sz + y1 * sy + x0], gFluidVelocity[z0 * sz + y1 * sy + x1], ax);
    float4 c01 = cynFluidLerp(gFluidVelocity[z1 * sz + y0 * sy + x0], gFluidVelocity[z1 * sz + y0 * sy + x1], ax);
    float4 c11 = cynFluidLerp(gFluidVelocity[z1 * sz + y1 * sy + x0], gFluidVelocity[z1 * sz + y1 * sy + x1], ax);
    return cynFluidLerp(cynFluidLerp(c00, c10, ay), cynFluidLerp(c01, c11, ay), az).xyz;
}
#endif
