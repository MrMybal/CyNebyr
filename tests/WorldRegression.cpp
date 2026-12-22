// VfxWorld as a game drives it: effects from files, callbacks during tick, sub-emitters, floating
// origin, lifetime of the instances. Each case names the defect it guards against (B1, B2...).

#include "AllocCounter.h"
#include "TestHarness.h"
#include "TestScenes.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <thread>

#if !defined(_WIN32)
#include <csignal>
#include <sys/resource.h>
#endif

using namespace cynebyr;
using cyntest::makeSparksEmitter;

namespace {

constexpr f32 kDt = 1.0f / 60.0f;

std::filesystem::path tempFile(const char* name) {
    return cyntest::tempFolder() / (std::string(name) + ".cynebyr");
}

// One origin for all the World emitters, that follows the camera: moves it at will.
VfxWorldConfig sharedOrigin() {
    VfxWorldConfig cfg;
    cfg.originPerInstance = false;
    return cfg;
}

// One burst of particles that live a second: the smallest emitter that does something.
VfxEmitter makeBurstEmitter(const char* name, u32 count, f32 lifetime = 1.0f, u32 capacity = 256) {
    VfxEmitter e;
    e.name = name;
    e.capacity = capacity;
    e.add(SpawnBurst{0.0f, count, 0.0f, 1u});
    e.add(InitLifetime{lifetime, lifetime});
    return e;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// B1: sizes that wrapped in 32 (or 64) bits allocated too little memory, then the step wrote past it.
namespace {

VfxSystem hugeSystem(int which) {
    VfxSystem sys("Huge");
    VfxEmitter e = makeBurstEmitter("E", 10, 1.0f, 16);
    if (which == 0) {
        e.capacity = 0xFFFFFFFFu; // padded to 0
    } else if (which == 1) {
        VectorField vf; // 2^22 * 2^21 * 2^21 = 2^64: 0 samples, "valid"
        vf.field.nx = 4194304u;
        vf.field.ny = 2097152u;
        vf.field.nz = 2097152u;
        e.add(vf);
    } else if (which == 2) {
        FluidGridDesc f; // 65 536 cells instead of 4.3 billion
        f.name = "F";
        f.dimX = 1u;
        f.dimY = 65537u;
        f.dimZ = 65536u;
        f.sources.push_back({});
        sys.addFluid(f);
    }
    sys.addEmitter(e);
    return sys;
}

} // namespace

TEST_CASE("B1: a file with huge sizes is refused with a message, by the loader, the validator and spawn") {
    for (int which = 0; which < 3; ++which) {
        const VfxSystem sys = hugeSystem(which);
        CHECK_MSG(!validateSystem(sys).ok(), std::to_string(which));

        const std::filesystem::path file = tempFile("huge");
        CHECK(saveVfxSystem(sys, file).isOk());
        VfxSystem loaded("Untouched");
        const Status s = loadVfxSystem(file, loaded);
        CHECK_MSG(!s.isOk() && !s.message().empty(), std::to_string(which));
        CHECK(loaded.name() == "Untouched");
        std::filesystem::remove(file);

        VfxWorld world;
        CHECK_MSG(!world.spawn(sys, {}).valid(), std::to_string(which));
    }
}

TEST_CASE("B1: the simulators refuse the sizes they cannot index, whatever the caller checked") {
    CpuParticleSim sim;
    VfxEmitter e = makeBurstEmitter("E", 10);
    e.capacity = 0xFFFFFFFFu;
    CHECK(!sim.initialize(e, {}).isOk());

    CpuFluidSim fluid;
    CHECK(!fluid.initialize(hugeSystem(2).fluids().front()).isOk());

    VectorField3D field;
    field.nx = 4194304u;
    field.ny = 2097152u;
    field.nz = 2097152u;
    CHECK(!field.valid());
    CHECK(AttributeLayout::paddedCapacity(0xFFFFFFFFu) != 0u);
    CHECK(hugeSystem(2).fluids().front().cellCount() != 65536u);
}

TEST_CASE("B1: the maximums are the game's to choose, and the refusal names the one exceeded") {
    VfxSystem sys("Rain");
    sys.addEmitter(makeBurstEmitter("Drops", 10, 1.0f, 5000));

    VfxWorldConfig cfg;
    cfg.limits.maxParticles = 4999;
    VfxWorld strict(cfg);
    Status why;
    CHECK(!strict.spawn(sys, {}, &why).valid());
    CHECK(why.code() == StatusCode::ValidationFailed);
    CHECK_MSG(why.message().find("5000 particles") != std::string::npos, why.message());
    CHECK_MSG(why.message().find("maxParticles") != std::string::npos, why.message());

    cfg.limits.maxParticles = 5000; // exactly the maximum: accepted
    VfxWorld enough(cfg);
    CHECK(enough.spawn(sys, {}, &why).valid() && why.isOk());
    sys.addEmitter(makeBurstEmitter("Mist", 10, 1.0f, 1)); // the maximum is for the whole effect
    CHECK(!enough.spawn(sys, {}).valid());

    const std::filesystem::path file = tempFile("limits");
    CHECK(saveVfxSystem(sys, file).isOk());
    VfxSystem loaded;
    VfxLimits limits;
    limits.maxParticles = 5000;
    CHECK(!loadVfxSystem(file, loaded, nullptr, limits).isOk());
    CHECK(loadVfxSystem(file, loaded).isOk() && loaded.emitters().size() == 2);

    // An effect still being written has errors: it must reload (spawn refuses it).
    sys.addEmitter(makeBurstEmitter("Mist", 10)); // duplicate name
    CHECK(saveVfxSystem(sys, file).isOk());
    CHECK(loadVfxSystem(file, loaded).isOk() && loaded.emitters().size() == 3);
    CHECK(!enough.spawn(loaded, {}).valid());
    std::filesystem::remove(file);
}

TEST_CASE("B1: every setting that sizes a buffer or a loop has a maximum") {
    const auto refused = [](auto&& edit) {
        VfxSystem sys("S");
        sys.addEmitter(makeBurstEmitter("E", 10));
        CHECK(validateSystem(sys).ok());
        edit(sys);
        return validateSystem(sys).has("size-limit") && !checkLimits(sys).isOk();
    };
    CHECK(refused([](VfxSystem& s) { s.emitters()[0].add(EmitEventOnDeath{0x80000000u}); }));
    CHECK(refused([](VfxSystem& s) { // 2^31 + 2^31: wraps to 0 in 32 bits
        s.emitters()[0].add(EmitEventOnDeath{0x80000000u});
        s.emitters()[0].add(EmitEventOnSpawn{0x80000000u});
    }));
    CHECK(refused([](VfxSystem& s) { s.emitters()[0].add(BindLight{4.0f, 10.0f, 0xFFFFFFFFu}); }));
    CHECK(refused([](VfxSystem& s) { // 65536 * 65536: wraps to 0 in the shaders
        s.emitters()[0].add(InitRibbon{65536u});
        s.emitters()[0].add(BindRibbon{0u, 0.2f, 1.0f, 65536u});
    }));
    CHECK(refused([](VfxSystem& s) {
        FluidGridDesc f;
        f.jacobiIterations = 0xFFFFFFFFu;
        s.addFluid(f);
    }));
    VfxEmitter e = makeBurstEmitter("E", 1);
    e.add(EmitEventOnDeath{0x80000000u});
    e.add(EmitEventOnSpawn{0x80000000u});
    CHECK(eventBufferCapacity(e) == 0xFFFFFFFFu);
}

// ---------------------------------------------------------------------------------------------
// B2: a game spawns and destroys effects from the event callback.
namespace {

class CallbackSink final : public IVfxEventSink {
public:
    std::function<void(std::span<const VfxEvent>)> fn;
    void onVfxEvents(std::span<const VfxEvent> events) override { fn(events); }
};

// `count` particles that all die in the first steps, one event each.
VfxSystem makeDyingSystem(u32 count, u32 maxEvents) {
    VfxSystem sys("Dying");
    VfxEmitter e = makeBurstEmitter("Dying", count, 0.01f, count);
    e.add(EmitEventOnDeath{maxEvents});
    sys.addEmitter(e);
    return sys;
}

bool sameEvents(std::span<const VfxEvent> a, const std::vector<VfxEvent>& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const VfxEvent& x, const VfxEvent& y) {
        return x.particleId == y.particleId && x.instance == y.instance && x.tick == y.tick;
    });
}

} // namespace

TEST_CASE("B2: spawning from the event callback keeps the events being read") {
    CallbackSink sink;
    VfxWorldConfig cfg;
    cfg.events = &sink;
    VfxWorld world(cfg);
    const VfxInstanceHandle first = world.spawn(makeDyingSystem(10, 16), {});
    const VfxInstanceHandle second = world.spawn(makeDyingSystem(12, 16), {});
    std::vector<VfxInstanceHandle> explosions;
    u32 received = 0;
    std::vector<u64> order;
    sink.fn = [&](std::span<const VfxEvent> events) {
        const std::vector<VfxEvent> before(events.begin(), events.end());
        cyntest::gWatchedReleased = false;
        cyntest::gWatched = events.data();
        // Each needs more events than the world ever held: its buffers grow, and so does its list.
        for (u32 i = 0; i < 40; ++i) {
            explosions.push_back(world.spawn(makeDyingSystem(8, 4096u << (explosions.size() % 4)), {1.0, 2.0, 3.0}));
        }
        cyntest::gWatched = nullptr;
        CHECK(!cyntest::gWatchedReleased.load());
        if (!cyntest::gWatchedReleased.load()) {
            CHECK(sameEvents(events, before));
        }
        received += static_cast<u32>(before.size());
        order.push_back(before.front().instance);
    };
    world.tick(kDt);
    CHECK(received == 0u && world.stats().instances == 2u);
    world.tick(kDt);
    CHECK_MSG(received == 22u, std::to_string(received));
    CHECK((order == std::vector<u64>{first.value, second.value}));
    CHECK(explosions.size() == 80u);
    CHECK(std::all_of(explosions.begin(), explosions.end(), [](VfxInstanceHandle h) { return h.valid(); }));

    // The new effects start at the next tick, all of them at their first step.
    sink.fn = [&](std::span<const VfxEvent> events) { received += static_cast<u32>(events.size()); };
    world.tick(kDt);
    CHECK(world.stats().instances == 82u);
    CHECK(world.cpuSimulator(explosions.front(), 0)->aliveCount() == 8u);
    CHECK(world.emitterInfo(explosions.back(), 0).tick == 1u);
    received = 0;
    world.tick(kDt);
    CHECK_MSG(received == 80u * 8u, std::to_string(received));
}

TEST_CASE("B2: destroying from the event callback, its own effect included") {
    CallbackSink sink;
    VfxWorldConfig cfg;
    cfg.events = &sink;
    VfxWorld world(cfg);
    VfxSystem two = makeDyingSystem(10, 16);
    VfxEmitter other = makeBurstEmitter("Other", 5, 0.01f);
    other.add(EmitEventOnDeath{16u});
    two.addEmitter(other);
    std::vector<VfxInstanceHandle> handles;
    for (u32 i = 0; i < 4; ++i) {
        handles.push_back(world.spawn(two, {}));
    }
    u32 calls = 0;
    sink.fn = [&](std::span<const VfxEvent> events) {
        ++calls;
        CHECK(events.size() == 10u);
        CHECK(world.destroy({events.front().instance}));
        if (calls == 1) {
            CHECK(world.destroy(handles[3]));
            CHECK(world.spawn(two, {}).valid()); // takes a freed place, without events yet
        }
        CHECK(events.front().particleId < 10u);
    };
    world.tick(kDt);
    world.tick(kDt);
    CHECK_MSG(calls == 3u, std::to_string(calls)); // nothing more from a destroyed effect
    sink.fn = [&](std::span<const VfxEvent>) { ++calls; };
    world.tick(kDt);
    CHECK(world.stats().instances == 1u);
}

TEST_CASE("B2: events are delivered without allocating") {
    CallbackSink sink;
    VfxWorldConfig cfg;
    cfg.events = &sink;
    VfxWorld world(cfg);
    for (u32 i = 0; i < 8; ++i) {
        CHECK(world.spawn(makeDyingSystem(10, 16), {}).valid());
    }
    u32 received = 0;
    sink.fn = [&](std::span<const VfxEvent> events) { received += static_cast<u32>(events.size()); };
    cyntest::gAllocs = 0;
    cyntest::gCountAllocs = true;
    world.tick(kDt);
    world.tick(kDt);
    cyntest::gCountAllocs = false;
    CHECK_MSG(cyntest::gAllocs.load() == 0u, std::to_string(cyntest::gAllocs.load()));
    CHECK(received == 80u);
}

TEST_CASE("A3: the events read back from the GPU reach the game at the next tick, before those of the tick") {
    CallbackSink sink;
    VfxWorldConfig cfg;
    cfg.events = &sink;
    cfg.maxPostedEvents = 16;
    VfxWorld world(cfg);
    const VfxInstanceHandle dying = world.spawn(makeDyingSystem(10, 16), {});
    std::vector<VfxEvent> received;
    std::vector<std::size_t> calls;
    sink.fn = [&](std::span<const VfxEvent> events) {
        received.insert(received.end(), events.begin(), events.end());
        calls.push_back(events.size());
    };
    const auto event = [](u64 instance, u32 emitter, u32 tick, u32 particle) {
        VfxEvent e;
        e.instance = instance;
        e.emitterIndex = emitter;
        e.tick = tick;
        e.particleId = particle;
        e.worldPosition = {1.0e9, 2.0, 3.0};
        return e;
    };
    // Two steps of an emitter, then another emitter, then an effect that is gone.
    const std::vector<VfxEvent> posted = {event(700, 0, 5, 1), event(700, 0, 5, 2), event(700, 0, 6, 1), event(700, 1, 6, 1), event(900, 1, 6, 1)};
    world.postEvents(std::span(posted).first(2));
    world.postEvents(std::span(posted).subspan(2));
    world.postEvents({});
    CHECK(received.empty()); // in the callback of a tick, as the others
    received.reserve(64);
    calls.reserve(16);
    cyntest::gAllocs = 0;
    cyntest::gCountAllocs = true;
    world.tick(kDt);
    cyntest::gCountAllocs = false;
    CHECK(cyntest::gAllocs.load() == 0u);
    CHECK(calls == std::vector<std::size_t>({2, 1, 1, 1})); // one call per emitter and step
    CHECK(received.size() == 5u && world.stats().eventsForwarded == 5u);
    for (std::size_t i = 0; i < received.size(); ++i) {
        CHECK(received[i].instance == posted[i].instance && received[i].particleId == posted[i].particleId && received[i].tick == posted[i].tick);
        CHECK(received[i].worldPosition.x == 1.0e9);
    }
    // Only once, then before those the tick makes.
    received.clear();
    world.postEvents(std::span(posted).first(1));
    for (int i = 0; i < 3 && received.size() < 11u; ++i) {
        world.tick(kDt);
    }
    CHECK(received.size() == 11u && received.front().instance == 700u && received.back().instance == dying.value);
    // From the callback: at the next tick. What is too much is dropped, and said.
    received.clear();
    bool again = true;
    sink.fn = [&](std::span<const VfxEvent> events) {
        received.insert(received.end(), events.begin(), events.end());
        if (again) {
            again = false;
            world.postEvents(posted);
            CHECK(world.spawn(makeDyingSystem(1, 16), {}).valid());
        }
    };
    world.postEvents(std::vector<VfxEvent>(20, event(700, 0, 7, 1)));
    CHECK(world.stats().droppedEvents == 4u);
    world.tick(kDt);
    CHECK(received.size() == 16u);
    world.tick(kDt);
    CHECK(received.size() >= 21u && received[16].tick == 5u);
    // Nobody listens: nothing is kept.
    VfxWorld deaf;
    deaf.postEvents(posted);
    deaf.tick(kDt);
    CHECK(deaf.stats().eventsForwarded == 0u && deaf.stats().droppedEvents == 0u);
}

// ---------------------------------------------------------------------------------------------
// B3: the events of a parent are placed in the space of the parent, not of the child.
namespace {

// "Rocket" bursts, dies after 0.1 s without moving; "Sparks" are born from its deaths.
VfxSystem makeRocketSystem(SimSpace rocketSpace, SimSpace sparksSpace, bool sparksFirst = false, u32 count = 10) {
    VfxEmitter rocket = makeBurstEmitter("Rocket", count, 0.1f);
    rocket.space = rocketSpace;
    rocket.localOffset = {10.0f, 20.0f, 30.0f};
    rocket.add(EmitEventOnDeath{64u});
    VfxEmitter sparks;
    sparks.name = "Sparks";
    sparks.space = sparksSpace;
    sparks.capacity = 4096;
    sparks.add(SpawnFromEvents{"Rocket", gpu::CYN_EVENT_DEATH, 1u, 4096u, 0.0f});
    sparks.add(InitLifetime{100.0f, 100.0f});
    VfxSystem sys("Rocket");
    sys.addEmitter(sparksFirst ? sparks : rocket);
    sys.addEmitter(sparksFirst ? rocket : sparks);
    return sys;
}

// Largest distance (cm) between the particles of an emitter and a place of the world.
f64 farthestFrom(const VfxWorld& world, VfxInstanceHandle h, u32 emitter, const WorldPos& place) {
    const CpuParticleSim& sim = *world.cpuSimulator(h, emitter);
    f64 worst = sim.aliveCount() == 0 ? 1e300 : 0.0;
    for (u32 i = 0; i < sim.aliveCount(); ++i) {
        worst = std::max(worst, cyskalyr::distance(cyskalyr::toWorld(sim.position(i), world.simulationOrigin(h, emitter)), place));
    }
    return worst;
}

} // namespace

TEST_CASE("B3: sub-emitters are born where the parent died, whatever the space of each") {
    const WorldPos at{50000.0, 2000.0, 300.0};
    for (const SimSpace parent : {SimSpace::Local, SimSpace::World}) {
        for (const SimSpace child : {SimSpace::Local, SimSpace::World}) {
            for (const bool childFirst : {false, true}) {
                VfxWorld world;
                world.setCamera(VfxCamera{.position = at});
                const VfxInstanceHandle h = world.spawn(makeRocketSystem(parent, child, childFirst), at);
                for (int i = 0; i < 12; ++i) {
                    world.tick(kDt);
                }
                const f64 away = farthestFrom(world, h, childFirst ? 0u : 1u, at + WorldPos{10.0, 20.0, 30.0});
                CHECK_MSG(away < 0.1, std::string(parent == SimSpace::Local ? "local" : "world") + " -> " +
                                          (child == SimSpace::Local ? "local" : "world") +
                                          (childFirst ? " (child first): " : ": ") + std::to_string(away) + " cm away");
            }
        }
    }
}

TEST_CASE("B3: a sub-emitter that reads the events one tick later follows the origin and the effect") {
    // The child comes first: it reads the events of the previous tick, before the origin or the effect moved.
    for (const bool moveCamera : {true, false}) {
        const WorldPos at{50000.0, 2000.0, 300.0};
        VfxWorld world(sharedOrigin());
        world.setCamera(VfxCamera{.position = at});
        const VfxInstanceHandle h =
            world.spawn(makeRocketSystem(moveCamera ? SimSpace::World : SimSpace::Local, SimSpace::World, true), at);
        for (int i = 0; i < 12 && world.cpuSimulator(h, 1)->frameEvents().empty(); ++i) {
            world.tick(kDt);
        }
        CHECK(world.cpuSimulator(h, 1)->frameEvents().size() == 10u);
        CHECK(world.cpuSimulator(h, 0)->aliveCount() == 0u);
        if (moveCamera) {
            world.rebaseOrigin(at + WorldPos{12800.0, 0.0, 0.0});
        } else {
            CHECK(world.setPosition(h, at + WorldPos{0.0, 500.0, 0.0}));
        }
        world.tick(kDt);
        const f64 away = farthestFrom(world, h, 0, at + WorldPos{10.0, 20.0, 30.0});
        CHECK_MSG(away < 0.1, std::to_string(away));
    }
}

// ---------------------------------------------------------------------------------------------
// B4: a parent that does not step has no new event; its last ones used to be read again at each tick.
TEST_CASE("B4: a paused parent gives birth to nothing, a slowed one to each spark once") {
    for (const CullBehavior behavior : {CullBehavior::Pause, CullBehavior::TickLowRate}) {
        for (const bool childFirst : {false, true}) {
            const u32 parent = childFirst ? 1u : 0u;
            VfxSystem sys = makeRocketSystem(SimSpace::Local, SimSpace::Local, childFirst);
            sys.emitters()[parent].lod.maxDistance = 5000.0f;
            sys.emitters()[parent].lod.cullBehavior = behavior;
            VfxWorld world;
            const VfxInstanceHandle h = world.spawn(sys, {});
            for (int i = 0; i < 12 && world.cpuSimulator(h, parent)->frameEvents().empty(); ++i) {
                world.tick(kDt);
            }
            CHECK(world.cpuSimulator(h, parent)->frameEvents().size() == 10u);
            world.setCamera(VfxCamera{.position = {10000.0, 0.0, 0.0}}); // beyond the parent's distance only
            for (int i = 0; i < 60; ++i) {
                world.tick(kDt);
            }
            CHECK(world.emitterInfo(h, parent).culled && !world.emitterInfo(h, 1u - parent).culled);
            const u32 sparks = world.cpuSimulator(h, 1u - parent)->aliveCount();
            CHECK_MSG(sparks == 10u, std::to_string(sparks) + (childFirst ? " (child first)" : ""));
        }
    }
}

TEST_CASE("B4: the GPU is told that the parent has no new event") {
    for (const bool childFirst : {false, true}) {
        const u32 parent = childFirst ? 1u : 0u;
        VfxSystem sys = makeRocketSystem(SimSpace::Local, SimSpace::Local, childFirst);
        for (VfxEmitter& e : sys.emitters()) {
            e.target = SimTarget::Gpu;
        }
        sys.emitters()[parent].lod.maxDistance = 5000.0f;
        VfxWorld world;
        CHECK(world.spawn(sys, {}).valid());
        auto readable = [&]() { // parent events the child may read in this step
            for (const GpuEmitterFrame& f : world.gpuFrames()) {
                if (f.emitterIndex == 1u - parent) {
                    return f.constants.eventSpawnParams.y;
                }
            }
            return -1.0f;
        };
        world.tick(kDt);
        CHECK(readable() == (childFirst ? 0.0f : 64.0f)); // the parent, second, has not stepped yet
        world.tick(kDt);
        CHECK(readable() == 64.0f);
        world.setCamera(VfxCamera{.position = {10000.0, 0.0, 0.0}});
        world.tick(kDt);
        CHECK(readable() == (childFirst ? 64.0f : 0.0f)); // events of the previous tick, then no more
        world.tick(kDt);
        CHECK(readable() == 0.0f);
        world.setCamera(VfxCamera{});
        world.tick(kDt);
        world.tick(kDt);
        CHECK(readable() == 64.0f);
    }
}

// ---------------------------------------------------------------------------------------------
// B5: a fluid kept the sources and settings it was created with (its GPU half: tests/CyveylEffects.cpp).
TEST_CASE("B5: the sources of a CPU fluid changed in game are used") {
    VfxSystem sys("Smoke");
    FluidGridDesc fluid = cyntest::makeSmokeAndFireSystem(SimTarget::Cpu, 8).fluids()[0];
    fluid.sources[0].densityRate = 0.0f;
    fluid.sources[0].fuelRate = 0.0f;
    sys.addFluid(fluid);
    VfxWorld world;
    const VfxInstanceHandle h = world.spawn(sys, {});
    auto densest = [&]() {
        f32 most = 0.0f;
        for (const Vec4& cell : world.cpuFluid(h, 0)->scalars()) {
            most = std::max(most, cell.x);
        }
        return most;
    };
    world.tick(kDt);
    CHECK_MSG(densest() == 0.0f, std::to_string(densest()));
    FluidGridDesc& live = world.system(h)->fluids()[0];
    live.sources[0].densityRate = 50.0f;
    world.tick(kDt);
    CHECK_MSG(densest() > 0.1f, std::to_string(densest()));
    // The grid itself cannot change size while it plays.
    live.dimX *= 2u;
    world.tick(kDt);
    CHECK(world.cpuFluid(h, 0)->desc().dimX == fluid.dimX);
}

// ---------------------------------------------------------------------------------------------
// B9: the steps for the GPU of a tick replaced those of the previous one, run or not (what the renderer
// does with them: tests/CyveylEffects.cpp).
TEST_CASE("B9: the steps for the GPU wait for a consumer that runs at its own pace") {
    VfxSystem sys("Queue");
    VfxEmitter e = makeBurstEmitter("Queue", 10, 100.0f, 64);
    e.target = SimTarget::Gpu;
    e.space = SimSpace::World;
    e.lod.maxDistance = 1.0e9f;
    sys.addEmitter(e);
    e.name = "Second";
    sys.addEmitter(e);
    VfxWorldConfig cfg = sharedOrigin();
    cfg.maxQueuedGpuTicks = 4;
    VfxWorld world(cfg);
    const VfxInstanceHandle h = world.spawn(sys, {});
    world.tick(kDt);
    world.tick(kDt);
    CHECK(world.gpuFrames().size() == 2u); // by default: the last tick
    world.queueGpuFrames(true);
    world.tick(kDt);
    world.tick(kDt);
    CHECK(world.gpuFrames().size() == 6u);
    CHECK(world.gpuFrames().front().worldTick == 2u && world.gpuFrames().back().worldTick == world.tickCount());
    world.consumeGpuFrames(3);
    CHECK(world.gpuFrames().size() == 2u && world.gpuFrames().front().worldTick == 4u);
    world.consumeGpuFrames(world.tickCount());
    CHECK(world.gpuFrames().empty());

    // Nobody reads: bounded, without allocating, and the particles still follow the origin.
    VfxCamera camera;
    camera.position = {1.0e6, 0.0, 0.0};
    world.setCamera(camera);
    {
        const cyntest::AllocCount allocations;
        for (int i = 0; i < 40; ++i) {
            world.tick(kDt);
        }
        CHECK_MSG(allocations.count() == 0u, std::to_string(allocations.count()));
    }
    CHECK_MSG(world.gpuFrames().size() == 8u, std::to_string(world.gpuFrames().size()));
    CHECK(world.stats().droppedGpuFrames == 72u);
    auto shiftOf = [&](u32 emitter) {
        f32 shift = 0.0f;
        for (const GpuEmitterFrame& f : world.gpuFrames()) {
            shift += f.emitterIndex == emitter ? f.constants.originShift.x : 0.0f;
        }
        return shift;
    };
    CHECK_MSG(std::abs(shiftOf(0) - 1.0e6f) <= 6400.0f, std::to_string(shiftOf(0)));
    CHECK_MSG(std::abs(shiftOf(1) - 1.0e6f) <= 6400.0f, std::to_string(shiftOf(1)));
    // Paused for longer than the queue lasts: handed over when it runs again.
    f32& distance = world.system(h)->emitters()[1].lod.maxDistance;
    distance = 1.0f;
    for (int i = 0; i < 10; ++i) {
        world.tick(kDt);
    }
    CHECK(shiftOf(1) == 0.0f && !world.emitterInfo(h, 1).active && world.emitterInfo(h, 0).active);
    distance = 1.0e9f;
    world.tick(kDt);
    CHECK_MSG(std::abs(shiftOf(1) - 1.0e6f) <= 6400.0f, std::to_string(shiftOf(1)));
    world.queueGpuFrames(false);
    world.tick(kDt);
    CHECK(world.gpuFrames().size() == 2u);
}

TEST_CASE("B9: the simulation origin is the one the particles are relative to") {
    VfxSystem sys("Origin");
    VfxEmitter e = makeBurstEmitter("Origin", 10, 100.0f);
    e.space = SimSpace::World;
    sys.addEmitter(e);
    VfxWorld world(sharedOrigin());
    const VfxInstanceHandle h = world.spawn(sys, {});
    world.tick(kDt);
    VfxCamera camera;
    camera.position = {1.0e6, 0.0, 0.0};
    world.setCamera(camera); // moves the origin, the particles follow at the next tick
    CHECK_MSG(farthestFrom(world, h, 0, {}) < 1000.0, std::to_string(farthestFrom(world, h, 0, {})));
    world.tick(kDt);
    CHECK_MSG(farthestFrom(world, h, 0, {}) < 1000.0, std::to_string(farthestFrom(world, h, 0, {})));
}

// ---------------------------------------------------------------------------------------------
// B12: the places of the modules of a World emitter were read relative to the moving origin.
namespace {

// Largest distance (cm) between the particles two worlds have in common; -1 when they do not have the same.
f64 worstGap(const VfxWorld& a, VfxInstanceHandle ha, const VfxWorld& b, VfxInstanceHandle hb, u32 ea = 0, u32 eb = 0) {
    const CpuParticleSim& sa = *a.cpuSimulator(ha, ea);
    const CpuParticleSim& sb = *b.cpuSimulator(hb, eb);
    if (sa.aliveCount() != sb.aliveCount()) {
        return -1.0;
    }
    f64 worst = 0.0;
    for (u32 i = 0; i < sa.aliveCount(); ++i) {
        if (sa.particleId(i) != sb.particleId(i)) {
            return -1.0;
        }
        worst = std::max(worst, cyskalyr::distance(cyskalyr::toWorld(sa.position(i), a.simulationOrigin(ha, ea)),
                                                   cyskalyr::toWorld(sb.position(i), b.simulationOrigin(hb, eb))));
    }
    return worst;
}

// Blows upwards in a ball around the middle of the effect.
struct Fountain final : IVfxVelocityField {
    Vec3 sampleVelocity(const Vec3& p) const noexcept override {
        return {0.0f, 0.0f, cyskalyr::max(0.0f, 600.0f - 2.0f * cyskalyr::length(p - Vec3{0.0f, 0.0f, 400.0f}))};
    }
};

} // namespace

TEST_CASE("B12: planes, vortices, attractors, fields and boxes stay in place when the origin moves") {
    for (u32 which = 0; which < cyntest::kPlacedModules; ++which) {
        VfxSystem sys("Placed");
        sys.addEmitter(cyntest::makePlacedEmitter(which));
        VfxWorld still;
        VfxWorld moving(sharedOrigin());
        const VfxInstanceHandle hs = still.spawn(sys, {});
        const VfxInstanceHandle hm = moving.spawn(sys, {});
        u32 fewest = 400;
        f64 gap = 0.0;
        for (int i = 0; i < 90; ++i) {
            if (i == 20 || i == 40) { // up to 2 100 m, then further
                moving.setCamera(VfxCamera{.position = {i * 1000.0, i * -2000.0, i * 10500.0}});
            }
            still.tick(kDt);
            moving.tick(kDt);
            fewest = std::min(fewest, still.cpuSimulator(hs, 0)->aliveCount());
            const f64 now = worstGap(still, hs, moving, hm);
            gap = now < 0.0 || gap < 0.0 ? -1.0 : std::max(gap, now);
        }
        CHECK(moving.stats().rebases == 2u && still.stats().rebases == 0u);
        CHECK_MSG((fewest < 400u) == (which >= 4u), std::to_string(which) + ": " + std::to_string(fewest)); // the boxes were reached
        // (a contact one step earlier or later moves a particle by what it travels in a step)
        CHECK_MSG(gap >= 0.0 && gap < (which == 0 ? 30.0 : 1.0), std::to_string(which) + ": " + std::to_string(gap) + " cm, " +
                                               std::to_string(moving.cpuSimulator(hm, 0)->aliveCount()) + " alive for " +
                                               std::to_string(still.cpuSimulator(hs, 0)->aliveCount()));
    }
}

TEST_CASE("B12: a World emitter reads the velocity field around its effect, as a Local one") {
    const Fountain fountain;
    VfxEmitter e = cyntest::makePlacedEmitter(0);
    e.graph.modules().pop_back(); // no plane
    e.add(SampleFluidVelocity{"Bound", 6.0f});
    FluidGridDesc grid;
    grid.name = "Bound";
    grid.dimX = grid.dimY = grid.dimZ = 4;
    VfxSystem world("World");
    world.addFluid(grid);
    world.addEmitter(e);
    CHECK_MSG(validateSystem(world).ok() && validateSystem(world).count(DiagnosticSeverity::Warning) == 0u,
              validateSystem(world).format());
    VfxSystem local("Local");
    local.addFluid(grid);
    e.space = SimSpace::Local;
    local.addEmitter(e);
    const WorldPos at{30000.0, -7000.0, 500.0};
    VfxWorld a(sharedOrigin());
    VfxWorld b;
    const VfxInstanceHandle ha = a.spawn(world, at);
    const VfxInstanceHandle hb = b.spawn(local, at);
    a.bindVelocityField(ha, 0, &fountain);
    b.bindVelocityField(hb, 0, &fountain);
    for (int i = 0; i < 60; ++i) {
        if (i == 30) {
            a.setCamera(VfxCamera{.position = {3.0e5, 0.0, 0.0}});
        }
        a.tick(kDt);
        b.tick(kDt);
    }
    const f64 gap = worstGap(a, ha, b, hb);
    CHECK_MSG(gap >= 0.0 && gap < 1.0, std::to_string(gap) + " cm");
}

// ---------------------------------------------------------------------------------------------
// B13: only the camera moved the origin of the particles: far away, a server without one lost precision.
namespace {

void ignoreCamera(VfxEmitter& e) {
    e.lod.cullBehavior = CullBehavior::None;
    e.lod.distances = {1.0e30f, 1.0e30f, 1.0e30f};
}

} // namespace

TEST_CASE("B13: far from the origin, a World emitter is as precise as a Local one without any camera") {
    VfxSystem local("Local");
    local.addEmitter(cyntest::makeBallisticEmitter(SimSpace::Local));
    VfxSystem inWorld("World");
    inWorld.addEmitter(cyntest::makeBallisticEmitter(SimSpace::World));
    ignoreCamera(local.emitters()[0]);
    ignoreCamera(inWorld.emitters()[0]);
    for (const WorldPos at : {WorldPos{1.68e7, -3.0e6, 5000.0}, WorldPos{7.0e12, 1.0e13, 2.5e12}}) { // 168 km, 10^8 km
        VfxWorld world;
        const VfxInstanceHandle hl = world.spawn(local, at);
        const VfxInstanceHandle hw = world.spawn(inWorld, at);
        for (int i = 0; i < 120; ++i) {
            world.tick(kDt);
        }
        const f64 gap = worstGap(world, hw, world, hl);
        CHECK_MSG(gap >= 0.0 && gap < 0.1 && world.cpuSimulator(hw, 0)->aliveCount() > 100u, std::to_string(gap) + " cm");
    }
}

TEST_CASE("B13: the particles are the same whatever is looked at") {
    VfxEmitter e = cyntest::makePlacedEmitter(1);
    VfxSystem sys("Seen");
    sys.addEmitter(e);
    VfxWorld near;
    VfxWorld far;
    const WorldPos at{0.0, 0.0, 0.0};
    const VfxInstanceHandle a = near.spawn(sys, at);
    const VfxInstanceHandle b = far.spawn(sys, at);
    for (int i = 0; i < 60; ++i) {
        far.setCamera(VfxCamera{.position = {i * 7.0e4, 0.0, i * -3.0e4}});
        near.tick(kDt);
        far.tick(kDt);
    }
    const f64 gap = worstGap(near, a, far, b);
    CHECK_MSG(gap == 0.0, std::to_string(gap) + " cm");
}

TEST_CASE("B13: the origin follows an effect that travels, the particles stay where they were born") {
    // One particle per step, that never moves.
    VfxSystem sys("Trail");
    for (const SimTarget target : {SimTarget::Cpu, SimTarget::Gpu}) {
        VfxEmitter e;
        e.name = target == SimTarget::Cpu ? "Cpu" : "Gpu";
        e.space = SimSpace::World;
        e.target = target;
        e.capacity = 256;
        e.add(SpawnRate{60.0f});
        e.add(InitLifetime{100.0f, 100.0f});
        ignoreCamera(e);
        sys.addEmitter(e);
    }
    const auto place = [](int tick) { return WorldPos{3.0e8, 5000.0 * tick, -1.0e8}; };
    VfxWorld world;
    const VfxInstanceHandle h = world.spawn(sys, place(0));
    const VfxInstanceHandle idle = world.spawn(sys, {});
    WorldPos gpuOrigin{};
    for (int i = 0; i < 100; ++i) {
        CHECK(world.setPosition(h, place(i)));
        world.tick(kDt);
        for (const GpuEmitterFrame& f : world.gpuFrames()) {
            if (f.instance != h) {
                continue;
            }
            // The step tells by how much its particles have to move, and where the new ones appear.
            const gpu::float4 s = f.constants.originShift;
            if (i > 0) {
                CHECK(cyskalyr::distance(cyskalyr::toWorld({s.x, s.y, s.z}, gpuOrigin), f.simOrigin) == 0.0);
            }
            gpuOrigin = f.simOrigin;
            const gpu::float4 o = f.constants.emitterOrigin;
            CHECK(cyskalyr::distance(cyskalyr::toWorld({o.x, o.y, o.z}, f.simOrigin), place(i)) < 0.1);
            CHECK(cyskalyr::length(Vec3{o.x, o.y, o.z}) < 210000.0f);
        }
    }
    const CpuParticleSim& sim = *world.cpuSimulator(h, 0);
    CHECK_MSG(sim.aliveCount() >= 98u, std::to_string(sim.aliveCount()));
    f64 worst = 0.0;
    for (u32 i = 0; i < sim.aliveCount(); ++i) {
        const WorldPos at = cyskalyr::toWorld(sim.position(i), world.simulationOrigin(h, 0));
        f64 closest = 1e300;
        for (int t = 0; t < 100; ++t) {
            closest = std::min(closest, cyskalyr::distance(at, place(t)));
        }
        worst = std::max(worst, closest);
    }
    CHECK_MSG(worst < 0.1, std::to_string(worst) + " cm");
    CHECK(world.stats().rebases == 2u); // 5 km, moved every 2 048 m
    CHECK(cyskalyr::distance(world.simulationOrigin(idle, 0), {}) == 0.0); // each effect has its own
    // A place that is no place moves nothing.
    CHECK(world.setPosition(h, {std::numeric_limits<f64>::quiet_NaN(), 0.0, 0.0}));
    CHECK(world.setPosition(h, place(99)));
    world.tick(kDt);
    CHECK(sim.position(0).y == sim.position(0).y && world.stats().rebases == 2u);
}

// ---------------------------------------------------------------------------------------------
// B14: clocks added up in f32: a wrong rate after a few hours, a dead emitter after six days.
TEST_CASE("B14: an emitter keeps its rate after hours, and after days") {
    VfxEmitter steady;
    steady.add(SpawnRate{60.0f});
    VfxEmitter bursts;
    bursts.add(SpawnBurst{0.5f, 1u, 1.0f, 0u}); // one per second, forever
    VfxEmitter loops = bursts;
    loops.duration = 1.0f; // one per loop
    loops.looping = 1;
    *loops.graph.find<SpawnBurst>() = SpawnBurst{0.5f, 1u, 0.0f, 1u};
    struct Case {
        const char* name;
        const VfxEmitter* emitter;
        f64 perSecond;
    };
    for (const Case& k : {Case{"rate", &steady, 60.0}, Case{"bursts", &bursts, 1.0}, Case{"loops", &loops, 1.0}}) {
        EmitterSpawnState state;
        u64 spawned = 0;
        for (u32 hour = 1; hour <= 12; ++hour) {
            for (u32 i = 0; i < 60u * 3600u; ++i) {
                spawned += advanceSpawnTimeline(*k.emitter, state, kDt, 1.0f);
            }
            const f64 expected = k.perSecond * 3600.0 * hour;
            // Half a second at most, taken in the first minutes (kPreciseTimeAfter), whatever the hour.
            CHECK_MSG(std::abs(static_cast<f64>(spawned) - expected) <= 0.5 * k.perSecond + 1.0,
                      std::string(k.name) + ", hour " + std::to_string(hour) + ": " + std::to_string(spawned) + " for " +
                          std::to_string(expected));
        }
        // A week later, a step used to be too small to move the clock.
        state = {};
        state.time = 604800.0f;
        if (k.emitter == &bursts) {
            (void)advanceSpawnTimeline(*k.emitter, state, kDt, 1.0f); // those of the week
        }
        spawned = 0;
        for (u32 i = 0; i < 60u * 100u; ++i) {
            spawned += advanceSpawnTimeline(*k.emitter, state, kDt, 1.0f);
        }
        CHECK_MSG(std::abs(static_cast<f64>(spawned) - 100.0 * k.perSecond) <= 2.0, std::string(k.name) + ": " + std::to_string(spawned));
    }
}

TEST_CASE("B14: the time given to the simulations stays right for hours, fluids included") {
    VfxSystem sys("Clock");
    FluidGridDesc grid;
    grid.name = "Grid";
    grid.dimX = grid.dimY = grid.dimZ = 4;
    grid.target = SimTarget::Gpu;
    sys.addFluid(grid);
    VfxEmitter e = makeBurstEmitter("E", 1);
    e.target = SimTarget::Gpu;
    sys.addEmitter(e);
    VfxWorld world;
    CHECK(world.spawn(sys, {}).valid());
    CpuFluidSim fluid;
    grid.target = SimTarget::Cpu;
    grid.jacobiIterations = 0;
    CHECK(fluid.initialize(grid).isOk());
    constexpr u32 kSteps = 60u * 3600u * 10u;
    for (u32 i = 0; i < kSteps; ++i) {
        world.tick(kDt);
    }
    for (u32 i = 0; i < kSteps / 10u; ++i) {
        fluid.step(kDt * 10.0f);
    }
    CHECK_MSG(std::abs(world.gpuFrames()[0].constants.time.y - 36000.0f) < 0.5f,
              std::to_string(world.gpuFrames()[0].constants.time.y));
    CHECK_MSG(std::abs(world.gpuFluidFrames()[0].desc.cellDt.w - 36000.0f) < 0.5f,
              std::to_string(world.gpuFluidFrames()[0].desc.cellDt.w));
    CHECK_MSG(std::abs(fluid.time() - 36000.0f) < 0.5f, std::to_string(fluid.time()));
}

// ---------------------------------------------------------------------------------------------
// O1: the effects were stepped one after the other; only an emitter of more than 2 048 particles was shared.
namespace {

// A thread pool that watches how it is used: parallelFor() called from a job would never return.
class WatchedJobs final : public IJobSystem {
public:
    explicit WatchedJobs(u32 threads) : pool_(threads) {}
    u32 workerCount() const noexcept override { return pool_.workerCount(); }
    void parallelFor(u32 count, u32 grain, RangeFn fn) override {
        nested_ += inJob_ ? 1u : 0u;
        auto watched = [&](u32 b, u32 e, u32 w) {
            inJob_ = true;
            ++chunks_;
            fn(b, e, w);
            inJob_ = false;
        };
        const u32 before = chunks_.load();
        pool_.parallelFor(count, grain, watched);
        shared_ += chunks_.load() - before > 1u ? 1u : 0u;
    }
    u32 shared() const { return shared_; } // calls that gave work to several threads
    u32 nested() const { return nested_; }
    void reset() { shared_ = 0; }

private:
    static thread_local bool inJob_;
    ThreadPoolJobSystem pool_;
    std::atomic<u32> chunks_{0};
    std::atomic<u32> nested_{0};
    u32 shared_ = 0;
};
thread_local bool WatchedJobs::inJob_ = false;

// Effects of every kind: sub-emitters, collisions with the physics, fluids, small and large ones.
void spawnCrowd(VfxWorld& world, std::vector<VfxInstanceHandle>& handles, u32 small, bool large) {
    const VfxSystem firework = cyntest::makeFireworkSystem(SimTarget::Cpu);
    VfxSystem sparks("Sparks");
    sparks.addEmitter(makeSparksEmitter(600));
    VfxEmitter bouncing = makeBurstEmitter("Bouncing", 200, 0.7f);
    bouncing.add(InitSphere{{0.0f, 0.0f, 50.0f}, 20.0f, 0u, 50.0f, 300.0f});
    bouncing.add(Gravity{});
    bouncing.add(PhysicsCollision{});
    bouncing.add(EmitEventOnCollision{});
    sparks.addEmitter(bouncing);
    for (u32 i = 0; i < small; ++i) {
        handles.push_back(world.spawn(i % 3 == 0 ? firework : sparks, {i * 100.0, i * -30.0, 0.0}));
    }
    if (large) {
        handles.push_back(world.spawn(cyntest::makeSmokeAndFireSystem(SimTarget::Cpu, 12), {0.0, 500.0, 0.0}));
        VfxSystem big("Big");
        VfxEmitter e = makeSparksEmitter(30000);
        e.graph.find<SpawnBurst>()->count = 20000;
        big.addEmitter(e);
        handles.push_back(world.spawn(big, {0.0, -500.0, 0.0}));
    }
}

} // namespace

TEST_CASE("O1: many small effects are shared between the threads, with the same result to the last bit") {
    for (const bool large : {false, true}) {
        SimpleShapeCollision ground;
        ground.addHalfSpace({0.0f, 0.0f, 1.0f}, 0.0);
        WatchedJobs jobs(6);
        VfxEventRecorder events[2] = {VfxEventRecorder(1 << 18), VfxEventRecorder(1 << 18)};
        std::vector<VfxInstanceHandle> handles[2];
        VfxWorldConfig cfg;
        cfg.physics = &ground;
        cfg.events = &events[0];
        VfxWorld serial(cfg);
        cfg.events = &events[1];
        cfg.jobs = &jobs;
        VfxWorld parallel(cfg);
        spawnCrowd(serial, handles[0], 60, large);
        spawnCrowd(parallel, handles[1], 60, large);
        for (int i = 0; i < 70; ++i) {
            if (i == 30) {
                CHECK(serial.destroy(handles[0][7]) && parallel.destroy(handles[1][7]));
            }
            serial.tick(kDt);
            jobs.reset();
            {
                const cyntest::AllocCount allocations;
                parallel.tick(kDt);
                CHECK_MSG(allocations.count() == 0u, std::to_string(i) + ": " + std::to_string(allocations.count()));
            }
            if (i > 5 && i < 20) {
                CHECK_MSG(jobs.shared() >= 1u, std::to_string(i));
            }
            CHECK(serial.stats().cpuAlive == parallel.stats().cpuAlive);
        }
        CHECK(jobs.nested() == 0u);
        CHECK(events[0].events().size() > 1000u && sameEvents(events[0].events(), events[1].events()));
        bool same = true;
        for (std::size_t n = 0; n < handles[0].size(); ++n) {
            const u32 emitters = n == 7 ? 0u : static_cast<u32>(serial.system(handles[0][n])->emitters().size());
            for (u32 e = 0; e < emitters; ++e) {
                const CpuParticleSim& a = *serial.cpuSimulator(handles[0][n], e);
                const CpuParticleSim& b = *parallel.cpuSimulator(handles[1][n], e);
                same = same && a.aliveCount() == b.aliveCount();
                for (u32 i = 0; same && i < a.aliveCount(); ++i) {
                    same = a.particleId(i) == b.particleId(i) && a.position(i) == b.position(i) && a.velocity(i) == b.velocity(i);
                }
            }
        }
        CHECK(same);
    }
}

// ---------------------------------------------------------------------------------------------
// O2: starting an effect copied it whole, vector fields included, and allocated and cleared its simulators.
namespace {

// The most bytes allocated by one start among several, once each effect was played before.
u64 bytesPerStart(VfxWorld& world, const std::vector<VfxSystem>& effects) {
    const cyntest::AllocCount counting;
    std::vector<VfxInstanceHandle> alive;
    u64 worst = 0;
    for (u32 round = 0; round < 4; ++round) {
        for (const VfxSystem& sys : effects) {
            const u64 before = cyntest::gAllocBytes.load();
            alive.push_back(world.spawn(sys, {}));
            CHECK(alive.back().valid());
            worst = round == 0 ? 0u : std::max(worst, cyntest::gAllocBytes.load() - before);
        }
        world.tick(kDt);
        while (!alive.empty()) {
            CHECK(world.destroy(alive.back()));
            alive.pop_back();
        }
    }
    return worst;
}

VfxSystem makeFieldSystem(u32 side) {
    VfxSystem sys("Field");
    VfxEmitter e = cyntest::makePlacedEmitter(3);
    VectorField3D& f = e.graph.find<VectorField>()->field;
    f.nx = f.ny = f.nz = side;
    f.data.resize(static_cast<std::size_t>(side) * side * side);
    for (std::size_t i = 0; i < f.data.size(); ++i) {
        f.data[i] = {static_cast<f32>(i % 7) - 3.0f, static_cast<f32>(i % 5) - 2.0f, static_cast<f32>(i % 3)};
    }
    sys.addEmitter(e);
    return sys;
}

} // namespace

TEST_CASE("O2: an effect played again takes the memory of those that ended") {
    VfxSystem large("Large");
    large.addEmitter(makeSparksEmitter(100000));
    VfxSystem small("Small");
    small.addEmitter(makeSparksEmitter(1000));
    const std::vector<VfxSystem> effects{large, small, cyntest::makeSmokeAndFireSystem(SimTarget::Cpu, 16), makeFieldSystem(64)};
    VfxWorld world;
    const u64 bytes = bytesPerStart(world, effects);
    CHECK_MSG(bytes < 64u * 1024u, std::to_string(bytes) + " bytes");

    // The game decides how much is kept.
    VfxWorldConfig cfg;
    cfg.spareSimulatorBytes = 0;
    VfxWorld frugal(cfg);
    CHECK(bytesPerStart(frugal, effects) > 1000000u);
}

TEST_CASE("O2: the first start of a large effect does not touch all its memory") {
    // As many events as asked, but never more than one of each kind per particle.
    VfxEmitter e = makeBurstEmitter("E", 10, 1.0f, 64);
    e.add(EmitEventOnDeath{1000000u});
    VfxSystem sys("Events");
    sys.addEmitter(e);
    VfxWorld world;
    const cyntest::AllocCount counting;
    const u64 before = cyntest::gAllocBytes.load();
    CHECK(world.spawn(sys, {}).valid());
    const u64 bytes = cyntest::gAllocBytes.load() - before;
    CHECK_MSG(bytes < 100000u, std::to_string(bytes) + " bytes");
}

TEST_CASE("O2: a simulation is the same in the memory of another") {
    VfxSystem sparks("Sparks");
    sparks.addEmitter(makeSparksEmitter(3000));
    VfxSystem other("Other");
    other.addEmitter(cyntest::makeAuxEmitter(SimTarget::Cpu));
    const std::vector<VfxSystem> effects{sparks, other, cyntest::makeSmokeAndFireSystem(SimTarget::Cpu, 12), makeFieldSystem(8)};
    VfxWorld used;
    (void)bytesPerStart(used, effects);
    for (const VfxSystem& sys : effects) {
        // Memory left by a longer play of all of them.
        std::vector<VfxInstanceHandle> before;
        for (const VfxSystem& s : effects) {
            before.push_back(used.spawn(s, {}));
        }
        for (int i = 0; i < 40; ++i) {
            used.tick(kDt);
        }
        for (const VfxInstanceHandle h : before) {
            CHECK(used.destroy(h));
        }
        VfxWorld fresh;
        const VfxInstanceHandle a = used.spawn(sys, {});
        const VfxInstanceHandle b = fresh.spawn(sys, {});
        for (int i = 0; i < 40; ++i) {
            used.tick(kDt);
            fresh.tick(kDt);
        }
        for (u32 e = 0; e < sys.emitters().size(); ++e) {
            CHECK_MSG(worstGap(used, a, fresh, b, e, e) == 0.0, sys.name() + ": " + std::to_string(worstGap(used, a, fresh, b, e, e)));
        }
        if (!sys.fluids().empty()) {
            const std::span<const Vec4> fa = used.cpuFluid(a, 0)->velocity();
            const std::span<const Vec4> fb = fresh.cpuFluid(b, 0)->velocity();
            CHECK(std::equal(fa.begin(), fa.end(), fb.begin(), fb.end()));
        }
        CHECK(used.destroy(a));
    }
}

TEST_CASE("O2: the large arrays are shared by the copies, and separate once one is changed") {
    VfxSystem sys = makeFieldSystem(8);
    const VfxSystem before = sys;
    const auto field = [](const VfxSystem& s) -> const VectorField3D& { return s.emitters()[0].graph.find<VectorField>()->field; };
    CHECK(field(before).data.sharesWith(field(sys).data) && field(before) == field(sys));
    VfxWorld world;
    const VfxInstanceHandle a = world.spawn(sys, {});
    const VfxInstanceHandle b = world.spawn(sys, {});
    CHECK(field(*world.system(a)).data.sharesWith(field(sys).data));
    // In game, in one of the instances only.
    for (VfxModule& m : world.system(a)->emitters()[0].graph.modules()) {
        if (auto* vf = std::get_if<VectorField>(&m)) {
            for (Vec3& v : vf->field.data) {
                v = {0.0f, 0.0f, 50.0f};
            }
        }
    }
    CHECK(!field(*world.system(a)).data.sharesWith(field(sys).data));
    CHECK(field(before) == field(sys) && field(*world.system(b)) == field(sys) && !(field(*world.system(a)) == field(sys)));
    for (int i = 0; i < 20; ++i) {
        world.tick(kDt);
    }
    const f64 gap = worstGap(world, a, world, b);
    CHECK_MSG(gap > 10.0, std::to_string(gap)); // read by the simulation

    // A destroyed instance keeps nothing: the effect changed alone is not copied.
    VfxSystem alone = makeFieldSystem(8);
    CHECK(world.destroy(world.spawn(alone, {})));
    SharedArray<Vec3>& data = alone.emitters()[0].graph.find<VectorField>()->field.data;
    const Vec3* const where = std::as_const(data).data();
    CHECK(data.data() == where);

    // As the vector it replaces.
    SharedArray<Vec3> t{{1.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}};
    SharedArray<Vec3> u = t;
    u.push_back({3.0f, 0.0f, 0.0f});
    CHECK(t.size() == 2u && u.size() == 3u && u[2].x == 3.0f && t[1] == u[1] && !(t == u));
    u.resize(2);
    CHECK(t == u && !t.sharesWith(u));
    u.clear();
    CHECK(u.empty() && u.begin() == u.end() && u == SharedArray<Vec3>{});
    u = std::vector<Vec3>(5, Vec3{1.0f, 1.0f, 1.0f});
    CHECK(u.size() == 5u && u[4].y == 1.0f);
}

// ---------------------------------------------------------------------------------------------
// A1: nothing told that an effect was over, nor removed it.
namespace {

// The tick from which nothing is left to see for good, and the one isFinished() says so (0: never).
struct Ending {
    u32 lastSeen = 0;
    u32 finished = 0;
};

Ending playToTheEnd(const VfxSystem& sys, u32 ticks, VfxWorldConfig cfg = {}) {
    VfxWorld world(cfg);
    const VfxInstanceHandle h = world.spawn(sys, {});
    CHECK(h.valid() && !world.isFinished(h));
    Ending end;
    for (u32 t = 1; t <= ticks; ++t) {
        world.tick(kDt);
        for (u32 e = 0; e < sys.emitters().size(); ++e) {
            const CpuParticleSim* sim = world.cpuSimulator(h, e);
            end.lastSeen = sim != nullptr && sim->aliveCount() > 0 ? t : end.lastSeen;
        }
        if (world.isFinished(h) && end.finished == 0) {
            end.finished = t;
        }
        CHECK(world.isFinished(h) == (end.finished != 0)); // for good
    }
    return end;
}

std::string text(const Ending& e) { return "seen until " + std::to_string(e.lastSeen) + ", finished at " + std::to_string(e.finished); }

VfxSystem only(const VfxEmitter& e) {
    VfxSystem sys("Only");
    sys.addEmitter(e);
    return sys;
}

VfxSystem makeShortRocket(bool childFirst) {
    VfxSystem sys = makeRocketSystem(SimSpace::Local, SimSpace::Local, childFirst);
    *sys.findEmitter("Sparks")->graph.find<InitLifetime>() = InitLifetime{0.2f, 0.4f};
    return sys;
}

VfxSystem onGpu(VfxSystem sys) {
    for (VfxEmitter& e : sys.emitters()) {
        e.target = SimTarget::Gpu;
    }
    return sys;
}

} // namespace

TEST_CASE("A1: an effect is finished once nothing can be born and nothing is left") {
    VfxEmitter burst = makeBurstEmitter("Burst", 20, 0.5f);
    VfxEmitter late = burst;
    late.startDelay = 0.7f;
    VfxEmitter repeated = burst;
    *repeated.graph.find<SpawnBurst>() = SpawnBurst{0.1f, 5u, 0.4f, 4u};
    VfxEmitter shortRate = burst;
    shortRate.graph.find<SpawnBurst>()->count = 0;
    shortRate.add(SpawnRate{50.0f});
    shortRate.duration = 1.0f;
    shortRate.looping = 0;
    const std::pair<const char*, VfxSystem> cases[] = {{"burst", only(burst)},         {"late", only(late)},   {"repeated", only(repeated)},
                                                       {"short rate", only(shortRate)}, {"rocket", makeShortRocket(false)}, {"child first", makeShortRocket(true)}};
    for (const auto& [name, sys] : cases) {
        const Ending cpu = playToTheEnd(sys, 600);
        CHECK_MSG(cpu.lastSeen > 0 && cpu.finished > cpu.lastSeen && cpu.finished <= cpu.lastSeen + 3u, std::string(name) + ": " + text(cpu));
        // Without reading the GPU back: when the last particle that may be there has lived its time.
        const Ending gpu = playToTheEnd(onGpu(sys), 600);
        CHECK_MSG(gpu.finished >= cpu.lastSeen && gpu.finished <= cpu.lastSeen + 120u, std::string(name) + " on the GPU: " + text(gpu));
    }
}

TEST_CASE("A1: an effect that goes on is not finished") {
    VfxEmitter fountain = makeBurstEmitter("Fountain", 1, 0.2f);
    fountain.add(SpawnRate{30.0f});
    VfxEmitter looping = makeBurstEmitter("Loop", 3, 0.2f);
    looping.duration = 1.0f; // nothing to see for 0.8 s in every loop
    looping.looping = 1;
    VfxEmitter endless = makeBurstEmitter("Endless", 3, 0.2f);
    *endless.graph.find<SpawnBurst>() = SpawnBurst{0.0f, 3u, 1.5f, 0u};
    for (const VfxEmitter& e : {fountain, looping, endless}) {
        CHECK_MSG(playToTheEnd(only(e), 400).finished == 0u, e.name);
        CHECK_MSG(playToTheEnd(onGpu(only(e)), 400).finished == 0u, e.name);
    }
    // Paused by the distance: what is left of it plays when the camera comes back.
    VfxWorld world;
    const VfxInstanceHandle h = world.spawn(only(makeBurstEmitter("Burst", 20, 0.5f)), {});
    VfxCamera camera;
    int finished = 0;
    for (int i = 1; i <= 120; ++i) {
        camera.position = {i <= 10 || i > 60 ? 0.0 : 1.0e6, 0.0, 0.0};
        world.setCamera(camera);
        world.tick(kDt);
        finished = finished == 0 && world.isFinished(h) ? i : finished;
    }
    CHECK_MSG(finished >= 80 && finished <= 84, std::to_string(finished)); // 0.5 s and the 50 ticks away
    // A rate set to 0 in game ends the effect.
    VfxSystem sys = only(fountain);
    sys.exposeParam("Rate", {30.0f, 0.0f, 0.0f, 0.0f});
    sys.bindParam("Rate", "Fountain", static_cast<u32>(fountain.graph.size()) - 1u, "rate");
    const VfxInstanceHandle f = world.spawn(sys, {});
    world.setCamera({});
    for (int i = 0; i < 60; ++i) {
        world.tick(kDt);
    }
    CHECK(!world.isFinished(f));
    CHECK(world.setParam(f, "Rate", {}).isOk());
    for (int i = 0; i < 20; ++i) {
        world.tick(kDt);
    }
    CHECK(world.isFinished(f));
}

TEST_CASE("A1: a fluid ends once its sources are off and its smoke gone") {
    for (const SimTarget target : {SimTarget::Cpu, SimTarget::Gpu}) {
        VfxSystem sys("Smoke");
        FluidGridDesc fd = cyntest::makeSmokeAndFireSystem(target, 8).fluids()[0];
        fd.densityDissipation = fd.temperatureDissipation = fd.fuelDissipation = 4.0f;
        sys.addFluid(fd);
        VfxWorld world;
        const VfxInstanceHandle h = world.spawn(sys, {});
        for (int i = 0; i < 120; ++i) {
            world.tick(kDt);
        }
        CHECK(!world.isFinished(h));
        for (FluidSource& s : world.system(h)->fluids()[0].sources) {
            s.enabled = 0;
        }
        for (int i = 0; i < 60; ++i) {
            world.tick(kDt);
        }
        CHECK(!world.isFinished(h));
        for (int i = 0; i < 60; ++i) { // a thousandth is left after 1.8 s
            world.tick(kDt);
        }
        CHECK(world.isFinished(h));
        if (const CpuFluidSim* sim = world.cpuFluid(h, 0)) {
            f32 most = 0.0f;
            for (const Vec4& s : sim->scalars()) {
                most = std::max(most, s.x);
            }
            CHECK_MSG(most < 0.01f, std::to_string(most));
        }
    }
}

TEST_CASE("A1: a finished effect goes away by itself when asked") {
    CallbackSink sink;
    u32 events = 0;
    sink.fn = [&](std::span<const VfxEvent> e) { events += static_cast<u32>(e.size()); };
    VfxWorldConfig cfg;
    cfg.events = &sink;
    const VfxSystem sys = makeShortRocket(false);
    auto count = [&](bool automatic) {
        events = 0;
        cfg.autoDestroy = automatic;
        VfxWorld world(cfg);
        VfxInstanceHandle h[8]{};
        for (VfxInstanceHandle& one : h) {
            one = world.spawn(sys, {});
        }
        CHECK(world.setAutoDestroy(h[3], !automatic));
        for (int i = 0; i < 600; ++i) {
            const cyntest::AllocCount allocations;
            world.tick(kDt);
            CHECK_MSG(allocations.count() == 0u, std::to_string(i) + ": " + std::to_string(allocations.count()));
        }
        for (u32 i = 0; i < 8; ++i) {
            const bool kept = (i == 3) == automatic;
            CHECK((world.system(h[i]) != nullptr) == kept);
            CHECK(world.isFinished(h[i])); // or gone
            CHECK(world.destroy(h[i]) == kept);
        }
        world.tick(kDt);
        CHECK(world.stats().instances == 0u);
        return events;
    };
    const u32 kept = count(false);
    CHECK(kept > 0u);
    CHECK_MSG(count(true) == kept, std::to_string(kept)); // no event lost
    CHECK(!VfxWorld().setAutoDestroy({}, true));
}

// ---------------------------------------------------------------------------------------------
// A2: an effect had a position only. Turning the flame of an engine took another effect.
namespace {

VfxPlacement tilted(f32 scale = 2.5f) {
    return {cyskalyr::normalize(Quat::fromAxisAngle(Vec3::up(), 0.9f) * Quat::fromAxisAngle(Vec3::right(), -0.6f)), scale};
}

bool place(VfxWorld& world, VfxInstanceHandle h, const VfxPlacement& p) {
    return world.setRotation(h, p.rotation) && world.setScale(h, p.scale);
}

// Largest distance (cm) between the particles of `placed` and those of `plain`, once these are placed.
f64 worstPlacement(const CpuParticleSim& plain, const CpuParticleSim& placed, const VfxPlacement& p) {
    if (plain.aliveCount() != placed.aliveCount() || plain.aliveCount() == 0) {
        return 1e300;
    }
    f64 worst = 0.0;
    for (u32 i = 0; i < plain.aliveCount(); ++i) {
        if (plain.particleId(i) != placed.particleId(i)) {
            return 1e300;
        }
        worst = std::max(worst, static_cast<f64>(cyskalyr::length(p.toWorld(plain.position(i)) - placed.position(i))));
        worst = std::max(worst, 0.1 * static_cast<f64>(cyskalyr::length(p.toWorld(plain.velocity(i)) - placed.velocity(i))));
        if (plain.layout().has(AttributeId::Size)) {
            worst = std::max(worst, std::abs(static_cast<f64>(plain.stream(AttributeId::Size)[i]) * p.scale -
                                             placed.stream(AttributeId::Size)[i]));
        }
    }
    return worst;
}

} // namespace

TEST_CASE("A2: a turned and scaled effect is the same one, seen turned and larger") {
    for (u32 which = 0; which < cyntest::kOrientedEmitters; ++which) {
        for (const bool moving : {false, true}) {
            VfxSystem sys("Oriented");
            sys.addEmitter(cyntest::makeOrientedEmitter(which));
            VfxWorld world;
            const VfxInstanceHandle plain = world.spawn(sys, {});
            const VfxInstanceHandle placed = world.spawn(sys, {});
            VfxPlacement p = tilted();
            CHECK(place(world, placed, p));
            for (int i = 0; i < 90; ++i) {
                if (moving) { // the living particles go with it
                    p.rotation = cyskalyr::normalize(Quat::fromAxisAngle(Vec3::up(), 0.05f) * p.rotation);
                    p.scale = 2.0f + 0.01f * static_cast<f32>(i);
                    CHECK(place(world, placed, p));
                }
                const cyntest::AllocCount allocations;
                world.tick(kDt);
                CHECK(allocations.count() == 0u);
            }
            const f64 gap = worstPlacement(*world.cpuSimulator(plain, 0), *world.cpuSimulator(placed, 0), p);
            CHECK_MSG(gap < 0.2, std::to_string(which) + (moving ? " (moving): " : ": ") + std::to_string(gap) + " cm");
        }
    }
}

TEST_CASE("A2: the particles of a World emitter are born turned and scaled, then live in the world") {
    // Those without a module that has a place in the world: it would keep it.
    for (const u32 which : {0u, 4u}) {
        VfxEmitter e = cyntest::makeOrientedEmitter(which, SimTarget::Cpu, SimSpace::World);
        if (which == 0) {
            e.add(Gravity{});
            e.add(Drag{0.5f, {30.0f, 0.0f, 10.0f}});
        }
        VfxSystem sys("Oriented");
        sys.addEmitter(e);
        VfxWorld world;
        const VfxInstanceHandle plain = world.spawn(sys, {});
        const VfxInstanceHandle large = world.spawn(sys, {});
        CHECK(world.setScale(large, 3.0f));
        for (int i = 0; i < 60; ++i) {
            world.tick(kDt);
        }
        const f64 gap = worstPlacement(*world.cpuSimulator(plain, 0), *world.cpuSimulator(large, 0), {{}, 3.0f});
        CHECK_MSG(gap < 0.2, std::to_string(which) + ": " + std::to_string(gap) + " cm");
    }
    // An engine: its flame leaves along the axis of the effect, and does not turn with it afterwards.
    VfxEmitter flame;
    flame.name = "Flame";
    flame.space = SimSpace::World;
    flame.capacity = 1024;
    flame.localOffset = {100.0f, 0.0f, 0.0f};
    flame.add(SpawnRate{600.0f});
    flame.add(InitCone{{}, {1.0f, 0.0f, 0.0f}, 0.0f, 300.0f, 300.0f});
    flame.add(InitLifetime{100.0f, 100.0f});
    VfxSystem engine("Engine");
    engine.addEmitter(flame);
    VfxWorld world;
    const WorldPos at{1000.0, 2000.0, 3000.0};
    const VfxInstanceHandle h = world.spawn(engine, at);
    CHECK(world.setRotation(h, Quat::fromAxisAngle(Vec3::up(), cyskalyr::kPi * 0.5f)));
    world.tick(kDt);
    const CpuParticleSim& sim = *world.cpuSimulator(h, 0);
    const u32 before = sim.aliveCount();
    CHECK(before > 5u);
    CHECK(farthestFrom(world, h, 0, at + WorldPos{0.0, 100.0, 0.0}) < 0.01);
    CHECK(world.setRotation(h, Quat::identity()));
    world.tick(kDt);
    CHECK(sim.aliveCount() > before);
    for (u32 i = 0; i < sim.aliveCount(); ++i) {
        const Vec3 expected = sim.particleId(i) < before ? Vec3{0.0f, 300.0f, 0.0f} : Vec3{300.0f, 0.0f, 0.0f};
        CHECK(cyskalyr::length(sim.velocity(i) - expected) < 0.01f);
    }
}

TEST_CASE("A2: gravity and wind keep their direction in the world") {
    for (const SimSpace space : {SimSpace::Local, SimSpace::World}) {
        VfxEmitter e = makeBurstEmitter("Drop", 10, 100.0f);
        e.space = space;
        e.add(Gravity{});
        VfxEmitter blown = makeBurstEmitter("Blown", 10, 100.0f);
        blown.space = space;
        blown.add(Drag{100.0f, {50.0f, 20.0f, 0.0f}});
        VfxSystem sys("Weather");
        sys.addEmitter(e);
        sys.addEmitter(blown);
        VfxWorld world;
        const VfxInstanceHandle h = world.spawn(sys, {});
        CHECK(place(world, h, tilted(2.0f)));
        for (int i = 0; i < 31; ++i) { // the first one gives birth
            world.tick(kDt);
        }
        const Vec3 fall = world.cpuSimulator(h, 0)->velocity(0);
        CHECK_MSG(cyskalyr::length(fall - Vec3{0.0f, 0.0f, -981.0f}) < 0.5f, std::to_string(fall.x) + " " + std::to_string(fall.z));
        CHECK(cyskalyr::length(world.cpuSimulator(h, 1)->velocity(0) - Vec3{100.0f, 40.0f, 0.0f}) < 0.1f);
    }
}

TEST_CASE("A2: the fluid grids turn with the effect, their smoke still rises") {
    // Nothing pulls on the gas: the same plume, turned, for the particles of both spaces.
    VfxSystem still = cyntest::makeSmokeAndFireSystem(SimTarget::Cpu, 16);
    still.fluids()[0].temperatureLift = 0.0f;
    still.fluids()[0].densityWeight = 0.0f;
    VfxEmitter embers = still.emitters()[0];
    still.emitters().clear(); // without the one that draws the smoke
    still.addEmitter(embers);
    embers.name = "WorldEmbers";
    embers.space = SimSpace::World;
    still.addEmitter(embers);
    VfxWorld world;
    const VfxInstanceHandle plain = world.spawn(still, {});
    const VfxInstanceHandle placed = world.spawn(still, {});
    CHECK(place(world, placed, tilted()));
    for (int i = 0; i < 60; ++i) {
        world.tick(kDt);
    }
    for (u32 e = 0; e < 2; ++e) {
        const f64 gap = worstPlacement(*world.cpuSimulator(plain, e), *world.cpuSimulator(placed, e), tilted());
        CHECK_MSG(gap < 0.5, std::to_string(e) + ": " + std::to_string(gap) + " cm");
    }
    // Hot gas in the middle of a grid lying on its side.
    VfxSystem hot("Hot");
    FluidGridDesc grid;
    grid.name = "Gas";
    grid.dimX = grid.dimY = grid.dimZ = 16;
    grid.cellSize = 10.0f;
    grid.origin = {-80.0f, -80.0f, -80.0f};
    grid.temperatureLift = 400.0f;
    FluidSource source;
    source.position = {80.0f, 80.0f, 80.0f};
    source.radius = 25.0f;
    source.velocityRate = 0.0f;
    source.temperature = 4.0f;
    source.temperatureRate = 10.0f;
    grid.sources.push_back(source);
    hot.addFluid(grid);
    hot.addEmitter(makeBurstEmitter("Any", 1));
    const VfxInstanceHandle h = world.spawn(hot, {});
    const Quat onItsSide = Quat::fromAxisAngle(Vec3::right(), cyskalyr::kPi * 0.5f);
    CHECK(world.setRotation(h, onItsSide));
    for (int i = 0; i < 60; ++i) {
        world.tick(kDt);
    }
    const CpuFluidSim& gas = *world.cpuFluid(h, 0);
    Vec3 middle{};
    f32 heat = 0.0f;
    for (u32 c = 0; c < gas.cellCount(); ++c) {
        const Vec3 cell{static_cast<f32>(c % 16) * 10.0f - 75.0f, static_cast<f32>(c / 16 % 16) * 10.0f - 75.0f,
                        static_cast<f32>(c / 256) * 10.0f - 75.0f};
        middle += cell * gas.scalars()[c].y;
        heat += gas.scalars()[c].y;
    }
    middle = cyskalyr::rotate(onItsSide, middle / heat); // in the world
    CHECK_MSG(middle.z > 5.0f && std::abs(middle.x) < 0.5f && std::abs(middle.y) < 0.5f,
              std::to_string(middle.x) + " " + std::to_string(middle.y) + " " + std::to_string(middle.z));
}

TEST_CASE("A2: sub-emitters are born where the parent died, in an effect that turns") {
    const WorldPos at{500.0, 2000.0, 300.0};
    for (const bool childFirst : {false, true}) {
        VfxWorld world;
        const VfxInstanceHandle h = world.spawn(makeRocketSystem(SimSpace::Local, SimSpace::Local, childFirst), at);
        VfxPlacement p = tilted();
        for (int i = 0; i < 20; ++i) {
            p.rotation = cyskalyr::normalize(Quat::fromAxisAngle(Vec3::up(), 0.2f) * p.rotation);
            CHECK(place(world, h, p));
            world.tick(kDt);
        }
        const f64 away = farthestFrom(world, h, childFirst ? 0u : 1u, at + WorldPos(p.toWorld({10.0f, 20.0f, 30.0f})));
        CHECK_MSG(away < 0.1, (childFirst ? "child first: " : "") + std::to_string(away) + " cm away");
    }
}

TEST_CASE("A2: a paused effect finds its particles where it is when it goes on") {
    VfxSystem sys("Oriented");
    sys.addEmitter(cyntest::makeOrientedEmitter(1));
    sys.emitters()[0].lod.cullBehavior = CullBehavior::Pause;
    sys.emitters()[0].lod.maxDistance = 5000.0f;
    VfxWorld world;
    const VfxInstanceHandle plain = world.spawn(sys, {});
    const VfxInstanceHandle placed = world.spawn(sys, {});
    for (int i = 0; i < 40; ++i) {
        if (i == 10) {
            world.setCamera(VfxCamera{.position = {10000.0, 0.0, 0.0}});
            CHECK(place(world, placed, tilted(0.5f)));
        } else if (i == 20) {
            world.setCamera({});
            CHECK(place(world, placed, tilted()));
        }
        world.tick(kDt);
    }
    const f64 gap = worstPlacement(*world.cpuSimulator(plain, 0), *world.cpuSimulator(placed, 0), tilted());
    CHECK_MSG(gap < 0.2, std::to_string(gap) + " cm");
}

TEST_CASE("A2: the turns of the GPU steps given up are not lost") {
    VfxSystem sys("Oriented");
    sys.addEmitter(cyntest::makeOrientedEmitter(0, SimTarget::Gpu));
    VfxWorldConfig cfg;
    cfg.maxQueuedGpuTicks = 4;
    VfxWorld world(cfg);
    world.queueGpuFrames(true);
    const VfxInstanceHandle h = world.spawn(sys, {});
    VfxPlacement now;
    Vec3 mark{100.0f, 20.0f, -30.0f}; // carried by the steps that are run
    const Vec3 start = mark;
    const auto run = [&] {
        for (const GpuEmitterFrame& f : world.gpuFrames()) {
            if ((f.constants.emitter.z & gpu::CYN_FRAME_FLAG_TURNED) != 0u) {
                const gpu::float4 q = f.constants.turn;
                mark = cyskalyr::rotate(Quat{q.x, q.y, q.z, q.w}, mark * f.constants.originShift.w);
            }
        }
        world.consumeGpuFrames(world.tickCount());
    };
    for (int i = 0; i < 30; ++i) {
        now.rotation = cyskalyr::normalize(Quat::fromAxisAngle(i % 2 == 0 ? Vec3::up() : Vec3::right(), 0.3f) * now.rotation);
        now.scale = 1.0f + 0.1f * static_cast<f32>(i % 7);
        CHECK(place(world, h, now));
        world.tick(kDt);
        if (i == 5) {
            run();
        } else if (i == 17) {
            world.consumeGpuFrames(0); // nothing
        }
    }
    CHECK(world.stats().droppedGpuFrames > 10u);
    run();
    CHECK_MSG(cyskalyr::length(mark - now.toWorld(start)) < 0.01f, std::to_string(cyskalyr::length(mark - now.toWorld(start))));
}

TEST_CASE("A2: culling follows the scale, and what is no placement is refused") {
    VfxSystem sys("Oriented");
    VfxEmitter e = makeBurstEmitter("Ball", 10, 100.0f);
    e.boundsRadius = 100.0f;
    e.lod.frustumCulling = 1;
    e.lod.cullBehavior = CullBehavior::Pause;
    sys.addEmitter(e);
    VfxWorld world;
    VfxCamera camera;
    for (Plane& p : camera.frustum.planes) {
        p = Plane{{0.0f, 1.0f, 0.0f}, 0.0f}; // sees what is on its right
    }
    world.setCamera(camera);
    const VfxInstanceHandle h = world.spawn(sys, {0.0, -150.0, 0.0});
    world.tick(kDt);
    CHECK(world.emitterInfo(h, 0).culled);
    CHECK(world.setScale(h, 2.0f));
    world.tick(kDt);
    CHECK(!world.emitterInfo(h, 0).culled);

    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();
    CHECK(!world.setScale(h, 0.0f) && !world.setScale(h, -1.0f) && !world.setScale(h, nan) && !world.setScale(h, inf));
    CHECK(!world.setRotation(h, {0.0f, 0.0f, 0.0f, 0.0f}) && !world.setRotation(h, {nan, 0.0f, 0.0f, 1.0f}));
    CHECK(!world.setScale({}, 1.0f) && !world.setRotation({}, Quat::identity()));
    CHECK(world.setRotation(h, {0.0f, 0.0f, 3.0f, 0.0f})); // of any length
    CHECK(world.instancePlacement(h) == (VfxPlacement{{0.0f, 0.0f, 1.0f, 0.0f}, 2.0f}));
}

// ---------------------------------------------------------------------------------------------
// B15, the same loop elsewhere: the particles an event asks for were counted one by one, those without room too.
TEST_CASE("B15: an event that asks for billions of particles costs nothing") {
    VfxSystem sys = makeRocketSystem(SimSpace::Local, SimSpace::Local);
    SpawnFromEvents& from = *sys.emitters()[1].graph.find<SpawnFromEvents>();
    from.countPerEvent = 0xFFFFFFFFu;
    from.maxSpawnsPerFrame = 5000u;
    sys.emitters()[1].capacity = 1000u;
    VfxWorld world;
    const VfxInstanceHandle h = world.spawn(sys, {});
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 12; ++i) {
        world.tick(kDt);
    }
    const f64 ms = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
    CHECK_MSG(ms < 200.0, std::to_string(ms) + " ms");
    CHECK(world.cpuSimulator(h, 1)->aliveCount() == 1000u);
}

// ---------------------------------------------------------------------------------------------
// B18: the order to kill the particles on the GPU must reach it, even if the step that carries it is given up.
TEST_CASE("B18: a killed GPU emitter clears its particles once, at the first step that is run") {
    VfxSystem sys("Killed");
    VfxEmitter e = makeBurstEmitter("Any", 10, 100.0f);
    e.target = SimTarget::Gpu;
    e.lod.maxDistance = 5000.0f;
    e.lod.cullBehavior = CullBehavior::Kill;
    sys.addEmitter(e);
    for (const bool dropped : {false, true}) {
        VfxWorldConfig cfg;
        cfg.maxQueuedGpuTicks = 4;
        VfxWorld world(cfg);
        world.queueGpuFrames(true);
        const VfxInstanceHandle h = world.spawn(sys, {});
        world.tick(kDt);
        const auto orders = [&] {
            u32 n = 0;
            for (const GpuEmitterFrame& f : world.gpuFrames()) {
                n += (f.constants.emitter.z & gpu::CYN_FRAME_FLAG_CLEAR) != 0u ? 1u : 0u;
            }
            return n;
        };
        CHECK(orders() == 0u);
        world.consumeGpuFrames(world.tickCount());
        world.setCamera(VfxCamera{.position = {10000.0, 0.0, 0.0}});
        for (int i = 0; i < 3; ++i) {
            world.tick(kDt);
        }
        CHECK(world.gpuFrames().empty());
        CHECK(world.isFinished(h)); // its only burst is gone
        world.setCamera({});
        for (int i = 0; i < (dropped ? 20 : 2); ++i) {
            world.tick(kDt);
        }
        CHECK(orders() == 1u);
        CHECK((world.gpuFrames().front().constants.emitter.z & gpu::CYN_FRAME_FLAG_CLEAR) != 0u);
        world.consumeGpuFrames(world.tickCount());
        world.tick(kDt);
        CHECK(orders() == 0u);
    }
}

// ---------------------------------------------------------------------------------------------
// B19: an explosion that could not have its particles in time never had them.
TEST_CASE("B19: an explosion asked for while the budget is reached comes when there is room") {
    VfxWorldConfig cfg;
    cfg.maxCpuParticles = 1000;
    cfg.autoDestroy = true;
    VfxWorld world(cfg);
    (void)world.spawn(only(makeBurstEmitter("Crowd", 1000, 0.5f, 2000)), {});
    world.tick(kDt);
    const VfxInstanceHandle h = world.spawn(only(makeBurstEmitter("Explosion", 50, 2.0f)), {});
    const VfxInstanceHandle brief = world.spawn(only(makeBurstEmitter("Flash", 50, 0.1f)), {}); // over before there is room
    world.tick(kDt);
    CHECK(world.cpuSimulator(h, 0)->aliveCount() == 0u);
    for (int i = 0; i < 60; ++i) {
        world.tick(kDt);
    }
    CHECK(world.system(brief) == nullptr);
    CHECK(world.system(h) != nullptr && world.cpuSimulator(h, 0)->aliveCount() == 50u);
    for (int i = 0; i < 120; ++i) {
        world.tick(kDt);
    }
    CHECK(world.system(h) == nullptr);
}

TEST_CASE("B19: an effect too far for any particle is over after their time") {
    for (const bool gpuToo : {false, true}) {
        const VfxSystem sys = only(makeBurstEmitter("Explosion", 50, 1.0f));
        VfxWorldConfig cfg;
        cfg.autoDestroy = true;
        VfxWorld world(cfg);
        world.setCamera(VfxCamera{.position = {50000.0, 0.0, 0.0}}); // level 3
        const VfxInstanceHandle h = world.spawn(gpuToo ? onGpu(sys) : sys, {});
        for (int i = 0; i < 50; ++i) {
            world.tick(kDt);
        }
        CHECK(world.system(h) != nullptr);
        for (int i = 0; i < 30; ++i) {
            world.tick(kDt);
        }
        CHECK(world.system(h) == nullptr);
    }
}

// The same loss on the GPU, when the step of the burst is given up because nobody runs the steps.
TEST_CASE("B19: the bursts of the GPU steps given up come with the next ones") {
    VfxEmitter e = makeBurstEmitter("Explosion", 50, 1.0f);
    e.target = SimTarget::Gpu;
    e.add(SpawnBurst{0.05f, 7u, 0.0f, 1u});
    e.add(SpawnRate{60.0f});
    e.add(SpawnBurst{0.0f, 3u, 0.1f, 0u}); // comes again
    e.duration = 0.2f;
    e.looping = 0;
    for (const int idle : {0, 30, 600}) { // ticks without rendering
        VfxWorldConfig cfg;
        cfg.maxQueuedGpuTicks = 4;
        cfg.autoDestroy = true;
        VfxWorld world(cfg);
        world.queueGpuFrames(true);
        const VfxInstanceHandle h = world.spawn(only(e), {});
        for (int i = 0; i < idle; ++i) {
            world.tick(kDt);
        }
        CHECK((world.system(h) == nullptr) == (idle == 600)); // nothing waits for ever
        std::vector<bool> ids(4096, false);
        u32 born = 0;
        u32 twice = 0;
        for (int i = 0; i < 30; ++i) {
            world.tick(kDt);
            for (const GpuEmitterFrame& f : world.gpuFrames()) {
                born += f.constants.frame.y;
                for (u32 k = 0; k < f.constants.frame.y; ++k) {
                    const u32 id = f.constants.frame.z + k;
                    twice += id >= ids.size() || ids[id] ? 1u : 0u;
                    if (id < ids.size()) {
                        ids[id] = true;
                    }
                }
            }
            world.consumeGpuFrames(world.tickCount());
        }
        CHECK(twice == 0u);
        const u32 expected = idle == 0 ? 57u + 12u + 6u : idle == 30 ? 57u : 0u; // the rate and the last burst are not made up for
        CHECK_MSG(born >= expected && born <= expected + 4u, std::to_string(idle) + ": " + std::to_string(born));
    }
    // Killed by the distance before it was run: it does not come back.
    VfxEmitter killed = makeBurstEmitter("Killed", 50, 10.0f);
    killed.target = SimTarget::Gpu;
    killed.lod.maxDistance = 5000.0f;
    killed.lod.cullBehavior = CullBehavior::Kill;
    for (const bool kill : {false, true}) {
        VfxWorldConfig cfg;
        cfg.maxQueuedGpuTicks = 4;
        VfxWorld world(cfg);
        world.queueGpuFrames(true);
        (void)world.spawn(only(killed), {});
        world.tick(kDt);
        world.setCamera(VfxCamera{.position = {kill ? 10000.0 : 0.0, 0.0, 0.0}});
        world.tick(kDt);
        world.setCamera({});
        u32 born = 0;
        for (int i = 0; i < 20; ++i) {
            world.tick(kDt);
        }
        for (const GpuEmitterFrame& f : world.gpuFrames()) {
            born += f.constants.frame.y;
        }
        CHECK_MSG(born == (kill ? 0u : 50u), std::to_string(born));
    }
}

// ---------------------------------------------------------------------------------------------
// B20: the room kept for the GPU steps grew at every effect made, whatever became of the former ones.
TEST_CASE("B20: effects that come and go on the GPU do not take more and more memory") {
    const VfxSystem sys = cyntest::makeSmokeAndFireSystem(SimTarget::Gpu); // emitters and a fluid
    for (const bool queued : {false, true}) {
        VfxWorld world;
        world.queueGpuFrames(queued);
        std::vector<VfxInstanceHandle> living;
        const void* frames = nullptr;
        const void* fluids = nullptr;
        const auto cycle = [&](u32 count) { // returns how many times they were moved
            u32 moves = 0;
            for (u32 k = 0; k < count; ++k) {
                living.push_back(world.spawn(sys, {}));
                if (living.size() > 5) {
                    CHECK(world.destroy(living.front()));
                    living.erase(living.begin());
                }
                if (k % 3 == 0) {
                    world.tick(kDt);
                }
                moves += (world.gpuFrames().data() != frames ? 1u : 0u) + (world.gpuFluidFrames().data() != fluids ? 1u : 0u);
                frames = world.gpuFrames().data();
                fluids = world.gpuFluidFrames().data();
            }
            return moves;
        };
        const u32 first = cycle(100);
        CHECK_MSG(first <= 16u, std::to_string(first)); // both, doubled each time
        const u32 then = cycle(1000);
        CHECK_MSG(then == 0u, std::to_string(then));
    }
}

TEST_CASE("B20: every GPU step has its place, whenever the effects and the queue came") {
    const VfxSystem sys = cyntest::makeSmokeAndFireSystem(SimTarget::Gpu);
    const std::size_t emitters = sys.emitters().size();
    const std::size_t fluids = sys.fluids().size();
    for (const int order : {0, 1, 2}) { // when the queue is asked for: before, in the middle, never
        VfxWorldConfig cfg;
        cfg.maxQueuedGpuTicks = 5;
        VfxWorld world(cfg);
        world.queueGpuFrames(order == 0);
        std::vector<VfxInstanceHandle> living;
        for (int k = 0; k < 40; ++k) {
            living.push_back(world.spawn(sys, {}));
            if (k == 20 && order == 1) {
                world.queueGpuFrames(true);
            }
            const std::size_t before = world.gpuFrames().size();
            const std::size_t beforeFluids = world.gpuFluidFrames().size();
            const std::uint64_t dropped = world.stats().droppedGpuFrames;
            const cyntest::AllocCount allocations;
            world.tick(kDt);
            CHECK(allocations.count() == 0u);
            const std::size_t gone = order == 2 || (order == 1 && k < 20) ? before : static_cast<std::size_t>(world.stats().droppedGpuFrames - dropped);
            CHECK(world.gpuFrames().size() + gone == before + living.size() * emitters);
            CHECK(world.gpuFluidFrames().size() + gone / emitters * fluids == beforeFluids + living.size() * fluids);
            if (k % 4 == 3) { // its queued steps stay
                CHECK(world.destroy(living.front()));
                living.erase(living.begin());
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------
// B22: after 4096 effects made in its place, the handle of a destroyed one named another effect.
TEST_CASE("B22: the handle of a destroyed effect stays invalid") {
    const VfxSystem sys = only(makeBurstEmitter("Shot", 1, 0.1f, 1));
    VfxWorld world;
    const VfxInstanceHandle old = world.spawn(sys, {});
    CHECK(world.destroy(old));
    u32 revived = 0;
    for (int i = 0; i < 70000; ++i) { // more than 16 bits
        const VfxInstanceHandle h = world.spawn(sys, {});
        revived += h == old || world.system(old) != nullptr ? 1u : 0u;
        CHECK(world.destroy(h));
    }
    CHECK_MSG(revived == 0u, std::to_string(revived));
}

TEST_CASE("B22: an event names its effect, however many came before") {
    VfxEmitter e = makeBurstEmitter("Shot", 1, 10.0f, 1);
    e.add(EmitEventOnSpawn{4u});
    CallbackSink sink;
    VfxWorldConfig cfg;
    cfg.events = &sink;
    VfxWorld world(cfg);
    for (int i = 0; i < 5000; ++i) {
        CHECK(world.destroy(world.spawn(only(e), {})));
    }
    const VfxInstanceHandle h = world.spawn(only(e), {});
    u32 mine = 0;
    sink.fn = [&](std::span<const VfxEvent> events) {
        for (const VfxEvent& ev : events) {
            mine += VfxInstanceHandle{ev.instance} == h ? 1u : 0u;
        }
    };
    world.tick(kDt);
    CHECK(mine == 1u);
}

// ---------------------------------------------------------------------------------------------
// B23: sizes the game changes while an effect plays were read again at each step, its buffers were not made again.
TEST_CASE("B23: the sizes of a playing effect are those it was made with") {
    VfxEmitter parent = makeBurstEmitter("Parent", 10, 0.1f, 32);
    parent.add(EmitEventOnDeath{8u});
    VfxEmitter child = makeBurstEmitter("Child", 0, 0.5f, 64);
    child.add(SpawnFromEvents{.sourceEmitter = "Parent", .countPerEvent = 4u, .maxSpawnsPerFrame = 8u});
    VfxSystem sys("Sizes");
    sys.addEmitter(parent);
    sys.addEmitter(child);
    sys = onGpu(sys);
    FluidGridDesc grid;
    grid.target = SimTarget::Gpu;
    grid.dimX = grid.dimY = grid.dimZ = 8;
    sys.addFluid(grid);
    for (const u32 factor : {1u, 16u}) {
        VfxWorld world;
        const VfxInstanceHandle h = world.spawn(sys, {});
        for (int i = 0; i < 3; ++i) {
            world.tick(kDt);
            CHECK(world.gpuFrames().size() == 2u && world.gpuFluidFrames().size() == 1u);
            if (world.gpuFrames().size() != 2u) {
                return;
            }
            const gpu::GpuFrameConstants& p = world.gpuFrames()[0].constants;
            const gpu::GpuFrameConstants& c = world.gpuFrames()[1].constants;
            const std::string when = "x" + std::to_string(factor) + ", step " + std::to_string(i);
            CHECK_MSG(p.frame.w == 32u && c.frame.w == 64u, when);
            CHECK_MSG(p.emitter.w == 8u, when);
            CHECK_MSG(i == 0 || c.eventSpawnParams.y == 8.0f, when);
            CHECK_MSG(c.eventSpawn.z == 8u, when); // ids are kept for as many
            const gpu::GpuFluidGridDesc& g = world.gpuFluidFrames()[0].desc;
            CHECK_MSG(g.dims.x == 8u && g.dims.y == 8u && g.dims.z == 8u && g.dims.w == 1u, when);
            VfxSystem& live = *world.system(h);
            if (i == 1) {
                live.emitters()[0].capacity *= factor;
                live.emitters()[1].capacity *= factor;
                live.emitters()[0].graph.find<EmitEventOnDeath>()->maxPerFrame *= factor;
                live.emitters()[1].graph.find<SpawnFromEvents>()->maxSpawnsPerFrame *= factor;
                live.fluids()[0].dimY *= factor;
            }
        }
        // Less is possible.
        world.system(h)->emitters()[1].graph.find<SpawnFromEvents>()->maxSpawnsPerFrame = 2u;
        world.tick(kDt);
        CHECK(world.gpuFrames()[1].constants.eventSpawn.z == 2u);
    }
}

TEST_CASE("B23: no two particles share an id once an effect asks for more spawns from its events") {
    VfxEmitter parent = makeBurstEmitter("Parent", 0, 0.02f, 256);
    parent.add(SpawnRate{1200.0f});
    parent.add(EmitEventOnDeath{64u});
    VfxEmitter child = makeBurstEmitter("Child", 0, 0.3f, 8192);
    child.add(SpawnFromEvents{.sourceEmitter = "Parent", .countPerEvent = 4u, .maxSpawnsPerFrame = 8u});
    VfxSystem sys("Ids");
    sys.addEmitter(parent);
    sys.addEmitter(child);
    VfxWorld world;
    const VfxInstanceHandle h = world.spawn(sys, {});
    world.system(h)->emitters()[1].graph.find<SpawnFromEvents>()->maxSpawnsPerFrame = 1000u;
    for (int i = 0; i < 30; ++i) {
        world.tick(kDt);
    }
    const CpuParticleSim& sim = *world.cpuSimulator(h, 1);
    std::vector<u32> ids;
    for (u32 k = 0; k < sim.aliveCount(); ++k) {
        ids.push_back(sim.particleId(k));
    }
    std::sort(ids.begin(), ids.end());
    CHECK(ids.size() > 100u);
    const auto twice = ids.end() - std::unique(ids.begin(), ids.end());
    CHECK_MSG(twice == 0, std::to_string(twice) + " of " + std::to_string(ids.size()));
}

// ---------------------------------------------------------------------------------------------
// B26: the file of an effect was emptied, then written: whatever stopped it in between lost the former effect.
TEST_CASE("B26: the former file stays whole until the new one is complete") {
    namespace fs = std::filesystem;
    const fs::path folder = cyntest::tempFolder() / "b26";
    CHECK(fs::create_directories(folder));
    const fs::path file = folder / "Effect.cynebyr";
    const VfxSystem small = only(makeBurstEmitter("Small", 10));
    const VfxSystem large = makeFieldSystem(40); // 768 KB
    VfxSystem loaded;
    CHECK(saveVfxSystem(small, file).isOk());
    // Another name of the same file shows what is done to it.
    std::error_code ec;
    fs::create_hard_link(file, folder / "Former.cynebyr", ec);
    CHECK(!ec);
    CHECK(saveVfxSystem(large, file).isOk());
    CHECK(loadVfxSystem(file, loaded).isOk() && loaded.name() == large.name());
    CHECK(loadVfxSystem(folder / "Former.cynebyr", loaded).isOk() && loaded.name() == small.name());
    fs::remove(folder / "Former.cynebyr");

    // Read by another thread all along: always a whole effect.
    std::atomic<bool> over{false};
    u32 whole = 0;
    u32 broken = 0;
    std::thread reader([&] {
        while (!over) {
            VfxSystem read;
            const Status s = loadVfxSystem(file, read);
            whole += s.isOk() ? 1u : 0u;
            broken += !s.isOk() && s.code() != StatusCode::IoError ? 1u : 0u; // Windows may refuse to open it meanwhile
        }
    });
    u32 refused = 0;
    for (int i = 0; i < 60; ++i) {
        refused += saveVfxSystem(i % 2 == 0 ? small : large, file).isOk() ? 0u : 1u;
    }
    over = true;
    reader.join();
    CHECK_MSG(whole > 0u && broken == 0u, std::to_string(broken) + " broken for " + std::to_string(whole) + " whole");
    CHECK_MSG(refused == 0u, std::to_string(refused) + " of 60 refused");

    // What cannot be written says so, and leaves nothing behind.
    CHECK(!saveVfxSystem(small, folder / "Missing" / "Effect.cynebyr").isOk());
    CHECK(fs::create_directories(folder / "Folder.cynebyr" / "Full"));
    CHECK(!saveVfxSystem(small, folder / "Folder.cynebyr").isOk());
#if !defined(_WIN32)
    // As on a full disk: no file may grow beyond 64 KB.
    CHECK(saveVfxSystem(small, file).isOk());
    rlimit former{};
    CHECK(getrlimit(RLIMIT_FSIZE, &former) == 0);
    std::signal(SIGXFSZ, SIG_IGN);
    const rlimit full{65536, former.rlim_max};
    CHECK(setrlimit(RLIMIT_FSIZE, &full) == 0);
    CHECK(!saveVfxSystem(large, file).isOk());
    CHECK(setrlimit(RLIMIT_FSIZE, &former) == 0);
    CHECK(loadVfxSystem(file, loaded).isOk() && loaded.name() == small.name());
#endif
    u32 files = 0;
    for (const fs::directory_entry& entry : fs::directory_iterator(folder)) {
        files += entry.is_regular_file() ? 1u : 0u;
    }
    CHECK_MSG(files == 1u, std::to_string(files));
    fs::remove_all(folder);
}

CYN_TEST_MAIN("cynebyr_world")
