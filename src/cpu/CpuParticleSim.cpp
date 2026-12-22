#include "../core/Trace.h"
#include "cynebyr/cpu/CpuParticleSim.h"
#include "../core/Prelude.h"

#include "simd/SimdKernels.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace cynebyr {
namespace {
CYN_TRACE_COUNTER_DEFINE(traceParticlesAlive, "CyNebyr.Particles.LastStep.Alive", "particles");
CYN_TRACE_COUNTER_DEFINE(traceParticlesDropped, "CyNebyr.Particles.LastStep.SpawnDropped", "particles");
CYN_TRACE_COUNTER_DEFINE(traceParticlesEvents, "CyNebyr.Particles.LastStep.Events", "events");
}
namespace {


const simd::Kernels& K(const void* p) noexcept { return *static_cast<const simd::Kernels*>(p); }

inline f32 rnd(u32 seed, u32 id, u32 moduleIndex, u32 k) noexcept {
    return cyskalyr::unitFloat(cyskalyr::pcgHash(seed, id, 0u, rngStream(moduleIndex, k)));
}


// Collision response shared by plane / physics hits (mirrors simd::ScalarOps::plane).
inline void respond(f32& vx, f32& vy, f32& vz, const Vec3& n, f32 restitution, f32 friction, u32& flags, f32& speed,
                    f32& onx, f32& ony, f32& onz) noexcept {
    const f32 vn = n.x * vx + n.y * vy + n.z * vz;
    if (vn < 0.0f) {
        const f32 vnx = n.x * vn;
        const f32 vny = n.y * vn;
        const f32 vnz = n.z * vn;
        const f32 keep = 1.0f - friction;
        vx = (vx - vnx) * keep - vnx * restitution;
        vy = (vy - vny) * keep - vny * restitution;
        vz = (vz - vnz) * keep - vnz * restitution;
        flags |= simd::kFlagCollided;
        speed = 0.0f - vn;
        onx = n.x;
        ony = n.y;
        onz = n.z;
    }
}

// A particle makes one event of each kind per step at most, whatever the effect asks for.
std::size_t eventRoom(const VfxEmitter& emitter) noexcept {
    std::size_t n = 0;
    const auto add = [&](u32 maxPerFrame) { n += cyskalyr::min(maxPerFrame, emitter.capacity); };
    for (const VfxModule& m : emitter.graph.modules()) {
        if (const auto* s = std::get_if<EmitEventOnSpawn>(&m)) {
            add(s->maxPerFrame);
        } else if (const auto* d = std::get_if<EmitEventOnDeath>(&m)) {
            add(d->maxPerFrame);
        } else if (const auto* c = std::get_if<EmitEventOnCollision>(&m)) {
            add(c->maxPerFrame);
        }
    }
    return n;
}

// Collisions the CPU path hands to IVfxPhysicsCollision.
bool asksPhysics(const VfxEmitter& emitter) noexcept {
    for (const VfxModule& m : emitter.graph.modules()) {
        if (moduleStage(m) == ModuleStage::Collision && moduleType(m) != ModuleType::PlaneCollision) {
            return true;
        }
    }
    return false;
}

u32 roundGrain(u32 g) noexcept {
    g = g < 64u ? 64u : g;
    return (g + 63u) / 64u * 64u;
}

} // namespace

Status CpuParticleSim::initialize(const VfxEmitter& emitter, const CpuSimConfig& config) {
    CYN_TRACE_SCOPE("CyNebyr.CpuParticleSim.initialize");
    if (emitter.capacity == 0) {
        return Status::error(StatusCode::InvalidArgument, "emitter capacity must be > 0");
    }
    if (emitter.capacity > AttributeLayout::kMaxCapacity) {
        return Status::error(StatusCode::InvalidArgument, "emitter capacity does not fit the simulator's 32-bit indices");
    }
    emitter_ = &emitter;
    config_ = config;
    config_.grain = roundGrain(config.grain);
    level_ = resolveSimdLevel(config.simd);
    kernels_ = &simd::kernels(level_);
    layout_ = computeMinimalLayout(emitter.graph);
    capacity_ = emitter.capacity;
    paddedCapacity_ = AttributeLayout::paddedCapacity(capacity_);
    alive_ = 0;
    moduleCount_ = emitter.graph.size();

    spawnOps_.clear();
    initOps_.clear();
    updateOps_.clear();
    collisionOps_.clear();
    const bool sameMeshes = [&] { // of the effect played before in this simulator
        std::size_t n = 0;
        for (const VfxModule& m : emitter.graph.modules()) {
            if (const auto* mesh = std::get_if<InitMeshSurface>(&m)) {
                if (n >= cdfOf_.size() || !mesh->triangles.sharesWith(cdfOf_[n])) {
                    return false;
                }
                ++n;
            }
        }
        return n == cdfOf_.size();
    }();
    if (!sameMeshes) {
        meshCdf_.clear();
        cdfOf_.clear();
    }
    u32 cdfSize = 0;
    onSpawn_ = nullptr;
    onDeath_ = nullptr;
    onCollision_ = nullptr;
    spawnFromEvents_ = nullptr;

    for (const u32 i : emitter.graph.executionOrder()) {
        const VfxModule& m = emitter.graph[i];
        Op op{moduleType(m), i, 0u};
        switch (moduleStage(m)) {
        case ModuleStage::Spawn:
            spawnOps_.push_back(op);
            if (const auto* sfe = std::get_if<SpawnFromEvents>(&m)) {
                spawnFromEvents_ = sfe;
            }
            break;
        case ModuleStage::Init:
            if (const auto* mesh = std::get_if<InitMeshSurface>(&m)) {
                const std::size_t tris = mesh->triangles.size() / 3;
                op.aux = cdfSize;
                cdfSize += static_cast<u32>(tris);
                initOps_.push_back(op);
                if (sameMeshes) {
                    break;
                }
                cdfOf_.push_back(mesh->triangles);
                f32 total = 0.0f;
                const std::size_t base = meshCdf_.size();
                for (std::size_t t = 0; t < tris; ++t) {
                    const Vec3& a = mesh->triangles[t * 3];
                    const Vec3& b = mesh->triangles[t * 3 + 1];
                    const Vec3& c = mesh->triangles[t * 3 + 2];
                    total += 0.5f * cyskalyr::length(cyskalyr::cross(b - a, c - a));
                    meshCdf_.push_back(total);
                }
                for (std::size_t t = 0; t < tris; ++t) {
                    meshCdf_[base + t] = total > 0.0f ? meshCdf_[base + t] / total : static_cast<f32>(t + 1) / tris;
                }
                break;
            }
            initOps_.push_back(op);
            break;
        case ModuleStage::Update: updateOps_.push_back(op); break;
        case ModuleStage::Collision: collisionOps_.push_back(op); break;
        case ModuleStage::Event:
            if (const auto* e = std::get_if<EmitEventOnSpawn>(&m)) {
                onSpawn_ = e;
            } else if (const auto* d = std::get_if<EmitEventOnDeath>(&m)) {
                onDeath_ = d;
            } else if (const auto* c = std::get_if<EmitEventOnCollision>(&m)) {
                onCollision_ = c;
            }
            break;
        case ModuleStage::Render:
        case ModuleStage::Count: break;
        }
    }

    // Not cleared: initParticle() writes every stream of a new particle, and nothing reads beyond aliveCount().
    streams_.reuse(static_cast<std::size_t>(layout_.streamCount()) * paddedCapacity_);
    flags_.reuse(paddedCapacity_);
    colSpeed_.reuse(paddedCapacity_);
    colNx_.reuse(paddedCapacity_);
    colNy_.reuse(paddedCapacity_);
    colNz_.reuse(paddedCapacity_);
    const u32 physicsCapacity = asksPhysics(emitter) ? paddedCapacity_ : 0u;
    queries_.reuse(physicsCapacity);
    hits_.reuse(physicsCapacity);
    events_.reuse(eventRoom(emitter));
    eventCount_ = 0;
    stats_ = {};
    return Status::ok();
}

std::size_t CpuParticleSim::memoryBytes() const noexcept {
    return streams_.memoryBytes() + flags_.memoryBytes() + colSpeed_.memoryBytes() + colNx_.memoryBytes() +
           colNy_.memoryBytes() + colNz_.memoryBytes() + queries_.memoryBytes() + hits_.memoryBytes() + events_.memoryBytes();
}

std::size_t CpuParticleSim::memoryFor(const VfxEmitter& emitter) noexcept {
    std::size_t perParticle = (computeMinimalLayout(emitter.graph).streamCount() + 5u) * sizeof(f32); // + flags, impact
    perParticle += asksPhysics(emitter) ? sizeof(VfxCollisionQuery) + sizeof(VfxCollisionHit) : 0u;
    return perParticle * AttributeLayout::paddedCapacity(emitter.capacity) + eventRoom(emitter) * sizeof(VfxEvent);
}

void CpuParticleSim::clear() noexcept {
    alive_ = 0;
    eventCount_ = 0;
    stats_.alive = 0;
}

std::span<const f32> CpuParticleSim::stream(AttributeId id, u32 component) const noexcept {
    if (!layout_.has(id)) {
        return {};
    }
    return {s(layout_.stream(id) + component), alive_};
}

u32 CpuParticleSim::particleId(u32 index) const noexcept {
    return std::bit_cast<u32>(s(layout_.stream(AttributeId::ParticleId))[index]);
}

Vec3 CpuParticleSim::position(u32 index) const noexcept {
    const u32 p = layout_.stream(AttributeId::Position);
    return {s(p)[index], s(p + 1)[index], s(p + 2)[index]};
}

Vec3 CpuParticleSim::velocity(u32 index) const noexcept {
    const u32 v = layout_.stream(AttributeId::Velocity);
    return {s(v)[index], s(v + 1)[index], s(v + 2)[index]};
}

Aabb CpuParticleSim::computeBounds() const noexcept {
    if (alive_ == 0) {
        return {};
    }
    const u32 p = layout_.stream(AttributeId::Position);
    f32 o[6];
    K(kernels_).bounds(s(p), s(p + 1), s(p + 2), alive_, o);
    return {{o[0], o[1], o[2]}, {o[3], o[4], o[5]}};
}

void CpuParticleSim::applyOriginShift(const Vec3& delta) noexcept {
    if (alive_ == 0 || (delta.x == 0.0f && delta.y == 0.0f && delta.z == 0.0f)) {
        return;
    }
    const u32 p = layout_.stream(AttributeId::Position);
    K(kernels_).shift({s(p), s(p + 1), s(p + 2)}, delta.x, delta.y, delta.z, alive_);
}

void CpuParticleSim::copyParticle(u32 dst, u32 src) noexcept {
    const u32 n = layout_.streamCount();
    for (u32 st = 0; st < n; ++st) {
        f32* a = s(st);
        a[dst] = a[src];
    }
    flags_[dst] = flags_[src];
    colSpeed_[dst] = colSpeed_[src];
    colNx_[dst] = colNx_[src];
    colNy_[dst] = colNy_[src];
    colNz_[dst] = colNz_[src];
}

void CpuParticleSim::emitEvent(VfxEventType type, u32 index, const CpuStepContext& ctx, u32& budget) noexcept {
    if (budget == 0 || eventCount_ >= events_.size()) {
        ++stats_.eventsDropped;
        return;
    }
    --budget;
    VfxEvent& e = events_[eventCount_++];
    e = VfxEvent{};
    e.type = type;
    e.emitterIndex = config_.emitterIndex;
    e.particleId = particleId(index);
    e.tick = ctx.tick;
    e.position = position(index);
    e.velocity = velocity(index);
    e.age = attr(AttributeId::Age)[index];
    e.lifetime = attr(AttributeId::Lifetime)[index];
    if (type == VfxEventType::Collision) {
        e.impactSpeed = colSpeed_[index];
        e.normal = {colNx_[index], colNy_[index], colNz_[index]};
    } else {
        e.impactSpeed = cyskalyr::length(e.velocity);
    }
}

void CpuParticleSim::initParticle(u32 i, u32 id, const Vec3& origin, const Vec3& inheritVelocity,
                                  const CpuStepContext& ctx) noexcept {
    const bool placed = !ctx.placement.isIdentity();
    const auto place = [&](const Vec3& v) { return placed ? ctx.placement.toWorld(v) : v; };
    const u32 seed = emitter_->seed;
    Vec3 pos = origin;
    Vec3 vel = inheritVelocity;
    f32 life = 1.0f;
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    f32 size = kDefaultParticleSize;
    f32 rot = 0.0f;
    f32 rate = 0.0f;
    u32 ribbon = 0;

    for (const Op& op : initOps_) {
        const VfxModule& m = emitter_->graph[op.moduleIndex];
        const u32 mi = op.moduleIndex;
        switch (op.type) {
        case ModuleType::InitSphere: {
            const auto& im = std::get<InitSphere>(m);
            const f32 u = rnd(seed, id, mi, 0) * 2.0f - 1.0f;
            const cyskalyr::SinCos<f32> sc = cyskalyr::sinCos(rnd(seed, id, mi, 1) * cyskalyr::kTwoPi);
            const f32 sq = cyskalyr::sqrt(cyskalyr::max(0.0f, 1.0f - u * u));
            // Random draws keep their former axes (docs/FrameAndUnits.md): the same particles.
            const Vec3 dir{0.0f - u, sq * sc.cos, sq * sc.sin};
            const f32 r = im.surfaceOnly != 0 ? im.radius : im.radius * cyskalyr::cbrt(rnd(seed, id, mi, 2));
            pos = origin + place(im.center) + place(dir * r);
            vel = vel + place(dir * cyskalyr::lerp(im.radialSpeedMin, im.radialSpeedMax, rnd(seed, id, mi, 3)));
            break;
        }
        case ModuleType::InitCone: {
            const auto& im = std::get<InitCone>(m);
            const Vec3 axis = cyskalyr::normalizeOr(im.axis, Vec3{});
            const f32 cosMax = cyskalyr::cos(im.halfAngle);
            const f32 ct = cyskalyr::lerp(1.0f, cosMax, rnd(seed, id, mi, 0));
            const f32 st = cyskalyr::sqrt(cyskalyr::max(0.0f, 1.0f - ct * ct));
            const cyskalyr::SinCos<f32> sc = cyskalyr::sinCos(rnd(seed, id, mi, 1) * cyskalyr::kTwoPi);
            // Basis around the axis (docs/FrameAndUnits.md): helper +Z, or +Y for a vertical axis.
            const Vec3 up = cyskalyr::abs(axis.z) < 0.999f ? Vec3{0.0f, 0.0f, 1.0f} : Vec3{0.0f, 1.0f, 0.0f};
            const Vec3 t = cyskalyr::normalizeOr(cyskalyr::cross(axis, up), Vec3{});
            const Vec3 b = cyskalyr::cross(t, axis);
            const Vec3 dir = t * (st * sc.cos) + axis * ct + b * (st * sc.sin);
            pos = origin + place(im.apex);
            vel = vel + place(dir * cyskalyr::lerp(im.speedMin, im.speedMax, rnd(seed, id, mi, 2)));
            break;
        }
        case ModuleType::InitBox: {
            const auto& im = std::get<InitBox>(m);
            const Vec3 r{0.0f - (rnd(seed, id, mi, 2) * 2.0f - 1.0f), rnd(seed, id, mi, 0) * 2.0f - 1.0f,
                         rnd(seed, id, mi, 1) * 2.0f - 1.0f};
            pos = origin + place(im.center) + place(r * im.extents);
            break;
        }
        case ModuleType::InitMeshSurface: {
            const auto& im = std::get<InitMeshSurface>(m);
            const u32 tris = static_cast<u32>(im.triangles.size() / 3);
            if (tris == 0) {
                break;
            }
            const f32 r0 = rnd(seed, id, mi, 0);
            u32 lo = 0;
            u32 hi = tris - 1;
            while (lo < hi) { // first triangle with cdf > r0
                const u32 mid = (lo + hi) / 2;
                if (meshCdf_[op.aux + mid] > r0) {
                    hi = mid;
                } else {
                    lo = mid + 1;
                }
            }
            f32 r1 = rnd(seed, id, mi, 1);
            f32 r2 = rnd(seed, id, mi, 2);
            if (r1 + r2 > 1.0f) {
                r1 = 1.0f - r1;
                r2 = 1.0f - r2;
            }
            const Vec3& a = im.triangles[lo * 3];
            const Vec3& b = im.triangles[lo * 3 + 1];
            const Vec3& c = im.triangles[lo * 3 + 2];
            // Front faces are clockwise (a, b, c): r1 goes along a -> c, r2 along a -> b, the same
            // points as before the change of handedness, which reversed the vertex order.
            pos = origin + place(a) + place((c - a) * r1) + place((b - a) * r2);
            vel = vel + place(cyskalyr::normalizeOr(cyskalyr::cross(b - a, c - a), Vec3{}) * im.normalSpeed);
            break;
        }
        case ModuleType::InitVelocity: {
            const auto& im = std::get<InitVelocity>(m);
            const Vec3 r{0.0f - (rnd(seed, id, mi, 2) * 2.0f - 1.0f), rnd(seed, id, mi, 0) * 2.0f - 1.0f,
                         rnd(seed, id, mi, 1) * 2.0f - 1.0f};
            vel = vel + place(im.velocity) + place(r * im.randomness);
            break;
        }
        case ModuleType::InitLifetime: {
            const auto& im = std::get<InitLifetime>(m);
            life = cyskalyr::lerp(im.min, im.max, rnd(seed, id, mi, 0));
            break;
        }
        case ModuleType::InitColor: {
            const auto& im = std::get<InitColor>(m);
            color = cyskalyr::lerp(im.colorA, im.colorB, rnd(seed, id, mi, 0));
            break;
        }
        case ModuleType::InitSize: {
            const auto& im = std::get<InitSize>(m);
            size = cyskalyr::lerp(im.min, im.max, rnd(seed, id, mi, 0));
            break;
        }
        case ModuleType::InitRotation: {
            const auto& im = std::get<InitRotation>(m);
            rot = cyskalyr::lerp(im.angleMin, im.angleMax, rnd(seed, id, mi, 0));
            rate = cyskalyr::lerp(im.rateMin, im.rateMax, rnd(seed, id, mi, 1));
            break;
        }
        case ModuleType::InitRibbon: {
            const auto& im = std::get<InitRibbon>(m);
            ribbon = im.ribbonCount > 1 ? id % im.ribbonCount : 0u;
            break;
        }
        default: break;
        }
    }

    const u32 p = layout_.stream(AttributeId::Position);
    const u32 v = layout_.stream(AttributeId::Velocity);
    s(p)[i] = pos.x;
    s(p + 1)[i] = pos.y;
    s(p + 2)[i] = pos.z;
    s(v)[i] = vel.x;
    s(v + 1)[i] = vel.y;
    s(v + 2)[i] = vel.z;
    attr(AttributeId::Age)[i] = 0.0f;
    attr(AttributeId::Lifetime)[i] = life;
    attr(AttributeId::ParticleId)[i] = std::bit_cast<f32>(id);
    if (layout_.has(AttributeId::Color)) {
        attr(AttributeId::Color, 0)[i] = color.x;
        attr(AttributeId::Color, 1)[i] = color.y;
        attr(AttributeId::Color, 2)[i] = color.z;
        attr(AttributeId::Color, 3)[i] = color.w;
    }
    if (layout_.has(AttributeId::Size)) {
        attr(AttributeId::Size)[i] = size * ctx.placement.scale;
    }
    if (layout_.has(AttributeId::SizeScale)) {
        attr(AttributeId::SizeScale)[i] = 1.0f;
    }
    if (layout_.has(AttributeId::Rotation)) {
        attr(AttributeId::Rotation)[i] = rot;
    }
    if (layout_.has(AttributeId::RotationRate)) {
        attr(AttributeId::RotationRate)[i] = rate;
    }
    if (layout_.has(AttributeId::RibbonId)) {
        attr(AttributeId::RibbonId)[i] = std::bit_cast<f32>(ribbon);
    }
    flags_[i] = 0;
}

void CpuParticleSim::physicsRange(const CpuStepContext& ctx, const VfxModule& module, u32 b, u32 e, u32 worker) noexcept {
    CYN_TRACE_SCOPE("CyNebyr.CpuParticleSim.physicsRange");
    (void)worker;
    f32 restitution = 0.3f;
    f32 friction = 0.2f;
    f32 radius = 0.0f;
    u32 mask = 0xFFFFFFFFu;
    if (const auto* d = std::get_if<DepthCollision>(&module)) {
        restitution = d->restitution;
        friction = d->friction;
    } else if (const auto* r = std::get_if<RayQueryCollision>(&module)) {
        restitution = r->restitution;
        friction = r->friction;
        radius = r->radius;
    } else if (const auto* ph = std::get_if<PhysicsCollision>(&module)) {
        restitution = ph->restitution;
        friction = ph->friction;
        radius = ph->radius;
        mask = ph->collisionMask;
    }
    radius = radius * ctx.placement.scale;
    const u32 p = layout_.stream(AttributeId::Position);
    const u32 v = layout_.stream(AttributeId::Velocity);
    f32* px = s(p);
    f32* py = s(p + 1);
    f32* pz = s(p + 2);
    f32* vx = s(v);
    f32* vy = s(v + 1);
    f32* vz = s(v + 2);
    for (u32 i = b; i < e; ++i) {
        VfxCollisionQuery& q = queries_[i];
        q.end = {px[i], py[i], pz[i]};
        q.radius = radius;
        q.mask = mask;
        hits_[i] = VfxCollisionHit{};
    }
    config_.physics->sweepParticles({queries_.data() + b, e - b}, {hits_.data() + b, e - b}, ctx.simOrigin);
    for (u32 i = b; i < e; ++i) {
        const VfxCollisionHit& h = hits_[i];
        if (h.hit == 0) {
            continue;
        }
        px[i] = h.position.x + h.normal.x * radius;
        py[i] = h.position.y + h.normal.y * radius;
        pz[i] = h.position.z + h.normal.z * radius;
        respond(vx[i], vy[i], vz[i], h.normal, restitution, friction, flags_[i], colSpeed_[i], colNx_[i], colNy_[i],
                colNz_[i]);
    }
}

void CpuParticleSim::updateModules(const CpuStepContext& ctx, u32 b, u32 e, const simd::Vec3Streams& P,
                                   const simd::Vec3Streams& Vv) noexcept {
    const simd::Kernels& k = K(kernels_);
    const u32 n = e - b;
    const f32 dt = ctx.dt;
    const f32* px = P.x;
    const f32* py = P.y;
    const f32* pz = P.z;
    f32* vx = Vv.x;
    f32* vy = Vv.y;
    f32* vz = Vv.z;
    const f32* age = attr(AttributeId::Age) + b;
    const f32* life = attr(AttributeId::Lifetime) + b;

    // The places held by the modules of a World emitter are absolute: brought to the current origin.
    const bool world = emitter_->space == SimSpace::World;
    const Vec3 toSim = world ? cyskalyr::toCameraRelative(WorldPos{}, ctx.simOrigin) : Vec3{};
    // Those of a Local one are in the axes and units of the effect, as P and Vv then are. What has a direction in
    // the world, or a length without a place, follows here.
    const bool placed = !ctx.placement.isIdentity();
    const f32 scale = world ? ctx.placement.scale : 1.0f;
    const auto ofWorld = [&](const Vec3& v) { return world || !placed ? v * scale : ctx.placement.turnBack(v); };

    for (const Op& op : updateOps_) {
        const VfxModule& m = emitter_->graph[op.moduleIndex];
        switch (op.type) {
        case ModuleType::Gravity: {
            const Vec3 a = ofWorld(std::get<Gravity>(m).acceleration);
            k.accelerate(Vv, a.x, a.y, a.z, dt, n);
            break;
        }
        case ModuleType::Drag: {
            const auto& d = std::get<Drag>(m);
            const Vec3 wind = ofWorld(d.wind);
            k.drag(Vv, wind.x, wind.y, wind.z, cyskalyr::saturate(d.coefficient * dt), n);
            break;
        }
        case ModuleType::CurlNoise3D: {
            const auto& c = std::get<CurlNoise3D>(m);
            const f32 sdt = c.strength * scale * dt;
            const Vec3 scroll = c.scroll * ctx.time;
            // SIMD curl noise, bit-exact with noise::curl (see SimdGeneric.h CurlOps).
            k.curl(px, py, pz, Vv, c.frequency / scale, scroll.x, scroll.y, scroll.z, sdt, n);
            break;
        }
        case ModuleType::Vortex: {
            const auto& vo = std::get<Vortex>(m);
            const Vec3 center = vo.center + toSim;
            k.vortex(px, py, pz, Vv, center.x, center.y, center.z, vo.axis.x, vo.axis.y, vo.axis.z,
                     vo.strength * dt, vo.pull * dt, n);
            break;
        }
        case ModuleType::PointAttractor: {
            const auto& a = std::get<PointAttractor>(m);
            const Vec3 position = a.position + toSim;
            k.attract(px, py, pz, Vv, position.x, position.y, position.z, a.strength * dt, a.radius * a.radius,
                      a.epsilon, n);
            break;
        }
        case ModuleType::VectorField: {
            const auto& f = std::get<VectorField>(m);
            const f32 sdt = f.strength * dt;
            for (u32 i = 0; i < n; ++i) {
                const Vec3 u = f.field.sample({px[i] - toSim.x, py[i] - toSim.y, pz[i] - toSim.z});
                vx[i] = vx[i] + u.x * sdt;
                vy[i] = vy[i] + u.y * sdt;
                vz[i] = vz[i] + u.z * sdt;
            }
            break;
        }
        case ModuleType::SampleFluidVelocity: {
            if (!ctx.fluidEnabled || velocityField_ == nullptr) {
                break;
            }
            const f32 kk = cyskalyr::saturate(std::get<SampleFluidVelocity>(m).strength * dt);
            const Vec3& at = ctx.systemToSim;
            for (u32 i = 0; i < n; ++i) {
                const Vec3 place{px[i] - at.x, py[i] - at.y, pz[i] - at.z};
                const Vec3 u = world && placed ? ctx.placement.toWorld(velocityField_->sampleVelocity(ctx.placement.toEffect(place)))
                                               : velocityField_->sampleVelocity(place);
                vx[i] = vx[i] + (u.x - vx[i]) * kk;
                vy[i] = vy[i] + (u.y - vy[i]) * kk;
                vz[i] = vz[i] + (u.z - vz[i]) * kk;
            }
            break;
        }
        case ModuleType::UpdateRotation:
            if (layout_.has(AttributeId::RotationRate)) {
                k.addScaled(attr(AttributeId::Rotation) + b, attr(AttributeId::RotationRate) + b, dt, n);
            }
            break;
        case ModuleType::CurveSizeOverLife: {
            const FloatCurve& c = std::get<CurveSizeOverLife>(m).curve;
            f32* sc = attr(AttributeId::SizeScale) + b;
            for (u32 i = 0; i < n; ++i) {
                sc[i] = c.evaluate(age[i] / life[i]);
            }
            break;
        }
        case ModuleType::GradientColorOverLife: {
            const auto& g = std::get<GradientColorOverLife>(m);
            f32* cr = attr(AttributeId::Color, 0) + b;
            f32* cg = attr(AttributeId::Color, 1) + b;
            f32* cb = attr(AttributeId::Color, 2) + b;
            f32* ca = attr(AttributeId::Color, 3) + b;
            for (u32 i = 0; i < n; ++i) {
                const Vec4 c = g.gradient.evaluate(age[i] / life[i]) * g.multiplier;
                cr[i] = c.x;
                cg[i] = c.y;
                cb[i] = c.z;
                ca[i] = c.w;
            }
            break;
        }
        default: break; // KillBox is evaluated in the death phase
        }
    }
}

void CpuParticleSim::updateRange(const CpuStepContext& ctx, u32 b, u32 e, u32 worker) noexcept {
    CYN_TRACE_SCOPE("CyNebyr.CpuParticleSim.updateRange");
    const simd::Kernels& k = K(kernels_);
    const u32 n = e - b;
    const f32 dt = ctx.dt;
    const u32 sp = layout_.stream(AttributeId::Position);
    const u32 sv = layout_.stream(AttributeId::Velocity);
    f32* px = s(sp) + b;
    f32* py = s(sp + 1) + b;
    f32* pz = s(sp + 2) + b;
    f32* vx = s(sv) + b;
    f32* vy = s(sv + 1) + b;
    f32* vz = s(sv + 2) + b;
    f32* age = attr(AttributeId::Age) + b;
    const f32* life = attr(AttributeId::Lifetime) + b;
    const simd::Vec3Streams P{px, py, pz};
    const simd::Vec3Streams Vv{vx, vy, vz};
    const auto set = [](f32* x, f32* y, f32* z, u32 i, const Vec3& v) {
        x[i] = v.x;
        y[i] = v.y;
        z[i] = v.z;
    };

    if (!ctx.change.isIdentity()) {
        for (u32 i = 0; i < n; ++i) {
            set(px, py, pz, i, ctx.change.toWorld({px[i], py[i], pz[i]}));
            set(vx, vy, vz, i, ctx.change.toWorld({vx[i], vy[i], vz[i]}));
        }
        if (layout_.has(AttributeId::Size)) {
            f32* size = attr(AttributeId::Size) + b;
            for (u32 i = 0; i < n; ++i) {
                size[i] = size[i] * ctx.change.scale;
            }
        }
    }

    std::fill(flags_.data() + b, flags_.data() + e, 0u);
    k.addScalar(age, dt, n);

    const bool world = emitter_->space == SimSpace::World;
    const bool placedModules = !world && !ctx.placement.isIdentity();
    if (!placedModules) {
        updateModules(ctx, b, e, P, Vv);
    } else {
        // In the axes and units of the effect. Only what the modules add to the speeds comes back: a particle that
        // nothing moves does not drift by a rounding error at each step.
        constexpr u32 kBlock = 256;
        alignas(64) f32 place[3][kBlock];
        alignas(64) f32 speed[3][kBlock];
        alignas(64) f32 former[3][kBlock];
        for (u32 at = 0; at < n; at += kBlock) {
            const u32 count = n - at < kBlock ? n - at : kBlock;
            for (u32 i = 0; i < count; ++i) {
                const u32 j = at + i;
                set(place[0], place[1], place[2], i, ctx.placement.toEffect({px[j], py[j], pz[j]}));
                const Vec3 v = ctx.placement.toEffect({vx[j], vy[j], vz[j]});
                set(speed[0], speed[1], speed[2], i, v);
                set(former[0], former[1], former[2], i, v);
            }
            updateModules(ctx, b + at, b + at + count, {place[0], place[1], place[2]}, {speed[0], speed[1], speed[2]});
            for (u32 i = 0; i < count; ++i) {
                const u32 j = at + i;
                const Vec3 added = ctx.placement.toWorld(
                    {speed[0][i] - former[0][i], speed[1][i] - former[1][i], speed[2][i] - former[2][i]});
                set(vx, vy, vz, j, Vec3{vx[j], vy[j], vz[j]} + added);
            }
        }
    }

    const WorldPos worldOrigin = world ? ctx.simOrigin : WorldPos{};
    const Vec3 toSim = cyskalyr::toCameraRelative(WorldPos{}, worldOrigin);

    if (ctx.collisionsEnabled && config_.physics != nullptr && queries_.size() != 0) {
        for (u32 i = 0; i < n; ++i) { // where physicsRange() sweeps from, whatever the planes do in between
            queries_[b + i].start = {px[i], py[i], pz[i]};
        }
    }
    k.integrate(P, vx, vy, vz, dt, n);

    if (ctx.collisionsEnabled) {
        const simd::CollisionOut out{flags_.data() + b, colSpeed_.data() + b, colNx_.data() + b, colNy_.data() + b,
                                     colNz_.data() + b};
        for (const Op& op : collisionOps_) {
            const VfxModule& m = emitter_->graph[op.moduleIndex];
            if (const auto* pc = std::get_if<PlaneCollision>(&m)) {
                const Vec3 normal = placedModules ? cyskalyr::rotate(ctx.placement.rotation, pc->normal) : pc->normal;
                const f32 away = placedModules ? pc->offset * ctx.placement.scale : pc->offset;
                const f32 offset = static_cast<f32>(static_cast<f64>(away) + worldOrigin.x * static_cast<f64>(normal.x) +
                                                    worldOrigin.y * static_cast<f64>(normal.y) +
                                                    worldOrigin.z * static_cast<f64>(normal.z));
                const simd::PlaneParams pp{normal.x, normal.y, normal.z, offset,
                                           pc->radius * ctx.placement.scale, pc->restitution, pc->friction};
                k.plane(P, Vv, pp, out, n);
            } else if (config_.physics != nullptr) {
                physicsRange(ctx, m, b, e, worker);
            }
        }
    }

    k.deathFlags(age, life, flags_.data() + b, n);
    for (const Op& op : updateOps_) {
        if (op.type != ModuleType::KillBox) {
            continue;
        }
        const auto& kb = std::get<KillBox>(emitter_->graph[op.moduleIndex]);
        const Vec3 boxMin = kb.boxMin + toSim;
        const Vec3 boxMax = kb.boxMax + toSim;
        for (u32 i = 0; i < n; ++i) {
            const Vec3 p = placedModules ? ctx.placement.toEffect({px[i], py[i], pz[i]}) : Vec3{px[i], py[i], pz[i]};
            const bool inside = p.x >= boxMin.x && p.x <= boxMax.x && p.y >= boxMin.y && p.y <= boxMax.y &&
                                p.z >= boxMin.z && p.z <= boxMax.z;
            if (inside == (kb.killInside != 0)) {
                flags_[b + i] |= simd::kFlagDead;
            }
        }
    }
}

void CpuParticleSim::step(const CpuStepContext& ctx) {
    CYN_TRACE_SCOPE("CyNebyr.CpuParticleSim.step");
    eventCount_ = 0;
    stats_ = {};
    if (emitter_ == nullptr || emitter_->graph.size() != moduleCount_) {
        return; // topology changed: initialize() must be called again
    }
    applyOriginShift(ctx.originShift);
    defaultSize_ = kDefaultParticleSize * ctx.placement.scale;

    // ---- 2. update (parallel, per chunk) ----
    if (alive_ > 0) {
        IJobSystem& jobs = config_.jobs != nullptr ? *config_.jobs : serialJobSystem();
        jobs.parallelFor(alive_, config_.grain, [&](u32 b, u32 e, u32 w) { updateRange(ctx, b, e, w); });
    }

    // ---- 3. events + compaction (serial, deterministic index order) ----
    u32 collisionBudget = onCollision_ != nullptr ? onCollision_->maxPerFrame : 0u;
    u32 deathBudget = onDeath_ != nullptr ? onDeath_->maxPerFrame : 0u;
    u32 spawnBudget = onSpawn_ != nullptr ? onSpawn_->maxPerFrame : 0u;
    for (u32 i = 0; i < alive_; ++i) {
        if ((flags_[i] & simd::kFlagCollided) != 0) {
            ++stats_.collisions;
            if (onCollision_ != nullptr && colSpeed_[i] >= onCollision_->minImpactSpeed * ctx.placement.scale) {
                emitEvent(VfxEventType::Collision, i, ctx, collisionBudget);
            }
        }
    }
    u32 i = 0;
    while (i < alive_) {
        if ((flags_[i] & simd::kFlagDead) != 0) {
            if (onDeath_ != nullptr) {
                emitEvent(VfxEventType::Death, i, ctx, deathBudget);
            }
            copyParticle(i, alive_ - 1);
            --alive_;
            ++stats_.killed;
        } else {
            ++i;
        }
    }

    // ---- 4. spawn ----
    const u32 firstNew = alive_;
    const u32 free = capacity_ - alive_;
    const u32 n = ctx.spawnCount < free ? ctx.spawnCount : free;
    stats_.spawnDropped = ctx.spawnCount - n;
    for (u32 k = 0; k < n; ++k) {
        initParticle(alive_ + k, ctx.spawnBaseId + k, ctx.spawnOrigin, Vec3{}, ctx);
    }
    alive_ += n;
    stats_.spawned = n;

    if (spawnFromEvents_ != nullptr && !ctx.parentEvents.empty()) {
        u32 total = 0;
        u64 dropped = 0;
        const u32 filter = spawnFromEvents_->eventType;
        const bool follow = !ctx.parentChange.isIdentity();
        for (const VfxEvent& pe : ctx.parentEvents) {
            if (filter != gpu::CYN_EVENT_ANY && static_cast<u32>(pe.type) != filter) {
                continue;
            }
            const Vec3 from = follow ? ctx.parentChange.toWorld(pe.position) : pe.position;
            const Vec3 speed = follow ? ctx.parentChange.toWorld(pe.velocity) : pe.velocity;
            const u32 most = cyskalyr::min(spawnFromEvents_->maxSpawnsPerFrame, ctx.eventSpawnIds);
            const u32 allowed = cyskalyr::min(spawnFromEvents_->countPerEvent, total < most ? most - total : 0u);
            const u32 born = cyskalyr::min(allowed, capacity_ - alive_);
            if (born < allowed) {
                dropped += spawnFromEvents_->countPerEvent - born;
            }
            for (u32 j = 0; j < born; ++j) {
                initParticle(alive_, ctx.eventSpawnBaseId + total, from + ctx.parentToSim,
                             speed * spawnFromEvents_->velocityInherit, ctx);
                ++alive_;
                ++total;
            }
        }
        stats_.eventSpawned = total;
        stats_.spawnDropped = static_cast<u32>(cyskalyr::min(stats_.spawnDropped + dropped, u64{0xFFFFFFFFu}));
    }
    if (onSpawn_ != nullptr) {
        for (u32 k = firstNew; k < alive_; ++k) {
            emitEvent(VfxEventType::Spawn, k, ctx, spawnBudget);
        }
    }

    stats_.alive = alive_;
    stats_.events = eventCount_;
    CYN_TRACE_COUNTER_SET(traceParticlesAlive, stats_.alive);
    CYN_TRACE_COUNTER_SET(traceParticlesDropped, stats_.spawnDropped);
    CYN_TRACE_COUNTER_SET(traceParticlesEvents, stats_.events);
    if (config_.events != nullptr && eventCount_ > 0) {
        config_.events->onVfxEvents(frameEvents());
    }
}

} // namespace cynebyr
