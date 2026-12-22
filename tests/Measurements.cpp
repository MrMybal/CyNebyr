#include "../src/core/TraceSession.h"
// CyNebyr measurements (CYNEBYR_BUILD_MEASUREMENTS=ON):
//   * 50k particles on the CPU SIMD simulator (each available level, 1 thread and the thread pool)
//   * 64^3 fluid grid on the CPU reference solver
//   * 1M particles GPU (generated Slang kernels, Vulkan timestamps) + 64^3 GPU fluid (when the
//     VulkanRunner is built, i.e. CYNEBYR_BUILD_GPU_TESTS / CYNEBYR_BUILD_MEASUREMENTS)
// Prints a Markdown table (copied into docs/Validation.md). Always exits 0 unless a run fails.

#include "TestScenes.h"
#include "../src/core/Prelude.h"

#if defined(CYNEBYR_HAS_VULKAN_RUNNER)
#include "cynebyr/vulkan/GpuSimulation.h"
#include "cynebyr/vulkan/VulkanRunner.h"
#endif

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>

using namespace cynebyr;
using Clock = std::chrono::steady_clock;

namespace {

f64 msSince(Clock::time_point t0) { return std::chrono::duration<f64, std::milli>(Clock::now() - t0).count(); }

// Steady-state emitter: ~50k alive particles (rate x mean lifetime).
VfxEmitter steadyEmitter(u32 capacity, f32 rate, SimTarget target) {
    VfxEmitter e = cyntest::makeSparksEmitter(capacity, target);
    e.name = "Steady";
    std::get<SpawnRate>(e.graph[0]).rate = rate;
    std::get<SpawnBurst>(e.graph[1]).count = 0;
    // Long-lived particles, generous kill box -> alive count dominated by rate * lifetime.
    *e.graph.find<InitLifetime>() = InitLifetime{1.5f, 2.5f};
    *e.graph.find<KillBox>() = KillBox{{-1e6f, -1e6f, -1e6f}, {1e6f, 1e6f, 1e6f}, 0u};
    for (VfxModule& m : e.graph.modules()) {
        if (auto* d = std::get_if<EmitEventOnDeath>(&m)) {
            d->maxPerFrame = 256;
        } else if (auto* s = std::get_if<EmitEventOnSpawn>(&m)) {
            s->maxPerFrame = 256;
        } else if (auto* c = std::get_if<EmitEventOnCollision>(&m)) {
            c->maxPerFrame = 256;
        }
    }
    return e;
}

void cpuParticles() {
    std::printf("\n### CPU SIMD — 50k particles (sparks graph: 8 forces/curves + plane collision + events)\n\n");
    std::printf("| SIMD level | threads | alive | ms / step |\n|---|---|---|---|\n");
    const VfxEmitter e = steadyEmitter(65536, 25000.0f, SimTarget::Cpu);
    ThreadPoolJobSystem pool(0);
    for (const SimdLevel l : {SimdLevel::Scalar, SimdLevel::Sse2, SimdLevel::Avx2, SimdLevel::Avx512, SimdLevel::Neon,
                              SimdLevel::Sve}) {
        if (!isSimdLevelAvailable(l)) {
            continue;
        }
        for (IJobSystem* jobs : {static_cast<IJobSystem*>(nullptr), static_cast<IJobSystem*>(&pool)}) {
            CpuParticleSim sim;
            CpuSimConfig cfg;
            cfg.simd = l;
            cfg.jobs = jobs;
            cfg.grain = 4096;
            if (!sim.initialize(e, cfg)) {
                std::exit(1);
            }
            EmitterSpawnState spawn;
            auto stepOnce = [&](u32 f) {
                CpuStepContext ctx;
                ctx.tick = f;
                ctx.spawnCount = advanceSpawnTimeline(e, spawn, ctx.dt, 1.0f);
                ctx.time = spawn.time;
                ctx.spawnBaseId = spawn.nextParticleId;
                spawn.nextParticleId += ctx.spawnCount;
                sim.step(ctx);
            };
            u32 f = 0;
            for (; f < 150; ++f) { // reach steady state (~2 s)
                stepOnce(f);
            }
            const auto t0 = Clock::now();
            constexpr u32 kSteps = 100;
            for (u32 i = 0; i < kSteps; ++i) {
                stepOnce(f++);
            }
            std::printf("| %.*s | %u | %u | %.3f |\n", static_cast<int>(toString(l).size()), toString(l).data(),
                        jobs == nullptr ? 1u : pool.workerCount(), sim.aliveCount(), msSince(t0) / kSteps);
        }
    }
}

void cpuFluid() {
    std::printf("\n### CPU reference fluid — 64^3 smoke + fire (30 Jacobi iterations)\n\n");
    std::printf("| threads | ms / step |\n|---|---|\n");
    const VfxSystem sys = cyntest::makeSmokeAndFireSystem(SimTarget::Cpu, 64);
    FluidGridDesc d = sys.fluids()[0];
    d.dimZ = 64; // cube: trim the 1.5x height (Z) of the scene grid
    ThreadPoolJobSystem pool(0);
    for (IJobSystem* jobs : {static_cast<IJobSystem*>(nullptr), static_cast<IJobSystem*>(&pool)}) {
        CpuFluidSim sim;
        if (!sim.initialize(d, jobs)) {
            std::exit(1);
        }
        for (int i = 0; i < 5; ++i) {
            sim.step(1.0f / 60.0f);
        }
        const auto t0 = Clock::now();
        constexpr int kSteps = 20;
        for (int i = 0; i < kSteps; ++i) {
            sim.step(1.0f / 60.0f);
        }
        std::printf("| %u | %.2f |\n", jobs == nullptr ? 1u : pool.workerCount(), msSince(t0) / kSteps);
    }
}

// The usual case of a game: many effects, none of them large.
void cpuManyEffects() {
    std::printf("\n### CPU — a world of 400 effects of 500 particles\n\n");
    std::printf("| threads | alive | ms / tick |\n|---|---|---|\n");
    VfxSystem sys("Small");
    VfxEmitter e = steadyEmitter(512, 0.0f, SimTarget::Cpu);
    std::get<SpawnBurst>(e.graph[1]) = SpawnBurst{0.0f, 500u, 0.0f, 1u};
    *e.graph.find<InitLifetime>() = InitLifetime{1000.0f, 1000.0f};
    sys.addEmitter(e);
    for (const u32 threads : {1u, 2u, 4u, 8u, 0u}) {
        ThreadPoolJobSystem pool(threads);
        VfxWorldConfig cfg;
        cfg.jobs = &pool;
        VfxWorld world(cfg);
        for (u32 i = 0; i < 400; ++i) {
            (void)world.spawn(sys, {static_cast<f64>(i), 0.0, 0.0});
        }
        for (int i = 0; i < 20; ++i) {
            world.tick(1.0f / 60.0f);
        }
        const auto t0 = Clock::now();
        constexpr int kTicks = 100;
        for (int i = 0; i < kTicks; ++i) {
            world.tick(1.0f / 60.0f);
        }
        std::printf("| %u | %u | %.3f |\n", pool.workerCount(), world.stats().cpuAlive, msSince(t0) / kTicks);
    }
}

// An effect played again and again, eight at a time: spawn one, destroy the oldest.
void cpuSpawn() {
    std::printf("\n### CPU — starting an effect (spawn, destroy)\n\n");
    std::printf("| effect | copy of the system, us | validation, us | spawn + destroy, us | and one tick, us |\n|---|---|---|---|---|\n");
    struct Case {
        const char* name;
        VfxSystem system;
    };
    std::vector<Case> cases;
    for (const u32 capacity : {1024u, 20000u, 100000u}) {
        VfxSystem sys("Sparks");
        sys.addEmitter(steadyEmitter(capacity, 1000.0f, SimTarget::Cpu));
        cases.push_back({capacity == 1024u ? "1 024 particles" : capacity == 20000u ? "20 000 particles" : "100 000 particles", sys});
    }
    VfxSystem field("Field");
    VfxEmitter e = cyntest::makePlacedEmitter(3);
    VectorField3D& f = e.graph.find<VectorField>()->field;
    f.nx = f.ny = f.nz = 64;
    f.data.resize(64u * 64u * 64u);
    field.addEmitter(e);
    cases.push_back({"512 particles, vector field 64^3", field});
    cases.push_back({"firework (2 emitters)", cyntest::makeFireworkSystem(SimTarget::Cpu)});
    VfxSystem events("Events");
    events.addEmitter(cyntest::makeSparksEmitter(1024));
    cases.push_back({"1 024 particles, any number of events", events});
    for (const Case& c : cases) {
        const auto perCall = [](auto&& body) {
            const auto t0 = Clock::now();
            u32 n = 0;
            while (msSince(t0) < 150.0) {
                body();
                ++n;
            }
            return msSince(t0) * 1000.0 / n;
        };
        VfxWorld world;
        const f64 copy = perCall([&] { const VfxSystem s = c.system; });
        const f64 valid = perCall([&] { (void)validateSystem(c.system); });
        VfxInstanceHandle alive[8]{};
        u32 next = 0;
        const auto play = [&] {
            (void)world.destroy(alive[next % 8u]);
            alive[next++ % 8u] = world.spawn(c.system, {});
        };
        const f64 spawn = perCall(play);
        const f64 tick = perCall([&] {
            play();
            world.tick(1.0f / 60.0f);
        });
        std::printf("| %s | %.2f | %.2f | %.2f | %.2f |\n", c.name, copy, valid, spawn, tick);
    }
}

#if defined(CYNEBYR_HAS_VULKAN_RUNNER)
void gpuMeasurements() {
    vkr::VulkanRunner runner;
    vkr::RunnerConfig cfg;
    cfg.enableValidation = false; // timings without layers
    if (!runner.initialize(cfg)) {
        std::printf("\n(no Vulkan 1.3 device: GPU measurements skipped)\n");
        return;
    }
    vkr::SlangToolchain tc;
#if defined(CYNEBYR_SLANGC_PATH)
    tc.slangc = CYNEBYR_SLANGC_PATH;
#endif
    tc.includeDirs = {CYNEBYR_SHADERS_DIR, CYNEBYR_SHARED_INCLUDE_DIR};
    tc.cacheDir = std::filesystem::temp_directory_path() / "cynebyr_measure_cache";

    std::printf("\n### GPU (%s) — generated Slang kernels, Vulkan timestamps\n\n", runner.info().deviceName.c_str());
    std::printf("| workload | alive / cells | GPU ms / frame |\n|---|---|---|\n");
    VfxSystem sys("GpuMillion");
    sys.addEmitter(steadyEmitter(1u << 20, 500000.0f, SimTarget::Gpu));
    VfxWorld world;
    const VfxInstanceHandle h = world.spawn(sys, {0.0, 0.0, 0.0});
    world.setCamera(VfxCamera{.position = {1000.0, 0.0, 200.0}});
    vkr::GpuEmitterSimulation sim;
    const Status s = sim.initialize(runner, world.system(h)->emitters()[0], world.system(h), 0, tc);
    if (!s) {
        std::printf("GPU emitter init failed: %s\n", s.message().c_str());
        std::exit(1);
    }
    f64 total = 0.0;
    u32 measured = 0;
    for (int f = 0; f < 240; ++f) {
        world.tick(1.0f / 60.0f);
        runner.begin();
        runner.timestamp(0);
        for (const GpuEmitterFrame& frame : world.gpuFrames()) {
            sim.recordFrame(frame.constants);
        }
        runner.timestamp(1);
        if (!runner.submitAndWait()) {
            std::exit(1);
        }
        if (f >= 180) {
            total += runner.elapsedMs(0, 1);
            ++measured;
        }
    }
    std::array<u32, gpu::CYN_COUNTER_COUNT> counters{};
    (void)sim.readCounters(counters);
    std::printf("| 1M-capacity sparks (8 forces, curl noise, plane collision, events) | %u | %.3f |\n",
                counters[gpu::CYN_COUNTER_ALIVE_OUT], total / measured);

    const VfxSystem smoke = cyntest::makeSmokeAndFireSystem(SimTarget::Gpu, 64);
    FluidGridDesc d = smoke.fluids()[0];
    d.dimZ = 64; // cube: trim the 1.5x height (Z) of the scene grid
    vkr::GpuFluidSimulation fluid;
    if (!fluid.initialize(runner, d, tc)) {
        std::exit(1);
    }
    total = 0.0;
    for (int i = 0; i < 40; ++i) {
        runner.begin();
        runner.timestamp(0);
        fluid.recordStep(1.0f / 60.0f, static_cast<f32>(i) / 60.0f);
        runner.timestamp(1);
        if (!runner.submitAndWait()) {
            std::exit(1);
        }
        if (i >= 10) {
            total += runner.elapsedMs(0, 1);
        }
    }
    std::printf("| 64^3 smoke + fire grid (30 Jacobi iterations) | %u | %.3f |\n", d.cellCount(), total / 30.0);
}
#endif

} // namespace

int main(int argc, char** argv) {
    cynebyr::app::TraceSession traceSession;
    CYN_TRACE_SCOPE("CyNebyr.Application");
    std::printf("# CyNebyr measurements (best SIMD level: %.*s, %u logical cores)\n",
                static_cast<int>(toString(bestSimdLevel()).size()), toString(bestSimdLevel()).data(),
                cpuFeatures().logicalCores);
    if (argc > 1 && std::string_view(argv[1]) == "effects") { // only what many effects cost
        cpuManyEffects();
        cpuSpawn();
        return 0;
    }
    cpuParticles();
    cpuManyEffects();
    cpuSpawn();
    cpuFluid();
#if defined(CYNEBYR_HAS_VULKAN_RUNNER)
    gpuMeasurements();
#else
    std::printf("\n(VulkanRunner not built: GPU measurements skipped)\n");
#endif
    return 0;
}
