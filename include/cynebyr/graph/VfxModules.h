#pragma once

// Typed VFX modules (Niagara-style stacks). A VfxEmitter owns an ordered VfxModuleGraph of these
// modules; the very same graph is
//   * evaluated by the CPU SIMD simulator (cpu/CpuParticleSim.h),
//   * compiled into a specialised Slang compute shader (compiler/SlangCodegen.h),
//   * serialised by the .cynebyr codec (runtime/AssetCodec.h).
// Each module exposes its fields through `visitFields(self, visitor)` (static reflection) so that
// parameter packing (GPU uniforms), hot-reload, gameplay bindings and serialisation are generic.

#include "cynebyr/core/Types.h"
#include "cynebyr/graph/AttributeLayout.h"
#include "cynebyr/graph/CurvesAndNoise.h"
#include "cynebyr/shared/GpuEventDesc.h"

#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace cynebyr {

enum class ModuleStage : u8 {
    Spawn = 0,     // how many particles are born this frame (CPU timeline, GPU events)
    Init = 1,      // initial attribute values of newborn particles
    Update = 2,    // forces & per-frame attribute evolution
    Collision = 3, // collision response (planes, depth buffer, ray query, physics engine)
    Event = 4,     // events emitted to IVfxEventSink / GPU event buffers
    Render = 5,    // renderer bindings (sprite, ribbon, mesh, light, volume)
    Count = 6,
};

enum class ModuleType : u16 {
    SpawnRate = 0,
    SpawnBurst,
    SpawnFromEvents,
    InitSphere,
    InitCone,
    InitBox,
    InitMeshSurface,
    InitVelocity,
    InitLifetime,
    InitColor,
    InitSize,
    InitRotation,
    InitRibbon,
    Gravity,
    Drag,
    CurlNoise3D,
    Vortex,
    PointAttractor,
    VectorField,
    SampleFluidVelocity,
    UpdateRotation,
    CurveSizeOverLife,
    GradientColorOverLife,
    KillBox,
    PlaneCollision,
    DepthCollision,
    RayQueryCollision,
    PhysicsCollision,
    EmitEventOnSpawn,
    EmitEventOnDeath,
    EmitEventOnCollision,
    BindSprite,
    BindRibbon,
    BindMesh,
    BindLight,
    BindVolume,
    Count,
};

#define CYN_MODULE(TypeName, StageName, ReadMask, WriteMask)                                                     \
    static constexpr ModuleType kType = ModuleType::TypeName;                                                    \
    static constexpr ModuleStage kStage = ModuleStage::StageName;                                                \
    static constexpr std::string_view kName = #TypeName;                                                         \
    static constexpr AttributeMask kReads = (ReadMask);                                                          \
    static constexpr AttributeMask kWrites = (WriteMask);

#define CYN_FIELDS(...)                                                                                          \
    template <class Self, class V>                                                                               \
    static void visitFields(Self& self, V&& v) {                                                                 \
        __VA_ARGS__;                                                                                             \
    }
#define CYN_F(field) v(#field, self.field)
#define CYN_NO_FIELDS()                                                                                          \
    template <class Self, class V>                                                                               \
    static void visitFields(Self&, V&&) {}

inline constexpr AttributeMask kAttrPos = attrBit(AttributeId::Position);
inline constexpr AttributeMask kAttrVel = attrBit(AttributeId::Velocity);
inline constexpr AttributeMask kAttrAge = attrBit(AttributeId::Age);
inline constexpr AttributeMask kAttrLife = attrBit(AttributeId::Lifetime);
inline constexpr AttributeMask kAttrId = attrBit(AttributeId::ParticleId);
inline constexpr AttributeMask kAttrColor = attrBit(AttributeId::Color);
inline constexpr AttributeMask kAttrSize = attrBit(AttributeId::Size);
inline constexpr AttributeMask kAttrSizeScale = attrBit(AttributeId::SizeScale);
inline constexpr AttributeMask kAttrRot = attrBit(AttributeId::Rotation);
inline constexpr AttributeMask kAttrRotRate = attrBit(AttributeId::RotationRate);
inline constexpr AttributeMask kAttrRibbon = attrBit(AttributeId::RibbonId);

// ---- Spawn ---------------------------------------------------------------------------------
struct SpawnRate {
    CYN_MODULE(SpawnRate, Spawn, 0, 0)
    f32 rate = 10.0f; // particles per second (fractional remainder accumulated)
    CYN_FIELDS(CYN_F(rate))
};

struct SpawnBurst {
    CYN_MODULE(SpawnBurst, Spawn, 0, 0)
    f32 time = 0.0f;     // seconds after emitter start
    u32 count = 10;
    f32 interval = 0.0f; // > 0 repeats the burst every `interval` seconds
    u32 cycles = 1;      // number of bursts (0 = infinite when interval > 0)
    CYN_FIELDS(CYN_F(time); CYN_F(count); CYN_F(interval); CYN_F(cycles))
};

// Child emitter spawned from the events of a parent emitter of the same system (GPU->GPU on the
// GPU path, routed through VfxWorld on the CPU path).
struct SpawnFromEvents {
    CYN_MODULE(SpawnFromEvents, Spawn, 0, kAttrPos | kAttrVel)
    std::string sourceEmitter;
    u32 eventType = gpu::CYN_EVENT_DEATH;
    u32 countPerEvent = 4;
    u32 maxSpawnsPerFrame = 4096;
    f32 velocityInherit = 0.25f;
    CYN_FIELDS(CYN_F(sourceEmitter); CYN_F(eventType); CYN_F(countPerEvent); CYN_F(maxSpawnsPerFrame);
               CYN_F(velocityInherit))
};

// ---- Init ----------------------------------------------------------------------------------
struct InitSphere {
    CYN_MODULE(InitSphere, Init, 0, kAttrPos | kAttrVel)
    Vec3 center{0.0f, 0.0f, 0.0f};
    f32 radius = 100.0f;
    u32 surfaceOnly = 0;
    f32 radialSpeedMin = 0.0f;
    f32 radialSpeedMax = 0.0f;
    CYN_FIELDS(CYN_F(center); CYN_F(radius); CYN_F(surfaceOnly); CYN_F(radialSpeedMin); CYN_F(radialSpeedMax))
};

struct InitCone {
    CYN_MODULE(InitCone, Init, 0, kAttrPos | kAttrVel)
    Vec3 apex{0.0f, 0.0f, 0.0f};
    Vec3 axis{0.0f, 0.0f, 1.0f};
    f32 angleDegrees = 25.0f;
    f32 speedMin = 200.0f;
    f32 speedMax = 400.0f;
    CYN_FIELDS(CYN_F(apex); CYN_F(axis); CYN_F(angleDegrees); CYN_F(speedMin); CYN_F(speedMax))
};

struct InitBox {
    CYN_MODULE(InitBox, Init, 0, kAttrPos)
    Vec3 center{0.0f, 0.0f, 0.0f};
    Vec3 extents{100.0f, 100.0f, 100.0f}; // half sizes
    CYN_FIELDS(CYN_F(center); CYN_F(extents))
};

// Uniform-by-area sampling on a triangle soup (Cyprisme meshlet surfaces, CyKine skinned meshes).
struct InitMeshSurface {
    CYN_MODULE(InitMeshSurface, Init, 0, kAttrPos | kAttrVel)
    std::vector<Vec3> triangles; // 3 vertices per triangle, emitter space; normal cross(b - a, c - a) (front clockwise)
    f32 normalSpeed = 0.0f;
    CYN_FIELDS(CYN_F(triangles); CYN_F(normalSpeed))
};

struct InitVelocity {
    CYN_MODULE(InitVelocity, Init, kAttrVel, kAttrVel)
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    Vec3 randomness{0.0f, 0.0f, 0.0f}; // +- per axis
    CYN_FIELDS(CYN_F(velocity); CYN_F(randomness))
};

struct InitLifetime {
    CYN_MODULE(InitLifetime, Init, 0, kAttrLife)
    f32 min = 1.0f;
    f32 max = 2.0f;
    CYN_FIELDS(CYN_F(min); CYN_F(max))
};

struct InitColor {
    CYN_MODULE(InitColor, Init, 0, kAttrColor)
    Vec4 colorA{1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 colorB{1.0f, 1.0f, 1.0f, 1.0f};
    CYN_FIELDS(CYN_F(colorA); CYN_F(colorB))
};

struct InitSize {
    CYN_MODULE(InitSize, Init, 0, kAttrSize)
    f32 min = 10.0f;
    f32 max = 20.0f;
    CYN_FIELDS(CYN_F(min); CYN_F(max))
};

struct InitRotation {
    CYN_MODULE(InitRotation, Init, 0, kAttrRot | kAttrRotRate)
    f32 angleMin = 0.0f;
    f32 angleMax = 6.2831853f;
    f32 rateMin = 0.0f;
    f32 rateMax = 0.0f;
    CYN_FIELDS(CYN_F(angleMin); CYN_F(angleMax); CYN_F(rateMin); CYN_F(rateMax))
};

struct InitRibbon {
    CYN_MODULE(InitRibbon, Init, kAttrId, kAttrRibbon)
    u32 ribbonCount = 1; // ribbonId = particleId % ribbonCount
    CYN_FIELDS(CYN_F(ribbonCount))
};

// ---- Update --------------------------------------------------------------------------------
struct Gravity {
    CYN_MODULE(Gravity, Update, kAttrVel, kAttrVel)
    Vec3 acceleration{0.0f, 0.0f, -981.0f}; // cm/s^2
    CYN_FIELDS(CYN_F(acceleration))
};

// v += (wind - v) * clamp(coefficient * dt, 0, 1)
struct Drag {
    CYN_MODULE(Drag, Update, kAttrVel, kAttrVel)
    f32 coefficient = 0.5f;
    Vec3 wind{0.0f, 0.0f, 0.0f};
    CYN_FIELDS(CYN_F(coefficient); CYN_F(wind))
};

// v += curl(p * frequency + scroll * time) * strength * dt (noise::curlWorld; frequency per cm,
// scroll in noise cells per second, strength an acceleration in cm/s^2)
struct CurlNoise3D {
    CYN_MODULE(CurlNoise3D, Update, kAttrPos | kAttrVel, kAttrVel)
    f32 strength = 100.0f;
    f32 frequency = 0.005f;
    Vec3 scroll{0.0f, 0.0f, 0.25f};
    CYN_FIELDS(CYN_F(strength); CYN_F(frequency); CYN_F(scroll))
};

// Swirl around an axis: v += cross(axis, r) * strength * dt - radial(r) * pull * dt. In Cyngine's
// left-handed frame a positive strength turns clockwise seen from the tip of the axis.
struct Vortex {
    CYN_MODULE(Vortex, Update, kAttrPos | kAttrVel, kAttrVel)
    Vec3 center{0.0f, 0.0f, 0.0f};
    Vec3 axis{0.0f, 0.0f, 1.0f}; // must be unit length (validated)
    f32 strength = 1.0f;
    f32 pull = 0.0f;
    CYN_FIELDS(CYN_F(center); CYN_F(axis); CYN_F(strength); CYN_F(pull))
};

// Inside radius: v += d / (|d| + epsilon) * strength * dt
struct PointAttractor {
    CYN_MODULE(PointAttractor, Update, kAttrPos | kAttrVel, kAttrVel)
    Vec3 position{0.0f, 0.0f, 0.0f};
    f32 strength = 500.0f;
    f32 radius = 1000.0f;
    f32 epsilon = 10.0f;
    CYN_FIELDS(CYN_F(position); CYN_F(strength); CYN_F(radius); CYN_F(epsilon))
};

// v += field.sample(p) * strength * dt (the field holds unit-free vectors, strength is in cm/s^2)
struct VectorField {
    CYN_MODULE(VectorField, Update, kAttrPos | kAttrVel, kAttrVel)
    VectorField3D field;
    f32 strength = 100.0f;
    CYN_FIELDS(CYN_F(field); CYN_F(strength))
};

// Fluid -> particle coupling: v += (u_fluid(p) - v) * clamp(strength * dt, 0, 1)
struct SampleFluidVelocity {
    CYN_MODULE(SampleFluidVelocity, Update, kAttrPos | kAttrVel, kAttrVel)
    std::string fluidName;
    f32 strength = 2.0f;
    CYN_FIELDS(CYN_F(fluidName); CYN_F(strength))
};

struct UpdateRotation {
    CYN_MODULE(UpdateRotation, Update, kAttrRot | kAttrRotRate, kAttrRot)
    CYN_NO_FIELDS()
};

struct CurveSizeOverLife {
    CYN_MODULE(CurveSizeOverLife, Update, kAttrAge | kAttrLife, kAttrSizeScale)
    FloatCurve curve = FloatCurve::linear(1.0f, 0.0f);
    CYN_FIELDS(CYN_F(curve))
};

struct GradientColorOverLife {
    CYN_MODULE(GradientColorOverLife, Update, kAttrAge | kAttrLife, kAttrColor)
    ColorGradient gradient = ColorGradient::twoKeys(Vec4{1, 1, 1, 1}, Vec4{1, 1, 1, 0});
    Vec4 multiplier{1.0f, 1.0f, 1.0f, 1.0f};
    CYN_FIELDS(CYN_F(gradient); CYN_F(multiplier))
};

struct KillBox {
    CYN_MODULE(KillBox, Update, kAttrPos, 0)
    Vec3 boxMin{-10000.0f, -10000.0f, -10000.0f};
    Vec3 boxMax{10000.0f, 10000.0f, 10000.0f};
    u32 killInside = 0; // 0: kill particles leaving the box, 1: kill particles entering it
    CYN_FIELDS(CYN_F(boxMin); CYN_F(boxMax); CYN_F(killInside))
};

// ---- Collision -----------------------------------------------------------------------------
struct PlaneCollision {
    CYN_MODULE(PlaneCollision, Collision, kAttrPos | kAttrVel, kAttrPos | kAttrVel)
    Vec3 normal{0.0f, 0.0f, 1.0f}; // unit
    f32 offset = 0.0f;             // plane: dot(n, p) + offset = 0
    f32 restitution = 0.4f;
    f32 friction = 0.1f;
    f32 radius = 0.0f;
    CYN_FIELDS(CYN_F(normal); CYN_F(offset); CYN_F(restitution); CYN_F(friction); CYN_F(radius))
};

// GPU: scene depth buffer (+ G-buffer normals / Hi-Z). CPU: routed to IVfxPhysicsCollision.
struct DepthCollision {
    CYN_MODULE(DepthCollision, Collision, kAttrPos | kAttrVel, kAttrPos | kAttrVel)
    f32 restitution = 0.3f;
    f32 friction = 0.2f;
    f32 thickness = 50.0f; // cm behind the depth surface still considered solid
    CYN_FIELDS(CYN_F(restitution); CYN_F(friction); CYN_F(thickness))
};

// GPU: VK_KHR_ray_query against Cyveyl's TLAS. CPU: routed to IVfxPhysicsCollision.
struct RayQueryCollision {
    CYN_MODULE(RayQueryCollision, Collision, kAttrPos | kAttrVel, kAttrPos | kAttrVel)
    f32 restitution = 0.3f;
    f32 friction = 0.2f;
    f32 radius = 2.0f;
    CYN_FIELDS(CYN_F(restitution); CYN_F(friction); CYN_F(radius))
};

// CPU: IVfxPhysicsCollision (Cyphys). GPU: falls back to depth-buffer collision.
struct PhysicsCollision {
    CYN_MODULE(PhysicsCollision, Collision, kAttrPos | kAttrVel, kAttrPos | kAttrVel)
    f32 restitution = 0.3f;
    f32 friction = 0.2f;
    f32 radius = 2.0f;
    u32 collisionMask = 0xFFFFFFFFu;
    CYN_FIELDS(CYN_F(restitution); CYN_F(friction); CYN_F(radius); CYN_F(collisionMask))
};

// ---- Events --------------------------------------------------------------------------------
struct EmitEventOnSpawn {
    CYN_MODULE(EmitEventOnSpawn, Event, kAttrPos | kAttrVel, 0)
    u32 maxPerFrame = 64;
    CYN_FIELDS(CYN_F(maxPerFrame))
};

struct EmitEventOnDeath {
    CYN_MODULE(EmitEventOnDeath, Event, kAttrPos | kAttrVel, 0)
    u32 maxPerFrame = 256;
    CYN_FIELDS(CYN_F(maxPerFrame))
};

struct EmitEventOnCollision {
    CYN_MODULE(EmitEventOnCollision, Event, kAttrPos | kAttrVel, 0)
    f32 minImpactSpeed = 100.0f;
    u32 maxPerFrame = 32;
    CYN_FIELDS(CYN_F(minImpactSpeed); CYN_F(maxPerFrame))
};

// ---- Render --------------------------------------------------------------------------------
struct BindSprite {
    CYN_MODULE(BindSprite, Render, kAttrPos | kAttrColor | kAttrSize | kAttrSizeScale | kAttrRot, 0)
    u32 materialId = 0;
    u32 flipbookColumns = 1;
    u32 flipbookRows = 1;
    f32 flipbookFps = 0.0f;    // 0 = frame from normalized age
    f32 softness = 50.0f;      // soft-particle depth fade distance (cm)
    u32 velocityAligned = 0;   // 0 = camera facing, 1 = stretched along velocity
    u32 motionVectors = 1;
    CYN_FIELDS(CYN_F(materialId); CYN_F(flipbookColumns); CYN_F(flipbookRows); CYN_F(flipbookFps); CYN_F(softness);
               CYN_F(velocityAligned); CYN_F(motionVectors))
};

struct BindRibbon {
    CYN_MODULE(BindRibbon, Render, kAttrPos | kAttrColor | kAttrSize | kAttrSizeScale | kAttrRibbon | kAttrId, 0)
    u32 materialId = 0;
    f32 width = 0.2f;      // ribbon width as a fraction of the particle size (size 100 cm -> 20 cm)
    f32 uvTiling = 1.0f;
    u32 maxSegments = 64;
    CYN_FIELDS(CYN_F(materialId); CYN_F(width); CYN_F(uvTiling); CYN_F(maxSegments))
};

struct BindMesh {
    CYN_MODULE(BindMesh, Render, kAttrPos | kAttrVel | kAttrColor | kAttrSize | kAttrSizeScale | kAttrRot, 0)
    u32 meshId = 0;        // Cyprisme meshlet mesh handle (opaque for CyNebyr)
    f32 scale = 0.01f;     // mesh scale per cm of particle size: a 100 cm particle shows the mesh at its own size
    u32 exportToTlas = 0;  // 1 = also emit VkAccelerationStructureInstanceKHR records (path tracing)
    u32 blasLow = 0;       // BLAS device address (low/high) supplied by the renderer
    u32 blasHigh = 0;
    CYN_FIELDS(CYN_F(meshId); CYN_F(scale); CYN_F(exportToTlas); CYN_F(blasLow); CYN_F(blasHigh))
};

// Emissive particles exported as a compact light list (Cyveyl ReSTIR DI).
struct BindLight {
    CYN_MODULE(BindLight, Render, kAttrPos | kAttrColor | kAttrSize | kAttrSizeScale, 0)
    f32 radiusScale = 4.0f;
    f32 intensity = 10.0f;
    u32 maxLights = 1024;
    CYN_FIELDS(CYN_F(radiusScale); CYN_F(intensity); CYN_F(maxLights))
};

struct BindVolume {
    CYN_MODULE(BindVolume, Render, 0, 0)
    std::string fluidName;
    f32 extinction = 0.04f;     // per cm per unit of smoke density
    f32 albedo = 0.7f;
    f32 emissionScale = 0.01f;  // emission per cm of ray
    CYN_FIELDS(CYN_F(fluidName); CYN_F(extinction); CYN_F(albedo); CYN_F(emissionScale))
};

// Variant alternative order == ModuleType order (static_asserted in VfxModules.cpp).
using VfxModule =
    std::variant<SpawnRate, SpawnBurst, SpawnFromEvents, InitSphere, InitCone, InitBox, InitMeshSurface, InitVelocity,
                 InitLifetime, InitColor, InitSize, InitRotation, InitRibbon, Gravity, Drag, CurlNoise3D, Vortex,
                 PointAttractor, VectorField, SampleFluidVelocity, UpdateRotation, CurveSizeOverLife,
                 GradientColorOverLife, KillBox, PlaneCollision, DepthCollision, RayQueryCollision, PhysicsCollision,
                 EmitEventOnSpawn, EmitEventOnDeath, EmitEventOnCollision, BindSprite, BindRibbon, BindMesh, BindLight,
                 BindVolume>;

static_assert(std::variant_size_v<VfxModule> == static_cast<std::size_t>(ModuleType::Count));

[[nodiscard]] ModuleType moduleType(const VfxModule& m) noexcept;
[[nodiscard]] ModuleStage moduleStage(const VfxModule& m) noexcept;
[[nodiscard]] ModuleStage moduleStage(ModuleType t) noexcept;
[[nodiscard]] std::string_view moduleName(ModuleType t) noexcept;
[[nodiscard]] std::string_view moduleName(const VfxModule& m) noexcept;
[[nodiscard]] bool moduleTypeFromName(std::string_view name, ModuleType& out) noexcept;
[[nodiscard]] AttributeMask moduleReads(const VfxModule& m) noexcept;
[[nodiscard]] AttributeMask moduleWrites(const VfxModule& m) noexcept;
[[nodiscard]] VfxModule makeModule(ModuleType t);
[[nodiscard]] std::string_view toString(ModuleStage s) noexcept;
[[nodiscard]] RenderType renderTypeOf(ModuleType t) noexcept;

// Generic reflection helper: visitor(fieldName, field&) for every field of any module.
template <class V>
void visitModuleFields(VfxModule& m, V&& visitor) {
    std::visit([&](auto& mod) { std::decay_t<decltype(mod)>::visitFields(mod, visitor); }, m);
}
template <class V>
void visitModuleFields(const VfxModule& m, V&& visitor) {
    std::visit([&](const auto& mod) { std::decay_t<decltype(mod)>::visitFields(mod, visitor); }, m);
}

// Ordered module stack of one emitter ("module graph": stage order + attribute data flow).
class VfxModuleGraph {
public:
    template <class M>
    M& add(M module) {
        modules_.emplace_back(std::move(module));
        return std::get<M>(modules_.back());
    }
    void addModule(VfxModule module) { modules_.push_back(std::move(module)); }
    void clear() noexcept { modules_.clear(); }

    [[nodiscard]] std::size_t size() const noexcept { return modules_.size(); }
    [[nodiscard]] bool empty() const noexcept { return modules_.empty(); }
    [[nodiscard]] VfxModule& operator[](std::size_t i) noexcept { return modules_[i]; }
    [[nodiscard]] const VfxModule& operator[](std::size_t i) const noexcept { return modules_[i]; }
    [[nodiscard]] std::vector<VfxModule>& modules() noexcept { return modules_; }
    [[nodiscard]] const std::vector<VfxModule>& modules() const noexcept { return modules_; }

    template <class M>
    [[nodiscard]] const M* find() const noexcept {
        for (const VfxModule& m : modules_) {
            if (const M* p = std::get_if<M>(&m)) {
                return p;
            }
        }
        return nullptr;
    }
    template <class M>
    [[nodiscard]] M* find() noexcept {
        for (VfxModule& m : modules_) {
            if (M* p = std::get_if<M>(&m)) {
                return p;
            }
        }
        return nullptr;
    }
    [[nodiscard]] bool hasType(ModuleType t) const noexcept;
    [[nodiscard]] bool hasStage(ModuleStage s) const noexcept;

    // Modules sorted by stage, preserving the authoring order inside a stage (stable).
    [[nodiscard]] std::vector<u32> executionOrder() const;

private:
    std::vector<VfxModule> modules_;
};

// Minimal SoA layout of a graph: mandatory attributes + every attribute some module writes.
// Attributes only *read* (never written) keep their default value and get no stream.
[[nodiscard]] AttributeLayout computeMinimalLayout(const VfxModuleGraph& graph) noexcept;

} // namespace cynebyr
