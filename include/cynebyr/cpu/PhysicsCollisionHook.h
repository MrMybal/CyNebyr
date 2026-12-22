#pragma once

// IVfxPhysicsCollision: agnostic physics collision interface for CPU-simulated particles
// (future Cyphys backend). Queries are batched per simulation chunk; implementations MUST be
// thread-safe for concurrent calls with disjoint spans and MUST NOT allocate.

#include "cynebyr/core/Types.h"

#include <span>
#include <vector>

namespace cynebyr {

struct VfxCollisionQuery {
    cyskalyr::Vec3 start{};   // simulation-space segment start (previous position)
    cysokl::f32 radius = 0.0f;
    cyskalyr::Vec3 end{};     // simulation-space segment end (integrated position)
    cysokl::u32 mask = 0xFFFFFFFFu;
};

struct VfxCollisionHit {
    cyskalyr::Vec3 position{}; // simulation-space contact point
    cysokl::f32 fraction = 1.0f;
    cyskalyr::Vec3 normal{0.0f, 0.0f, 1.0f};
    cysokl::u32 hit = 0;     // 0 = no contact
    cysokl::u32 material = 0;
    cysokl::u32 reserved[3]{};
};

class IVfxPhysicsCollision {
public:
    virtual ~IVfxPhysicsCollision() = default;
    // `simOrigin` = absolute LWC position of the simulation-space origin, so a physics world in
    // double precision can resolve the queries without precision loss.
    // With a job system, called from several threads at the same time (parts of an emitter, different effects).
    virtual void sweepParticles(std::span<const VfxCollisionQuery> queries, std::span<VfxCollisionHit> hits,
                                const cyskalyr::DVec3& simOrigin) = 0;
};

// Reference implementation (tests, examples, tools): static spheres and half-spaces in world space.
class SimpleShapeCollision final : public IVfxPhysicsCollision {
public:
    struct Sphere {
        cyskalyr::DVec3 center{};
        cysokl::f32 radius = 100.0f; // cm
    };
    struct HalfSpace {
        cyskalyr::Vec3 normal{0.0f, 0.0f, 1.0f};
        cysokl::f64 offset = 0.0; // dot(n, p) + offset = 0 (world space, cm)
    };

    void addSphere(const cyskalyr::DVec3& c, cysokl::f32 r) { spheres_.push_back({c, r}); }
    void addHalfSpace(const cyskalyr::Vec3& n, cysokl::f64 offset) { planes_.push_back({n, offset}); }

    void sweepParticles(std::span<const VfxCollisionQuery> queries, std::span<VfxCollisionHit> hits,
                        const cyskalyr::DVec3& simOrigin) override;

private:
    std::vector<Sphere> spheres_;
    std::vector<HalfSpace> planes_;
};

} // namespace cynebyr
