// VfxWorld as a game drives it: effects from files, callbacks during tick, sub-emitters, floating
// origin, lifetime of the instances. Each case names the defect it guards against (B1, B2...).

#include "TestHarness.h"
#include "TestScenes.h"

#include <filesystem>
#include <fstream>

using namespace cynebyr;
using cyntest::makeSparksEmitter;

namespace {

constexpr f32 kDt = 1.0f / 60.0f;

std::filesystem::path tempFile(const char* name) {
    return std::filesystem::temp_directory_path() / (std::string("cynebyr_world_") + name + ".cynebyr");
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

CYN_TEST_MAIN("cynebyr_world")
