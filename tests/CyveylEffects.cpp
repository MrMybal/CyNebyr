// CyNebyr::CyveylExtension driven frame by frame on a real (headless) Cyveyl device, without the rest of
// the renderer: a RenderGraph with one HDR target, the camera and the three stages the extension records.
// Each case names the defect it guards against (B5, B6...).

#include "TestHarness.h"
#include "TestScenes.h"
#include "../src/core/Prelude.h"

#include "cynebyr/integration/CyveylVfxExtension.h"

#include <cyveyl/Cyveyl.h>

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <filesystem>

using namespace cynebyr;
namespace cv = ::cyveyl;
using integration::CyveylVfxExtension;
using integration::CyveylVfxExtensionConfig;

namespace {

constexpr u32 kSize = 128; // pixels of the square HDR target
constexpr f32 kDt = 1.0f / 60.0f;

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

f32 halfToFloat(u16 h) {
    const u32 exponent = (h >> 10u) & 31u;
    const f32 mantissa = static_cast<f32>(h & 1023u) / 1024.0f;
    const f32 v = exponent == 0 ? std::ldexp(mantissa, -14) : std::ldexp(1.0f + mantissa, static_cast<int>(exponent) - 15);
    return (h & 0x8000u) != 0 ? -v : v;
}

// The device, shared by every case, and what a frame of Cyveyl gives to an extension.
class Host {
public:
    static Host& get() {
        static Host host;
        return host;
    }

    [[nodiscard]] bool ready() const { return device_ != nullptr; }
    [[nodiscard]] cv::rhi::Device& device() { return *device_; }
    [[nodiscard]] cv::shader::ShaderSystem& shaders() { return *shaders_; }

    static CyveylVfxExtensionConfig config() {
        CyveylVfxExtensionConfig cfg;
        cfg.shaderCacheDir = cacheDir();
#if defined(CYNEBYR_SLANGC_PATH)
        cfg.slangc = CYNEBYR_SLANGC_PATH;
#endif
        return cfg;
    }

    void attach(CyveylVfxExtension& ext) {
        cv::renderer::ExtensionContext ctx{*device_, device_->bindlessHeap(), *shaders_, {}, {}, kFramesInFlight};
        const cv::Status s = ext.onRegister(ctx);
        CHECK_MSG(s.isOk(), s.message);
    }

    // One frame seen from `eye` towards +X, waited for. Returns the status of the extension.
    // `lost`: the frame is recorded, then given up before it runs.
    cv::Status frame(CyveylVfxExtension& ext, const WorldPos& eye, bool lost = false) {
        namespace rhi = cv::rhi;
        cv::graph::RenderGraph graph;
        graph.setFrameSlot(frame_ % kFramesInFlight);
        const cv::graph::RgTextureHandle hdr =
            graph.importTexture("hdr", hdr_, hdrDesc_, rhi::TextureLayout::Undefined, rhi::TextureLayout::TransferSrc);
        graph.addPass(
            "clear", rhi::QueueType::Graphics, [&](cv::graph::PassBuilder& b) { b.writeTransferTexture(hdr); },
            [hdr](const cv::graph::RenderGraphContext& ctx, rhi::CommandList& cmd) {
                cmd.clearColorTexture(ctx.texture(hdr), rhi::TextureLayout::TransferDst, {{0.0f, 0.0f, 0.0f, 0.0f}});
            });
        cv::scene::Camera camera;
        camera.setPerspective(1.04719755f, kSize, kSize, 10.0f);
        camera.lookAt(eye, eye + WorldPos{100.0, 0.0, 0.0});
        cv::renderer::FrameBlackboard bb{};
        bb.hdrColorTarget = hdr;
        bb.renderExtent = {kSize, kSize};
        bb.displayExtent = {kSize, kSize};
        bb.frameSlot = frame_ % kFramesInFlight;
        bb.device = device_.get();
        bb.shaderSystem = shaders_.get();
        cv::renderer::CameraUniformsSnapshot& cu = bb.cameraUniforms;
        cu.worldPosition = eye;
        cu.prevWorldPosition = eye;
        cu.view = camera.viewMatrix();
        cu.proj = camera.projectionMatrix(false);
        cu.viewProj = cu.proj * cu.view;
        cu.prevViewProj = cu.viewProj;
        cu.nearPlane = 10.0f;
        cu.frameIndex = frame_;
        ++frame_;
        cv::Status s = cv::Status::ok();
        for (const cv::renderer::RenderStage stage :
             {cv::renderer::RenderStage::PreRayTrace, cv::renderer::RenderStage::PreCullCompute,
              cv::renderer::RenderStage::TransparentAndVolumetric}) {
            if (const cv::Status st = ext.recordPasses(stage, graph, bb); !st.isOk() && s.isOk()) {
                s = st;
            }
        }
        if (lost) {
            ext.onFrameDiscarded(bb.frameSlot);
            return s;
        }
        CHECK(graph.compile(device_.get()).isOk());
        auto cmd = device_->beginCommandList();
        auto allocations = graph.execute(*device_, *cmd.value());
        CHECK(allocations.hasValue());
        CHECK(device_->submitAndWait(cmd.takeValue()).isOk());
        if (allocations) {
            allocations.value().release(*device_);
        }
        ext.onFrameCommitted(bb.frameSlot);
        return s;
    }

    // Light received by a column range of the last frame (columns go along +Y).
    f32 light(u32 firstColumn = 0, u32 lastColumn = kSize) {
        cv::rhi::BufferDesc bd{};
        bd.size = static_cast<u64>(kSize) * kSize * 8u;
        bd.usage = cv::rhi::BufferUsage::TransferDst;
        bd.memory = cv::rhi::MemoryUsage::GpuToCpu;
        bd.registerBindless = false;
        auto rb = device_->createBuffer(bd).takeValue();
        auto cmd = device_->beginCommandList().takeValue();
        cv::rhi::BufferTextureCopyRegion region{};
        region.textureExtent = {kSize, kSize, 1u};
        cmd->copyTextureToBuffer(hdr_, cv::rhi::TextureLayout::TransferSrc, rb, region);
        CHECK(device_->submitAndWait(std::move(cmd)).isOk());
        std::vector<u16> texels(static_cast<std::size_t>(kSize) * kSize * 4u);
        CHECK(device_->readBuffer(rb, texels.data(), bd.size).isOk());
        device_->destroyBuffer(rb);
        f32 sum = 0.0f;
        for (u32 y = 0; y < kSize; ++y) {
            for (u32 x = firstColumn; x < lastColumn; ++x) {
                sum += halfToFloat(texels[(static_cast<std::size_t>(y) * kSize + x) * 4u]);
            }
        }
        return sum;
    }

    void shutdown() {
        if (device_ == nullptr) {
            return;
        }
        device_->destroyTexture(hdr_);
        shaders_->clear();
        (void)device_->waitIdle();
        CHECK_MSG(device_->validationErrorCount() == 0u, std::to_string(device_->validationErrorCount()));
        CHECK_MSG(device_->validationWarningCount() == 0u, std::to_string(device_->validationWarningCount()));
        shaders_.reset();
        device_.reset();
    }

private:
    static constexpr u32 kFramesInFlight = 3;

    Host() {
        cv::rhi::DeviceDesc desc{};
        desc.applicationName = "CyNebyrCyveylEffects";
        desc.enableValidation = true;
        desc.headless = true;
        auto created = cv::rhi::createVulkanDevice(desc);
        CHECK_MSG(static_cast<bool>(created), created ? std::string() : created.status().message);
        if (!created) {
            return;
        }
        device_ = created.takeValue();
        shaders_ = std::make_unique<cv::shader::ShaderSystem>(device_.get());
#if defined(CYNEBYR_SLANGC_PATH)
        shaders_->setSlangCompilerPath(CYNEBYR_SLANGC_PATH);
#endif
        hdrDesc_.extent = {kSize, kSize, 1u};
        hdrDesc_.format = cv::rhi::Format::RGBA16_FLOAT;
        hdrDesc_.usage = cv::rhi::TextureUsage::ColorAttachment | cv::rhi::TextureUsage::Storage |
                         cv::rhi::TextureUsage::Sampled | cv::rhi::TextureUsage::TransferSrc |
                         cv::rhi::TextureUsage::TransferDst;
        hdrDesc_.debugName = "hdr";
        hdr_ = device_->createTexture(hdrDesc_).takeValue();
    }

    std::unique_ptr<cv::rhi::Device> device_;
    std::unique_ptr<cv::shader::ShaderSystem> shaders_;
    cv::rhi::TextureDesc hdrDesc_{};
    cv::rhi::TextureHandle hdr_{};
    u32 frame_ = 0;
};

const WorldPos kEye{-300.0, 0.0, 0.0};

// `count` motionless sprites around the effect, for 100 s; "Kill" removes them all when set to 1.
VfxSystem makeStillSystem(u32 count, const char* emitter = "Still") {
    VfxEmitter e;
    e.name = emitter;
    e.target = SimTarget::Gpu;
    e.capacity = 256;
    e.add(SpawnBurst{0.0f, count, 0.0f, 1u});
    e.add(InitSphere{{}, 10.0f, 0u, 0.0f, 0.0f});
    e.add(InitLifetime{100.0f, 100.0f});
    e.add(InitSize{8.0f, 8.0f});
    e.add(KillBox{{-1.0e6f, -1.0e6f, -1.0e6f}, {1.0e6f, 1.0e6f, 1.0e6f}, 0u});
    e.add(BindSprite{});
    VfxSystem sys("Still");
    sys.addEmitter(e);
    sys.exposeParam("Kill", {0.0f, 0.0f, 0.0f, 0.0f});
    sys.bindParam("Kill", emitter, 4u, "killInside");
    return sys;
}

u32 aliveOnGpu(CyveylVfxExtension& ext, VfxInstanceHandle h, u32 emitter = 0) {
    std::array<u32, gpu::CYN_COUNTER_COUNT> c{};
    const Status s = ext.readCounters(h, emitter, c);
    CHECK_MSG(s.isOk(), s.message());
    return c[gpu::CYN_COUNTER_ALIVE_OUT];
}

std::vector<Vec4> readVec4(cv::rhi::BufferHandle buffer) {
    cv::rhi::Device& device = Host::get().device();
    cv::rhi::BufferDesc bd{};
    bd.size = device.bufferInfo(buffer).value().size;
    bd.usage = cv::rhi::BufferUsage::TransferDst;
    bd.memory = cv::rhi::MemoryUsage::GpuToCpu;
    bd.registerBindless = false;
    auto rb = device.createBuffer(bd).takeValue();
    auto cmd = device.beginCommandList().takeValue();
    cmd->copyBuffer(buffer, rb, bd.size);
    CHECK(device.submitAndWait(std::move(cmd)).isOk());
    std::vector<Vec4> out(bd.size / sizeof(Vec4));
    CHECK(device.readBuffer(rb, out.data(), bd.size).isOk());
    device.destroyBuffer(rb);
    return out;
}

} // namespace

TEST_CASE("the test host draws what the extension simulates") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const VfxInstanceHandle h = world.spawn(makeStillSystem(20), {});
    world.tick(kDt);
    const cv::Status s = host.frame(ext, kEye);
    CHECK_MSG(s.isOk(), s.message);
    CHECK(aliveOnGpu(ext, h) == 20u);
    CHECK_MSG(host.light() > 1.0f, std::to_string(host.light()));
}

// ---------------------------------------------------------------------------------------------
// B5: the values of the modules were sent to the GPU once, when the emitter was created.
TEST_CASE("B5: a parameter changed in game reaches the GPU") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const VfxInstanceHandle byParam = world.spawn(makeStillSystem(20), {});
    const VfxInstanceHandle byValue = world.spawn(makeStillSystem(20, "Other"), {});
    const VfxInstanceHandle untouched = world.spawn(makeStillSystem(20, "Third"), {});
    for (int i = 0; i < 4; ++i) { // every frame in flight has its copy of the first values
        world.tick(kDt);
        CHECK(host.frame(ext, kEye).isOk());
    }
    CHECK(aliveOnGpu(ext, byParam) == 20u && aliveOnGpu(ext, byValue) == 20u);
    CHECK(world.setParam(byParam, "Kill", {1.0f, 0.0f, 0.0f, 0.0f}).isOk());
    world.system(byValue)->emitters()[0].graph.find<KillBox>()->killInside = 1u;
    world.tick(kDt);
    CHECK(host.frame(ext, kEye).isOk());
    CHECK_MSG(aliveOnGpu(ext, byParam) == 0u, std::to_string(aliveOnGpu(ext, byParam)));
    CHECK_MSG(aliveOnGpu(ext, byValue) == 0u, std::to_string(aliveOnGpu(ext, byValue)));
    CHECK(aliveOnGpu(ext, untouched) == 20u);
}

TEST_CASE("B5: the sources of a fluid changed in game reach the GPU") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxSystem sys("Smoke");
    FluidGridDesc fluid = cyntest::makeSmokeAndFireSystem(SimTarget::Gpu, 8).fluids()[0];
    fluid.sources[0].densityRate = 0.0f;
    fluid.sources[0].fuelRate = 0.0f;
    sys.addFluid(fluid);
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const VfxInstanceHandle h = world.spawn(sys, {});
    auto densest = [&]() {
        f32 most = 0.0f;
        for (const Vec4& cell : readVec4(ext.fluidScalarsBuffer(h, 0))) {
            most = std::max(most, cell.x);
        }
        return most;
    };
    world.tick(kDt);
    CHECK(host.frame(ext, kEye).isOk());
    CHECK_MSG(densest() == 0.0f, std::to_string(densest()));
    world.system(h)->fluids()[0].sources[0].densityRate = 50.0f;
    world.tick(kDt);
    CHECK(host.frame(ext, kEye).isOk());
    CHECK_MSG(densest() > 0.1f, std::to_string(densest()));
}

// ---------------------------------------------------------------------------------------------
// B6: the shaders were registered under one key per structure: each new effect destroyed those of the
// previous one before its sprites had a pipeline, and only the last was drawn.
TEST_CASE("B6: identical effects launched at the same moment are all drawn") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    CHECK(world.spawn(makeStillSystem(20), {0.0, -100.0, 0.0}).valid());
    CHECK(world.spawn(makeStillSystem(20), {0.0, 0.0, 0.0}).valid());
    CHECK(world.spawn(makeStillSystem(20), {0.0, 100.0, 0.0}).valid());
    world.tick(kDt);
    CHECK(host.frame(ext, kEye).isOk());
    const f32 left = host.light(0, 43);
    const f32 middle = host.light(43, 85);
    const f32 right = host.light(85, 128);
    CHECK_MSG(left > 1.0f, std::to_string(left));
    CHECK_MSG(middle > 1.0f, std::to_string(middle));
    CHECK_MSG(right > 1.0f, std::to_string(right));
}

TEST_CASE("B6: a second extension on the same renderer leaves the effects of the first") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld one;
    VfxWorld two;
    CyveylVfxExtension first(one, Host::config());
    CyveylVfxExtension second(two, Host::config());
    host.attach(first);
    host.attach(second);
    CHECK(one.spawn(makeStillSystem(20), {}).valid());
    CHECK(two.spawn(makeStillSystem(20), {}).valid());
    one.tick(kDt);
    two.tick(kDt);
    CHECK(host.frame(first, kEye).isOk());
    CHECK_MSG(host.light() > 1.0f, std::to_string(host.light()));
    CHECK(host.frame(second, kEye).isOk());
    CHECK_MSG(host.light() > 1.0f, std::to_string(host.light()));
    // An effect of the first extension that starts afterwards.
    CHECK(one.spawn(makeStillSystem(20), {0.0, 100.0, 0.0}).valid());
    one.tick(kDt);
    CHECK(host.frame(first, kEye).isOk());
    CHECK_MSG(host.light(85, 128) > 1.0f, std::to_string(host.light(85, 128)));
}

// ---------------------------------------------------------------------------------------------
// B7: the parent emitter and the fluid were looked up once, when the child was created.
TEST_CASE("B7: a child declared before its parent receives its events on the GPU") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    const VfxSystem ordered = cyntest::makeFireworkSystem(SimTarget::Gpu);
    VfxSystem reversed("Reversed");
    for (std::size_t i = ordered.emitters().size(); i-- > 0;) {
        reversed.addEmitter(ordered.emitters()[i]);
    }
    VfxSystem reference = reversed;
    for (VfxEmitter& e : reference.emitters()) {
        e.target = SimTarget::Cpu;
    }
    VfxWorld world;
    VfxWorld cpu;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const VfxInstanceHandle h = world.spawn(reversed, {});
    const VfxInstanceHandle c = cpu.spawn(reference, {});
    u32 best = 0;
    for (u32 i = 0; i < 90; ++i) {
        world.tick(kDt);
        cpu.tick(kDt);
        CHECK(host.frame(ext, kEye).isOk());
        const u32 expected = cpu.cpuSimulator(c, 0)->aliveCount();
        best = std::max(best, expected);
        if (i % 10 == 9) {
            CHECK_MSG(aliveOnGpu(ext, h) == expected, std::to_string(aliveOnGpu(ext, h)) + " for " + std::to_string(expected));
        }
    }
    CHECK_MSG(best > 100u, std::to_string(best));
}

TEST_CASE("B7: a fluid paused when the effect appeared moves its particles later") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxSystem sys("Wind");
    FluidGridDesc fluid = cyntest::makeSmokeAndFireSystem(SimTarget::Gpu, 8).fluids()[0];
    fluid.sources[0].radius = 60.0f;
    fluid.sources[0].velocity = {0.0f, 0.0f, 600.0f};
    sys.addFluid(fluid);
    VfxEmitter e = makeStillSystem(50).emitters()[0];
    *e.graph.find<InitSphere>() = InitSphere{{0.0f, 0.0f, 30.0f}, 5.0f, 0u, 0.0f, 0.0f};
    *e.graph.find<KillBox>() = KillBox{{-100.0f, -100.0f, 0.0f}, {100.0f, 100.0f, 60.0f}, 0u};
    e.add(SampleFluidVelocity{fluid.name, 20.0f});
    e.lod.disableFluid3DDistance = 1000.0f;
    e.lod.spawnRateScale = {1.0f, 1.0f, 1.0f, 1.0f};
    sys.addEmitter(e);
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const VfxInstanceHandle h = world.spawn(sys, {});
    VfxCamera camera;
    camera.position = {-5000.0, 0.0, 0.0};
    world.setCamera(camera);
    for (int i = 0; i < 30; ++i) {
        world.tick(kDt);
        CHECK(host.frame(ext, kEye).isOk());
    }
    CHECK_MSG(aliveOnGpu(ext, h) == 50u, std::to_string(aliveOnGpu(ext, h)));
    camera.position = kEye;
    world.setCamera(camera);
    for (int i = 0; i < 60; ++i) {
        world.tick(kDt);
        CHECK(host.frame(ext, kEye).isOk());
    }
    CHECK_MSG(aliveOnGpu(ext, h) < 50u, std::to_string(aliveOnGpu(ext, h)));
}

// ---------------------------------------------------------------------------------------------
// B8: the buffers of an effect were kept until the extension was unregistered; an effect that could not
// be created left its buffers behind at every frame and stopped all those after it.
TEST_CASE("B8: the GPU memory of finished effects is released") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    VfxSystem sys = cyntest::makeSmokeAndFireSystem(SimTarget::Gpu, 8);
    auto playOnce = [&] {
        const VfxInstanceHandle h = world.spawn(sys, {});
        for (int i = 0; i < 4; ++i) {
            world.tick(kDt);
            CHECK(host.frame(ext, kEye).isOk());
        }
        CHECK(ext.stats().simulatedEmitters == 2u && ext.stats().simulatedFluids == 1u);
        CHECK(world.destroy(h));
        world.tick(kDt);
        CHECK(host.frame(ext, kEye).isOk());
        host.device().collectGarbage();
        return host.device().bindlessHeap().stats().allocatedStorageBuffers;
    };
    const u32 before = host.device().bindlessHeap().stats().allocatedStorageBuffers;
    playOnce();
    playOnce();
    const u32 once = playOnce(); // every frame in flight has its upload memory
    u32 last = 0;
    for (int i = 0; i < 5; ++i) {
        last = playOnce();
    }
    CHECK_MSG(last == once, std::to_string(once) + " then " + std::to_string(last));
    CHECK_MSG(once <= before + 3u, std::to_string(before) + " then " + std::to_string(once)); // the upload memory
    CHECK(ext.stats().emitters == 0u && ext.stats().fluids == 0u);
}

TEST_CASE("B8: an effect destroyed between the tick and the frame does not disturb the others") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const VfxInstanceHandle early = world.spawn(makeStillSystem(20), {});
    for (int i = 0; i < 2; ++i) { // unknown to the extension, then known
        const VfxInstanceHandle gone = world.spawn(cyntest::makeSmokeAndFireSystem(SimTarget::Gpu, 8), {});
        const VfxInstanceHandle late = world.spawn(makeStillSystem(30), {});
        for (int k = 0; k < i; ++k) {
            world.tick(kDt);
            CHECK(host.frame(ext, kEye).isOk());
        }
        world.tick(kDt);
        CHECK(world.destroy(gone));
        const cv::Status s = host.frame(ext, kEye);
        CHECK_MSG(s.isOk(), s.message);
        CHECK(ext.stats().simulatedEmitters >= 2u);
        CHECK(aliveOnGpu(ext, early) == 20u && aliveOnGpu(ext, late) == 30u);
    }
}

TEST_CASE("B8: an effect that cannot be created leaves nothing behind and lets the others play") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld world;
    CyveylVfxExtensionConfig cfg = Host::config();
    cfg.slangc = cacheDir() / "no_such_slangc";
    CyveylVfxExtension ext(world, cfg);
    host.attach(ext);
    VfxSystem broken = makeStillSystem(20);
    broken.emitters()[0].add(Drag{0.1f, {}});
    broken.emitters()[0].add(Gravity{}); // only here: never compiled before
    const VfxInstanceHandle refused = world.spawn(broken, {});
    CHECK(refused.valid());
    const VfxInstanceHandle sound = world.spawn(makeStillSystem(20), {});
    u32 used = 0;
    for (int i = 0; i < 6; ++i) {
        world.tick(kDt);
        const cv::Status s = host.frame(ext, kEye);
        CHECK_MSG(s.isOk(), s.message);
        const u32 now = host.device().bindlessHeap().stats().allocatedStorageBuffers;
        CHECK_MSG(i < 3 || now == used, std::to_string(used) + " then " + std::to_string(now));
        used = now;
    }
    CHECK_MSG(aliveOnGpu(ext, sound) == 20u, std::to_string(aliveOnGpu(ext, sound)));
    CHECK(host.light() > 1.0f);
    CHECK(ext.stats().failedEffects == 1u && ext.stats().emitters == 1u);
    CHECK_MSG(ext.lastError().starts_with("Still: "), ext.lastError());
    std::array<u32, gpu::CYN_COUNTER_COUNT> counters{};
    CHECK(!ext.readCounters(refused, 0, counters).isOk());
    // Forgotten with its instance, or on demand.
    ext.retryFailedEffects();
    world.tick(kDt);
    CHECK(host.frame(ext, kEye).isOk());
    CHECK(ext.stats().failedEffects == 1u);
    CHECK(world.destroy(refused));
    CHECK(host.frame(ext, kEye).isOk());
    CHECK(ext.stats().failedEffects == 0u);
}

// ---------------------------------------------------------------------------------------------
// B9: the steps of the last tick were run at every frame: again without a tick in between, and only the
// last of several ticks.
TEST_CASE("B9: a frame without a tick shows the effect without moving it on") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const VfxInstanceHandle h = world.spawn(makeStillSystem(20), {});
    world.tick(kDt);
    for (int i = 0; i < 4; ++i) {
        CHECK(host.frame(ext, kEye).isOk());
        CHECK_MSG(aliveOnGpu(ext, h) == 20u, std::to_string(aliveOnGpu(ext, h)));
        CHECK_MSG(host.light() > 1.0f, std::to_string(host.light()));
    }
    // Seen by a camera that moved since: nothing of the drawing is left from the last step.
    CHECK(host.frame(ext, kEye + WorldPos{0.0, -100.0, 0.0}).isOk());
    CHECK_MSG(host.light(0, 43) == 0.0f && host.light(85, 128) > 1.0f, std::to_string(host.light(0, 43)));
}

TEST_CASE("B9: the lights of a frame without a tick follow the camera") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxSystem sys = makeStillSystem(1);
    *sys.emitters()[0].graph.find<InitSphere>() = InitSphere{{}, 0.0f, 0u, 0.0f, 0.0f};
    sys.emitters()[0].add(BindLight{});
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const VfxInstanceHandle h = world.spawn(sys, {});
    world.tick(kDt);
    for (const f64 y : {0.0, -50.0, 120.0}) {
        CHECK(host.frame(ext, kEye + WorldPos{0.0, y, 0.0}).isOk());
        std::array<u32, gpu::CYN_COUNTER_COUNT> counters{};
        CHECK(ext.readCounters(h, 0, counters).isOk());
        CHECK(counters[gpu::CYN_COUNTER_LIGHTS] == 1u);
        const Vec4 light = readVec4(ext.lightBuffer(h, 0))[0]; // relative to the camera
        CHECK_MSG(std::abs(light.x - 300.0f) < 1.0f && std::abs(light.y + static_cast<f32>(y)) < 1.0f,
                  std::to_string(light.x) + " " + std::to_string(light.y));
    }
}

TEST_CASE("B9: every tick between two frames is run") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxSystem sys("Two");
    VfxEmitter still = makeStillSystem(20).emitters()[0];
    still.space = SimSpace::World;
    still.lod.maxDistance = 1.0e9f;
    sys.addEmitter(still);
    VfxEmitter sparks = cyntest::makeSparksEmitter(2000, SimTarget::Gpu);
    sparks.lod.maxDistance = 1.0e9f;
    sys.addEmitter(sparks);
    VfxSystem reference("Two");
    still.target = SimTarget::Cpu;
    sparks.target = SimTarget::Cpu;
    reference.addEmitter(still);
    reference.addEmitter(sparks);
    VfxWorld world;
    VfxWorld cpu;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const VfxInstanceHandle h = world.spawn(sys, {});
    const VfxInstanceHandle c = cpu.spawn(reference, {});
    VfxCamera camera;
    for (u32 frame = 0; frame < 24; ++frame) {
        for (u32 k = 0; k < frame % 4; ++k) { // 0 to 3 ticks per frame
            // The floating origin moves in the first tick of some frames.
            camera.position = {frame >= 12 ? 400000.0 : 0.0, 0.0, 0.0};
            world.setCamera(camera);
            cpu.setCamera(camera);
            world.tick(kDt);
            cpu.tick(kDt);
        }
        CHECK(host.frame(ext, kEye).isOk());
        if (frame > 0) {
            for (u32 e = 0; e < 2; ++e) {
                const u32 expected = cpu.cpuSimulator(c, e)->aliveCount();
                CHECK_MSG(aliveOnGpu(ext, h, e) == expected, std::to_string(aliveOnGpu(ext, h, e)) + " for " + std::to_string(expected));
            }
            CHECK_MSG(host.light() > 1.0f, std::to_string(frame) + ": " + std::to_string(host.light()));
        }
    }
    CHECK(world.stats().rebases == 1u);
}

TEST_CASE("B9: the steps of a frame that was given up are run by the next one") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const VfxInstanceHandle h = world.spawn(makeStillSystem(20), {});
    world.tick(kDt);
    CHECK(host.frame(ext, kEye, true).isOk());
    world.tick(kDt);
    CHECK(host.frame(ext, kEye).isOk());
    CHECK_MSG(aliveOnGpu(ext, h) == 20u, std::to_string(aliveOnGpu(ext, h)));
    // Values sent by a lost frame are sent again.
    CHECK(world.setParam(h, "Kill", {1.0f, 0.0f, 0.0f, 0.0f}).isOk());
    world.tick(kDt);
    CHECK(host.frame(ext, kEye, true).isOk());
    CHECK(host.frame(ext, kEye).isOk());
    CHECK_MSG(aliveOnGpu(ext, h) == 0u, std::to_string(aliveOnGpu(ext, h)));
}

TEST_CASE("zero Vulkan validation errors over the whole suite") { Host::get().shutdown(); }

CYN_TEST_MAIN("cynebyr_cyveyl_effects")
