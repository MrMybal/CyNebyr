#pragma once

// Multi-emitter VFX system + parameters exposed to gameplay (CyOrbe / CyGameSDK).

#include "cynebyr/core/Hash.h"
#include "cynebyr/core/Status.h"
#include "cynebyr/fluid/FluidGridDesc.h"
#include "cynebyr/graph/VfxEmitter.h"

#include <string>
#include <string_view>
#include <vector>

namespace cynebyr {

// A named float4 parameter gameplay can drive at runtime.
// The Vec4 (aligned on 16 bytes) comes first: no padding, no MSVC C4324 in any configuration.
struct ExposedParam {
    cyskalyr::Vec4 value{0.0f, 0.0f, 0.0f, 0.0f};
    std::string name;
    bool operator==(const ExposedParam&) const = default;
};

// Routes an exposed parameter into one module field (f32 <- value.x, u32 <- value.x, Vec3 <- xyz, Vec4 <- xyzw).
struct ParamBinding {
    std::string param;
    std::string emitter;
    cysokl::u32 moduleIndex = 0;
    std::string field;
    bool operator==(const ParamBinding&) const = default;
};

class VfxSystem {
public:
    VfxSystem() = default;
    explicit VfxSystem(std::string name) : name_(std::move(name)) {}

    [[nodiscard]] const std::string& name() const noexcept { return name_; }
    void setName(std::string name) { name_ = std::move(name); }
    [[nodiscard]] SystemId id() const noexcept { return makeSystemId(name_); }

    VfxEmitter& addEmitter(VfxEmitter emitter);
    [[nodiscard]] std::vector<VfxEmitter>& emitters() noexcept { return emitters_; }
    [[nodiscard]] const std::vector<VfxEmitter>& emitters() const noexcept { return emitters_; }
    [[nodiscard]] VfxEmitter* findEmitter(std::string_view name) noexcept;
    [[nodiscard]] const VfxEmitter* findEmitter(std::string_view name) const noexcept;
    [[nodiscard]] cysokl::i32 emitterIndex(std::string_view name) const noexcept;

    // Exposed gameplay parameters.
    void exposeParam(std::string name, cyskalyr::Vec4 defaultValue);
    void bindParam(std::string param, std::string emitter, cysokl::u32 moduleIndex, std::string field);
    // Sets the value and applies every binding to the module fields (hot path for gameplay:
    // only touches values, never topology -> no Slang recompile). Refuses a value that is not finite.
    Status setParam(std::string_view name, cyskalyr::Vec4 value);
    [[nodiscard]] const std::vector<ExposedParam>& params() const noexcept { return params_; }
    [[nodiscard]] const std::vector<ParamBinding>& bindings() const noexcept { return bindings_; }
    std::vector<ExposedParam>& params() noexcept { return params_; }
    std::vector<ParamBinding>& bindings() noexcept { return bindings_; }
    Status applyAllBindings();

    // Fluid grids owned by the system (2D / 3D smoke, fire), referenced by name from
    // SampleFluidVelocity / BindVolume modules.
    FluidGridDesc& addFluid(FluidGridDesc desc);
    [[nodiscard]] const std::vector<FluidGridDesc>& fluids() const noexcept { return fluids_; }
    [[nodiscard]] std::vector<FluidGridDesc>& fluids() noexcept { return fluids_; }
    [[nodiscard]] const FluidGridDesc* findFluid(std::string_view name) const noexcept;
    [[nodiscard]] cysokl::i32 fluidIndex(std::string_view name) const noexcept;

private:
    std::string name_ = "System";
    std::vector<VfxEmitter> emitters_;
    std::vector<ExposedParam> params_;
    std::vector<ParamBinding> bindings_;
    std::vector<FluidGridDesc> fluids_;
};

// Writes `value` into module field `field` (by reflection). Returns false if no such numeric field, or if what it
// would receive is not finite.
bool setModuleField(VfxModule& module, std::string_view field, const cyskalyr::Vec4& value);
// Reads a numeric field (f32/u32 -> x, Vec3 -> xyz, Vec4). Returns false if absent / not numeric.
bool getModuleField(const VfxModule& module, std::string_view field, cyskalyr::Vec4& out);

} // namespace cynebyr
