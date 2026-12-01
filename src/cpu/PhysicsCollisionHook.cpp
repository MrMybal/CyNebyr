#include "cynebyr/cpu/PhysicsCollisionHook.h"
#include "../core/Prelude.h"

#include <cmath>

namespace cynebyr {

void SimpleShapeCollision::sweepParticles(std::span<const VfxCollisionQuery> queries, std::span<VfxCollisionHit> hits,
                                          const WorldPos& simOrigin) {
    for (std::size_t i = 0; i < queries.size(); ++i) {
        const VfxCollisionQuery& q = queries[i];
        VfxCollisionHit best{};
        best.fraction = 2.0f;
        const WorldPos a = cyskalyr::toWorld(q.start, simOrigin);
        const WorldPos b = cyskalyr::toWorld(q.end, simOrigin);
        const f64 dx = b.x - a.x;
        const f64 dy = b.y - a.y;
        const f64 dz = b.z - a.z;

        for (const HalfSpace& h : planes_) {
            const f64 da = h.normal.x * a.x + h.normal.y * a.y + h.normal.z * a.z + h.offset - q.radius;
            const f64 db = h.normal.x * b.x + h.normal.y * b.y + h.normal.z * b.z + h.offset - q.radius;
            if (db >= 0.0) {
                continue;
            }
            const f64 t = da > 0.0 ? da / (da - db) : 0.0;
            if (t < best.fraction) {
                best.fraction = static_cast<f32>(t);
                const WorldPos hp{a.x + dx * t, a.y + dy * t, a.z + dz * t};
                // Contact point projected onto the surface (radius re-added by the simulator).
                const f64 dh = h.normal.x * hp.x + h.normal.y * hp.y + h.normal.z * hp.z + h.offset;
                const WorldPos surf{hp.x - h.normal.x * dh, hp.y - h.normal.y * dh, hp.z - h.normal.z * dh};
                best.position = cyskalyr::toCameraRelative(surf, simOrigin);
                best.normal = h.normal;
                best.hit = 1;
            }
        }
        for (const Sphere& s : spheres_) {
            const f64 r = static_cast<f64>(s.radius) + q.radius;
            const f64 ox = a.x - s.center.x;
            const f64 oy = a.y - s.center.y;
            const f64 oz = a.z - s.center.z;
            const f64 qa = dx * dx + dy * dy + dz * dz;
            const f64 qb = 2.0 * (ox * dx + oy * dy + oz * dz);
            const f64 qc = ox * ox + oy * oy + oz * oz - r * r;
            f64 t = -1.0;
            if (qc <= 0.0) {
                t = 0.0; // starts inside: push out along the radial direction
            } else if (qa > 0.0) {
                const f64 disc = qb * qb - 4.0 * qa * qc;
                if (disc >= 0.0) {
                    t = (-qb - cyskalyr::sqrt(disc)) / (2.0 * qa);
                }
            }
            if (t < 0.0 || t > 1.0 || t >= best.fraction) {
                continue;
            }
            const WorldPos hp{a.x + dx * t, a.y + dy * t, a.z + dz * t};
            f64 nx = hp.x - s.center.x;
            f64 ny = hp.y - s.center.y;
            f64 nz = hp.z - s.center.z;
            const f64 len = cyskalyr::sqrt(nx * nx + ny * ny + nz * nz);
            if (len <= 0.0) {
                nx = 0.0;
                ny = 1.0;
                nz = 0.0;
            } else {
                nx /= len;
                ny /= len;
                nz /= len;
            }
            const WorldPos surf{s.center.x + nx * s.radius, s.center.y + ny * s.radius, s.center.z + nz * s.radius};
            best.fraction = static_cast<f32>(t);
            best.position = cyskalyr::toCameraRelative(surf, simOrigin);
            best.normal = {static_cast<f32>(nx), static_cast<f32>(ny), static_cast<f32>(nz)};
            best.hit = 1;
        }
        if (best.hit == 0) {
            best.fraction = 1.0f;
        }
        hits[i] = best;
    }
}

} // namespace cynebyr
