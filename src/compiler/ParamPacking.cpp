#include "../core/Trace.h"
// Parameter layout & packing shared by SlangCodegen (slot numbers baked in the source) and the
// GPU backends (values uploaded each time they change -> hot reload without recompilation).

#include "cynebyr/compiler/SlangCodegen.h"
#include "../core/Prelude.h"

#include "cynebyr/core/Hash.h"

#include <bit>
#include <type_traits>

namespace cynebyr {
namespace {

gpu::float4 f4(f32 x, f32 y = 0.0f, f32 z = 0.0f, f32 w = 0.0f) { return {x, y, z, w}; }
f32 bits(u32 v) { return std::bit_cast<f32>(v); }

template <class F>
void forEachParamField(const VfxModule& m, F&& f) {
    visitModuleFields(m, [&](std::string_view name, const auto& field) {
        using T = std::decay_t<decltype(field)>;
        if constexpr (std::is_same_v<T, f32>) {
            f(name, ParamKind::Float, 1u);
        } else if constexpr (std::is_same_v<T, u32>) {
            f(name, ParamKind::Uint, 1u);
        } else if constexpr (std::is_same_v<T, Vec3>) {
            f(name, ParamKind::Vec3, 1u);
        } else if constexpr (std::is_same_v<T, Vec4>) {
            f(name, ParamKind::Vec4, 1u);
        } else if constexpr (std::is_same_v<T, FloatCurve>) {
            f(name, ParamKind::Curve, 4u);
        } else if constexpr (std::is_same_v<T, ColorGradient>) {
            f(name, ParamKind::Gradient, 10u);
        } else if constexpr (std::is_same_v<T, SharedArray<Vec3>>) {
            f(name, ParamKind::MeshTriangles, 1u);
        } else if constexpr (std::is_same_v<T, VectorField3D>) {
            f(name, ParamKind::VectorField, 3u);
        }
        // std::string fields (names) are resolved at codegen / bind time, never packed.
    });
}

} // namespace

const ParamSlot* ParamLayout::find(u32 moduleIndex, std::string_view field) const noexcept {
    for (const ParamSlot& s : slots) {
        if (s.moduleIndex == moduleIndex && s.field == field) {
            return &s;
        }
    }
    return nullptr;
}

ParamLayout buildParamLayout(const VfxEmitter& emitter) {
    CYN_TRACE_SCOPE("CyNebyr.buildParamLayout");
    ParamLayout layout;
    for (u32 i = 0; i < emitter.graph.size(); ++i) {
        const VfxModule& m = emitter.graph[i];
        forEachParamField(m, [&](std::string_view name, ParamKind kind, u32 count) {
            ParamSlot s;
            s.moduleIndex = i;
            s.field = std::string(name);
            s.kind = kind;
            s.slot = layout.slotCount;
            s.slotCount = count;
            layout.slotCount += count;
            if (name == "ribbonCount" || name == "maxSegments" || name == "maxLights") {
                visitModuleFields(m, [&](std::string_view field, const auto& value) {
                    if constexpr (std::is_same_v<std::decay_t<decltype(value)>, u32>) {
                        s.most = field == name ? value : s.most;
                    }
                });
            }
            if (kind == ParamKind::MeshTriangles) {
                const auto& tris = std::get<InitMeshSurface>(m).triangles;
                s.auxOffset = layout.auxCount;
                s.auxCount = static_cast<u32>(tris.size() / 3 * 3);
                layout.auxCount += s.auxCount;
            } else if (kind == ParamKind::VectorField) {
                const VectorField3D& f = std::get<VectorField>(m).field;
                s.auxOffset = layout.auxCount;
                s.auxCount = static_cast<u32>(f.data.size());
                layout.auxCount += s.auxCount;
            }
            layout.slots.push_back(std::move(s));
        });
        if (moduleType(m) == ModuleType::SampleFluidVelocity) {
            ParamSlot s;
            s.moduleIndex = i;
            s.field = "_fluidGrid";
            s.kind = ParamKind::FluidGrid;
            s.slot = layout.slotCount;
            s.slotCount = 2;
            layout.slotCount += 2;
            layout.slots.push_back(std::move(s));
        }
    }
    if (layout.slotCount == 0) {
        layout.slotCount = 1; // never bind an empty buffer
    }
    return layout;
}

namespace {

// `aux`: null to leave the large arrays out.
void pack(const VfxEmitter& emitter, const ParamLayout& layout, const VfxSystem* system, std::vector<gpu::float4>& params,
          gpu::float4* aux) {
    params.assign(layout.slotCount, f4(0.0f));
    for (const ParamSlot& s : layout.slots) {
        if (s.moduleIndex >= emitter.graph.size()) {
            continue;
        }
        const VfxModule& m = emitter.graph[s.moduleIndex];
        if (s.kind == ParamKind::FluidGrid) {
            const auto* sf = std::get_if<SampleFluidVelocity>(&m);
            const FluidGridDesc* fluid = system != nullptr && sf != nullptr ? system->findFluid(sf->fluidName) : nullptr;
            if (fluid != nullptr) {
                const auto [x, y, z] = layout.fluidDims[0] != 0 ? layout.fluidDims : std::array{fluid->dimX, fluid->dimY, fluid->dimZ};
                params[s.slot] = f4(bits(x), bits(y), bits(z), bits(x > 1u ? 1u : 0u));
                params[s.slot + 1] = f4(fluid->origin.x, fluid->origin.y, fluid->origin.z, 1.0f / fluid->cellSize);
            }
            continue;
        }
        visitModuleFields(m, [&](std::string_view name, const auto& field) {
            if (name != s.field) {
                return;
            }
            using T = std::decay_t<decltype(field)>;
            gpu::float4* p = params.data() + s.slot;
            if constexpr (std::is_same_v<T, f32>) {
                p[0] = f4(field);
            } else if constexpr (std::is_same_v<T, u32>) {
                p[0] = f4(bits(cyskalyr::min(field, s.most)));
            } else if constexpr (std::is_same_v<T, Vec3>) {
                p[0] = f4(field.x, field.y, field.z);
            } else if constexpr (std::is_same_v<T, Vec4>) {
                p[0] = f4(field.x, field.y, field.z, field.w);
            } else if constexpr (std::is_same_v<T, FloatCurve>) {
                p[0] = f4(field.times[0], field.times[1], field.times[2], field.times[3]);
                p[1] = f4(field.times[4], field.times[5], field.times[6], field.times[7]);
                p[2] = f4(field.values[0], field.values[1], field.values[2], field.values[3]);
                p[3] = f4(field.values[4], field.values[5], field.values[6], field.values[7]);
            } else if constexpr (std::is_same_v<T, ColorGradient>) {
                p[0] = f4(field.times[0], field.times[1], field.times[2], field.times[3]);
                p[1] = f4(field.times[4], field.times[5], field.times[6], field.times[7]);
                for (u32 k = 0; k < kMaxCurveKeys; ++k) {
                    p[2 + k] = f4(field.colors[k].x, field.colors[k].y, field.colors[k].z, field.colors[k].w);
                }
            } else if constexpr (std::is_same_v<T, SharedArray<Vec3>>) {
                const u32 tris = static_cast<u32>(cyskalyr::min<std::size_t>(field.size(), s.auxCount) / 3);
                p[0] = f4(bits(s.auxOffset), bits(tris));
                if (aux == nullptr) {
                    return;
                }
                // Area CDF (same computation as CpuParticleSim::initialize).
                f32 total = 0.0f;
                std::vector<f32> cdf(tris);
                for (u32 t = 0; t < tris; ++t) {
                    total += 0.5f * cyskalyr::length(cyskalyr::cross(field[t * 3 + 1] - field[t * 3], field[t * 3 + 2] - field[t * 3]));
                    cdf[t] = total;
                }
                for (u32 t = 0; t < tris; ++t) {
                    const f32 c = total > 0.0f ? cdf[t] / total : static_cast<f32>(t + 1) / static_cast<f32>(tris);
                    const Vec3& a = field[t * 3];
                    const Vec3& b = field[t * 3 + 1];
                    const Vec3& cc = field[t * 3 + 2];
                    aux[s.auxOffset + t * 3] = f4(a.x, a.y, a.z, c);
                    aux[s.auxOffset + t * 3 + 1] = f4(b.x, b.y, b.z);
                    aux[s.auxOffset + t * 3 + 2] = f4(cc.x, cc.y, cc.z);
                }
            } else if constexpr (std::is_same_v<T, VectorField3D>) {
                p[0] = f4(bits(s.auxOffset), bits(field.nx), bits(field.ny), bits(field.nz));
                p[1] = f4(field.boundsMin.x, field.boundsMin.y, field.boundsMin.z);
                p[2] = f4(field.boundsMax.x, field.boundsMax.y, field.boundsMax.z);
                for (std::size_t k = 0; aux != nullptr && k < field.data.size() && k < s.auxCount; ++k) {
                    aux[s.auxOffset + k] = f4(field.data[k].x, field.data[k].y, field.data[k].z);
                }
            }
        });
    }
}

} // namespace

void packParams(const VfxEmitter& emitter, const ParamLayout& layout, const VfxSystem* system,
                std::vector<gpu::float4>& params, std::vector<gpu::float4>& aux) {
    CYN_TRACE_SCOPE("CyNebyr.packParams");
    aux.assign(layout.auxCount == 0 ? 1u : layout.auxCount, f4(0.0f));
    pack(emitter, layout, system, params, aux.data());
}

void packParams(const VfxEmitter& emitter, const ParamLayout& layout, const VfxSystem* system,
                std::vector<gpu::float4>& params) {
    CYN_TRACE_SCOPE("CyNebyr.packParams");
    pack(emitter, layout, system, params, nullptr);
}

u64 computeTopologyHash(const VfxEmitter& emitter) {
    std::string key;
    key += emitter.space == SimSpace::World ? "W" : "L";
    key += std::to_string(computeMinimalLayout(emitter.graph).mask());
    for (const VfxModule& m : emitter.graph.modules()) {
        key += '|';
        key += moduleName(m);
        if (const auto* c = std::get_if<CurveSizeOverLife>(&m)) {
            key += ':' + std::to_string(c->curve.keyCount);
        } else if (const auto* g = std::get_if<GradientColorOverLife>(&m)) {
            key += ':' + std::to_string(g->gradient.keyCount);
        } else if (const auto* t = std::get_if<InitMeshSurface>(&m)) {
            key += ':' + std::to_string(t->triangles.size());
        } else if (const auto* v = std::get_if<VectorField>(&m)) {
            key += ':' + std::to_string(v->field.data.size());
        }
    }
    return cysokl::fnv1a64(key);
}

} // namespace cynebyr
