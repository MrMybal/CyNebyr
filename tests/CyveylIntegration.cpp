// Jalon 5: CyNebyr::CyveylExtension inside the real Cyveyl renderer (Cyveyl 2.0, Cyngine's frame: +X forward,
// +Y right, +Z up, cm) (headless Vulkan device owned by
// Cyveyl — CyNebyr never creates a VkDevice). The same VfxWorld timeline drives a CPU reference
// world, so the GPU particle counts read back from Cyveyl buffers must match the CPU simulation.

#include "TestHarness.h"
#include "TestScenes.h"
#include "../src/core/Prelude.h"

#include "cynebyr/integration/CyveylVfxExtension.h"

#include <cyveyl/Cyveyl.h>
#include <cyprisme/cook/Cooker.h>

#include <cstdlib>
#include <filesystem>

namespace cv = ::cyveyl;

namespace {

// Cube of half size h (cm). Each face is c +- u*h +- v*h with v = cross(n, u): the triangles (0, 1, 2) and
// (0, 2, 3) have cross(b - a, c - a) along the outward normal n (Cyngine's clockwise front faces).
cyprisme::RawMesh makeCube(float h) {
    cyprisme::RawMesh m;
    const cyskalyr::Vec3 normals[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (const cyskalyr::Vec3& n : normals) {
        const cyskalyr::Vec3 u = cyskalyr::abs(n.z) > 0.5f ? cyskalyr::Vec3{1, 0, 0} : cyskalyr::Vec3{0, 0, 1};
        const cyskalyr::Vec3 v = cyskalyr::cross(n, u);
        const cyskalyr::Vec3 c = n * h;
        const cyskalyr::Vec3 p[4] = {c - u * h - v * h, c + u * h - v * h, c + u * h + v * h, c - u * h + v * h};
        const cv::u32 b = static_cast<cv::u32>(m.positions.size());
        const cyskalyr::Vec2 uvs[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
        for (int i = 0; i < 4; ++i) {
            m.positions.push_back(p[i]);
            m.normals.push_back(n);
            m.uv0.push_back(uvs[i]);
        }
        for (const cv::u32 k : {0u, 1u, 2u, 0u, 2u, 3u}) {
            m.indices.push_back(b + k);
        }
    }
    m.materials.push_back({"CubeMat", cyprisme::SurfaceFlags::DefaultOpaque, 0.5f, 0u});
    m.submeshes.push_back({0u, 0u, static_cast<cv::u32>(m.indices.size())});
    return m;
}

std::filesystem::path cacheDir() {
#if defined(_MSC_VER)
    char* v = nullptr;
    std::size_t n = 0;
    std::filesystem::path p;
    if (_dupenv_s(&v, &n, "CYNEBYR_CYVEYL_CACHE") == 0 && v != nullptr) {
        p = v;
    }
    std::free(v);
#else
    std::filesystem::path p = std::getenv("CYNEBYR_CYVEYL_CACHE") != nullptr ? std::getenv("CYNEBYR_CYVEYL_CACHE") : "";
#endif
    return p.empty() ? std::filesystem::temp_directory_path() / "cynebyr_cyveyl_cache" : p;
}

} // namespace

TEST_CASE("CyveylExtension: GPU particles + GPU->GPU events + fluids + sprites/volumes in Cyveyl's RenderGraph") {
    cv::rhi::DeviceDesc devDesc{};
    devDesc.applicationName = "CyNebyrCyveylIntegration";
    devDesc.enableValidation = true;
    devDesc.headless = true;
    auto devRes = cv::rhi::createVulkanDevice(devDesc);
    CHECK_MSG(static_cast<bool>(devRes), devRes ? std::string() : devRes.status().message);
    if (!devRes) {
        return;
    }
    auto device = devRes.takeValue();
    std::printf("    Cyveyl %s on %s, validation %s\n", cv::versionString(), device->capabilities().deviceName.c_str(),
                device->validationEnabled() ? "ON" : "OFF");

    cv::shader::ShaderSystem shaderSys(device.get());
#if defined(CYNEBYR_SLANGC_PATH) // Cyveyl 2.0's package embeds no slangc path: give it CyNebyr's
    shaderSys.setSlangCompilerPath(CYNEBYR_SLANGC_PATH);
#endif
    const std::filesystem::path cyveylShaders(CYVEYL_SHADERS_DIR);
    shaderSys.addDefaultIncludeDir(cyveylShaders);
    shaderSys.addDefaultIncludeDir(cyveylShaders / "cyveyl/common");
    shaderSys.addDefaultIncludeDir(cyveylShaders / "cyveyl/material");
    shaderSys.addDefaultIncludeDir(std::filesystem::path(CYPRISME_SHADERS_DIR));
    shaderSys.addDefaultIncludeDir(std::filesystem::path(CYPRISME_SHARED_HEADERS_DIR));

    cv::renderer::Renderer renderer;
    cv::renderer::RendererDesc rDesc{};
    rDesc.shaderSourceRoot = cyveylShaders;
    if (std::filesystem::exists(cyveylShaders.parent_path() / "spv")) {
        rDesc.precompiledSpvDir = cyveylShaders.parent_path() / "spv"; // installed next to the sources
    }
    rDesc.shadowMapResolution = 512u;
    CHECK(renderer.initialize(*device, shaderSys, rDesc).isOk());

    // ---- CyNebyr worlds: GPU (rendered by Cyveyl) and CPU reference ----
    using namespace cynebyr;
    VfxEventRecorder heard;
    VfxWorldConfig worldConfig;
    worldConfig.events = &heard;
    VfxWorld gpuWorld(worldConfig);
    VfxWorld cpuWorld;
    VfxSystem sparksGpu("Sparks");
    sparksGpu.addEmitter(cyntest::makeSparksEmitter(20000, SimTarget::Gpu));
    VfxSystem sparksCpu("Sparks");
    sparksCpu.addEmitter(cyntest::makeSparksEmitter(20000, SimTarget::Cpu));
    const WorldPos at{300.0, 0.0, 0.0}; // 3 m in front of the world origin
    const VfxInstanceHandle hSparks = gpuWorld.spawn(sparksGpu, at);
    const VfxInstanceHandle hSparksCpu = cpuWorld.spawn(sparksCpu, at);
    const VfxInstanceHandle hFirework = gpuWorld.spawn(cyntest::makeFireworkSystem(SimTarget::Gpu), {600.0, 200.0, 0.0});
    const VfxInstanceHandle hSmoke = gpuWorld.spawn(cyntest::makeSmokeAndFireSystem(SimTarget::Gpu, 16), {400.0, -150.0, -50.0});
    CHECK(hSparks.valid() && hFirework.valid() && hSmoke.valid());

    integration::CyveylVfxExtensionConfig cfg;
    cfg.shaderCacheDir = cacheDir();
    integration::CyveylVfxExtension ext(gpuWorld, cfg);
    CHECK(renderer.registerExtension(&ext, 10).isOk());

    // ---- Cyveyl scene ----
    constexpr cv::u32 kW = 320u;
    constexpr cv::u32 kH = 180u;
    cv::rhi::TextureDesc td{};
    td.extent = {kW, kH, 1u};
    td.format = cv::rhi::Format::RGBA8_UNORM;
    td.usage = cv::rhi::TextureUsage::Storage | cv::rhi::TextureUsage::TransferSrc;
    auto targetTex = device->createTexture(td).takeValue();
    cyprisme::CookSettings cookCfg{};
    cookCfg.buildClusterDag = false;
    cookCfg.buildRtMetadata = true;
    auto cubeAsset = cyprisme::cookMesh(makeCube(60.0f), cookCfg).takeValue().asset;
    cv::scene::GpuScene scene(*device);
    const auto mesh = scene.uploadAsset(cubeAsset, "Cube").takeValue();
    const cv::u32 mat = scene.addMaterial(cv::scene::MaterialBuilder{}.baseColor(0.3f, 0.3f, 0.35f).roughness(0.6f).build());
    cv::scene::InstanceDesc ground{};
    ground.mesh = mesh;
    ground.worldPos = {300.0, 0.0, -120.0}; // a slab 1.2 m below the emitters
    ground.scale = {3.0f, 3.0f, 0.2f};
    ground.materialIndex = mat;
    (void)scene.addInstance(ground);
    cv::scene::LightDesc sun{};
    sun.type = cv::scene::LightType::Directional;
    sun.direction = {-0.55f, 0.4f, 0.75f};
    sun.color = {1.0f, 0.98f, 0.95f};
    sun.intensity = 3.0f;
    scene.addLight(sun);
    cv::scene::Camera cam;
    cam.setPerspective(1.04719755f, kW, kH, 10.0f);
    const cyskalyr::DVec3 camPos{-120.0, 140.0, 90.0};
    cam.lookAt(camPos, {300.0, 0.0, 0.0});
    cv::renderer::RenderTargetDesc rt{};
    rt.colorTarget = targetTex;
    rt.extent = {kW, kH};
    rt.format = cv::rhi::Format::RGBA8_UNORM;
    rt.finalLayout = cv::rhi::TextureLayout::TransferSrc;
    cv::renderer::RenderSettings settings{};
    settings.mode = cv::renderer::RenderMode::RasterPure;
    settings.enableTaa = false;

    const VfxCamera vfxCam{.position = camPos};
    gpuWorld.setCamera(vfxCam);
    cpuWorld.setCamera(vfxCam);
    constexpr int kFrames = 45;
    bool framesOk = true;
    for (int f = 0; f < kFrames; ++f) {
        cpuWorld.tick(1.0f / 60.0f);
        gpuWorld.tick(1.0f / 60.0f);
        const cv::Status st = renderer.renderFrame(scene, cam, rt, settings);
        if (!st.isOk()) {
            std::fprintf(stderr, "    renderFrame failed at frame %d: %s\n", f, st.message.c_str());
            framesOk = false;
            break;
        }
    }
    CHECK(framesOk);
    CHECK(device->waitIdle().isOk());

    std::array<u32, gpu::CYN_COUNTER_COUNT> sparks{};
    std::array<u32, gpu::CYN_COUNTER_COUNT> embers{};
    CHECK(ext.readCounters(hSparks, 0, sparks).isOk());
    CHECK(ext.readCounters(hFirework, 1, embers).isOk());
    const u32 cpuAlive = cpuWorld.cpuSimulator(hSparksCpu, 0)->aliveCount();
    const integration::CyveylVfxExtensionStats& s = ext.stats();
    std::printf("    sparks alive GPU(Cyveyl) %u / CPU %u, firework embers spawned %u, emitters %u, fluids %u, "
                "sprites %u, volumes %u, shaders %u\n",
                sparks[gpu::CYN_COUNTER_ALIVE_OUT], cpuAlive, embers[gpu::CYN_COUNTER_SPAWNED_TOTAL], s.emitters,
                s.fluids, s.spriteDraws, s.volumeDraws, s.compiledShaders);
    CHECK(sparks[gpu::CYN_COUNTER_ALIVE_OUT] == cpuAlive);
    CHECK(embers[gpu::CYN_COUNTER_SPAWNED_TOTAL] == 300u);
    CHECK(s.emitters == 5u && s.fluids == 1u); // sparks, shell, embers, smoke embers, volume
    CHECK(s.spriteDraws >= 3u);
    CHECK(s.volumeDraws == 1u);
    CHECK(ext.lightBuffer(hFirework, 0).valid());
    CHECK(ext.fluidScalarsBuffer(hSmoke, 0).valid());

    const auto outDir = std::filesystem::temp_directory_path() / "cynebyr_cyveyl_integration";
    std::filesystem::create_directories(outDir);
    const auto bmp = outDir / "cynebyr_in_cyveyl.bmp";
    CHECK(renderer.captureLdrTextureToFile(targetTex, {kW, kH}, cv::rhi::TextureLayout::TransferSrc, bmp).isOk());
    CHECK(std::filesystem::exists(bmp) && std::filesystem::file_size(bmp) > 54);
    std::printf("    frame captured to %s\n", bmp.string().c_str());

    // ---- A3: smoke, ribbons, meshes and the events of the Hybrid emitters in each mode of Cyveyl ----
    CHECK(heard.events().empty());
    for (const VfxInstanceHandle h : {hSparks, hFirework, hSmoke}) {
        CHECK(gpuWorld.destroy(h));
    }
    const cyprisme::RawMesh box = makeCube(20.0f);
    CHECK(ext.setMesh(5u, {box.positions, box.normals, box.uv0, box.indices}).isOk());
    const auto still = [](const char* name) {
        VfxEmitter e;
        e.name = name;
        e.target = SimTarget::Gpu;
        e.capacity = 2048;
        e.add(SpawnBurst{0.0f, 1u, 0.0f, 1u});
        e.add(InitCone{{}, {0.0f, 0.0f, 1.0f}, 0.0f, 0.01f, 0.01f});
        e.add(InitLifetime{100.0f, 100.0f});
        return e;
    };
    VfxEmitter debris = still("Debris");
    debris.add(InitSize{100.0f, 100.0f});
    debris.add(InitColor{{1.0f, 0.02f, 0.02f, 1.0f}, {1.0f, 0.02f, 0.02f, 1.0f}});
    debris.add(BindMesh{5u, 0.01f, 1u, 0u, 0u});
    VfxEmitter smoke = still("Smoke");
    smoke.add(InitSize{40.0f, 40.0f});
    smoke.add(InitColor{{0.0f, 0.6f, 0.0f, 1.0f}, {0.0f, 0.6f, 0.0f, 1.0f}});
    BindSprite hiding;
    hiding.blend = kBlendAlpha;
    smoke.add(hiding);
    VfxEmitter impacts = cyntest::makeSparksEmitter(20000, SimTarget::Hybrid);
    impacts.name = "Impacts";
    VfxSystem all("All");
    all.addEmitter(cyntest::makeTrailEmitter(SimTarget::Gpu));
    all.addEmitter(impacts);
    // 1.5 m in front of the camera, 0.5 m to the left and to the right.
    const cyskalyr::Vec3 forward = cyskalyr::normalizeOr({420.0f, -140.0f, -90.0f}, cyskalyr::Vec3::up());
    const cyskalyr::Vec3 right = cyskalyr::normalizeOr(cyskalyr::cross(cyskalyr::Vec3::up(), forward), cyskalyr::Vec3::up());
    VfxSystem debrisSystem("Debris"), smokeSystem("Smoke");
    debrisSystem.addEmitter(debris);
    smokeSystem.addEmitter(smoke);
    const auto place = [&](f32 aside) {
        const cyskalyr::Vec3 p = forward * 150.0f + right * aside;
        return WorldPos{camPos.x + p.x, camPos.y + p.y, camPos.z + p.z};
    };
    gpuWorld.spawn(debrisSystem, place(-50.0f));
    gpuWorld.spawn(smokeSystem, place(50.0f));
    gpuWorld.spawn(all, at);
    const auto pixel = [&](u32 column, u32 row) {
        cv::rhi::BufferDesc bd{};
        bd.size = static_cast<u64>(kW) * kH * 4u;
        bd.usage = cv::rhi::BufferUsage::TransferDst;
        bd.memory = cv::rhi::MemoryUsage::GpuToCpu;
        bd.registerBindless = false;
        auto rb = device->createBuffer(bd).takeValue();
        auto cmd = device->beginCommandList().takeValue();
        cv::rhi::BufferTextureCopyRegion region{};
        region.textureExtent = {kW, kH, 1u};
        cmd->copyTextureToBuffer(targetTex, cv::rhi::TextureLayout::TransferSrc, rb, region);
        CHECK(device->submitAndWait(std::move(cmd)).isOk());
        std::vector<std::array<u8, 4>> texels(static_cast<std::size_t>(kW) * kH);
        CHECK(device->readBuffer(rb, texels.data(), bd.size).isOk());
        device->destroyBuffer(rb);
        return texels[static_cast<std::size_t>(row) * kW + column];
    };
    using cv::renderer::RenderMode;
    for (const auto& [mode, name] : {std::pair{RenderMode::RasterPure, "raster"}, {RenderMode::RasterForward, "forward"},
                                     {RenderMode::Hybrid, "hybrid"}, {RenderMode::PathTraceRealtime, "pathtraced"}}) {
        const bool traced = mode == RenderMode::PathTraceRealtime;
        if ((traced && !device->capabilities().hasRayTracingPipeline) || (mode == RenderMode::Hybrid && !device->capabilities().hasRayQuery)) {
            std::printf("    %s: not on this device\n", name);
            continue;
        }
        settings.mode = mode;
        heard.clear();
        for (int f = 0; f < 15; ++f) {
            gpuWorld.tick(1.0f / 60.0f);
            const cv::Status st = renderer.renderFrame(scene, cam, rt, settings);
            CHECK_MSG(st.isOk(), std::string(name) + ": " + st.message);
        }
        CHECK(device->waitIdle().isOk());
        const auto red = pixel(160u - 52u, 90u), green = pixel(160u + 52u, 90u);
        std::printf("    %s: mesh %u %u %u, smoke %u %u %u, sprites %u, ribbons %u, meshes %u, events %zu\n", name, red[0], red[1], red[2],
                    green[0], green[1], green[2], s.spriteDraws, s.ribbonDraws, s.meshDraws, heard.events().size());
        CHECK(s.spriteDraws == 2u && s.sortedEmitters == 1u && s.ribbonDraws == 1u && s.volumeDraws == 0u && s.failedEffects == 0u);
        CHECK(s.meshDraws == (traced ? 0u : 1u)); // the path tracer has them through their TLAS instances
        CHECK(traced || (red[0] > 60u && red[0] > 2u * red[1] && red[0] > 2u * red[2]));
        CHECK(green[1] > 60u && green[1] > 2u * green[0] && green[1] > 2u * green[2]);
        CHECK(!heard.events().empty());
        CHECK_MSG(ext.lastError().empty(), ext.lastError());
        CHECK(renderer.captureLdrTextureToFile(targetTex, {kW, kH}, cv::rhi::TextureLayout::TransferSrc,
                                               outDir / (std::string("cynebyr_") + name + ".bmp")).isOk());
    }

    renderer.unregisterExtension(&ext);
    device->destroyTexture(targetTex);
    renderer.shutdown();
    scene.clear();
    shaderSys.clear();
    (void)device->waitIdle();
    const u64 errors = device->validationErrorCount();
    const u64 warnings = device->validationWarningCount();
    std::printf("    Cyveyl device validation: errors %llu, warnings %llu\n", static_cast<unsigned long long>(errors),
                static_cast<unsigned long long>(warnings));
    CHECK(errors == 0u);
    CHECK(warnings == 0u);
}

CYN_TEST_MAIN("cynebyr_cyveyl_integration")
