#include "../src/core/TraceSession.h"
// Fingerprints of CyNebyr's observable results: one line per observable, "<key> <value> <summary>", where
// the value is the FNV-1a 64 of the raw bits (or a size). CPU particle scenarios run on every SIMD level
// the machine has and must give the same bits on each: their keys do not name the level, so the same
// reference holds on every platform (MSVC, GCC, Clang, Android ARM64 give the same bits).
//
//   cynebyr_fingerprints                          print
//   cynebyr_fingerprints --reference <file>       print, then compare with <file>; exit 1 on any difference
//   cynebyr_fingerprints --write <file>           print and write <file> (a new reference)
//
// The reference is tests/data/fingerprints.txt. A change of it is a change of results: say which cause
// changed which line (migration phase 2 attributed every line this way).

#include "TestScenes.h"
#include "../src/core/Prelude.h"

#include <cyskalyr/random/Sequences.h>

#include "cynebyr/shared/GpuEmitterDesc.h"
#include "cynebyr/shared/GpuEventDesc.h"
#include "cynebyr/shared/GpuFluidDesc.h"

#include <bit>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace cynebyr;

namespace {

struct Fnv {
    std::uint64_t h = 0xcbf29ce484222325ull;
    void bytes(const void* p, std::size_t n) {
        const auto* b = static_cast<const unsigned char*>(p);
        for (std::size_t i = 0; i < n; ++i) {
            h = (h ^ b[i]) * 0x100000001b3ull;
        }
    }
    template <typename T> void pod(const T& v) { bytes(&v, sizeof(T)); }
    void f(float v) { pod(std::bit_cast<std::uint32_t>(v)); }
    void d(double v) { pod(std::bit_cast<std::uint64_t>(v)); }
    void v3(const Vec3& v) { f(v.x); f(v.y); f(v.z); }
    void wp(const WorldPos& p) { d(p.x); d(p.y); d(p.z); }
};

struct Line {
    std::string key;
    std::string value;
    std::string summary;
};

std::vector<Line>& lines() {
    static std::vector<Line> l;
    return l;
}

std::string hex(std::uint64_t h) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "%016" PRIx64, h);
    return buf;
}

void line(const std::string& key, const Fnv& f, const std::string& summary = {}) {
    lines().push_back({key, hex(f.h), summary});
}

void hashSim(Fnv& f, const CpuParticleSim& sim) {
    const u32 n = sim.aliveCount();
    f.pod(n);
    for (u32 i = 0; i < n; ++i) {
        f.pod(sim.particleId(i));
    }
    for (const AttributeInfo& info : kAttributeInfos) {
        if (!sim.layout().has(info.id)) {
            continue;
        }
        for (u32 c = 0; c < info.components; ++c) {
            const std::span<const f32> s = sim.stream(info.id, c);
            for (u32 i = 0; i < n; ++i) {
                f.f(s[i]);
            }
        }
    }
}

void hashEvent(Fnv& f, const VfxEvent& e) {
    f.pod(static_cast<u32>(e.type));
    f.pod(e.emitterIndex);
    f.pod(e.particleId);
    f.pod(e.tick);
    f.v3(e.position);
    f.f(e.age);
    f.v3(e.velocity);
    f.f(e.impactSpeed);
    f.v3(e.normal);
    f.f(e.lifetime);
    f.pod((static_cast<u32>(e.instance >> 32u) << 20u) | static_cast<u32>(e.instance)); // as when a handle had 32 bits
    f.pod(e.system.value);
    f.wp(e.worldPosition);
}

// Standalone CPU simulation of one emitter, 'frames' steps at 60 Hz: particles, events, bounds.
void runEmitter(const std::string& key, const VfxEmitter& e, SimdLevel level, IJobSystem* jobs, u32 frames) {
    CpuParticleSim sim;
    CpuSimConfig cfg;
    cfg.simd = level;
    cfg.jobs = jobs;
    VfxEventRecorder recorder(1 << 18);
    cfg.events = &recorder;
    if (!sim.initialize(e, cfg).isOk()) {
        lines().push_back({key + ".particles", "INIT-FAILED", {}});
        return;
    }
    EmitterSpawnState spawn;
    u64 spawned = 0, killed = 0, collisions = 0;
    for (u32 fr = 0; fr < frames; ++fr) {
        CpuStepContext ctx;
        ctx.dt = 1.0f / 60.0f;
        ctx.tick = fr;
        ctx.spawnCount = advanceSpawnTimeline(e, spawn, ctx.dt, 1.0f);
        ctx.time = spawn.time;
        ctx.spawnBaseId = spawn.nextParticleId;
        spawn.nextParticleId += ctx.spawnCount;
        sim.step(ctx);
        spawned += sim.stats().spawned;
        killed += sim.stats().killed;
        collisions += sim.stats().collisions;
    }
    Fnv fs;
    hashSim(fs, sim);
    Fnv fe;
    for (const VfxEvent& ev : recorder.events()) {
        hashEvent(fe, ev);
    }
    const Aabb b = sim.computeBounds();
    Fnv fb;
    fb.v3(b.lower);
    fb.v3(b.upper);
    char summary[256];
    std::snprintf(summary, sizeof summary, "alive=%u spawned=%llu killed=%llu collisions=%llu events=%zu",
                  sim.aliveCount(), (unsigned long long)spawned, (unsigned long long)killed,
                  (unsigned long long)collisions, recorder.events().size());
    line(key + ".particles", fs, summary);
    line(key + ".events", fe);
    line(key + ".bounds", fb);
}

// A system in a VfxWorld: particles, floating / simulation origins, CPU fluids, forwarded events.
void runWorld(const std::string& key, const VfxSystem& sys, const WorldPos& at, const WorldPos& cam, u32 frames,
              IJobSystem* jobs, bool flyAway) {
    VfxWorldConfig cfg;
    cfg.jobs = jobs;
    VfxEventRecorder recorder(1 << 18);
    cfg.events = &recorder;
    VfxWorld world(cfg);
    const VfxInstanceHandle h = world.spawn(sys, at);
    VfxCamera camera;
    camera.position = cam;
    world.setCamera(camera);
    for (u32 fr = 0; fr < frames; ++fr) {
        if (flyAway && fr >= frames / 2) {
            camera.position = cam + WorldPos{0.0, 5000.0 * (fr - frames / 2), 0.0}; // 50 m per frame along +Y
            world.setCamera(camera);
        }
        world.tick(1.0f / 60.0f);
    }
    Fnv fp;
    Fnv fo;
    fo.wp(world.floatingOrigin());
    u32 alive = 0;
    for (u32 ei = 0; ei < sys.emitters().size(); ++ei) {
        if (const CpuParticleSim* s = world.cpuSimulator(h, ei)) {
            hashSim(fp, *s);
            fo.wp(world.simulationOrigin(h, ei));
            alive += s->aliveCount();
        }
    }
    Fnv ff;
    for (u32 fi = 0; fi < sys.fluids().size(); ++fi) {
        if (const CpuFluidSim* fl = world.cpuFluid(h, fi)) {
            for (const Vec4& v : fl->velocity()) {
                ff.f(v.x); ff.f(v.y); ff.f(v.z); ff.f(v.w);
            }
            for (const Vec4& v : fl->scalars()) {
                ff.f(v.x); ff.f(v.y); ff.f(v.z); ff.f(v.w);
            }
        }
    }
    Fnv fe;
    for (const VfxEvent& ev : recorder.events()) {
        hashEvent(fe, ev);
    }
    const VfxWorldStats& st = world.stats();
    char summary[256];
    std::snprintf(summary, sizeof summary, "alive=%u rebases=%u culled=%u eventsForwarded=%u events=%zu", alive,
                  st.rebases, st.culledEmitters, st.eventsForwarded, recorder.events().size());
    line(key + ".particles", fp, summary);
    line(key + ".origins", fo);
    line(key + ".fluids", ff);
    line(key + ".events", fe);
}

// The fire grid of FluidSimRegression.cpp: dims (nx, ny, nz) with nx == 1 for a 2D grid (Y-Z plane).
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

void runFluid(const std::string& key, const FluidGridDesc& d, IJobSystem* jobs, u32 steps) {
    CpuFluidSim sim;
    if (!sim.initialize(d, jobs).isOk()) {
        lines().push_back({key, "INIT-FAILED", {}});
        return;
    }
    for (u32 i = 0; i < steps; ++i) {
        sim.step(1.0f / 60.0f);
    }
    sim.computeStats();
    Fnv f;
    for (const Vec4& v : sim.velocity()) {
        f.f(v.x); f.f(v.y); f.f(v.z); f.f(v.w);
    }
    for (const Vec4& v : sim.scalars()) {
        f.f(v.x); f.f(v.y); f.f(v.z); f.f(v.w);
    }
    for (f32 p : sim.pressure()) {
        f.f(p);
    }
    char summary[160];
    std::snprintf(summary, sizeof summary, "maxSpeed=%.9g maxDivAfter=%.9g", sim.stats().maxSpeed,
                  sim.stats().maxDivergenceAfter);
    line(key, f, summary);
}

void runRibbons() {
    const VfxEmitter e = cyntest::makeTrailEmitter(SimTarget::Cpu);
    CpuParticleSim sim;
    CpuSimConfig cfg;
    if (!sim.initialize(e, cfg).isOk()) {
        lines().push_back({"cpu.ribbons.vertices", "INIT-FAILED", {}});
        return;
    }
    EmitterSpawnState spawn;
    for (u32 fr = 0; fr < 90; ++fr) {
        CpuStepContext ctx;
        ctx.dt = 1.0f / 60.0f;
        ctx.tick = fr;
        ctx.spawnCount = advanceSpawnTimeline(e, spawn, ctx.dt, 1.0f);
        ctx.time = spawn.time;
        ctx.spawnBaseId = spawn.nextParticleId;
        spawn.nextParticleId += ctx.spawnCount;
        sim.step(ctx);
    }
    CpuRibbonBuilder builder;
    builder.reserve(4096);
    std::vector<RibbonVertex> verts(8192);
    RibbonRange ranges[64];
    u32 rangeCount = 0;
    const u32 written = builder.build(sim, *e.graph.find<BindRibbon>(), {1000.0f, 0.0f, 0.0f}, verts, ranges, &rangeCount);
    Fnv f;
    for (u32 i = 0; i < written; ++i) {
        const RibbonVertex& v = verts[i];
        f.v3(v.position);
        f.f(v.u);
        f.f(v.color.x); f.f(v.color.y); f.f(v.color.z); f.f(v.color.w);
        f.f(v.v);
        f.f(v.ribbonId);
    }
    char summary[64];
    std::snprintf(summary, sizeof summary, "vertices=%u ranges=%u", written, rangeCount);
    line("cpu.ribbons.vertices", f, summary);
}

void codegen(const std::string& key, const VfxEmitter& e, const VfxSystem* sys, i32 index) {
    for (int model = 0; model < 2; ++model) {
        SlangCodegenOptions opt;
        opt.bindingModel = model == 0 ? ShaderBindingModel::DescriptorSets : ShaderBindingModel::CyveylBindless;
        GeneratedEmitterShader g;
        const Status s = SlangCodegen(opt).generate(e, sys, index, g);
        Fnv f;
        f.bytes(g.source.data(), g.source.size());
        if (model == 0) {
            std::vector<gpu::float4> params, aux;
            packParams(e, g.params, sys, params, aux);
            Fnv p;
            for (const gpu::float4& v : params) {
                p.f(v.x); p.f(v.y); p.f(v.z); p.f(v.w);
            }
            for (const gpu::float4& v : aux) {
                p.f(v.x); p.f(v.y); p.f(v.z); p.f(v.w);
            }
            char pe[64];
            std::snprintf(pe, sizeof pe, "params=%zu aux=%zu", params.size(), aux.size());
            line(key + ".packedParams", p, pe);
        }
        char summary[160];
        std::snprintf(summary, sizeof summary, "ok=%d bytes=%zu topology=%016" PRIx64 " entryPoints=%zu",
                      s.isOk() ? 1 : 0, g.source.size(), g.topologyHash, g.entryPoints.size());
        line(key + (model == 0 ? ".slang.descriptorSets" : ".slang.cyveylBindless"), f, summary);
    }
}

void codec(const std::string& key, const VfxSystem& sys) {
    CyNebyrBinaryCodec c;
    std::vector<u8> bytes;
    const Status s = c.encode(sys, bytes);
    Fnv f;
    f.bytes(bytes.data(), bytes.size());
    char summary[64];
    std::snprintf(summary, sizeof summary, "ok=%d bytes=%zu", s.isOk() ? 1 : 0, bytes.size());
    line(key, f, summary);
}

void layout(const char* name, std::size_t size) { lines().push_back({std::string("layout.") + name, std::to_string(size), {}}); }

// Runs `scenario(level, suffix)` on every available SIMD level and keeps one line per key: the level
// must not change a single bit (a difference is reported as a failure).
int collapseLevels(const std::vector<Line>& perLevel, const std::string& level, std::map<std::string, Line>& first,
                   std::map<std::string, std::string>& firstLevel) {
    int failures = 0;
    for (const Line& l : perLevel) {
        auto [it, inserted] = first.try_emplace(l.key, l);
        if (inserted) {
            firstLevel[l.key] = level;
        } else if (it->second.value != l.value) {
            std::fprintf(stderr, "SIMD MISMATCH %s: %s (%s) vs %s (%s)\n", l.key.c_str(), it->second.value.c_str(),
                         firstLevel[l.key].c_str(), l.value.c_str(), level.c_str());
            ++failures;
        }
    }
    return failures;
}

std::map<std::string, std::string> readReference(const char* path, bool& ok) {
    std::map<std::string, std::string> ref;
    std::ifstream in(path);
    ok = static_cast<bool>(in);
    std::string text;
    while (std::getline(in, text)) {
        if (text.empty() || text[0] == '#') {
            continue;
        }
        std::istringstream ss(text);
        std::string key, value;
        if (ss >> key >> value) {
            ref[key] = value;
        }
    }
    return ref;
}

} // namespace

int main(int argc, char** argv) {
    cynebyr::app::TraceSession traceSession;
    CYN_TRACE_SCOPE("CyNebyr.Application");
    const char* reference = nullptr;
    const char* write = nullptr;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--reference") == 0) {
            reference = argv[++i];
        } else if (std::strcmp(argv[i], "--write") == 0) {
            write = argv[++i];
        }
    }
    int failures = 0;

    {
        Fnv f;
        const u32 golden[] = {cyskalyr::pcgHash(0u), cyskalyr::pcgHash(1u), cyskalyr::pcgHash(2u),
                              cyskalyr::pcgHash(12345u), cyskalyr::pcgHash(1u, 0u, 0u, 0u),
                              cyskalyr::pcgHash(42u, 7u, 3u, 2u), cyskalyr::pcgHash(0xDEADBEEFu, 1000u, 60u, 5u)};
        f.pod(golden);
        char summary[200];
        std::snprintf(summary, sizeof summary, "%08x %08x %08x %08x %08x %08x %08x", golden[0], golden[1], golden[2],
                      golden[3], golden[4], golden[5], golden[6]);
        line("contract.pcg.goldens", f, summary);
        Fnv g;
        for (u32 i = 0; i < 1000000; ++i) {
            g.pod(cyskalyr::pcgHash(7u, i, i >> 3, i & 7u));
        }
        line("contract.pcg.rngU32.1e6", g);
    }
    layout("GpuFrameConstants", sizeof(gpu::GpuFrameConstants));
    layout("GpuIndirectArgs", sizeof(gpu::GpuIndirectArgs));
    layout("GpuBindlessTable", sizeof(gpu::GpuBindlessTable));
    layout("GpuRenderConstants", sizeof(gpu::GpuRenderConstants));
    layout("GpuLightParticle", sizeof(gpu::GpuLightParticle));
    layout("GpuTlasInstance", sizeof(gpu::GpuTlasInstance));
    layout("GpuVfxEvent", sizeof(gpu::GpuVfxEvent));
    layout("GpuEventReadbackHeader", sizeof(gpu::GpuEventReadbackHeader));
    layout("GpuFluidGridDesc", sizeof(gpu::GpuFluidGridDesc));
    layout("GpuFluidSource", sizeof(gpu::GpuFluidSource));
    layout("GpuVolumeRenderDesc", sizeof(gpu::GpuVolumeRenderDesc));
    layout("VfxEvent", sizeof(VfxEvent));
    layout("RibbonVertex", sizeof(RibbonVertex));

    ThreadPoolJobSystem pool(8);
    {
        const SimdLevel levels[] = {SimdLevel::Scalar, SimdLevel::Sse2, SimdLevel::Avx2,
                                    SimdLevel::Avx512, SimdLevel::Neon, SimdLevel::Sve};
        std::map<std::string, Line> first;
        std::map<std::string, std::string> firstLevel;
        std::vector<std::string> order;
        for (SimdLevel l : levels) {
            if (!isSimdLevelAvailable(l)) {
                continue;
            }
            const std::size_t mark = lines().size();
            runEmitter("cpu.sparks.t1", cyntest::makeSparksEmitter(), l, nullptr, 300);
            runEmitter("cpu.sparks.t8", cyntest::makeSparksEmitter(), l, &pool, 300);
            runEmitter("cpu.ballistic.local", cyntest::makeBallisticEmitter(SimSpace::Local), l, nullptr, 300);
            runEmitter("cpu.aux", cyntest::makeAuxEmitter(SimTarget::Cpu), l, nullptr, 300);
            runEmitter("cpu.debris", cyntest::makeDebrisEmitter(SimTarget::Cpu), l, nullptr, 300);
            const std::vector<Line> perLevel(lines().begin() + static_cast<std::ptrdiff_t>(mark), lines().end());
            lines().resize(mark);
            if (order.empty()) {
                for (const Line& x : perLevel) {
                    order.push_back(x.key);
                }
            }
            failures += collapseLevels(perLevel, std::string(toString(l)), first, firstLevel);
        }
        for (const std::string& k : order) {
            Line x = first[k];
            x.summary += (x.summary.empty() ? "" : " ") + std::string("levels:");
            for (SimdLevel l : levels) {
                if (isSimdLevelAvailable(l)) {
                    x.summary += " " + std::string(toString(l));
                }
            }
            lines().push_back(x);
        }
    }
    // Positions in cm, Cyngine's axes (+X forward, +Y right, +Z up).
    runWorld("world.firework", cyntest::makeFireworkSystem(SimTarget::Cpu), {0.0, 1000.0, 0.0}, {2000.0, 0.0, 200.0},
             240, &pool, false);
    runWorld("world.smokeAndFire", cyntest::makeSmokeAndFireSystem(SimTarget::Cpu, 24), {0.0, 0.0, 0.0},
             {1000.0, 0.0, 200.0}, 120, &pool, false);
    {
        const WorldPos far{7.5e12, 1.25e13, 3.0e5}; // tests/CpuSimAndSimdRegression.cpp floating-origin scenario
        VfxSystem worldSys("World");
        worldSys.addEmitter(cyntest::makeBallisticEmitter(SimSpace::World));
        runWorld("world.lwc.far", worldSys, far, far + WorldPos{4000.0, 30000.0, 1000.0}, 180, &pool, true);
        VfxSystem localSys("Local");
        localSys.addEmitter(cyntest::makeBallisticEmitter(SimSpace::Local));
        runWorld("world.lwc.far.local", localSys, far, far + WorldPos{4000.0, 30000.0, 1000.0}, 180, &pool, true);
    }
    runFluid("fluid.2d.1x32x48.t1", fireGrid(1, 32, 48), nullptr, 60);
    runFluid("fluid.3d.24x24x32.t1", fireGrid(24, 24, 32), nullptr, 60);
    runFluid("fluid.3d.24x24x32.t8", fireGrid(24, 24, 32), &pool, 60);
    runRibbons();
    codegen("codegen.sparks", cyntest::makeSparksEmitter(20000, SimTarget::Gpu), nullptr, -1);
    codegen("codegen.trail", cyntest::makeTrailEmitter(), nullptr, -1);
    codegen("codegen.debris", cyntest::makeDebrisEmitter(), nullptr, -1);
    codegen("codegen.aux", cyntest::makeAuxEmitter(), nullptr, -1);
    {
        const VfxSystem fw = cyntest::makeFireworkSystem(SimTarget::Gpu);
        for (u32 i = 0; i < fw.emitters().size(); ++i) {
            codegen("codegen.firework." + std::to_string(i), fw.emitters()[i], &fw, static_cast<i32>(i));
        }
        const VfxSystem sf = cyntest::makeSmokeAndFireSystem(SimTarget::Gpu, 24);
        for (u32 i = 0; i < sf.emitters().size(); ++i) {
            codegen("codegen.smokeAndFire." + std::to_string(i), sf.emitters()[i], &sf, static_cast<i32>(i));
        }
    }
    codec("codec.firework", cyntest::makeFireworkSystem());
    codec("codec.smokeAndFire", cyntest::makeSmokeAndFireSystem());
    {
        VfxSystem s("Everything");
        s.addEmitter(cyntest::makeSparksEmitter());
        s.addEmitter(cyntest::makeTrailEmitter());
        s.addEmitter(cyntest::makeDebrisEmitter());
        s.addEmitter(cyntest::makeAuxEmitter());
        codec("codec.everything", s);
    }

    std::ostringstream out;
    out << "# CyNebyr fingerprints: <key> <value> <summary> (tests/Fingerprints.cpp)\n";
    for (const Line& l : lines()) {
        char buf[512];
        std::snprintf(buf, sizeof buf, "%-40s %-16s %s\n", l.key.c_str(), l.value.c_str(), l.summary.c_str());
        out << buf;
    }
    std::fputs(out.str().c_str(), stdout);
    if (write != nullptr) {
        std::ofstream(write, std::ios::binary) << out.str();
    }
    if (reference != nullptr) {
        bool ok = false;
        const std::map<std::string, std::string> ref = readReference(reference, ok);
        if (!ok) {
            std::fprintf(stderr, "cannot read the reference %s\n", reference);
            return 1;
        }
        std::map<std::string, std::string> got;
        for (const Line& l : lines()) {
            got[l.key] = l.value;
        }
        for (const auto& [key, value] : ref) {
            const auto it = got.find(key);
            if (it == got.end()) {
                std::fprintf(stderr, "MISSING %s\n", key.c_str());
                ++failures;
            } else if (it->second != value) {
                std::fprintf(stderr, "DIFFERENT %s: %s, reference %s\n", key.c_str(), it->second.c_str(), value.c_str());
                ++failures;
            }
        }
        for (const auto& [key, value] : got) {
            if (ref.find(key) == ref.end()) {
                std::fprintf(stderr, "NOT IN THE REFERENCE %s\n", key.c_str());
                ++failures;
            }
        }
        std::printf("# %zu observables compared with %s: %d differences\n", ref.size(), reference, failures);
    }
    return failures == 0 ? 0 : 1;
}
