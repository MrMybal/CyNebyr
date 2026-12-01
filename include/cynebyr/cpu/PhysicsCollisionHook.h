#pragma once

// IVfxPhysicsCollision: agnostic physics collision interface for CPU-simulated particles
// (future Cyphys backend). Queries are batched per simulation chunk; implementations MUST be
// thread-safe for concurrent calls with disjoint spans and MUST NOT allocate.

#include "cynebyr/core/Types.h"

#include <span>
#include <vector>

namespace cynebyr {

struct VfxCollisionQuery {
    Vec3 start{};   // simulation-space segment start (previous position)
    f32 radius = 0.0f;
    Vec3 end{};     // simulation-space segment end (integrated position)
    u32 mask = 0xFFFFFFFFu;
};

struct VfxCollisionHit {
    Vec3 position{}; // simulation-space contact point
    f32 fraction = 1.0f;
    Vec3 normal{0.0f, 0.0f, 1.0f};
    u32 hit = 0;     // 0 = no contact
    u32 material = 0;
    u32 reserved[3]{};
};

class IVfxPhysicsCollision {
public:
    virtual ~IVfxPhysicsCollision() = default;
    // `simOrigin` = absolute LWC position of the simulation-space origin, so a physics world in
    // double precision can resolve the queries without precision loss.
    virtual void sweepParticles(std::span<const VfxCollisionQuery> queries, std::span<VfxCollisionHit> hits,
                                const WorldPos& simOrigin) = 0;
};

// Reference implementation (tests, examples, tools): static spheres and half-spaces in world space.
class SimpleShapeCollision final : public IVfxPhysicsCollision {
public:
    struct Sphere {
        WorldPos center{};
        f32 radius = 100.0f; // cm
    };
    struct HalfSpace {
        Vec3 normal{0.0f, 0.0f, 1.0f};
        f64 offset = 0.0; // dot(n, p) + offset = 0 (world space, cm)
    };

    void addSphere(const WorldPos& c, f32 r) { spheres_.push_back({c, r}); }
    void addHalfSpace(const Vec3& n, f64 offset) { planes_.push_back({n, offset}); }

    void sweepParticles(std::span<const VfxCollisionQuery> queries, std::span<VfxCollisionHit> hits,
                        const WorldPos& simOrigin) override;

private:
    std::vector<Sphere> spheres_;
    std::vector<HalfSpace> planes_;
};

} // namespace cynebyr
