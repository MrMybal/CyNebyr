#include "../core/Trace.h"
#include "cynebyr/fluid/CpuFluidSim.h"
#include "../core/Prelude.h"

#include <algorithm>
#include <cmath>

namespace cynebyr {
namespace {

struct Grid {
    u32 nx, ny, nz;
    f32 h, invH;
    bool is3D;
    [[nodiscard]] u32 idx(u32 x, u32 y, u32 z) const noexcept { return x + y * nx + z * nx * ny; }
};

// Trilinear sample of a float4 cell field at grid-space position `pos` (cm), clamped.
// Optionally returns the min / max of the 8 corners (MacCormack limiter).
Vec4 sampleField(const Grid& g, const Vec4* f, const Vec3& pos, Vec4* mn = nullptr, Vec4* mx = nullptr) noexcept {
    const f32 gx0 = pos.x * g.invH - 0.5f;
    const f32 gy0 = pos.y * g.invH - 0.5f;
    const f32 gz0 = pos.z * g.invH - 0.5f;
    const f32 mxX = cyskalyr::max(static_cast<f32>(g.nx) - 1.001f, 0.0f);
    const f32 mxY = cyskalyr::max(static_cast<f32>(g.ny) - 1.001f, 0.0f);
    const f32 mxZ = cyskalyr::max(static_cast<f32>(g.nz) - 1.001f, 0.0f);
    const f32 gx = cyskalyr::clamp(gx0, 0.0f, mxX);
    const f32 gy = cyskalyr::clamp(gy0, 0.0f, mxY);
    const f32 gz = cyskalyr::clamp(gz0, 0.0f, mxZ);
    const f32 fx = cyskalyr::floor(gx);
    const f32 fy = cyskalyr::floor(gy);
    const f32 fz = cyskalyr::floor(gz);
    const u32 x0 = static_cast<u32>(fx);
    const u32 y0 = static_cast<u32>(fy);
    const u32 z0 = static_cast<u32>(fz);
    const u32 x1 = x0 + 1u < g.nx ? x0 + 1u : g.nx - 1u;
    const u32 y1 = y0 + 1u < g.ny ? y0 + 1u : g.ny - 1u;
    const u32 z1 = z0 + 1u < g.nz ? z0 + 1u : g.nz - 1u;
    const f32 ax = gx - fx;
    const f32 ay = gy - fy;
    const f32 az = gz - fz;
    const Vec4 c000 = f[g.idx(x0, y0, z0)];
    const Vec4 c100 = f[g.idx(x1, y0, z0)];
    const Vec4 c010 = f[g.idx(x0, y1, z0)];
    const Vec4 c110 = f[g.idx(x1, y1, z0)];
    const Vec4 c001 = f[g.idx(x0, y0, z1)];
    const Vec4 c101 = f[g.idx(x1, y0, z1)];
    const Vec4 c011 = f[g.idx(x0, y1, z1)];
    const Vec4 c111 = f[g.idx(x1, y1, z1)];
    if (mn != nullptr && mx != nullptr) {
        auto vmin = [](const Vec4& a, const Vec4& b) {
            return Vec4{cyskalyr::min(a.x, b.x), cyskalyr::min(a.y, b.y), cyskalyr::min(a.z, b.z), cyskalyr::min(a.w, b.w)};
        };
        auto vmax = [](const Vec4& a, const Vec4& b) {
            return Vec4{cyskalyr::max(a.x, b.x), cyskalyr::max(a.y, b.y), cyskalyr::max(a.z, b.z), cyskalyr::max(a.w, b.w)};
        };
        *mn = vmin(vmin(vmin(c000, c100), vmin(c010, c110)), vmin(vmin(c001, c101), vmin(c011, c111)));
        *mx = vmax(vmax(vmax(c000, c100), vmax(c010, c110)), vmax(vmax(c001, c101), vmax(c011, c111)));
    }
    const Vec4 c00 = cyskalyr::lerp(c000, c100, ax);
    const Vec4 c10 = cyskalyr::lerp(c010, c110, ax);
    const Vec4 c01 = cyskalyr::lerp(c001, c101, ax);
    const Vec4 c11 = cyskalyr::lerp(c011, c111, ax);
    return cyskalyr::lerp(cyskalyr::lerp(c00, c10, ay), cyskalyr::lerp(c01, c11, ay), az);
}

} // namespace

Status CpuFluidSim::initialize(const FluidGridDesc& desc, IJobSystem* jobs) {
    CYN_TRACE_SCOPE("CyNebyr.CpuFluidSim.initialize");
    if (!desc.validGrid()) {
        return Status::error(StatusCode::InvalidArgument, "invalid fluid grid dimensions");
    }
    if (desc.sources.size() > gpu::CYN_FLUID_MAX_SOURCES) {
        return Status::error(StatusCode::InvalidArgument, "too many fluid sources (max 16)");
    }
    desc_ = desc;
    rotation_ = {};
    sources_ = desc.sources;
    sources_.reserve(gpu::CYN_FLUID_MAX_SOURCES);
    jobs_ = jobs;
    nx_ = desc.dimX;
    ny_ = desc.dimY;
    nz_ = desc.dimZ;
    cells_ = desc.cellCount();
    velocity_.reuse(cells_);
    velocityTmp_.reuse(cells_);
    scalars_.reuse(cells_);
    scalarsTmp_.reuse(cells_);
    pressure_.reuse(cells_);
    pressureTmp_.reuse(cells_);
    aux_.reuse(cells_);
    reset(); // writes them all
    return Status::ok();
}

std::size_t CpuFluidSim::memoryBytes() const noexcept {
    return velocity_.memoryBytes() + velocityTmp_.memoryBytes() + scalars_.memoryBytes() + scalarsTmp_.memoryBytes() +
           pressure_.memoryBytes() + pressureTmp_.memoryBytes() + aux_.memoryBytes();
}

std::size_t CpuFluidSim::memoryFor(const FluidGridDesc& desc) noexcept {
    return static_cast<std::size_t>(desc.cellCount()) * (5u * sizeof(Vec4) + 2u * sizeof(f32));
}

void CpuFluidSim::setDesc(const FluidGridDesc& desc) noexcept {
    if (!desc.validGrid() || desc.dimX != nx_ || desc.dimY != ny_ || desc.dimZ != nz_) {
        return;
    }
    const std::size_t n = desc.sources.size() < gpu::CYN_FLUID_MAX_SOURCES ? desc.sources.size() : gpu::CYN_FLUID_MAX_SOURCES;
    sources_.assign(desc.sources.begin(), desc.sources.begin() + static_cast<std::ptrdiff_t>(n));
    desc_ = desc;
}

void CpuFluidSim::reset() noexcept {
    for (u32 i = 0; i < cells_; ++i) {
        velocity_[i] = {};
        velocityTmp_[i] = {};
        scalars_[i] = {0.0f, desc_.ambientTemperature, 0.0f, 0.0f};
        scalarsTmp_[i] = scalars_[i];
        pressure_[i] = 0.0f;
        pressureTmp_[i] = 0.0f;
        aux_[i] = {};
    }
    time_ = 0.0f;
    preciseTime_ = 0.0;
    stats_ = {};
}

template <class F>
void CpuFluidSim::forCells(F&& f) {
    // 3D: one row per (y, z), x innermost. 2D (nx == 1, Y-Z plane): one row per z, y innermost.
    const bool flat = nx_ == 1;
    const u32 rows = flat ? nz_ : ny_ * nz_;
    auto body = [&](u32 b, u32 e, u32) {
        for (u32 r = b; r < e; ++r) {
            if (flat) {
                for (u32 y = 0; y < ny_; ++y) {
                    f(0u, y, r, y + r * ny_);
                }
                continue;
            }
            const u32 y = r % ny_;
            const u32 z = r / ny_;
            for (u32 x = 0; x < nx_; ++x) {
                f(x, y, z, x + y * nx_ + z * nx_ * ny_);
            }
        }
    };
    IJobSystem& jobs = jobs_ != nullptr ? *jobs_ : serialJobSystem();
    jobs.parallelFor(rows, 8u, body);
}

namespace {

// The gravity in the axes of a turned grid.
Vec3 downOf(const FluidGridDesc& d, const Quat& rotation) noexcept {
    return rotation == Quat::identity() ? d.gravityDir : cyskalyr::rotate(cyskalyr::conjugate(rotation), d.gravityDir);
}

} // namespace

void CpuFluidSim::step(f32 dt) {
    CYN_TRACE_SCOPE("CyNebyr.CpuFluidSim.step");
    if (cells_ == 0 || !(dt > 0.0f)) {
        return;
    }
    const FluidGridDesc& d = desc_;
    const Vec3 down = downOf(d, rotation_);
    const Grid g{nx_, ny_, nz_, d.cellSize, 1.0f / d.cellSize, d.is3D()};
    const f32 halfInvH = 0.5f * g.invH;
    const bool is3D = g.is3D;
    Vec4* vel = velocity_.data();
    Vec4* velT = velocityTmp_.data();
    Vec4* sc = scalars_.data();
    Vec4* scT = scalarsTmp_.data();
    f32* p = pressure_.data();
    f32* pT = pressureTmp_.data();
    Vec4* aux = aux_.data();
    const u32 nx = nx_;
    const u32 ny = ny_;
    const u32 nz = nz_;

    // ---- 1. inject ----
    forCells([&](u32 x, u32 y, u32 z, u32 c) {
        const Vec3 center{(static_cast<f32>(x) + 0.5f) * g.h, (static_cast<f32>(y) + 0.5f) * g.h,
                          (static_cast<f32>(z) + 0.5f) * g.h};
        Vec4 v = vel[c];
        Vec4 s = sc[c];
        for (const FluidSource& src : sources_) {
            if (src.enabled == 0) {
                continue;
            }
            const f32 dx = is3D ? center.x - src.position.x : 0.0f;
            const f32 dy = center.y - src.position.y;
            const f32 dz = center.z - src.position.z;
            const f32 dist = cyskalyr::sqrt(dy * dy + dz * dz + dx * dx);
            if (dist < src.radius) {
                const f32 w = 1.0f - dist / src.radius;
                const f32 kv = cyskalyr::saturate(src.velocityRate * w * dt);
                v.x = v.x + (src.velocity.x - v.x) * kv;
                v.y = v.y + (src.velocity.y - v.y) * kv;
                v.z = v.z + (src.velocity.z - v.z) * kv;
                s.x = s.x + src.densityRate * w * dt;
                s.z = s.z + src.fuelRate * w * dt;
                const f32 kt = cyskalyr::saturate(src.temperatureRate * w * dt);
                s.y = s.y + (src.temperature - s.y) * kt;
            }
        }
        vel[c] = v;
        sc[c] = s;
    });

    // ---- 2. advect (semi-Lagrangian, optional MacCormack-style correction on scalars) ----
    const bool maccormack = d.maccormack != 0;
    forCells([&](u32 x, u32 y, u32 z, u32 c) {
        const Vec3 center{(static_cast<f32>(x) + 0.5f) * g.h, (static_cast<f32>(y) + 0.5f) * g.h,
                          (static_cast<f32>(z) + 0.5f) * g.h};
        const Vec4 v = vel[c];
        const Vec3 back{is3D ? center.x - v.x * dt : center.x, center.y - v.y * dt, center.z - v.z * dt};
        velT[c] = sampleField(g, vel, back);
        if (maccormack) {
            Vec4 mn;
            Vec4 mx;
            const Vec4 hat = sampleField(g, sc, back, &mn, &mx);
            const Vec4 vb = sampleField(g, vel, back);
            const Vec3 fwd{is3D ? back.x + vb.x * dt : back.x, back.y + vb.y * dt, back.z + vb.z * dt};
            const Vec4 again = sampleField(g, sc, fwd);
            const Vec4 cur = sc[c];
            Vec4 r{hat.x + (cur.x - again.x) * 0.5f, hat.y + (cur.y - again.y) * 0.5f, hat.z + (cur.z - again.z) * 0.5f,
                   hat.w};
            r.x = cyskalyr::clamp(r.x, mn.x, mx.x);
            r.y = cyskalyr::clamp(r.y, mn.y, mx.y);
            r.z = cyskalyr::clamp(r.z, mn.z, mx.z);
            scT[c] = r;
        } else {
            scT[c] = sampleField(g, sc, back);
        }
    });

    // ---- 3. combustion + buoyancy + dissipation (tmp -> main) ----
    const f32 fv = 1.0f / (1.0f + d.velocityDissipation * dt);
    const f32 fd = 1.0f / (1.0f + d.densityDissipation * dt);
    const f32 ft = 1.0f / (1.0f + d.temperatureDissipation * dt);
    const f32 ff = 1.0f / (1.0f + d.fuelDissipation * dt);
    forCells([&](u32, u32, u32, u32 c) {
        Vec4 v = velT[c];
        Vec4 s = scT[c];
        f32 burn = 0.0f;
        if (s.y > d.ignitionTemperature && s.z > 0.0f) {
            burn = cyskalyr::min(s.z, d.burnRate * dt);
        }
        s.z = s.z - burn;
        s.y = s.y + d.heatRelease * burn;
        s.x = s.x + d.smokePerFuel * burn;
        const f32 divSrc = d.expansion * burn / dt;
        const f32 b = (d.temperatureLift * (s.y - d.ambientTemperature) - d.densityWeight * s.x) * dt;
        v.x = is3D ? v.x - down.x * b : 0.0f;
        v.y = v.y - down.y * b;
        v.z = v.z - down.z * b;
        v.x = v.x * fv;
        v.y = v.y * fv;
        v.z = v.z * fv;
        s.x = s.x * fd;
        s.y = d.ambientTemperature + (s.y - d.ambientTemperature) * ft;
        s.z = s.z * ff;
        const f32 len = cyskalyr::sqrt(v.y * v.y + v.z * v.z + v.x * v.x);
        if (len > d.maxVelocity) {
            const f32 k = d.maxVelocity / len;
            v.x = v.x * k;
            v.y = v.y * k;
            v.z = v.z * k;
        }
        vel[c] = {v.x, v.y, v.z, 0.0f};
        sc[c] = {s.x, s.y, s.z, divSrc};
    });

    // ---- 4. curl ----
    forCells([&](u32 x, u32 y, u32 z, u32 c) {
        const u32 xm = x > 0 ? x - 1 : x;
        const u32 xp = x + 1 < nx ? x + 1 : x;
        const u32 ym = y > 0 ? y - 1 : y;
        const u32 yp = y + 1 < ny ? y + 1 : y;
        const u32 zm = z > 0 ? z - 1 : z;
        const u32 zp = z + 1 < nz ? z + 1 : z;
        const Vec4 vym = vel[g.idx(x, ym, z)];
        const Vec4 vyp = vel[g.idx(x, yp, z)];
        const Vec4 vzm = vel[g.idx(x, y, zm)];
        const Vec4 vzp = vel[g.idx(x, y, zp)];
        Vec3 w{0.0f, 0.0f, 0.0f};
        if (is3D) {
            const Vec4 vxm = vel[g.idx(xm, y, z)];
            const Vec4 vxp = vel[g.idx(xp, y, z)];
            w.y = ((vzp.x - vzm.x) - (vxp.z - vxm.z)) * halfInvH;
            w.z = ((vxp.y - vxm.y) - (vyp.x - vym.x)) * halfInvH;
        }
        w.x = ((vyp.z - vym.z) - (vzp.y - vzm.y)) * halfInvH;
        aux[c] = {w.x, w.y, w.z, cyskalyr::sqrt(w.y * w.y + w.z * w.z + w.x * w.x)};
    });

    // ---- 5. vorticity confinement ----
    const f32 eps = d.vorticity * g.h;
    forCells([&](u32 x, u32 y, u32 z, u32 c) {
        const u32 xm = x > 0 ? x - 1 : x;
        const u32 xp = x + 1 < nx ? x + 1 : x;
        const u32 ym = y > 0 ? y - 1 : y;
        const u32 yp = y + 1 < ny ? y + 1 : y;
        const u32 zm = z > 0 ? z - 1 : z;
        const u32 zp = z + 1 < nz ? z + 1 : z;
        const f32 gx = is3D ? (aux[g.idx(xp, y, z)].w - aux[g.idx(xm, y, z)].w) * halfInvH : 0.0f;
        const f32 gy = (aux[g.idx(x, yp, z)].w - aux[g.idx(x, ym, z)].w) * halfInvH;
        const f32 gz = (aux[g.idx(x, y, zp)].w - aux[g.idx(x, y, zm)].w) * halfInvH;
        const f32 len = cyskalyr::sqrt(gy * gy + gz * gz + gx * gx);
        // |grad |vorticity|| is in 1/(cm.s): 1e-7 is the former 1e-5 per metre.
        const f32 inv = 1.0f / (len + 1e-7f);
        const f32 nxv = gx * inv;
        const f32 nyv = gy * inv;
        const f32 nzv = gz * inv;
        const Vec4 w = aux[c];
        const f32 fxv = (nyv * w.z - nzv * w.y) * eps;
        const f32 fyv = (nzv * w.x - nxv * w.z) * eps;
        const f32 fzv = (nxv * w.y - nyv * w.x) * eps;
        Vec4 v = vel[c];
        v.x = is3D ? v.x + fxv * dt : 0.0f;
        v.y = v.y + fyv * dt;
        v.z = v.z + fzv * dt;
        vel[c] = v;
    });

    // ---- 6. divergence (target = gas expansion source, kept in aux.w) ----
    f32 maxDivBefore = 0.0f;
    forCells([&](u32 x, u32 y, u32 z, u32 c) {
        const f32 vR = y + 1 < ny ? vel[g.idx(x, y + 1, z)].y : 0.0f;
        const f32 vL = y > 0 ? vel[g.idx(x, y - 1, z)].y : 0.0f;
        const f32 wU = z + 1 < nz ? vel[g.idx(x, y, z + 1)].z : 0.0f;
        const f32 wD = z > 0 ? vel[g.idx(x, y, z - 1)].z : 0.0f;
        f32 sum = (vR - vL) + (wU - wD);
        if (is3D) {
            const f32 uF = x + 1 < nx ? vel[g.idx(x + 1, y, z)].x : 0.0f;
            const f32 uB = x > 0 ? vel[g.idx(x - 1, y, z)].x : 0.0f;
            sum = sum + (uF - uB);
        }
        const f32 src = sc[c].w;
        aux[c].w = src;
        sc[c].w = sum * halfInvH - src;
    });
    for (u32 c = 0; c < cells_; ++c) {
        maxDivBefore = cyskalyr::max(maxDivBefore, cyskalyr::abs(sc[c].w));
    }

    // ---- 7. pressure: Jacobi ping-pong (even iteration count, warm start) ----
    // Collocated grid: divergence and gradient are central differences (spacing 2h), so the
    // consistent Poisson operator div(grad p) is the wide Laplacian (neighbours at +-2 cells, 4h^2).
    const f32 h2 = 4.0f * g.h * g.h;
    const f32 invDiag = is3D ? (1.0f / 6.0f) : 0.25f;
    const u32 iterations = (d.jacobiIterations + 1u) / 2u * 2u;
    for (u32 it = 0; it < iterations; ++it) {
        const f32* src = (it & 1u) == 0 ? p : pT;
        f32* dst = (it & 1u) == 0 ? pT : p;
        forCells([&](u32 x, u32 y, u32 z, u32 c) {
            const f32 pc = src[c];
            const f32 pL = y >= 2 ? src[g.idx(x, y - 2, z)] : pc;
            const f32 pR = y + 2 < ny ? src[g.idx(x, y + 2, z)] : pc;
            const f32 pD = z >= 2 ? src[g.idx(x, y, z - 2)] : pc;
            const f32 pU = z + 2 < nz ? src[g.idx(x, y, z + 2)] : pc;
            f32 sum = pL + pR + pD + pU;
            if (is3D) {
                const f32 pF = x + 2 < nx ? src[g.idx(x + 2, y, z)] : pc;
                const f32 pB = x >= 2 ? src[g.idx(x - 2, y, z)] : pc;
                sum = sum + pF + pB;
            }
            dst[c] = (sum - h2 * sc[c].w) * invDiag;
        });
    }

    // ---- 8. projection + solid walls ----
    forCells([&](u32 x, u32 y, u32 z, u32 c) {
        const f32 pc = p[c];
        const f32 pL = y > 0 ? p[g.idx(x, y - 1, z)] : pc;
        const f32 pR = y + 1 < ny ? p[g.idx(x, y + 1, z)] : pc;
        const f32 pD = z > 0 ? p[g.idx(x, y, z - 1)] : pc;
        const f32 pU = z + 1 < nz ? p[g.idx(x, y, z + 1)] : pc;
        Vec4 v = vel[c];
        v.y = v.y - (pR - pL) * halfInvH;
        v.z = v.z - (pU - pD) * halfInvH;
        if (is3D) {
            const f32 pB = x > 0 ? p[g.idx(x - 1, y, z)] : pc;
            const f32 pF = x + 1 < nx ? p[g.idx(x + 1, y, z)] : pc;
            v.x = v.x - (pF - pB) * halfInvH;
        } else {
            v.x = 0.0f;
        }
        if (y == 0 || y + 1 == ny) {
            v.y = 0.0f;
        }
        if (z == 0 || z + 1 == nz) {
            v.z = 0.0f;
        }
        if (is3D && (x == 0 || x + 1 == nx)) {
            v.x = 0.0f;
        }
        vel[c] = v;
    });

    advanceClock(time_, preciseTime_, dt);
    stats_.maxDivergenceBefore = maxDivBefore;
}

void CpuFluidSim::computeStats() noexcept {
    CYN_TRACE_SCOPE("CyNebyr.CpuFluidSim.computeStats");
    const Grid g{nx_, ny_, nz_, desc_.cellSize, 1.0f / desc_.cellSize, desc_.is3D()};
    const f32 halfInvH = 0.5f * g.invH;
    FluidStats s = stats_;
    s.maxSpeed = 0.0f;
    s.totalDensity = 0.0f;
    s.maxTemperature = 0.0f;
    s.totalFuel = 0.0f;
    s.maxDivergenceAfter = 0.0f;
    s.finite = true;
    for (u32 z = 0; z < nz_; ++z) {
        for (u32 y = 0; y < ny_; ++y) {
            for (u32 x = 0; x < nx_; ++x) {
                const u32 c = g.idx(x, y, z);
                const Vec4 v = velocity_[c];
                const Vec4 sc = scalars_[c];
                s.finite = s.finite && cyskalyr::isFinite(v.x) && cyskalyr::isFinite(v.y) && cyskalyr::isFinite(v.z) &&
                           cyskalyr::isFinite(sc.x) && cyskalyr::isFinite(sc.y) && cyskalyr::isFinite(sc.z) &&
                           cyskalyr::isFinite(pressure_[c]);
                s.maxSpeed = cyskalyr::max(s.maxSpeed, cyskalyr::sqrt(v.y * v.y + v.z * v.z + v.x * v.x));
                s.totalDensity += sc.x;
                s.maxTemperature = cyskalyr::max(s.maxTemperature, sc.y);
                s.totalFuel += sc.z;
                // Residual of the projection (interior cells, 2 cells away from the solid walls
                // whose normal velocity is enforced explicitly after the projection).
                if (y > 1 && z > 1 && y + 2 < ny_ && z + 2 < nz_ && (!g.is3D || (x > 1 && x + 2 < nx_))) {
                    f32 sum = (velocity_[g.idx(x, y + 1, z)].y - velocity_[g.idx(x, y - 1, z)].y) +
                              (velocity_[g.idx(x, y, z + 1)].z - velocity_[g.idx(x, y, z - 1)].z);
                    if (g.is3D) {
                        sum += velocity_[g.idx(x + 1, y, z)].x - velocity_[g.idx(x - 1, y, z)].x;
                    }
                    s.maxDivergenceAfter = cyskalyr::max(s.maxDivergenceAfter, cyskalyr::abs(sum * halfInvH - aux_[c].w));
                }
            }
        }
    }
    stats_ = s;
}

Vec3 CpuFluidSim::sampleVelocity(const Vec3& simPos) const noexcept {
    if (cells_ == 0) {
        return {};
    }
    // Same mapping as cynSampleFluidVelocity (ForcesAndNoise.slang): g = (p - origin) * invH - 0.5.
    const Grid g{nx_, ny_, nz_, desc_.cellSize, 1.0f / desc_.cellSize, desc_.is3D()};
    const Vec4 v = sampleField(g, velocity_.data(), simPos - desc_.origin);
    return {v.x, v.y, v.z};
}

Vec4 CpuFluidSim::sampleScalars(const Vec3& simPos) const noexcept {
    if (cells_ == 0) {
        return {};
    }
    const Grid g{nx_, ny_, nz_, desc_.cellSize, 1.0f / desc_.cellSize, desc_.is3D()};
    return sampleField(g, scalars_.data(), simPos - desc_.origin);
}

gpu::GpuFluidGridDesc packFluidGridDesc(const FluidGridDesc& d, f32 dt, f32 time, const Quat& rotation) noexcept {
    const Vec3 down = downOf(d, rotation);
    gpu::GpuFluidGridDesc g{};
    g.dims = {d.dimX, d.dimY, d.dimZ, d.is3D() ? 1u : 0u};
    g.cellDt = {d.cellSize, dt, 1.0f / d.cellSize, time};
    g.dissipation = {d.velocityDissipation, d.densityDissipation, d.temperatureDissipation, d.fuelDissipation};
    g.buoyancy = {d.densityWeight, d.temperatureLift, d.ambientTemperature, d.vorticity};
    g.combustion = {d.ignitionTemperature, d.burnRate, d.heatRelease, d.smokePerFuel};
    g.gridOrigin = {d.origin.x, d.origin.y, d.origin.z, d.expansion};
    const u32 sources = d.sources.size() < gpu::CYN_FLUID_MAX_SOURCES ? static_cast<u32>(d.sources.size())
                                                                      : gpu::CYN_FLUID_MAX_SOURCES;
    g.solver = {(d.jacobiIterations + 1u) / 2u * 2u, d.maccormack, sources, 0u};
    g.gravity = {down.x, down.y, down.z, d.maxVelocity};
    return g;
}

void packFluidSources(const FluidGridDesc& d, std::vector<gpu::GpuFluidSource>& out) {
    out.clear();
    for (const FluidSource& s : d.sources) {
        if (out.size() == gpu::CYN_FLUID_MAX_SOURCES) {
            break;
        }
        gpu::GpuFluidSource g{};
        g.positionRadius = {s.position.x, s.position.y, s.position.z, s.radius};
        g.velocity = {s.velocity.x, s.velocity.y, s.velocity.z, s.velocityRate};
        g.densityTempFuel = {s.densityRate, s.temperature, s.fuelRate, s.temperatureRate};
        g.pulse = {s.enabled != 0 ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f};
        out.push_back(g);
    }
    if (out.empty()) {
        out.push_back(gpu::GpuFluidSource{}); // never bind an empty buffer
    }
}

Vec3 blackbodyRGB(f32 kelvin) noexcept {
    const f32 u = cyskalyr::clamp(kelvin, 1000.0f, 40000.0f) / 100.0f;
    const f32 r = u <= 66.0f ? 1.0f : cyskalyr::saturate(1.29293618606f * cyskalyr::pow(u - 60.0f, -0.1332047592f));
    const f32 g = u <= 66.0f ? cyskalyr::saturate(0.39008157876f * cyskalyr::log(u) - 0.63184144378f)
                             : cyskalyr::saturate(1.12989086089f * cyskalyr::pow(u - 60.0f, -0.0755148492f));
    const f32 b = u >= 66.0f ? 1.0f : (u <= 19.0f ? 0.0f : cyskalyr::saturate(0.54320678911f * cyskalyr::log(u - 10.0f) - 1.19625408914f));
    return {r, g, b};
}

Vec3 fireEmission(f32 temperature, f32 scale) noexcept {
    if (temperature <= 0.05f) {
        return {};
    }
    const f32 kelvin = 800.0f + temperature * 1200.0f;
    const f32 k = kelvin / 1000.0f;
    return blackbodyRGB(kelvin) * (k * k * k * k * 0.05f * scale);
}

} // namespace cynebyr
