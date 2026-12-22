// Jalon 0 contracts: C++ <-> Slang layouts, deterministic PRNG, attribute layouts, curves/noise,
// module reflection, spawn timeline, gameplay parameters and .cynebyr round-trip.

#include "TestHarness.h"
#include "../src/core/Prelude.h"

#include "cynebyr/CyNebyr.h"

#include <cysokl/types/Random.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <limits>
#include <numeric>

using namespace cynebyr;

// ---- Compile-time contracts (C++ side of the Slang layouts) ----------------------------------
static_assert(sizeof(gpu::GpuFrameConstants) == 304);
static_assert(sizeof(gpu::GpuIndirectArgs) == 32);
static_assert(sizeof(gpu::GpuLightParticle) == 32);
static_assert(sizeof(gpu::GpuTlasInstance) == 64);
static_assert(sizeof(gpu::GpuVfxEvent) == 64);
static_assert(sizeof(gpu::GpuEventReadbackHeader) == 16);
static_assert(sizeof(gpu::GpuFluidGridDesc) == 128);
static_assert(sizeof(gpu::GpuFluidSource) == 64);
static_assert(sizeof(gpu::GpuVolumeRenderDesc) == 160);
static_assert(alignof(gpu::GpuFrameConstants) == 16);
static_assert(cyskalyr::pcgHash(0u) == 0x07bb2fe2u);
static_assert(cyskalyr::pcgHash(42u, 7u, 3u, 2u) == 0x0d05afeeu);
static_assert(AttributeLayout().streamCount() == 9u);

TEST_CASE("gpu shared structs are 16-byte multiples with stable offsets") {
    CHECK(offsetof(gpu::GpuFrameConstants, viewProj) == 96);
    CHECK(offsetof(gpu::GpuFrameConstants, eventSpawn) == 176);
    CHECK(offsetof(gpu::GpuFrameConstants, parentToSim) == 208);
    CHECK(offsetof(gpu::GpuFrameConstants, worldToSim) == 224);
    CHECK(offsetof(gpu::GpuFrameConstants, systemToSim) == 240);
    CHECK(offsetof(gpu::GpuFrameConstants, rotation) == 256);
    CHECK(offsetof(gpu::GpuFrameConstants, turn) == 272);
    CHECK(offsetof(gpu::GpuFrameConstants, eventTurn) == 288);
    CHECK(offsetof(gpu::GpuVfxEvent, particleId) == 52);
    CHECK(offsetof(gpu::GpuFluidGridDesc, gravity) == 112);
    CHECK(offsetof(gpu::GpuVolumeRenderDesc, params) == 144);
    CHECK(gpu::CYN_COUNTER_COUNT >= 11u);
    CHECK(gpu::CYN_BINDING_COUNT == 24u);
    CHECK(sizeof(gpu::GpuRenderConstants) == 256);
    CHECK(gpu::CYN_THREAD_GROUP_SIZE == 64u);
}

TEST_CASE("PCG32 stateless PRNG golden values (shared with Slang)") {
    CHECK(cyskalyr::pcgHash(0u) == 0x07bb2fe2u);
    CHECK(cyskalyr::pcgHash(1u) == 0xa8beea3cu);
    CHECK(cyskalyr::pcgHash(2u) == 0x7a7ecc88u);
    CHECK(cyskalyr::pcgHash(12345u) == 0xf45ead0eu);
    CHECK(cyskalyr::pcgHash(1u, 0u, 0u, 0u) == 0x01443b47u);
    CHECK(cyskalyr::pcgHash(42u, 7u, 3u, 2u) == 0x0d05afeeu);
    CHECK(cyskalyr::pcgHash(0xDEADBEEFu, 1000u, 60u, 5u) == 0xfa5dc32fu);

    double sum = 0.0;
    f32 lo = 1.0f;
    f32 hi = 0.0f;
    constexpr u32 kN = 200000;
    for (u32 i = 0; i < kN; ++i) {
        const f32 v = cyskalyr::unitFloat(cyskalyr::pcgHash(7u, i, 0u, 3u));
        sum += v;
        lo = cyskalyr::min(lo, v);
        hi = cyskalyr::max(hi, v);
    }
    CHECK(lo >= 0.0f && hi < 1.0f);
    CHECK_NEAR(sum / kN, 0.5, 0.005);
    // Streams are decorrelated: same particle, different stream -> different value.
    CHECK(cyskalyr::pcgHash(7u, 11u, 0u, 0u) != cyskalyr::pcgHash(7u, 11u, 0u, 1u));
    // Stateful PCG32 reference is deterministic as well.
    cysokl::Pcg32 a(1234u);
    cysokl::Pcg32 b(1234u);
    for (int i = 0; i < 100; ++i) {
        CHECK(a.nextU32() == b.nextU32());
    }
}

TEST_CASE("64-bit ids are stable FNV-1a hashes") {
    CHECK(cysokl::fnv1a64("") == 0xcbf29ce484222325ull);
    CHECK(cysokl::fnv1a64("a") == 0xaf63dc4c8601ec8cull);
    CHECK(makeEmitterId("Sparks") == makeEmitterId("Sparks"));
    CHECK(!(makeEmitterId("Sparks") == makeEmitterId("Smoke")));
}

TEST_CASE("attribute layout is minimal and SoA-ordered") {
    const AttributeLayout base;
    CHECK(base.has(AttributeId::Position) && base.has(AttributeId::ParticleId));
    CHECK(!base.has(AttributeId::Rotation) && !base.has(AttributeId::RibbonId));
    CHECK(base.stream(AttributeId::Position) == 0u);
    CHECK(base.stream(AttributeId::Velocity) == 3u);
    CHECK(base.stream(AttributeId::Age) == 6u);
    CHECK(base.stream(AttributeId::Lifetime) == 7u);
    CHECK(base.stream(AttributeId::ParticleId) == 8u);
    CHECK(base.stream(AttributeId::Color) == kInvalidStream);

    const AttributeLayout withColor(attrBit(AttributeId::Color) | attrBit(AttributeId::RibbonId));
    CHECK(withColor.streamCount() == 9u + 4u + 1u);
    CHECK(withColor.stream(AttributeId::Color) == 9u);
    CHECK(withColor.stream(AttributeId::RibbonId) == 13u);
    CHECK(withColor.bytesPerParticle() == 14u * 4u);
    CHECK(AttributeLayout::paddedCapacity(1) == 16u);
    CHECK(AttributeLayout::paddedCapacity(1000) == 1008u);
}

TEST_CASE("curves and gradients evaluate piecewise-linearly") {
    FloatCurve c;
    c.keyCount = 3;
    c.setKey(0, 0.0f, 0.0f).setKey(1, 0.5f, 2.0f).setKey(2, 1.0f, 1.0f);
    CHECK_NEAR(c.evaluate(-1.0f), 0.0f, 1e-6);
    CHECK_NEAR(c.evaluate(0.25f), 1.0f, 1e-6);
    CHECK_NEAR(c.evaluate(0.5f), 2.0f, 1e-6);
    CHECK_NEAR(c.evaluate(0.75f), 1.5f, 1e-6);
    CHECK_NEAR(c.evaluate(2.0f), 1.0f, 1e-6);
    CHECK_NEAR(FloatCurve::linear(1.0f, 0.0f).evaluate(0.25f), 0.75f, 1e-6);

    const ColorGradient g = ColorGradient::twoKeys(Vec4{1, 0, 0, 1}, Vec4{0, 0, 1, 0});
    const Vec4 mid = g.evaluate(0.5f);
    CHECK_NEAR(mid.x, 0.5f, 1e-6);
    CHECK_NEAR(mid.z, 0.5f, 1e-6);
    CHECK_NEAR(mid.w, 0.5f, 1e-6);
}

TEST_CASE("value noise derivatives and curl noise are consistent / divergence-free") {
    const Vec3 p{1.37f, -2.21f, 0.53f};
    const Vec4 n = noise::valueNoiseGrad(p);
    const f32 h = 1e-3f;
    const f32 ddx = (noise::valueNoiseGrad(p + Vec3{h, 0, 0}).x - noise::valueNoiseGrad(p - Vec3{h, 0, 0}).x) / (2 * h);
    const f32 ddy = (noise::valueNoiseGrad(p + Vec3{0, h, 0}).x - noise::valueNoiseGrad(p - Vec3{0, h, 0}).x) / (2 * h);
    CHECK_NEAR(n.y, ddx, 2e-2);
    CHECK_NEAR(n.z, ddy, 2e-2);
    CHECK(n.x >= -1.0f && n.x <= 1.0f);

    // Numerical divergence of the analytic curl is ~0.
    const f32 e = 2e-3f;
    const f32 div = (noise::curl(p + Vec3{e, 0, 0}).x - noise::curl(p - Vec3{e, 0, 0}).x +
                     noise::curl(p + Vec3{0, e, 0}).y - noise::curl(p - Vec3{0, e, 0}).y +
                     noise::curl(p + Vec3{0, 0, e}).z - noise::curl(p - Vec3{0, 0, e}).z) /
                    (2 * e);
    CHECK_NEAR(div, 0.0f, 5e-2);
    // Deterministic.
    CHECK(noise::curl(p) == noise::curl(p));
}

TEST_CASE("vector field samples trilinearly and clamps") {
    // A 1 m cube (100 cm); the field direction grows along +Y (cell index y), sampled along +Y.
    VectorField3D f;
    f.nx = f.ny = f.nz = 2;
    f.boundsMin = {-100, 0, 0};
    f.boundsMax = {0, 100, 100};
    f.data.assign(8, Vec3{0, 0, 0});
    for (u32 i = 0; i < 8; ++i) {
        f.data[i] = Vec3{0.0f, static_cast<f32>((i >> 1) & 1u), 0.0f};
    }
    CHECK_NEAR(f.sample({-50.0f, 25.0f, 50.0f}).y, 0.25f, 1e-6);
    CHECK_NEAR(f.sample({-50.0f, 500.0f, 50.0f}).y, 1.0f, 1e-6);
}

TEST_CASE("module reflection tables are complete") {
    for (u32 i = 0; i < static_cast<u32>(ModuleType::Count); ++i) {
        const auto t = static_cast<ModuleType>(i);
        const VfxModule m = makeModule(t);
        CHECK(moduleType(m) == t);
        ModuleType back{};
        CHECK(moduleTypeFromName(moduleName(t), back) && back == t);
        CHECK(moduleStage(m) == moduleStage(t));
    }
    CHECK(moduleStage(ModuleType::Gravity) == ModuleStage::Update);
    CHECK(moduleStage(ModuleType::BindLight) == ModuleStage::Render);
    CHECK(renderTypeOf(ModuleType::BindRibbon) == RenderType::Ribbon);
    CHECK((moduleWrites(VfxModule{InitRibbon{}}) & attrBit(AttributeId::RibbonId)) != 0);

    VfxModuleGraph g;
    g.add(BindSprite{});
    g.add(Gravity{});
    g.add(InitSphere{});
    g.add(SpawnRate{});
    g.add(Drag{});
    const std::vector<u32> order = g.executionOrder();
    CHECK(order.size() == 5);
    CHECK(order[0] == 3u); // Spawn
    CHECK(order[1] == 2u); // Init
    CHECK(order[2] == 1u); // Update (authoring order kept)
    CHECK(order[3] == 4u);
    CHECK(order[4] == 0u); // Render
}

TEST_CASE("spawn timeline: rate accumulator, bursts, delay, duration and loops") {
    VfxEmitter e;
    e.add(SpawnRate{10.0f});
    EmitterSpawnState s;
    u32 total = 0;
    for (int i = 0; i < 60; ++i) {
        total += advanceSpawnTimeline(e, s, 1.0f / 60.0f, 1.0f);
    }
    CHECK(total == 10u || total == 9u); // float accumulation over 60 steps
    s.reset();
    total = 0;
    for (int i = 0; i < 600; ++i) {
        total += advanceSpawnTimeline(e, s, 1.0f / 60.0f, 0.5f);
    }
    CHECK(total >= 49u && total <= 50u);

    VfxEmitter b;
    b.add(SpawnBurst{0.5f, 100u, 0.0f, 1u});
    b.add(SpawnBurst{0.0f, 7u, 1.0f, 3u});
    b.startDelay = 0.25f;
    EmitterSpawnState bs;
    total = 0;
    for (int i = 0; i < 400; ++i) {
        total += advanceSpawnTimeline(b, bs, 0.01f, 1.0f);
    }
    CHECK(total == 100u + 21u);

    VfxEmitter once;
    once.add(SpawnRate{100.0f});
    once.duration = 1.0f;
    once.looping = 0;
    EmitterSpawnState os;
    total = 0;
    for (int i = 0; i < 300; ++i) {
        total += advanceSpawnTimeline(once, os, 0.01f, 1.0f);
    }
    CHECK(total >= 99u && total <= 100u);
    CHECK(os.finished);

    VfxEmitter loop;
    loop.add(SpawnBurst{0.1f, 5u, 0.0f, 1u});
    loop.duration = 1.0f;
    loop.looping = 1;
    EmitterSpawnState ls;
    total = 0;
    for (int i = 0; i < 350; ++i) {
        total += advanceSpawnTimeline(loop, ls, 0.01f, 1.0f);
    }
    CHECK(total == 20u); // loops at 0.1, 1.1, 2.1, 3.1
}

// B15: the shots of a burst were counted one by one, however many there were.
TEST_CASE("B15: a burst repeated without end at a tiny interval costs nothing") {
    using Clock = std::chrono::steady_clock;
    VfxEmitter e;
    e.add(SpawnBurst{0.0f, 3u, 1.0e-9f, 0u});
    CHECK(validateEmitter(e).ok());
    bool warned = false;
    for (const GraphDiagnostic& d : validateEmitter(e).diagnostics) {
        warned = warned || d.code == "burst-interval";
    }
    CHECK(warned);
    const auto start = Clock::now();
    u32 perTick[3]{};
    const f32 intervals[3] = {1.0e-9f, 1.0e-6f, kMinBurstInterval};
    for (u32 k = 0; k < 3; ++k) {
        e.graph.find<SpawnBurst>()->interval = intervals[k];
        EmitterSpawnState s;
        for (int i = 0; i < 20; ++i) {
            perTick[k] = advanceSpawnTimeline(e, s, 1.0f / 60.0f, 1.0f);
        }
    }
    const f64 ms = std::chrono::duration<f64, std::milli>(Clock::now() - start).count();
    CHECK_MSG(ms < 20.0, std::to_string(ms) + " ms");
    CHECK_MSG(perTick[0] == perTick[2] && perTick[1] == perTick[2] && perTick[2] > 480u && perTick[2] < 520u, std::to_string(perTick[0]));
    if (ms < 20.0) { // endless before
        for (const f32 interval : {1.0e-30f, std::numeric_limits<f32>::denorm_min()}) {
            e.graph.find<SpawnBurst>()->interval = interval;
            EmitterSpawnState s;
            CHECK(advanceSpawnTimeline(e, s, 1.0e6f, 1.0f) == 0xFFFFFFFFu); // held at what the counter can say
        }
    }
    // More than 32 bits can count.
    VfxEmitter many;
    many.add(SpawnBurst{0.0f, 0xFFFFFFFFu, 0.01f, 0u});
    many.add(SpawnRate{1.0e12f});
    EmitterSpawnState s;
    CHECK(advanceSpawnTimeline(many, s, 1.0f, 1.0f) == 0xFFFFFFFFu);
}

// B16: of the loops a step goes through, only the first and the last one had their bursts.
TEST_CASE("B16: the bursts of every loop are fired, whatever the step") {
    VfxEmitter e;
    e.add(SpawnBurst{0.0f, 10u, 0.0f, 1u});
    e.duration = 0.1f;
    e.looping = 1;
    VfxEmitter several = e; // 3 shots in each loop, and a rate
    several.add(SpawnBurst{0.01f, 4u, 0.03f, 2u});
    several.add(SpawnRate{100.0f});
    for (const f32 dt : {1.0f / 120.0f, 0.05f, 0.25f, 0.5f, 1.49f, 2.99f}) {
        for (const f32 late : {0.0f, 2000.0f}) { // f64 beyond 1024 s
            EmitterSpawnState s;
            EmitterSpawnState t;
            s.time = t.time = late;
            s.burstsFired.fill(0);
            u32 total = 0;
            u32 mixed = 0;
            const int steps = static_cast<int>(2.99f / dt + 0.01f);
            for (int i = 0; i < steps; ++i) {
                total += advanceSpawnTimeline(e, s, dt, 1.0f);
                mixed += advanceSpawnTimeline(several, t, dt, 1.0f);
            }
            const f64 loops = std::floor((static_cast<f64>(steps) * static_cast<f64>(dt)) / 0.1 + 1.0e-3) + 1.0; // the one begun included
            CHECK_MSG(std::abs(static_cast<f64>(total) - 10.0 * loops) < 10.5,
                      std::to_string(dt) + " s: " + std::to_string(total) + " for " + std::to_string(10.0 * loops));
            CHECK_MSG(std::abs(static_cast<f64>(mixed) - 28.0 * loops) < 30.0,
                      std::to_string(dt) + " s: " + std::to_string(mixed) + " for " + std::to_string(28.0 * loops));
        }
    }
    // Loops too short to be counted.
    for (const f32 duration : {1.0e-9f, 1.0e-30f}) {
        e.duration = duration;
        EmitterSpawnState s;
        const u32 got = advanceSpawnTimeline(e, s, 1.0f, 1.0f);
        CHECK_MSG(got >= 99000u && got <= 101000u, std::to_string(got)); // 0.1 ms each
    }
}

// B21: an infinite rate passed for a good one, and killed the effect without a word.
namespace {

// The fields of a module as single numbers, in turn: gives `value` to the one numbered `which`, and says its name.
std::string poison(VfxModule& m, int which, f32 value) {
    std::string poisoned;
    visitModuleFields(m, [&](std::string_view name, auto& f) {
        using T = std::decay_t<decltype(f)>;
        const auto one = [&](f32& number) {
            if (which-- == 0) {
                number = value;
                poisoned = name;
            }
        };
        if constexpr (std::is_same_v<T, f32>) {
            one(f);
        } else if constexpr (std::is_same_v<T, Vec3> || std::is_same_v<T, Vec4>) {
            for (u32 k = 0; k < sizeof(T) / sizeof(f32); ++k) {
                one((&f.x)[k]);
            }
        } else if constexpr (std::is_same_v<T, FloatCurve>) {
            one(f.times[1]);
            one(f.values[1]);
        } else if constexpr (std::is_same_v<T, ColorGradient>) {
            one(f.times[1]);
            one(f.colors[1].y);
        } else if constexpr (std::is_same_v<T, VectorField3D>) {
            one(f.boundsMin.x);
            one(f.boundsMax.z);
        }
    });
    return poisoned;
}

VectorField3D smallField() {
    VectorField3D field;
    field.nx = field.ny = field.nz = 2;
    field.data.assign(8, Vec3{1.0f, 0.0f, 0.0f});
    return field;
}

} // namespace

TEST_CASE("B21: every setting of every module has to be a finite number") {
    const f32 inf = std::numeric_limits<f32>::infinity();
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    u32 settings = 0;
    for (u32 t = 0; t < static_cast<u32>(ModuleType::Count); ++t) {
        VfxModule good = makeModule(static_cast<ModuleType>(t));
        if (auto* vf = std::get_if<VectorField>(&good)) {
            vf->field = smallField();
        }
        for (int which = 0;; ++which) {
            VfxModule m = good;
            const std::string name = poison(m, which, inf);
            if (name.empty()) {
                break;
            }
            ++settings;
            for (const f32 value : {inf, -inf, nan}) {
                m = good;
                (void)poison(m, which, value);
                VfxEmitter e;
                e.graph.addModule(m);
                const GraphValidationResult r = validateEmitter(e);
                CHECK_MSG(!r.ok() && r.has("not-finite") && r.format().find("'" + name + "'") != std::string::npos,
                          std::string(moduleName(m)) + "." + name + " = " + std::to_string(value));
            }
        }
        VfxEmitter e;
        e.graph.addModule(good);
        CHECK_MSG(!validateEmitter(e).has("not-finite"), std::string(moduleName(good)));
    }
    CHECK_MSG(settings > 70u, std::to_string(settings));
}

TEST_CASE("B21: so do those of the emitters, of the fluids and of the parameters") {
    const f32 inf = std::numeric_limits<f32>::infinity();
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const auto refused = [](const auto& change) {
        VfxSystem sys("Bad");
        VfxEmitter& e = sys.addEmitter({});
        e.add(SpawnRate{10.0f});
        FluidGridDesc& f = sys.addFluid({});
        f.sources.push_back({});
        CHECK(validateSystem(sys).ok());
        change(sys, e, f);
        return validateSystem(sys).has("not-finite");
    };
    for (const f32 bad : {inf, nan}) {
        CHECK(refused([=](auto&, VfxEmitter& e, auto&) { e.duration = bad; }));
        CHECK(refused([=](auto&, VfxEmitter& e, auto&) { e.startDelay = bad; }));
        CHECK(refused([=](auto&, VfxEmitter& e, auto&) { e.localOffset.y = bad; }));
        CHECK(refused([=](auto&, VfxEmitter& e, auto&) { e.lod.spawnRateScale[1] = bad; }));
        CHECK(refused([=](auto&, VfxEmitter& e, auto&) { e.lod.lowRateInterval = bad; }));
        CHECK(refused([=](auto&, auto&, FluidGridDesc& f) { f.cellSize = bad; }));
        CHECK(refused([=](auto&, auto&, FluidGridDesc& f) { f.gravityDir.x = bad; }));
        CHECK(refused([=](auto&, auto&, FluidGridDesc& f) { f.sources[0].densityRate = bad; }));
        CHECK(refused([=](auto&, auto&, FluidGridDesc& f) { f.sources[0].velocity.z = bad; }));
        CHECK(refused([=](VfxSystem& s, auto&, auto&) { s.exposeParam("P", {0.0f, 0.0f, bad, 0.0f}); }));
    }
    // An infinite distance is a way to say never.
    const auto distances = [](f32 value) {
        return [value](auto&, VfxEmitter& e, auto&) {
            e.lod.distances = {value, value, value};
            e.lod.maxDistance = e.lod.disableCollisionDistance = e.lod.disableFluid3DDistance = e.boundsRadius = value;
        };
    };
    CHECK(!refused(distances(inf)));
    CHECK(refused(distances(nan)));
    // Nor can a game give one while the effect plays.
    VfxSystem sys("Live");
    sys.addEmitter({}).add(SpawnRate{10.0f});
    sys.exposeParam("Rate", {10.0f, 0.0f, 0.0f, 0.0f});
    sys.bindParam("Rate", "Emitter", 0u, "rate");
    CHECK(sys.setParam("Rate", {20.0f, 0.0f, 0.0f, 0.0f}).isOk());
    for (const f32 bad : {inf, nan}) {
        CHECK(!sys.setParam("Rate", {bad, 0.0f, 0.0f, 0.0f}).isOk());
        CHECK(sys.emitters()[0].graph.find<SpawnRate>()->rate == 20.0f && sys.params()[0].value.x == 20.0f);
        VfxModule m = SpawnRate{10.0f};
        CHECK(!setModuleField(m, "rate", {bad, 0.0f, 0.0f, 0.0f}) && std::get<SpawnRate>(m).rate == 10.0f);
        CHECK(setModuleField(m, "rate", {5.0f, bad, bad, bad})); // not read
    }
    // Whatever a game writes by itself, the count stays a count.
    VfxEmitter e;
    e.add(SpawnRate{inf});
    EmitterSpawnState s;
    CHECK(advanceSpawnTimeline(e, s, 0.1f, 0.0f) == 0u);
    e.graph.find<SpawnRate>()->rate = 10.0f;
    CHECK(advanceSpawnTimeline(e, s, 0.5f, 1.0f) == 5u);
}

TEST_CASE("B21: a vector field has to have a size") {
    for (u32 axis = 0; axis < 3; ++axis) {
        for (const f32 size : {0.0f, -10.0f}) {
            VectorField vf;
            vf.field = smallField();
            VfxEmitter e;
            CHECK(validateEmitter(e.add(vf)).ok());
            VectorField3D& field = e.graph.find<VectorField>()->field;
            (&field.boundsMax.x)[axis] = (&field.boundsMin.x)[axis] + size;
            CHECK(validateEmitter(e).has("vector-field"));
        }
    }
}

// B19: a burst whose time came while nothing could be born (budget reached, effect too far) was lost for good.
TEST_CASE("B19: a burst that does not come again waits, for as long as its particles would have lived") {
    constexpr f32 kStep = 1.0f / 60.0f;
    VfxEmitter once;
    once.add(InitLifetime{0.5f, 1.0f});
    once.add(SpawnBurst{0.1f, 20u, 0.0f, 1u});
    VfxEmitter shots = once;
    *shots.graph.find<SpawnBurst>() = SpawnBurst{0.1f, 5u, 0.05f, 4u};
    VfxEmitter brief = once; // over before the burst can be fired
    brief.duration = 0.2f;
    brief.looping = 0;
    VfxEmitter late = once;
    late.startDelay = 0.2f;
    const std::pair<const char*, const VfxEmitter*> all[] = {{"once", &once}, {"shots", &shots}, {"brief", &brief}, {"late", &late}};
    for (const auto& [which, e] : all) {
        for (const f32 age : {0.0f, 2000.0f}) { // f64 beyond 1024 s
            for (const int held : {0, 30, 60, 120}) { // steps
                VfxEmitter emitter = *e;
                emitter.startDelay += age;
                EmitterSpawnState s;
                s.time = age;
                u32 during = 0;
                u32 after = 0;
                for (int i = 0; i < held; ++i) {
                    during += advanceSpawnTimeline(emitter, s, kStep, 0.0f);
                }
                CHECK(during == 0u);
                const std::string name = std::string(which) + ", held for " + std::to_string(held) + " steps after " + std::to_string(age);
                CHECK_MSG(spawnTimelineOver(emitter, s) == (held == 120), name); // 1 s after the last shot at 0.3 s
                for (int i = 0; i < 60; ++i) {
                    after += advanceSpawnTimeline(emitter, s, kStep, 1.0f);
                }
                CHECK_MSG(after == (held == 120 ? 0u : 20u), name + ": " + std::to_string(after));
                CHECK_MSG(spawnTimelineOver(emitter, s), name);
            }
        }
    }
    // One that comes again goes on with its rhythm, without what it missed.
    VfxEmitter endless = once;
    *endless.graph.find<SpawnBurst>() = SpawnBurst{0.0f, 5u, 0.1f, 0u};
    VfxEmitter looping = once;
    looping.duration = 0.1f;
    looping.looping = 1;
    *looping.graph.find<SpawnBurst>() = SpawnBurst{0.0f, 5u, 0.0f, 1u};
    for (const VfxEmitter& e : {endless, looping}) {
        EmitterSpawnState s;
        for (int i = 0; i < 40; ++i) {
            CHECK(advanceSpawnTimeline(e, s, 0.025f, 0.0f) == 0u);
        }
        u32 after = 0;
        for (int i = 0; i < 40; ++i) {
            after += advanceSpawnTimeline(e, s, 0.025f, 1.0f);
        }
        CHECK_MSG(after >= 45u && after <= 55u, std::to_string(after));
    }
    // Shots that fall on the end of the emitter, however rounded.
    for (int tenths = 1; tenths < 40; ++tenths) {
        VfxEmitter e = once;
        e.looping = 0;
        e.duration = static_cast<f32>(tenths) * 0.1f;
        *e.graph.find<SpawnBurst>() = SpawnBurst{0.0f, 1u, 0.1f, static_cast<u32>(tenths) + 1u};
        for (const f32 scale : {0.0f, 1.0f}) {
            EmitterSpawnState s;
            u32 total = 0;
            for (int i = 0; i < 6 * tenths + 90; ++i) {
                total += advanceSpawnTimeline(e, s, kStep, scale);
            }
            CHECK_MSG(s.finished && spawnTimelineOver(e, s), std::to_string(tenths) + " shots at " + std::to_string(scale));
            CHECK_MSG(scale == 0.0f ? total == 0u : total + 1u >= static_cast<u32>(tenths) + 1u, std::to_string(total));
        }
    }
    // A step longer than the lives loses nothing.
    EmitterSpawnState s;
    CHECK(advanceSpawnTimeline(once, s, 5.0f, 1.0f) == 20u);
}

TEST_CASE("B19: a burst made smaller by the distance or the budget keeps a particle") {
    VfxEmitter e;
    e.add(SpawnBurst{0.0f, 1u, 0.0f, 1u});
    e.add(SpawnBurst{0.0f, 100u, 0.0f, 1u});
    e.add(SpawnBurst{0.0f, 0u, 0.0f, 1u});
    for (const f32 scale : {0.25f, 0.001f}) {
        EmitterSpawnState s;
        const u32 expected = scale == 0.25f ? 26u : 2u;
        const u32 got = advanceSpawnTimeline(e, s, 1.0f / 60.0f, scale);
        CHECK_MSG(got == expected, std::to_string(got) + " for " + std::to_string(expected));
    }
}

TEST_CASE("B15: the shots counted at once are those counted one by one") {
    u32 seed = 1u;
    const auto next = [&seed] { return static_cast<f32>(seed = seed * 1664525u + 1013904223u) / 4294967296.0f; };
    for (int run = 0; run < 3000; ++run) {
        SpawnBurst burst{next() * 0.3f, 1u, 0.0002f + next() * next() * 0.2f, run % 3 == 0 ? static_cast<u32>(next() * 50.0f) : 0u};
        if (run % 7 == 0) {
            burst.interval = 1.0f / 60.0f; // falls on the ticks
            burst.time = 0.0f;
        }
        VfxEmitter e;
        e.add(burst);
        EmitterSpawnState s;
        u32 fired = 0;
        for (int i = 0; i < 20; ++i) {
            const f32 dt = run % 2 == 0 ? 1.0f / 60.0f : next() * 0.1f + 0.0001f;
            const u32 got = advanceSpawnTimeline(e, s, dt, 1.0f);
            u32 expected = 0;
            while ((burst.cycles == 0 || fired < burst.cycles) && burst.time + static_cast<f32>(fired) * burst.interval <= s.time) {
                ++fired;
                ++expected;
            }
            CHECK_MSG(got == expected, std::to_string(run) + ": " + std::to_string(got) + " for " + std::to_string(expected));
        }
    }
}

namespace {

VfxSystem makeEverythingSystem() {
    VfxSystem sys("Everything");
    VfxEmitter& sparks = sys.addEmitter(VfxEmitter{});
    sparks.name = "Sparks";
    sparks.target = SimTarget::Hybrid;
    sparks.space = SimSpace::World;
    sparks.capacity = 4096;
    sparks.seed = 99;
    sparks.lod.cullBehavior = CullBehavior::TickLowRate;
    sparks.lod.distances = {1000.0f, 2000.0f, 3000.0f}; // cm
    for (u32 i = 0; i < static_cast<u32>(ModuleType::Count); ++i) {
        sparks.graph.addModule(makeModule(static_cast<ModuleType>(i)));
    }
    // Non-default payloads for every special field type.
    std::get<InitMeshSurface>(sparks.graph[static_cast<u32>(ModuleType::InitMeshSurface)]).triangles = {
        {0, 0, 0}, {0, 0, 100}, {0, 100, 0}, {-100, 0, 0}, {-100, 0, 100}, {-100, 100, 0}}; // cm, clockwise
    VectorField3D& vf = std::get<VectorField>(sparks.graph[static_cast<u32>(ModuleType::VectorField)]).field;
    vf.nx = vf.ny = vf.nz = 2;
    vf.data.assign(8, Vec3{-2.0f, 0.5f, -1.0f}); // unit-free directions
    FloatCurve& curve = std::get<CurveSizeOverLife>(sparks.graph[static_cast<u32>(ModuleType::CurveSizeOverLife)]).curve;
    curve.keyCount = 3;
    curve.setKey(1, 0.3f, 4.0f);
    std::get<SpawnFromEvents>(sparks.graph[static_cast<u32>(ModuleType::SpawnFromEvents)]).sourceEmitter = "Parent";
    std::get<Gravity>(sparks.graph[static_cast<u32>(ModuleType::Gravity)]).acceleration = {-300.0f, 100.0f, 200.0f};

    VfxEmitter& smoke = sys.addEmitter(VfxEmitter{});
    smoke.name = "Smoke";
    smoke.add(SpawnRate{3.0f}).add(InitBox{}).add(BindVolume{"Plume", 0.02f, 0.5f, 0.015f});

    FluidGridDesc fluid;
    fluid.name = "Plume";
    fluid.target = SimTarget::Gpu;
    fluid.dimX = 1; // 2D grid (Y-Z plane)
    fluid.sources.push_back(FluidSource{});
    fluid.sources.back().position.x = fluid.cellSize * 0.5f; // 2D: x of a source is the cell centre
    fluid.sources.back().fuelRate = 3.0f;
    sys.addFluid(fluid);

    sys.exposeParam("Intensity", Vec4{2.0f, 0, 0, 0});
    sys.bindParam("Intensity", "Smoke", 0, "rate");
    return sys;
}

} // namespace

TEST_CASE(".cynebyr binary round-trip is lossless and byte-stable") {
    const VfxSystem sys = makeEverythingSystem();
    CyNebyrBinaryCodec codec;
    std::vector<u8> bytes;
    CHECK(codec.encode(sys, bytes).isOk());
    CHECK(bytes.size() > 64);
    CHECK(std::memcmp(bytes.data(), "CYNB", 4) == 0);

    VfxSystem back;
    const Status s = codec.decode(bytes, back);
    CHECK_MSG(s.isOk(), s.message());
    CHECK(back.name() == "Everything");
    CHECK(back.emitters().size() == 2);
    CHECK(back.emitters()[0].graph.size() == static_cast<std::size_t>(ModuleType::Count));
    CHECK(back.emitters()[0].target == SimTarget::Hybrid);
    CHECK(back.emitters()[0].space == SimSpace::World);
    CHECK(back.emitters()[0].lod == sys.emitters()[0].lod);
    for (std::size_t i = 0; i < sys.emitters()[0].graph.size(); ++i) {
        CHECK(moduleType(back.emitters()[0].graph[i]) == moduleType(sys.emitters()[0].graph[i]));
    }
    CHECK(std::get<InitMeshSurface>(back.emitters()[0].graph[static_cast<u32>(ModuleType::InitMeshSurface)])
              .triangles.size() == 6);
    CHECK(std::get<VectorField>(back.emitters()[0].graph[static_cast<u32>(ModuleType::VectorField)]).field ==
          std::get<VectorField>(sys.emitters()[0].graph[static_cast<u32>(ModuleType::VectorField)]).field);
    CHECK(std::get<CurveSizeOverLife>(back.emitters()[0].graph[static_cast<u32>(ModuleType::CurveSizeOverLife)])
              .curve == std::get<CurveSizeOverLife>(sys.emitters()[0].graph[static_cast<u32>(ModuleType::CurveSizeOverLife)]).curve);
    CHECK(std::get<SpawnFromEvents>(back.emitters()[0].graph[static_cast<u32>(ModuleType::SpawnFromEvents)])
              .sourceEmitter == "Parent");
    CHECK(back.fluids().size() == 1 && back.fluids()[0] == sys.fluids()[0]);
    CHECK(back.params() == sys.params());
    CHECK(back.bindings() == sys.bindings());

    std::vector<u8> again;
    CHECK(codec.encode(back, again).isOk());
    CHECK(again == bytes);

    // Corruption and version checks.
    std::vector<u8> corrupt = bytes;
    corrupt[corrupt.size() / 2] ^= 0x5Au;
    VfxSystem tmp;
    CHECK(!codec.decode(corrupt, tmp).isOk());
    std::vector<u8> future = bytes;
    future[4] = 0xFF;
    CHECK(codec.decode(future, tmp).code() == StatusCode::VersionMismatch);
    CHECK(bytes[4] == 2u); // format version 2: Cyngine's frame and unit
    std::vector<u8> former = bytes;
    former[4] = 1u; // a CyNebyr 1.x asset (+Y up, metres): refused with a message, never reinterpreted
    const Status formerStatus = codec.decode(former, tmp);
    CHECK(formerStatus.code() == StatusCode::VersionMismatch);
    CHECK(std::string(formerStatus.message()).find("version 1") != std::string::npos);
    CHECK(!codec.decode(std::span<const u8>(bytes.data(), 10), tmp).isOk());

    const std::filesystem::path path = cyntest::tempFolder() / "roundtrip.cynebyr";
    CHECK(saveVfxSystem(sys, path).isOk());
    VfxSystem loaded;
    CHECK(loadVfxSystem(path, loaded).isOk());
    CHECK(loaded.emitters().size() == 2);
    std::filesystem::remove(path);
}

TEST_CASE("A3: a file made before the blend and the material of the meshes gives the look it had") {
    VfxEmitter e;
    e.name = "Smoke";
    e.add(SpawnRate{});
    BindSprite sprite;
    sprite.materialId = 4u;
    sprite.blend = kBlendAlpha;
    e.add(sprite);
    BindRibbon ribbon;
    ribbon.width = 0.7f;
    ribbon.blend = kBlendAlpha;
    e.add(ribbon);
    VfxSystem sys("Smoke");
    sys.addEmitter(e);
    VfxEmitter debris;
    debris.name = "Debris";
    debris.add(SpawnRate{});
    BindMesh mesh;
    mesh.meshId = 6u;
    mesh.materialId = 9u;
    debris.add(mesh);
    VfxSystem meshes("Debris");
    meshes.addEmitter(debris);
    CyNebyrBinaryCodec codec;
    // As if the field did not exist: under a name that nothing has, as the new fields are for an older version.
    const auto without = [&codec](const VfxSystem& s, std::string_view field) {
        std::vector<u8> bytes;
        CHECK(codec.encode(s, bytes).isOk());
        const u64 name = cysokl::fnv1a64(field);
        const u64 unknown = cysokl::fnv1a64("no such field");
        u32 found = 0;
        for (std::size_t i = 20; i + 8 <= bytes.size(); ++i) {
            if (std::memcmp(bytes.data() + i, &name, 8) == 0) {
                std::memcpy(bytes.data() + i, &unknown, 8);
                ++found;
            }
        }
        CHECK(found > 0u);
        const std::string_view payload(reinterpret_cast<const char*>(bytes.data()) + 20, bytes.size() - 20);
        const u64 hash = cysokl::fnv1a64(payload);
        std::memcpy(bytes.data() + 12, &hash, 8);
        VfxSystem back;
        const Status st = codec.decode(bytes, back);
        CHECK_MSG(st.isOk(), st.message());
        return back;
    };
    const VfxSystem former = without(sys, "blend");
    const BindSprite& s = *former.emitters()[0].graph.find<BindSprite>();
    const BindRibbon& r = *former.emitters()[0].graph.find<BindRibbon>();
    CHECK(s.blend == kBlendAdditive && s.materialId == 4u && r.blend == kBlendAdditive && r.width == 0.7f);
    const VfxSystem formerMesh = without(meshes, "materialId");
    CHECK(formerMesh.emitters()[0].graph.find<BindMesh>()->materialId == 0u);
    CHECK(formerMesh.emitters()[0].graph.find<BindMesh>()->meshId == 6u);
    std::vector<u8> bytes;
    VfxSystem back;
    CHECK(codec.encode(sys, bytes).isOk() && codec.decode(bytes, back).isOk());
    CHECK(back.emitters()[0].graph.find<BindSprite>()->blend == kBlendAlpha && back.emitters()[0].graph.find<BindRibbon>()->blend == kBlendAlpha);
}

TEST_CASE("gameplay parameters drive module fields without topology change") {
    VfxSystem sys = makeEverythingSystem();
    CHECK(sys.setParam("Intensity", Vec4{42.0f, 0, 0, 0}).isOk());
    CHECK_NEAR(std::get<SpawnRate>(sys.findEmitter("Smoke")->graph[0]).rate, 42.0f, 1e-6);
    CHECK(sys.setParam("Missing", Vec4{}).code() == StatusCode::NotFound);
    Vec4 v;
    CHECK(getModuleField(sys.findEmitter("Sparks")->graph[static_cast<u32>(ModuleType::Gravity)], "acceleration", v));
    CHECK(v.x == -300.0f && v.y == 100.0f && v.z == 200.0f);
    VfxModule m = Drag{};
    CHECK(setModuleField(m, "wind", Vec4{-300, 100, 200, 0}));
    CHECK(std::get<Drag>(m).wind == (Vec3{-300, 100, 200}));
    CHECK(!setModuleField(m, "nope", Vec4{}));
}

TEST_CASE("job systems cover every index exactly once") {
    ThreadPoolJobSystem pool(4);
    CHECK(pool.workerCount() == 4u);
    for (int round = 0; round < 50; ++round) {
        std::vector<std::atomic<u32>> hits(10007);
        pool.parallelFor(10007u, 64u, [&](u32 b, u32 e, u32 w) {
            for (u32 i = b; i < e; ++i) {
                hits[i].fetch_add(1u + 0u * w);
            }
        });
        bool ok = true;
        for (auto& h : hits) {
            ok = ok && h.load() == 1u;
        }
        CHECK(ok);
    }
    u64 sum = 0;
    serialJobSystem().parallelFor(100u, 7u, [&](u32 b, u32 e, u32) {
        for (u32 i = b; i < e; ++i) {
            sum += i;
        }
    });
    CHECK(sum == 4950u);
}

TEST_CASE("frame allocator and aligned arrays are 64-byte aligned") {
    FrameAllocator fa(4096);
    void* a = fa.allocate(10);
    void* b = fa.allocate(100);
    CHECK(a != nullptr && b != nullptr);
    CHECK(reinterpret_cast<std::uintptr_t>(a) % 64 == 0);
    CHECK(reinterpret_cast<std::uintptr_t>(b) % 64 == 0);
    CHECK(fa.allocate(1u << 20) == nullptr);
    CHECK(fa.failedAllocations() == 1);
    fa.reset();
    CHECK(fa.used() == 0);
    AlignedArray<f32> arr(33);
    CHECK(reinterpret_cast<std::uintptr_t>(arr.data()) % 64 == 0);
    CHECK(arr[32] == 0.0f);
}

TEST_CASE("runtime SIMD dispatch resolves to an available level") {
    const SimdLevel best = bestSimdLevel();
    CHECK(isSimdLevelAvailable(best));
    CHECK(isSimdLevelAvailable(SimdLevel::Scalar));
    CHECK(resolveSimdLevel(SimdLevel::Scalar) == SimdLevel::Scalar);
    SimdLevel parsed{};
    CHECK(parseSimdLevel("avx2", parsed) && parsed == SimdLevel::Avx2);
    CHECK(!parseSimdLevel("mmx", parsed));
    std::printf("    cpu: best SIMD level = %.*s, %u logical cores\n", static_cast<int>(toString(best).size()),
                toString(best).data(), cpuFeatures().logicalCores);
}

CYN_TEST_MAIN("cynebyr_contracts")
