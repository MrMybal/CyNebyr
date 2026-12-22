// CyNebyr::CyveylExtension driven frame by frame on a real (headless) Cyveyl device, without the rest of
// the renderer: a RenderGraph with one HDR target, a depth buffer, the camera and the stages the extension records.
// Each case names the defect it guards against (B5, B6...).

#include "TestHarness.h"
#include "TestScenes.h"
#include "../src/core/Prelude.h"

#include "cynebyr/cpu/CpuRibbonBuilder.h"
#include "cynebyr/integration/CyveylVfxExtension.h"

#include <cyveyl/Cyveyl.h>

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <filesystem>
#include <map>

using namespace cynebyr;
namespace cv = ::cyveyl;
using integration::CyveylVfxExtension;
using integration::CyveylVfxExtensionConfig;

namespace {

constexpr u32 kSize = 128; // pixels of the square HDR target
constexpr f32 kDt = 1.0f / 60.0f;
constexpr f32 kNear = 10.0f; // of the camera (cm)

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

    bool openSky = false; // a depth buffer with nothing in it, that the volumes ask for
    f32 wall = 0.0f;      // the same with a wall across the view, this far (0: none),
    u32 wallColumn = 0;   // from this column on
    f32 backdrop = 0.0f;  // red, green and blue of the image before the effects
    cv::scene::GpuScene* scene = nullptr;

    void clearView() {
        openSky = false;
        wall = 0.0f;
        wallColumn = 0;
        backdrop = 0.0f;
        scene = nullptr;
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
            [hdr, grey = backdrop](const cv::graph::RenderGraphContext& ctx, rhi::CommandList& cmd) {
                cmd.clearColorTexture(ctx.texture(hdr), rhi::TextureLayout::TransferDst, {{grey, grey, grey, 0.0f}});
            });
        cv::graph::RgTextureHandle depth{};
        const bool hasDepth = openSky || wall > 0.0f;
        if (hasDepth) {
            depth = graph.importTexture("depth", depth_, depthDesc_, rhi::TextureLayout::Undefined,
                                        rhi::TextureLayout::DepthStencilReadOnly);
            graph.addPass(
                "clearDepth", rhi::QueueType::Graphics, [&](cv::graph::PassBuilder& b) { b.writeDepthAttachment(depth); },
                [depth, w = wall, column = wallColumn](const cv::graph::RenderGraphContext& ctx, rhi::CommandList& cmd) {
                    const auto fill = [&](u32 first, f32 value) {
                        rhi::RenderingInfo ri{};
                        ri.renderArea = {{static_cast<i32>(first), 0}, {kSize - first, kSize}};
                        ri.hasDepthAttachment = true;
                        ri.depthAttachment.texture = ctx.texture(depth);
                        ri.depthAttachment.layout = rhi::TextureLayout::DepthStencilAttachment;
                        ri.depthAttachment.loadOp = rhi::LoadOp::Clear;
                        ri.depthAttachment.storeOp = rhi::StoreOp::Store;
                        ri.depthAttachment.clearDepthStencil = {value, 0u};
                        cmd.beginRendering(ri);
                        cmd.endRendering();
                    };
                    fill(0u, w > 0.0f && column == 0u ? kNear / w : 0.0f);
                    if (w > 0.0f && column != 0u) {
                        fill(column, kNear / w);
                    }
                });
        }
        cv::scene::Camera camera;
        camera.setPerspective(1.04719755f, kSize, kSize, kNear);
        camera.lookAt(eye, eye + WorldPos{100.0, 0.0, 0.0});
        cv::renderer::FrameBlackboard bb{};
        bb.hdrColorTarget = hdr;
        if (hasDepth) {
            bb.depthBuffer = depth;
        }
        bb.scene = scene;
        bb.renderExtent = {kSize, kSize};
        bb.displayExtent = {kSize, kSize};
        bb.frameSlot = frame_ % kFramesInFlight;
        bb.device = device_.get();
        bb.shaderSystem = shaders_.get();
        bb.tlasHandle = tlas_;
        bb.tlasBindlessIndex = tlas_.valid() ? device_->getAccelerationStructureBindlessIndex(tlas_) : cv::kInvalidBindlessIndex;
        cv::renderer::CameraUniformsSnapshot& cu = bb.cameraUniforms;
        cu.worldPosition = eye;
        cu.prevWorldPosition = eye;
        cu.view = camera.viewMatrix();
        cu.proj = camera.projectionMatrix(false);
        cu.viewProj = cu.proj * cu.view;
        cu.invViewProj = cyskalyr::inverse(cu.viewProj);
        cu.prevViewProj = cu.viewProj;
        cu.nearPlane = kNear;
        cu.deltaTime = kDt;
        cu.frameIndex = frame_;
        ++frame_;
        cv::Status s = cv::Status::ok();
        for (const cv::renderer::RenderStage stage :
             {cv::renderer::RenderStage::PreRayTrace, cv::renderer::RenderStage::PreCullCompute,
              cv::renderer::RenderStage::OpaqueLighting, cv::renderer::RenderStage::TransparentAndVolumetric}) {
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

    // The last frame, row by row from the top; columns go along +Y.
    std::vector<Vec4> image() {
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
        std::vector<Vec4> out(static_cast<std::size_t>(kSize) * kSize);
        for (std::size_t i = 0; i < out.size(); ++i) {
            const u16* t = &texels[i * 4u];
            out[i] = {halfToFloat(t[0]), halfToFloat(t[1]), halfToFloat(t[2]), halfToFloat(t[3])};
        }
        return out;
    }

    Vec4 pixel(u32 column, u32 row) { return image()[static_cast<std::size_t>(row) * kSize + column]; }

    // Light received by a column range of the last frame.
    f32 light(u32 firstColumn = 0, u32 lastColumn = kSize) {
        const std::vector<Vec4> all = image();
        f32 sum = 0.0f;
        for (u32 y = 0; y < kSize; ++y) {
            for (u32 x = firstColumn; x < lastColumn; ++x) {
                sum += all[static_cast<std::size_t>(y) * kSize + x].x;
            }
        }
        return sum;
    }

    // The triangles seen by the ray queries of the next frames, given relative to kEye (none: removed).
    void setTriangles(const std::vector<Vec3>& corners) {
        namespace rhi = cv::rhi;
        (void)device_->waitIdle();
        if (tlas_.valid()) {
            device_->destroyAccelerationStructure(tlas_);
            device_->destroyAccelerationStructure(blas_);
            device_->destroyBuffer(corners_);
            device_->destroyBuffer(indices_);
            tlas_ = {};
        }
        if (corners.empty()) {
            return;
        }
        std::vector<u32> indices(corners.size());
        for (u32 i = 0; i < indices.size(); ++i) {
            indices[i] = i;
        }
        rhi::BufferDesc bd{};
        bd.usage = rhi::BufferUsage::Storage | rhi::BufferUsage::TransferDst | rhi::BufferUsage::ShaderDeviceAddress |
                   rhi::BufferUsage::AccelerationStructureBuildInput;
        bd.size = corners.size() * sizeof(Vec3);
        corners_ = device_->createBuffer(bd).takeValue();
        CHECK(device_->uploadBuffer(corners_, corners.data(), bd.size).isOk());
        bd.size = indices.size() * sizeof(u32);
        indices_ = device_->createBuffer(bd).takeValue();
        CHECK(device_->uploadBuffer(indices_, indices.data(), bd.size).isOk());
        rhi::BlasGeometryInput g{};
        g.vertexBuffer = corners_;
        g.vertexCount = static_cast<u32>(corners.size());
        g.vertexStride = sizeof(Vec3);
        g.indexBuffer = indices_;
        g.triangleCount = static_cast<u32>(corners.size() / 3);
        rhi::BlasDesc blas{};
        blas.geometries.push_back(g);
        blas_ = device_->createBlas(blas).takeValue();
        rhi::TlasDesc tlas{};
        tlas.instances.push_back({});
        tlas.instances[0].blas = blas_;
        tlas_ = device_->createTlas(tlas).takeValue();
    }

    void shutdown() {
        if (device_ == nullptr) {
            return;
        }
        setTriangles({});
        device_->destroyTexture(hdr_);
        device_->destroyTexture(depth_);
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
        depthDesc_.extent = hdrDesc_.extent;
        depthDesc_.format = cv::rhi::Format::D32_FLOAT;
        depthDesc_.usage = cv::rhi::TextureUsage::Sampled | cv::rhi::TextureUsage::DepthStencilAttachment;
        depthDesc_.debugName = "depth";
        depth_ = device_->createTexture(depthDesc_).takeValue();
    }

    std::unique_ptr<cv::rhi::Device> device_;
    std::unique_ptr<cv::shader::ShaderSystem> shaders_;
    cv::rhi::TextureDesc hdrDesc_{};
    cv::rhi::TextureHandle hdr_{};
    cv::rhi::TextureDesc depthDesc_{};
    cv::rhi::TextureHandle depth_{};
    cv::rhi::AccelerationStructureHandle tlas_{}, blas_{};
    cv::rhi::BufferHandle corners_{}, indices_{};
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
    CyveylVfxExtensionConfig cfg = Host::config();
    cfg.spareBufferBytes = 0; // nothing kept for the next effects (O3)
    CyveylVfxExtension ext(world, cfg);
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
    CHECK_MSG(once <= before + 5u, std::to_string(before) + " then " + std::to_string(once)); // the upload memory, the common buffers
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
    VfxWorldConfig shared;
    shared.originPerInstance = false; // moved by the camera
    VfxWorld world(shared);
    VfxWorld cpu(shared);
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

// ---------------------------------------------------------------------------------------------
// B10: a ray query collision sent the particle back where it came from (normal = - direction) and took
// any triangle met on the way.
TEST_CASE("B10: particles bounce on the surface the ray met, at the nearest hit") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    if (!host.device().capabilities().hasRayQuery) {
        std::printf("    no ray query on this device\n");
        return;
    }
    struct Case {
        const char* name;
        Vec3 normal;
        f32 cell;    // side of the squares of the ground (two triangles each)
        Vec3 velocity;
    };
    for (const Case& k : {Case{"flat", {0.0f, 0.0f, 1.0f}, 400.0f, {0.0f, 150.0f, -200.0f}},
                          Case{"slope", cyskalyr::normalize(Vec3{0.2f, -0.5f, 1.0f}), 400.0f, {30.0f, 150.0f, -200.0f}},
                          Case{"fast", cyskalyr::normalize(Vec3{0.0f, 0.4f, 1.0f}), 400.0f, {0.0f, 900.0f, -3000.0f}},
                          Case{"fine mesh", cyskalyr::normalize(Vec3{0.1f, 0.3f, 1.0f}), 7.0f, {-40.0f, 90.0f, -200.0f}},
                          Case{"grazing", {0.0f, 0.0f, 1.0f}, 400.0f, {0.0f, 200.0f, -20.0f}}}) {
        // Ground through (0, 0, -20), and others below that the nearest one hides.
        std::vector<Vec3> corners;
        const Vec3 side = cyskalyr::normalize(cyskalyr::cross(k.normal, Vec3{1.0f, 0.0f, 0.0f}));
        const Vec3 front = cyskalyr::cross(side, k.normal);
        const i32 cells = k.cell > 100.0f ? 1 : 24;
        for (const f32 depth : {24.0f, 22.0f, 20.0f, 21.0f, 23.0f}) {
            const Vec3 centre = Vec3{300.0f, 0.0f, -20.0f} - k.normal * (depth - 20.0f); // relative to kEye
            auto corner = [&](i32 u, i32 v) {
                return centre + front * ((static_cast<f32>(u) - 0.43f) * k.cell) + side * ((static_cast<f32>(v) - 0.39f) * k.cell);
            };
            for (i32 u = -cells; u < cells; ++u) {
                for (i32 v = -cells; v < cells; ++v) {
                    corners.insert(corners.end(), {corner(u, v), corner(u + 1, v), corner(u, v + 1)});
                    corners.insert(corners.end(), {corner(u + 1, v + 1), corner(u, v + 1), corner(u + 1, v)});
                }
            }
        }
        host.setTriangles(corners);

        // The same bounce on the CPU, against the plane of the ground.
        VfxEmitter e;
        e.name = "Bounce";
        e.capacity = 16;
        e.add(SpawnBurst{0.0f, 1u, 0.0f, 1u});
        e.add(InitSphere{{}, 0.0f, 0u, 0.0f, 0.0f});
        e.add(InitVelocity{k.velocity, {}});
        e.add(InitLifetime{100.0f, 100.0f});
        VfxEmitter reference = e;
        const f32 radius = 2.0f;
        reference.add(PlaneCollision{k.normal, 20.0f * k.normal.z, 1.0f, 0.0f, radius});
        e.target = SimTarget::Gpu;
        e.add(RayQueryCollision{1.0f, 0.0f, radius});
        e.add(BindLight{});
        VfxSystem gpuSystem("Bounce");
        gpuSystem.addEmitter(e);
        VfxSystem cpuSystem("Bounce");
        cpuSystem.addEmitter(reference);
        VfxWorld world;
        VfxWorld cpu;
        CyveylVfxExtension ext(world, Host::config());
        host.attach(ext);
        const VfxInstanceHandle h = world.spawn(gpuSystem, {});
        const VfxInstanceHandle c = cpu.spawn(cpuSystem, {});
        bool bounced = false;
        for (int i = 0; i < 90 && !bounced; ++i) {
            world.tick(kDt);
            cpu.tick(kDt);
            CHECK(host.frame(ext, kEye).isOk());
            const Vec3 v = cpu.cpuSimulator(c, 0)->velocity(0);
            bounced = cyskalyr::dot(v, k.normal) > 0.0f;
        }
        CHECK(bounced);
        // A ray only meets a grazed ground once the centre of the particle reaches it: a few steps later.
        for (int i = 0; i < 8; ++i) {
            world.tick(kDt);
            cpu.tick(kDt);
            CHECK(host.frame(ext, kEye).isOk());
        }
        // Then four steps: the direction taken shows, wherever each path put the particle at the contact.
        const Vec4 at = readVec4(ext.lightBuffer(h, 0))[0];
        for (int i = 0; i < 4; ++i) {
            world.tick(kDt);
            cpu.tick(kDt);
            CHECK(host.frame(ext, kEye).isOk());
        }
        const Vec4 after = readVec4(ext.lightBuffer(h, 0))[0];
        const Vec3 velocity = Vec3{after.x - at.x, after.y - at.y, after.z - at.z} / (4.0f * kDt);
        const Vec3 expected = cpu.cpuSimulator(c, 0)->velocity(0);
        const f32 error = cyskalyr::length(velocity - expected) / cyskalyr::length(expected);
        CHECK_MSG(error < 0.02f, std::string(k.name) + ": " + std::to_string(velocity.x) + " " + std::to_string(velocity.y) + " " +
                                     std::to_string(velocity.z) + " for " + std::to_string(expected.x) + " " +
                                     std::to_string(expected.y) + " " + std::to_string(expected.z));
        // Kept on the right side of the first ground.
        const f32 height = cyskalyr::dot(Vec3{at.x - 300.0f, at.y, at.z + 20.0f}, k.normal);
        CHECK_MSG(height > radius * 0.9f, std::string(k.name) + ": " + std::to_string(height));
    }
    host.setTriangles({});
}

// B25: the ray started from where the speed, already turned by a plane, seemed to come from: under the ground.
TEST_CASE("B25: a particle that bounces on a plane is stopped by a wall of the scene") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    if (!host.device().capabilities().hasRayQuery) {
        std::printf("    no ray query on this device\n");
        return;
    }
    const f32 wall = 40.0f; // across +X, standing on the ground at z = 0
    const auto at = [&](f32 y, f32 z) { return Vec3{300.0f + wall, y, z}; }; // relative to kEye
    host.setTriangles({at(-500.0f, 0.0f), at(500.0f, 0.0f), at(-500.0f, 900.0f), at(500.0f, 900.0f), at(-500.0f, 900.0f), at(500.0f, 0.0f)});
    u32 through = 0;
    for (u32 k = 0; k < 8; ++k) { // heights: the bounce comes before the wall, with it or after it
        VfxEmitter e;
        e.name = "Bounce";
        e.target = SimTarget::Gpu;
        e.capacity = 16;
        e.add(SpawnBurst{0.0f, 1u, 0.0f, 1u});
        e.add(InitSphere{{0.0f, 0.0f, 2.0f + 5.0f * static_cast<f32>(k)}, 0.0f, 0u, 0.0f, 0.0f});
        e.add(InitVelocity{{1500.0f, 0.0f, -1200.0f}, {}});
        e.add(InitLifetime{100.0f, 100.0f});
        e.add(PlaneCollision{{0.0f, 0.0f, 1.0f}, 0.0f, 0.9f, 0.0f, 0.0f});
        e.add(RayQueryCollision{0.5f, 0.0f, 0.0f});
        e.add(BindLight{});
        VfxSystem sys("Bounce");
        sys.addEmitter(e);
        VfxWorld world;
        CyveylVfxExtension ext(world, Host::config());
        host.attach(ext);
        const VfxInstanceHandle h = world.spawn(sys, {});
        for (int i = 0; i < 8; ++i) {
            world.tick(kDt);
            CHECK(host.frame(ext, kEye).isOk());
        }
        const f32 x = readVec4(ext.lightBuffer(h, 0))[0].x - 300.0f;
        through += x > wall + 0.1f ? 1u : 0u;
    }
    CHECK_MSG(through == 0u, std::to_string(through) + " of 8 went through the wall");
    host.setTriangles({});
}

// ---------------------------------------------------------------------------------------------
// B11: the name of the emitter was part of the file names and of the command line of the compiler.
TEST_CASE("B11: any emitter name can be compiled and drawn") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const VfxInstanceHandle h = world.spawn(makeStillSystem(20, "../up/$(echo x) %TEMP% \"q\"\n#error injected"), {});
    world.tick(kDt);
    CHECK(host.frame(ext, kEye).isOk());
    CHECK_MSG(ext.stats().failedEffects == 0u, ext.lastError());
    CHECK(aliveOnGpu(ext, h) == 20u && host.light() > 1.0f);
}

// ---------------------------------------------------------------------------------------------
// O3: every effect had about twenty buffers of its own, created and sent one by one in its first frame, and its
// shaders were compiled during that frame.
namespace {

VfxSystem makeFieldSystem(u32 side) {
    VfxSystem sys("Field");
    VfxEmitter e = cyntest::makePlacedEmitter(3, SimTarget::Gpu);
    VectorField3D& f = e.graph.find<VectorField>()->field;
    f.nx = f.ny = f.nz = side;
    f.data.assign(static_cast<std::size_t>(side) * side * side, Vec3{0.0f, 0.0f, 100.0f});
    sys.addEmitter(e);
    return sys;
}

// Counters and buffers of the particles after `frames` ticks.
struct Played {
    std::array<u32, gpu::CYN_COUNTER_COUNT> counters{};
    std::vector<Vec4> scalars;
    f32 light = 0.0f;
};

Played play(Host& host, VfxWorld& world, CyveylVfxExtension& ext, const VfxSystem& sys, int frames, bool firstLost = false) {
    const VfxInstanceHandle h = world.spawn(sys, {});
    for (int i = 0; i < frames; ++i) {
        world.tick(kDt);
        if (i == 0 && firstLost) {
            CHECK(host.frame(ext, kEye, true).isOk());
        }
        CHECK(host.frame(ext, kEye).isOk());
    }
    Played p;
    const u32 last = static_cast<u32>(sys.emitters().size()) - 1u;
    CHECK(ext.readCounters(h, last, p.counters).isOk());
    if (!sys.fluids().empty()) {
        p.scalars = readVec4(ext.fluidScalarsBuffer(h, 0));
    }
    p.light = host.light();
    CHECK(world.destroy(h));
    for (int i = 0; i < 4; ++i) { // until no frame in flight has it any more
        world.tick(kDt);
        CHECK(host.frame(ext, kEye).isOk());
    }
    return p;
}

bool samePlay(const Played& a, const Played& b) {
    return a.counters == b.counters && a.light == b.light && a.scalars.size() == b.scalars.size() &&
           std::memcmp(a.scalars.data(), b.scalars.data(), a.scalars.size() * sizeof(Vec4)) == 0;
}

} // namespace

TEST_CASE("O3: an effect played again creates nothing, and is the same as the first time") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const VfxSystem effects[] = {cyntest::makeSmokeAndFireSystem(SimTarget::Gpu, 8), cyntest::makeFireworkSystem(SimTarget::Gpu),
                                 makeFieldSystem(8), makeStillSystem(20)};
    for (const VfxSystem& sys : effects) {
        const Played first = play(host, world, ext, sys, 20);
        const u32 created = ext.stats().createdBuffers;
        CHECK(ext.stats().spareBytes > 0u);
        const Played again = play(host, world, ext, sys, 20);
        CHECK_MSG(ext.stats().createdBuffers == created, sys.name() + ": " + std::to_string(ext.stats().createdBuffers - created));
        CHECK_MSG(samePlay(first, again), sys.name());
        // Its first frame, which gives the buffers their first contents, may be given up.
        CHECK_MSG(samePlay(first, play(host, world, ext, sys, 20, true)), sys.name());
    }
}

TEST_CASE("O3: a prepared effect starts without creating nor compiling anything") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    CHECK(!ext.prepare(makeStillSystem(20)).isOk()); // not registered
    host.attach(ext);
    VfxSystem sys = cyntest::makeSmokeAndFireSystem(SimTarget::Gpu, 8);
    VfxSystem field = makeFieldSystem(8);
    field.emitters()[0].add(Drag{0.123f, {}}); // only here: never compiled before
    CHECK(ext.prepare(sys, 2).isOk());
    CHECK(ext.prepare(field).isOk());
    const auto ready = ext.stats();
    CHECK(ready.compiledShaders > 0u && ready.createdBuffers > 0u);
    const VfxInstanceHandle a = world.spawn(sys, {});
    const VfxInstanceHandle b = world.spawn(sys, {0.0, 200.0, 0.0});
    const VfxInstanceHandle c = world.spawn(field, {});
    for (int i = 0; i < 4; ++i) {
        world.tick(kDt);
        CHECK(host.frame(ext, kEye).isOk());
        CHECK(ext.stats().compiledShaders == ready.compiledShaders);
        // But the memory of the values sent, one per frame in flight.
        CHECK_MSG(ext.stats().createdBuffers <= ready.createdBuffers + std::min(i + 1, 3), std::to_string(ext.stats().createdBuffers - ready.createdBuffers));
    }
    CHECK(ext.stats().emitters == 5u && ext.stats().fluids == 2u);
    CHECK(aliveOnGpu(ext, c) > 0u && aliveOnGpu(ext, a) == aliveOnGpu(ext, b));

    VfxSystem broken = makeStillSystem(20);
    broken.emitters()[0].capacity = 0;
    CHECK(!ext.prepare(broken).isOk());
}

TEST_CASE("O3: effects share their vector field on the GPU until one of them changes it") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const VfxSystem sys = makeFieldSystem(8);
    VfxInstanceHandle h[3]{};
    for (VfxInstanceHandle& one : h) {
        one = world.spawn(sys, {});
    }
    auto play = [&](int frames) {
        u32 sent = 0;
        for (int i = 0; i < frames; ++i) {
            world.tick(kDt);
            CHECK(host.frame(ext, kEye).isOk());
            sent += ext.stats().valueUploads;
        }
        return sent;
    };
    const u32 first = play(3);
    CHECK_MSG(first == 4u, std::to_string(first)); // the parameters of each, one vector field
    CHECK(play(3) == 0u);
    const u32 created = ext.stats().createdBuffers;
    for (int i = 0; i < 3; ++i) { // an animated field: one more buffer, not one per frame
        for (Vec3& v : world.system(h[1])->emitters()[0].graph.find<VectorField>()->field.data) {
            v = {0.0f, 0.0f, -100.0f * static_cast<f32>(i + 1)};
        }
        const u32 sent = play(1);
        CHECK_MSG(sent == 1u, std::to_string(sent));
    }
    CHECK_MSG(ext.stats().createdBuffers == created + 1u, std::to_string(ext.stats().createdBuffers - created));
    CHECK(play(2) == 0u);
}

TEST_CASE("A1: no particle is left on the GPU when an effect is finished") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    VfxEmitter once = makeStillSystem(20).emitters()[0];
    once.graph.find<InitLifetime>()->min = 0.3f;
    once.graph.find<InitLifetime>()->max = 0.8f;
    VfxSystem sys("Once");
    sys.addEmitter(once);
    for (const u32 stall : {0u, 30u}) { // ticks without a frame: steps are given up, and the particles wait
        const VfxInstanceHandle h = world.spawn(sys, {});
        u32 alive = 0;
        u32 ticks = 0;
        for (; ticks < 300 && !world.isFinished(h); ++ticks) {
            world.tick(kDt);
            if (ticks < 20 || ticks >= 20 + stall) {
                CHECK(host.frame(ext, kEye).isOk());
                alive = aliveOnGpu(ext, h);
                CHECK(ticks > 15 || alive == 20u);
            }
        }
        CHECK_MSG(alive == 0u, std::to_string(alive));
        const u32 expected = 50u + (stall > 8u ? stall - 8u : 0u);
        CHECK_MSG(ticks >= expected - 3u && ticks <= expected + 4u, std::to_string(ticks) + " for " + std::to_string(expected));
        CHECK(world.destroy(h));
    }
}

// ---------------------------------------------------------------------------------------------
// B23: sizes changed in game, before or after the buffers are made.
TEST_CASE("B23: an effect whose sizes change in game keeps its buffers and its particles") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxSystem sys = makeStillSystem(20);
    VfxEmitter& e = sys.emitters()[0];
    e.add(BindLight{4.0f, 10.0f, 8u});
    e.add(EmitEventOnSpawn{4u});
    f32 expected = 0.0f;
    for (const int change : {-1, 0, 2}) { // never, before the first frame, later
        VfxWorld world;
        CyveylVfxExtension ext(world, Host::config());
        host.attach(ext);
        const VfxInstanceHandle h = world.spawn(sys, {});
        for (int i = 0; i < 5; ++i) {
            world.tick(kDt);
            if (i == change) {
                VfxEmitter& live = world.system(h)->emitters()[0];
                live.capacity = 8192;
                live.graph.find<BindLight>()->maxLights = 4096u;
                live.graph.find<EmitEventOnSpawn>()->maxPerFrame = 4096u;
            }
            CHECK(host.frame(ext, kEye).isOk());
            std::array<u32, gpu::CYN_COUNTER_COUNT> counters{};
            CHECK(ext.readCounters(h, 0, counters).isOk());
            const std::string when = std::to_string(change) + ", frame " + std::to_string(i);
            CHECK_MSG(counters[gpu::CYN_COUNTER_ALIVE_OUT] == 20u, when);
            CHECK_MSG(counters[gpu::CYN_COUNTER_EVENTS_DROPPED] == (i == 0 ? 16u : 0u), when);
        }
        expected = change < 0 ? host.light() : expected;
        CHECK_MSG(std::abs(host.light() - expected) < 0.01f * expected, std::to_string(host.light()) + " for " + std::to_string(expected));
    }
}

TEST_CASE("B23: a fluid whose dimensions change in game keeps its grid") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    host.openSky = true;
    const VfxSystem sys = cyntest::makeSmokeAndFireSystem(SimTarget::Gpu, 16); // smoke, and particles it carries
    f32 expected = 0.0f;
    for (const int change : {-1, 0, 10}) { // never, before the first frame, later
        VfxWorld world;
        CyveylVfxExtension ext(world, Host::config());
        host.attach(ext);
        const VfxInstanceHandle h = world.spawn(sys, {});
        for (int i = 0; i < 40; ++i) {
            world.tick(kDt);
            if (i == change) {
                world.system(h)->fluids()[0].dimX = 40;
                world.system(h)->fluids()[0].dimZ = 6;
            }
            CHECK(host.frame(ext, kEye).isOk());
        }
        CHECK(ext.stats().volumeDraws == 1u && aliveOnGpu(ext, h) > 100u);
        expected = change < 0 ? host.light() : expected;
        CHECK_MSG(expected > 1.0f && std::abs(host.light() - expected) < 1.0e-3f * expected,
                  std::to_string(change) + ": " + std::to_string(host.light()) + " for " + std::to_string(expected));
    }
    host.openSky = false;
}

// ---------------------------------------------------------------------------------------------
// B18: CullBehavior::Kill did nothing to the particles on the GPU: they came back frozen.
TEST_CASE("B18: an effect killed by its distance comes back without its former particles") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxSystem sys = makeStillSystem(20);
    VfxEmitter rate = sys.emitters()[0]; // goes on once it is back
    rate.name = "Rate";
    *rate.graph.find<SpawnBurst>() = SpawnBurst{0.0f, 0u, 0.0f, 1u};
    rate.add(SpawnRate{60.0f});
    sys.addEmitter(rate);
    for (VfxEmitter& e : sys.emitters()) {
        e.lod.maxDistance = 5000.0f;
        e.lod.cullBehavior = CullBehavior::Kill;
    }
    VfxSystem reference = sys;
    for (VfxEmitter& e : reference.emitters()) {
        e.target = SimTarget::Cpu;
    }
    for (const int away : {1, 40}) { // ticks
        VfxWorld world;
        CyveylVfxExtension ext(world, Host::config());
        host.attach(ext);
        const VfxInstanceHandle h = world.spawn(sys, {});
        const VfxInstanceHandle cpu = world.spawn(reference, {});
        for (int i = 0; i < 30 + away + 10; ++i) {
            world.setCamera(VfxCamera{.position = i >= 30 && i < 30 + away ? WorldPos{10000.0, 0.0, 0.0} : WorldPos{}});
            world.tick(kDt);
            CHECK(host.frame(ext, kEye).isOk());
            const bool hidden = i >= 30 && i < 30 + away;
            CHECK_MSG((host.light() > 0.0f) == !hidden, std::to_string(i));
        }
        for (u32 e = 0; e < 2; ++e) {
            const u32 expected = world.cpuSimulator(cpu, e)->aliveCount();
            CHECK_MSG(aliveOnGpu(ext, h, e) == expected, std::to_string(aliveOnGpu(ext, h, e)) + " for " + std::to_string(expected));
        }
        CHECK(world.cpuSimulator(cpu, 0)->aliveCount() == 0u);
    }
}

TEST_CASE("B18: an effect stepped at a low rate is drawn at every frame") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxSystem sys = makeStillSystem(20);
    sys.emitters()[0].lod.maxDistance = 100.0f; // nearer than the camera
    sys.emitters()[0].lod.cullBehavior = CullBehavior::TickLowRate;
    sys.emitters()[0].lod.lowRateInterval = 0.25f;
    VfxWorld world;
    world.setCamera(VfxCamera{.position = kEye});
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const VfxInstanceHandle h = world.spawn(sys, {});
    u32 lit = 0;
    for (int i = 0; i < 60; ++i) {
        world.tick(kDt);
        CHECK(host.frame(ext, kEye).isOk());
        lit += host.light() > 1.0f ? 1u : 0u;
    }
    CHECK_MSG(world.emitterInfo(h, 0).tick <= 4u, std::to_string(world.emitterInfo(h, 0).tick));
    CHECK_MSG(lit >= 45u, std::to_string(lit) + " frames"); // all but those before the first step
}

// ---------------------------------------------------------------------------------------------
// A2: rotation and scale of an effect.
TEST_CASE("A2: sprites and smoke are drawn turned and scaled") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    host.openSky = true;
    // A ball of burning gas 280 cm in front of the effect, sprites around it.
    VfxSystem gas("Gas");
    FluidGridDesc grid;
    grid.name = "Gas";
    grid.target = SimTarget::Gpu;
    grid.dimX = grid.dimY = grid.dimZ = 16;
    grid.cellSize = 10.0f;
    grid.origin = {200.0f, -80.0f, -80.0f};
    grid.temperatureLift = 0.0f;
    grid.densityWeight = 0.0f;
    FluidSource source;
    source.position = {80.0f, 80.0f, 80.0f};
    source.radius = 40.0f;
    source.velocityRate = 0.0f;
    source.densityRate = 10.0f;
    source.temperature = 2.0f;
    source.temperatureRate = 20.0f;
    grid.sources.push_back(source);
    gas.addFluid(grid);
    VfxEmitter volume;
    volume.name = "Volume";
    volume.target = SimTarget::Gpu;
    volume.add(SpawnRate{0.0f});
    volume.add(BindVolume{"Gas", 0.04f, 0.7f, 0.01f});
    gas.addEmitter(volume);
    VfxSystem sprites = makeStillSystem(20);
    sprites.emitters()[0].localOffset = {280.0f, 0.0f, 0.0f};
    VfxSystem sized = sprites;
    sized.emitters()[0].add(InitSize{20.0f, 60.0f});
    for (const VfxSystem* sys : {&gas, &sprites, &sized}) {
        const auto lightOf = [&](const WorldPos& at, const VfxPlacement& p, u32 first = 0, u32 last = 128) {
            VfxWorld world;
            CyveylVfxExtension ext(world, Host::config());
            host.attach(ext);
            const VfxInstanceHandle h = world.spawn(*sys, at);
            CHECK(world.setRotation(h, p.rotation) && world.setScale(h, p.scale));
            for (int i = 0; i < 8; ++i) {
                world.tick(kDt);
                CHECK(host.frame(ext, kEye).isOk());
            }
            CHECK((ext.stats().volumeDraws == 1u) == (sys == &gas));
            return host.light(first, last);
        };
        const f32 plain = lightOf({}, {});
        CHECK_MSG(plain > 1.0f, std::to_string(plain));
        // Twice as large and as far: the same image. Turned round, and moved behind what it shows: the same too.
        const f32 large = lightOf({300.0, 0.0, 0.0}, {{}, 2.0f});
        CHECK_MSG(std::abs(large - plain) < 0.02f * plain, std::to_string(large) + " for " + std::to_string(plain));
        const f32 round = lightOf({560.0, 0.0, 0.0}, {Quat::fromAxisAngle(Vec3::up(), cyskalyr::kPi), 1.0f});
        CHECK_MSG(std::abs(round - plain) < 0.1f * plain, std::to_string(round) + " for " + std::to_string(plain));
        // On the right of the image only, then out of it.
        const VfxPlacement right{Quat::fromAxisAngle(Vec3::up(), 0.6f), 1.0f};
        CHECK(lightOf({}, right, 0, 60) < 0.01f * plain && lightOf({}, right, 64, 128) > 0.3f * plain);
        CHECK(lightOf({}, {Quat::fromAxisAngle(Vec3::up(), cyskalyr::kPi * 0.75f), 1.0f}) < 0.01f * plain);
    }
    host.openSky = false;
}

// ---------------------------------------------------------------------------------------------
// A3: only additive sprites were drawn, through the walls; no ribbon, no mesh, no texture, no event of the GPU.
namespace {

// Columns or rows of a view of 60 degrees per cm, `distance` cm away.
f32 pixelsPerCm(f32 distance) { return static_cast<f32>(kSize) / (2.0f * distance * 0.57735027f); }

// One motionless sprite of `size` cm in the middle of the view, 300 cm away.
VfxSystem makeSprite(f32 size, const Vec4& color, const BindSprite& sprite) {
    VfxEmitter e;
    e.name = "Sprite";
    e.target = SimTarget::Gpu;
    e.capacity = 16;
    e.add(SpawnBurst{0.0f, 1u, 0.0f, 1u});
    e.add(InitSphere{{}, 0.0f, 0u, 0.0f, 0.0f});
    e.add(InitLifetime{100.0f, 100.0f});
    e.add(InitSize{size, size});
    e.add(InitColor{color, color});
    e.add(sprite);
    VfxSystem sys("Sprite");
    sys.addEmitter(e);
    return sys;
}

// A flat trail that goes to the right (+Y) at 100 cm/s across the middle of the view, from 60 cm on its left.
VfxSystem makeTrail(const Vec4& color, const BindRibbon& ribbon) {
    VfxEmitter e;
    e.name = "Trail";
    e.target = SimTarget::Gpu;
    e.capacity = 256;
    e.localOffset = {0.0f, -60.0f, 0.0f};
    e.add(SpawnRate{60.0f});
    e.add(InitCone{{}, {0.0f, 1.0f, 0.0f}, 0.0f, 100.0f, 100.0f});
    e.add(InitLifetime{10.0f, 10.0f});
    e.add(InitSize{100.0f, 100.0f});
    e.add(InitColor{color, color});
    e.add(InitRibbon{1u});
    e.add(ribbon);
    VfxSystem sys("Trail");
    sys.addEmitter(e);
    return sys;
}

} // namespace

TEST_CASE("A3: a wall hides the sprites behind it") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    for (const f32 softness : {0.0f, 50.0f}) {
        BindSprite sprite;
        sprite.softness = softness;
        VfxWorld world;
        CyveylVfxExtension ext(world, Host::config());
        host.attach(ext);
        world.spawn(makeSprite(100.0f, {1.0f, 1.0f, 1.0f, 1.0f}, sprite), {});
        world.tick(kDt);
        const auto lightWith = [&](f32 distance, u32 column, u32 first, u32 last) {
            host.wall = distance;
            host.wallColumn = column;
            CHECK(host.frame(ext, kEye).isOk());
            return host.light(first, last);
        };
        host.openSky = true;
        const f32 half = lightWith(0.0f, 0u, 64u, 128u);
        CHECK_MSG(half > 100.0f, std::to_string(half));
        CHECK(std::abs(lightWith(1000.0f, 0u, 64u, 128u) - half) < 0.001f * half); // far behind
        CHECK_MSG(lightWith(200.0f, 64u, 64u, 128u) == 0.0f, std::to_string(softness)); // in front, on the right only
        CHECK(std::abs(host.light(0u, 64u) - half) < 0.01f * half);
        const f32 close = lightWith(325.0f, 0u, 64u, 128u);
        CHECK_MSG(std::abs(close / half - (softness > 0.0f ? 0.5f : 1.0f)) < 0.01f, std::to_string(close / half));
    }
    host.clearView();
}

TEST_CASE("A3: a ribbon is drawn along the way of its particles") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    world.spawn(makeTrail({1.0f, 1.0f, 1.0f, 1.0f}, BindRibbon{0u, 0.2f, 1.0f, 128u}), {});
    for (int i = 0; i < 60; ++i) {
        world.tick(kDt);
        CHECK(host.frame(ext, kEye).isOk());
    }
    // From -60 to +38 cm or so, 20 cm high.
    const std::vector<Vec4> image = host.image();
    const f32 scale = pixelsPerCm(300.0f);
    const auto columnOf = [scale](f32 y) { return static_cast<u32>(64.0f + y * scale); };
    u32 empty = 0;
    for (u32 x = columnOf(-58.0f); x <= columnOf(35.0f); ++x) {
        u32 rows = 0;
        for (u32 y = 0; y < kSize; ++y) {
            rows += image[static_cast<std::size_t>(y) * kSize + x].x > 0.0f ? 1u : 0u;
        }
        CHECK_MSG(rows == 0u || (rows >= 6u && rows <= 9u), std::to_string(rows));
        empty += rows == 0u ? 1u : 0u;
    }
    CHECK_MSG(empty == 0u, std::to_string(empty) + " columns without the ribbon");
    CHECK(host.light(0u, columnOf(-63.0f)) == 0.0f && host.light(columnOf(43.0f), kSize) == 0.0f);
}

TEST_CASE("A3: the ribbon goes on over the particles that died before older ones") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxSystem sys = makeTrail({1.0f, 1.0f, 1.0f, 1.0f}, BindRibbon{0u, 0.2f, 1.0f, 128u});
    *sys.emitters()[0].graph.find<InitLifetime>() = InitLifetime{0.1f, 1.2f};
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    VfxSystem onCpu = sys;
    onCpu.emitters()[0].target = SimTarget::Cpu;
    VfxWorld cpu;
    const VfxInstanceHandle reference = cpu.spawn(onCpu, {});
    world.spawn(sys, {});
    for (int i = 0; i < 100; ++i) {
        world.tick(kDt);
        cpu.tick(kDt);
        CHECK(host.frame(ext, kEye).isOk());
    }
    // One piece, from the oldest particle to the youngest, as CpuRibbonBuilder.
    const CpuParticleSim& sim = *cpu.cpuSimulator(reference, 0);
    CpuRibbonBuilder builder;
    builder.reserve(sim.capacity());
    std::vector<RibbonVertex> vertices(2u * sim.capacity());
    const u32 written = builder.build(sim, *sys.emitters()[0].graph.find<BindRibbon>(), {-300.0f, 0.0f, 0.0f}, vertices, {}, nullptr);
    CHECK_MSG(written >= 40u && written < 2u * 70u, std::to_string(written)); // some are dead
    f32 left = 1.0e9f, right = -1.0e9f;
    for (u32 i = 0; i < written; ++i) {
        left = std::min(left, vertices[i].position.y);
        right = std::max(right, vertices[i].position.y);
    }
    const f32 scale = pixelsPerCm(300.0f);
    const u32 first = static_cast<u32>(64.0f + left * scale) + 1u;
    const u32 last = static_cast<u32>(64.0f + right * scale);
    CHECK_MSG(last > first + 20u, std::to_string(first) + " to " + std::to_string(last));
    for (u32 x = first; x < last; ++x) {
        CHECK_MSG(host.light(x, x + 1u) > 0.0f, "column " + std::to_string(x) + " between " + std::to_string(first) + " and " + std::to_string(last));
    }
    CHECK(host.light(0u, first - 1u) == 0.0f && host.light(last + 1u, kSize) == 0.0f);
    host.wall = 200.0f;
    CHECK(host.frame(ext, kEye).isOk());
    CHECK(host.light() == 0.0f);
    host.clearView();
}

TEST_CASE("A3: smoke hides what is behind it, sparks add their light to it") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    for (const u32 blend : {kBlendAdditive, kBlendAlpha}) {
        BindSprite sprite;
        sprite.blend = blend;
        VfxWorld world;
        CyveylVfxExtension ext(world, Host::config());
        host.attach(ext);
        const VfxInstanceHandle h = world.spawn(makeSprite(100.0f, {0.25f, 0.25f, 0.25f, 1.0f}, sprite), {});
        world.tick(kDt);
        host.backdrop = 4.0f;
        CHECK(host.frame(ext, kEye).isOk());
        CHECK(ext.stats().spriteDraws == 1u && ext.stats().sortedEmitters == blend);
        CHECK_MSG(std::abs(host.pixel(64u, 64u).x - (blend == kBlendAlpha ? 0.25f : 4.25f)) < 0.02f, std::to_string(host.pixel(64u, 64u).x));
        CHECK(host.pixel(4u, 4u).x == 4.0f);
        // Changed while it plays.
        world.system(h)->emitters()[0].graph.find<BindSprite>()->blend = 1u - blend;
        world.tick(kDt);
        CHECK(host.frame(ext, kEye).isOk());
        CHECK_MSG(std::abs(host.pixel(64u, 64u).x - (blend == kBlendAlpha ? 4.25f : 0.25f)) < 0.02f, std::to_string(host.pixel(64u, 64u).x));
        CHECK(ext.stats().sortedEmitters == 1u - blend && ext.stats().failedEffects == 0u);
    }
    host.clearView();
    // Half opaque: half of each. The same for a ribbon.
    BindRibbon ribbon{0u, 0.4f, 1.0f, 128u};
    ribbon.blend = kBlendAlpha;
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    world.spawn(makeTrail({1.0f, 1.0f, 1.0f, 0.5f}, ribbon), {});
    for (int i = 0; i < 60; ++i) {
        world.tick(kDt);
        host.backdrop = 4.0f;
        CHECK(host.frame(ext, kEye).isOk());
    }
    const f32 middle = host.pixel(60u, 64u).x;
    CHECK_MSG(std::abs(middle - 2.5f) < 0.05f, std::to_string(middle));
    CHECK(ext.stats().ribbonDraws == 1u);
    host.clearView();
}

namespace {

// A texture of 8-bit texels, row by row from the top.
struct TestTexture {
    cv::rhi::TextureHandle handle{};
    TestTexture(u32 width, u32 height, const std::vector<std::array<u8, 4>>& texels) {
        cv::rhi::TextureDesc td{};
        td.extent = {width, height, 1u};
        td.format = cv::rhi::Format::RGBA8_UNORM;
        td.usage = cv::rhi::TextureUsage::Sampled | cv::rhi::TextureUsage::TransferDst;
        td.debugName = "TestTexture";
        cv::rhi::Device& device = Host::get().device();
        handle = device.createTexture(td).takeValue();
        cv::rhi::TextureMipUpload mip{};
        mip.data = {texels.data()->data(), texels.size() * 4u};
        CHECK(device.uploadTextureMips(handle, {&mip, 1}).isOk());
    }
    ~TestTexture() {
        (void)Host::get().device().waitIdle();
        Host::get().device().destroyTexture(handle);
    }
    TestTexture(const TestTexture&) = delete;
    TestTexture& operator=(const TestTexture&) = delete;
};

constexpr std::array<u8, 4> kRed = {255, 0, 0, 255}, kGreen = {0, 255, 0, 255}, kBlue = {0, 0, 255, 255}, kWhite = {255, 255, 255, 255},
                            kHole = {255, 255, 255, 0};

bool isColor(const Vec4& v, const Vec4& expected) {
    return std::abs(v.x - expected.x) < 0.02f && std::abs(v.y - expected.y) < 0.02f && std::abs(v.z - expected.z) < 0.02f;
}

std::string text(const Vec4& v) { return std::to_string(v.x) + " " + std::to_string(v.y) + " " + std::to_string(v.z); }

} // namespace

TEST_CASE("A3: the smoke is drawn back to front, whatever the number and the way of its particles") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    const TestTexture plain(1, 1, {kWhite});
    // On the axis of the view, their colour follows their age, hence their depth. Up to the third size of blocks that
    // one group cannot sort.
    for (const auto& [count, away] : {std::pair{1u, true}, {2u, false}, {60u, true}, {60u, false}, {1500u, true}, {3000u, false}, {5000u, true}}) {
        VfxEmitter e;
        e.name = "Puffs";
        e.target = SimTarget::Gpu;
        e.capacity = count + 100u;
        e.localOffset = {away ? 0.0f : 400.0f, 0.0f, 0.0f};
        const f32 opacity = count > 100u ? 0.02f : 0.2f;
        e.add(SpawnRate{static_cast<f32>(count)}); // one second of them
        e.add(InitCone{{}, {away ? 1.0f : -1.0f, 0.0f, 0.0f}, 0.0f, 400.0f, 400.0f});
        e.add(InitLifetime{1.0f, 1.0f});
        e.add(InitSize{400.0f, 400.0f});
        ColorGradient gradient;
        gradient.keyCount = 2;
        gradient.times[0] = 0.0f;
        gradient.times[1] = 1.0f;
        gradient.colors[0] = {1.0f, 0.0f, 0.5f, opacity};
        gradient.colors[1] = {0.0f, 1.0f, 0.5f, opacity};
        e.add(InitColor{});
        e.add(GradientColorOverLife{gradient});
        BindSprite sprite;
        sprite.blend = kBlendAlpha;
        sprite.materialId = 3u;
        e.add(sprite);
        VfxSystem sys("Puffs");
        sys.addEmitter(e);
        VfxSystem onCpu = sys;
        onCpu.emitters()[0].target = SimTarget::Cpu;
        VfxWorld world, cpu;
        CyveylVfxExtension ext(world, Host::config());
        host.attach(ext);
        ext.setMaterial(3u, {plain.handle, {}});
        world.spawn(sys, {});
        const VfxInstanceHandle reference = cpu.spawn(onCpu, {});
        for (int i = 0; i < 90; ++i) {
            world.tick(kDt);
            cpu.tick(kDt);
            CHECK(host.frame(ext, kEye).isOk());
        }
        const CpuParticleSim& sim = *cpu.cpuSimulator(reference, 0);
        std::vector<std::pair<f32, Vec4>> puffs;
        for (u32 i = 0; i < sim.aliveCount(); ++i) {
            puffs.push_back({sim.position(i).x, {sim.stream(AttributeId::Color, 0)[i], sim.stream(AttributeId::Color, 1)[i],
                                                 sim.stream(AttributeId::Color, 2)[i], sim.stream(AttributeId::Color, 3)[i]}});
        }
        CHECK_MSG(puffs.size() + 3u > count * 9u / 10u && !puffs.empty(), std::to_string(puffs.size()));
        std::sort(puffs.begin(), puffs.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        Vec4 expected{};
        for (const auto& [x, c] : puffs) {
            expected = {expected.x * (1.0f - c.w) + c.x * c.w, expected.y * (1.0f - c.w) + c.y * c.w, expected.z * (1.0f - c.w) + c.z * c.w, 0.0f};
        }
        const Vec4 seen = host.pixel(64u, 64u);
        CHECK_MSG(isColor(seen, expected), std::to_string(count) + (away ? " away: " : " closer: ") + text(seen) + " for " + text(expected));
        CHECK(ext.stats().sortedEmitters == 1u);
        CHECK_MSG(ext.lastError().empty(), ext.lastError());
    }
}

TEST_CASE("A3: the effects cover each other by their distance, not by their age") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    BindSprite smoke;
    smoke.blend = kBlendAlpha;
    const VfxSystem dark = makeSprite(200.0f, {0.0f, 0.0f, 0.0f, 1.0f}, smoke);
    const VfxSystem bright = makeSprite(100.0f, {1.0f, 1.0f, 1.0f, 1.0f}, smoke);
    for (const bool brightFirst : {true, false}) {
        VfxWorld world;
        CyveylVfxExtension ext(world, Host::config());
        host.attach(ext);
        const VfxInstanceHandle first = world.spawn(brightFirst ? bright : dark, {});
        const VfxInstanceHandle second = world.spawn(brightFirst ? dark : bright, {});
        const VfxInstanceHandle b = brightFirst ? first : second;
        const VfxInstanceHandle d = brightFirst ? second : first;
        for (const f64 brightX : {-50.0, 50.0}) {
            CHECK(world.setPosition(b, {brightX, 0.0, 0.0}) && world.setPosition(d, {0.0, 0.0, 0.0}));
            world.tick(kDt);
            CHECK(host.frame(ext, kEye).isOk());
            const f32 seen = host.pixel(64u, 64u).x;
            CHECK_MSG(brightX < 0.0 ? seen > 0.95f : seen < 0.05f, std::to_string(brightX) + ": " + std::to_string(seen));
        }
    }
}

TEST_CASE("A3: a sprite, a ribbon and a mesh show the texture of their material") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    const TestTexture four(2, 2, {kRed, kGreen, kBlue, kHole});
    cv::rhi::SamplerDesc sd{};
    sd.minFilter = sd.magFilter = cv::rhi::FilterMode::Nearest;
    sd.addressU = cv::rhi::SamplerAddressMode::Repeat;
    const cv::rhi::SamplerHandle sharp = host.device().createSampler(sd).takeValue();
    {
        BindSprite sprite;
        sprite.materialId = 7u;
        VfxWorld world;
        CyveylVfxExtension ext(world, Host::config());
        host.attach(ext);
        VfxSystem sys = makeSprite(100.0f, {0.5f, 0.5f, 0.5f, 1.0f}, sprite);
        const VfxInstanceHandle h = world.spawn(sys, {});
        world.tick(kDt);
        const auto draw = [&] { CHECK(host.frame(ext, kEye).isOk()); };
        draw();
        CHECK(host.pixel(50u, 50u).x == 0.0f); // no such material yet: a disc
        CHECK(host.pixel(64u, 64u).x > 0.45f && host.pixel(64u, 64u).y == host.pixel(64u, 64u).x);
        ext.setMaterial(7u, {four.handle, sharp});
        draw();
        CHECK_MSG(isColor(host.pixel(50u, 50u), {0.5f, 0.0f, 0.0f, 0.0f}), text(host.pixel(50u, 50u)));
        CHECK_MSG(isColor(host.pixel(78u, 50u), {0.0f, 0.5f, 0.0f, 0.0f}), text(host.pixel(78u, 50u)));
        CHECK_MSG(isColor(host.pixel(50u, 78u), {0.0f, 0.0f, 0.5f, 0.0f}), text(host.pixel(50u, 78u)));
        CHECK_MSG(isColor(host.pixel(78u, 78u), {}), text(host.pixel(78u, 78u)));
        // Its four texels as the four images of a flipbook: one, then the next.
        BindSprite& live = *world.system(h)->emitters()[0].graph.find<BindSprite>();
        live.flipbookColumns = live.flipbookRows = 2u;
        live.flipbookFps = 10.0f;
        world.tick(kDt);
        draw();
        CHECK_MSG(isColor(host.pixel(50u, 50u), {0.5f, 0.0f, 0.0f, 0.0f}) && isColor(host.pixel(78u, 78u), {0.5f, 0.0f, 0.0f, 0.0f}), text(host.pixel(78u, 78u)));
        for (int i = 0; i < 6; ++i) {
            world.tick(kDt);
        }
        draw();
        CHECK_MSG(isColor(host.pixel(50u, 50u), {0.0f, 0.5f, 0.0f, 0.0f}), text(host.pixel(50u, 50u)));
        ext.removeMaterial(7u);
        draw();
        CHECK(host.pixel(50u, 50u).x == 0.0f && host.pixel(64u, 64u).x > 0.45f);
        ext.setMaterial(7u, {four.handle, {}}); // smooth: no sampler given
        live.flipbookColumns = live.flipbookRows = 1u;
        world.tick(kDt);
        draw();
        const Vec4 between = host.pixel(64u, 48u);
        CHECK_MSG(between.x > 0.1f && between.y > 0.1f, text(between));
        world.destroy(h);
    }
    {
        // Red then green along the trail, blue then nothing on its other side; the texture goes with the particles.
        BindRibbon ribbon{8u, 0.4f, 1.0f / 16.0f, 128u};
        VfxWorld world;
        CyveylVfxExtension ext(world, Host::config());
        host.attach(ext);
        ext.setMaterial(8u, {four.handle, sharp});
        VfxSystem sys = makeTrail({1.0f, 1.0f, 1.0f, 1.0f}, ribbon);
        world.spawn(sys, {});
        for (int i = 0; i < 60; ++i) {
            world.tick(kDt);
            CHECK(host.frame(ext, kEye).isOk());
        }
        // 16 particles, 26.7 cm, 9.85 pixels for the two colours.
        const auto greenStarts = [&host] {
            const std::vector<Vec4> image = host.image();
            const Vec4* row = &image[static_cast<std::size_t>(61u) * kSize];
            const Vec4* other = &image[static_cast<std::size_t>(66u) * kSize];
            const Vec4* side = row[60].z + row[55].z > 0.5f ? other : row; // which one is up depends on the way it goes
            std::vector<u32> out;
            for (u32 x = 45; x < 75; ++x) {
                if (side[x].x > 0.9f && side[x + 1u].y > 0.9f) {
                    out.push_back(x);
                }
            }
            return out;
        };
        const std::vector<u32> before = greenStarts();
        CHECK_MSG(before.size() == 3u, std::to_string(before.size()));
        for (int i = 0; i < 6; ++i) { // 10 cm further, 3.7 pixels
            world.tick(kDt);
            CHECK(host.frame(ext, kEye).isOk());
        }
        const std::vector<u32> after = greenStarts();
        CHECK(!after.empty());
        for (const u32 x : before) {
            CHECK_MSG(x + 4u >= 75u || std::any_of(after.begin(), after.end(), [x](u32 y) { return y == x + 3u || y == x + 4u; }), std::to_string(x));
        }
    }
    host.device().destroySampler(sharp);
}

namespace {

// One mesh particle that goes up slowly, 300 cm away: its axes are those of the world, turned around +Z only.
VfxSystem makeDebris(const Vec4& color, u32 materialId = 99u) {
    VfxEmitter e;
    e.name = "Debris";
    e.target = SimTarget::Gpu;
    e.capacity = 16;
    e.add(SpawnBurst{0.0f, 1u, 0.0f, 1u});
    e.add(InitCone{{}, {0.0f, 0.0f, 1.0f}, 0.0f, 0.01f, 0.01f});
    e.add(InitLifetime{100.0f, 100.0f});
    e.add(InitSize{100.0f, 100.0f});
    e.add(InitColor{color, color});
    BindMesh mesh{5u, 0.01f, 0u, 0u, 0u};
    mesh.materialId = materialId;
    e.add(mesh);
    VfxSystem sys("Debris");
    sys.addEmitter(e);
    return sys;
}

// A box of half sizes `h`, clockwise seen from outside.
struct Box {
    std::vector<Vec3> positions;
    std::vector<cyskalyr::Vec2> uvs;
    std::vector<u32> indices;
    explicit Box(const Vec3& h) {
        for (const Vec3& n : {Vec3{1, 0, 0}, Vec3{-1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, -1, 0}, Vec3{0, 0, 1}, Vec3{0, 0, -1}}) {
            const Vec3 u = std::abs(n.z) > 0.5f ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
            const Vec3 v = cyskalyr::cross(n, u);
            const u32 first = static_cast<u32>(positions.size());
            for (const Vec3& p : {n - u - v, n + u - v, n + u + v, n - u + v}) {
                positions.push_back({p.x * h.x, p.y * h.y, p.z * h.z});
                uvs.push_back({0.25f, 0.25f});
            }
            for (const u32 k : {0u, 1u, 2u, 0u, 2u, 3u}) {
                indices.push_back(first + k);
            }
        }
    }
};

} // namespace

TEST_CASE("A3: a mesh particle is opaque, lit by the sun of the scene, hidden by it and hides the sprites") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    const Box box({20.0f, 20.0f, 20.0f});
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    CHECK(!ext.setMesh(5u, {box.positions, {}, {}, box.indices}).isOk()); // not registered yet
    host.attach(ext);
    const VfxInstanceHandle h = world.spawn(makeDebris({1.0f, 0.5f, 0.25f, 1.0f}), {});
    world.tick(kDt);
    host.openSky = true;
    const auto draw = [&] { CHECK(host.frame(ext, kEye).isOk()); };
    draw();
    CHECK(ext.stats().meshDraws == 0u && host.light() == 0.0f); // no triangles yet
    const std::vector<u32> outside = {0u, 1u, 24u};
    CHECK(!ext.setMesh(5u, {box.positions, {}, {}, outside}).isOk());
    CHECK(!ext.setMesh(5u, {box.positions, {}, {}, std::span(box.indices).first(4)}).isOk());
    CHECK(!ext.setMesh(5u, {box.positions, std::span(box.positions).first(3), {}, box.indices}).isOk());
    CHECK(!ext.setMesh(5u, {}).isOk());
    CHECK(ext.setMesh(5u, {box.positions, {}, {}, box.indices}).isOk());
    cv::scene::GpuScene scene(host.device());
    cv::scene::LightDesc sun{};
    sun.type = cv::scene::LightType::Directional;
    sun.direction = {0.0f, 0.0f, 1.0f};
    sun.color = {1.0f, 1.0f, 1.0f};
    sun.intensity = 200000.0f;
    scene.setLuminanceUnit(100000.0f);
    scene.addLight(sun);
    host.scene = &scene;
    const f32 ambient = Host::config().volumeAmbient;
    // From above at 45 degrees: the top is in the upper half of the view, in full sun, the front one below in the shade.
    const auto top = [&](const Vec3& towardsSun) {
        sun.direction = towardsSun;
        scene.clearLights();
        scene.addLight(sun);
        draw();
        return host.pixel(64u, 64u);
    };
    const Vec4 front = top({-1.0f, 0.0f, 0.0f});
    const f32 lit = 2.0f / cyskalyr::kPi;
    CHECK(ext.stats().meshDraws == 1u && ext.stats().spriteDraws == 0u);
    // The box may be turned around +Z: its face towards the camera gets the sun with some angle.
    CHECK_MSG(front.x > ambient + lit * 0.7f && front.x < ambient + lit * 1.001f, text(front));
    CHECK_MSG(std::abs(front.y - front.x * 0.5f) < 0.01f && std::abs(front.z - front.x * 0.25f) < 0.01f, text(front));
    CHECK_MSG(isColor(top({1.0f, 0.0f, 0.0f}), {ambient, ambient * 0.5f, ambient * 0.25f, 0.0f}), text(host.pixel(64u, 64u)));
    CHECK_MSG(isColor(top({0.0f, 0.0f, 1.0f}), {ambient, ambient * 0.5f, ambient * 0.25f, 0.0f}), text(host.pixel(64u, 64u)));
    const auto coveredBy = [&] {
        u32 n = 0;
        for (const Vec4& p : host.image()) {
            n += p.x > 0.0f ? 1u : 0u;
        }
        return static_cast<f32>(n);
    };
    const f32 side = 40.0f * pixelsPerCm(280.0f);
    CHECK_MSG(coveredBy() > 0.95f * side * side && coveredBy() < 1.6f * side * side, std::to_string(coveredBy()));
    // A wall in front of its right half, then behind it.
    host.wall = 200.0f;
    host.wallColumn = 64u;
    draw();
    CHECK(host.light(64u, 128u) == 0.0f && host.light(0u, 64u) > 1.0f);
    host.wall = 400.0f;
    draw();
    CHECK(host.light(64u, 128u) > 1.0f);
    host.wall = 0.0f;
    // It hides the sprites behind it, not those in front.
    BindSprite sprite;
    sprite.softness = 0.0f;
    const VfxInstanceHandle spark = world.spawn(makeSprite(100.0f, {8.0f, 8.0f, 8.0f, 1.0f}, sprite), {100.0, 0.0, 0.0});
    world.tick(kDt);
    draw();
    CHECK_MSG(isColor(host.pixel(64u, 64u), {ambient, ambient * 0.5f, ambient * 0.25f, 0.0f}), text(host.pixel(64u, 64u)));
    CHECK_MSG(host.pixel(64u, 54u).x > 1.0f, text(host.pixel(64u, 54u)));
    CHECK(world.setPosition(spark, {-100.0, 0.0, 0.0}));
    world.tick(kDt);
    draw();
    CHECK(host.pixel(64u, 64u).x > 7.0f);
    CHECK(world.destroy(spark));
    // Textured, replaced, removed.
    const TestTexture four(2, 2, {kGreen, kRed, kRed, kRed});
    ext.setMaterial(99u, {four.handle, {}});
    CHECK(ext.setMesh(5u, {box.positions, {}, box.uvs, box.indices}).isOk());
    world.tick(kDt);
    draw();
    CHECK_MSG(isColor(host.pixel(64u, 64u), {0.0f, ambient * 0.5f, 0.0f, 0.0f}), text(host.pixel(64u, 64u)));
    ext.removeMesh(5u);
    draw();
    CHECK(ext.stats().meshDraws == 0u && host.light() == 0.0f);
    CHECK(world.destroy(h));
    host.clearView();
}

TEST_CASE("A3: a mesh particle has its up along its way, for the light too") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    // A plate seen from above: the particle goes up, the plate is flat and its top is in full light without a sun.
    const Box plate({40.0f, 40.0f, 1.0f});
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    CHECK(ext.setMesh(5u, {plate.positions, {}, {}, plate.indices}).isOk());
    world.spawn(makeDebris({1.0f, 1.0f, 1.0f, 1.0f}), {0.0, 0.0, -60.0});
    world.tick(kDt);
    host.openSky = true;
    CHECK(host.frame(ext, kEye).isOk());
    const Vec3 sun = cyskalyr::normalizeOr(Host::config().volumeLightDir, Vec3::up());
    const f32 expected = Host::config().volumeAmbient + Host::config().volumeLightColor.x * sun.z / cyskalyr::kPi;
    const f32 seen = host.pixel(64u, 64u + static_cast<u32>(60.0f * pixelsPerCm(300.0f))).x;
    CHECK_MSG(std::abs(seen - expected) < 0.01f, std::to_string(seen) + " for " + std::to_string(expected));
    host.clearView();
}

TEST_CASE("A3: a prepared effect with smoke, a ribbon and a mesh starts without creating anything") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    BindSprite smoke;
    smoke.blend = kBlendAlpha;
    VfxSystem sys("All");
    sys.addEmitter(makeSprite(50.0f, {1.0f, 1.0f, 1.0f, 1.0f}, smoke).emitters()[0]);
    sys.addEmitter(makeTrail({1.0f, 1.0f, 1.0f, 1.0f}, BindRibbon{}).emitters()[0]);
    sys.addEmitter(makeDebris({1.0f, 1.0f, 1.0f, 1.0f}).emitters()[0]);
    const Box box({10.0f, 10.0f, 10.0f});
    VfxWorld world;
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    CHECK(ext.setMesh(5u, {box.positions, {}, {}, box.indices}).isOk());
    CHECK(ext.prepare(sys, 2u).isOk());
    host.openSky = true;
    world.tick(kDt);
    CHECK(host.frame(ext, kEye).isOk()); // the uploads of a frame
    const u32 buffers = ext.stats().createdBuffers;
    const u32 shaders = ext.stats().compiledShaders;
    CHECK(world.spawn(sys, {}).valid() && world.spawn(sys, {50.0, 30.0, 0.0}).valid());
    for (int i = 0; i < 5; ++i) {
        world.tick(kDt);
        CHECK(host.frame(ext, kEye).isOk());
    }
    CHECK_MSG(ext.stats().createdBuffers <= buffers + 3u, std::to_string(buffers) + " then " + std::to_string(ext.stats().createdBuffers)); // the uploads
    CHECK(ext.stats().compiledShaders == shaders);
    CHECK(ext.stats().spriteDraws == 2u && ext.stats().ribbonDraws == 2u && ext.stats().meshDraws == 2u);
    host.clearView();
    // Not asked for: nothing of it is made nor drawn.
    CyveylVfxExtensionConfig none = Host::config();
    none.renderSprites = none.renderRibbons = none.renderMeshes = false;
    VfxWorld quiet;
    CyveylVfxExtension silent(quiet, none);
    host.attach(silent);
    quiet.spawn(sys, {});
    quiet.tick(kDt);
    CHECK(host.frame(silent, kEye).isOk());
    CHECK(silent.stats().simulatedEmitters == 3u && silent.stats().failedEffects == 0u && host.light() == 0.0f);
}

namespace {

// Events of both kinds from particles that live 0.3 to 0.8 s. With `count` of them at once.
VfxSystem makeImpacts(SimTarget target, u32 count, u32 maxPerFrame) {
    VfxEmitter e;
    e.name = "Impacts";
    e.target = target;
    e.capacity = 4096;
    e.add(SpawnBurst{0.0f, count, 0.5f, 2u});
    e.add(InitSphere{{}, 10.0f, 0u, 100.0f, 500.0f});
    e.add(InitLifetime{0.3f, 0.8f});
    e.add(Gravity{});
    e.add(PlaneCollision{{0.0f, 0.0f, 1.0f}, -20.0f, 0.5f, 0.1f});
    e.add(EmitEventOnCollision{100.0f, maxPerFrame});
    e.add(EmitEventOnDeath{maxPerFrame});
    VfxSystem sys("Impacts");
    sys.addEmitter(e);
    return sys;
}

struct Heard {
    u64 instance;
    u32 particle, type, tick;
    auto operator<=>(const Heard&) const = default;
};

std::vector<std::pair<Heard, VfxEvent>> sorted(const std::vector<VfxEvent>& events, u64 instance) {
    std::vector<std::pair<Heard, VfxEvent>> out;
    for (const VfxEvent& e : events) {
        out.push_back({{instance, e.particleId, static_cast<u32>(e.type), e.tick}, e});
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return out;
}

} // namespace

TEST_CASE("A3: the events of a Hybrid emitter reach the game, as those of a CPU one") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    VfxEventRecorder heard, expected;
    VfxWorldConfig config;
    config.autoDestroy = true; // the effect is over before its last events come back
    config.events = &heard;
    VfxWorld world(config);
    config.events = &expected;
    VfxWorld cpu(config);
    CyveylVfxExtension ext(world, Host::config());
    host.attach(ext);
    const WorldPos at{5000000.0, 0.0, 100.0};
    VfxCamera camera;
    camera.position = at + kEye;
    world.setCamera(camera);
    cpu.setCamera(camera);
    const VfxInstanceHandle h = world.spawn(makeImpacts(SimTarget::Hybrid, 40u, 64u), at);
    cpu.spawn(makeImpacts(SimTarget::Cpu, 40u, 64u), at);
    for (int i = 0; i < 120; ++i) {
        // No tick, or several, between two frames, some of them given up.
        for (int k = 0; k < i % 3; ++k) {
            world.tick(kDt);
            cpu.tick(kDt);
        }
        CHECK(host.frame(ext, at + kEye, i % 7 == 5).isOk());
    }
    world.tick(kDt);
    CHECK(cpu.isFinished(h) && std::as_const(world).system(h) == nullptr);
    const auto a = sorted(expected.events(), h.value);
    const auto b = sorted(heard.events(), h.value);
    CHECK_MSG(a.size() > 100u && a.size() == b.size(), std::to_string(b.size()) + " of " + std::to_string(a.size()));
    f64 farthest = 0.0;
    f32 speed = 0.0f;
    bool same = a.size() == b.size();
    for (std::size_t i = 0; same && i < a.size(); ++i) {
        same = a[i].first == b[i].first && b[i].second.instance == h.value && b[i].second.system == makeSystemId("Impacts") && b[i].second.emitterIndex == 0u;
        farthest = std::max(farthest, cyskalyr::distance(a[i].second.worldPosition, b[i].second.worldPosition));
        speed = std::max(speed, std::abs(a[i].second.impactSpeed - b[i].second.impactSpeed));
    }
    CHECK(same);
    CHECK_MSG(farthest < 0.1 && speed < 0.5f, std::to_string(farthest) + " cm, " + std::to_string(speed) + " cm/s");
    CHECK(ext.stats().droppedEvents == 0u && world.stats().droppedEvents == 0u);
    CHECK_MSG(ext.lastError().empty(), ext.lastError());
}

TEST_CASE("A3: too many events are held to the strongest impacts, a Gpu emitter gives none") {
    Host& host = Host::get();
    if (!host.ready()) {
        return;
    }
    for (const SimTarget target : {SimTarget::Hybrid, SimTarget::Gpu}) {
        VfxEventRecorder heard, all;
        VfxWorldConfig config;
        config.events = &heard;
        VfxWorld world(config);
        config.events = &all;
        VfxWorld cpu(config);
        CyveylVfxExtensionConfig cfg = Host::config();
        cfg.maxEventsPerStep = 8u;
        CyveylVfxExtension ext(world, cfg);
        host.attach(ext);
        world.spawn(makeImpacts(target, 1500u, 4096u), {});
        cpu.spawn(makeImpacts(SimTarget::Cpu, 1500u, 4096u), {});
        u32 mostAtOnce = 0;
        for (int i = 0; i < 70; ++i) {
            world.tick(kDt);
            cpu.tick(kDt);
            CHECK(host.frame(ext, kEye).isOk());
            mostAtOnce = std::max(mostAtOnce, ext.stats().readEvents);
        }
        if (target == SimTarget::Gpu) {
            CHECK(heard.events().empty() && mostAtOnce == 0u);
            continue;
        }
        CHECK(mostAtOnce == 8u && ext.stats().droppedEvents > 100u);
        // Of the step that had the most, the 8 first by strength.
        std::map<u32, std::vector<f32>> strengths, kept;
        for (const VfxEvent& e : all.events()) {
            strengths[e.tick].push_back(e.impactSpeed);
        }
        for (const VfxEvent& e : heard.events()) {
            kept[e.tick].push_back(e.impactSpeed);
        }
        CHECK(kept.size() > 10u);
        for (auto& [tick, k] : kept) {
            std::vector<f32>& s = strengths[tick];
            std::sort(s.begin(), s.end(), std::greater<>{});
            std::sort(k.begin(), k.end(), std::greater<>{});
            CHECK(k.size() == std::min<std::size_t>(s.size(), 8u));
            CHECK_MSG(!k.empty() && std::abs(k.back() - s[k.size() - 1u]) < 1.0f, std::to_string(tick));
        }
    }
}

TEST_CASE("zero Vulkan validation errors over the whole suite") { Host::get().shutdown(); }

CYN_TEST_MAIN("cynebyr_cyveyl_effects")
