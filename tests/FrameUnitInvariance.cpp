// Frame and unit invariance (migration phase 2, step 2): scenes simulated at a9c5750 (CyNebyr in its former
// frame, OpenXR's +X right / +Y up / -Z forward, metres) and now (Cyngine's +X forward, +Y right, +Z up,
// left-handed, cm) must give the same particles and the same fluid.
//
// The references below were recorded at a9c5750 (fingerprint tool of the port, CYN_FP_DUMP) and converted
// once, exactly: new (x, y, z) = (-old z, old x, old y) * 100, i.e. cyskalyr::pointFromFrame(kOpenXrFrame, p);
// fluid cell (i, j, k) of the old grid (nx, ny, nz) is cell (nz - 1 - k, i, j) of the new one. The scenes
// are the converted ones of TestScenes.h; the fire grid is the one of FluidSimRegression.cpp.
//
// Tolerance. Both runs are the same physical experiment; they differ only by rounding: every length is
// multiplied by 100 (not a power of two), operations run on permuted axes, sums of neighbours in another
// order. Measured on every particle and every cell of these scenes when this test was written (Windows,
// MSVC): 0.009 cm on positions, 0.006 cm/s on velocities, 0.0055 cm/s on fluid velocities, 1.9e-4 on
// densities and temperatures. The tolerances are 10 to 20 times those: 0.1 cm, 0.1 cm/s, 0.1 cm/s and 2e-3.
// A unit, axis or handedness error moves these values by centimetres to metres.

#include "TestHarness.h"
#include "TestScenes.h"
#include "../src/core/Prelude.h"

#include "cynebyr/CyNebyr.h"

#include <map>
#include <string>

using namespace cynebyr;

namespace {

constexpr double kPositionTolerance = 0.1; // cm
constexpr double kVelocityTolerance = 0.1; // cm/s
constexpr double kScalarTolerance = 2e-3;  // density, temperature

struct ParticleRef {
    u32 id;
    double position[3];
    double velocity[3];
};

struct FluidRef {
    u32 x, y, z;
    double velocity[3];
    float density;
    float temperature;
};

// Ballistic emitter, 300 frames.
// Recorded from cpu.ballistic.local.scalar.csv: id, position (simulation space), velocity; cm, cm/s.
constexpr ParticleRef kBallistic[] = {
    {0u, {-568.752527, 53.0376673, -1510.1902}, {-53.8882732, 27.9011041, -599.079895}},
    {62u, {819.257259, -279.81596, -2055.31883}, {83.3749533, -6.24530017, -652.310324}},
    {125u, {-562.052488, 129.275382, -1466.06417}, {-54.8441947, 35.2305233, -593.868494}},
    {187u, {571.634007, 757.526493, -1242.68026}, {59.4922245, 100.858319, -568.254471}},
    {250u, {186.468458, -237.405276, -1419.2522}, {17.6514223, 0.410631206, -590.49921}},
    {312u, {-251.294971, 951.711369, -1887.73842}, {-23.0655149, 110.502148, -634.681273}},
    {375u, {-33.2259685, 308.15022, -1272.10217}, {-2.66025662, 48.8962144, -584.715652}},
    {437u, {-259.627509, -784.48267, -1474.40481}, {-24.2758736, -50.3610313, -596.132135}},
};
// Sparks emitter (curl noise, vortex, attractor, drag, plane collision), 300 frames.
// Recorded from cpu.sparks.scalar.t1.csv: id, position (simulation space), velocity; cm, cm/s.
constexpr ParticleRef kSparks[] = {
    {9549u, {-206.721139, -60.2309108, 13.1793797}, {-337.899232, 152.521551, -337.060332}},
    {12103u, {120.242381, 589.600229, 59.696269}, {585.522413, 259.354639, -671.211815}},
    {13081u, {-51.695019, -32.6256067, 0}, {117.243242, 14.286755, 377.557945}},
    {13857u, {73.8165498, -94.1966951, 50.4734457}, {-138.967311, 0.738116167, -355.366588}},
    {14522u, {16.554904, 38.5366499, 440.112543}, {-180.611575, 96.0082412, -31.7275345}},
    {15141u, {13.1359637, 2.75571998, 408.78582}, {-135.275197, 142.956901, 63.0190849}},
    {15761u, {-181.545043, -12.7357259, 21.434246}, {-272.592378, 32.3953032, -299.973512}},
    {16380u, {-28.758654, 84.6778154, 235.743022}, {-131.927025, 325.757146, 517.498636}},
};
// Debris emitter (InitCone), 300 frames.
// Recorded from cpu.debris.scalar.csv: id, position (simulation space), velocity; cm, cm/s.
constexpr ParticleRef kDebris[] = {
    {400u, {1633.89816, -337.078238, -2804.59671}, {547.67561, -112.986934, -2411.99684}},
    {500u, {2113.31501, -1201.98851, -2630.38807}, {708.372879, -402.901983, -2353.60279}},
    {600u, {748.989058, 2727.39506, -2570.43381}, {251.058125, 914.209461, -2333.50639}},
    {700u, {-71.3401854, 2395.71266, -2410.65369}, {-23.9129618, 803.033257, -2279.94881}},
    {800u, {-715.711308, 372.623992, 308.108783}, {-727.842283, 378.939652, -211.666536}},
    {900u, {-155.888045, -328.312874, -178.155494}, {-158.530319, -333.877659, -706.172323}},
    {1000u, {447.917414, -138.401771, 471.098042}, {455.509186, -140.747631, -45.9146917}},
    {1100u, {-256.478524, -210.02264, -44.0102011}, {-260.825634, -213.582158, -569.753551}},
};
// 3D fire grid, 60 steps.
// Recorded from fluid.3d.24x32x24.t1.fluid.csv (old grid 24x32x24): new cell (x, y, z), velocity (cm/s), density, temperature.
constexpr FluidRef kFluid3D[] = {
    {11u, 12u, 3u, {1.54524092, -1.54524632, 74.6019125}, 1.71578705f, 2.33481407f},
    {10u, 10u, 6u, {-10.9765053, -10.9763756, 45.8505213}, 0.831029654f, 1.26616561f},
    {12u, 14u, 8u, {3.41378562, 16.3475931, 12.8600791}, 0.0534627251f, 0.0809627697f},
    {11u, 12u, 9u, {-3.63666639, 3.63666378, 22.6636052}, 0.0715586916f, 0.0975155309f},
    {11u, 12u, 20u, {-0.0474337459, 0.047431991, 0.613679085}, 2.77133886e-25f, 5.0251263e-25f},
};
// 2D fire grid (now dimX == 1), 60 steps.
// Recorded from fluid.2d.32x48.t1.fluid.csv (old grid 32x48x1): new cell (x, y, z), velocity (cm/s), density, temperature.
constexpr FluidRef kFluid2D[] = {
    {0u, 16u, 2u, {-0, -4.29165736, 52.1874666}, 1.57596755f, 2.24018073f},
    {0u, 14u, 5u, {-0, -11.1740462, 57.2917759}, 1.62442005f, 2.08498383f},
    {0u, 18u, 7u, {-0, 26.2276828, 16.2229806}, 0.324618101f, 0.468732476f},
    {0u, 16u, 9u, {-0, 4.89862747, 25.9605348}, 0.105131395f, 0.14633061f},
    {0u, 16u, 20u, {-0, 0.318073388, 3.57669964}, 5.32810276e-18f, 9.89440362e-18f},
};

// 300 frames at 60 Hz, scalar kernels, one thread: the run of the fingerprint tool.
void runEmitter(const char* name, const VfxEmitter& e, const ParticleRef* refs, std::size_t count) {
    CpuParticleSim sim;
    CpuSimConfig cfg;
    cfg.simd = SimdLevel::Scalar;
    VfxEventRecorder recorder(1 << 18);
    cfg.events = &recorder;
    CHECK(sim.initialize(e, cfg).isOk());
    EmitterSpawnState spawn;
    for (u32 fr = 0; fr < 300; ++fr) {
        CpuStepContext ctx;
        ctx.dt = 1.0f / 60.0f;
        ctx.tick = fr;
        ctx.spawnCount = advanceSpawnTimeline(e, spawn, ctx.dt, 1.0f);
        ctx.time = spawn.time;
        ctx.spawnBaseId = spawn.nextParticleId;
        spawn.nextParticleId += ctx.spawnCount;
        sim.step(ctx);
    }
    std::map<u32, u32> slot;
    for (u32 i = 0; i < sim.aliveCount(); ++i) {
        slot[sim.particleId(i)] = i;
    }
    double worstP = 0.0;
    double worstV = 0.0;
    for (std::size_t r = 0; r < count; ++r) {
        const auto it = slot.find(refs[r].id);
        CHECK_MSG(it != slot.end(), std::string(name) + ": particle " + std::to_string(refs[r].id) + " missing");
        if (it == slot.end()) {
            continue;
        }
        const Vec3 p = sim.position(it->second);
        const Vec3 v = sim.velocity(it->second);
        const double pc[3] = {p.x, p.y, p.z};
        const double vc[3] = {v.x, v.y, v.z};
        for (int c = 0; c < 3; ++c) {
            worstP = std::max(worstP, std::fabs(pc[c] - refs[r].position[c]));
            worstV = std::max(worstV, std::fabs(vc[c] - refs[r].velocity[c]));
        }
    }
    std::printf("    %-10s worst %.3g cm, %.3g cm/s over %zu particles\n", name, worstP, worstV, count);
    CHECK_MSG(worstP <= kPositionTolerance, std::string(name) + " position " + std::to_string(worstP));
    CHECK_MSG(worstV <= kVelocityTolerance, std::string(name) + " velocity " + std::to_string(worstV));
}

// The fire grid of FluidSimRegression.cpp (dims in the new axes), 60 steps.
FluidGridDesc fireGrid(u32 nx, u32 ny, u32 nz) {
    FluidGridDesc d;
    d.name = "Fire";
    d.dimX = nx;
    d.dimY = ny;
    d.dimZ = nz;
    d.cellSize = 10.0f;
    d.origin = {-10.0f * static_cast<f32>(nx), 0.0f, 0.0f};
    d.jacobiIterations = 40;
    FluidSource s;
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

void runFluid(const char* name, const FluidGridDesc& d, const FluidRef* refs, std::size_t count) {
    CpuFluidSim sim;
    CHECK(sim.initialize(d).isOk());
    for (u32 i = 0; i < 60; ++i) {
        sim.step(1.0f / 60.0f);
    }
    double worstV = 0.0;
    double worstS = 0.0;
    for (std::size_t r = 0; r < count; ++r) {
        const FluidRef& f = refs[r];
        const std::size_t c = f.x + static_cast<std::size_t>(d.dimX) * (f.y + static_cast<std::size_t>(d.dimY) * f.z);
        const Vec4 v = sim.velocity()[c];
        const Vec4 s = sim.scalars()[c];
        worstV = std::max({worstV, std::fabs(v.x - f.velocity[0]), std::fabs(v.y - f.velocity[1]),
                           std::fabs(v.z - f.velocity[2])});
        worstS = std::max({worstS, std::fabs(double(s.x) - f.density), std::fabs(double(s.y) - f.temperature)});
    }
    std::printf("    %-10s worst %.3g cm/s, %.3g (density / temperature) over %zu cells\n", name, worstV, worstS, count);
    CHECK_MSG(worstV <= kVelocityTolerance, std::string(name) + " velocity " + std::to_string(worstV));
    CHECK_MSG(worstS <= kScalarTolerance, std::string(name) + " scalars " + std::to_string(worstS));
}

} // namespace

TEST_CASE("particles: same trajectories as in the former frame and unit") {
    runEmitter("ballistic", cyntest::makeBallisticEmitter(SimSpace::Local), kBallistic, std::size(kBallistic));
    runEmitter("sparks", cyntest::makeSparksEmitter(), kSparks, std::size(kSparks));
    runEmitter("debris", cyntest::makeDebrisEmitter(SimTarget::Cpu), kDebris, std::size(kDebris));
}

TEST_CASE("fluids: same fields as in the former frame and unit (3D, and 2D now in the Y-Z plane)") {
    runFluid("fire 3D", fireGrid(24, 24, 32), kFluid3D, std::size(kFluid3D));
    runFluid("fire 2D", fireGrid(1, 32, 48), kFluid2D, std::size(kFluid2D));
}

int main() { return cyntest::runAll("frame_unit_invariance"); }
