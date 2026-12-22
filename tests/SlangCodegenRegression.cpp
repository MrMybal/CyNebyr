// Jalon 2: GraphValidator + SlangCodegen regression.
//  * validator diagnostics (dead writes, default reads, event cycles, GPU event rules, fluids)
//  * minimal SoA layout, deterministic generation, topology hash vs hot-reloadable values
//  * generated sources for several complex graphs, bindings and entry points
//  * real SPIR-V compilation of every generated entry point + the shader library via slangc
//    (when slangc is available on the machine), Slang-side layout contract.

#include "TestHarness.h"
#include "TestScenes.h"
#include "../src/core/Prelude.h"

#include "cynebyr/compiler/GraphValidator.h"
#include "cynebyr/compiler/SlangCodegen.h"

#include <bit>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace cynebyr;

namespace {

bool contains(const std::string& s, const std::string& token) { return s.find(token) != std::string::npos; }

const std::filesystem::path& outDir() { return cyntest::tempFolder(); }

#if defined(CYNEBYR_SLANGC_PATH)
constexpr bool kHaveSlangc = true;
const std::filesystem::path kSlangc = CYNEBYR_SLANGC_PATH;
#else
constexpr bool kHaveSlangc = false;
const std::filesystem::path kSlangc;
#endif

std::vector<std::filesystem::path> includeDirs() { return {CYNEBYR_SHADERS_DIR, CYNEBYR_SHARED_INCLUDE_DIR}; }

bool isSpirv(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::uint32_t magic = 0;
    f.read(reinterpret_cast<char*>(&magic), 4);
    return f && magic == 0x07230203u && std::filesystem::file_size(p) > 64;
}

// Writes the generated source and compiles every entry point to SPIR-V (one slangc process per
// entry point, run concurrently; results are checked on the main thread).
u32 compileAll(const GeneratedEmitterShader& g) {
    const std::filesystem::path src = outDir() / (g.emitterName + ".generated.slang");
    {
        std::ofstream f(src);
        f << g.source;
    }
    struct Job {
        SlangcInvocation inv;
        Status status;
        std::string log;
    };
    std::vector<Job> jobs(g.entryPoints.size());
    for (std::size_t i = 0; i < jobs.size(); ++i) {
        const ShaderEntryPoint& ep = g.entryPoints[i];
        SlangcInvocation& inv = jobs[i].inv;
        inv.slangc = kSlangc;
        inv.source = src;
        inv.entryPoint = ep.name;
        inv.stage = ep.stage;
        inv.output = outDir() / (g.emitterName + "." + ep.name + ".spv");
        inv.includeDirs = includeDirs();
        inv.capabilities = g.capabilities;
    }
    std::vector<std::thread> threads;
    for (Job& j : jobs) {
        threads.emplace_back([&j] { j.status = compileWithSlangc(j.inv, &j.log); });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    u32 compiled = 0;
    for (const Job& j : jobs) {
        CHECK_MSG(j.status.isOk(), g.emitterName + "::" + j.inv.entryPoint + " -> " + j.status.message());
        if (j.status.isOk()) {
            CHECK_MSG(isSpirv(j.inv.output), "invalid SPIR-V for " + j.inv.entryPoint);
            CHECK_MSG(!contains(j.log, "error"), j.log);
            ++compiled;
        }
    }
    return compiled;
}

GeneratedEmitterShader gen(const VfxEmitter& e, const VfxSystem* sys = nullptr, i32 index = -1,
                           SlangCodegenOptions opt = {}) {
    GeneratedEmitterShader g;
    const Status s = SlangCodegen(opt).generate(e, sys, index, g);
    CHECK_MSG(s.isOk(), s.message());
    return g;
}

} // namespace

TEST_CASE("validator: dead writes, default reads, values and renderer info") {
    const VfxEmitter sparks = cyntest::makeSparksEmitter();
    const GraphValidationResult r = validateEmitter(sparks);
    CHECK(r.ok());
    // InitColor is fully overwritten by GradientColorOverLife before anything reads it.
    CHECK(r.has("dead-write"));

    VfxEmitter e;
    e.add(SpawnRate{});
    e.add(UpdateRotation{});
    e.add(InitLifetime{0.0f, 1.0f});
    CurveSizeOverLife bad;
    bad.curve.keyCount = 3;
    bad.curve.times = {0.0f, 0.8f, 0.2f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    e.add(bad);
    e.add(Vortex{{}, {0.0f, 0.0f, 2.0f}, -1.0f, 0.0f});
    const GraphValidationResult r2 = validateEmitter(e);
    CHECK(!r2.ok());
    CHECK(r2.has("default-read"));   // RotationRate never written
    CHECK(r2.has("lifetime"));       // min must be > 0
    CHECK(r2.has("curve-keys"));     // decreasing key times
    CHECK(r2.has("axis-not-unit"));
    CHECK(r2.has("no-renderer"));
    CHECK(r2.count(DiagnosticSeverity::Error) >= 2u);
    CHECK(!r2.format().empty());

    VfxEmitter empty;
    empty.capacity = 0;
    CHECK(validateEmitter(empty).has("capacity"));
    CHECK(validateEmitter(empty).has("no-spawn"));
}

TEST_CASE("A3: a blend is additive or alpha, and does not change the shaders") {
    VfxEmitter e = cyntest::makeSparksEmitter(1024, SimTarget::Gpu);
    e.add(BindRibbon{});
    const GeneratedEmitterShader additive = gen(e);
    for (const u32 blend : {kBlendAdditive, kBlendAlpha, 2u, 0xFFFFFFFFu}) {
        e.graph.find<BindSprite>()->blend = blend;
        e.graph.find<BindRibbon>()->blend = kBlendAdditive;
        CHECK(validateEmitter(e).has("blend") == (blend > kBlendAlpha) && validateEmitter(e).ok() == (blend <= kBlendAlpha));
        e.graph.find<BindSprite>()->blend = kBlendAdditive;
        e.graph.find<BindRibbon>()->blend = blend;
        CHECK(validateEmitter(e).has("blend") == (blend > kBlendAlpha) && validateEmitter(e).ok() == (blend <= kBlendAlpha));
    }
    e.graph.find<BindSprite>()->blend = e.graph.find<BindRibbon>()->blend = kBlendAlpha; // changed in game
    CHECK(gen(e).source == additive.source);
}

TEST_CASE("A3: a ribbon has the shaders that draw it, unless none is asked for") {
    const GeneratedEmitterShader drawn = gen(cyntest::makeTrailEmitter());
    CHECK(drawn.hasEntryPoint("vsRibbon") && drawn.hasEntryPoint("fsRibbon"));
    SlangCodegenOptions none;
    none.emitRenderEntryPoints = false;
    const GeneratedEmitterShader simulated = gen(cyntest::makeTrailEmitter(), nullptr, -1, none);
    CHECK(!simulated.hasEntryPoint("vsRibbon") && !simulated.hasEntryPoint("fsRibbon") && simulated.hasEntryPoint("csRibbonBuild"));
    if (kHaveSlangc) {
        CHECK(compileAll(simulated) > 0u);
    }
}

TEST_CASE("validator: SpawnFromEvents sources, cycles, GPU rules, fluids and bindings") {
    const VfxSystem fw = cyntest::makeFireworkSystem(SimTarget::Gpu);
    CHECK(validateSystem(fw).ok());

    VfxSystem cyc("Cycle");
    VfxEmitter a;
    a.name = "A";
    a.add(SpawnFromEvents{"B", gpu::CYN_EVENT_DEATH, 1u, 16u, 0.0f});
    a.add(EmitEventOnDeath{});
    VfxEmitter b;
    b.name = "B";
    b.add(SpawnFromEvents{"A", gpu::CYN_EVENT_DEATH, 1u, 16u, 0.0f});
    b.add(EmitEventOnDeath{});
    cyc.addEmitter(a);
    cyc.addEmitter(b);
    CHECK(validateSystem(cyc).has("event-cycle"));

    VfxSystem bad("Bad");
    VfxEmitter parent;
    parent.name = "P";
    parent.target = SimTarget::Gpu;
    parent.add(SpawnRate{});
    parent.add(EmitEventOnDeath{});
    parent.add(EmitEventOnSpawn{});
    VfxEmitter child;
    child.name = "C";
    child.target = SimTarget::Gpu;
    child.add(SpawnFromEvents{"P", gpu::CYN_EVENT_DEATH, 2u, 64u, 0.0f});
    VfxEmitter orphan;
    orphan.name = "O";
    orphan.add(SpawnFromEvents{"Missing", gpu::CYN_EVENT_DEATH, 2u, 64u, 0.0f});
    VfxEmitter cpuChild;
    cpuChild.name = "CC";
    cpuChild.add(SpawnFromEvents{"P", gpu::CYN_EVENT_DEATH, 2u, 64u, 0.0f});
    VfxEmitter fluidUser;
    fluidUser.name = "F";
    fluidUser.add(SpawnRate{});
    fluidUser.add(SampleFluidVelocity{"NoSuchFluid", 1.0f});
    bad.addEmitter(parent);
    bad.addEmitter(child);
    bad.addEmitter(orphan);
    bad.addEmitter(cpuChild);
    bad.addEmitter(fluidUser);
    bad.bindParam("X", "P", 0, "doesNotExist");
    const GraphValidationResult r = validateSystem(bad);
    CHECK(r.has("gpu-event-filter"));
    CHECK(r.has("unknown-event-source"));
    CHECK(r.has("event-target-mismatch"));
    CHECK(r.has("unknown-fluid"));
    CHECK(r.has("bad-binding"));

    // The codegen refuses invalid graphs.
    GeneratedEmitterShader g;
    CHECK(SlangCodegen().generate(bad.emitters()[2], &bad, 2, g).code() == StatusCode::ValidationFailed);
}

TEST_CASE("codegen: minimal layout, deterministic output, topology hash vs hot-reload values") {
    VfxEmitter e = cyntest::makeSparksEmitter(20000, SimTarget::Gpu);
    const GeneratedEmitterShader a = gen(e);
    const GeneratedEmitterShader b = gen(e);
    CHECK(a.source == b.source);
    CHECK(a.topologyHash == b.topologyHash);
    CHECK(a.layout.has(AttributeId::Rotation));
    CHECK(!a.layout.has(AttributeId::RibbonId));
    CHECK(contains(a.source, "static const uint CYN_STREAM_POSITION = 0u;"));
    CHECK(!contains(a.source, "CYN_STREAM_RIBBON_ID"));
    CHECK(contains(a.source, "// CurlNoise3D#10"));
    CHECK(contains(a.source, "cynCurlWorld(q)"));
    CHECK(contains(a.source, "cynPlaneCollide("));
    CHECK(contains(a.source, "#define CYN_USE_EVENTS 1"));
    CHECK(contains(a.source, "#define CYN_USE_RAYQUERY 0"));
    CHECK(a.eventCapacity == 300000u);
    for (const char* ep : {"csBeginFrame", "csUpdate", "csPrepareSpawn", "csSpawn", "csEndFrame", "vsSprite", "fsSprite"}) {
        CHECK_MSG(a.hasEntryPoint(ep), ep);
    }
    CHECK(a.hasBinding(gpu::CYN_BINDING_EVENTS_OUT));
    CHECK(a.hasBinding(gpu::CYN_BINDING_RENDER));
    CHECK(!a.hasBinding(gpu::CYN_BINDING_TLAS));

    // Value edit (hot reload): same source / hash, different packed parameters.
    std::vector<gpu::float4> p0;
    std::vector<gpu::float4> aux0;
    packParams(e, a.params, nullptr, p0, aux0);
    e.graph.find<Gravity>()->acceleration = {0.0f, 0.0f, -162.0f}; // Moon gravity (cm/s^2)
    const GeneratedEmitterShader c = gen(e);
    CHECK(c.source == a.source);
    CHECK(c.topologyHash == a.topologyHash);
    std::vector<gpu::float4> p1;
    std::vector<gpu::float4> aux1;
    packParams(e, c.params, nullptr, p1, aux1);
    const ParamSlot* gs = c.params.find(8, "acceleration");
    CHECK(gs != nullptr && gs->kind == ParamKind::Vec3);
    CHECK(gs != nullptr && p0[gs->slot].z == -981.0f && p1[gs->slot].z == -162.0f);
    const ParamSlot* budget = c.params.find(19, "maxPerFrame");
    CHECK(budget != nullptr && std::bit_cast<u32>(p1[budget->slot].x) == 100000u);

    // Topology edit: new module -> new hash and new source.
    e.add(Drag{});
    const GeneratedEmitterShader d = gen(e);
    CHECK(d.topologyHash != a.topologyHash);
    CHECK(d.source != a.source);
    FloatCurve& curve = e.graph.find<CurveSizeOverLife>()->curve;
    curve.keyCount = 3;
    curve.setKey(1, 0.5f, 2.0f);
    CHECK(gen(e).topologyHash != d.topologyHash);
}

TEST_CASE("codegen: complex graphs (events in, ribbons, mesh/TLAS/lights, aux, ray query, fluids)") {
    const VfxSystem fw = cyntest::makeFireworkSystem(SimTarget::Gpu);
    const GeneratedEmitterShader shell = gen(fw.emitters()[0], &fw, 0);
    const GeneratedEmitterShader embers = gen(fw.emitters()[1], &fw, 1);
    CHECK(shell.hasEntryPoint("csExportLights"));
    CHECK(shell.hasBinding(gpu::CYN_BINDING_LIGHTS_OUT));
    CHECK(embers.hasBinding(gpu::CYN_BINDING_EVENTS_IN) && embers.hasBinding(gpu::CYN_BINDING_EVENTS_IN_COUNT));
    CHECK(contains(embers.source, "cynRuntimePrepareSpawn(cynEventSpawnRequest())"));
    CHECK(contains(embers.source, "GpuVfxEvent ev = gEventsIn["));

    const GeneratedEmitterShader trails = gen(cyntest::makeTrailEmitter());
    CHECK(trails.layout.has(AttributeId::RibbonId));
    CHECK(trails.ribbonCount == 4u && trails.ribbonMaxSegments == 48u);
    CHECK(trails.hasEntryPoint("csRibbonClear") && trails.hasEntryPoint("csRibbonScatter") &&
          trails.hasEntryPoint("csRibbonBuild"));

    SlangCodegenOptions opt;
    opt.depthCollisionUsesGBufferNormals = true;
    opt.depthCollisionUsesHiZ = true;
    const GeneratedEmitterShader debris = gen(cyntest::makeDebrisEmitter(), nullptr, -1, opt);
    CHECK(debris.hasBinding(gpu::CYN_BINDING_TLAS) && debris.hasBinding(gpu::CYN_BINDING_DEPTH));
    CHECK(debris.hasBinding(gpu::CYN_BINDING_NORMALS) && debris.hasBinding(gpu::CYN_BINDING_HIZ));
    CHECK(debris.capabilities.size() == 1 && debris.capabilities[0] == "spvRayQueryKHR");
    CHECK(debris.hasEntryPoint("csExportTlasInstances") && debris.hasEntryPoint("vsMesh"));
    CHECK(contains(debris.source, "cynRayQueryCollide("));
    CHECK(contains(debris.source, "cynDepthCollide("));

    const VfxEmitter auxE = cyntest::makeAuxEmitter();
    const GeneratedEmitterShader aux = gen(auxE);
    CHECK(aux.hasBinding(gpu::CYN_BINDING_AUX));
    CHECK(aux.params.auxCount == 9u + 64u);
    std::vector<gpu::float4> params;
    std::vector<gpu::float4> auxData;
    packParams(auxE, aux.params, nullptr, params, auxData);
    CHECK(auxData.size() == 73u);
    CHECK(auxData[2].w == 0.0f && auxData[0].w > 0.0f && auxData[6].w == 1.0f); // area CDF ends at 1

    const VfxSystem smoke = cyntest::makeSmokeAndFireSystem(SimTarget::Gpu);
    const GeneratedEmitterShader emb = gen(smoke.emitters()[0], &smoke, 0);
    CHECK(emb.hasBinding(gpu::CYN_BINDING_FLUID_VELOCITY));
    const ParamSlot* fs = emb.params.find(3, "_fluidGrid");
    CHECK(fs != nullptr && fs->kind == ParamKind::FluidGrid);
    std::vector<gpu::float4> sp;
    std::vector<gpu::float4> sa;
    packParams(smoke.emitters()[0], emb.params, &smoke, sp, sa);
    // dimX (former dimZ) = 24 cells; 1 / cellSize with cellSize 10 cm.
    CHECK(fs != nullptr && std::bit_cast<u32>(sp[fs->slot].x) == 24u && sp[fs->slot + 1].w == 1.0f / 10.0f);

    // Write every generated source next to the build for inspection.
    for (const GeneratedEmitterShader* g : {&shell, &embers, &trails, &debris, &aux, &emb}) {
        std::ofstream f(outDir() / (g->emitterName + ".generated.slang"));
        f << g->source;
        CHECK(g->source.size() > 2000);
    }
}

TEST_CASE("slangc: every generated entry point compiles to SPIR-V") {
    if (!kHaveSlangc) {
        std::printf("    slangc not available at configure time: SPIR-V compilation skipped\n");
        return;
    }
    const VfxSystem fw = cyntest::makeFireworkSystem(SimTarget::Gpu);
    const VfxSystem smoke = cyntest::makeSmokeAndFireSystem(SimTarget::Gpu);
    SlangCodegenOptions full;
    full.depthCollisionUsesGBufferNormals = true;
    full.depthCollisionUsesHiZ = true;
    VfxEmitter physicsGpu = cyntest::makeSparksEmitter(1024, SimTarget::Gpu);
    physicsGpu.name = "PhysicsGpu";
    physicsGpu.add(PhysicsCollision{});
    u32 total = 0;
    total += compileAll(gen(cyntest::makeSparksEmitter(20000, SimTarget::Gpu)));
    total += compileAll(gen(fw.emitters()[0], &fw, 0));
    total += compileAll(gen(fw.emitters()[1], &fw, 1));
    total += compileAll(gen(cyntest::makeTrailEmitter()));
    total += compileAll(gen(cyntest::makeDebrisEmitter(), nullptr, -1, full));
    total += compileAll(gen(cyntest::makeAuxEmitter()));
    total += compileAll(gen(smoke.emitters()[0], &smoke, 0));
    total += compileAll(gen(physicsGpu));
    std::printf("    %u generated entry points compiled to SPIR-V with %s\n", total, kSlangc.string().c_str());
    CHECK(total >= 50u);
}

TEST_CASE("slangc: Slang side of the C++ <-> Slang layout contract") {
    if (!kHaveSlangc) {
        return;
    }
    SlangcInvocation inv;
    inv.slangc = kSlangc;
    inv.source = std::filesystem::path(CYNEBYR_SHADERS_DIR) / "cynebyr" / "tests" / "LayoutContract.slang";
    inv.entryPoint = "csLayoutContract";
    inv.output = outDir() / "LayoutContract.glsl";
    inv.includeDirs = includeDirs();
    inv.overrideArguments = {"-target", "glsl", "-fvk-use-scalar-layout"};
    CHECK(compileWithSlangc(inv).isOk());
    std::ifstream f(inv.output);
    const std::string glsl((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto has = [&](u32 index, u64 value) {
        return contains(glsl, "[uint(" + std::to_string(index) + ")] = " + std::to_string(value) + "U;");
    };
    CHECK(has(0, sizeof(gpu::GpuFrameConstants)));
    CHECK(has(1, sizeof(gpu::GpuIndirectArgs)));
    CHECK(has(2, sizeof(gpu::GpuLightParticle)));
    CHECK(has(3, sizeof(gpu::GpuTlasInstance)));
    CHECK(has(4, sizeof(gpu::GpuVfxEvent)));
    CHECK(has(5, sizeof(gpu::GpuEventReadbackHeader)));
    CHECK(has(6, sizeof(gpu::GpuFluidGridDesc)));
    CHECK(has(7, sizeof(gpu::GpuFluidSource)));
    CHECK(has(8, sizeof(gpu::GpuVolumeRenderDesc)));
    CHECK(has(9, sizeof(gpu::GpuRenderConstants)));
    CHECK(has(12, gpu::CYN_COUNTER_COUNT));
    CHECK(has(13, gpu::CYN_BINDING_COUNT));
}

// ---------------------------------------------------------------------------------------------
// B11: the name of an emitter was part of a command line given to the shell, of file names and of the
// generated source: a name read from an effect file could run a command.
TEST_CASE("B11: slangc is started without a shell") {
    if (!kHaveSlangc) {
        return;
    }
    // Everything a file name may hold and a shell would interpret.
    const std::filesystem::path dir = outDir() / "%TEMP% & $(echo x) ^ 'q' `y` ; #";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::filesystem::path source = dir / "a b.slang";
    {
        std::ofstream f(source);
        f << "[[vk::binding(0, 0)]] RWStructuredBuffer<uint> gOut;\n"
             "[shader(\"compute\")]\n[numthreads(1, 1, 1)]\nvoid csMain() { gOut[0] = CYN_VALUE; }\n";
    }
    SlangcInvocation inv;
    inv.slangc = kSlangc;
    inv.source = source;
    inv.entryPoint = "csMain";
    inv.output = dir / "a b.spv";
    inv.includeDirs = {dir};
    inv.defines = {"CYN_VALUE=(1u + 2u)", "CYN_TEXT=\"a \\\"b\\\" c\\\\\""};
    std::string log;
    const Status s = compileWithSlangc(inv, &log);
    CHECK_MSG(s.isOk(), s.message());
    CHECK(isSpirv(inv.output));
    for (const auto& entry : std::filesystem::directory_iterator(dir)) { // no temporary file left
        CHECK_MSG(entry.path() == inv.source || entry.path() == inv.output, entry.path().filename().string());
    }
    // An error still comes back with what the compiler said, and leaves no output.
    inv.defines = {"CYN_VALUE=unknown_name"};
    const Status refused = compileWithSlangc(inv, &log);
    CHECK(!refused.isOk() && contains(refused.message(), "unknown_name") && contains(log, "unknown_name"));
    CHECK(!std::filesystem::exists(inv.output));
}

// Two games may share a cache: the output was deleted before slangc started, under the one that had just made it.
TEST_CASE("B11: a shader compiled again can be read all along") {
    if (!kHaveSlangc) {
        return;
    }
    const std::filesystem::path source = outDir() / "Shared.slang";
    {
        std::ofstream f(source);
        f << "[[vk::binding(0, 0)]] RWStructuredBuffer<uint> gOut;\n"
             "[shader(\"compute\")]\n[numthreads(1, 1, 1)]\nvoid csMain() { gOut[0] = CYN_VALUE; }\n";
    }
    SlangcInvocation inv;
    inv.slangc = kSlangc;
    inv.source = source;
    inv.entryPoint = "csMain";
    inv.output = outDir() / "Shared.spv";
    inv.defines = {"CYN_VALUE=1u"};
    CHECK(compileWithSlangc(inv).isOk() && isSpirv(inv.output));
    std::atomic<bool> over{false};
    Status again;
    std::thread other([&] {
        again = compileWithSlangc(inv);
        over = true;
    });
    u32 reads = 0;
    u32 missing = 0;
    while (!over) {
        ++reads;
        missing += isSpirv(inv.output) ? 0u : 1u;
    }
    other.join();
    CHECK(again.isOk() && isSpirv(inv.output));
    CHECK_MSG(reads > 0u && missing == 0u, std::to_string(missing) + " of " + std::to_string(reads) + " reads");

    // Another shader for this file while it is open: put there, or refused (Windows), never taken for done.
    const auto bytes = [&] {
        std::ifstream f(inv.output, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    };
    const std::string former = bytes();
    {
        std::ifstream reading(inv.output, std::ios::binary);
        CHECK(compileWithSlangc(inv).isOk()); // the same one is there already
        inv.defines = {"CYN_VALUE=2u"};
        const Status changed = compileWithSlangc(inv);
        CHECK_MSG(changed.isOk() == (bytes() != former), changed.message());
    }
    CHECK(compileWithSlangc(inv).isOk() && bytes() != former);
}

TEST_CASE("B11: the generated source does not depend on the name of the emitter") {
    VfxEmitter e = cyntest::makeSparksEmitter(1000, SimTarget::Gpu);
    GeneratedEmitterShader plain;
    GeneratedEmitterShader hostile;
    CHECK(SlangCodegen().generate(e, nullptr, 0, plain).isOk());
    e.name = "x\n#error injected\\";
    CHECK(SlangCodegen().generate(e, nullptr, 0, hostile).isOk());
    CHECK(!contains(hostile.source, "injected"));
    CHECK(hostile.source == plain.source);
    CHECK(hostile.emitterName == e.name);
}

// B23: these sizes were sent again as they had become, for buffers made with the former ones.
TEST_CASE("B23: the values sent to the shaders stay within the buffers made for them") {
    VfxEmitter e;
    e.target = SimTarget::Gpu;
    e.add(InitRibbon{4u});
    e.add(BindRibbon{0u, 0.2f, 1.0f, 16u});
    e.add(BindLight{4.0f, 10.0f, 8u});
    const GeneratedEmitterShader shader = gen(e);
    const auto sent = [&](u32 module, const char* field) {
        std::vector<gpu::float4> params;
        packParams(e, shader.params, nullptr, params);
        const ParamSlot* slot = shader.params.find(module, field);
        CHECK(slot != nullptr);
        u32 value = 0;
        if (slot != nullptr) {
            std::memcpy(&value, &params[slot->slot].x, sizeof(value));
        }
        return value;
    };
    for (const u32 factor : {1u, 1000u}) { // more is held, less is taken
        e.graph.find<InitRibbon>()->ribbonCount = 4u * factor;
        e.graph.find<BindRibbon>()->maxSegments = 16u * factor;
        e.graph.find<BindLight>()->maxLights = 8u * factor;
        CHECK_MSG(sent(0, "ribbonCount") == 4u, std::to_string(sent(0, "ribbonCount")));
        CHECK_MSG(sent(1, "maxSegments") == 16u, std::to_string(sent(1, "maxSegments")));
        CHECK_MSG(sent(2, "maxLights") == 8u, std::to_string(sent(2, "maxLights")));
    }
    e.graph.find<BindLight>()->maxLights = 3u;
    CHECK(sent(2, "maxLights") == 3u);
}

CYN_TEST_MAIN("cynebyr_slang_codegen")
