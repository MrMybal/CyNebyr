#include "cynebyr/CyNebyr.h"
#include <CyInsightLib/CyInsight.hpp>
#include <CyInsightLib/Trace.hpp>

#include <algorithm>
#include <cstdio>
#include <set>
#include <string>
#include <unordered_map>

namespace {
bool hasScope(const cyi::Snapshot& snapshot, const char* name) {
    return std::any_of(snapshot.latest_scopes.begin(), snapshot.latest_scopes.end(),
                       [name](const cyi::ScopeStats& s) { return s.name == name && s.count > 0; });
}

struct Visitor final : cyi::TraceVisitor {
    std::unordered_map<std::uint64_t, std::string> sites;
    bool world = false, application = false, metric = false, errorLog = false, renamedMain = false;
    std::uint32_t mainThread = UINT32_MAX;
    std::set<std::uint32_t> workerThreads;
    void Site(const cyi::SiteInfo& site) override { sites[site.id] = site.name; }
    void Event(const cyi::TraceEvent& event) override {
        if (event.kind == cyi::Kind::ThreadName) {
            if (event.text == "CyNebyr.TestMain") mainThread = event.thread;
            else if (event.thread == mainThread) renamedMain = true;
            return;
        }
        const auto it = sites.find(event.site);
        if (it == sites.end()) return;
        const auto& name = it->second;
        if (event.kind == cyi::Kind::Scope) {
            world |= name == "CyNebyr.VfxWorld.tick";
            application |= name == "CyNebyr.TraceIntegration";
            if (name == "CyNebyr.ThreadPoolJobSystem.runChunks") workerThreads.insert(event.thread);
        }
        metric |= event.kind == cyi::Kind::CounterSet && name == "CyNebyr.World.CpuAlive" && event.value.AsSigned() > 0;
        errorLog |= event.kind == cyi::Kind::Log && name == "CyNebyr.Graph" && event.level == cyi::Level::Error;
    }
};
}

int main() {
    // The executable owns the only session. Destroy/join all producers before stopping it.
    cyi::Session session;
    cyi::Config config;
    config.file = "cynebyr-integration.cytrace";
    config.background_thread = false;
    config.events_per_thread = 8192;
    std::string error;
    if (!session.Start(config, error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    bool valid = true;
    {
        CYI_THREAD_NAME("CyNebyr.TestMain");
        CYI_SCOPE("CyNebyr.TraceIntegration");
        cynebyr::ThreadPoolJobSystem jobs(2);
        cynebyr::VfxSystem effect("TracedSparks");
        cynebyr::VfxEmitter emitter;
        emitter.name = "Sparks";
        emitter.capacity = 1024;
        emitter.add(cynebyr::SpawnRate{12000.0f}).add(cynebyr::InitLifetime{2.0f, 2.0f}).add(cynebyr::Gravity{});
        effect.addEmitter(emitter);
        cynebyr::FluidGridDesc fluid;
        fluid.dimX = 1;
        fluid.dimY = 8;
        fluid.dimZ = 8;
        fluid.jacobiIterations = 2;
        effect.addFluid(fluid);
        cynebyr::GeneratedEmitterShader shader;
        valid &= bool(cynebyr::SlangCodegen().generate(effect.emitters()[0], &effect, 0, shader));
        cynebyr::CyNebyrBinaryCodec codec;
        std::vector<cysokl::u8> bytes;
        valid &= bool(codec.encode(effect, bytes));
        cynebyr::VfxSystem decoded;
        valid &= bool(codec.decode(bytes, decoded));
        cynebyr::VfxWorldConfig worldConfig;
        worldConfig.jobs = &jobs;
        worldConfig.grain = 16;
        cynebyr::VfxWorld world(worldConfig);
        valid &= world.spawn(effect, {}).valid();
        for (std::uint64_t frame = 0; frame < 16; ++frame) {
            CYI_FRAME_BEGIN(frame);
            world.tick(1.0f / 60.0f);
            CYI_FRAME_END();
            session.Pump(); // Collection and Read stay outside measured work.
        }
        valid &= world.stats().cpuAlive > 0;
        emitter.capacity = 0;
        valid &= !cynebyr::SlangCodegen().generate(emitter, nullptr, 0, shader);
    }
    session.Pump();
    const cyi::Snapshot snapshot = session.Read();
    valid &= hasScope(snapshot, "CyNebyr.VfxWorld.tick") && hasScope(snapshot, "CyNebyr.CpuParticleSim.step") &&
             hasScope(snapshot, "CyNebyr.CpuFluidSim.step") && hasScope(snapshot, "CyNebyr.SlangCodegen.generate") &&
             hasScope(snapshot, "CyNebyr.CyNebyrBinaryCodec.encode") && hasScope(snapshot, "CyNebyr.TraceIntegration");
    valid &= snapshot.frames.size() == 16 && snapshot.dropped == 0 && snapshot.error.empty();
    session.Stop();
    Visitor visitor;
    cyi::TraceSummary summary;
    valid &= cyi::ReadTrace(config.file, visitor, summary, error, false);
    valid &= summary.complete && summary.dropped == 0 && visitor.world && visitor.application &&
             visitor.mainThread != UINT32_MAX && !visitor.renamedMain && visitor.workerThreads.size() == 2 &&
             visitor.metric && visitor.errorLog;
    if (!valid) {
        std::fprintf(stderr, "trace diagnostics: %s; live scopes=%zu, dropped=%llu; file complete=%d dropped=%llu; "
                             "world=%d app=%d workerThreads=%zu metric=%d errorLog=%d\n",
                     error.c_str(), snapshot.latest_scopes.size(), static_cast<unsigned long long>(snapshot.dropped),
                     int(summary.complete), static_cast<unsigned long long>(summary.dropped), int(visitor.world),
                     int(visitor.application), visitor.workerThreads.size(), int(visitor.metric), int(visitor.errorLog));
        for (const auto& scope : snapshot.latest_scopes) std::fprintf(stderr, "  %s\n", scope.name.c_str());
    }
    std::printf("CyNebyr trace: %llu events, %zu frames, %s\n", static_cast<unsigned long long>(summary.events),
                snapshot.frames.size(), valid ? "PASS" : "FAIL");
    return valid ? 0 : 1;
}
