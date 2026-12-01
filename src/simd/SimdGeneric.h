#pragma once

// ISA-agnostic kernel bodies instantiated by every SIMD translation unit with its own vector
// wrapper `V` (see Sse2.cpp, Avx2.cpp, Avx512.cpp, Neon.cpp, Sve.cpp). The operation order
// mirrors ScalarOps exactly (bit-exact parity with the scalar reference).
//
// V must provide: F (float vector), M (mask), lanes(), load, store, set1, zero, add, sub, mul, div,
// sqrt, cmplt, cmpge, mand, select(m, ifTrue, ifFalse), vmin, vmax, reduceMin, reduceMax,
// orFlags(u32*, M, bit).

#include "SimdKernels.h"
#include "../core/Prelude.h"

#include <cmath>

namespace cynebyr::simd {

// Anonymous namespace: every ISA translation unit gets its own internal-linkage copy, so inline
// code compiled with AVX flags can never be picked by the linker for another TU (ODR safety).
namespace {


// Scalar "vector" of one lane: reference implementation of every V operation (used by the
// scalar kernel table and for the tails of the curl kernel on every ISA).
struct ScalarLaneV {
    using F = f32;
    using M = bool;
    using I = u32;
    static constexpr u32 lanes() noexcept { return 1; }
    static F load(const f32* p) noexcept { return *p; }
    static void store(f32* p, F v) noexcept { *p = v; }
    static F set1(f32 v) noexcept { return v; }
    static F zero() noexcept { return 0.0f; }
    static F add(F a, F b) noexcept { return a + b; }
    static F sub(F a, F b) noexcept { return a - b; }
    static F mul(F a, F b) noexcept { return a * b; }
    static F div(F a, F b) noexcept { return a / b; }
    static F sqrt(F a) noexcept { return std::sqrt(a); }
    static F neg(F a) noexcept { return -a; }
    static F floor(F a) noexcept { return std::floor(a); }
    static M cmplt(F a, F b) noexcept { return a < b; }
    static M cmpge(F a, F b) noexcept { return a >= b; }
    static M mand(M a, M b) noexcept { return a && b; }
    static F select(M m, F a, F b) noexcept { return m ? a : b; }
    static F vmin(F a, F b) noexcept { return b < a ? b : a; }
    static F vmax(F a, F b) noexcept { return b > a ? b : a; }
    static f32 reduceMin(F a) noexcept { return a; }
    static f32 reduceMax(F a) noexcept { return a; }
    static void orFlags(u32* f, M m, u32 bit) noexcept { *f |= m ? bit : 0u; }
    // integer lanes (32-bit, wrap-around)
    static I set1i(u32 v) noexcept { return v; }
    static I ftoi(F a) noexcept { return static_cast<u32>(static_cast<i32>(a)); } // a is integral (floor)
    static F itof(I a) noexcept { return static_cast<f32>(a); }                  // a < 2^24
    static I iadd(I a, I b) noexcept { return a + b; }
    static I imul(I a, I b) noexcept { return a * b; }
    static I ixor(I a, I b) noexcept { return a ^ b; }
    static I isrl(I a, u32 n) noexcept { return a >> n; }
    static I isrlv(I a, I n) noexcept { return a >> n; }
};

// Vectorised analytic curl noise, operation-for-operation identical to cynebyr::noise::curl
// (CurvesAndNoise.h) and to cynCurl (ForcesAndNoise.slang). Only the derivatives are needed.
template <class V>
struct CurlOps {
    using F = typename V::F;
    using I = typename V::I;

    static I pcg(I v) {
        const I state = V::iadd(V::imul(v, V::set1i(747796405u)), V::set1i(2891336453u));
        const I shift = V::iadd(V::isrl(state, 28u), V::set1i(4u));
        const I word = V::imul(V::ixor(V::isrlv(state, shift), state), V::set1i(277803737u));
        return V::ixor(V::isrl(word, 22u), word);
    }

    static F lattice(I x, I y, I z) {
        const I hz = pcg(V::imul(z, V::set1i(83492791u)));
        const I hy = pcg(V::ixor(V::imul(y, V::set1i(19349663u)), hz));
        const I h = pcg(V::ixor(V::imul(x, V::set1i(73856093u)), hy));
        const F unit = V::mul(V::itof(V::isrl(h, 8u)), V::set1(1.0f / 16777216.0f));
        return V::sub(V::mul(unit, V::set1(2.0f)), V::set1(1.0f));
    }

    // Derivatives (d/dx, d/dy, d/dz) of the quintic value noise at p.
    static void grad(F px, F py, F pz, F& gx, F& gy, F& gz) {
        const F fx = V::floor(px);
        const F fy = V::floor(py);
        const F fz = V::floor(pz);
        const I ix = V::ftoi(fx);
        const I iy = V::ftoi(fy);
        const I iz = V::ftoi(fz);
        const F wx = V::sub(px, fx);
        const F wy = V::sub(py, fy);
        const F wz = V::sub(pz, fz);
        const F c6 = V::set1(6.0f);
        const F c15 = V::set1(15.0f);
        const F c10 = V::set1(10.0f);
        const F c30 = V::set1(30.0f);
        const F c2 = V::set1(2.0f);
        const F c1 = V::set1(1.0f);
        const F ux = V::mul(V::mul(V::mul(wx, wx), wx), V::add(V::mul(wx, V::sub(V::mul(wx, c6), c15)), c10));
        const F uy = V::mul(V::mul(V::mul(wy, wy), wy), V::add(V::mul(wy, V::sub(V::mul(wy, c6), c15)), c10));
        const F uz = V::mul(V::mul(V::mul(wz, wz), wz), V::add(V::mul(wz, V::sub(V::mul(wz, c6), c15)), c10));
        const F dux = V::mul(V::mul(V::mul(c30, wx), wx), V::add(V::mul(wx, V::sub(wx, c2)), c1));
        const F duy = V::mul(V::mul(V::mul(c30, wy), wy), V::add(V::mul(wy, V::sub(wy, c2)), c1));
        const F duz = V::mul(V::mul(V::mul(c30, wz), wz), V::add(V::mul(wz, V::sub(wz, c2)), c1));

        const I one = V::set1i(1u);
        const I ix1 = V::iadd(ix, one);
        const I iy1 = V::iadd(iy, one);
        const I iz1 = V::iadd(iz, one);
        const F a = lattice(ix, iy, iz);
        const F b = lattice(ix1, iy, iz);
        const F c = lattice(ix, iy1, iz);
        const F d = lattice(ix1, iy1, iz);
        const F e = lattice(ix, iy, iz1);
        const F f = lattice(ix1, iy, iz1);
        const F g = lattice(ix, iy1, iz1);
        const F h = lattice(ix1, iy1, iz1);

        const F k1 = V::sub(b, a);
        const F k2 = V::sub(c, a);
        const F k3 = V::sub(e, a);
        const F k4 = V::add(V::sub(V::sub(a, b), c), d);
        const F k5 = V::add(V::sub(V::sub(a, c), e), g);
        const F k6 = V::add(V::sub(V::sub(a, b), e), f);
        F k7 = V::add(V::neg(a), b); // -a + b + c - d + e - f - g + h, left to right
        k7 = V::add(k7, c);
        k7 = V::sub(k7, d);
        k7 = V::add(k7, e);
        k7 = V::sub(k7, f);
        k7 = V::sub(k7, g);
        k7 = V::add(k7, h);

        gx = V::mul(dux, V::add(V::add(V::add(k1, V::mul(k4, uy)), V::mul(k6, uz)), V::mul(V::mul(k7, uy), uz)));
        gy = V::mul(duy, V::add(V::add(V::add(k2, V::mul(k5, uz)), V::mul(k4, ux)), V::mul(V::mul(k7, uz), ux)));
        gz = V::mul(duz, V::add(V::add(V::add(k3, V::mul(k6, ux)), V::mul(k5, uy)), V::mul(V::mul(k7, ux), uy)));
    }

    // One block of lanes starting at element i.
    static void block(const f32* px, const f32* py, const f32* pz, Vec3Streams v, f32 freq, f32 sx, f32 sy, f32 sz,
                      f32 sdt, u32 i) {
        const F fq = V::set1(freq);
        // World q = p * freq + scroll, read in noise space (q.y, q.z, -q.x) (== noise::curlWorld).
        const F wx = V::add(V::mul(V::load(px + i), fq), V::set1(sx));
        const F qx = V::add(V::mul(V::load(py + i), fq), V::set1(sy));
        const F qy = V::add(V::mul(V::load(pz + i), fq), V::set1(sz));
        const F qz = V::sub(V::set1(0.0f), wx);
        F ax, ay, az; // potential x: derivatives at q
        F bx, by, bz; // potential y: at q + (31.416, -47.853, 12.793)
        F cx, cy, cz; // potential z: at q + (-233.145, -113.408, -185.31)
        grad(qx, qy, qz, ax, ay, az);
        grad(V::add(qx, V::set1(31.416f)), V::add(qy, V::set1(-47.853f)), V::add(qz, V::set1(12.793f)), bx, by, bz);
        grad(V::add(qx, V::set1(-233.145f)), V::add(qy, V::set1(-113.408f)), V::add(qz, V::set1(-185.31f)), cx, cy,
             cz);
        // curl = (dPz/dy - dPy/dz, dPx/dz - dPz/dx, dPy/dx - dPx/dy)
        const F curlX = V::sub(cy, bz);
        const F curlY = V::sub(az, cx);
        const F curlZ = V::sub(bx, ay);
        // Back to world axes: (-curlZ, curlX, curlY).
        const F s = V::set1(sdt);
        V::store(v.x + i, V::add(V::load(v.x + i), V::mul(V::sub(V::set1(0.0f), curlZ), s)));
        V::store(v.y + i, V::add(V::load(v.y + i), V::mul(curlX, s)));
        V::store(v.z + i, V::add(V::load(v.z + i), V::mul(curlY, s)));
    }
};

// Scalar reference operations (also used for vector tails by every ISA).
struct ScalarOps {
    static inline void accelerate(f32& vx, f32& vy, f32& vz, f32 ax, f32 ay, f32 az, f32 dt) noexcept {
        vx = vx + ax * dt;
        vy = vy + ay * dt;
        vz = vz + az * dt;
    }
    static inline void drag(f32& vx, f32& vy, f32& vz, f32 wx, f32 wy, f32 wz, f32 k) noexcept {
        vx = vx + (wx - vx) * k;
        vy = vy + (wy - vy) * k;
        vz = vz + (wz - vz) * k;
    }
    static inline void integrate(f32& px, f32& py, f32& pz, f32 vx, f32 vy, f32 vz, f32 dt) noexcept {
        px = px + vx * dt;
        py = py + vy * dt;
        pz = pz + vz * dt;
    }
    static inline void vortex(f32 px, f32 py, f32 pz, f32& vx, f32& vy, f32& vz, f32 cx, f32 cy, f32 cz, f32 ax, f32 ay,
                              f32 az, f32 sdt, f32 pdt) noexcept {
        const f32 rx = px - cx;
        const f32 ry = py - cy;
        const f32 rz = pz - cz;
        const f32 d = rx * ax + ry * ay + rz * az;
        const f32 radx = rx - ax * d;
        const f32 rady = ry - ay * d;
        const f32 radz = rz - az * d;
        const f32 tx = ay * rz - az * ry;
        const f32 ty = az * rx - ax * rz;
        const f32 tz = ax * ry - ay * rx;
        vx = (vx + tx * sdt) - radx * pdt;
        vy = (vy + ty * sdt) - rady * pdt;
        vz = (vz + tz * sdt) - radz * pdt;
    }
    static inline void attract(f32 px, f32 py, f32 pz, f32& vx, f32& vy, f32& vz, f32 qx, f32 qy, f32 qz, f32 sdt,
                               f32 r2, f32 eps) noexcept {
        const f32 dx = qx - px;
        const f32 dy = qy - py;
        const f32 dz = qz - pz;
        const f32 d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < r2) {
            const f32 s = sdt / (std::sqrt(d2) + eps);
            vx = vx + dx * s;
            vy = vy + dy * s;
            vz = vz + dz * s;
        }
    }
    static inline void plane(f32& px, f32& py, f32& pz, f32& vx, f32& vy, f32& vz, const PlaneParams& pp, u32& flags,
                             f32& speed, f32& onx, f32& ony, f32& onz) noexcept {
        const f32 dist = pp.nx * px + pp.ny * py + pp.nz * pz + pp.offset - pp.radius;
        if (dist < 0.0f) {
            px = px - pp.nx * dist;
            py = py - pp.ny * dist;
            pz = pz - pp.nz * dist;
            const f32 vn = pp.nx * vx + pp.ny * vy + pp.nz * vz;
            if (vn < 0.0f) {
                const f32 vnx = pp.nx * vn;
                const f32 vny = pp.ny * vn;
                const f32 vnz = pp.nz * vn;
                const f32 keep = 1.0f - pp.friction;
                vx = (vx - vnx) * keep - vnx * pp.restitution;
                vy = (vy - vny) * keep - vny * pp.restitution;
                vz = (vz - vnz) * keep - vnz * pp.restitution;
                flags |= kFlagCollided;
                speed = 0.0f - vn;
                onx = pp.nx;
                ony = pp.ny;
                onz = pp.nz;
            }
        }
    }
};


template <class V>
struct Generic {
    using F = typename V::F;
    using M = typename V::M;

    static void addScalar(f32* a, f32 s, u32 n) {
        const u32 L = V::lanes();
        const F vs = V::set1(s);
        u32 i = 0;
        for (; i + L <= n; i += L) {
            V::store(a + i, V::add(V::load(a + i), vs));
        }
        for (; i < n; ++i) {
            a[i] = a[i] + s;
        }
    }

    static void addScaled(f32* a, const f32* b, f32 s, u32 n) {
        const u32 L = V::lanes();
        const F vs = V::set1(s);
        u32 i = 0;
        for (; i + L <= n; i += L) {
            V::store(a + i, V::add(V::load(a + i), V::mul(V::load(b + i), vs)));
        }
        for (; i < n; ++i) {
            a[i] = a[i] + b[i] * s;
        }
    }

    static void accelerate(Vec3Streams v, f32 ax, f32 ay, f32 az, f32 dt, u32 n) {
        const u32 L = V::lanes();
        const F vax = V::set1(ax);
        const F vay = V::set1(ay);
        const F vaz = V::set1(az);
        const F vdt = V::set1(dt);
        u32 i = 0;
        for (; i + L <= n; i += L) {
            V::store(v.x + i, V::add(V::load(v.x + i), V::mul(vax, vdt)));
            V::store(v.y + i, V::add(V::load(v.y + i), V::mul(vay, vdt)));
            V::store(v.z + i, V::add(V::load(v.z + i), V::mul(vaz, vdt)));
        }
        for (; i < n; ++i) {
            ScalarOps::accelerate(v.x[i], v.y[i], v.z[i], ax, ay, az, dt);
        }
    }

    static void drag(Vec3Streams v, f32 wx, f32 wy, f32 wz, f32 k, u32 n) {
        const u32 L = V::lanes();
        const F vwx = V::set1(wx);
        const F vwy = V::set1(wy);
        const F vwz = V::set1(wz);
        const F vk = V::set1(k);
        u32 i = 0;
        for (; i + L <= n; i += L) {
            const F x = V::load(v.x + i);
            const F y = V::load(v.y + i);
            const F z = V::load(v.z + i);
            V::store(v.x + i, V::add(x, V::mul(V::sub(vwx, x), vk)));
            V::store(v.y + i, V::add(y, V::mul(V::sub(vwy, y), vk)));
            V::store(v.z + i, V::add(z, V::mul(V::sub(vwz, z), vk)));
        }
        for (; i < n; ++i) {
            ScalarOps::drag(v.x[i], v.y[i], v.z[i], wx, wy, wz, k);
        }
    }

    static void integrate(Vec3Streams p, const f32* vx, const f32* vy, const f32* vz, f32 dt, u32 n) {
        const u32 L = V::lanes();
        const F vdt = V::set1(dt);
        u32 i = 0;
        for (; i + L <= n; i += L) {
            V::store(p.x + i, V::add(V::load(p.x + i), V::mul(V::load(vx + i), vdt)));
            V::store(p.y + i, V::add(V::load(p.y + i), V::mul(V::load(vy + i), vdt)));
            V::store(p.z + i, V::add(V::load(p.z + i), V::mul(V::load(vz + i), vdt)));
        }
        for (; i < n; ++i) {
            ScalarOps::integrate(p.x[i], p.y[i], p.z[i], vx[i], vy[i], vz[i], dt);
        }
    }

    static void vortex(const f32* px, const f32* py, const f32* pz, Vec3Streams v, f32 cx, f32 cy, f32 cz, f32 ax,
                       f32 ay, f32 az, f32 sdt, f32 pdt, u32 n) {
        const u32 L = V::lanes();
        const F vcx = V::set1(cx);
        const F vcy = V::set1(cy);
        const F vcz = V::set1(cz);
        const F vax = V::set1(ax);
        const F vay = V::set1(ay);
        const F vaz = V::set1(az);
        const F vs = V::set1(sdt);
        const F vp = V::set1(pdt);
        u32 i = 0;
        for (; i + L <= n; i += L) {
            const F rx = V::sub(V::load(px + i), vcx);
            const F ry = V::sub(V::load(py + i), vcy);
            const F rz = V::sub(V::load(pz + i), vcz);
            const F d = V::add(V::add(V::mul(rx, vax), V::mul(ry, vay)), V::mul(rz, vaz));
            const F radx = V::sub(rx, V::mul(vax, d));
            const F rady = V::sub(ry, V::mul(vay, d));
            const F radz = V::sub(rz, V::mul(vaz, d));
            const F tx = V::sub(V::mul(vay, rz), V::mul(vaz, ry));
            const F ty = V::sub(V::mul(vaz, rx), V::mul(vax, rz));
            const F tz = V::sub(V::mul(vax, ry), V::mul(vay, rx));
            V::store(v.x + i, V::sub(V::add(V::load(v.x + i), V::mul(tx, vs)), V::mul(radx, vp)));
            V::store(v.y + i, V::sub(V::add(V::load(v.y + i), V::mul(ty, vs)), V::mul(rady, vp)));
            V::store(v.z + i, V::sub(V::add(V::load(v.z + i), V::mul(tz, vs)), V::mul(radz, vp)));
        }
        for (; i < n; ++i) {
            ScalarOps::vortex(px[i], py[i], pz[i], v.x[i], v.y[i], v.z[i], cx, cy, cz, ax, ay, az, sdt, pdt);
        }
    }

    static void attract(const f32* px, const f32* py, const f32* pz, Vec3Streams v, f32 qx, f32 qy, f32 qz, f32 sdt,
                        f32 r2, f32 eps, u32 n) {
        const u32 L = V::lanes();
        const F vqx = V::set1(qx);
        const F vqy = V::set1(qy);
        const F vqz = V::set1(qz);
        const F vs = V::set1(sdt);
        const F vr2 = V::set1(r2);
        const F veps = V::set1(eps);
        u32 i = 0;
        for (; i + L <= n; i += L) {
            const F dx = V::sub(vqx, V::load(px + i));
            const F dy = V::sub(vqy, V::load(py + i));
            const F dz = V::sub(vqz, V::load(pz + i));
            const F d2 = V::add(V::add(V::mul(dx, dx), V::mul(dy, dy)), V::mul(dz, dz));
            const M inside = V::cmplt(d2, vr2);
            const F s = V::div(vs, V::add(V::sqrt(d2), veps));
            const F x = V::load(v.x + i);
            const F y = V::load(v.y + i);
            const F z = V::load(v.z + i);
            V::store(v.x + i, V::select(inside, V::add(x, V::mul(dx, s)), x));
            V::store(v.y + i, V::select(inside, V::add(y, V::mul(dy, s)), y));
            V::store(v.z + i, V::select(inside, V::add(z, V::mul(dz, s)), z));
        }
        for (; i < n; ++i) {
            ScalarOps::attract(px[i], py[i], pz[i], v.x[i], v.y[i], v.z[i], qx, qy, qz, sdt, r2, eps);
        }
    }

    static void plane(Vec3Streams p, Vec3Streams v, const PlaneParams& pp, CollisionOut out, u32 n) {
        const u32 L = V::lanes();
        const F nx = V::set1(pp.nx);
        const F ny = V::set1(pp.ny);
        const F nz = V::set1(pp.nz);
        const F off = V::set1(pp.offset);
        const F rad = V::set1(pp.radius);
        const F rest = V::set1(pp.restitution);
        const F keep = V::set1(1.0f - pp.friction);
        const F zero = V::zero();
        u32 i = 0;
        for (; i + L <= n; i += L) {
            const F px = V::load(p.x + i);
            const F py = V::load(p.y + i);
            const F pz = V::load(p.z + i);
            const F dist = V::sub(V::add(V::add(V::add(V::mul(nx, px), V::mul(ny, py)), V::mul(nz, pz)), off), rad);
            const M below = V::cmplt(dist, zero);
            V::store(p.x + i, V::select(below, V::sub(px, V::mul(nx, dist)), px));
            V::store(p.y + i, V::select(below, V::sub(py, V::mul(ny, dist)), py));
            V::store(p.z + i, V::select(below, V::sub(pz, V::mul(nz, dist)), pz));

            const F vx = V::load(v.x + i);
            const F vy = V::load(v.y + i);
            const F vz = V::load(v.z + i);
            const F vn = V::add(V::add(V::mul(nx, vx), V::mul(ny, vy)), V::mul(nz, vz));
            const M hit = V::mand(below, V::cmplt(vn, zero));
            const F vnx = V::mul(nx, vn);
            const F vny = V::mul(ny, vn);
            const F vnz = V::mul(nz, vn);
            V::store(v.x + i, V::select(hit, V::sub(V::mul(V::sub(vx, vnx), keep), V::mul(vnx, rest)), vx));
            V::store(v.y + i, V::select(hit, V::sub(V::mul(V::sub(vy, vny), keep), V::mul(vny, rest)), vy));
            V::store(v.z + i, V::select(hit, V::sub(V::mul(V::sub(vz, vnz), keep), V::mul(vnz, rest)), vz));
            V::orFlags(out.flags + i, hit, kFlagCollided);
            V::store(out.speed + i, V::select(hit, V::sub(zero, vn), V::load(out.speed + i)));
            V::store(out.nx + i, V::select(hit, nx, V::load(out.nx + i)));
            V::store(out.ny + i, V::select(hit, ny, V::load(out.ny + i)));
            V::store(out.nz + i, V::select(hit, nz, V::load(out.nz + i)));
        }
        for (; i < n; ++i) {
            ScalarOps::plane(p.x[i], p.y[i], p.z[i], v.x[i], v.y[i], v.z[i], pp, out.flags[i], out.speed[i], out.nx[i],
                             out.ny[i], out.nz[i]);
        }
    }

    static void deathFlags(const f32* age, const f32* life, u32* flags, u32 n) {
        const u32 L = V::lanes();
        u32 i = 0;
        for (; i + L <= n; i += L) {
            V::orFlags(flags + i, V::cmpge(V::load(age + i), V::load(life + i)), kFlagDead);
        }
        for (; i < n; ++i) {
            flags[i] |= age[i] >= life[i] ? kFlagDead : 0u;
        }
    }

    static void shift(Vec3Streams p, f32 dx, f32 dy, f32 dz, u32 n) {
        const u32 L = V::lanes();
        const F vx = V::set1(dx);
        const F vy = V::set1(dy);
        const F vz = V::set1(dz);
        u32 i = 0;
        for (; i + L <= n; i += L) {
            V::store(p.x + i, V::sub(V::load(p.x + i), vx));
            V::store(p.y + i, V::sub(V::load(p.y + i), vy));
            V::store(p.z + i, V::sub(V::load(p.z + i), vz));
        }
        for (; i < n; ++i) {
            p.x[i] = p.x[i] - dx;
            p.y[i] = p.y[i] - dy;
            p.z[i] = p.z[i] - dz;
        }
    }

    static void bounds(const f32* x, const f32* y, const f32* z, u32 n, f32* out6) {
        f32 mn[3] = {x[0], y[0], z[0]};
        f32 mx[3] = {x[0], y[0], z[0]};
        const u32 L = V::lanes();
        u32 i = 0;
        if (n >= L) {
            F mnx = V::load(x);
            F mny = V::load(y);
            F mnz = V::load(z);
            F mxx = mnx;
            F mxy = mny;
            F mxz = mnz;
            for (i = L; i + L <= n; i += L) {
                const F a = V::load(x + i);
                const F b = V::load(y + i);
                const F c = V::load(z + i);
                mnx = V::vmin(mnx, a);
                mny = V::vmin(mny, b);
                mnz = V::vmin(mnz, c);
                mxx = V::vmax(mxx, a);
                mxy = V::vmax(mxy, b);
                mxz = V::vmax(mxz, c);
            }
            mn[0] = V::reduceMin(mnx);
            mn[1] = V::reduceMin(mny);
            mn[2] = V::reduceMin(mnz);
            mx[0] = V::reduceMax(mxx);
            mx[1] = V::reduceMax(mxy);
            mx[2] = V::reduceMax(mxz);
        }
        for (; i < n; ++i) {
            mn[0] = x[i] < mn[0] ? x[i] : mn[0];
            mn[1] = y[i] < mn[1] ? y[i] : mn[1];
            mn[2] = z[i] < mn[2] ? z[i] : mn[2];
            mx[0] = x[i] > mx[0] ? x[i] : mx[0];
            mx[1] = y[i] > mx[1] ? y[i] : mx[1];
            mx[2] = z[i] > mx[2] ? z[i] : mx[2];
        }
        out6[0] = mn[0];
        out6[1] = mn[1];
        out6[2] = mn[2];
        out6[3] = mx[0];
        out6[4] = mx[1];
        out6[5] = mx[2];
    }

    static void curl(const f32* px, const f32* py, const f32* pz, Vec3Streams v, f32 freq, f32 sx, f32 sy, f32 sz,
                     f32 sdt, u32 n) {
        const u32 L = V::lanes();
        u32 i = 0;
        for (; i + L <= n; i += L) {
            CurlOps<V>::block(px, py, pz, v, freq, sx, sy, sz, sdt, i);
        }
        for (; i < n; ++i) {
            CurlOps<ScalarLaneV>::block(px, py, pz, v, freq, sx, sy, sz, sdt, i);
        }
    }

    static Kernels table(SimdLevel level) {
        Kernels k{};
        k.level = level;
        k.addScalar = &addScalar;
        k.addScaled = &addScaled;
        k.accelerate = &accelerate;
        k.drag = &drag;
        k.integrate = &integrate;
        k.vortex = &vortex;
        k.attract = &attract;
        k.plane = &plane;
        k.deathFlags = &deathFlags;
        k.shift = &shift;
        k.bounds = &bounds;
        k.curl = &curl;
        return k;
    }
};

} // namespace
} // namespace cynebyr::simd
