#include "cynebyr/graph/VfxSystem.h"
#include "../core/Prelude.h"

#include <cmath>
#include <type_traits>

namespace cynebyr {

VfxEmitter& VfxSystem::addEmitter(VfxEmitter emitter) {
    emitters_.push_back(std::move(emitter));
    return emitters_.back();
}

VfxEmitter* VfxSystem::findEmitter(std::string_view name) noexcept {
    for (VfxEmitter& e : emitters_) {
        if (e.name == name) {
            return &e;
        }
    }
    return nullptr;
}

const VfxEmitter* VfxSystem::findEmitter(std::string_view name) const noexcept {
    for (const VfxEmitter& e : emitters_) {
        if (e.name == name) {
            return &e;
        }
    }
    return nullptr;
}

i32 VfxSystem::emitterIndex(std::string_view name) const noexcept {
    for (std::size_t i = 0; i < emitters_.size(); ++i) {
        if (emitters_[i].name == name) {
            return static_cast<i32>(i);
        }
    }
    return -1;
}

void VfxSystem::exposeParam(std::string name, Vec4 defaultValue) {
    for (ExposedParam& p : params_) {
        if (p.name == name) {
            p.value = defaultValue;
            return;
        }
    }
    params_.push_back(ExposedParam{.value = defaultValue, .name = std::move(name)});
}

void VfxSystem::bindParam(std::string param, std::string emitter, u32 moduleIndex, std::string field) {
    bindings_.push_back({std::move(param), std::move(emitter), moduleIndex, std::move(field)});
}

Status VfxSystem::setParam(std::string_view name, Vec4 value) {
    ExposedParam* found = nullptr;
    for (ExposedParam& p : params_) {
        if (p.name == name) {
            found = &p;
            break;
        }
    }
    if (found == nullptr) {
        return Status::error(StatusCode::NotFound, "unknown exposed parameter");
    }
    if (!cyskalyr::isFinite(value)) {
        return Status::error(StatusCode::InvalidArgument, "the value of a parameter must be finite");
    }
    found->value = value;
    for (const ParamBinding& b : bindings_) {
        if (b.param != name) {
            continue;
        }
        VfxEmitter* e = findEmitter(b.emitter);
        if (e == nullptr || b.moduleIndex >= e->graph.size()) {
            return Status::error(StatusCode::InvalidArgument, "binding targets a missing emitter/module");
        }
        if (!setModuleField(e->graph[b.moduleIndex], b.field, value)) {
            return Status::error(StatusCode::InvalidArgument, "binding targets a missing numeric field");
        }
    }
    return Status::ok();
}

Status VfxSystem::applyAllBindings() {
    for (const ExposedParam& p : params_) {
        Status s = setParam(p.name, p.value);
        if (!s) {
            return s;
        }
    }
    return Status::ok();
}

FluidGridDesc& VfxSystem::addFluid(FluidGridDesc desc) {
    fluids_.push_back(std::move(desc));
    return fluids_.back();
}

const FluidGridDesc* VfxSystem::findFluid(std::string_view name) const noexcept {
    for (const FluidGridDesc& f : fluids_) {
        if (f.name == name) {
            return &f;
        }
    }
    return nullptr;
}

i32 VfxSystem::fluidIndex(std::string_view name) const noexcept {
    for (std::size_t i = 0; i < fluids_.size(); ++i) {
        if (fluids_[i].name == name) {
            return static_cast<i32>(i);
        }
    }
    return -1;
}

bool setModuleField(VfxModule& module, std::string_view field, const Vec4& value) {
    bool written = false;
    visitModuleFields(module, [&](std::string_view name, auto& f) {
        if (written || name != field) {
            return;
        }
        using T = std::decay_t<decltype(f)>;
        if constexpr (std::is_same_v<T, f32>) {
            written = cyskalyr::isFinite(value.x);
            f = written ? value.x : f;
        } else if constexpr (std::is_same_v<T, u32>) {
            written = cyskalyr::isFinite(value.x);
            const f32 rounded = cyskalyr::floor(value.x + 0.5f);
            f = !written ? f : rounded <= 0.0f ? 0u : rounded < 4294967296.0f ? static_cast<u32>(rounded) : 0xFFFFFFFFu;
        } else if constexpr (std::is_same_v<T, Vec3>) {
            const Vec3 v{value.x, value.y, value.z};
            written = cyskalyr::isFinite(v);
            f = written ? v : f;
        } else if constexpr (std::is_same_v<T, Vec4>) {
            written = cyskalyr::isFinite(value);
            f = written ? value : f;
        }
    });
    return written;
}

bool getModuleField(const VfxModule& module, std::string_view field, Vec4& out) {
    bool read = false;
    visitModuleFields(module, [&](std::string_view name, const auto& f) {
        if (read || name != field) {
            return;
        }
        using T = std::decay_t<decltype(f)>;
        if constexpr (std::is_same_v<T, f32>) {
            out = {f, 0.0f, 0.0f, 0.0f};
            read = true;
        } else if constexpr (std::is_same_v<T, u32>) {
            out = {static_cast<f32>(f), 0.0f, 0.0f, 0.0f};
            read = true;
        } else if constexpr (std::is_same_v<T, Vec3>) {
            out = {f.x, f.y, f.z, 0.0f};
            read = true;
        } else if constexpr (std::is_same_v<T, Vec4>) {
            out = f;
            read = true;
        }
    });
    return read;
}

} // namespace cynebyr
