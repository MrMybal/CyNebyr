#pragma once

// Internal SIMD kernel table of the CPU particle simulator.
//
// Bit-exactness contract: every ISA implementation performs, per particle, exactly the same
// sequence of IEEE-754 single precision operations (+, -, *, /, sqrt, compare, select) as the
// scalar reference in ScalarOps below; no FMA contraction, no approximations (rcp/rsqrt).
// Tails (n % lanes) always run the scalar reference. => all levels produce identical bits.

#include "cynebyr/core/Cpu.h"
#include "cynebyr/core/Types.h"
#include "../core/Prelude.h"


namespace cynebyr::simd {

inline constexpr u32 kFlagDead = 1u;
inline constexpr u32 kFlagCollided = 2u;

struct Vec3Streams {
    f32* x;
    f32* y;
    f32* z;
};

struct PlaneParams {
    f32 nx, ny, nz;
    f32 offset;
    f32 radius;
    f32 restitution;
    f32 friction;
};

struct CollisionOut {
    u32* flags;
    f32* speed;
    f32* nx;
    f32* ny;
    f32* nz;
};

struct Kernels {
    SimdLevel level;
    // a[i] += s
    void (*addScalar)(f32* a, f32 s, u32 n);
    // a[i] += b[i] * s
    void (*addScaled)(f32* a, const f32* b, f32 s, u32 n);
    // v += acc * dt        (gravity / constant acceleration)
    void (*accelerate)(Vec3Streams v, f32 ax, f32 ay, f32 az, f32 dt, u32 n);
    // v = v + (wind - v) * k
    void (*drag)(Vec3Streams v, f32 wx, f32 wy, f32 wz, f32 k, u32 n);
    // p = p + v * dt
    void (*integrate)(Vec3Streams p, const f32* vx, const f32* vy, const f32* vz, f32 dt, u32 n);
    // vortex: v = v + cross(a, r) * sdt - (r - a * dot(r, a)) * pdt, r = p - c
    void (*vortex)(const f32* px, const f32* py, const f32* pz, Vec3Streams v, f32 cx, f32 cy, f32 cz, f32 ax, f32 ay,
                   f32 az, f32 sdt, f32 pdt, u32 n);
    // attractor: d = q - p ; if |d|^2 < r2 : v = v + d * (sdt / (sqrt(|d|^2) + eps))
    void (*attract)(const f32* px, const f32* py, const f32* pz, Vec3Streams v, f32 qx, f32 qy, f32 qz, f32 sdt,
                    f32 r2, f32 eps, u32 n);
    // plane collision (see ScalarOps::plane)
    void (*plane)(Vec3Streams p, Vec3Streams v, const PlaneParams& pp, CollisionOut out, u32 n);
    // flags[i] |= (age[i] >= life[i]) ? kFlagDead : 0
    void (*deathFlags)(const f32* age, const f32* life, u32* flags, u32 n);
    // p -= d
    void (*shift)(Vec3Streams p, f32 dx, f32 dy, f32 dz, u32 n);
    // out = {minx, miny, minz, maxx, maxy, maxz} (n > 0)
    void (*bounds)(const f32* x, const f32* y, const f32* z, u32 n, f32* out6);
    // curl noise: q = p * freq + scroll ; v = v + curlWorld(q) * sdt   (== cynebyr::noise::curlWorld)
    void (*curl)(const f32* px, const f32* py, const f32* pz, Vec3Streams v, f32 freq, f32 sx, f32 sy, f32 sz,
                 f32 sdt, u32 n);
};

[[nodiscard]] const Kernels& kernels(SimdLevel level) noexcept;

const Kernels& scalarKernels() noexcept;
#if defined(CYNEBYR_SIMD_HAS_SSE2)
const Kernels& sse2Kernels() noexcept;
#endif
#if defined(CYNEBYR_SIMD_HAS_AVX2)
const Kernels& avx2Kernels() noexcept;
#endif
#if defined(CYNEBYR_SIMD_HAS_AVX512)
const Kernels& avx512Kernels() noexcept;
#endif
#if defined(CYNEBYR_SIMD_HAS_NEON)
const Kernels& neonKernels() noexcept;
#endif
#if defined(CYNEBYR_SIMD_HAS_SVE)
const Kernels& sveKernels() noexcept;
#endif

} // namespace cynebyr::simd
