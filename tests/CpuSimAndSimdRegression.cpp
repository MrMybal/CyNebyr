// Jalon 1: CPU SIMD simulator regression.
//  * bit-exact parity of every available SIMD level vs scalar
//  * determinism 1 thread == N threads
//  * zero heap allocation inside CpuParticleSim::step() and VfxWorld::tick()
//  * events (spawn / death / collision, budgets), IVfxPhysicsCollision hook, SpawnFromEvents
//  * Floating Origin at 10^8 km, LOD / culling / budgets, ribbons, hot reload, readback ring

#include "TestHarness.h"
#include "TestScenes.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <map>
#include <new>

using namespace cynebyr;

// ---- Global allocation counter (replaces operator new for the whole test executable) ---------
namespace {
std::atomic<bool> gCountAllocs{false};
std::atomic<u64> gAllocs{0};
} // namespace

void* operator new(std::size_t n) {
    if (gCountAllocs.load(std::memory_order_relaxed)) {
        gAllocs.fetch_add(1, std::memory_order_relaxed);
    }
    if (void* p = std::malloc(n == 0 ? 1 : n)) {
        return p;
    }
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return operator new(n); }
void* operator new(std::size_t n, std::align_val_t a) {
    if (gCountAllocs.load(std::memory_order_relaxed)) {
        gAllocs.fetch_add(1, std::memory_order_relaxed);
    }
    const std::size_t al = static_cast<std::size_t>(a);
#if defined(_MSC_VER)
    if (void* p = _aligned_malloc(n == 0 ? al : n, al)) {
        return p;
    }
#else
    if (void* p = std::aligned_alloc(al, (n + al - 1) / al * al)) {
        return p;
    }
#endif
    throw std::bad_alloc();
}
void* operator new[](std::size_t n, std::align_val_t a) { return operator new(n, a); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept {
#if defined(_MSC_VER)
    _aligned_free(p);
#else
    std::free(p);
#endif
}
void operator delete[](void* p, std::align_val_t a) noexcept { operator delete(p, a); }
void operator delete(void* p, std::size_t, std::align_val_t a) noexcept { operator delete(p, a); }
void operator delete[](void* p, std::size_t, std::align_val_t a) noexcept { operator delete(p, a); }

namespace {

struct RunResult {
    std::vector<std::vector<u32>> streams; // raw bits of every stream (alive range)
    std::vector<VfxEvent> events;
    u32 alive = 0;
    u64 totalCollisions = 0;
    u64 totalKilled = 0;
    u64 totalSpawned = 0;
};

class CountingSink final : public IVfxEventSink {
public:
    void onVfxEvents(std::span<const VfxEvent> events) override {
        for (const VfxEvent& e : events) {
            ++count[static_cast<u32>(e.type) & 7u];
        }
    }
    u64 count[8]{};
};

RunResult runSparks(SimdLevel level, IJobSystem* jobs, u32 frames, u32 grain = 2048) {
    const VfxEmitter e = cyntest::makeSparksEmitter();
    CpuParticleSim sim;
    CpuSimConfig cfg;
    cfg.simd = level;
    cfg.jobs = jobs;
    cfg.grain = grain;
    VfxEventRecorder recorder(1 << 17);
    cfg.events = &recorder;
    CHECK(sim.initialize(e, cfg).isOk());
    CHECK(sim.simdLevel() == level);
    EmitterSpawnState spawn;
    RunResult r;
    for (u32 f = 0; f < frames; ++f) {
        CpuStepContext ctx;
        ctx.dt = 1.0f / 60.0f;
        ctx.tick = f;
        ctx.spawnCount = advanceSpawnTimeline(e, spawn, ctx.dt, 1.0f);
        ctx.time = spawn.time;
        ctx.spawnBaseId = spawn.nextParticleId;
        spawn.nextParticleId += ctx.spawnCount;
        sim.step(ctx);
        r.totalCollisions += sim.stats().collisions;
        r.totalKilled += sim.stats().killed;
        r.totalSpawned += sim.stats().spawned;
    }
    r.alive = sim.aliveCount();
    for (u32 st = 0; st < sim.layout().streamCount(); ++st) {
        std::vector<u32> bits(r.alive);
        // Locate attribute/component of stream `st`.
        for (const AttributeInfo& info : kAttributeInfos) {
            if (!sim.layout().has(info.id)) {
                continue;
            }
            const u32 first = sim.layout().stream(info.id);
            if (st >= first && st < first + info.components) {
                const std::span<const f32> s = sim.stream(info.id, st - first);
                for (u32 i = 0; i < r.alive; ++i) {
                    bits[i] = std::bit_cast<u32>(s[i]);
                }
            }
        }
        r.streams.push_back(std::move(bits));
    }
    r.events = recorder.events();
    return r;
}

bool sameEvents(const std::vector<VfxEvent>& a, const std::vector<VfxEvent>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].type != b[i].type || a[i].particleId != b[i].particleId || a[i].tick != b[i].tick ||
            std::memcmp(&a[i].position, &b[i].position, sizeof(Vec3)) != 0 ||
            std::memcmp(&a[i].velocity, &b[i].velocity, sizeof(Vec3)) != 0) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE("every available SIMD level is bit-exact with the scalar reference") {
    const RunResult ref = runSparks(SimdLevel::Scalar, nullptr, 240);
    CHECK(ref.alive > 1000);
    CHECK(ref.totalCollisions > 100);
    CHECK(ref.totalKilled > 1000);
    const SimdLevel levels[] = {SimdLevel::Sse2, SimdLevel::Avx2, SimdLevel::Avx512, SimdLevel::Neon, SimdLevel::Sve};
    u32 tested = 0;
    for (const SimdLevel l : levels) {
        if (!isSimdLevelAvailable(l)) {
            std::printf("    %-7.*s : not available on this CPU/build (skipped)\n", static_cast<int>(toString(l).size()),
                        toString(l).data());
            continue;
        }
        ++tested;
        const RunResult r = runSparks(l, nullptr, 240);
        bool same = r.alive == ref.alive && r.streams == ref.streams;
        CHECK_MSG(same, std::string("stream mismatch at level ") + std::string(toString(l)));
        CHECK_MSG(sameEvents(r.events, ref.events), std::string("event mismatch at level ") + std::string(toString(l)));
        std::printf("    %-7.*s : bit-exact (%u particles, %zu events)\n", static_cast<int>(toString(l).size()),
                    toString(l).data(), r.alive, r.events.size());
    }
    CHECK(tested >= 1);
}

TEST_CASE("vectorised curl noise is bit-exact with noise::curl on every SIMD level") {
    VfxEmitter e;
    e.capacity = 10007; // not a multiple of any lane count -> exercises the scalar tails
    e.seed = 3;
    e.add(SpawnBurst{0.0f, 10007u, 0.0f, 1u});
    e.add(InitBox{{-37.0f, 5.0f, 120.0f}, {900.0f, 700.0f, 1500.0f}}); // negative & large coordinates
    e.add(InitLifetime{100.0f, 100.0f});
    e.add(CurlNoise3D{1.7f, 1.3f, {0.2f, -0.45f, 0.1f}});
    const SimdLevel levels[] = {SimdLevel::Scalar, SimdLevel::Sse2, SimdLevel::Avx2, SimdLevel::Avx512,
                                SimdLevel::Neon, SimdLevel::Sve};
    for (const SimdLevel l : levels) {
        if (!isSimdLevelAvailable(l)) {
            continue;
        }
        CpuParticleSim sim;
        CpuSimConfig cfg;
        cfg.simd = l;
        CHECK(sim.initialize(e, cfg).isOk());
        CpuStepContext ctx;
        ctx.dt = 1.0f / 60.0f;
        ctx.spawnCount = 10007;
        sim.step(ctx); // spawn (no update on the spawn frame)
        ctx.spawnCount = 0;
        ctx.time = 2.75f;
        sim.step(ctx);
        const CurlNoise3D& c = *e.graph.find<CurlNoise3D>();
        const f32 sdt = c.strength * ctx.dt;
        const Vec3 scroll = c.scroll * ctx.time;
        u32 mismatches = 0;
        // Exact reference: spawn positions from an emitter without the curl module (same seed and
        // init modules -> same positions), then noise::curl evaluated on them.
        CpuParticleSim ref;
        VfxEmitter noUpdate = e;
        noUpdate.graph.modules().pop_back(); // drop CurlNoise3D: positions stay at spawn
        CHECK(ref.initialize(noUpdate, cfg).isOk());
        CpuStepContext rctx;
        rctx.spawnCount = 10007;
        ref.step(rctx);
        std::map<u32, Vec3> spawnPos;
        for (u32 i = 0; i < ref.aliveCount(); ++i) {
            spawnPos[ref.particleId(i)] = ref.position(i);
        }
        for (u32 i = 0; i < sim.aliveCount(); ++i) {
            const Vec3 p = spawnPos[sim.particleId(i)];
            const Vec3 cv = noise::curl({p.x * c.frequency + scroll.x, p.y * c.frequency + scroll.y,
                                         p.z * c.frequency + scroll.z});
            const Vec3 expected{0.0f + cv.x * sdt, 0.0f + cv.y * sdt, 0.0f + cv.z * sdt};
            const Vec3 got = sim.velocity(i);
            mismatches += std::memcmp(&expected, &got, sizeof(Vec3)) != 0 ? 1u : 0u;
        }
        CHECK_MSG(mismatches == 0u, std::string(toString(l)) + ": " + std::to_string(mismatches) + " mismatches");
    }
}

TEST_CASE("determinism: 1 thread == N threads (bitwise streams and events)") {
    ThreadPoolJobSystem pool(8);
    const SimdLevel best = bestSimdLevel();
    const RunResult serial = runSparks(best, nullptr, 180, 256);
    const RunResult threaded = runSparks(best, &pool, 180, 256);
    const RunResult threaded2 = runSparks(best, &pool, 180, 1024);
    CHECK(serial.alive == threaded.alive && serial.streams == threaded.streams);
    CHECK(serial.streams == threaded2.streams);
    CHECK(sameEvents(serial.events, threaded.events));
    CHECK(sameEvents(serial.events, threaded2.events));
}

TEST_CASE("zero heap allocation inside step() (serial and thread pool)") {
    ThreadPoolJobSystem pool(6);
    for (IJobSystem* jobs : {static_cast<IJobSystem*>(nullptr), static_cast<IJobSystem*>(&pool)}) {
        const VfxEmitter e = cyntest::makeSparksEmitter();
        CpuParticleSim sim;
        CpuSimConfig cfg;
        cfg.jobs = jobs;
        cfg.grain = 512;
        CountingSink sink;
        cfg.events = &sink;
        SimpleShapeCollision physics;
        physics.addSphere({0.0, 2.0, 0.0}, 0.5f);
        cfg.physics = &physics;
        VfxEmitter withPhysics = e;
        withPhysics.add(PhysicsCollision{});
        CHECK(sim.initialize(withPhysics, cfg).isOk());
        EmitterSpawnState spawn;
        auto stepOnce = [&](u32 f) {
            CpuStepContext ctx;
            ctx.tick = f;
            ctx.spawnCount = advanceSpawnTimeline(withPhysics, spawn, ctx.dt, 1.0f);
            ctx.time = spawn.time;
            ctx.spawnBaseId = spawn.nextParticleId;
            spawn.nextParticleId += ctx.spawnCount;
            sim.step(ctx);
        };
        for (u32 f = 0; f < 30; ++f) {
            stepOnce(f);
        }
        gAllocs = 0;
        gCountAllocs = true;
        for (u32 f = 30; f < 230; ++f) {
            stepOnce(f);
        }
        gCountAllocs = false;
        CHECK_MSG(gAllocs.load() == 0, "allocations during step(): " + std::to_string(gAllocs.load()));
        CHECK(sim.aliveCount() > 1000);
        CHECK(sink.count[static_cast<u32>(VfxEventType::Death)] > 0);
    }
}

TEST_CASE("zero heap allocation inside VfxWorld::tick() with CPU + GPU emitters") {
    CountingSink sink;
    VfxWorldConfig cfg;
    cfg.events = &sink;
    VfxWorld world(cfg);
    VfxSystem sys = cyntest::makeFireworkSystem();
    VfxEmitter gpuSparks = cyntest::makeSparksEmitter(100000, SimTarget::Gpu);
    gpuSparks.name = "GpuSparks";
    sys.addEmitter(gpuSparks);
    const VfxInstanceHandle a = world.spawn(sys, {10.0, 0.0, 0.0});
    const VfxInstanceHandle b = world.spawn(sys, {-10.0, 0.0, 5.0});
    CHECK(a.valid() && b.valid() && !(a == b));
    world.setCamera(VfxCamera{.position = {0.0, 2.0, -20.0}});
    for (int i = 0; i < 10; ++i) {
        world.tick(1.0f / 60.0f);
    }
    gAllocs = 0;
    gCountAllocs = true;
    for (int i = 0; i < 120; ++i) {
        world.tick(1.0f / 60.0f);
    }
    gCountAllocs = false;
    CHECK_MSG(gAllocs.load() == 0, "allocations during tick(): " + std::to_string(gAllocs.load()));
    CHECK(world.gpuFrames().size() == 2);
    CHECK(world.stats().cpuEmitters == 4);
}

TEST_CASE("events: spawn / death / collision counts and per-frame budgets") {
    const RunResult r = runSparks(SimdLevel::Scalar, nullptr, 200);
    u64 spawn = 0;
    u64 death = 0;
    u64 col = 0;
    for (const VfxEvent& e : r.events) {
        spawn += e.type == VfxEventType::Spawn ? 1u : 0u;
        death += e.type == VfxEventType::Death ? 1u : 0u;
        if (e.type == VfxEventType::Collision) {
            ++col;
            CHECK(e.impactSpeed >= 0.5f);
            CHECK(e.normal.y == 1.0f);
        }
    }
    CHECK(spawn == r.totalSpawned);
    CHECK(death == r.totalKilled);
    CHECK(col > 0 && col <= r.totalCollisions);

    // Budget: at most 5 death events per frame.
    VfxEmitter e = cyntest::makeSparksEmitter();
    std::get<EmitEventOnDeath>(*std::find_if(e.graph.modules().begin(), e.graph.modules().end(), [](const VfxModule& m) {
        return moduleType(m) == ModuleType::EmitEventOnDeath;
    })).maxPerFrame = 5;
    CpuParticleSim sim;
    CHECK(sim.initialize(e, {}).isOk());
    EmitterSpawnState spawnState;
    u32 dropped = 0;
    for (u32 f = 0; f < 150; ++f) {
        CpuStepContext ctx;
        ctx.tick = f;
        ctx.spawnCount = advanceSpawnTimeline(e, spawnState, ctx.dt, 1.0f);
        ctx.spawnBaseId = spawnState.nextParticleId;
        spawnState.nextParticleId += ctx.spawnCount;
        sim.step(ctx);
        u32 deaths = 0;
        for (const VfxEvent& ev : sim.frameEvents()) {
            deaths += ev.type == VfxEventType::Death ? 1u : 0u;
        }
        CHECK(deaths <= 5u);
        dropped += sim.stats().eventsDropped;
    }
    CHECK(dropped > 0);
}

TEST_CASE("IVfxPhysicsCollision hook keeps particles outside physics shapes") {
    VfxEmitter e;
    e.name = "Rain";
    e.capacity = 4096;
    e.add(SpawnRate{2000.0f});
    e.add(InitBox{{0.0f, 6.0f, 0.0f}, {0.8f, 0.1f, 0.8f}});
    e.add(InitLifetime{3.0f, 3.0f});
    e.add(Gravity{});
    e.add(PhysicsCollision{0.2f, 0.1f, 0.0f, 0xFFFFFFFFu});
    e.add(EmitEventOnCollision{0.1f, 4096u});
    SimpleShapeCollision physics;
    const WorldPos instance{1000.0, 0.0, -500.0};
    physics.addSphere(instance + WorldPos{0.0, 2.0, 0.0}, 1.0f);
    physics.addHalfSpace({0.0f, 1.0f, 0.0f}, 0.0);
    CpuParticleSim sim;
    CpuSimConfig cfg;
    cfg.physics = &physics;
    CHECK(sim.initialize(e, cfg).isOk());
    EmitterSpawnState spawn;
    u64 collisions = 0;
    u64 events = 0;
    f32 worstPenetration = 0.0f;
    for (u32 f = 0; f < 180; ++f) {
        CpuStepContext ctx;
        ctx.tick = f;
        ctx.simOrigin = instance;
        ctx.spawnCount = advanceSpawnTimeline(e, spawn, ctx.dt, 1.0f);
        ctx.spawnBaseId = spawn.nextParticleId;
        spawn.nextParticleId += ctx.spawnCount;
        sim.step(ctx);
        collisions += sim.stats().collisions;
        events += sim.frameEvents().size();
        for (u32 i = 0; i < sim.aliveCount(); ++i) {
            const Vec3 p = sim.position(i);
            const f32 d = cyskalyr::length(p - Vec3{0.0f, 2.0f, 0.0f});
            worstPenetration = cyskalyr::max(worstPenetration, 1.0f - d);
            worstPenetration = cyskalyr::max(worstPenetration, -p.y);
        }
    }
    CHECK(collisions > 500);
    CHECK(events > 0);
    CHECK_MSG(worstPenetration <= 1e-3f, "penetration " + std::to_string(worstPenetration));
}

TEST_CASE("SpawnFromEvents: child emitter spawns from parent death events (CPU path)") {
    VfxWorld world;
    const VfxSystem sys = cyntest::makeFireworkSystem();
    const VfxInstanceHandle h = world.spawn(sys, {0.0, 0.0, 0.0});
    world.setCamera(VfxCamera{.position = {0.0, 0.0, -10.0}});
    u64 childSpawned = 0;
    u64 parentKilled = 0;
    for (int i = 0; i < 90; ++i) {
        world.tick(1.0f / 60.0f);
        parentKilled += world.cpuSimulator(h, 0)->stats().killed;
        childSpawned += world.cpuSimulator(h, 1)->stats().eventSpawned;
    }
    CHECK(parentKilled == 100u);
    CHECK(childSpawned == 300u);
    CHECK(world.cpuSimulator(h, 1)->aliveCount() == 300u);
}

TEST_CASE("Floating Origin: WorldSpace precision at 10^8 km matches a LocalSpace reference") {
    const WorldPos far{1.0e11, 2.5e10, -7.0e10}; // ~1.25e8 km from the absolute origin
    // Without a floating origin a float cannot even represent the instance position.
    const f32 naive = static_cast<f32>(far.x + 0.3);
    CHECK(std::fabs(static_cast<f64>(naive) - (far.x + 0.3)) > 1000.0);

    VfxSystem localSys("Local");
    localSys.addEmitter(cyntest::makeBallisticEmitter(SimSpace::Local));
    VfxSystem worldSys("World");
    worldSys.addEmitter(cyntest::makeBallisticEmitter(SimSpace::World));

    VfxWorld world;
    const VfxInstanceHandle hl = world.spawn(localSys, far);
    const VfxInstanceHandle hw = world.spawn(worldSys, far);
    world.setCamera(VfxCamera{.position = far + WorldPos{300.0, 10.0, -40.0}});
    CHECK(world.stats().rebases == 1u);
    CHECK(cyskalyr::distance(world.floatingOrigin(), far) < 400.0);

    auto maxError = [&]() {
        const CpuParticleSim* sl = world.cpuSimulator(hl, 0);
        const CpuParticleSim* sw = world.cpuSimulator(hw, 0);
        std::map<u32, WorldPos> ref;
        const WorldPos ol = world.simulationOrigin(hl, 0);
        const WorldPos ow = world.simulationOrigin(hw, 0);
        for (u32 i = 0; i < sl->aliveCount(); ++i) {
            ref[sl->particleId(i)] = cyskalyr::toWorld(sl->position(i), ol);
        }
        f64 worst = 0.0;
        u32 matched = 0;
        for (u32 i = 0; i < sw->aliveCount(); ++i) {
            const auto it = ref.find(sw->particleId(i));
            if (it != ref.end()) {
                worst = std::max(worst, cyskalyr::distance(it->second, cyskalyr::toWorld(sw->position(i), ow)));
                ++matched;
            }
        }
        CHECK(matched == sl->aliveCount());
        return worst;
    };

    for (int i = 0; i < 120; ++i) {
        world.tick(1.0f / 60.0f);
    }
    const f64 errNear = maxError();
    CHECK_MSG(errNear < 1e-3, "near-camera LWC error " + std::to_string(errNear) + " m");

    // Camera flies 3 km away: several rebases, particles shifted in float with exact deltas.
    for (int i = 0; i < 60; ++i) {
        world.setCamera(VfxCamera{.position = far + WorldPos{300.0 + 50.0 * i, 10.0, -40.0}});
        world.tick(1.0f / 60.0f);
    }
    CHECK(world.stats().rebases >= 2u);
    const f64 errFar = maxError();
    CHECK_MSG(errFar < 1e-2, "far LWC error " + std::to_string(errFar) + " m");
    // Coming back near the effect restores millimetre precision for new state.
    world.setCamera(VfxCamera{.position = far + WorldPos{5.0, 0.0, 0.0}});
    world.tick(1.0f / 60.0f);
    std::printf("    LWC error near = %.3g m, after 3 km flight = %.3g m, rebases = %u\n", errNear, errFar,
                world.stats().rebases);
}

TEST_CASE("LOD distances scale spawn rates; culling Pause / Kill / TickLowRate; budgets") {
    VfxSystem sys("Lod");
    VfxEmitter e;
    e.name = "Fountain";
    e.capacity = 100000;
    e.add(SpawnRate{1000.0f});
    e.add(InitLifetime{50.0f, 50.0f});
    e.lod.distances = {40.0f, 120.0f, 400.0f};
    e.lod.spawnRateScale = {1.0f, 0.5f, 0.25f, 0.0f};
    e.lod.maxDistance = 1000.0f;
    e.lod.cullBehavior = CullBehavior::Pause;
    sys.addEmitter(e);

    VfxWorld world;
    const VfxInstanceHandle h = world.spawn(sys, {0.0, 0.0, 0.0});
    world.setCamera(VfxCamera{.position = {200.0, 0.0, 0.0}}); // LOD 2
    for (int i = 0; i < 60; ++i) {
        world.tick(1.0f / 60.0f);
    }
    CHECK(world.emitterInfo(h, 0).lodLevel == 2u);
    const u32 alive = world.cpuSimulator(h, 0)->aliveCount();
    CHECK(alive >= 245u && alive <= 255u);
    CHECK(!world.emitterInfo(h, 0).collisions); // beyond disableCollisionDistance (150 m)

    world.setCamera(VfxCamera{.position = {5000.0, 0.0, 0.0}}); // culled -> Pause
    for (int i = 0; i < 60; ++i) {
        world.tick(1.0f / 60.0f);
    }
    CHECK(world.emitterInfo(h, 0).culled);
    CHECK(world.cpuSimulator(h, 0)->aliveCount() == alive);

    world.system(h)->emitters()[0].lod.cullBehavior = CullBehavior::Kill;
    world.tick(1.0f / 60.0f);
    CHECK(world.cpuSimulator(h, 0)->aliveCount() == 0u);

    world.system(h)->emitters()[0].lod.cullBehavior = CullBehavior::TickLowRate;
    world.system(h)->emitters()[0].lod.spawnRateScale = {1.0f, 1.0f, 1.0f, 1.0f};
    const u32 ticksBefore = world.emitterInfo(h, 0).tick;
    for (int i = 0; i < 60; ++i) {
        world.tick(1.0f / 60.0f);
    }
    const u32 lowRateTicks = world.emitterInfo(h, 0).tick - ticksBefore;
    CHECK(lowRateTicks >= 3u && lowRateTicks <= 5u); // every 0.25 s over 1 s

    // Frustum culling: a plane rejecting everything in front of the camera.
    world.system(h)->emitters()[0].lod.cullBehavior = CullBehavior::Pause;
    VfxCamera cam{{30.0, 0.0, 0.0}, {}}; // instance bounds sphere (r = 10 m) fully behind the plane
    for (Plane& p : cam.frustum.planes) {
        p = {{1.0f, 0.0f, 0.0f}, 0.0f}; // inside = x >= 0 (camera-relative): instance at x = -30 -> outside
    }
    world.setCamera(cam);
    world.tick(1.0f / 60.0f);
    CHECK(world.emitterInfo(h, 0).culled);

    // CPU budget: no spawning once the global budget is exhausted.
    VfxWorldConfig small;
    small.maxCpuParticles = 100;
    VfxWorld budgetWorld(small);
    sys.emitters()[0].lod.distances = {1e6f, 1e6f, 1e6f};
    const VfxInstanceHandle hb = budgetWorld.spawn(sys, {0.0, 0.0, 0.0});
    for (int i = 0; i < 60; ++i) {
        budgetWorld.tick(1.0f / 60.0f);
    }
    CHECK(budgetWorld.cpuSimulator(hb, 0)->aliveCount() < 150u);
}

TEST_CASE("CPU ribbons: grouped by RibbonId, ordered by ParticleId, camera-facing strips") {
    VfxEmitter e;
    e.name = "Trails";
    e.capacity = 512;
    e.add(SpawnRate{60.0f});
    e.add(InitVelocity{{2.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 0.0f}});
    e.add(InitLifetime{10.0f, 10.0f});
    e.add(InitRibbon{2u});
    e.add(BindRibbon{0u, 0.2f, 1.0f, 64u});
    CpuParticleSim sim;
    CHECK(sim.initialize(e, {}).isOk());
    CHECK(sim.layout().has(AttributeId::RibbonId));
    EmitterSpawnState spawn;
    for (u32 f = 0; f < 61; ++f) {
        CpuStepContext ctx;
        ctx.tick = f;
        ctx.spawnCount = advanceSpawnTimeline(e, spawn, ctx.dt, 1.0f);
        ctx.spawnBaseId = spawn.nextParticleId;
        spawn.nextParticleId += ctx.spawnCount;
        sim.step(ctx);
    }
    const u32 n = sim.aliveCount();
    CHECK(n >= 59u && n <= 61u);
    CpuRibbonBuilder builder;
    builder.reserve(512);
    std::vector<RibbonVertex> verts(1024);
    RibbonRange ranges[4];
    u32 rangeCount = 0;
    gAllocs = 0;
    gCountAllocs = true;
    const u32 written = builder.build(sim, *e.graph.find<BindRibbon>(), {0.0f, 0.0f, -10.0f}, verts, ranges, &rangeCount);
    gCountAllocs = false;
    CHECK(gAllocs.load() == 0);
    CHECK(rangeCount == 2u);
    CHECK(written == n * 2u);
    for (u32 r = 0; r < rangeCount; ++r) {
        for (u32 v = ranges[r].firstVertex; v + 2 < ranges[r].firstVertex + ranges[r].vertexCount; v += 2) {
            CHECK(verts[v + 2].u >= verts[v].u);                                        // monotonic along the ribbon
            CHECK_NEAR(cyskalyr::length(verts[v + 1].position - verts[v].position), 0.2f, 1e-4f); // width
        }
    }
}

TEST_CASE("hot reload: module values change without re-initialisation") {
    VfxEmitter e;
    e.capacity = 16;
    e.add(SpawnBurst{0.0f, 1u, 0.0f, 1u});
    e.add(InitLifetime{100.0f, 100.0f});
    e.add(Gravity{{0.0f, -10.0f, 0.0f}});
    CpuParticleSim sim;
    CHECK(sim.initialize(e, {}).isOk());
    CpuStepContext ctx;
    ctx.dt = 0.5f;
    ctx.spawnCount = 1;
    sim.step(ctx); // spawn
    ctx.spawnCount = 0;
    sim.step(ctx);
    CHECK_NEAR(sim.velocity(0).y, -5.0f, 1e-6);
    e.graph.find<Gravity>()->acceleration = {0.0f, 10.0f, 0.0f};
    sim.step(ctx);
    CHECK_NEAR(sim.velocity(0).y, 0.0f, 1e-6);
    // Topology change is detected (no crash, no update) until initialize() is called again.
    e.add(Drag{});
    sim.step(ctx);
    CHECK_NEAR(sim.velocity(0).y, 0.0f, 1e-6);
}

TEST_CASE("event readback ring: bounded, strongest impacts first, N-1 frames latency") {
    EventReadbackRing ring;
    ring.configure(3, 256, 16);
    CHECK(ring.latency() == 2u);
    std::vector<gpu::GpuVfxEvent> evs(100);
    for (u32 i = 0; i < 100; ++i) {
        evs[i] = {};
        evs[i].type = gpu::CYN_EVENT_COLLISION;
        evs[i].particleId = i;
        evs[i].velocitySpeed.w = static_cast<f32>(i);
    }
    VfxEventRecorder rec(64);
    ring.submit(10, evs, 3);
    CHECK(ring.drain(10, rec) == 0u);
    CHECK(ring.drain(11, rec) == 0u);
    gAllocs = 0;
    gCountAllocs = true;
    CHECK(ring.drain(12, rec) == 16u);
    gCountAllocs = false;
    CHECK(gAllocs.load() == 0);
    CHECK(rec.events().size() == 16u);
    bool strongest = true;
    for (const VfxEvent& e : rec.events()) {
        strongest = strongest && e.impactSpeed >= 84.0f;
    }
    CHECK(strongest);
    CHECK(ring.budgetDropped() == 84u);
    CHECK(ring.gpuDropped() == 3u);
}

CYN_TEST_MAIN("cynebyr_cpu_sim_simd")
