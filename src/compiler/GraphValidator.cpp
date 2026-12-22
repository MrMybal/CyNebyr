#include "../core/Trace.h"
#include "cynebyr/compiler/GraphValidator.h"
#include "../core/Prelude.h"

#include <array>
#include <cmath>
#include <functional>
#include <string>
#include <string_view>

namespace cynebyr {
namespace {

void add(GraphValidationResult& r, DiagnosticSeverity s, i32 emitter, i32 module, const char* code, std::string message) {
    r.diagnostics.push_back({s, emitter, module, code, std::move(message)});
}

std::string emitterLabel(const VfxEmitter& e) { return "emitter '" + e.name + "'"; }

std::string moduleLabel(const VfxModule& m, u32 index) {
    return std::string(moduleName(m)) + "#" + std::to_string(index);
}

// Where a module is, for the messages: put into words only when there is one to write.
struct Where {
    const VfxEmitter& emitter;
    const VfxModule& module;
    u32 index;
};
std::string operator+(const Where& w, std::string_view text) {
    return emitterLabel(w.emitter) + " " + moduleLabel(w.module, w.index) + std::string(text);
}

bool curveOk(u32 keyCount, const std::array<f32, kMaxCurveKeys>& times) {
    if (keyCount == 0 || keyCount > kMaxCurveKeys) {
        return false;
    }
    for (u32 k = 1; k < keyCount; ++k) {
        if (times[k] < times[k - 1]) {
            return false;
        }
    }
    return true;
}

bool hasEventOfType(const VfxEmitter& e, u32 type) {
    for (const VfxModule& m : e.graph.modules()) {
        const ModuleType t = moduleType(m);
        if ((type == gpu::CYN_EVENT_DEATH || type == gpu::CYN_EVENT_ANY) && t == ModuleType::EmitEventOnDeath) {
            return true;
        }
        if ((type == gpu::CYN_EVENT_SPAWN || type == gpu::CYN_EVENT_ANY) && t == ModuleType::EmitEventOnSpawn) {
            return true;
        }
        if ((type == gpu::CYN_EVENT_COLLISION || type == gpu::CYN_EVENT_ANY) && t == ModuleType::EmitEventOnCollision) {
            return true;
        }
    }
    return false;
}

u32 eventModuleCount(const VfxEmitter& e) {
    u32 n = 0;
    for (const VfxModule& m : e.graph.modules()) {
        n += moduleStage(m) == ModuleStage::Event ? 1u : 0u;
    }
    return n;
}

// ---- sizes (VfxLimits) -----------------------------------------------------------------------
struct EffectSizes {
    u64 particles = 0;
    u64 events = 0;
    u64 fluidCells = 0;
    u64 fieldCells = 0;
    u64 ribbonSegments = 0;
    u64 lights = 0;
};

void addSize(u64& total, u64 n) noexcept { total = n > ~u64{0} - total ? ~u64{0} : total + n; }

void addSizes(EffectSizes& t, const VfxEmitter& e) {
    addSize(t.particles, e.capacity);
    u64 ribbons = 1;
    u64 segments = 0;
    for (const VfxModule& m : e.graph.modules()) {
        if (const auto* a = std::get_if<EmitEventOnSpawn>(&m)) {
            addSize(t.events, a->maxPerFrame);
        } else if (const auto* b = std::get_if<EmitEventOnDeath>(&m)) {
            addSize(t.events, b->maxPerFrame);
        } else if (const auto* c = std::get_if<EmitEventOnCollision>(&m)) {
            addSize(t.events, c->maxPerFrame);
        } else if (const auto* vf = std::get_if<VectorField>(&m)) {
            addSize(t.fieldCells, gridCells(vf->field.nx, vf->field.ny, vf->field.nz));
        } else if (const auto* ir = std::get_if<InitRibbon>(&m)) {
            ribbons = ir->ribbonCount;
        } else if (const auto* br = std::get_if<BindRibbon>(&m)) {
            segments = br->maxSegments;
        } else if (const auto* bl = std::get_if<BindLight>(&m)) {
            addSize(t.lights, bl->maxLights);
        }
    }
    addSize(t.ribbonSegments, saturatingMul(ribbons, segments));
}

void checkSizes(const EffectSizes& t, const VfxLimits& limits, const std::string& where, i32 ei, GraphValidationResult& r) {
    auto check = [&](u64 value, u32 limit, const char* what, const char* setting) {
        if (value > limit) {
            add(r, DiagnosticSeverity::Error, ei, -1, "size-limit",
                where + ": " + (value == ~u64{0} ? std::string("too many") : std::to_string(value)) + " " + what +
                    ", more than the " + std::to_string(limit) + " allowed (VfxLimits::" + setting + ")");
        }
    };
    check(t.particles, limits.maxParticles, "particles", "maxParticles");
    check(t.events, limits.maxEventsPerFrame, "events per frame", "maxEventsPerFrame");
    check(t.fluidCells, limits.maxFluidCells, "fluid cells", "maxFluidCells");
    check(t.fieldCells, limits.maxVectorFieldCells, "vector field cells", "maxVectorFieldCells");
    check(t.ribbonSegments, limits.maxRibbonSegments, "ribbon segments", "maxRibbonSegments");
    check(t.lights, limits.maxLights, "lights", "maxLights");
}

void checkSystemSizes(const VfxSystem& system, const VfxLimits& limits, GraphValidationResult& r) {
    EffectSizes total;
    for (const VfxEmitter& e : system.emitters()) {
        addSizes(total, e);
    }
    for (const FluidGridDesc& f : system.fluids()) {
        addSize(total.fluidCells, gridCells(f.dimX, f.dimY, f.dimZ));
        if (f.jacobiIterations > limits.maxFluidIterations) {
            add(r, DiagnosticSeverity::Error, -1, -1, "size-limit",
                "fluid '" + f.name + "': " + std::to_string(f.jacobiIterations) + " pressure iterations, more than the " +
                    std::to_string(limits.maxFluidIterations) + " allowed (VfxLimits::maxFluidIterations)");
        }
    }
    checkSizes(total, limits, "effect '" + system.name() + "'", -1, r);
}

// ---- finite numbers --------------------------------------------------------------------------
// The samples of a vector field and the triangles of a mesh are data, too many to be read at every spawn.
template <class T>
bool finite(const T& v) noexcept {
    if constexpr (std::is_same_v<T, f32> || std::is_same_v<T, Vec3> || std::is_same_v<T, Vec4>) {
        return cyskalyr::isFinite(v);
    } else if constexpr (std::is_same_v<T, FloatCurve> || std::is_same_v<T, ColorGradient>) {
        for (u32 k = 0; k < cyskalyr::min(v.keyCount, kMaxCurveKeys); ++k) {
            if constexpr (std::is_same_v<T, FloatCurve>) {
                if (!finite(v.values[k])) return false;
            } else {
                if (!finite(v.colors[k])) return false;
            }
            if (!finite(v.times[k])) return false;
        }
        return true;
    } else if constexpr (std::is_same_v<T, VectorField3D>) {
        return finite(v.boundsMin) && finite(v.boundsMax);
    } else {
        return true;
    }
}

// A distance of the level of detail may be infinite: never.
bool distanceOk(f32 v) noexcept { return finite(v) || v > 0.0f; }

// `where` puts into words what holds the settings, if there is something to say.
template <class Where_>
void requireFinite(bool ok, std::string_view name, i32 ei, i32 mi, const Where_& where, GraphValidationResult& r) {
    if (!ok) {
        add(r, DiagnosticSeverity::Error, ei, mi, "not-finite", where() + ": '" + std::string(name) + "' must be a finite number");
    }
}

void checkEmitterSettings(const VfxEmitter& e, i32 ei, GraphValidationResult& r) {
    const auto where = [&e] { return emitterLabel(e); };
    const auto check = [&](bool ok, std::string_view name) { requireFinite(ok, name, ei, -1, where, r); };
    check(finite(e.duration), "duration");
    check(finite(e.startDelay), "startDelay");
    check(finite(e.localOffset), "localOffset");
    check(distanceOk(e.boundsRadius), "boundsRadius");
    check(distanceOk(e.lod.distances[0]) && distanceOk(e.lod.distances[1]) && distanceOk(e.lod.distances[2]), "lod.distances");
    check(finite(e.lod.spawnRateScale[0]) && finite(e.lod.spawnRateScale[1]) && finite(e.lod.spawnRateScale[2]) &&
              finite(e.lod.spawnRateScale[3]), "lod.spawnRateScale");
    check(distanceOk(e.lod.maxDistance), "lod.maxDistance");
    check(distanceOk(e.lod.disableCollisionDistance), "lod.disableCollisionDistance");
    check(distanceOk(e.lod.disableFluid3DDistance), "lod.disableFluid3DDistance");
    check(finite(e.lod.lowRateInterval), "lod.lowRateInterval");
}

void checkFluidSettings(const FluidGridDesc& f, GraphValidationResult& r) {
    const auto grid = [&f] { return "fluid '" + f.name + "'"; };
    FluidGridDesc::visitFields(f, [&](std::string_view name, const auto& field) { requireFinite(finite(field), name, -1, -1, grid, r); });
    for (std::size_t s = 0; s < f.sources.size(); ++s) {
        const auto source = [&] { return "fluid '" + f.name + "' source#" + std::to_string(s); };
        FluidSource::visitFields(f.sources[s], [&](std::string_view name, const auto& field) {
            requireFinite(finite(field), name, -1, -1, source, r);
        });
    }
}

void checkValues(const VfxEmitter& e, i32 ei, GraphValidationResult& r) {
    checkEmitterSettings(e, ei, r);
    for (u32 i = 0; i < e.graph.size(); ++i) {
        const VfxModule& m = e.graph[i];
        const Where where{e, m, i};
        const auto label = [&where] { return where + ""; };
        visitModuleFields(m, [&](std::string_view name, const auto& field) {
            requireFinite(finite(field), name, ei, static_cast<i32>(i), label, r);
        });
        if (const auto* sr = std::get_if<SpawnRate>(&m); sr != nullptr && !(sr->rate >= 0.0f)) {
            add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "negative-rate", where + ": spawn rate must be >= 0");
        }
        if (const auto* sb = std::get_if<SpawnBurst>(&m); sb != nullptr && sb->interval < 0.0f) {
            add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "burst-interval", where + ": burst interval must be >= 0");
        } else if (sb != nullptr && sb->interval > 0.0f && sb->interval < kMinBurstInterval) {
            add(r, DiagnosticSeverity::Warning, ei, static_cast<i32>(i), "burst-interval", where + ": burst interval below 0.1 ms, taken for 0.1 ms");
        }
        if (const auto* lt = std::get_if<InitLifetime>(&m); lt != nullptr && (!(lt->min > 0.0f) || lt->max < lt->min)) {
            add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "lifetime", where + ": lifetime must satisfy 0 < min <= max");
        }
        if (const auto* c = std::get_if<CurveSizeOverLife>(&m); c != nullptr && !curveOk(c->curve.keyCount, c->curve.times)) {
            add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "curve-keys", where + ": curve needs 1..8 keys with increasing times");
        }
        if (const auto* g = std::get_if<GradientColorOverLife>(&m);
            g != nullptr && !curveOk(g->gradient.keyCount, g->gradient.times)) {
            add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "curve-keys", where + ": gradient needs 1..8 keys with increasing times");
        }
        if (const auto* v = std::get_if<Vortex>(&m); v != nullptr && cyskalyr::abs(cyskalyr::length(v->axis) - 1.0f) > 1e-3f) {
            add(r, DiagnosticSeverity::Warning, ei, static_cast<i32>(i), "axis-not-unit", where + ": vortex axis should be unit length");
        }
        if (const auto* p = std::get_if<PlaneCollision>(&m); p != nullptr && cyskalyr::abs(cyskalyr::length(p->normal) - 1.0f) > 1e-3f) {
            add(r, DiagnosticSeverity::Warning, ei, static_cast<i32>(i), "axis-not-unit", where + ": plane normal should be unit length");
        }
        if (const auto* ms = std::get_if<InitMeshSurface>(&m); ms != nullptr && (ms->triangles.empty() || ms->triangles.size() % 3 != 0)) {
            add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "mesh-triangles", where + ": triangle list must be a non-empty multiple of 3");
        }
        if (const auto* vf = std::get_if<VectorField>(&m); vf != nullptr && !vf->field.valid()) {
            add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "vector-field", where + ": vector field needs >= 2 cells per axis, nx*ny*nz samples and bounds with a size");
        }
        if (const auto* ir = std::get_if<InitRibbon>(&m); ir != nullptr && ir->ribbonCount == 0) {
            add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "ribbon-count", where + ": ribbonCount must be >= 1");
        }
        if (const auto* br = std::get_if<BindRibbon>(&m); br != nullptr && br->maxSegments < 2) {
            add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "ribbon-segments", where + ": maxSegments must be >= 2");
        }
        const auto* sprite = std::get_if<BindSprite>(&m);
        const auto* trail = std::get_if<BindRibbon>(&m);
        if ((sprite != nullptr && sprite->blend > kBlendAlpha) || (trail != nullptr && trail->blend > kBlendAlpha)) {
            add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "blend", where + ": blend must be 0 (additive) or 1 (alpha)");
        }
        if (moduleType(m) == ModuleType::DepthCollision || moduleType(m) == ModuleType::RayQueryCollision) {
            if (e.target == SimTarget::Cpu) {
                add(r, DiagnosticSeverity::Info, ei, static_cast<i32>(i), "cpu-physics-hook",
                    where + ": on the CPU path this collision is routed to IVfxPhysicsCollision");
            }
        }
        if (moduleType(m) == ModuleType::PhysicsCollision && e.target != SimTarget::Cpu) {
            add(r, DiagnosticSeverity::Info, ei, static_cast<i32>(i), "gpu-depth-fallback",
                where + ": on the GPU path physics collisions fall back to the scene depth buffer");
        }
        if (moduleType(m) == ModuleType::RayQueryCollision && e.target != SimTarget::Cpu) {
            add(r, DiagnosticSeverity::Info, ei, static_cast<i32>(i), "requires-ray-query",
                where + ": requires VK_KHR_ray_query and a TLAS (Cyveyl FrameBlackboard::tlasHandle)");
        }
    }
}

// Attribute data-flow over the stage-ordered module list.
void checkDataFlow(const VfxEmitter& e, i32 ei, GraphValidationResult& r) {
    constexpr std::size_t kN = static_cast<std::size_t>(AttributeId::Count);
    std::array<i32, kN> lastWriter;
    lastWriter.fill(-1);
    std::array<bool, kN> readSinceWrite{};
    std::array<bool, kN> everRead{};
    AttributeMask written = kMandatoryAttributes;
    for (const VfxModule& m : e.graph.modules()) {
        written |= moduleWrites(m);
    }

    for (const u32 i : e.graph.executionOrder()) {
        const VfxModule& m = e.graph[i];
        const AttributeMask reads = moduleReads(m);
        const AttributeMask writes = moduleWrites(m);
        for (std::size_t a = 0; a < kN; ++a) {
            const AttributeMask bit = 1u << a;
            if ((reads & bit) != 0) {
                readSinceWrite[a] = true;
                everRead[a] = true;
                if ((written & bit) == 0 && moduleStage(m) != ModuleStage::Render) {
                    add(r, DiagnosticSeverity::Warning, ei, static_cast<i32>(i), "default-read",
                        emitterLabel(e) + " " + moduleLabel(m, i) + ": reads " + std::string(kAttributeInfos[a].name) +
                            " which no module writes (default value used)");
                }
            }
        }
        for (std::size_t a = 0; a < kN; ++a) {
            const AttributeMask bit = 1u << a;
            if ((writes & bit) == 0) {
                continue;
            }
            if (lastWriter[a] >= 0 && !readSinceWrite[a] && (reads & bit) == 0 &&
                moduleStage(e.graph[static_cast<u32>(lastWriter[a])]) == ModuleStage::Init &&
                moduleStage(m) != ModuleStage::Collision) {
                add(r, DiagnosticSeverity::Warning, ei, lastWriter[a], "dead-write",
                    emitterLabel(e) + " " + moduleLabel(e.graph[static_cast<u32>(lastWriter[a])], static_cast<u32>(lastWriter[a])) +
                        ": " + std::string(kAttributeInfos[a].name) + " is overwritten by " + moduleLabel(m, i) +
                        " before being read (dead code)");
            }
            lastWriter[a] = static_cast<i32>(i);
            readSinceWrite[a] = (reads & bit) != 0;
        }
    }
    for (std::size_t a = 0; a < kN; ++a) {
        const AttributeMask bit = 1u << a;
        if ((kMandatoryAttributes & bit) == 0 && (written & bit) != 0 && !everRead[a]) {
            add(r, DiagnosticSeverity::Warning, ei, lastWriter[a], "unused-attribute",
                emitterLabel(e) + ": attribute " + std::string(kAttributeInfos[a].name) +
                    " is written but never read by a module or renderer");
        }
    }
}

} // namespace

u32 GraphValidationResult::count(DiagnosticSeverity s) const noexcept {
    u32 n = 0;
    for (const GraphDiagnostic& d : diagnostics) {
        n += d.severity == s ? 1u : 0u;
    }
    return n;
}

bool GraphValidationResult::has(std::string_view code) const noexcept {
    for (const GraphDiagnostic& d : diagnostics) {
        if (d.code == code) {
            return true;
        }
    }
    return false;
}

std::string GraphValidationResult::format() const {
    std::string out;
    for (const GraphDiagnostic& d : diagnostics) {
        out += d.severity == DiagnosticSeverity::Error ? "error" : (d.severity == DiagnosticSeverity::Warning ? "warning" : "info");
        out += " [" + d.code + "] " + d.message + "\n";
    }
    return out;
}

u32 eventBufferCapacity(const VfxEmitter& emitter) noexcept {
    u64 n = 0; // no wrap: three 32-bit budgets per module, far fewer than 2^32 modules
    for (const VfxModule& m : emitter.graph.modules()) {
        if (const auto* a = std::get_if<EmitEventOnSpawn>(&m)) {
            n += a->maxPerFrame;
        } else if (const auto* b = std::get_if<EmitEventOnDeath>(&m)) {
            n += b->maxPerFrame;
        } else if (const auto* c = std::get_if<EmitEventOnCollision>(&m)) {
            n += c->maxPerFrame;
        }
    }
    return n < 0xFFFFFFFFu ? static_cast<u32>(n) : 0xFFFFFFFFu;
}

Status checkLimits(const VfxSystem& system, const VfxLimits& limits) {
    GraphValidationResult r;
    checkSystemSizes(system, limits, r);
    return r.diagnostics.empty() ? Status::ok()
                                 : Status::error(StatusCode::ValidationFailed, r.diagnostics.front().message);
}

GraphValidationResult validateEmitter(const VfxEmitter& e, const VfxSystem* system, i32 ei, const VfxLimits& limits) {
    CYN_TRACE_SCOPE("CyNebyr.validateEmitter");
    GraphValidationResult r;
    r.layouts.push_back(computeMinimalLayout(e.graph));
    if (e.capacity == 0) {
        add(r, DiagnosticSeverity::Error, ei, -1, "capacity", emitterLabel(e) + ": capacity must be > 0");
    }
    if (system == nullptr) { // otherwise validateSystem() counts the whole effect
        EffectSizes sizes;
        addSizes(sizes, e);
        checkSizes(sizes, limits, emitterLabel(e), ei, r);
    }
    if (e.target != SimTarget::Cpu && r.layouts.front().streamWords(e.capacity) > 0xFFFFFFFFu) {
        add(r, DiagnosticSeverity::Error, ei, -1, "gpu-index-range",
            emitterLabel(e) + ": its attribute streams do not fit the 32-bit indices of the shaders");
    }
    if (!e.graph.hasStage(ModuleStage::Spawn)) {
        add(r, DiagnosticSeverity::Warning, ei, -1, "no-spawn", emitterLabel(e) + ": no Spawn module, the emitter never spawns");
    }
    if (!e.graph.hasStage(ModuleStage::Render)) {
        add(r, DiagnosticSeverity::Info, ei, -1, "no-renderer", emitterLabel(e) + ": no renderer bound (simulation only)");
    }
    if (e.graph.hasType(ModuleType::BindRibbon) && !e.graph.hasType(ModuleType::InitRibbon)) {
        add(r, DiagnosticSeverity::Info, ei, -1, "single-ribbon", emitterLabel(e) + ": no InitRibbon, all particles form one ribbon");
    }
    checkValues(e, ei, r);
    checkDataFlow(e, ei, r);

    for (u32 i = 0; i < e.graph.size(); ++i) {
        const VfxModule& m = e.graph[i];
        const Where where{e, m, i};
        if (const auto* sf = std::get_if<SampleFluidVelocity>(&m)) {
            if (system != nullptr && system->findFluid(sf->fluidName) == nullptr) {
                add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "unknown-fluid", where + ": unknown fluid '" + sf->fluidName + "'");
            }
        }
        if (const auto* bv = std::get_if<BindVolume>(&m); bv != nullptr && system != nullptr &&
                                                          system->findFluid(bv->fluidName) == nullptr) {
            add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "unknown-fluid", where + ": unknown fluid '" + bv->fluidName + "'");
        }
        if (const auto* sfe = std::get_if<SpawnFromEvents>(&m)) {
            if (sfe->sourceEmitter == e.name) {
                add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "event-cycle", where + ": an emitter cannot spawn from its own events");
                continue;
            }
            if (sfe->countPerEvent == 0) {
                add(r, DiagnosticSeverity::Warning, ei, static_cast<i32>(i), "zero-count", where + ": countPerEvent is 0");
            }
            if (system == nullptr) {
                continue;
            }
            const VfxEmitter* parent = system->findEmitter(sfe->sourceEmitter);
            if (parent == nullptr) {
                add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "unknown-event-source",
                    where + ": unknown source emitter '" + sfe->sourceEmitter + "'");
                continue;
            }
            if (!hasEventOfType(*parent, sfe->eventType)) {
                add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "missing-parent-event",
                    where + ": source emitter '" + parent->name + "' never emits the requested event type");
            }
            const bool childGpu = e.target != SimTarget::Cpu;
            const bool parentGpu = parent->target != SimTarget::Cpu;
            if (childGpu != parentGpu) {
                add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "event-target-mismatch",
                    where + ": parent and child must both run on the CPU or both on the GPU");
            }
            if (childGpu && sfe->eventType != gpu::CYN_EVENT_ANY && eventModuleCount(*parent) > 1) {
                add(r, DiagnosticSeverity::Error, ei, static_cast<i32>(i), "gpu-event-filter",
                    where + ": on the GPU the parent must emit only the filtered event type (or use CYN_EVENT_ANY)");
            }
        }
    }
    return r;
}

GraphValidationResult validateSystem(const VfxSystem& system, const VfxLimits& limits) {
    CYN_TRACE_SCOPE("CyNebyr.validateSystem");
    GraphValidationResult r;
    const auto& emitters = system.emitters();
    for (u32 i = 0; i < emitters.size(); ++i) {
        GraphValidationResult er = validateEmitter(emitters[i], &system, static_cast<i32>(i), limits);
        r.diagnostics.insert(r.diagnostics.end(), er.diagnostics.begin(), er.diagnostics.end());
        r.layouts.push_back(er.layouts.front());
        for (u32 j = 0; j < i; ++j) {
            if (emitters[j].name == emitters[i].name) {
                add(r, DiagnosticSeverity::Error, static_cast<i32>(i), -1, "duplicate-emitter",
                    "duplicate emitter name '" + emitters[i].name + "'");
            }
        }
    }
    // Event graph cycles (child -> parent edges).
    std::vector<i32> parentOf(emitters.size(), -1);
    for (u32 i = 0; i < emitters.size(); ++i) {
        if (const SpawnFromEvents* sfe = emitters[i].graph.find<SpawnFromEvents>()) {
            parentOf[i] = system.emitterIndex(sfe->sourceEmitter);
        }
    }
    for (u32 i = 0; i < emitters.size(); ++i) {
        i32 cur = parentOf[i];
        u32 steps = 0;
        while (cur >= 0 && steps <= emitters.size()) {
            if (static_cast<u32>(cur) == i) {
                add(r, DiagnosticSeverity::Error, static_cast<i32>(i), -1, "event-cycle",
                    "emitter '" + emitters[i].name + "' is part of a SpawnFromEvents cycle");
                break;
            }
            cur = parentOf[static_cast<u32>(cur)];
            ++steps;
        }
    }
    checkSystemSizes(system, limits, r);
    for (const ExposedParam& p : system.params()) {
        requireFinite(finite(p.value), p.name, -1, -1, [&] { return "effect '" + system.name() + "' parameter"; }, r);
    }
    for (const FluidGridDesc& f : system.fluids()) {
        checkFluidSettings(f, r);
        if (!f.validGrid()) {
            add(r, DiagnosticSeverity::Error, -1, -1, "fluid-grid", "fluid '" + f.name + "': invalid dimensions / cell size");
        }
        if (f.sources.size() > gpu::CYN_FLUID_MAX_SOURCES) {
            add(r, DiagnosticSeverity::Error, -1, -1, "fluid-sources", "fluid '" + f.name + "': more than 16 sources");
        }
        if (f.jacobiIterations == 0) {
            add(r, DiagnosticSeverity::Warning, -1, -1, "fluid-pressure", "fluid '" + f.name + "': no pressure iterations (compressible)");
        }
    }
    for (const ParamBinding& b : system.bindings()) {
        const VfxEmitter* e = system.findEmitter(b.emitter);
        Vec4 tmp;
        if (e == nullptr || b.moduleIndex >= e->graph.size() || !getModuleField(e->graph[b.moduleIndex], b.field, tmp)) {
            add(r, DiagnosticSeverity::Error, -1, -1, "bad-binding", "parameter binding '" + b.param + "' targets a missing field");
        }
    }
    return r;
}

} // namespace cynebyr
