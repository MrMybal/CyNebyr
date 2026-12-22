#include "../core/Trace.h"
// Graph -> specialised Slang compute shader generator.
//
// The emitted code mirrors CpuParticleSim operation-for-operation (same module order, same
// formulas, same PRNG streams) so the GPU simulation matches the CPU reference.

#include "cynebyr/compiler/SlangCodegen.h"
#include "../core/Prelude.h"

#include "cynebyr/core/Hash.h"
#include "cynebyr/core/Version.h"

#include <cstdio>
#include <sstream>

namespace cynebyr {
namespace {

struct Src {
    std::string text;
    int indent = 0;
    Src& line(const std::string& s = {}) {
        if (!s.empty()) {
            text.append(static_cast<std::size_t>(indent) * 4, ' ');
            text += s;
        }
        text += '\n';
        return *this;
    }
    Src& open(const std::string& s) {
        line(s);
        line("{");
        ++indent;
        return *this;
    }
    Src& close(const std::string& suffix = {}) {
        --indent;
        line("}" + suffix);
        return *this;
    }
};

std::string u(u32 v) { return std::to_string(v) + "u"; }

std::string hex64(u64 v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%016llx", static_cast<unsigned long long>(v));
    return buf;
}

std::string streamConst(AttributeId id) {
    std::string n(attributeInfo(id).name);
    std::string up;
    for (std::size_t i = 0; i < n.size(); ++i) {
        const char c = n[i];
        if (i > 0 && c >= 'A' && c <= 'Z') {
            up += '_';
        }
        up += static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
    }
    return "CYN_STREAM_" + up;
}

// Accessors for parameter slots of a module.
struct ParamRef {
    const ParamLayout& layout;
    u32 module;
    [[nodiscard]] u32 slot(std::string_view field) const {
        const ParamSlot* s = layout.find(module, field);
        return s != nullptr ? s->slot : 0u;
    }
    [[nodiscard]] std::string f(std::string_view field) const { return "cynP(" + u(slot(field)) + ").x"; }
    [[nodiscard]] std::string v3(std::string_view field) const { return "cynP(" + u(slot(field)) + ").xyz"; }
    [[nodiscard]] std::string v4(std::string_view field) const { return "cynP(" + u(slot(field)) + ")"; }
    [[nodiscard]] std::string ui(std::string_view field) const { return "cynParamU(" + u(slot(field)) + ")"; }
};

struct Features {
    bool aux = false;
    bool events = false;
    bool eventsIn = false;
    bool fluid = false;
    bool render = false;
    bool depth = false;
    bool normals = false;
    bool hiz = false;
    bool rayQuery = false;
    bool mesh = false;
    bool lights = false;
    bool ribbons = false;
    bool sprite = false;
};

} // namespace

bool GeneratedEmitterShader::hasEntryPoint(std::string_view name) const noexcept {
    for (const ShaderEntryPoint& e : entryPoints) {
        if (e.name == name) {
            return true;
        }
    }
    return false;
}

bool GeneratedEmitterShader::hasBinding(u32 binding) const noexcept {
    for (const ShaderBinding& b : bindings) {
        if (b.binding == binding) {
            return true;
        }
    }
    return false;
}

Status SlangCodegen::generate(const VfxEmitter& e, const VfxSystem* system, i32 emitterIndex,
                              GeneratedEmitterShader& out) const {
    CYN_TRACE_SCOPE("CyNebyr.SlangCodegen.generate");
    out = GeneratedEmitterShader{};
    out.emitterName = e.name;
    out.validation = validateEmitter(e, system, emitterIndex, options_.limits);
    if (!out.validation.ok()) {
        CYN_TRACE_LOG(Error, "CyNebyr.Graph", "Shader generation rejected an invalid emitter graph");
        return Status::error(StatusCode::ValidationFailed, out.validation.format());
    }
    const AttributeLayout layout = out.validation.layouts.front();
    out.layout = layout;
    out.params = buildParamLayout(e);
    out.topologyHash = computeTopologyHash(e);
    out.eventCapacity = eventBufferCapacity(e);
    const ParamLayout& pl = out.params;
    const std::vector<u32> order = e.graph.executionOrder();

    // ---- feature detection ----
    Features ft;
    const EmitEventOnSpawn* onSpawn = nullptr;
    const EmitEventOnDeath* onDeath = nullptr;
    const EmitEventOnCollision* onCollision = nullptr;
    u32 onSpawnIdx = 0;
    u32 onDeathIdx = 0;
    u32 onCollisionIdx = 0;
    i32 ribbonInitIdx = -1;
    for (u32 i = 0; i < e.graph.size(); ++i) {
        const VfxModule& m = e.graph[i];
        switch (moduleType(m)) {
        case ModuleType::InitMeshSurface:
        case ModuleType::VectorField: ft.aux = true; break;
        case ModuleType::SpawnFromEvents: ft.eventsIn = true; break;
        case ModuleType::SampleFluidVelocity: ft.fluid = true; break;
        case ModuleType::DepthCollision:
        case ModuleType::PhysicsCollision:
            ft.depth = true;
            ft.normals = options_.depthCollisionUsesGBufferNormals;
            ft.hiz = options_.depthCollisionUsesHiZ;
            break;
        case ModuleType::RayQueryCollision: ft.rayQuery = true; break;
        case ModuleType::EmitEventOnSpawn:
            ft.events = true;
            onSpawn = &std::get<EmitEventOnSpawn>(m);
            onSpawnIdx = i;
            break;
        case ModuleType::EmitEventOnDeath:
            ft.events = true;
            onDeath = &std::get<EmitEventOnDeath>(m);
            onDeathIdx = i;
            break;
        case ModuleType::EmitEventOnCollision:
            ft.events = true;
            onCollision = &std::get<EmitEventOnCollision>(m);
            onCollisionIdx = i;
            break;
        case ModuleType::InitRibbon: ribbonInitIdx = static_cast<i32>(i); break;
        case ModuleType::BindSprite:
            if (options_.emitRenderEntryPoints) {
                ft.sprite = ft.render = ft.depth = true;
            }
            break;
        case ModuleType::BindRibbon:
            ft.ribbons = true;
            if (options_.emitRenderEntryPoints) {
                ft.render = ft.depth = true;
            }
            break;
        case ModuleType::BindMesh:
            ft.mesh = true;
            ft.render = true; // MeshParticleRender helpers reference gRender
            break;
        case ModuleType::BindLight: ft.lights = true; break;
        default: break;
        }
        const RenderType rt = renderTypeOf(moduleType(m));
        if (rt != RenderType::None && out.renderTypeCount < 5) {
            out.renderTypes[out.renderTypeCount++] = rt;
        }
    }

    Src s;
    // ---- header ----
    s.line("// =============================================================================================");
    s.line("// CyNebyr SlangCodegen " + std::string(kVersionString) + " -- GENERATED FILE, DO NOT EDIT");
    s.line("// Topology hash: " + hex64(out.topologyHash));
    s.line("// SoA streams  : " + std::to_string(layout.streamCount()) + " x 32-bit (" +
           std::to_string(layout.bytesPerParticle()) + " bytes / particle)");
    s.line("// Param slots  : " + std::to_string(pl.slotCount) + " float4 (hot-reloadable), aux " +
           std::to_string(pl.auxCount) + " float4");
    s.line("// =============================================================================================");
    s.line("#define CYN_BINDLESS " +
           std::string(options_.bindingModel == ShaderBindingModel::CyveylBindless ? "1" : "0"));
    s.line("#define CYN_USE_AUX " + std::string(ft.aux ? "1" : "0"));
    s.line("#define CYN_USE_EVENTS " + std::string(ft.events ? "1" : "0"));
    s.line("#define CYN_USE_EVENTS_IN " + std::string(ft.eventsIn ? "1" : "0"));
    s.line("#define CYN_USE_FLUID " + std::string(ft.fluid ? "1" : "0"));
    s.line("#define CYN_USE_RENDER " + std::string(ft.render ? "1" : "0"));
    s.line("#define CYN_USE_DEPTH " + std::string(ft.depth ? "1" : "0"));
    s.line("#define CYN_USE_NORMALS " + std::string(ft.normals ? "1" : "0"));
    s.line("#define CYN_USE_HIZ " + std::string(ft.hiz ? "1" : "0"));
    s.line("#define CYN_USE_RAYQUERY " + std::string(ft.rayQuery ? "1" : "0"));
    s.line("#define CYN_USE_MESH " + std::string(ft.mesh ? "1" : "0"));
    s.line("#define CYN_USE_LIGHTS " + std::string(ft.lights ? "1" : "0"));
    s.line();
    s.line("#include \"cynebyr/CyNebyrShared.slang\"");
    s.line("#include \"cynebyr/ParticleRuntime.slang\"");
    s.line("#include \"cynebyr/ForcesAndNoise.slang\"");
    s.line("#include \"cynebyr/GpuCollisions.slang\"");
    s.line("#include \"cynebyr/GpuEvents.slang\"");
    if (ft.sprite) {
        s.line("#include \"cynebyr/SpriteRender.slang\"");
    }
    if (ft.ribbons) {
        s.line("#include \"cynebyr/RibbonBuilder.slang\"");
    }
    if (ft.mesh || ft.lights) {
        s.line("#include \"cynebyr/MeshParticleRender.slang\"");
    }
    s.line();

    // ---- layout ----
    s.line("// ---- Minimal SoA layout --------------------------------------------------------------------");
    for (const AttributeInfo& info : kAttributeInfos) {
        if (layout.has(info.id)) {
            s.line("static const uint " + streamConst(info.id) + " = " + u(layout.stream(info.id)) + ";");
        }
    }
    s.line("static const uint CYN_STREAM_COUNT = " + u(layout.streamCount()) + ";");
    s.line();
    if (options_.emitComments) {
        s.line("// ---- Parameter slots (gParams) ---------------------------------------------------------------");
        for (const ParamSlot& p : pl.slots) {
            s.line("// [" + std::to_string(p.slot) + "] " + std::string(moduleName(e.graph[p.moduleIndex])) + "#" +
                   std::to_string(p.moduleIndex) + "." + p.field);
        }
        s.line();
    }

    // ---- particle struct / load / store ----
    const bool hasColor = layout.has(AttributeId::Color);
    const bool hasSize = layout.has(AttributeId::Size);
    const bool hasScale = layout.has(AttributeId::SizeScale);
    const bool hasRot = layout.has(AttributeId::Rotation);
    const bool hasRate = layout.has(AttributeId::RotationRate);
    const bool hasRibbon = layout.has(AttributeId::RibbonId);
    s.open("struct Particle");
    s.line("float3 position;");
    s.line("float3 velocity;");
    s.line("float age;");
    s.line("float lifetime;");
    s.line("uint id;");
    if (hasColor) s.line("float4 color;");
    if (hasSize) s.line("float size;");
    if (hasScale) s.line("float sizeScale;");
    if (hasRot) s.line("float rotation;");
    if (hasRate) s.line("float rotationRate;");
    if (hasRibbon) s.line("uint ribbonId;");
    s.close(";");
    s.line();
    s.open("Particle cynLoadParticle(uint slot)");
    s.line("Particle p;");
    s.line("p.position = cynLoad3(CYN_STREAM_POSITION, slot);");
    s.line("p.velocity = cynLoad3(CYN_STREAM_VELOCITY, slot);");
    s.line("p.age = cynLoadF(CYN_STREAM_AGE, slot);");
    s.line("p.lifetime = cynLoadF(CYN_STREAM_LIFETIME, slot);");
    s.line("p.id = cynLoadU(CYN_STREAM_PARTICLE_ID, slot);");
    if (hasColor) s.line("p.color = cynLoad4(CYN_STREAM_COLOR, slot);");
    if (hasSize) s.line("p.size = cynLoadF(CYN_STREAM_SIZE, slot);");
    if (hasScale) s.line("p.sizeScale = cynLoadF(CYN_STREAM_SIZE_SCALE, slot);");
    if (hasRot) s.line("p.rotation = cynLoadF(CYN_STREAM_ROTATION, slot);");
    if (hasRate) s.line("p.rotationRate = cynLoadF(CYN_STREAM_ROTATION_RATE, slot);");
    if (hasRibbon) s.line("p.ribbonId = cynLoadU(CYN_STREAM_RIBBON_ID, slot);");
    s.line("return p;");
    s.close();
    s.line();
    s.open("void cynStoreParticle(uint slot, Particle p)");
    s.line("cynStore3(CYN_STREAM_POSITION, slot, p.position);");
    s.line("cynStore3(CYN_STREAM_VELOCITY, slot, p.velocity);");
    s.line("cynStoreF(CYN_STREAM_AGE, slot, p.age);");
    s.line("cynStoreF(CYN_STREAM_LIFETIME, slot, p.lifetime);");
    s.line("cynStoreU(CYN_STREAM_PARTICLE_ID, slot, p.id);");
    if (hasColor) s.line("cynStore4(CYN_STREAM_COLOR, slot, p.color);");
    if (hasSize) s.line("cynStoreF(CYN_STREAM_SIZE, slot, p.size);");
    if (hasScale) s.line("cynStoreF(CYN_STREAM_SIZE_SCALE, slot, p.sizeScale);");
    if (hasRot) s.line("cynStoreF(CYN_STREAM_ROTATION, slot, p.rotation);");
    if (hasRate) s.line("cynStoreF(CYN_STREAM_ROTATION_RATE, slot, p.rotationRate);");
    if (hasRibbon) s.line("cynStoreU(CYN_STREAM_RIBBON_ID, slot, p.ribbonId);");
    s.close();
    s.line();

    // ---- Init modules ----
    s.open("Particle cynInitParticle(uint id, float3 origin, float3 inheritVelocity)");
    s.line("uint seed = gFrame.emitter.x;");
    s.line("Particle p;");
    s.line("p.position = origin;");
    s.line("p.velocity = inheritVelocity;");
    s.line("p.age = 0.0;");
    s.line("p.lifetime = 1.0;");
    s.line("p.id = id;");
    if (hasColor) s.line("p.color = float4(1.0, 1.0, 1.0, 1.0);");
    if (hasSize) s.line("p.size = CYN_DEFAULT_PARTICLE_SIZE;");
    if (hasScale) s.line("p.sizeScale = 1.0;");
    if (hasRot) s.line("p.rotation = 0.0;");
    if (hasRate) s.line("p.rotationRate = 0.0;");
    if (hasRibbon) s.line("p.ribbonId = 0u;");
    for (const u32 i : order) {
        const VfxModule& m = e.graph[i];
        if (moduleStage(m) != ModuleStage::Init) {
            continue;
        }
        const ParamRef P{pl, i};
        const std::string mi = u(i);
        auto rng = [&](u32 k) { return "cynRng(seed, id, " + mi + ", " + u(k) + ")"; };
        s.open("// " + std::string(moduleName(m)) + "#" + std::to_string(i));
        switch (moduleType(m)) {
        case ModuleType::InitSphere:
            s.line("float u = " + rng(0) + " * 2.0 - 1.0;");
            s.line("float phi = " + rng(1) + " * CYN_TWO_PI;");
            s.line("float sq = sqrt(max(0.0, 1.0 - u * u));");
            s.line("float3 dir = float3(0.0 - u, sq * cos(phi), sq * sin(phi));");
            s.line("float r = " + P.ui("surfaceOnly") + " != 0u ? " + P.f("radius") + " : " + P.f("radius") +
                   " * pow(" + rng(2) + ", 1.0 / 3.0);");
            s.line("p.position = origin + cynToWorld(" + P.v3("center") + ") + cynToWorld(dir * r);");
            s.line("p.velocity = p.velocity + cynToWorld(dir * cynLerp(" + P.f("radialSpeedMin") + ", " + P.f("radialSpeedMax") +
                   ", " + rng(3) + "));");
            break;
        case ModuleType::InitCone:
            s.line("float3 axis = cynNormalizeSafe(" + P.v3("axis") + ");");
            s.line("float cosMax = cos(" + P.f("halfAngle") + ");");
            s.line("float ct = cynLerp(1.0, cosMax, " + rng(0) + ");");
            s.line("float st = sqrt(max(0.0, 1.0 - ct * ct));");
            s.line("float phi = " + rng(1) + " * CYN_TWO_PI;");
            s.line("float3 up = abs(axis.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(0.0, 1.0, 0.0);");
            s.line("float3 t = cynNormalizeSafe(cynCross(axis, up));");
            s.line("float3 b = cynCross(t, axis);");
            s.line("float3 dir = t * (st * cos(phi)) + axis * ct + b * (st * sin(phi));");
            s.line("p.position = origin + cynToWorld(" + P.v3("apex") + ");");
            s.line("p.velocity = p.velocity + cynToWorld(dir * cynLerp(" + P.f("speedMin") + ", " + P.f("speedMax") + ", " +
                   rng(2) + "));");
            break;
        case ModuleType::InitBox:
            s.line("float3 r = float3(0.0 - (" + rng(2) + " * 2.0 - 1.0), " + rng(0) + " * 2.0 - 1.0, " + rng(1) +
                   " * 2.0 - 1.0);");
            s.line("p.position = origin + cynToWorld(" + P.v3("center") + ") + cynToWorld(r * " + P.v3("extents") + ");");
            break;
        case ModuleType::InitMeshSurface: {
            const u32 slot = P.slot("triangles");
            s.line("uint auxBase = asuint(cynP(" + u(slot) + ").x);");
            s.line("uint tris = asuint(cynP(" + u(slot) + ").y);");
            s.open("if (tris > 0u)");
            s.line("float r0 = " + rng(0) + ";");
            s.line("uint lo = 0u;");
            s.line("uint hi = tris - 1u;");
            s.open("while (lo < hi)");
            s.line("uint mid = (lo + hi) / 2u;");
            s.line("if (gAux[auxBase + mid * 3u].w > r0) hi = mid; else lo = mid + 1u;");
            s.close();
            s.line("float r1 = " + rng(1) + ";");
            s.line("float r2 = " + rng(2) + ";");
            s.line("if (r1 + r2 > 1.0) { r1 = 1.0 - r1; r2 = 1.0 - r2; }");
            s.line("float3 a = gAux[auxBase + lo * 3u].xyz;");
            s.line("float3 b = gAux[auxBase + lo * 3u + 1u].xyz;");
            s.line("float3 c = gAux[auxBase + lo * 3u + 2u].xyz;");
            s.line("p.position = origin + cynToWorld(a) + cynToWorld((c - a) * r1) + cynToWorld((b - a) * r2);");
            s.line("p.velocity = p.velocity + cynToWorld(cynNormalizeSafe(cynCross(b - a, c - a)) * " + P.f("normalSpeed") + ");");
            s.close();
            break;
        }
        case ModuleType::InitVelocity:
            s.line("float3 r = float3(0.0 - (" + rng(2) + " * 2.0 - 1.0), " + rng(0) + " * 2.0 - 1.0, " + rng(1) +
                   " * 2.0 - 1.0);");
            s.line("p.velocity = p.velocity + cynToWorld(" + P.v3("velocity") + ") + cynToWorld(r * " + P.v3("randomness") + ");");
            break;
        case ModuleType::InitLifetime:
            s.line("p.lifetime = cynLerp(" + P.f("min") + ", " + P.f("max") + ", " + rng(0) + ");");
            break;
        case ModuleType::InitColor:
            s.line("p.color = cynLerp4(" + P.v4("colorA") + ", " + P.v4("colorB") + ", " + rng(0) + ");");
            break;
        case ModuleType::InitSize:
            s.line("p.size = cynLerp(" + P.f("min") + ", " + P.f("max") + ", " + rng(0) + ");");
            break;
        case ModuleType::InitRotation:
            if (hasRot) s.line("p.rotation = cynLerp(" + P.f("angleMin") + ", " + P.f("angleMax") + ", " + rng(0) + ");");
            if (hasRate) s.line("p.rotationRate = cynLerp(" + P.f("rateMin") + ", " + P.f("rateMax") + ", " + rng(1) + ");");
            break;
        case ModuleType::InitRibbon:
            s.line("uint rc = " + P.ui("ribbonCount") + ";");
            s.line("p.ribbonId = rc > 1u ? id % rc : 0u;");
            break;
        default: break;
        }
        s.close();
    }
    if (hasSize) s.line("p.size = p.size * cynScale();");
    s.line("return p;");
    s.close();
    s.line();

    // ---- Update + collision + death ----
    s.open("bool cynUpdateParticle(inout Particle p, inout CynCollision col)");
    s.line("float dt = gFrame.time.x;");
    s.line("float time = gFrame.time.y;");
    s.line("p.position = p.position - gFrame.originShift.xyz; // floating origin rebase");
    s.line("p.position = cynFollow(p.position); // the effect turned, its particles with it");
    s.line("p.velocity = cynFollow(p.velocity);");
    if (hasSize) s.line("p.size = p.size * cynGrowth();");
    s.line("p.age = p.age + dt;");
    s.line("float3 simPosition = p.position;");
    s.line("float3 simVelocity = p.velocity;");
    s.line("p.position = cynToModules(p.position);");
    s.line("p.velocity = cynToModules(p.velocity);");
    s.line("float3 formerVelocity = p.velocity;");
    for (const u32 i : order) {
        const VfxModule& m = e.graph[i];
        if (moduleStage(m) != ModuleStage::Update || moduleType(m) == ModuleType::KillBox) {
            continue;
        }
        const ParamRef P{pl, i};
        s.open("// " + std::string(moduleName(m)) + "#" + std::to_string(i));
        switch (moduleType(m)) {
        case ModuleType::Gravity:
            s.line("p.velocity = cynAccelerate(p.velocity, cynOfWorld(" + P.v3("acceleration") + "), dt);");
            break;
        case ModuleType::Drag:
            s.line("p.velocity = cynDrag(p.velocity, cynOfWorld(" + P.v3("wind") + "), cynClamp01(" + P.f("coefficient") + " * dt));");
            break;
        case ModuleType::CurlNoise3D:
            s.line("float sdt = " + P.f("strength") + " * cynFreeScale() * dt;");
            s.line("float3 sc = " + P.v3("scroll") + " * time;");
            s.line("float fq = " + P.f("frequency") + " / cynFreeScale();");
            s.line("float3 q = float3(p.position.x * fq + sc.x, p.position.y * fq + sc.y, p.position.z * fq + sc.z);");
            s.line("float3 cv = cynCurlWorld(q);");
            s.line("p.velocity = float3(p.velocity.x + cv.x * sdt, p.velocity.y + cv.y * sdt, p.velocity.z + cv.z * sdt);");
            break;
        case ModuleType::Vortex:
            s.line("p.velocity = cynVortex(p.position, p.velocity, " + P.v3("center") + " + gFrame.worldToSim.xyz, " + P.v3("axis") + ", " +
                   P.f("strength") + " * dt, " + P.f("pull") + " * dt);");
            break;
        case ModuleType::PointAttractor:
            s.line("float rr = " + P.f("radius") + ";");
            s.line("p.velocity = cynAttract(p.position, p.velocity, " + P.v3("position") + " + gFrame.worldToSim.xyz, " + P.f("strength") +
                   " * dt, rr * rr, " + P.f("epsilon") + ");");
            break;
        case ModuleType::VectorField: {
            const u32 slot = P.slot("field");
            s.line("uint4 h = asuint(cynP(" + u(slot) + "));");
            s.line("float sdt = " + P.f("strength") + " * dt;");
            s.line("float3 uv = cynSampleVectorField(h.x, h.yzw, cynP(" + u(slot + 1) + ").xyz, cynP(" + u(slot + 2) +
                   ").xyz, p.position - gFrame.worldToSim.xyz);");
            s.line("p.velocity = float3(p.velocity.x + uv.x * sdt, p.velocity.y + uv.y * sdt, p.velocity.z + uv.z * sdt);");
            break;
        }
        case ModuleType::SampleFluidVelocity: {
            const u32 slot = P.slot("_fluidGrid");
            s.open("if ((gFrame.emitter.z & CYN_FRAME_FLAG_FLUID_VALID) != 0u)");
            s.line("float3 at = p.position - gFrame.systemToSim.xyz;");
            s.line("float3 uf = cynSampleFluidVelocity(asuint(cynP(" + u(slot) + ")), cynP(" + u(slot + 1) + ").w, cynP(" +
                   u(slot + 1) + ").xyz, cynPlacedModules() ? at : cynToEffect(at));");
            s.line("uf = cynPlacedModules() ? uf : cynToWorld(uf);");
            s.line("float k = cynClamp01(" + P.f("strength") + " * dt);");
            s.line("p.velocity = float3(p.velocity.x + (uf.x - p.velocity.x) * k, p.velocity.y + (uf.y - p.velocity.y) * k, "
                   "p.velocity.z + (uf.z - p.velocity.z) * k);");
            s.close();
            break;
        }
        case ModuleType::UpdateRotation:
            if (hasRot && hasRate) {
                s.line("p.rotation = p.rotation + p.rotationRate * dt;");
            }
            break;
        case ModuleType::CurveSizeOverLife:
            s.line("p.sizeScale = cynEvalCurve(" + u(P.slot("curve")) + ", " +
                   u(std::get<CurveSizeOverLife>(m).curve.keyCount) + ", p.age / p.lifetime);");
            break;
        case ModuleType::GradientColorOverLife:
            s.line("float4 g = cynEvalGradient(" + u(P.slot("gradient")) + ", " +
                   u(std::get<GradientColorOverLife>(m).gradient.keyCount) + ", p.age / p.lifetime);");
            s.line("p.color = g * " + P.v4("multiplier") + ";");
            break;
        default: break;
        }
        s.close();
    }
    s.line("p.position = simPosition;");
    s.line("p.velocity = cynPlacedModules() ? simVelocity + cynToWorld(p.velocity - formerVelocity) : p.velocity;");
    if (e.graph.hasType(ModuleType::RayQueryCollision)) {
        s.line("float3 from = p.position;");
    }
    s.line("p.position = float3(p.position.x + p.velocity.x * dt, p.position.y + p.velocity.y * dt, p.position.z + p.velocity.z * dt);");
    bool anyCollision = false;
    for (const u32 i : order) {
        anyCollision = anyCollision || moduleStage(e.graph[i]) == ModuleStage::Collision;
    }
    if (anyCollision) {
        s.open("if ((gFrame.emitter.z & CYN_FRAME_FLAG_COLLISIONS) != 0u)");
        for (const u32 i : order) {
            const VfxModule& m = e.graph[i];
            if (moduleStage(m) != ModuleStage::Collision) {
                continue;
            }
            const ParamRef P{pl, i};
            s.line("// " + std::string(moduleName(m)) + "#" + std::to_string(i));
            switch (moduleType(m)) {
            case ModuleType::PlaneCollision:
                s.line("float3 planeNormal" + u(i) + " = cynPlacedModules() ? cynRotate(gFrame.rotation, " + P.v3("normal") + ") : " +
                       P.v3("normal") + ";");
                s.line("cynPlaneCollide(p.position, p.velocity, planeNormal" + u(i) + ", " + P.f("offset") +
                       " * (cynPlacedModules() ? cynScale() : 1.0) - dot(gFrame.worldToSim.xyz, planeNormal" + u(i) + "), " +
                       P.f("radius") + " * cynScale(), " + P.f("restitution") + ", " + P.f("friction") + ", col);");
                break;
            case ModuleType::DepthCollision:
                s.line("if ((gFrame.emitter.z & CYN_FRAME_FLAG_DEPTH_VALID) != 0u) cynDepthCollide(p.position, p.velocity, dt, " +
                       P.f("restitution") + ", " + P.f("friction") + ", " + P.f("thickness") + ", 0.0, col);");
                break;
            case ModuleType::PhysicsCollision:
                s.line("if ((gFrame.emitter.z & CYN_FRAME_FLAG_DEPTH_VALID) != 0u) cynDepthCollide(p.position, p.velocity, dt, " +
                       P.f("restitution") + ", " + P.f("friction") + ", " + std::to_string(DepthCollision{}.thickness) + ", " +
                       P.f("radius") + " * cynScale(), col);");
                break;
            case ModuleType::RayQueryCollision:
                s.line("if ((gFrame.emitter.z & CYN_FRAME_FLAG_TLAS_VALID) != 0u) cynRayQueryCollide(p.position, from, p.velocity, " +
                       P.f("radius") + " * cynScale(), " + P.f("restitution") + ", " + P.f("friction") + ", col);");
                break;
            default: break;
            }
        }
        s.close();
    }
    s.line("bool dead = p.age >= p.lifetime;");
    for (const u32 i : order) {
        const VfxModule& m = e.graph[i];
        if (moduleType(m) != ModuleType::KillBox) {
            continue;
        }
        const ParamRef P{pl, i};
        s.open("// KillBox#" + std::to_string(i));
        s.line("float3 bmin = " + P.v3("boxMin") + " + gFrame.worldToSim.xyz;");
        s.line("float3 bmax = " + P.v3("boxMax") + " + gFrame.worldToSim.xyz;");
        s.line("float3 at = cynToModules(p.position);");
        s.line("bool inside = at.x >= bmin.x && at.x <= bmax.x && at.y >= bmin.y && at.y <= bmax.y && at.z >= bmin.z && at.z <= bmax.z;");
        s.line("if (inside == (" + P.ui("killInside") + " != 0u)) dead = true;");
        s.close();
    }
    s.line("return dead;");
    s.close();
    s.line();

    // ---- Entry points: simulation ----
    auto entry = [&](const std::string& name, ShaderStage stage, u32 group) {
        out.entryPoints.push_back({name, stage, group});
    };
    s.line("[shader(\"compute\")]");
    s.line("[numthreads(1, 1, 1)]");
    s.open("void csBeginFrame()");
    s.line("cynRuntimeBeginFrame();");
    s.close();
    entry("csBeginFrame", ShaderStage::Compute, 1);
    s.line();

    s.line("[shader(\"compute\")]");
    s.line("[numthreads(64, 1, 1)]");
    s.open("void csUpdate(uint3 tid : SV_DispatchThreadID)");
    s.line("if (tid.x >= cynRuntimeAliveIn()) return;");
    s.line("uint slot = gAliveIn[tid.x];");
    s.open("if ((gFrame.emitter.z & CYN_FRAME_FLAG_CLEAR) != 0u)");
    s.line("cynRuntimeKill(slot);");
    s.line("return;");
    s.close();
    s.line("Particle p = cynLoadParticle(slot);");
    s.line("CynCollision col = cynNoCollision();");
    s.line("bool dead = cynUpdateParticle(p, col);");
    s.open("if ((col.flags & CYN_COLLIDED) != 0u)");
    s.line("CYN_ATOMIC_ADD_NORET(gCounters, CYN_COUNTER_COLLISIONS, 1u);");
    if (onCollision != nullptr) {
        const ParamRef P{pl, onCollisionIdx};
        s.line("if (col.speed >= " + P.f("minImpactSpeed") + " * cynScale()) cynEmitEvent(CYN_EVENT_COLLISION, CYN_COUNTER_EVENTS_COLLISION, " +
               P.ui("maxPerFrame") + ", p.id, p.position, p.age, p.velocity, col.speed, col.normal, p.lifetime);");
    }
    s.close();
    s.open("if (dead)");
    if (onDeath != nullptr) {
        const ParamRef P{pl, onDeathIdx};
        s.line("cynEmitEvent(CYN_EVENT_DEATH, CYN_COUNTER_EVENTS_DEATH, " + P.ui("maxPerFrame") +
               ", p.id, p.position, p.age, p.velocity, length(p.velocity), float3(0.0, 0.0, 0.0), p.lifetime);");
    }
    s.line("cynRuntimeKill(slot);");
    s.close();
    s.open("else");
    s.line("cynStoreParticle(slot, p);");
    s.line("cynRuntimeKeepAlive(slot);");
    s.close();
    s.close();
    entry("csUpdate", ShaderStage::Compute, 64);
    s.line();

    s.line("[shader(\"compute\")]");
    s.line("[numthreads(1, 1, 1)]");
    s.open("void csPrepareSpawn()");
    if (ft.eventsIn) {
        s.line("cynRuntimePrepareSpawn(cynEventSpawnRequest());");
    } else {
        s.line("cynRuntimePrepareSpawn(0u);");
    }
    s.close();
    entry("csPrepareSpawn", ShaderStage::Compute, 1);
    s.line();

    s.line("[shader(\"compute\")]");
    s.line("[numthreads(64, 1, 1)]");
    s.open("void csSpawn(uint3 tid : SV_DispatchThreadID)");
    s.line("uint k = tid.x;");
    s.line("uint spawnable = gCounters[CYN_COUNTER_SPAWNABLE];");
    s.line("if (k >= cynRuntimeSpawnTotal()) return;");
    s.line("uint slot = cynRuntimeSpawnSlot(k);");
    s.line("uint id = gFrame.frame.z + k;");
    s.line("float3 origin = gFrame.emitterOrigin.xyz;");
    s.line("float3 inherit = float3(0.0, 0.0, 0.0);");
    if (ft.eventsIn) {
        s.open("if (k >= spawnable)");
        s.line("uint j = k - spawnable;");
        s.line("GpuVfxEvent ev = gEventsIn[j / max(gFrame.eventSpawn.x, 1u)];");
        s.line("id = gFrame.eventSpawn.w + j;");
        s.line("origin = cynEventFollow(ev.positionAge.xyz) + gFrame.parentToSim.xyz;");
        s.line("inherit = cynEventFollow(ev.velocitySpeed.xyz) * gFrame.eventSpawnParams.x;");
        s.close();
    }
    s.line("Particle p = cynInitParticle(id, origin, inherit);");
    s.line("cynStoreParticle(slot, p);");
    s.line("cynRuntimeKeepAlive(slot);");
    if (onSpawn != nullptr) {
        const ParamRef P{pl, onSpawnIdx};
        s.line("cynEmitEvent(CYN_EVENT_SPAWN, CYN_COUNTER_EVENTS_SPAWN, " + P.ui("maxPerFrame") +
               ", p.id, p.position, p.age, p.velocity, length(p.velocity), float3(0.0, 0.0, 0.0), p.lifetime);");
    }
    s.close();
    entry("csSpawn", ShaderStage::Compute, 64);
    s.line();

    s.line("[shader(\"compute\")]");
    s.line("[numthreads(1, 1, 1)]");
    s.open("void csEndFrame()");
    s.line("cynRuntimeEndFrame(6u);");
    s.close();
    entry("csEndFrame", ShaderStage::Compute, 1);
    s.line();

    // ---- Entry points: renderers ----
    const std::string sizeExpr = std::string(hasSize ? "p.size" : "CYN_DEFAULT_PARTICLE_SIZE * cynScale()") + " * " + (hasScale ? "p.sizeScale" : "1.0");
    const std::string colorExpr = hasColor ? "p.color" : "float4(1.0, 1.0, 1.0, 1.0)";
    const std::string rotExpr = hasRot ? "p.rotation" : "0.0";
    for (u32 i = 0; i < e.graph.size(); ++i) {
        const VfxModule& m = e.graph[i];
        const ParamRef P{pl, i};
        if (moduleType(m) == ModuleType::BindSprite && ft.sprite) {
            s.line("// BindSprite#" + std::to_string(i));
            s.line("[shader(\"vertex\")]");
            s.open("CynSpriteVaryings vsSprite(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)");
            s.line("Particle p = cynLoadParticle(gAliveOut[instanceId]);");
            s.line("return cynBuildSprite(p.position, p.velocity, " + sizeExpr + ", " + rotExpr + ", " + colorExpr +
                   ", p.age / p.lifetime, p.age, vertexId, " + P.ui("flipbookColumns") + ", " + P.ui("flipbookRows") +
                   ", " + P.f("flipbookFps") + ", " + P.ui("velocityAligned") + ");");
            s.close();
            s.line("[shader(\"fragment\")]");
            if (options_.spriteMotionVectors) {
                s.open("CynSpriteTargets fsSprite(CynSpriteVaryings v)");
                s.line("return cynShadeSprite(v, " + P.f("softness") + " * cynScale());");
            } else {
                s.open("float4 fsSprite(CynSpriteVaryings v) : SV_Target0");
                s.line("return cynShadeSprite(v, " + P.f("softness") + " * cynScale()).color;");
            }
            s.close();
            entry("vsSprite", ShaderStage::Vertex, 0);
            entry("fsSprite", ShaderStage::Fragment, 0);
            s.line();
        }
        if (moduleType(m) == ModuleType::BindRibbon) {
            const auto& br = std::get<BindRibbon>(m);
            out.ribbonMaxSegments = br.maxSegments;
            out.ribbonCount = ribbonInitIdx >= 0 ? std::get<InitRibbon>(e.graph[static_cast<u32>(ribbonInitIdx)]).ribbonCount : 1u;
            const std::string rc = ribbonInitIdx >= 0 ? ParamRef{pl, static_cast<u32>(ribbonInitIdx)}.ui("ribbonCount") : "1u";
            const std::string ms = P.ui("maxSegments");
            s.line("// BindRibbon#" + std::to_string(i));
            s.line("[shader(\"compute\")]");
            s.line("[numthreads(64, 1, 1)]");
            s.open("void csRibbonClear(uint3 tid : SV_DispatchThreadID)");
            s.line("cynRibbonClear(tid.x, " + rc + ", " + ms + ");");
            s.close();
            s.line("[shader(\"compute\")]");
            s.line("[numthreads(64, 1, 1)]");
            s.open("void csRibbonScatter(uint3 tid : SV_DispatchThreadID)");
            s.line("if (tid.x >= cynRuntimeAliveOut()) return;");
            s.line("uint slot = gAliveOut[tid.x];");
            s.line("Particle p = cynLoadParticle(slot);");
            s.line("cynRibbonScatter(slot, p.id, " + std::string(hasRibbon ? "p.ribbonId" : "0u") + ", " + rc + ", " + ms + ");");
            s.close();
            s.line("[shader(\"compute\")]");
            s.line("[numthreads(64, 1, 1)]");
            s.open("void csRibbonBuild(uint3 tid : SV_DispatchThreadID)");
            s.line("uint ms = " + ms + ";");
            s.line("uint r = tid.x / ms;");
            s.line("uint k = tid.x % ms;");
            s.line("if (r >= " + rc + ") return;");
            s.line("uint at;");
            s.line("uint slot = cynRibbonPointBefore(r, k, ms, at);");
            s.line("uint vertexBase = (r * ms + k) * 2u;");
            s.open("if (slot == 0xFFFFFFFFu)");
            s.line("cynRibbonWritePair(vertexBase, float3(0.0, 0.0, 0.0), float3(0.0, 1.0, 0.0), 0.0, 0.0, float4(0.0, 0.0, 0.0, 0.0), r, false);");
            s.line("return;");
            s.close();
            s.line("uint unused;");
            s.line("uint prevSlot = at > 0u ? cynRibbonPointBefore(r, at - 1u, ms, unused) : 0xFFFFFFFFu;");
            s.line("uint nextSlot = cynRibbonPointAfter(r, k, ms);");
            s.line("Particle p = cynLoadParticle(slot);");
            s.line("float3 prev = prevSlot != 0xFFFFFFFFu ? cynLoad3(CYN_STREAM_POSITION, prevSlot) : p.position;");
            s.line("float3 next = nextSlot != 0xFFFFFFFFu ? cynLoad3(CYN_STREAM_POSITION, nextSlot) : p.position;");
            s.line("float halfWidth = " + P.f("width") + " * " + sizeExpr + " * 0.5;");
            s.line("cynRibbonWritePair(vertexBase, p.position + gFrame.simToCamera.xyz, cynNormalizeSafe(next - prev), halfWidth, cynRibbonU(r, at, ms, " +
                   P.f("uvTiling") + "), " + colorExpr + ", r, true);");
            s.close();
            if (options_.emitRenderEntryPoints) {
                s.line("[shader(\"vertex\")]");
                s.open("CynRibbonVaryings vsRibbon(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)");
                s.line("return cynRibbonVertex(vertexId, instanceId, " + rc + ", " + ms + ");");
                s.close();
                s.line("[shader(\"fragment\")]");
                s.open("float4 fsRibbon(CynRibbonVaryings v) : SV_Target0");
                s.line("return cynShadeRibbon(v);");
                s.close();
                entry("vsRibbon", ShaderStage::Vertex, 0);
                entry("fsRibbon", ShaderStage::Fragment, 0);
            }
            entry("csRibbonClear", ShaderStage::Compute, 64);
            entry("csRibbonScatter", ShaderStage::Compute, 64);
            entry("csRibbonBuild", ShaderStage::Compute, 64);
            s.line();
        }
        if (moduleType(m) == ModuleType::BindMesh) {
            s.line("// BindMesh#" + std::to_string(i));
            if (options_.emitRenderEntryPoints) {
                s.line("[shader(\"vertex\")]");
                s.open("CynMeshVaryings vsMesh(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)");
                s.line("Particle p = cynLoadParticle(gAliveOut[instanceId]);");
                s.line("return cynBuildMeshVertex(vertexId, p.position, p.velocity, " + rotExpr + ", " + P.f("scale") + " * " +
                       sizeExpr + ", " + colorExpr + ");");
                s.close();
                s.line("[shader(\"fragment\")]");
                s.open("float4 fsMesh(CynMeshVaryings v) : SV_Target0");
                s.line("return cynShadeMesh(v);");
                s.close();
                entry("vsMesh", ShaderStage::Vertex, 0);
                entry("fsMesh", ShaderStage::Fragment, 0);
            }
            s.line("[shader(\"compute\")]");
            s.line("[numthreads(64, 1, 1)]");
            s.open("void csExportTlasInstances(uint3 tid : SV_DispatchThreadID)");
            s.line("if (" + P.ui("exportToTlas") + " == 0u || tid.x >= cynRuntimeAliveOut()) return;");
            s.line("uint slot = gAliveOut[tid.x];");
            s.line("Particle p = cynLoadParticle(slot);");
            s.line("cynExportTlasInstance(p.position, p.velocity, " + rotExpr + ", " + P.f("scale") + " * " + sizeExpr +
                   ", p.id, " + P.ui("blasLow") + ", " + P.ui("blasHigh") + ", gFrame.frame.w);");
            s.close();
            entry("csExportTlasInstances", ShaderStage::Compute, 64);
            s.line();
        }
        if (moduleType(m) == ModuleType::BindLight) {
            s.line("// BindLight#" + std::to_string(i) + " -> Cyveyl ReSTIR DI light list");
            s.line("[shader(\"compute\")]");
            s.line("[numthreads(64, 1, 1)]");
            s.open("void csExportLights(uint3 tid : SV_DispatchThreadID)");
            s.line("if (tid.x >= cynRuntimeAliveOut()) return;");
            s.line("Particle p = cynLoadParticle(gAliveOut[tid.x]);");
            s.line("float4 c = " + colorExpr + ";");
            s.line("cynExportLight(p.position, " + sizeExpr + " * " + P.f("radiusScale") + ", c.rgb, " + P.f("intensity") +
                   " * c.a, " + P.ui("maxLights") + ");");
            s.close();
            entry("csExportLights", ShaderStage::Compute, 64);
            s.line();
        }
    }

    // ---- bindings ----
    auto bind = [&](u32 b, const char* name, ShaderBindingKind k) { out.bindings.push_back({b, name, k}); };
    bind(gpu::CYN_BINDING_FRAME, "gFrame", ShaderBindingKind::UniformBuffer);
    bind(gpu::CYN_BINDING_ATTRIBUTES, "gAttributes", ShaderBindingKind::StorageBuffer);
    bind(gpu::CYN_BINDING_COUNTERS, "gCounters", ShaderBindingKind::StorageBuffer);
    bind(gpu::CYN_BINDING_ALIVE_IN, "gAliveIn", ShaderBindingKind::StorageBuffer);
    bind(gpu::CYN_BINDING_ALIVE_OUT, "gAliveOut", ShaderBindingKind::StorageBuffer);
    bind(gpu::CYN_BINDING_DEAD_LIST, "gDeadList", ShaderBindingKind::StorageBuffer);
    bind(gpu::CYN_BINDING_PARAMS, "gParams", ShaderBindingKind::ReadOnlyStorageBuffer);
    bind(gpu::CYN_BINDING_INDIRECT, "gIndirect", ShaderBindingKind::StorageBuffer);
    if (ft.aux) bind(gpu::CYN_BINDING_AUX, "gAux", ShaderBindingKind::ReadOnlyStorageBuffer);
    if (ft.events) bind(gpu::CYN_BINDING_EVENTS_OUT, "gEventsOut", ShaderBindingKind::StorageBuffer);
    if (ft.eventsIn) {
        bind(gpu::CYN_BINDING_EVENTS_IN, "gEventsIn", ShaderBindingKind::ReadOnlyStorageBuffer);
        bind(gpu::CYN_BINDING_EVENTS_IN_COUNT, "gEventsInCounters", ShaderBindingKind::ReadOnlyStorageBuffer);
    }
    if (ft.fluid) bind(gpu::CYN_BINDING_FLUID_VELOCITY, "gFluidVelocity", ShaderBindingKind::ReadOnlyStorageBuffer);
    if (ft.depth) bind(gpu::CYN_BINDING_DEPTH, "gDepth", ShaderBindingKind::SampledImage);
    if (ft.normals) bind(gpu::CYN_BINDING_NORMALS, "gNormals", ShaderBindingKind::SampledImage);
    if (ft.rayQuery) {
        bind(gpu::CYN_BINDING_TLAS, "gTlas", ShaderBindingKind::AccelerationStructure);
        out.capabilities.push_back("spvRayQueryKHR");
    }
    if (ft.lights) bind(gpu::CYN_BINDING_LIGHTS_OUT, "gLights", ShaderBindingKind::StorageBuffer);
    if (ft.render) bind(gpu::CYN_BINDING_RENDER, "gRender", ShaderBindingKind::UniformBuffer);
    if (ft.hiz) bind(gpu::CYN_BINDING_HIZ, "gHiZ", ShaderBindingKind::SampledImage);
    if (ft.ribbons) {
        bind(gpu::CYN_BINDING_RIBBON_TABLE, "gRibbonTable", ShaderBindingKind::StorageBuffer);
        bind(gpu::CYN_BINDING_RIBBON_HEADS, "gRibbonHeads", ShaderBindingKind::StorageBuffer);
        bind(gpu::CYN_BINDING_RIBBON_VERTICES, "gRibbonVertices", ShaderBindingKind::StorageBuffer);
    }
    if (ft.mesh) {
        bind(gpu::CYN_BINDING_TLAS_INSTANCES, "gTlasInstances", ShaderBindingKind::StorageBuffer);
        bind(gpu::CYN_BINDING_MESH_VERTICES, "gMeshVertices", ShaderBindingKind::ReadOnlyStorageBuffer);
    }
    out.source = std::move(s.text);
    return Status::ok();
}

} // namespace cynebyr
