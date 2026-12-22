#include "../src/core/TraceSession.h"
// Example / tool: inspects what SlangCodegen generates for a graph.
//   cynebyr_slang_inspector [asset.cynebyr] [output_dir] [--bindless]
// Without an asset it builds a demo system, saves it as .cynebyr, reloads it and inspects it
// (round trip of the standalone format). Prints diagnostics, the minimal SoA layout, the
// hot-reloadable parameter slots, bindings and entry points, writes each generated .slang and,
// when slangc was found at configure time, compiles every entry point to SPIR-V.

#include "cynebyr/CyNebyr.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

using namespace cynebyr;

namespace {

VfxSystem demoSystem() {
    VfxSystem sys("Inspector");
    VfxEmitter e;
    e.name = "Embers";
    e.target = SimTarget::Gpu;
    e.capacity = 100000;
    e.add(SpawnRate{2000.0f});
    e.add(InitSphere{{0.0f, 0.0f, 0.0f}, 30.0f, 0u, 50.0f, 150.0f});
    e.add(InitLifetime{1.0f, 3.0f});
    e.add(InitSize{1.0f, 3.0f});
    e.add(Gravity{{0.0f, 0.0f, 100.0f}});
    e.add(CurlNoise3D{150.0f, 0.008f, {0.0f, 0.0f, 0.5f}});
    e.add(CurveSizeOverLife{FloatCurve::linear(1.0f, 0.0f)});
    e.add(GradientColorOverLife{ColorGradient::twoKeys({1.0f, 0.8f, 0.3f, 1.0f}, {0.8f, 0.1f, 0.0f, 0.0f}), {4, 4, 4, 1}});
    e.add(EmitEventOnDeath{64u});
    e.add(BindSprite{});
    e.add(BindLight{2.0f, 5.0f, 256u});
    sys.addEmitter(e);
    return sys;
}

const char* stageName(ShaderStage s) {
    return s == ShaderStage::Compute ? "compute" : (s == ShaderStage::Vertex ? "vertex" : "fragment");
}

} // namespace

int main(int argc, char** argv) {
    cynebyr::app::TraceSession traceSession;
    CYN_TRACE_SCOPE("CyNebyr.Application");
    std::filesystem::path out = std::filesystem::temp_directory_path() / "cynebyr_inspector";
    bool bindless = false;
    VfxSystem sys;
    bool loaded = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--bindless") == 0) {
            bindless = true;
        } else if (std::filesystem::path(argv[i]).extension() == ".cynebyr") {
            const Status s = loadVfxSystem(argv[i], sys);
            if (!s) {
                std::fprintf(stderr, "cannot load %s: %s\n", argv[i], s.message().c_str());
                return 1;
            }
            loaded = true;
        } else {
            out = argv[i];
        }
    }
    std::filesystem::create_directories(out);
    if (!loaded) {
        const std::filesystem::path asset = out / "Inspector.cynebyr";
        if (!saveVfxSystem(demoSystem(), asset) || !loadVfxSystem(asset, sys)) {
            return 1;
        }
        std::printf("demo system saved and reloaded: %s\n", asset.string().c_str());
    }

    SlangCodegenOptions options;
    options.bindingModel = bindless ? ShaderBindingModel::CyveylBindless : ShaderBindingModel::DescriptorSets;
    const SlangCodegen codegen(options);
    int failures = 0;
    for (cysokl::u32 i = 0; i < sys.emitters().size(); ++i) {
        const VfxEmitter& e = sys.emitters()[i];
        GeneratedEmitterShader g;
        const Status s = codegen.generate(e, &sys, static_cast<cysokl::i32>(i), g);
        std::printf("\n=== %s (%s) ===\n%s", e.name.c_str(), bindless ? "Cyveyl bindless" : "descriptor sets",
                    g.validation.format().c_str());
        if (!s) {
            ++failures;
            continue;
        }
        std::printf("topology hash 0x%016llx, %u streams (%u B/particle), %u param slots, %u aux float4\n",
                    static_cast<unsigned long long>(g.topologyHash), g.layout.streamCount(), g.layout.bytesPerParticle(),
                    g.params.slotCount, g.params.auxCount);
        for (const AttributeInfo& a : kAttributeInfos) {
            if (g.layout.has(a.id)) {
                std::printf("  stream %2u : %.*s\n", g.layout.stream(a.id), static_cast<int>(a.name.size()), a.name.data());
            }
        }
        for (const ParamSlot& p : g.params.slots) {
            std::printf("  param [%u] %s#%u.%s\n", p.slot, std::string(moduleName(e.graph[p.moduleIndex])).c_str(),
                        p.moduleIndex, p.field.c_str());
        }
        for (const ShaderBinding& b : g.bindings) {
            std::printf("  binding %2u : %s\n", b.binding, b.name.c_str());
        }
        const std::string stem = "emitter" + std::to_string(i); // a name read from a file is no file name
        const std::filesystem::path src = out / (stem + (bindless ? ".bindless" : "") + ".slang");
        std::ofstream(src) << g.source;
        std::printf("  source -> %s\n", src.string().c_str());
        for (const ShaderEntryPoint& ep : g.entryPoints) {
            std::printf("  entry %-24s %s", ep.name.c_str(), stageName(ep.stage));
#if defined(CYNEBYR_SLANGC_PATH)
            SlangcInvocation inv;
            inv.slangc = CYNEBYR_SLANGC_PATH;
            inv.source = src;
            inv.entryPoint = ep.name;
            inv.stage = ep.stage;
            inv.output = out / (stem + "." + ep.name + ".spv");
            inv.includeDirs = {CYNEBYR_SHADERS_DIR, CYNEBYR_SHARED_INCLUDE_DIR};
            inv.capabilities = g.capabilities;
            const Status cs = compileWithSlangc(inv);
            std::printf(" -> %s", cs ? "SPIR-V ok" : cs.message().c_str());
            failures += cs ? 0 : 1;
#endif
            std::printf("\n");
        }
    }
    return failures == 0 ? 0 : 1;
}
