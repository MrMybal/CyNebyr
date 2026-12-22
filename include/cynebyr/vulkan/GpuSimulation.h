#pragma once

// GPU execution of CyNebyr graphs on the headless VulkanRunner:
//   * GpuEmitterSimulation : compiles the SlangCodegen output with slangc and runs the
//     csBeginFrame / csUpdate / csPrepareSpawn / csSpawn / csEndFrame sequence (+ light export)
//     with the frame constants produced by VfxWorld (same timeline as the CPU path);
//   * GpuFluidSimulation   : runs FluidGrid2D3D.slang for a FluidGridDesc.
// Used by GpuParityRegression and Measurements; Cyveyl integration lives in CyveylExtension.

#include "cynebyr/compiler/SlangCodegen.h"
#include "cynebyr/fluid/CpuFluidSim.h"
#include "cynebyr/shared/GpuEmitterDesc.h"
#include "cynebyr/vulkan/VulkanRunner.h"

#include <array>
#include <filesystem>
#include <vector>

namespace cynebyr::vkr {

struct SlangToolchain {
    std::filesystem::path slangc;
    std::vector<std::filesystem::path> includeDirs; // CyNebyr_SHADERS_DIR + include/ (shared headers)
    std::filesystem::path cacheDir;                 // SPIR-V output directory
};

// Compiles every compute entry point of a generated shader (concurrently). Cached by topology hash.
[[nodiscard]] Status compileComputeEntryPoints(const GeneratedEmitterShader& shader, const SlangToolchain& toolchain,
                                               std::vector<std::filesystem::path>& spirvPerEntry);

struct GpuParticleSample {
    cysokl::u32 id = 0;
    cyskalyr::Vec3 position{};
    cyskalyr::Vec3 velocity{};
    cysokl::f32 age = 0.0f;
    cysokl::f32 lifetime = 0.0f;
};

class GpuEmitterSimulation {
public:
    // `parent` (optional) provides the GPU->GPU event buffers for SpawnFromEvents.
    // `fluidVelocity` (optional) is the coupled grid velocity buffer (SampleFluidVelocity).
    [[nodiscard]] Status initialize(VulkanRunner& runner, const VfxEmitter& emitter, const VfxSystem* system,
                                    cysokl::i32 emitterIndex, const SlangToolchain& toolchain,
                                    const GpuEmitterSimulation* parent = nullptr, BufferId fluidVelocity = {});
    // Re-packs and uploads module values (hot reload, no recompilation).
    [[nodiscard]] Status updateParams();
    // Records one simulation frame into the runner's open command buffer.
    void recordFrame(const gpu::GpuFrameConstants& constants);

    [[nodiscard]] Status readCounters(std::array<cysokl::u32, gpu::CYN_COUNTER_COUNT>& out);
    [[nodiscard]] Status readParticles(std::vector<GpuParticleSample>& out);
    [[nodiscard]] Status readEvents(std::vector<gpu::GpuVfxEvent>& out); // events of the last frame
    [[nodiscard]] Status readLights(std::vector<gpu::GpuLightParticle>& out);

    [[nodiscard]] const GeneratedEmitterShader& shader() const noexcept { return shader_; }
    [[nodiscard]] BufferId eventsBuffer() const noexcept { return events_; }
    [[nodiscard]] BufferId countersBuffer() const noexcept { return counters_; }
    [[nodiscard]] cysokl::u32 eventCapacity() const noexcept { return shader_.eventCapacity; }
    [[nodiscard]] cysokl::u32 capacity() const noexcept { return capacity_; }

private:
    VulkanRunner* runner_ = nullptr;
    const VfxEmitter* emitter_ = nullptr;
    const VfxSystem* system_ = nullptr;
    GeneratedEmitterShader shader_{};
    cysokl::u32 capacity_ = 0;
    cysokl::u32 parity_ = 0;
    LayoutId layout_{};
    PipelineId beginFrame_{};
    PipelineId update_{};
    PipelineId prepareSpawn_{};
    PipelineId spawn_{};
    PipelineId endFrame_{};
    PipelineId exportLights_{};
    BindingSetId sets_[2]{};
    BufferId frame_{};
    BufferId attributes_{};
    BufferId counters_{};
    BufferId alive_[2]{};
    BufferId dead_{};
    BufferId params_{};
    BufferId aux_{};
    BufferId indirect_{};
    BufferId events_{};
    BufferId lights_{};
    cysokl::u32 maxLights_ = 0;
    cysokl::u32 parentEventCapacity_ = 0;
};

class GpuFluidSimulation {
public:
    [[nodiscard]] Status initialize(VulkanRunner& runner, const FluidGridDesc& desc, const SlangToolchain& toolchain);
    // Records one solver step (writes the uniform block: one step per submission).
    void recordStep(cysokl::f32 dt, cysokl::f32 time, const cyskalyr::Quat& rotation = {}); // as CpuFluidSim::setRotation()
    [[nodiscard]] Status readVelocity(std::vector<cyskalyr::Vec4>& out);
    [[nodiscard]] Status readScalars(std::vector<cyskalyr::Vec4>& out);
    [[nodiscard]] BufferId velocityBuffer() const noexcept { return velocity_; }
    [[nodiscard]] BufferId scalarsBuffer() const noexcept { return scalars_; }
    [[nodiscard]] cysokl::u32 cellCount() const noexcept { return cells_; }

private:
    VulkanRunner* runner_ = nullptr;
    FluidGridDesc desc_{};
    cysokl::u32 cells_ = 0;
    LayoutId layout_{};
    BindingSetId set_{};
    PipelineId inject_{};
    PipelineId advectVelocity_{};
    PipelineId advectScalars_{};
    PipelineId combustion_{};
    PipelineId curl_{};
    PipelineId vorticity_{};
    PipelineId divergence_{};
    PipelineId jacobiEven_{};
    PipelineId jacobiOdd_{};
    PipelineId project_{};
    BufferId descBuffer_{};
    BufferId velocity_{};
    BufferId velocityTmp_{};
    BufferId scalars_{};
    BufferId scalarsTmp_{};
    BufferId pressure_{};
    BufferId pressureTmp_{};
    BufferId aux_{};
    BufferId sources_{};
};

} // namespace cynebyr::vkr
