// Jalon 3: Eulerian smoke / fire solver regression (CPU reference).
//  * 3D and 2D stability over 500 frames: no NaN / Inf, bounded speed, density and temperature
//  * projection keeps the divergence under control (residual << pre-projection divergence)
//  * combustion (fuel -> heat + smoke), buoyant plume rises, vorticity confinement adds swirl
//  * MacCormack variant stable, determinism 1 thread == N threads, zero allocation in step()
//  * fluid -> particle coupling through VfxWorld (embers carried by the plume)
//  * blackbody emission, GPU descriptor packing

#include "TestHarness.h"
#include "TestScenes.h"
#include "../src/core/Prelude.h"

#include <cysokl/types/Random.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <new>

using namespace cynebyr;

namespace {
std::atomic<bool> gCount{false};
std::atomic<u64> gAllocs{0};
} // namespace

void* operator new(std::size_t n) {
    if (gCount.load(std::memory_order_relaxed)) {
        gAllocs.fetch_add(1, std::memory_order_relaxed);
    }
    if (void* p = std::malloc(n == 0 ? 1 : n)) {
        return p;
    }
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace {

// dimX == 1: 2D grid (Y-Z plane). Lengths in cm, Z up.
FluidGridDesc fireGrid(u32 nx, u32 ny, u32 nz) {
    FluidGridDesc d;
    d.name = "Fire";
    d.dimX = nx;
    d.dimY = ny;
    d.dimZ = nz;
    d.cellSize = 10.0f;
    d.origin = {-10.0f * static_cast<f32>(nx), 0.0f, 0.0f}; // min corner: the grid spans x in [-nx * h, 0]
    d.jacobiIterations = 40;
    FluidSource s;
    // Centred in x (half a cell on a 2D grid) and in y, 30 cm above the floor.
    s.position = {nx > 1 ? 5.0f * static_cast<f32>(nx) : 5.0f, 5.0f * static_cast<f32>(ny), 30.0f};
    s.radius = 35.0f;
    s.velocity = {0.0f, 0.0f, 100.0f};
    s.velocityRate = 3.0f;
    s.densityRate = 3.0f;
    s.temperature = 2.0f;
    s.temperatureRate = 5.0f;
    s.fuelRate = 2.0f;
    d.sources.push_back(s);
    return d;
}

// Density-weighted mean height (z, cm) of the smoke.
f32 smokeHeight(const CpuFluidSim& sim) {
    const FluidGridDesc& d = sim.desc();
    f64 wsum = 0.0;
    f64 zsum = 0.0;
    for (u32 c = 0; c < sim.cellCount(); ++c) {
        const u32 z = c / (d.dimX * d.dimY);
        const f32 rho = sim.scalars()[c].x;
        wsum += rho;
        zsum += rho * (static_cast<f64>(z) + 0.5) * d.cellSize;
    }
    return wsum > 0.0 ? static_cast<f32>(zsum / wsum) : 0.0f;
}

f64 totalVorticity(const CpuFluidSim& sim) {
    // |curl| in 2D (Y-Z plane, dimX == 1) from central differences of the velocity field.
    const FluidGridDesc& d = sim.desc();
    f64 sum = 0.0;
    for (u32 z = 1; z + 1 < d.dimZ; ++z) {
        for (u32 y = 1; y + 1 < d.dimY; ++y) {
            const auto v = sim.velocity();
            const f32 dvz = v[z * d.dimY + y + 1].z - v[z * d.dimY + y - 1].z;
            const f32 dvy = v[(z + 1) * d.dimY + y].y - v[(z - 1) * d.dimY + y].y;
            sum += std::fabs(dvz - dvy);
        }
    }
    return sum;
}

} // namespace

TEST_CASE("3D smoke + fire: 500 stable frames, bounded fields, controlled divergence") {
    CpuFluidSim sim;
    ThreadPoolJobSystem pool(8);
    CHECK(sim.initialize(fireGrid(32, 32, 48), &pool).isOk());
    CHECK(sim.desc().is3D());
    f32 worstResidualRatio = 0.0f;
    f32 maxT = 0.0f;
    bool burned = false;
    for (int f = 0; f < 500; ++f) {
        sim.step(1.0f / 60.0f);
        if (f % 25 == 24) {
            sim.computeStats();
            const FluidStats& s = sim.stats();
            CHECK_MSG(s.finite, "NaN/Inf at frame " + std::to_string(f));
            CHECK(s.maxSpeed <= sim.desc().maxVelocity + 0.1f);
            CHECK(s.totalDensity > 0.0f && s.totalDensity < 1.0e6f);
            if (s.maxDivergenceBefore > 1e-3f) {
                worstResidualRatio = cyskalyr::max(worstResidualRatio, s.maxDivergenceAfter / s.maxDivergenceBefore);
            }
            maxT = cyskalyr::max(maxT, s.maxTemperature);
            burned = burned || s.maxTemperature > 2.05f; // combustion heats beyond the source target
        }
    }
    sim.computeStats();
    std::printf("    3D 32x32x48: density %.1f, max T %.2f, max |v| %.2f cm/s, div before %.3f after %.3f (worst ratio %.3f)\n",
                sim.stats().totalDensity, maxT, sim.stats().maxSpeed, sim.stats().maxDivergenceBefore,
                sim.stats().maxDivergenceAfter, worstResidualRatio);
    CHECK(worstResidualRatio < 0.5f);
    CHECK(burned);
    CHECK(smokeHeight(sim) > 120.0f); // buoyant plume rose well above the burner (30 cm)
}

TEST_CASE("2D smoke 128x128: 500 stable frames, rising plume, MacCormack variant stable") {
    for (const u32 mc : {0u, 1u}) {
        CpuFluidSim sim;
        FluidGridDesc d = fireGrid(1, 128, 128);
        d.cellSize = 5.0f;
        d.origin = {-5.0f, 0.0f, 0.0f};
        d.sources[0].position = {2.5f, 320.0f, 40.0f};
        d.maccormack = mc;
        CHECK(sim.initialize(d).isOk());
        CHECK(!sim.desc().is3D());
        for (int f = 0; f < 500; ++f) {
            sim.step(1.0f / 60.0f);
        }
        sim.computeStats();
        CHECK(sim.stats().finite);
        CHECK(sim.stats().maxSpeed <= d.maxVelocity + 0.1f);
        CHECK(sim.stats().maxDivergenceAfter < sim.stats().maxDivergenceBefore);
        CHECK(smokeHeight(sim) > 100.0f);
        for (const Vec4& v : sim.velocity()) {
            CHECK(v.x == 0.0f);
            if (v.x != 0.0f) {
                break;
            }
        }
        std::printf("    2D 128x128 %s: height %.2f cm, max |v| %.2f, div after %.4f\n",
                    mc != 0 ? "MacCormack" : "semi-Lagrangian", smokeHeight(sim), sim.stats().maxSpeed,
                    sim.stats().maxDivergenceAfter);
    }
}

TEST_CASE("pressure projection removes the divergence of an arbitrary velocity field") {
    FluidGridDesc d;
    d.dimX = 32;
    d.dimY = 32;
    d.dimZ = 32;
    d.cellSize = 10.0f;
    d.velocityDissipation = d.densityDissipation = d.temperatureDissipation = d.fuelDissipation = 0.0f;
    d.temperatureLift = d.densityWeight = d.vorticity = 0.0f;
    d.jacobiIterations = 80;
    CpuFluidSim sim;
    CHECK(sim.initialize(d).isOk());
    cysokl::Pcg32 rng(9);
    // The same random field as before the change of frame: the former cells (a, b, c) are visited in
    // the former memory order and drawn (u, v, w) in m/s; the former cell (a, b, c) is the cell
    // (31 - c, a, b) and the former velocity (u, v, w) is (-w, u, v) * 100 cm/s.
    auto field = sim.velocityMutable();
    for (u32 c = 0; c < 32; ++c) {
        for (u32 b = 0; b < 32; ++b) {
            for (u32 a = 0; a < 32; ++a) {
                const f32 u = rng.nextFloat() * 2.0f - 1.0f;
                const f32 v = rng.nextFloat() * 2.0f - 1.0f;
                const f32 w = rng.nextFloat() * 2.0f - 1.0f;
                field[(31u - c) + a * 32u + b * 32u * 32u] = {-w * 100.0f, u * 100.0f, v * 100.0f, 0.0f};
            }
        }
    }
    sim.step(1e-4f); // negligible advection, one full projection
    sim.computeStats();
    std::printf("    random field: divergence %.2f -> %.3f\n", sim.stats().maxDivergenceBefore, sim.stats().maxDivergenceAfter);
    CHECK(sim.stats().maxDivergenceAfter < sim.stats().maxDivergenceBefore * 0.25f);
}

TEST_CASE("vorticity confinement adds swirl; combustion converts fuel into heat and smoke") {
    FluidGridDesc base = fireGrid(1, 64, 64);
    base.sources[0].position = {5.0f, 320.0f, 40.0f};
    FluidGridDesc noVort = base;
    noVort.vorticity = 0.0f;
    base.vorticity = 2.0f;
    CpuFluidSim a;
    CpuFluidSim b;
    CHECK(a.initialize(base).isOk());
    CHECK(b.initialize(noVort).isOk());
    for (int f = 0; f < 200; ++f) {
        a.step(1.0f / 60.0f);
        b.step(1.0f / 60.0f);
    }
    CHECK(totalVorticity(a) > totalVorticity(b));

    FluidGridDesc cold = base;
    cold.ignitionTemperature = 1.0e9f; // never ignites
    CpuFluidSim burning;
    CpuFluidSim inert;
    CHECK(burning.initialize(base).isOk());
    CHECK(inert.initialize(cold).isOk());
    for (int f = 0; f < 120; ++f) {
        burning.step(1.0f / 60.0f);
        inert.step(1.0f / 60.0f);
    }
    burning.computeStats();
    inert.computeStats();
    CHECK(burning.stats().totalFuel < inert.stats().totalFuel);
    CHECK(burning.stats().totalDensity > inert.stats().totalDensity);
    CHECK(burning.stats().maxTemperature > inert.stats().maxTemperature);
}

TEST_CASE("determinism (1 thread == N threads) and zero allocation in step()") {
    ThreadPoolJobSystem pool(6);
    CpuFluidSim s1;
    CpuFluidSim s2;
    const FluidGridDesc d = fireGrid(20, 20, 30);
    CHECK(s1.initialize(d).isOk());
    CHECK(s2.initialize(d, &pool).isOk());
    for (int f = 0; f < 30; ++f) {
        s1.step(1.0f / 60.0f);
        s2.step(1.0f / 60.0f);
    }
    CHECK(std::memcmp(s1.velocity().data(), s2.velocity().data(), s1.cellCount() * sizeof(Vec4)) == 0);
    CHECK(std::memcmp(s1.scalars().data(), s2.scalars().data(), s1.cellCount() * sizeof(Vec4)) == 0);
    CHECK(std::memcmp(s1.pressure().data(), s2.pressure().data(), s1.cellCount() * sizeof(f32)) == 0);
    gAllocs = 0;
    gCount = true;
    for (int f = 0; f < 20; ++f) {
        s2.step(1.0f / 60.0f);
    }
    gCount = false;
    CHECK_MSG(gAllocs.load() == 0, std::to_string(gAllocs.load()) + " allocations");
    FluidGridDesc hot = d;
    hot.sources[0].fuelRate = 0.0f;
    s2.setDesc(hot);
    CHECK(s2.desc().sources[0].fuelRate == 0.0f);
}

TEST_CASE("fluid -> particle coupling: embers are carried up by the plume (VfxWorld)") {
    auto runEmbers = [](f32 couplingStrength) {
        VfxSystem sys = cyntest::makeSmokeAndFireSystem(SimTarget::Cpu, 20);
        sys.findEmitter("Embers")->graph.find<SampleFluidVelocity>()->strength = couplingStrength;
        VfxWorld world;
        const VfxInstanceHandle h = world.spawn(sys, {0.0, 50000.0, 0.0});
        world.setCamera(VfxCamera{.position = {600.0, 50000.0, 100.0}});
        for (int f = 0; f < 150; ++f) {
            world.tick(1.0f / 60.0f);
        }
        const CpuParticleSim* sim = world.cpuSimulator(h, 0);
        f64 z = 0.0;
        for (u32 i = 0; i < sim->aliveCount(); ++i) {
            z += sim->position(i).z;
        }
        CHECK(world.cpuFluid(h, 0) != nullptr);
        return sim->aliveCount() > 0 ? z / sim->aliveCount() : 0.0;
    };
    const f64 coupled = runEmbers(3.0f);
    const f64 uncoupled = runEmbers(0.0f);
    std::printf("    mean ember height: coupled %.2f cm, uncoupled %.2f cm\n", coupled, uncoupled);
    CHECK(coupled > uncoupled + 10.0);
}

TEST_CASE("blackbody emission and GPU descriptor packing") {
    const Vec3 c1500 = blackbodyRGB(1500.0f);
    const Vec3 c6600 = blackbodyRGB(6600.0f);
    const Vec3 c12000 = blackbodyRGB(12000.0f);
    CHECK(c1500.x > c1500.y && c1500.y > c1500.z);
    CHECK(c6600.x > 0.95f && c6600.y > 0.9f);
    CHECK(c12000.z >= c12000.x);
    CHECK(fireEmission(0.0f, 1.0f).x == 0.0f);
    CHECK(fireEmission(2.0f, 1.0f).x > fireEmission(1.0f, 1.0f).x);

    const FluidGridDesc d = fireGrid(8, 16, 24);
    const gpu::GpuFluidGridDesc g = packFluidGridDesc(d, 0.016f, 1.5f);
    CHECK(g.dims.x == 8u && g.dims.y == 16u && g.dims.z == 24u && g.dims.w == 1u);
    CHECK(g.cellDt.z == 1.0f / 10.0f &&g.cellDt.y == 0.016f && g.cellDt.w == 1.5f);
    CHECK(g.solver.x == 40u && g.solver.z == 1u);
    std::vector<gpu::GpuFluidSource> src;
    packFluidSources(d, src);
    CHECK(src.size() == 1 && src[0].positionRadius.w == 35.0f && src[0].pulse.x == 1.0f);
}

CYN_TEST_MAIN("cynebyr_fluid_sim")
