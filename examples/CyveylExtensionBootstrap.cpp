#include "../src/core/TraceSession.h"
// Example: bootstrapping CyNebyr inside an engine that already owns a Cyveyl renderer.
// Built only with -DCYNEBYR_ENABLE_CYVEYL=ON. The engine creates the (single) Vulkan device and the
// renderer; CyNebyr only registers an IRenderExtension.
//
//   1. engine: rhi::createVulkanDevice + ShaderSystem + Renderer::initialize      (Cyveyl)
//   2. game  : VfxWorld + VfxSystem instances (LWC positions, cm, +X forward, +Z up) (CyNebyr Core)
//   3. glue  : CyveylVfxExtension(world) + renderer.registerExtension(&ext)        (this file)
//   4. frame : world.setCamera(camera LWC) ; world.tick(dt) ; renderer.renderFrame(...)

#include "cynebyr/CyNebyr.h"
#include "cynebyr/integration/CyveylVfxExtension.h"

#include <cyveyl/Cyveyl.h>

#include <cstdio>
#include <filesystem>

int main() {
    cynebyr::app::TraceSession traceSession;
    CYN_TRACE_SCOPE("CyNebyr.Application");
    namespace cv = ::cyveyl;
    cv::rhi::DeviceDesc dd{};
    dd.applicationName = "CyNebyrBootstrap";
    dd.headless = true;
    auto device = cv::rhi::createVulkanDevice(dd);
    if (!device) {
        std::fprintf(stderr, "no Vulkan device: %s\n", device.status().message.c_str());
        return 0; // nothing to demonstrate on this machine
    }
    auto dev = device.takeValue();
    cv::shader::ShaderSystem shaders(dev.get());
#if defined(CYNEBYR_SLANGC_PATH) // Cyveyl 2.0's package embeds no slangc path (CYVEYL_SLANGC also works)
    shaders.setSlangCompilerPath(CYNEBYR_SLANGC_PATH);
#endif
    const std::filesystem::path cyveylShaders(CYVEYL_SHADERS_DIR);
    shaders.addDefaultIncludeDir(cyveylShaders);
    shaders.addDefaultIncludeDir(cyveylShaders / "cyveyl/common");
    shaders.addDefaultIncludeDir(cyveylShaders / "cyveyl/material");
    shaders.addDefaultIncludeDir(std::filesystem::path(CYPRISME_SHADERS_DIR));
    shaders.addDefaultIncludeDir(std::filesystem::path(CYPRISME_SHARED_HEADERS_DIR));
    cv::renderer::Renderer renderer;
    cv::renderer::RendererDesc rd{};
    rd.shaderSourceRoot = cyveylShaders;
    const cv::Status init = renderer.initialize(*dev, shaders, rd);
    if (!init.isOk()) {
        std::fprintf(stderr, "Cyveyl renderer initialisation failed: %s\n", init.message.c_str());
        return 1;
    }

    cynebyr::VfxWorld world;
    cynebyr::VfxSystem sys("Torch");
    cynebyr::VfxEmitter flame;
    flame.name = "Flame";
    flame.target = cynebyr::SimTarget::Gpu;
    flame.capacity = 65536;
    flame.add(cynebyr::SpawnRate{4000.0f});
    flame.add(cynebyr::InitSphere{{0, 0, 0}, 10.0f, 0u, 20.0f, 60.0f});
    flame.add(cynebyr::InitLifetime{0.4f, 0.9f});
    flame.add(cynebyr::Gravity{{0.0f, 0.0f, 250.0f}}); // hot gas rises along +Z
    flame.add(cynebyr::CurlNoise3D{});
    flame.add(cynebyr::GradientColorOverLife{});
    flame.add(cynebyr::BindSprite{});
    flame.add(cynebyr::BindLight{});
    sys.addEmitter(flame);
    const cynebyr::VfxInstanceHandle torch = world.spawn(sys, {200.0, 0.0, 0.0}); // 2 m ahead

    cynebyr::integration::CyveylVfxExtension ext(world);
    if (!renderer.registerExtension(&ext, 10).isOk()) {
        std::fprintf(stderr, "registerExtension failed\n");
        return 1;
    }
    // GPU resources of an emitter are created lazily by the first rendered frame.
    std::printf("CyNebyr registered as Cyveyl extension '%.*s' (instance %llu). Per frame: world.tick(dt) then "
                "renderer.renderFrame(...). Light list for ReSTIR DI: %s.\n",
                static_cast<int>(ext.getName().size()), ext.getName().data(), static_cast<unsigned long long>(torch.value),
                ext.lightBuffer(torch, 0).valid() ? "ready" : "allocated by the first rendered frame");
    renderer.unregisterExtension(&ext);
    renderer.shutdown();
    return 0;
}
