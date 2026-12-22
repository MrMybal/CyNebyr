#include "../core/Trace.h"
#include "cynebyr/vulkan/GpuSimulation.h"
#include "../core/Prelude.h"

#include <cysokl/hash/Hash.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>

namespace cynebyr::vkr {
namespace {

std::string readText(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::string hexName(u64 v) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
    return buf;
}

// Digest of the shader library the generated sources include (every .slang file and the shared C++/Slang
// headers under the include directories): a cached SPIR-V is reused only when neither its own source nor
// the library changed. Computed once per process.
u64 libraryDigest(const std::vector<std::filesystem::path>& includeDirs) {
    static const u64 digest = [&] {
        std::vector<std::filesystem::path> files;
        std::error_code ec;
        for (const std::filesystem::path& dir : includeDirs) {
            for (auto it = std::filesystem::recursive_directory_iterator(dir, ec);
                 !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
                const std::filesystem::path& p = it->path();
                const bool shared = p.extension() == ".h" && p.parent_path().filename() == "shared";
                if (it->is_regular_file(ec) && (p.extension() == ".slang" || shared)) {
                    files.push_back(p);
                }
            }
        }
        std::sort(files.begin(), files.end());
        u64 h = cysokl::kFnv1a64Offset;
        for (const std::filesystem::path& p : files) {
            const std::string text = p.generic_string() + "\n" + readText(p);
            h = cysokl::fnv1a64(text.data(), text.size(), h);
        }
        return h;
    }();
    return digest;
}

// Compiles `entries` of `source` into `cacheDir/<stem>.<entry>.spv` concurrently (skips up-to-date).
Status compileEntries(const std::string& stem, const std::string& source, const std::vector<std::string>& entries,
                      const std::vector<std::string>& capabilities, const SlangToolchain& tc,
                      std::vector<std::filesystem::path>& outputs) {
    std::error_code ec;
    std::filesystem::create_directories(tc.cacheDir, ec);
    const std::filesystem::path src = tc.cacheDir / (stem + ".slang");
    const std::string keyed = "// shader library " + hexName(libraryDigest(tc.includeDirs)) + "\n" + source;
    const bool sameSource = std::filesystem::exists(src, ec) && readText(src) == keyed;
    if (!sameSource) {
        std::ofstream f(src, std::ios::binary | std::ios::trunc);
        f << keyed;
    }
    outputs.clear();
    struct Job {
        SlangcInvocation inv;
        Status status;
        bool skip = false;
    };
    std::vector<Job> jobs(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        Job& j = jobs[i];
        j.inv.slangc = tc.slangc;
        j.inv.source = src;
        j.inv.entryPoint = entries[i];
        j.inv.stage = ShaderStage::Compute;
        j.inv.output = tc.cacheDir / (stem + "." + entries[i] + ".spv");
        j.inv.includeDirs = tc.includeDirs;
        j.inv.capabilities = capabilities;
        j.skip = sameSource && std::filesystem::exists(j.inv.output, ec);
        outputs.push_back(j.inv.output);
    }
    std::vector<std::thread> threads;
    for (Job& j : jobs) {
        if (!j.skip) {
            threads.emplace_back([&j] { j.status = compileWithSlangc(j.inv); });
        }
    }
    for (std::thread& t : threads) {
        t.join();
    }
    for (const Job& j : jobs) {
        if (!j.status) {
            return j.status;
        }
    }
    return Status::ok();
}

} // namespace

Status compileComputeEntryPoints(const GeneratedEmitterShader& shader, const SlangToolchain& toolchain,
                                 std::vector<std::filesystem::path>& spirvPerEntry) {
    std::vector<std::string> entries;
    for (const ShaderEntryPoint& e : shader.entryPoints) {
        if (e.stage == ShaderStage::Compute) {
            entries.push_back(e.name);
        }
    }
    return compileEntries(shader.emitterName + "_" + hexName(shader.topologyHash), shader.source, entries,
                          shader.capabilities, toolchain, spirvPerEntry);
}

// ---------------------------------------------------------------------------------------------
Status GpuEmitterSimulation::initialize(VulkanRunner& runner, const VfxEmitter& emitter, const VfxSystem* system,
                                        i32 emitterIndex, const SlangToolchain& toolchain,
                                        const GpuEmitterSimulation* parent, BufferId fluidVelocity) {
    CYN_TRACE_SCOPE("CyNebyr.GpuEmitterSimulation.initialize");
    runner_ = &runner;
    emitter_ = &emitter;
    system_ = system;
    capacity_ = emitter.capacity;
    parity_ = 0;
    // Headless simulation variant: same simulation kernels, no render entry points (those need
    // Cyveyl's depth / G-buffer images and are validated by slangc in SlangCodegenRegression).
    SlangCodegenOptions options;
    options.emitRenderEntryPoints = false;
    Status s = SlangCodegen(options).generate(emitter, system, emitterIndex, shader_);
    if (!s) {
        return s;
    }
    for (const ShaderBinding& b : shader_.bindings) {
        if (b.kind == ShaderBindingKind::SampledImage || b.kind == ShaderBindingKind::StorageImage ||
            b.kind == ShaderBindingKind::AccelerationStructure) {
            return Status::error(StatusCode::Unsupported,
                                 "headless runner: image / acceleration-structure bindings are provided by Cyveyl (" +
                                     b.name + ")");
        }
    }
    if (shader_.hasBinding(gpu::CYN_BINDING_EVENTS_IN) && parent == nullptr) {
        return Status::error(StatusCode::InvalidArgument, "SpawnFromEvents emitter needs its GPU parent simulation");
    }

    std::vector<std::filesystem::path> spirv;
    s = compileComputeEntryPoints(shader_, toolchain, spirv);
    if (!s) {
        return s;
    }

    // ---- buffers ----
    const u32 padded = AttributeLayout::paddedCapacity(capacity_);
    frame_ = runner.createBuffer(sizeof(gpu::GpuFrameConstants), BufferKind::Uniform, "cyn.frame");
    attributes_ = runner.createBuffer(static_cast<u64>(shader_.layout.streamCount()) * padded * 4u, BufferKind::Storage,
                                      "cyn.attributes");
    counters_ = runner.createBuffer(gpu::CYN_COUNTER_COUNT * 4u, BufferKind::Storage, "cyn.counters");
    alive_[0] = runner.createBuffer(static_cast<u64>(capacity_) * 4u, BufferKind::Storage, "cyn.aliveA");
    alive_[1] = runner.createBuffer(static_cast<u64>(capacity_) * 4u, BufferKind::Storage, "cyn.aliveB");
    dead_ = runner.createBuffer(static_cast<u64>(capacity_) * 4u, BufferKind::Storage, "cyn.dead");
    params_ = runner.createBuffer(static_cast<u64>(shader_.params.slotCount) * 16u, BufferKind::Storage, "cyn.params");
    aux_ = runner.createBuffer(static_cast<u64>(shader_.params.auxCount == 0 ? 1u : shader_.params.auxCount) * 16u,
                               BufferKind::Storage, "cyn.aux");
    indirect_ = runner.createBuffer(sizeof(gpu::GpuIndirectArgs), BufferKind::Storage, "cyn.indirect");
    events_ = runner.createBuffer(static_cast<u64>(shader_.eventCapacity == 0 ? 1u : shader_.eventCapacity) *
                                      sizeof(gpu::GpuVfxEvent),
                                  BufferKind::Storage, "cyn.events");
    maxLights_ = 1;
    if (const BindLight* bl = emitter.graph.find<BindLight>()) {
        maxLights_ = bl->maxLights == 0 ? 1u : bl->maxLights;
    }
    lights_ = runner.createBuffer(static_cast<u64>(maxLights_) * sizeof(gpu::GpuLightParticle), BufferKind::Storage,
                                  "cyn.lights");
    const BufferId dummyUniform = runner.createBuffer(sizeof(gpu::GpuRenderConstants), BufferKind::Uniform, "cyn.render");
    const BufferId dummyStorage = runner.createBuffer(256, BufferKind::Storage, "cyn.dummy");
    const BufferId fluid = fluidVelocity.valid() ? fluidVelocity : dummyStorage;
    if (!frame_.valid() || !attributes_.valid() || !counters_.valid() || !alive_[0].valid() || !alive_[1].valid() ||
        !dead_.valid() || !params_.valid() || !indirect_.valid() || !events_.valid()) {
        return Status::error(StatusCode::OutOfMemory, "GPU buffer allocation failed");
    }

    // Freelist = every slot, counters: DEAD = capacity.
    std::vector<u32> deadList(capacity_);
    for (u32 i = 0; i < capacity_; ++i) {
        deadList[i] = capacity_ - 1u - i;
    }
    s = runner.upload(dead_, deadList.data(), deadList.size() * 4u);
    if (!s) {
        return s;
    }
    std::array<u32, gpu::CYN_COUNTER_COUNT> counters{};
    counters[gpu::CYN_COUNTER_DEAD] = capacity_;
    s = runner.upload(counters_, counters.data(), sizeof(counters));
    if (!s) {
        return s;
    }
    s = updateParams();
    if (!s) {
        return s;
    }

    // ---- layout, pipelines, binding sets (A: aliveIn = 0, B: aliveIn = 1) ----
    std::vector<LayoutBinding> lb;
    for (const ShaderBinding& b : shader_.bindings) {
        lb.push_back({b.binding, b.kind == ShaderBindingKind::UniformBuffer});
    }
    layout_ = runner.createLayout(lb);
    if (!layout_.valid()) {
        return Status::error(StatusCode::GpuError, "descriptor layout creation failed");
    }
    u32 computeIndex = 0;
    for (const ShaderEntryPoint& e : shader_.entryPoints) {
        if (e.stage != ShaderStage::Compute) {
            continue;
        }
        PipelineId* target = nullptr;
        if (e.name == "csBeginFrame") target = &beginFrame_;
        else if (e.name == "csUpdate") target = &update_;
        else if (e.name == "csPrepareSpawn") target = &prepareSpawn_;
        else if (e.name == "csSpawn") target = &spawn_;
        else if (e.name == "csEndFrame") target = &endFrame_;
        else if (e.name == "csExportLights") target = &exportLights_;
        if (target != nullptr) {
            s = runner.createComputePipeline(layout_, spirv[computeIndex], e.name, *target);
            if (!s) {
                return s;
            }
        }
        ++computeIndex;
    }
    for (u32 p = 0; p < 2; ++p) {
        std::vector<BufferBinding> bb;
        for (const ShaderBinding& b : shader_.bindings) {
            BufferId id = dummyStorage;
            switch (b.binding) {
            case gpu::CYN_BINDING_FRAME: id = frame_; break;
            case gpu::CYN_BINDING_ATTRIBUTES: id = attributes_; break;
            case gpu::CYN_BINDING_COUNTERS: id = counters_; break;
            case gpu::CYN_BINDING_ALIVE_IN: id = alive_[p]; break;
            case gpu::CYN_BINDING_ALIVE_OUT: id = alive_[1 - p]; break;
            case gpu::CYN_BINDING_DEAD_LIST: id = dead_; break;
            case gpu::CYN_BINDING_PARAMS: id = params_; break;
            case gpu::CYN_BINDING_AUX: id = aux_; break;
            case gpu::CYN_BINDING_EVENTS_OUT: id = events_; break;
            case gpu::CYN_BINDING_EVENTS_IN: id = parent != nullptr ? parent->eventsBuffer() : dummyStorage; break;
            case gpu::CYN_BINDING_EVENTS_IN_COUNT: id = parent != nullptr ? parent->countersBuffer() : dummyStorage; break;
            case gpu::CYN_BINDING_INDIRECT: id = indirect_; break;
            case gpu::CYN_BINDING_FLUID_VELOCITY: id = fluid; break;
            case gpu::CYN_BINDING_LIGHTS_OUT: id = lights_; break;
            case gpu::CYN_BINDING_RENDER: id = dummyUniform; break;
            default: id = dummyStorage; break;
            }
            bb.push_back({b.binding, id});
        }
        sets_[p] = runner.createBindingSet(layout_, bb);
        if (!sets_[p].valid()) {
            return Status::error(StatusCode::GpuError, "descriptor set allocation failed");
        }
    }
    return Status::ok();
}

Status GpuEmitterSimulation::updateParams() {
    CYN_TRACE_SCOPE("CyNebyr.GpuEmitterSimulation.updateParams");
    std::vector<gpu::float4> params;
    std::vector<gpu::float4> aux;
    packParams(*emitter_, shader_.params, system_, params, aux);
    Status s = runner_->upload(params_, params.data(), params.size() * sizeof(gpu::float4));
    if (!s) {
        return s;
    }
    return runner_->upload(aux_, aux.data(), aux.size() * sizeof(gpu::float4));
}

void GpuEmitterSimulation::recordFrame(const gpu::GpuFrameConstants& constants) {
    CYN_TRACE_SCOPE("CyNebyr.GpuEmitterSimulation.recordFrame");
    std::memcpy(runner_->mapped(frame_), &constants, sizeof(constants));
    const BindingSetId set = sets_[parity_];
    constexpr u64 kDispatchOffset = gpu::CYN_INDIRECT_DISPATCH_OFFSET_UINTS * 4u;
    runner_->dispatch(beginFrame_, set, 1);
    runner_->barrier();
    runner_->dispatchIndirect(update_, set, indirect_, kDispatchOffset);
    runner_->barrier();
    runner_->dispatch(prepareSpawn_, set, 1);
    runner_->barrier();
    runner_->dispatchIndirect(spawn_, set, indirect_, kDispatchOffset);
    runner_->barrier();
    runner_->dispatch(endFrame_, set, 1);
    runner_->barrier();
    if (exportLights_.valid()) {
        runner_->dispatchIndirect(exportLights_, set, indirect_, kDispatchOffset);
        runner_->barrier();
    }
    parity_ ^= 1u;
}

Status GpuEmitterSimulation::readCounters(std::array<u32, gpu::CYN_COUNTER_COUNT>& out) {
    return runner_->download(counters_, out.data(), sizeof(u32) * out.size());
}

Status GpuEmitterSimulation::readParticles(std::vector<GpuParticleSample>& out) {
    CYN_TRACE_SCOPE("CyNebyr.GpuEmitterSimulation.readParticles");
    std::array<u32, gpu::CYN_COUNTER_COUNT> counters{};
    Status s = readCounters(counters);
    if (!s) {
        return s;
    }
    const u32 alive = counters[gpu::CYN_COUNTER_ALIVE_OUT];
    out.clear();
    if (alive == 0) {
        return Status::ok();
    }
    std::vector<u32> slots(alive);
    s = runner_->download(alive_[parity_], slots.data(), alive * 4u);
    if (!s) {
        return s;
    }
    const AttributeLayout& L = shader_.layout;
    const u32 padded = AttributeLayout::paddedCapacity(capacity_);
    std::vector<f32> attr(static_cast<std::size_t>(L.streamCount()) * padded);
    s = runner_->download(attributes_, attr.data(), attr.size() * 4u);
    if (!s) {
        return s;
    }
    auto at = [&](AttributeId id, u32 c, u32 slot) { return attr[static_cast<std::size_t>(L.stream(id) + c) * padded + slot]; };
    out.reserve(alive);
    for (const u32 slot : slots) {
        GpuParticleSample p;
        p.id = std::bit_cast<u32>(at(AttributeId::ParticleId, 0, slot));
        p.position = {at(AttributeId::Position, 0, slot), at(AttributeId::Position, 1, slot), at(AttributeId::Position, 2, slot)};
        p.velocity = {at(AttributeId::Velocity, 0, slot), at(AttributeId::Velocity, 1, slot), at(AttributeId::Velocity, 2, slot)};
        p.age = at(AttributeId::Age, 0, slot);
        p.lifetime = at(AttributeId::Lifetime, 0, slot);
        out.push_back(p);
    }
    return Status::ok();
}

Status GpuEmitterSimulation::readEvents(std::vector<gpu::GpuVfxEvent>& out) {
    CYN_TRACE_SCOPE("CyNebyr.GpuEmitterSimulation.readEvents");
    std::array<u32, gpu::CYN_COUNTER_COUNT> counters{};
    Status s = readCounters(counters);
    if (!s) {
        return s;
    }
    const u32 n = std::min(counters[gpu::CYN_COUNTER_EVENTS], shader_.eventCapacity);
    out.resize(n);
    return n == 0 ? Status::ok() : runner_->download(events_, out.data(), n * sizeof(gpu::GpuVfxEvent));
}

Status GpuEmitterSimulation::readLights(std::vector<gpu::GpuLightParticle>& out) {
    std::array<u32, gpu::CYN_COUNTER_COUNT> counters{};
    Status s = readCounters(counters);
    if (!s) {
        return s;
    }
    const u32 n = std::min(counters[gpu::CYN_COUNTER_LIGHTS], maxLights_);
    out.resize(n);
    return n == 0 ? Status::ok() : runner_->download(lights_, out.data(), n * sizeof(gpu::GpuLightParticle));
}

// ---------------------------------------------------------------------------------------------
Status GpuFluidSimulation::initialize(VulkanRunner& runner, const FluidGridDesc& desc, const SlangToolchain& toolchain) {
    CYN_TRACE_SCOPE("CyNebyr.GpuFluidSimulation.initialize");
    if (!desc.validGrid()) {
        return Status::error(StatusCode::InvalidArgument, "invalid fluid grid dimensions");
    }
    runner_ = &runner;
    desc_ = desc;
    cells_ = desc.cellCount();
    const std::vector<std::string> entries = {"csFluidInject",     "csFluidAdvectVelocity", "csFluidAdvectScalars",
                                              "csFluidCombustion", "csFluidCurl",           "csFluidVorticity",
                                              "csFluidDivergence", "csFluidJacobiEven",     "csFluidJacobiOdd",
                                              "csFluidProject"};
    std::vector<std::filesystem::path> spirv;
    const std::string source = "#include \"cynebyr/FluidGrid2D3D.slang\"\n";
    Status s = compileEntries("FluidGrid2D3D", source, entries, {}, toolchain, spirv);
    if (!s) {
        return s;
    }
    descBuffer_ = runner.createBuffer(sizeof(gpu::GpuFluidGridDesc), BufferKind::Uniform, "fluid.desc");
    velocity_ = runner.createBuffer(static_cast<u64>(cells_) * 16u, BufferKind::Storage, "fluid.velocity");
    velocityTmp_ = runner.createBuffer(static_cast<u64>(cells_) * 16u, BufferKind::Storage, "fluid.velocityTmp");
    scalars_ = runner.createBuffer(static_cast<u64>(cells_) * 16u, BufferKind::Storage, "fluid.scalars");
    scalarsTmp_ = runner.createBuffer(static_cast<u64>(cells_) * 16u, BufferKind::Storage, "fluid.scalarsTmp");
    pressure_ = runner.createBuffer(static_cast<u64>(cells_) * 4u, BufferKind::Storage, "fluid.pressure");
    pressureTmp_ = runner.createBuffer(static_cast<u64>(cells_) * 4u, BufferKind::Storage, "fluid.pressureTmp");
    aux_ = runner.createBuffer(static_cast<u64>(cells_) * 16u, BufferKind::Storage, "fluid.aux");
    std::vector<gpu::GpuFluidSource> sources;
    packFluidSources(desc, sources);
    sources_ = runner.createBuffer(sources.size() * sizeof(gpu::GpuFluidSource), BufferKind::Storage, "fluid.sources");
    s = runner.upload(sources_, sources.data(), sources.size() * sizeof(gpu::GpuFluidSource));
    if (!s) {
        return s;
    }
    // Initial scalars: ambient temperature (same as CpuFluidSim::reset).
    std::vector<Vec4> init(cells_, Vec4{0.0f, desc.ambientTemperature, 0.0f, 0.0f});
    s = runner.upload(scalars_, init.data(), init.size() * sizeof(Vec4));
    if (!s) {
        return s;
    }
    layout_ = runner.createLayout({{0, true}, {1, false}, {2, false}, {3, false}, {4, false}, {5, false}, {6, false},
                                   {7, false}, {8, false}});
    PipelineId* targets[] = {&inject_,    &advectVelocity_, &advectScalars_, &combustion_, &curl_,
                             &vorticity_, &divergence_,     &jacobiEven_,    &jacobiOdd_,  &project_};
    for (std::size_t i = 0; i < entries.size(); ++i) {
        s = runner.createComputePipeline(layout_, spirv[i], entries[i], *targets[i]);
        if (!s) {
            return s;
        }
    }
    set_ = runner.createBindingSet(layout_, {{0, descBuffer_}, {1, velocity_}, {2, velocityTmp_}, {3, scalars_},
                                             {4, scalarsTmp_}, {5, pressure_}, {6, pressureTmp_}, {7, aux_},
                                             {8, sources_}});
    return set_.valid() ? Status::ok() : Status::error(StatusCode::GpuError, "fluid descriptor set");
}

void GpuFluidSimulation::recordStep(f32 dt, f32 time) {
    CYN_TRACE_SCOPE("CyNebyr.GpuFluidSimulation.recordStep");
    const gpu::GpuFluidGridDesc d = packFluidGridDesc(desc_, dt, time);
    std::memcpy(runner_->mapped(descBuffer_), &d, sizeof(d));
    const u32 groups = (cells_ + 63u) / 64u;
    auto run = [&](PipelineId p) {
        runner_->dispatch(p, set_, groups);
        runner_->barrier();
    };
    run(inject_);
    run(advectVelocity_);
    run(advectScalars_);
    run(combustion_);
    run(curl_);
    run(vorticity_);
    run(divergence_);
    for (u32 i = 0; i < d.solver.x; i += 2) {
        run(jacobiEven_);
        run(jacobiOdd_);
    }
    run(project_);
}

Status GpuFluidSimulation::readVelocity(std::vector<Vec4>& out) {
    out.resize(cells_);
    return runner_->download(velocity_, out.data(), out.size() * sizeof(Vec4));
}

Status GpuFluidSimulation::readScalars(std::vector<Vec4>& out) {
    out.resize(cells_);
    return runner_->download(scalars_, out.data(), out.size() * sizeof(Vec4));
}

} // namespace cynebyr::vkr
