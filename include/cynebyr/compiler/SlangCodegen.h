#pragma once

// Graph -> Slang compiler. For each emitter, SlangCodegen emits ONE specialised compute shader
// source (+ optional render entry points) that #includes the CyNebyr::GpuShaders library and
// inlines exactly the modules of that emitter, in stage order, on the minimal SoA layout:
// no interpreter, no per-module dynamic branching on the GPU.
//
// Module *values* live in a parameter buffer (gParams, packed by packParams()) so editing a
// value or a curve key value is a buffer update (hot reload, no recompile). Changing the
// topology (module list, curve key counts, renderers) changes topologyHash -> regenerate and
// recompile (slangc CLI here, or libslang in-process inside Cyveyl).

#include "cynebyr/compiler/GraphValidator.h"
#include "cynebyr/core/Status.h"
#include "cynebyr/graph/VfxSystem.h"
#include "cynebyr/shared/GpuCommon.h"
#include "cynebyr/shared/GpuEmitterDesc.h"
#include "cynebyr/shared/GpuFluidDesc.h"

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace cynebyr {

enum class ParamKind : cysokl::u8 {
    Float = 0,
    Uint = 1,          // bit-cast into .x (exact for every 32-bit value)
    Vec3 = 2,
    Vec4 = 3,
    Curve = 4,         // 4 slots: times[0..7], values[0..7]
    Gradient = 5,      // 10 slots: times[0..7], colours[0..7]
    MeshTriangles = 6, // 1 slot: x = aux offset, y = triangle count (bit-cast); aux = 3 float4 / triangle
    VectorField = 7,   // 3 slots: (aux offset, nx, ny, nz) bit-cast, bounds min, bounds max
    FluidGrid = 8,     // 2 slots (virtual, SampleFluidVelocity): dims (bit-cast), origin.xyz + 1 / cell size
};

struct ParamSlot {
    cysokl::u32 moduleIndex = 0;
    std::string field;
    ParamKind kind = ParamKind::Float;
    cysokl::u32 slot = 0;      // first float4 slot in gParams
    cysokl::u32 slotCount = 1;
    cysokl::u32 auxOffset = 0; // first float4 in gAux (mesh / vector field)
    cysokl::u32 auxCount = 0;
    cysokl::u32 most = 0xFFFFFFFFu; // a size of a buffer as it was when the layout was made: more is not sent
};

struct ParamLayout {
    std::vector<ParamSlot> slots;
    cysokl::u32 slotCount = 0;
    cysokl::u32 auxCount = 0;
    std::array<cysokl::u32, 3> fluidDims{}; // cells of the grid read by SampleFluidVelocity; 0: as the system says
    [[nodiscard]] const ParamSlot* find(cysokl::u32 moduleIndex, std::string_view field) const noexcept;
};

// Deterministic parameter layout of an emitter (shared by codegen and packing).
[[nodiscard]] ParamLayout buildParamLayout(const VfxEmitter& emitter);
// Packs the current module values (hot reload). `system` resolves fluid grids (may be null).
void packParams(const VfxEmitter& emitter, const ParamLayout& layout, const VfxSystem* system,
                std::vector<gpu::float4>& params, std::vector<gpu::float4>& aux);
// Without the large arrays (meshes, vector fields), for a caller that knows they did not change.
void packParams(const VfxEmitter& emitter, const ParamLayout& layout, const VfxSystem* system,
                std::vector<gpu::float4>& params);
// Hash of everything baked into the generated source (module sequence, curve key counts,
// attribute layout, renderers, options). Equal hash -> the compiled pipelines can be reused.
[[nodiscard]] cysokl::u64 computeTopologyHash(const VfxEmitter& emitter);

enum class ShaderBindingKind : cysokl::u8 {
    UniformBuffer = 0,
    StorageBuffer = 1,
    ReadOnlyStorageBuffer = 2,
    SampledImage = 3,
    StorageImage = 4,
    AccelerationStructure = 5,
};

struct ShaderBinding {
    cysokl::u32 binding = 0;
    std::string name;
    ShaderBindingKind kind = ShaderBindingKind::StorageBuffer;
};

enum class ShaderStage : cysokl::u8 {
    Compute = 0,
    Vertex = 1,
    Fragment = 2,
};

struct ShaderEntryPoint {
    std::string name;
    ShaderStage stage = ShaderStage::Compute;
    cysokl::u32 threadGroupSize = 64; // compute only
};

enum class ShaderBindingModel : cysokl::u8 {
    DescriptorSets = 0, // descriptor set 0, CYN_BINDING_* (VulkanRunner, custom engines)
    CyveylBindless = 1, // Cyveyl global bindless heap + GpuBindlessTable push constants (CYN_TABLE_*)
};

struct SlangCodegenOptions {
    ShaderBindingModel bindingModel = ShaderBindingModel::DescriptorSets;
    bool emitRenderEntryPoints = true;
    bool spriteMotionVectors = true;               // fsSprite writes SV_Target1 (motion vectors)
    bool depthCollisionUsesGBufferNormals = false; // binds gNormals (Cyveyl G-buffer)
    bool depthCollisionUsesHiZ = false;            // binds gHiZ (Cyveyl Hi-Z pyramid)
    bool emitComments = true;
    VfxLimits limits{};                            // sizes generate() accepts (VfxWorldConfig::limits)
};

struct GeneratedEmitterShader {
    std::string emitterName; // free text: neither in `source` nor meant for a file name
    std::string source;
    AttributeLayout layout{};
    ParamLayout params{};
    std::vector<ShaderBinding> bindings;
    std::vector<ShaderEntryPoint> entryPoints;
    std::vector<std::string> capabilities; // extra slangc -capability (e.g. spvRayQueryKHR)
    cysokl::u64 topologyHash = 0;
    cysokl::u32 eventCapacity = 0;   // GPU event buffer capacity (GpuFrameConstants.emitter.w)
    cysokl::u32 ribbonCount = 0;     // ribbon table sizing (BindRibbon)
    cysokl::u32 ribbonMaxSegments = 0;
    RenderType renderTypes[5]{};
    cysokl::u32 renderTypeCount = 0;
    GraphValidationResult validation{};

    [[nodiscard]] bool hasEntryPoint(std::string_view name) const noexcept;
    [[nodiscard]] bool hasBinding(cysokl::u32 binding) const noexcept;
};

class SlangCodegen {
public:
    explicit SlangCodegen(SlangCodegenOptions options = {}) : options_(options) {}
    // Validates then generates. Fails (ValidationFailed) when the graph has errors.
    [[nodiscard]] Status generate(const VfxEmitter& emitter, const VfxSystem* system, cysokl::i32 emitterIndex,
                                  GeneratedEmitterShader& out) const;
    [[nodiscard]] const SlangCodegenOptions& options() const noexcept { return options_; }

private:
    SlangCodegenOptions options_;
};

// ---- Offline compilation through the slangc CLI (tests, tools, VulkanRunner) -----------------
struct SlangcInvocation {
    std::filesystem::path slangc;
    std::filesystem::path source;
    std::string entryPoint;
    ShaderStage stage = ShaderStage::Compute;
    std::filesystem::path output;
    std::vector<std::filesystem::path> includeDirs;
    std::vector<std::string> capabilities;
    std::vector<std::string> defines;
    std::vector<std::string> overrideArguments; // replaces defaultSlangcArguments() when non-empty
};

// slangc arguments shared with cmake/SlangShaders.cmake (CYNEBYR_SLANGC_COMMON_ARGS).
[[nodiscard]] std::vector<std::string> defaultSlangcArguments();
[[nodiscard]] std::string_view toString(ShaderStage stage) noexcept;
// Hash of the shader library found in these include directories (every .slang file and the headers shared
// with C++). With the hash of a generated source it names a compiled shader: a cache keeps no stale one.
// Read once per process for the same directories.
[[nodiscard]] cysokl::u64 shaderLibraryDigest(const std::vector<std::filesystem::path>& includeDirs);
// Runs slangc without a shell; `log` receives the compiler output. The output file appears complete or not
// at all; the former one stays until then, and for good if it is the same shader (processes may share a cache). An
// error removes it. Never downloads anything.
[[nodiscard]] Status compileWithSlangc(const SlangcInvocation& invocation, std::string* log = nullptr);

} // namespace cynebyr
